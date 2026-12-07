# Báo cáo tuần 7 — Phạm Trung Hiếu (W7-I01)

| Hạng mục | Giá trị |
| :--- | :--- |
| Người thực hiện | **Phạm Trung Hiếu (20233402)** |
| Nhánh làm việc | `week7/hieu-oracle-benchmark` — base = head PR #16 `1eb9d79` |
| Kế hoạch nguồn | [`plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf`](../plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf) — trang 2 (phân công Hiếu), trang 3 (cổng Lifecycle/oracle), trang 4 (protocol benchmark) |
| Ngày chạy | 07/12/2026 (ngày chốt lỗi/chạy lại gate của kế hoạch tuần 7) |
| **P0 — nghiệm thu SHA tích hợp** | **PASS**: 16/16 ca trên CPU1 + CPU4, **56 checksum child** host tự tính, **4/4 mutant EXPECTED_FAIL**, production sạch, **M8 NOT RUN**. Evidence: SHA **`1eb9d79`** (head PR #16) |
| **P1 — protocol + pilot benchmark** | **PASS**: probe SCAN biên/DEADLINE age PASS; **20 lượt pilot hợp lệ** (4 điểm × 5 boot độc lập); **giảm 9,52 ± 0,96 % lệnh thiết bị** ở workload tuần tự, 2,87 ± 0,23 % ở ngẫu nhiên. Evidence: SHA **`d143850`** |
| Hồ sơ chi tiết | [`hieu-acceptance.md`](hieu-acceptance.md) (P0) · [`benchmark-protocol.md`](benchmark-protocol.md) (P1) |
| Evidence | `results/week07/hieu-oracle/run-20261207-2114/` · `results/week07/hieu-bench/run-20261207-2131/` · `results/bench/hieu-week07/` |
| Giới hạn còn lại | M8 NOT RUN; PR #16 còn **Open**; benchmark chính thức (ma trận tuần 8) chưa chạy; stress 30 phút thuộc Hoàng (W7-H02) |

> **Phân biệt SHA (quan trọng khi trích dẫn).** P0 nghiệm thu đúng **SHA tích hợp
> `1eb9d79`** — head nhánh PR #16, gồm queue PTO-40 + backend PTO-41 + oracle/lifecycle
> PTO-42 + giới hạn capacity tuần 7; main `52c8f74` đã nằm trong nhánh này. P1 chạy trên
> commit **`d143850`** của nhánh Hiếu: phần *production path* (kernel/queue/driver) giống
> `1eb9d79`; thay đổi chỉ là harness test-only (`-DIO_BENCH_SELFTEST`), mã nguồn host và
> tài liệu — production build cuối được kiểm **không chứa** symbol test/bench.

---

## 1. Tóm tắt trong một phút

1. **P0 xong**: bộ oracle PTO-42 tuần 6 được chạy lại **đầy đủ** (không bỏ mutant) trên
   bản tích hợp có queue PTO-40; 16 ca PASS trên CPU1 và CPU4, 4 mutant bị bắt đúng
   (`EXPECTED_FAIL`), counters child/command và lifecycle được so lại (chi tiết
   [`hieu-acceptance.md`](hieu-acceptance.md)). M8 tiếp tục **NOT RUN** vì `aio_wait`
   chưa kill-aware.
2. **P1 xong bước pilot**: chốt protocol đo (fixture, seed, workload, timer `rdtime`
   10 MHz, 15 trường CSV), viết harness kernel test-only + oracle host độc lập, kiểm
   **SCAN ở biên** và **tuổi DEADLINE giữ qua đổi policy** bằng expected viết tay từ spec,
   rồi chạy **20 lượt pilot** (4 điểm × 5 boot độc lập): kết quả chính — **merge READ
   giảm 9,52 % lệnh thiết bị** trên đọc tuần tự liền kề, chỉ 2,87 % trên đọc ngẫu nhiên;
   thông lượng thay đổi trong khoảng nhiễu của QEMU TCG.
3. **Chưa claim nghiệm thu main**: PR #16 vẫn Open (Reliability/Sonar của Lợi). Khi PR
   đổi code phải chạy lại `make test-week07-hieu-oracle` trên SHA mới. Ma trận benchmark
   chính thức và stress 30 phút là việc tuần 8/chuyển tiếp.

## 2. Việc được giao và kết quả

| # | Việc trong kế hoạch tuần 7 (phần Hiếu) | Đầu ra đã làm | Kết quả |
| :---: | :--- | :--- | :---: |
| P0.1 | Chạy oracle PTO-42 đầy đủ và N1–N4 trên bản tích hợp | `make test-week07-hieu-oracle` → 7 serial log + manifest | **PASS** 16/16 ca CPU1/4; 4/4 mutant EXPECTED_FAIL |
| P0.2 | So lại counters child/command | Bảng counter 16 ca trong [`hieu-acceptance.md`](hieu-acceptance.md) §2; host kiểm bất biến `commands = merged + single`, `children = single + merged_blocks` | **PASS** |
| P0.3 | Lỗi status tiêm và lifecycle cancel, owner, orphan/exit | `M10-device-error-3` (fanout=3), `M4-cancel-queued`, `M5-orphan-inflight`, `M6-exit-queued`, `M7-stale-handle`, `M-switch-under-load-5` | **PASS** |
| P0.4 | Ghi M8 kill/EINTR = NOT RUN | Marker `IO-ACCEPT: NOTRUN M8-kill-waiter reason=aio_wait-not-kill-aware` (không tính PASS) | **NOT RUN** |
| P1.1 | Chốt fixture, seed, workload, timer, trường CSV | [`benchmark-protocol.md`](benchmark-protocol.md) + hằng số trong `scripts/check-week07-hieu.py`; CSV 15 trường tối thiểu + phụ | **Đã chốt** |
| P1.2 | Kiểm SCAN ở biên và tuổi DEADLINE bằng expected độc lập | Probe `bench_probe_scan`/`bench_probe_deadline` + expected viết tay trong script; host so chuỗi event | **PASS** |
| P1.3 | Chạy pilot, xác nhận bộ dữ liệu đủ dùng | 4 điểm FCFS × merge off/on × tuần tự/ngẫu nhiên; mỗi điểm 1 build + 6 boot (1 warm-up + 5 đo) | **PASS** 20/20 lượt |

## 3. P0 — nghiệm thu PTO-42 trên SHA tích hợp

**SHA**: `1eb9d7937195c24e92a42501ef319a1214542911` (head `week6/loi-pto40-queue` = PR #16).
**Lệnh**: `python3 scripts/check-week06-hieu.py --outdir results/week07/hieu-oracle/run-20261207-2114`
(hoặc `make test-week07-hieu-oracle`). Cây sạch (`manifest.dirty = ""`), 7 build + 7 boot.

| Hạng mục | Kết quả |
| :--- | :---: |
| Oracle PTO-42 CPU1 / CPU4 | **PASS 16/16** mỗi cấu hình, 56 checksum child do host tính độc lập |
| N1 no-fanout / N2 early-free / N3 merge-inflight / N4 wrong-offset | **4/4 EXPECTED_FAIL** (đúng là mutant bị bắt, không phải PASS) |
| Backend-only `IO_MERGE_READ=1` (có backend, không hook test) | **PASS** |
| Production build/boot (không merge, không hook, không output test) | **PASS** |
| Invariant cuối: `S=C+E=R=98`, `Q=I=D=X=0`, `free_req=16`, `free_desc=8`, `free_bounce=2` | **PASS** |
| M8 kill/EINTR | **NOT RUN** (lý do: `aio_wait` chưa kill-aware) |

**Counters child/command so lại trên SHA tích hợp** (trích `accept-cpus1.log`; CPU4 giống):
16 ca dùng **69 child** đi trong **21 lệnh thiết bị**, trong đó **18 lệnh gộp**; tiêu biểu
`M9-pool-exhaustion` 16 READ → **4 lệnh gộp** (4 block/lệnh), `M3-overflow-5` 5 block →
1 lệnh gộp 4 block + 1 READ đơn, `M10-device-error-3` 3 child `EIO` + `fanout_errors=3`.
Bảng đầy đủ 16 ca: [`hieu-acceptance.md`](hieu-acceptance.md) §2.

**Vì sao chạy lại thay vì dùng evidence tuần 6**: queue PTO-40 đổi cách hình thành command
(planner reference tuần 6 → production-path trong `io_queue.c`), nên phải kiểm lại counter
trên implementation tích hợp; giới hạn capacity tuần 7 cũng đi vào queue. Bộ ca
`io_accept_test.c` không đổi nên dùng lại đúng 16 ca + 4 mutant là hợp lệ.

## 4. P1 — protocol đo và pilot benchmark

### 4.1. Protocol đã chốt (tóm tắt; chi tiết ở [`benchmark-protocol.md`](benchmark-protocol.md))

| Hạng mục | Giá trị |
| :--- | :--- |
| Fixture | 32 block cuối `1968..1999`, 1024 B/block, `byte=(b*17 + j*31 + (j>>8)*7) mod 256`; ghi vào **bản copy** `fs.img`; SHA ảnh gốc được kiểm lại |
| Workload | 4 reader tiến trình, outstanding 4/reader (16 = `IO_NREQ`), 1024 READ/reader/lượt = 4 MiB/lượt |
| Workload loại | `seq` = tuần tự liền kề trong dải 8 block/reader; `rand` = ngẫu nhiên LCG theo seed `0x26128007` (host tái lập độc lập) |
| Lượt đo | 5 lượt/điểm, **mỗi lượt 1 boot độc lập**; 1 boot warm-up/điểm bị loại |
| Timer | `rdtime` QEMU virt, timebase **10 MHz**; `seconds = cycles/10^7`; không dùng tick 100 ms |
| Đơn vị | MiB/s = `bytes_done/seconds/2^20`; `children`; `commands`; `command_reduction = 1 − commands/children`; `merged_commands/blocks`, `max_inflight`, `errors` |
| CSV | 15 trường tối thiểu (sha, host, cpus, policy, merge_cap, workload, seed, readers, outstanding, cache_mode, seconds, bytes_done, children, commands, errors) + trường phụ; ở `results/bench/hieu-week07/raw.csv` |
| Oracle host | tự tính block list (`blocks_hash`) + tổng FNV-1a 1 KiB trên dữ liệu DMA thật (`data_sum`); tự kiểm `commands_created=commands`, `children=single+merged_blocks`, merge tắt ⇒ `commands=children`; drain/accounting từng lượt |
| Môi trường | WSL2 Ubuntu 24.04, GCC 13.3.0, QEMU 8.2.2 **TCG**, 4 vCPU, 128 MiB |

### 4.2. Probe độc lập — PASS

| Probe | Kỳ vọng (viết tay từ spec) | Thực tế |
| :--- | :--- | :---: |
| **SCAN ở biên** (head=1000, UP, queue `[1200]`,`[1400..1401]`,`[900]`) | `D 1200 n=1` → `D 1400 n=2` → **B** biên 1999, UP→DOWN, head 1401 → `D 900 n=1`; không READ giả tới biên | **PASS** |
| **Tuổi DEADLINE giữ qua switch** (A `[1400,1401]` chờ ≥50 tick; `DEADLINE→FCFS→DEADLINE`; B `[1500,1501]`) | 2 event switch (epoch 3, 4) → **A trước với reason EXPIRED** → B với reason POSITION; `age_a_ticks ≥ 50`; epoch 4 | **PASS** (`age_a_ticks=52`) |

Kernel chỉ in actual; `SCAN_EXPECT`/`DEADLINE_EXPECT` nằm trong `scripts/check-week07-hieu.py`
nên nếu kernel đổi thứ tự/chọn sai, script FAIL. Trace: `probe-cpus4.log`.

### 4.3. Kết quả pilot (4 điểm × 5 lượt, CPU4, FCFS)

| Điểm | Merge | Workload | Thời gian (s) | Thông lượng (MiB/s) | Giảm lệnh thiết bị | Lệnh gộp (TB/lượt) | Block gộp (TB/lượt) | max_inflight |
| :--- | :---: | :--- | ---: | ---: | ---: | ---: | ---: | ---: |
| `p0-m0-w0` | off | tuần tự | 1,436 ± 0,028 | 2,787 ± 0,054 | 0,00 % | 0 | 0 | 2 |
| `p0-m1-w0` | **on** | tuần tự | **1,362 ± 0,023** | **2,937 ± 0,050** | **9,52 ± 0,96 %** | 304,4 | 694,4 | 8 |
| `p0-m0-w1` | off | ngẫu nhiên | 1,426 ± 0,028 | 2,806 ± 0,056 | 0,00 % | 0 | 0 | 2 |
| `p0-m1-w1` | **on** | ngẫu nhiên | 1,445 ± 0,019 | 2,769 ± 0,037 | **2,87 ± 0,23 %** | 109,6 | 227,2 | 6 |

- Mỗi lượt: 4096 child = 4 MiB; 5 lượt/điểm trên 5 boot độc lập; 1 boot warm-up bị loại.
- Merge off: `commands = children = 4096` (đúng bất biến); merge on tuần tự: **3706 lệnh**
  (tiết kiệm **390 lệnh/lượt**, tức 9,52 %), trung bình mỗi lệnh gộp mang ~2,3 block.
- `data_sum` và `blocks_hash` của mọi worker khớp mô hình host ở **cả 24 boot** (kể cả
  warm-up) — dữ liệu DMA thật đúng từng byte; không có `errors`, không panic.
- Drain từng lượt: `Q=I=D=X=0`, `free_req=16`, `free_desc=8`, `free_bounce=2` — PASS.

### 4.4. Đọc số liệu: merge giúp gì, không giúp gì

1. **Ít lệnh thiết bị hơn khi đọc tuần tự**: −9,52 ± 0,96 % lệnh (390/4096 lệnh/lượt bị
   loại). Đây là mục tiêu trực tiếp của merge READ (D24): 2–4 block liền kề đi trong một
   lệnh virtio.
2. **Thông lượng tuần tự tăng nhẹ ~5,4 %** (2,937 so với 2,787 MiB/s; độ lệch chuẩn
   ~0,05 nên đây là khác biệt có thể thấy trong pilot), phù hợp việc giảm overhead
   dispatch/IRQ trên mỗi byte.
3. **Đọc ngẫu nhiên hầu như không hưởng lợi** (2,87 % lệnh; thông lượng 2,769 so với
   2,806 MiB/s = −1,3 %, trong nhiễu): block ngẫu nhiên ít liền kề nên ít gộp; chi phí
   fanout/checksum của lệnh gộp không bù được.
4. **Giới hạn vật lý**: 8 descriptor + 2 bounce buffer ⇒ tối đa ~2 lệnh gộp cùng lúc
   (max_inflight 8 child). Merge không làm tăng số I/O song song, chỉ giảm số lệnh.
5. **Ý nghĩa cho kế hoạch**: câu hỏi “gộp READ giảm bao nhiêu lệnh, throughput thay đổi
   ra sao” đã có câu trả lời pilot định lượng; không có bất thường dữ liệu/đường WRITE
   (WRITE không nằm trong pilot — ma trận tuần 8).

### 4.5. Pilot có “đủ dùng” không?

- **Đủ để chốt protocol và đơn vị đo**: mọi trường CSV, timer, fixture, seed, oracle host
  chạy end-to-end 26 boot không lỗi; 20/20 lượt hợp lệ; chênh lệch off/on về số lệnh lớn
  hơn nhiều độ lệch chuẩn (9,52 % so với 0,96 %).
- **Đủ để ước lượng phương sai**: độ lệch chuẩn tương đối của giảm lệnh ~10 % (tuần tự)
  và ~8 % (ngẫu nhiên); thông lượng ~1,5–2 %. Ma trận chính thức nên giữ **≥5 lượt độc
  lập/điểm**; nếu cần siết sai số cho tuyên bố throughput, tăng lên 10 lượt hoặc đo
  paired off/on trong cùng phiên.
- **Chưa đủ để tuyên bố hiệu năng tuyệt đối** (QEMU TCG, cache mode `warm`, chỉ FCFS ×
  2 workload) — đúng phạm vi pilot; ma trận 7 cấu hình × 4 workload, CPU1, queue depth,
  merge cap và stock là việc tuần 8 theo kế hoạch chuyển tiếp.

## 5. Bảng trạng thái tổng (PASS / FAIL / EXPECTED_FAIL / NOT RUN)

| Hạng mục | Trạng thái |
| :--- | :---: |
| Oracle PTO-42 16 ca, CPU1 | **PASS** |
| Oracle PTO-42 16 ca, CPU4 | **PASS** |
| Negative controls N1–N4 (mutant) | **EXPECTED_FAIL** (4/4 bị bắt) |
| Production build/boot sạch merge + hook test | **PASS** |
| M8 kill waiter / EINTR | **NOT RUN** |
| Probe SCAN ở biên | **PASS** |
| Probe tuổi DEADLINE qua switch | **PASS** |
| Pilot 4 điểm × 5 lượt | **PASS** (20/20) |
| Oracle host workload/checksum trên dữ liệu DMA | **PASS** (24/24 boot) |
| Production không lẫn symbol benchmark | **PASS** |
| Benchmark ma trận chính thức (7 cấu hình × 4 workload) | **NOT RUN** — tuần 8 |
| Stress 30 phút (Hoàng, W7-H02) | **NOT RUN** trong báo cáo này |

## 6. Giới hạn và việc còn lại

1. **M8 kill/EINTR = NOT RUN**: `aio_wait` chưa kill-aware (`docs/week03/lifecycle-review.md`
   §5.5); cần thay đổi `kkill`/wakeup + review riêng. Không được ghi M8 là PASS.
2. **PR #16 vẫn Open**: P0 là nghiệm thu trên SHA `1eb9d79` hiện tại. Khi PR được sửa
   (Reliability/Sonar, capacity/fallback) phải chạy lại `test-week07-hieu-oracle` trên SHA
   mới; kết quả này không thay đổi trạng thái Jira/Sonar.
3. **Benchmark chỉ pilot**: chưa có ma trận đầy đủ, chưa có stock, SCAN/DEADLINE benchmark,
   nhiều reader, hỗn hợp đọc/ghi, CPU1 hay latency p50/p95 (tick 100 ms không đủ; cần
   timestamp phân giải cao hơn — ngoài phạm vi pilot).
4. **QEMU TCG**: số tuyệt đối không đại diện phần cứng; chỉ so sánh tương đối trong cùng
   điều kiện.
5. **Stress 30 phút và máy hai**: thuộc Hoàng/W7-H02 và kế hoạch hai máy; Hiếu review cách
   đo và cảnh báo treo theo phân công.
6. **Jira/Drive/Sonar**: phiên này không truy cập được (không credential); báo cáo chỉ
   dựa trên GitHub + repo. Drive w07 cần upload PDF/Markdown/CSV — ngoài phạm vi phiên.

## 7. Tái lập

```bash
git fetch origin
git checkout week7/hieu-oracle-benchmark

# P0: nghiệm thu PTO-42 trên SHA tích hợp (~5-8 phút, 7 build + 7 boot)
make test-week07-hieu-oracle

# P1: probe + pilot benchmark (~3-5 phút, 5 build + 26 boot)
make test-week07-hieu-bench

# Toàn bộ cổng tuần 7 của Hiếu
make test-week07-hieu
```

- Kết quả P0: `results/week07/hieu-oracle/run-<ts>/` (summary + manifest + 7 serial log).
- Kết quả P1: `results/week07/hieu-bench/run-<ts>/` (manifest + 25 serial log + raw CSV);
  raw canonical + biểu đồ: `results/bench/hieu-week07/raw.csv`,
  `results/bench/hieu-week07/throughput-command-reduction.svg`.
- Hướng dẫn từng bước + sự cố: [`../run-on-ubuntu.md`](../run-on-ubuntu.md) §12.

## 8. Đối chiếu tiêu chí kế hoạch tuần 7

| # | Tiêu chí (kế hoạch tuần 7) | Kết quả |
| :---: | :--- | :--- |
| 1 | “Chạy oracle PTO-42 đầy đủ và N1–N4 trên bản tích hợp” | ✅ 16 ca CPU1/4 PASS; 4/4 mutant bị bắt; không dùng `--skip-mutants` |
| 2 | “So lại counters child/command” | ✅ bảng 16 ca + bất biến host kiểm độc lập (`hieu-acceptance.md` §2) |
| 3 | “Lỗi status tiêm và lifecycle cancel, owner, orphan/exit” | ✅ M10 fanout=3; M4 cancel giữa dải; M5 orphan; M6 exit; M7 stale; M-switch có tải |
| 4 | “Ghi M8 kill/EINTR là NOT RUN đến khi có đường kill-aware” | ✅ NOT RUN, có lý do, không tính PASS |
| 5 | “Chốt fixture, seed, workload, timer và trường CSV” | ✅ `benchmark-protocol.md` + hằng số trong script; CSV 15 trường + phụ |
| 6 | “Kiểm thứ tự SCAN ở biên và tuổi DEADLINE bằng expected độc lập” | ✅ 2 probe, expected viết tay trong script host, PASS |
| 7 | “Chạy pilot rồi xác nhận bộ dữ liệu đủ dùng” | ✅ 4 điểm × 5 boot độc lập = 20 lượt; đánh giá độ phân tán §4.5 |
| 8 | Cổng “Lifecycle và oracle” (trang 3, chủ trì Hiếu) | ✅ PASS trên SHA `1eb9d79`; lặp lại khi PR #16 đổi SHA |
| 9 | Hồ sơ bàn giao: GitHub (PR/review, SHA, lệnh kiểm, bảng trạng thái) + log `results/week07/` + CSV/biểu đồ `results/bench/` | ✅ báo cáo này + 2 thư mục evidence + CSV/SVG; PR cần mở từ nhánh (không tự tạo được vì môi trường không có `gh`/token) |

## 9. Change log

| Ngày | Revision | Nội dung |
| :---: | :--- | :--- |
| 2026-12-07 | `1eb9d79` (base PR #16) | P0: chạy lại PTO-42 + N1–N4 trên SHA tích hợp — 16/16 PASS CPU1/4, 56 checksum, 4/4 mutant EXPECTED_FAIL, M8 NOT RUN |
| 2026-12-07 | `d143850` (nhánh Hiếu) | P1: protocol benchmark (fixture/seed/workload/rdtime 10 MHz/CSV), probe SCAN biên + DEADLINE age, pilot 4 điểm × 5 boot độc lập PASS, CSV + biểu đồ |
