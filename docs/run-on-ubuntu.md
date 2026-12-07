# Chạy dự án trên laptop Ubuntu

Tài liệu này là runbook cho **máy Ubuntu thật** (laptop Linux). Toàn bộ lệnh dưới đây
chạy trong terminal Ubuntu, không cần mạng sau bước cài toolchain.

## 0. Điều kiện cần

| Hạng mục | Yêu cầu | Ghi chú |
| --- | --- | --- |
| OS | **Ubuntu 24.04 LTS** (môi trường chuẩn của nhóm) hoặc **26.04 LTS** | 22.04 có QEMU 6.2 < 7.2 → Makefile báo lỗi |
| CPU/RAM | 2 CPU / 2 GB trở lên | `CPUS=4` cần ≥ 4 CPU; QEMU chỉ cấp `-m 128M` nên RAM không cần nhiều |
| Đĩa | ~2 GB trống | toolchain ~1 GB + source/build |
| Quyền | `sudo` (một lần để cài) | build/test không cần root |
| Mạng | lần đầu cài apt + clone repo | sau đó chạy offline được |

## 1. Clone source (đúng commit)

```bash
git clone https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers.git ~/ET4290
cd ~/ET4290

git log --oneline -2          # phải thấy commit base/baseline của nhóm
cat .xv6-commit               # commit xv6 đang pin
git rev-parse HEAD            # ghi hash này vào báo cáo tuần
```

Nên clone vào `~/ET4290` (đường dẫn **không có dấu cách**).

## 2. Cài toolchain

```bash
sudo bash scripts/setup-env.sh
# hoặc tối thiểu: sudo bash scripts/setup-env.sh --minimal
```

Script cài: `build-essential`, `gcc-riscv64-linux-gnu`, `binutils-riscv64-linux-gnu`,
`qemu-system-misc`, `gdb-multiarch`, `bc`, `perl`, `python3`, `clang-format`…
(idempotent — chạy lại vô hại; tự thử IPv4 nếu apt lỗi mạng).


## 3. Kiểm tra môi trường — bước quan trọng nhất

```bash
make env-check
```

Kết quả mẫu (máy dev WSL2 Ubuntu 24.04 — số version trên 26.04 sẽ mới hơn):

```text
== Hệ điều hành ==
  distro: Ubuntu 24.04 LTS
  kernel: 5.15.167.4-microsoft-standard-WSL2
  môi trường: WSL2
  CPU: 6  |  RAM: 7.7Gi

== Pin xv6-riscv ==
  f780d7850765d74cbdcd1fff4b822d8829f7c9bd 2026-10-15 build with -fno-delete-null-pointer-checks
  [ OK ] đã ghi pin xv6 (.xv6-commit)

== Toolchain ==
  [ OK ] make: GNU Make 4.3
  [ OK ] git: git version 2.43.0
  [ OK ] python3: Python 3.12.3
  [ OK ] bc: bc 1.07.1
  [ OK ] perl: v5.38.2
  [ OK ] RISC-V gcc: riscv64-linux-gnu-gcc (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
  [ OK ] QEMU emulator version 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.18)
  [ OK ] QEMU >= 7.2
  [ OK ] gdb-multiarch (debug kernel)
  [ OK ] clang-format (Ubuntu clang-format version 18.1.3)

== Build thử (make -j) ==
  [ OK ] build kernel/kernel + fs.img thành công (272K kernel)

== Boot smoke (QEMU, CPUS=1) ==
  --- [1/1] boot-smoke (CPUS=1) ... PASS (3.6s)
  [ OK ] QEMU boot xv6 và shell trả lời

== MÔI TRƯỜNG SẴN SÀNG (cảnh báo: 0) ==
```

Điều kiện đạt: dòng cuối `MÔI TRƯỜNG SẴN SÀNG` và **không có `[FAIL]`**.
Nếu có `[FAIL]` → xem bảng sự cố ở mục 9.

## 4. Boot thử xv6

```bash
make qemu             # CPUS=3 mặc định
make qemu CPUS=1      # bắt buộc thử cả 1 và 4 theo spec
make qemu CPUS=4
```

Kết quả mẫu trên serial console (bên trong QEMU):

```text
xv6 kernel is booting

init: starting sh
$ echo BOOT_OK
BOOT_OK
$
```

Thoát QEMU: `Ctrl-A` rồi `X`. (Hoặc `bash scripts/run-qemu.sh --timeout 15`
để tự kill sau 15 giây, dùng cho CI/ghi log.)

## 5. Test harness — PASS/FAIL từng case

```bash
make test-fast        # 2 case, ~8 giây
make list-tests       # xem toàn bộ case sẽ chạy
make test             # suite mặc định, ~10–20 phút trên QEMU TCG
```

Kết quả mẫu:

```text
== ET4290 test runner — 2 case ==
   kết quả: /home/<user>/ET4290/results/local/tests-2026-10-21_214921
--- [1/2] boot-smoke (CPUS=1) ... PASS (3.1s)
--- [2/2] shell-fs-cpus3 (CPUS=3) ... PASS (4.1s)

== Kết quả: 2 PASS / 0 FAIL ==
```

Kết quả nằm trong `results/local/<timestamp>/` (`summary.md`, `meta.json`,
`logs/<case>.log`) — **không** commit (đã gitignore).

## 6. Baseline riêng cho máy này (khuyến nghị)

```bash
make baseline         # build sạch + usertests -q CPUS=1/4 + grind 60s ×2
```

Kết quả vào `results/baseline/<timestamp>/`; mất **10–25 phút tùy máy**.
Số liệu **khác máy dev là bình thường** — chỉ so sánh giữa các lần đo cùng máy,
cùng QEMU command line. Giữ lần chạy mới, không ghi đè lần cũ.

> Khi baseline xong: ghi hash commit + version toolchain (trong `meta.json`) vào
> báo cáo tuần để cả nhóm đối chiếu.

## 7. Làm việc hằng ngày

```bash
git pull                          # lấy code mới của nhóm
make env-check                    # nếu vừa pull/đổi tag xv6
make qemu CPUS=4                  # phát triển
make test-fast                    # sau mỗi thay đổi nhỏ (~8s)
make test                         # trước khi commit lớn/PR (~10–20 phút)
make baseline                     # khi cần số liệu so sánh
```

## 8. Quan tâm những gì (quan trọng nhất)

1. **Đúng commit** — ghi `git rev-parse HEAD` + nội dung `.xv6-commit`. Không so
   số liệu giữa hai máy khác commit/toolchain; đó là lỗi hay bị bắt trong báo cáo.
2. **QEMU ≥ 7.2** — Makefile chặn nếu thấp hơn. Ubuntu 22.04 mặc định 6.2 → dùng
   24.04 hoặc 26.04.
3. **Cùng toolchain** — `make env-check` in ra version; chụp lại vào báo cáo tuần
   (T1-05 yêu cầu cả ba lưu git hash, compiler, QEMU, OS).
4. **TCG vs KVM** — laptop Ubuntu có thể có `/dev/kvm`; hiện dùng TCG (như Makefile)
   nên số liệu tuyệt đối phụ thuộc máy. Muốn nhanh hơn có thể tự thêm `-accel kvm`
   khi chạy QEMU thủ công, nhưng **không** trộn cấu hình khi so sánh.
5. **Không commit build artifacts** — `fs.img`, `kernel/kernel`, `*.o`… đã gitignore.
6. **Repo private** — không đưa token/PAT vào log/README; dùng credential helper.
7. **Không sửa để "chạy được trên máy tôi"** — nếu build fail, sửa môi trường
   (cài package/đổi QEMU), không sửa Makefile/source để lách; mọi thay đổi phải qua PR.
8. **Thời gian** — QEMU TCG chậm; đừng bật `make test` rồi đi làm việc khác rồi
   tưởng treo. `usertests -q` ~8–10 phút/cấu hình là bình thường.

## 9. Sự cố thường gặp

| Triệu chứng | Nguyên nhân | Xử lý |
| --- | --- | --- |
| `Couldn't find a riscv64 version of GCC/binutils` | thiếu toolchain | `sudo bash scripts/setup-env.sh` |
| `Need qemu version >= 7.2` | QEMU cũ (Ubuntu 22.04) | nâng lên 24.04/26.04 hoặc cài QEMU mới hơn |
| **`qemu-system-riscv64: not found`** dù `qemu-system-misc` đã cài (Ubuntu **26.04+**) | 26.04 tách binary RISC-V sang gói riêng, `qemu-system-misc` không còn chứa nó | `sudo apt-get install -y qemu-system-riscv` rồi `make env-check` (setup-env.sh mới đã tự thử) |
| `make: bc: No such file or directory` | thiếu `bc` | `sudo apt install bc` |
| `Permission denied` khi clone | chưa đăng nhập GitHub cho repo private | `gh auth login` hoặc SSH key |
| `apt-get update` lỗi mạng/IPv6 | mạng chỉ IPv6 lỗi | script đã tự thử IPv4; hoặc `-o Acquire::ForceIPv4=true` |
| QEMU đứng ở "xv6 kernel is booting" | hiếm: `fs.img` hỏng/CPU ít | `make clean && make`, thử `CPUS=1` |
| `make fmt` lỗi `invalid boolean` | `.clang-format` upstream cần clang-format ≥ 19 | không bắt buộc; trên 26.04 nhiều khả năng đã chạy được |
| Build chậm | QEMU TCG + ít CPU | bình thường; build kernel chỉ ~2–5 giây, chậm là phần QEMU/USERTESTS |
| `results/local` không thấy trong git status | đúng thiết kế | log chạy thử bị gitignore; chỉ `results/baseline` được commit |
| File tài liệu hiển thị lỗi font | file bị lưu sai encoding (mojibake) | chạy `make check-text` để kiểm tra; sửa file bằng UTF-8 |

## 10. Chạy demo để tự kiểm tra / demo GV

```bash
make demo                                 # 6 phần: môi trường → build → boot → test → baseline → hạ tầng
make demo DEMO_ARGS=--no-qemu             # chỉ in thông tin, không chạy QEMU
```

## 11. Kiểm chứng PTO-42 — merge READ + owner/cancel (từng bước)

Mục tiêu: trên **laptop Ubuntu của bạn**, tái lập đúng kết quả nghiệm thu PTO-42:
một lệnh `virtio-blk` đọc 2–4 block liền kề cho nhiều child READ; cancel/orphan/exit
an toàn; oracle độc lập ở host recompute checksum từ fixture; 4 mutant (N1–N4) bị
bắt và được báo `EXPECTED_FAIL`, không phải `PASS`.

### 11.1. Lấy đúng code

```bash
cd ~/ET4290
git fetch origin
git checkout week6/hieu-pto42-oracle     # nhánh PTO-42 (sau khi PR merge: git checkout main)
git log --oneline -3                     # phải thấy merge PTO-41 + commit PTO-42
git status --short                       # rỗng (không có thay đổi dở)
```

### 11.2. Kiểm tra toolchain (một lần)

```bash
sudo bash scripts/setup-env.sh          # nếu chưa cài; idempotent
make env-check                          # in version + build + boot thử
qemu-system-riscv64 --version | head -1 # phải >= 7.2
riscv64-linux-gnu-gcc --version | head -1
python3 --version
```

### 11.3. Xác nhận production tắt merge (10 giây)

```bash
make clean && make -j4
nm kernel/kernel | grep -E 'virtio_disk_try_submit_merged_read|io_accept_selftest|ioq_test_|virtio_test_' \
  || echo "PRODUCTION SACH: khong co hook/merge"
```

Kỳ vọng: build xong và in `PRODUCTION SACH...`. Nếu thấy symbol lạ → production
đang bị lẫn code test, **đừng** nghiệm thu; báo lại nhóm.

### 11.4. Chạy acceptance tự động (1 lệnh, khoảng 6–10 phút)

```bash
make test-week06-hieu
```

Lệnh này (script [`scripts/check-week06-hieu.py`](../scripts/check-week06-hieu.py)):

1. build kernel `IO_ACCEPT_SELFTEST=1`, boot QEMU **CPUS=1** và **CPUS=4** chạy
   16 ca PTO-42 + 8 ca backend PTO-41;
2. build 4 kernel mutant (`EXTRA_CFLAGS=-DIO_ACCEPT_MUTANT_*`) và boot từng cái để
   chứng minh ca tương ứng **bắt được mutant**;
3. build backend-only `IO_MERGE_READ=1` và kiểm symbol (không có hook/selftest);
4. build production, kiểm không lẫn symbol test, boot thử không có output test;
5. cuối cùng luôn rebuild production (kể cả khi lỗi) — cây làm việc về trạng thái sạch.

Mỗi boot dùng **bản copy** `fs.img` (fixture 32 block cuối, cắt 4 block cuối — không
sửa ảnh gốc). Muốn tự chọn thư mục kết quả:

```bash
python3 scripts/check-week06-hieu.py \
  --outdir results/week06/hieu-pto42/run-$(date +%Y%m%d-%H%M%S)
```

### 11.5. Đọc kết quả

```bash
RUN=$(ls -dt results/week06/hieu-pto42/run-* | head -1); echo "$RUN"
cat "$RUN/summary.md"
```

Kỳ vọng dạng:

```text
| accept | 1 | PASS | accept-cpus1.log |
| accept | 4 | PASS | accept-cpus4.log |
| mutant:n1-no-fanout     | 1 | EXPECTED_FAIL | ... |
| mutant:n2-early-free    | 1 | EXPECTED_FAIL | ... |
| mutant:n3-merge-inflight| 1 | EXPECTED_FAIL | ... |
| mutant:n4-wrong-offset  | 1 | EXPECTED_FAIL | ... |
| production | 3 | PASS | production-cpus3.log |
```

Xem chi tiết từng ca:

```bash
grep -E "IO-ACCEPT: (case=|PASS|FAIL|accounting|NOTRUN)" "$RUN/accept-cpus1.log" | head -40
```

Phải thấy **16 dòng `case=... PASS`**, `IO-ACCEPT: PASS failures=0`,
`IO-ACCEPT: accounting ... PASS`, `IO-ACCEPT: NOTRUN M8-kill-waiter ...`, và
`IO-USER-TEST: PASS (rc=0)`. Ca `M9-pool-exhaustion` phải in
`d_merged_blocks=16` + `d_published=4` — bằng chứng 16 READ đi trong 4 lệnh gộp.

### 11.6. Tự kiểm tra oracle và mutant (không tin một chữ `PASS`)

```bash
# Oracle host tự tính FNV-1a từ công thức fixture cho từng child:
grep -c "IO-ACCEPT: child" "$RUN/accept-cpus1.log"
# 4 mutant: mỗi cái phải bị bắt (script đã assert; xem log làm bằng chứng)
for f in "$RUN"/mutant-*.log; do echo "== $f"; grep -E "IO-ACCEPT: (FAIL|ABORT)|panic:" "$f" | head -3; done
```

Kỳ vọng: N1 dừng ở `ABORT ... wait-timeout` hoặc `FAIL` (bỏ fan-out); N2
`panic: free_desc 2` (double-free); N3 `panic: io_started` (merge INFLIGHT); N4
`IO-ACCEPT: FAIL ... child-byte-mismatch` (sai offset slice). Nếu một mutant
**không** bị bắt, script kết thúc exit code 1 — đó là FAIL thật của acceptance.

### 11.7. Hồi quy tối thiểu trước khi báo cáo

```bash
make test-fast                 # smoke boot + shell (~8 giây)
make test-week06-hoang         # backend PTO-41 trên cùng code (tùy chọn)
make test-week04-hoang         # hồi quy policy/switch tuần 4 (~vài phút)
make clean && make -j4         # chắc chắn quay lại production
```

### 11.8. Lưu bằng chứng (để nộp / đối chiếu máy hai)

```bash
RUN=$(ls -dt results/week06/hieu-pto42/run-* | head -1)
git rev-parse HEAD > "$RUN/identity.txt"
uname -a >> "$RUN/identity.txt"
lscpu | head -20 >> "$RUN/identity.txt"
qemu-system-riscv64 --version | head -1 >> "$RUN/identity.txt"
riscv64-linux-gnu-gcc --version | head -1 >> "$RUN/identity.txt"
```

Tối thiểu cần giữ: `summary.md`, `manifest.json`, serial logs, `identity.txt`.

### 11.9. Sự cố riêng của PTO-42

| Triệu chứng | Nguyên nhân | Xử lý |
| --- | --- | --- |
| `File exists: results/.../run-...` | chạy lại cùng phút | dùng `--outdir` mới |
| Chạy 10–20 phút mới xong | build sạch 7 lượt trên ổ chậm (WSL `/mnt/e`) | bình thường; repo trên ext4 nhanh hơn; **đừng Ctrl-C** giữa build (script tự restore production trong `finally`) |
| `mutant ... NOT detected` | acceptance suite bỏ sót mutant | FAIL thật: xem `mutant-*.log`, ghi rõ case nào không FAIL trước khi báo nhóm |
| `IO-ACCEPT: ABORT case=... wait-timeout` | child không hoàn tất (kernel/mutant lỗi) | lưu serial log; thường chỉ gặp ở mutant N1 |
| `IO-ACCEPT: FAIL ... child-byte-mismatch` ở build **accept** | sai byte thật (không phải mutant) | dừng, báo bug: oracle + kernel mismatch |
| `IO-ACCEPT:` không xuất hiện trong log accept | boot sai cờ | kiểm tra log build `IO_ACCEPT_SELFTEST=1`; xóa build cũ bằng `make clean` |
| `fs.img: no such file` | chưa build | `make -j4` trước, hoặc để script tự build |

> **M8 (kill waiter) là `NOT RUN`** trong revision này: `aio_wait` chưa kill-aware
> (xem `docs/week03/lifecycle-review.md` §5.5), nên không có gì để chứng minh.
> Không được ghi M8 là PASS. Các giới hạn khác: xem `docs/week06/hieu-pto42.md` §6.

## 12. Cổng tuần 7 của Hiếu — nghiệm thu SHA tích hợp + benchmark pilot

Mục tiêu: trên **laptop Ubuntu của bạn**, chạy đúng hai phần việc P0/P1 của Hiếu trong
kế hoạch tuần 7 ([`plan/04_...pdf`](plan/04_Ke_hoach_nhom_tuan_7_30-11_den_06-12-2026.pdf)):
(1) nghiệm thu PTO-42 đầy đủ + N1–N4 trên **SHA tích hợp** (queue PTO-40 + backend
PTO-41 + oracle PTO-42); (2) protocol đo + pilot benchmark READ gộp.

### 12.1. Lấy đúng code

```bash
cd ~/ET4290
git fetch origin
git checkout week7/hieu-oracle-benchmark    # base = head PR #16 (1eb9d79) + commit tuần 7
git log --oneline -5
git status --short                          # rỗng
```

SHA nền dùng cho evidence tuần 7 là `1eb9d79` (head nhánh PR #16). PR #16 vẫn **Open**;
nếu PR được sửa (Reliability/Sonar, capacity/fallback) phải chạy lại §12.2 trên SHA mới.

### 12.2. P0 — nghiệm thu PTO-42 trên SHA tích hợp (~5–8 phút)

```bash
make test-week07-hieu-oracle
# = python3 scripts/check-week06-hieu.py --outdir results/week07/hieu-oracle/run-<ts>
```

Giống §11.4 nhưng ghi evidence vào `results/week07/hieu-oracle/run-<ts>/`. Kỳ vọng:
16/16 ca PASS trên CPU1 và CPU4, 4/4 mutant `EXPECTED_FAIL`, production build/boot sạch,
M8 ghi `NOT RUN`. Chi tiết counter child/command trên SHA tích hợp: xem
[`week07/hieu-acceptance.md`](week07/hieu-acceptance.md) §2.

### 12.3. P1 — protocol + pilot benchmark (~3–5 phút)

```bash
make test-week07-hieu-bench
# = python3 scripts/check-week07-hieu.py --outdir results/week07/hieu-bench/run-<ts>
```

Script làm 3 việc, dùng **bản copy** `fs.img` (fixture 32 block cuối 1968–1999):

1. boot probe: kiểm **SCAN ở biên** (thứ tự dispatch + event biên, không READ giả) và
   **tuổi DEADLINE giữ qua đổi policy** (A cũ dispatch trước với `EXPIRED`, tuổi ≥ 50 tick);
2. 4 điểm pilot FCFS × merge off/on × tuần tự/ngẫu nhiên: mỗi điểm 1 build + **6 boot
   CPU4 độc lập** (1 boot warm-up bị loại + 5 lượt đo), 4 reader × outstanding 4,
   1024 READ/reader/lượt; host tự tính lại block/checksum FNV-1a dữ liệu DMA, bất biến
   command/child, MiB/s, tỉ lệ giảm lệnh;
3. build production cuối và assert không có symbol test/bench.

Output: `results/week07/hieu-bench/run-<ts>/` (serial log, `manifest.json`, `summary.md`,
`raw.csv`) và `results/bench/hieu-week07/raw.csv` + `throughput-command-reduction.svg`.

### 12.4. Đọc kết quả và kiểm độc lập (đừng chỉ tin `PASS`)

```bash
RUN=$(ls -dt results/week07/hieu-bench/run-* | head -1); echo "$RUN"
cat "$RUN/summary.md"
grep -E "IO-BENCH: (probe=|config|PASS|FAIL|drain)" "$RUN/probe-cpus4.log" | head -20
grep -E "IO-BENCH: run" "$RUN"/pilot-*-boot*-cpus4.log | wc -l   # 4 điểm x 6 boot (1 warm-up)
head -3 results/bench/hieu-week07/raw.csv                  # 15 trường tối thiểu + phụ
```

Host đã assert: `blocks_hash` và `data_sum` khớp mô hình Python; merge tắt thì
`commands == children`; merge bật thì `children = single_commands + merged_blocks`;
mỗi lượt `Q=I=D=X=0`, `free_req=16`, `free_desc=8`, `free_bounce=2`; không panic.

### 12.5. Toàn bộ cổng tuần 7 của Hiếu (một lệnh)

```bash
make test-week07-hieu        # = oracle (~5-8') + bench (~3-5') + production restore
```

Sau khi chạy xong cây làm việc ở **production build**. Evidence nằm trong
`results/week07/hieu-oracle/` và `results/week07/hieu-bench/`.

### 12.6. Sự cố riêng của cổng tuần 7

| Triệu chứng | Nguyên nhân | Xử lý |
| --- | --- | --- |
| `fatal: ... make ... returned non-zero` khi build probe | build bẩn do đổi `EXTRA_CFLAGS` mà không `make clean` | script luôn `make clean` mỗi build; nếu tự chạy tay thì `make clean` trước |
| `IO-BENCH: FAIL probe deadline age` | chờ chưa đủ 50 tick (5 s) hoặc switch làm reset tuổi (bug) | xem `probe-cpus4.log`; age phải ≥ 50, epoch 4 |
| `blocks_hash ... != oracle` | workload đổi mà host chưa cập nhật (seed/công thức) | sửa hằng số trong `scripts/check-week07-hieu.py` cùng lúc với kernel |
| `data_sum ... != oracle` | byte DMA sai thật (không phải nhiễu đo) | **FAIL thật**: dừng, lưu serial log + SHA, báo nhóm |
| `production chứa symbol test` | build production bị dính cờ test | script assert exit 1; chạy `make clean && make -j4` rồi kiểm `nm kernel/kernel` |
| Pilot chạy lâu hơn 3 phút | `/mnt/e` chậm hoặc QEMU TCG tải nặng | bình thường; **đừng Ctrl-C** giữa lúc build (script tự rebuild production trong `finally`) |

> Pilot chỉ là **pilot**: 20 lượt đo hợp lệ để chốt protocol và ước lượng độ phân tán.
> Ma trận chính thức (7 cấu hình × 4 workload × 5+ lượt, thêm CPU1/queue-depth) là việc
> tuần 8 theo kế hoạch chuyển tiếp 07–09/12. Xem [`week07/benchmark-protocol.md`](week07/benchmark-protocol.md) §10.

