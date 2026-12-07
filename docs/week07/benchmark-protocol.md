# Protocol đo benchmark — READ gộp qua scheduler (W7-I01)

> Phạm vi: **P1 của Hiếu trong kế hoạch tuần 7** — chốt fixture/seed/workload/timer/CSV,
> kiểm SCAN ở biên và tuổi DEADLINE bằng expected độc lập, chạy **pilot** rồi xác nhận
> bộ dữ liệu đủ dùng. Ma trận chính thức (7 cấu hình × 4 workload) là việc tuần 8 theo
> kế hoạch chuyển tiếp 07–09/12.
>
> Nguồn kế hoạch: [`../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf`](../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf)
> trang 2 (phần Hiếu) và trang 4 (Protocol benchmark).
>
> Số liệu pilot: [`report-hieu.md`](report-hieu.md) §4; raw: `results/bench/hieu-week07/raw.csv`.

## 1. Câu hỏi cần trả lời

1. Bật merge READ (queue PTO-40 gộp 2–4 block liền kề thành **một lệnh virtio-blk**,
   backend PTO-41 fan-out completion) giảm được bao nhiêu **lệnh thiết bị** so với tắt
   merge, trên cùng workload/seed/CPU?
2. Thông lượng (MiB/s) thay đổi thế nào khi bật merge?
3. Dữ liệu đọc có còn đúng từng child không, và bật/tắt merge có ảnh hưởng đường READ
   đơn hoặc accounting test hay không?

Đây là câu hỏi của kế hoạch tuần 7, trang 4. Benchmark chỉ đo **đường READ async**;
WRITE hỗn hợp và stock là workload của ma trận chính thức (tuần 8).

## 2. Môi trường và cách ly

| Hạng mục | Giá trị |
| :--- | :--- |
| Host | WSL2 Ubuntu 24.04 trên Windows (hostname `DESKTOP-RL9K1ML`), x86_64 |
| Toolchain | `riscv64-linux-gnu-` GCC 13.3.0, GNU binutils 2.42 |
| QEMU | `qemu-system-riscv64` 8.2.2, `-machine virt`, **TCG** (không KVM) |
| CPU | **4 vCPU** (`-smp 4`) |
| RAM | `-m 128M` |
| Đĩa | `virtio-blk-device` trên `virtio-mmio-bus.0`, image raw 2000 block × 1024 B |
| Build | `-DIO_BENCH_SELFTEST -DIO_MERGE_SELFTEST -DIO_MERGE_READ` (test-only) |
| Production | build cuối không chứa bất kỳ symbol test/bench nào (script assert) |

Mỗi **điểm đo** = một **build sạch + 6 boot QEMU riêng** cho pilot: **1 boot warm-up
bị loại + 5 boot đo độc lập**. Mỗi boot chạy đúng **một cửa sổ đo** (kernel build với
`IO_BENCH_REPS=1`, `IO_BENCH_WARMUP=0`), nhờ vậy 5 lượt đo là 5 lần chạy độc lập (bắt cả
phương sai giữa các lần boot, không chỉ trong một boot). Giữa các điểm không dùng chung
boot để tránh nhiễu trạng thái thiết bị/cache; mọi lượt đều kiểm drain và gauge.

## 3. Fixture và image

- Harness copy `fs.img` sang thư mục tạm, **chỉ ghi vào bản copy**; SHA của `fs.img` gốc
  được kiểm lại sau khi chạy.
- Ghi pattern xác định vào **32 block cuối** `1968..1999` (mkfs xác nhận các block này
  free trước khi ghi):

  ```text
  byte[j] của block b = (b*17 + j*31 + (j >> 8)*7) mod 256,  j = 0..1023
  ```

- Block size 1024 B (`BSIZE`). Không cắt đuôi image (không cần ca capacity cho benchmark
  này; ca capacity là evidence riêng của Hoàng/PTO-41).
- Không đọc qua buffer cache của file hệ thống: workload dùng thẳng `aio_read_submit`
  trên `ROOTDEV` với block number, nên đây là **I/O thiết bị thật**, không phải đọc file
  đã nóng trong cache. Cache mode ghi trong CSV: `warm` cho các lượt đo (lượt warm-up đã
  chạm mọi block của điểm), `warmup` cho lượt bị loại.

## 4. Workload và seed

| Tham số | Giá trị | Nguồn |
| :--- | :--- | :--- |
| Số reader | **4 tiến trình** (`fork` từ `init`) | `IO_BENCH_READERS` |
| Outstanding/reader | **4 READ async** (tổng 16 = `IO_NREQ`) | `IO_BENCH_WINDOW` |
| Số READ/reader | **1024** (mỗi lượt: 4096 child = 4 MiB) | `IO_BENCH_READS_PER_WORKER` |
| Số lượt/điểm | **5 lượt đo độc lập** + 1 boot warm-up bị loại | `PILOT_REPS`, `PILOT_WARMUP` (host) |
| Seed | `0x26128007` | `IO_BENCH_SEED` |
| Workload | `seq` = tuần tự liền kề; `rand` = ngẫu nhiên theo seed | `IO_BENCH_WORKLOAD` |

### 4.1. Tuần tự liền kề (`workload=seq`)

Reader `w` có dải riêng 8 block: `base(w) = 1968 + 8*w`.
READ thứ `seq` (0-based) đọc `base(w) + (seq mod 8)`. Nhờ vậy các READ liền kề của cùng
reader nằm trong cửa sổ outstanding và có thể gộp append 2–4 block khi queue PTO-40 bận.

### 4.2. Ngẫu nhiên có seed (`workload=rand`)

Reader `w`, READ thứ `seq`:

```text
x = seed XOR ((w+1) * 0x9e3779b1) XOR (seq * 0x85ebca6b)   (mod 2^32)
x = x XOR (x >> 16)
x = x * 0x7feb352d                                          (mod 2^32)
x = x XOR (x >> 15)
block = 1968 + (x mod 32)
```

Công thức này giống hệt `pick_fixture_block()` của `kernel/io_stress_test.c` và được
script host tính lại độc lập. Có thể thay seed bằng `EXTRA_CFLAGS=-DIO_BENCH_SEED=...`
(nhớ ghi seed mới vào CSV/manifest; script hiện cố định seed ở hằng số).

### 4.3. Mô hình "same outstanding" cho cặp off/on

Trong từng cặp off/on, giữ nguyên SHA, host, QEMU command line, fixture, seed, số
reader, outstanding, số READ/reader, thời lượng đo. Chỉ đổi `merge` (max_blocks 1 ↔ 4).
Pilot chọn FCFS; protocol hỗ trợ SCAN/DEADLINE bằng `-DIO_BENCH_POLICY=1/2` cho ma trận
tuần 8.

## 5. Timer và đại lượng đo

- **Timer**: `rdtime` của QEMU virt, timebase **10 MHz**; ghi `cycles` và host quy đổi
  `seconds = cycles / 10^7`. Đo từ lúc worker **cuối cùng** vào barrier (tất cả reader
  sẵn sàng) tới khi tiến trình `init` thấy mọi worker đã xong (sau `wait()`).
- **Không** dùng tick 100 ms cho throughput/latency: tick quá thô cho cửa sổ ~1–2 s và
  không đủ cho p50/p95 (đúng cảnh báo kế hoạch tuần 7 trang 4 và `docs/week04/measurement.md`).
  Aggregate `wait_ticks`/`service_ticks`/`zero_total` trong snapshot chỉ là chẩn đoán,
  không dùng để báo percentile.
- **Đơn vị**:
  - `throughput = bytes_done / seconds / 2^20` (MiB/s), `bytes_done = children × 1024`.
  - `children` = số READ child hoàn tất (counter `submitted`/`completed` delta).
  - `commands` = số lệnh thiết bị (counter `commands_dispatched` delta; 1 lệnh có thể
    mang 1–4 child).
  - `command_reduction = 1 − commands / children`.
  - `merged_commands`, `merged_blocks`, `single_commands = commands − merged_commands`,
    `max_inflight`, `errors`, `eagain`, `merge_eagain` (backpressure/fallback).
- Mỗi lượt còn kiểm **drain**: `Q=I=D=X=0`, `free_req=16`, `free_desc=8`,
  `free_bounce=2` sau khi mọi child được release.

## 6. Oracle độc lập phía host

Kernel chỉ in **actual**. `scripts/check-week07-hieu.py` tự tính lại và quyết định PASS/FAIL:

1. **Workload**: danh sách block reader `w` phải đọc cho từng workload — host tính từ
   công thức §4.1/§4.2, so với `blocks_hash` (FNV-1a 32-bit trên chuỗi block) do kernel in.
2. **Dữ liệu DMA thật**: host tính `data_sum = Σ FNV-1a_1KiB(block) mod 2^32` trên tập
   block (có lặp) và so với tổng FNV-1a mà kernel tính trên **byte đọc thật** của từng
   block. Tổng có tính lặp nên độc lập thứ tự hoàn thành; nếu một byte sai, checksum lệch.
3. **Bất biến command/child** (định nghĩa D24):
   `commands_created = commands`; `single = commands − merged_commands`;
   `children = single + merged_blocks`. Merge tắt: `merged=0` và `commands=children`.
   Merge bật: `merged>0`, `commands<children`, `commands ≥ ceil(children/4)`.
4. **Accounting/drain** như §5; `errors=0`, `data_errors=0`, không panic, có marker
   `IO-BENCH: PASS failures=0` và `IO-USER-TEST: PASS (rc=0)`.
5. **Thống kê**: 5 lượt/điểm (5 boot độc lập) → mean ± stddev (mẫu) cho MiB/s, giảm
   lệnh, seconds. Boot warm-up không vào thống kê nhưng vẫn giữ trong raw CSV
   (`warmup=1`, `cache_mode=warmup`).

## 7. Probe SCAN ở biên và tuổi DEADLINE (expected độc lập)

Hai probe chạy trong một boot CPU4 riêng (`-DIO_BENCH_PROBES=1`), trước mọi phép đo.
Kernel in trace đã commit; **host so với danh sách kỳ vọng viết tay từ spec** (hằng số
`SCAN_EXPECT`, `DEADLINE_EXPECT` trong script), không lấy trace làm đáp án.

### 7.1. SCAN ở biên (D14/D15/D24.3)

Chốt `head=1000`, chiều `UP`; giữ dispatch; đưa vào queue 3 command: `[1200]`,
`[1400..1401]` (gộp append), `[900]`. Thứ tự dispatch kỳ vọng:

```text
D block=1200 n=1
D block=1400 n=2
B boundary=1999 dir_before=UP dir_after=DOWN head=1401     ← biên logic, không READ giả
D block=900 n=1
```

### 7.2. Tuổi DEADLINE giữ qua đổi policy (D21/D22)

Đặt `DEADLINE`; giữ dispatch; đưa command A `[1400..1401]` (tuổi bắt đầu `t_a`); chờ
`≥ 50 tick` (ngưỡng `IOQ_DL_READ_EXPIRE`, 5 s) — **tuổi tính từ `min_t` của child cũ
nhất**; đổi policy `DEADLINE → FCFS → DEADLINE` (epoch +2, tuổi **không** reset); sau đó
đưa B `[1500..1501]`. Thứ tự kỳ vọng: A trước (lý do `EXPIRED`), B sau (`POSITION`);
`age_a_ticks ≥ 50`; epoch 4.

## 8. Trường CSV

Một hàng/lượt đo. 15 trường tối thiểu theo kế hoạch tuần 7 trang 4:

| Cột | Ý nghĩa |
| :--- | :--- |
| `sha` | commit SHA của build |
| `host` | hostname + OS (platform) |
| `cpus` | số vCPU QEMU |
| `policy` | `fcfs` / `scan` / `deadline` |
| `merge_cap` | `1` = merge tắt; `4` = `IOQ_MERGE_MAX_BLOCKS` |
| `workload` | `sequential` / `random-seeded` |
| `seed` | seed workload, hex |
| `readers` | số reader tiến trình |
| `outstanding` | outstanding/reader |
| `cache_mode` | `warm` (lượt đo) / `warmup` (lượt bị loại) |
| `seconds` | cửa sổ đo (rdtime / 10^7) |
| `bytes_done` | `children × 1024` |
| `children` | READ child hoàn tất |
| `commands` | lệnh thiết bị đã dispatch |
| `errors` | child ERROR (phải 0) |

Trường bổ sung: `run`, `warmup`, `point`, `mib_per_s`, `command_reduction`,
`merged_commands`, `merged_blocks`, `single_commands`, `max_inflight`, `eagain`,
`merge_eagain`, `data_sum_ok`, `blocks_hash_ok`, `reps_done`.

Vị trí: `results/bench/hieu-week07/raw.csv` (bản canonical) + `raw.csv` trong thư mục
run; mô tả cột: file này.

## 9. Cách chạy

```bash
# Một lệnh: probe + 4 điểm pilot + production build (~3-5 phút)
make test-week07-hieu-bench

# Hoặc tự đặt thư mục kết quả
python3 scripts/check-week07-hieu.py \
  --outdir results/week07/hieu-bench/run-$(date +%Y%m%d-%H%M%S)

# Nghiệm thu PTO-42 trên SHA tích hợp (P0, ~5-8 phút)
make test-week07-hieu-oracle

# Toàn bộ cổng tuần 7 của Hiếu
make test-week07-hieu
```

Kết quả: `results/week07/hieu-bench/run-<ts>/` (`manifest.json`, `summary.md`, serial log
từng điểm, `raw.csv`, `source.patch`) và `results/bench/hieu-week07/`.

## 10. Giới hạn của pilot này (đọc trước khi trích số)

1. **QEMU TCG**, không phải ổ thật: số tuyệt đối không dùng để kết luận về phần cứng;
   chỉ so sánh tương đối off/on trong cùng điều kiện.
2. Cửa sổ ~1–2 s/điểm: đủ cho throughput trung bình, **không** đủ cho p50/p95/p99.
3. Merge bị giới hạn bởi **8 descriptor** và **2 bounce buffer**; hiệu quả gộp phụ thuộc
   mức bận và thứ tự đến của reader. Pilot chỉ FCFS × 2 workload: SCAN/DEADLINE,
   nhiều reader hơn, đọc/ghi hỗn hợp và stock là ma trận tuần 8.
4. `max_inflight` là high-water **tích lũy từ boot** (cùng cấu hình điểm đo), không phải
   max riêng từng lượt.
5. `eagain` lớn là backpressure hợp lệ của pool 16 slot khi 4×4 outstanding; host không
   coi là lỗi nhưng là lý do không tuyên bố hiệu năng tuyệt đối.
6. Pilot dùng **5 boot độc lập/điểm** — đủ để ước lượng phương sai giữa boot; ma trận
   chính thức nên giữ ≥5 lượt độc lập và ghi rõ nếu tăng số lượt để siết sai số.
7. Mọi số phải dẫn tới `manifest.json` + serial log + raw CSV; xem §4 report.

## 11. Change log

| Ngày | Revision | Nội dung |
| :---: | :--- | :--- |
| 2026-12-07 | `week7/hieu-oracle-benchmark` | Chốt protocol lần 1: fixture 32 block, seed `0x26128007`, 4 reader × outstanding 4, timer rdtime 10 MHz, CSV 15 trường + phụ, probe SCAN biên + DEADLINE age, pilot 4 điểm × 5 lượt |
