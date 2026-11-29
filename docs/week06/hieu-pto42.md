# PTO-42 — Nghiệm thu merge READ và lifecycle bằng oracle độc lập + negative control

| Hạng mục | Giá trị |
| :--- | :--- |
| Card | **PTO-42** — tuần 6, tương ứng **W6-I02** *“Oracle độc lập, error path và negative controls”* trong [kế hoạch 23–29/11/2026](../plan/03_Tien_do_va_ke_hoach_tuan_6_23-29-11-2026.pdf) |
| Người thực hiện | **Phạm Trung Hiếu (20233402)** |
| Nhánh làm việc | `week6/hieu-pto42-oracle` |
| Nền code | `origin/main` `43cc544` + merge nhánh PTO-41 `week6/hoang-pto41-multi-block-dma` (`54ae98b`) |
| Ngày chốt | 29/11/2026 |
| Kết quả chính | **PASS** 16/16 ca trên CPU1 và CPU4; **4/4 mutant bị bắt (EXPECTED_FAIL)**; production build PASS và không lẫn code test; **M8 NOT RUN** (lý do ở §6) |
| Evidence | `results/week06/hieu-pto42/run-20261129-103610/` (serial logs + `manifest.json` + `summary.md`) |

> **Cách xác định phạm vi card (minh bạch).** Phiên này **không truy cập được Jira**
> (không có credential trong môi trường), nên không đọc/không sửa nội dung card.
> Phạm vi PTO-42 được đối chiếu từ hai nguồn công khai trong repo:
> (1) kế hoạch tuần 6 — W6-I02 (chạy checklist M1–M10, thêm mutant, oracle độc lập,
> PASS/EXPECTED_FAIL/NOT RUN); (2) mô tả của PTO-41
> ([`hoang-pto41.md`](hoang-pto41.md)): *“PTO-42 sẽ dùng oracle của nhóm để nghiệm thu
> nhánh ghép”*. Vì vậy báo cáo này gọi đúng tên công việc là **nghiệm thu nhánh ghép
> bằng oracle + negative control**, không tuyên bố thay đổi trạng thái Jira.

---

## 1. PTO-42 yêu cầu gì (một đoạn)

Chuyển checklist nghiệm thu merge READ đã chốt ở tuần 5
([`../week05/merge-owner-cancel.md`](../week05/merge-owner-cancel.md) §9) thành **ca tự
động** trên CPU1/CPU4: gộp 2–4 block liền kề thành **một lệnh thiết bị**, kiểm
**checksum từng child**; cancel/orphan/exit/stale/pool-exhaustion/device-error phải an
toàn; thêm **mutant** (bỏ fan-out, double-free, merge INFLIGHT, sai offset) và chứng
minh ca tương ứng **bắt được** mutant; báo cáo tách bạch **PASS / EXPECTED_FAIL /
NOT RUN**, kèm **counter theo child và theo command**; cuối cùng phải **restore ảnh
test** và **production build PASS không lẫn hook**.

## 2. Việc đã làm — bức tranh trong một phút

Nhánh nghiệm thu gồm **bốn lớp**, tất cả cùng một revision:

1. **Nhánh ghép code**: `origin/main` + nhánh PTO-41 (một lệnh virtio-blk đọc nhiều
   block, fan-out completion từng child). Đây là “nhánh ghép” cần nghiệm thu.
2. **Planner merge phía dispatcher (reference, chỉ bật trong build test)** — cần có để
   hành vi *quan sát được* đúng như card yêu cầu: chọn anchor theo policy hiện tại
   (FCFS/SCAN/DEADLINE), gom 2–4 READ **QUEUED liền kề** (append trước, prepend sau),
   giới hạn 4 block/`FSSIZE`, **fallback single** khi thiếu bounce/descriptor hoặc
   không gộp được; một **command counter** tách khỏi counter child.
   *Lưu ý: PTO-40 (queue merge production) là card riêng của Lợi; phần planner ở đây là
   bản tham chiếu tối thiểu phục vụ nghiệm thu, không thay thế PTO-40.*
3. **Lifecycle W6-I01** (phần Hiếu phụ trách, cần cho M4–M7): `owner_pid` + kiểm owner
   (`IO_EPERM`), `aio_cancel` (chỉ QUEUED), `aio_abandon`, `io_owner_exit` gọi từ
   `kexit()`, cờ `ORPHAN` — **không free slot/bounce/descriptor khi DMA còn chạy**,
   auto-free đúng một lần ở completion; handle cũ trả `ENOENT`.
4. **Bộ nghiệm thu PTO-42**: kernel selftest 16 ca (`M1`–`M7`, `M9`–`M10`, ba policy,
   switch có tải, guard N3) + **oracle độc lập ở host** (Python tự tính checksum và
   mô hình counter, không lấy output kernel làm đáp án) + **4 mutant** build riêng.

## 3. Thay đổi kỹ thuật (file → nội dung → lý do)

| File | Thay đổi | Lý do / contract |
| :--- | :--- | :--- |
| `kernel/io_request.h` | Thêm `IO_EPERM`, `IO_ECANCELED`; `owner_pid`/`flags` (append); counter `canceled/orphan_reclaimed/owner_denied`, driver `merged_reaped/fanout_errors`; `ioq_trace_ev.start/nblocks`; `io_snapshot` thêm counter command/lifecycle; khai báo `aio_cancel/aio_abandon/io_owner_exit`; hook test | D18 (trace một event/lệnh), D23 (counter mở rộng), W3-I01 §5.3 — append-only, không đổi offset field cũ |
| `kernel/io_request.c` | Owner check cho 4 API public; gom logic free slot (`io_slot_free_locked`); `aio_cancel`, `aio_abandon`, `io_owner_exit`; ORPHAN auto-free tại completion; snapshot điền counter mới | W3-I01 §5.3–§5.8; bất biến `S=Q+I+C+E`, `C+E=R+D+X` vẫn đúng |
| `kernel/io_queue.c` | `merge_group_locked()` + `commit_dispatch_locked()`; command counter; hook `ioq_test_set_merge/hold_dispatch/kick` | Hành vi merge quan sát được; mặc định **tắt** nên FCFS/SCAN/DEADLINE giữ nguyên khi không test |
| `kernel/virtio_disk.c` | Counter `merged_reaped`, `fanout_errors`; completion tương thích ORPHAN; hook mutant (chỉ build test, không ship) | Bằng chứng một lệnh/lệnh gộp + fan-out lỗi |
| `kernel/proc.c` | `kexit()` gọi `io_owner_exit(p->pid)` **trước** `p->lock` | W3-I01 §5.6 — đúng thứ tự khóa, không free INFLIGHT sớm |
| `kernel/io_accept_test.c` *(mới)* | 16 ca nghiệm thu + in marker `IO-ACCEPT:` có số liệu actual | Bộ ca tự động; host đọc actual để so với oracle |
| `scripts/check-week06-hieu.py` *(mới)* | Oracle host: tự tính FNV-1a từ công thức fixture, mô hình counter kỳ vọng, build + boot CPU1/4, build 4 mutant, kiểm production sạch | Oracle độc lập + negative control + tái lập một lệnh |
| `Makefile`, `mk/project.mk` | `IO_ACCEPT_SELFTEST=1` (build test) và target `make test-week06-hieu` | Không ảnh hưởng build production |
| `docs/run-on-ubuntu.md` | Mục **§11** hướng dẫn từng bước kiểm chứng PTO-42 trên laptop Ubuntu | Yêu cầu của người dùng |

## 4. Kết quả chạy (evidence)

**Revision chạy:** `b668008` (commit PTO-42 trên nhánh `week6/hieu-pto42-oracle`, nền
merge PTO-41 `7670a4e`); **working tree sạch** — `manifest.json` ghi `dirty: ""`.
**Máy:** WSL2 Ubuntu 24.04, `riscv64-linux-gnu-` GCC 13.3.0, **QEMU 8.2.2**; CPUS 1
và 4. Lệnh:

```bash
python3 scripts/check-week06-hieu.py --outdir results/week06/hieu-pto42/run-20261129-103610
```

### 4.1. Ca merge + lifecycle (CPU1 và CPU4 giống nhau)

| Ca | Nội dung | Thiết bị (commands) | Lệnh gộp (merged) | Block gộp | Child DONE | Ghi chú |
| :--- | :--- | ---: | ---: | ---: | ---: | :--- |
| `M1-append-2` | 2 block liền kề | 1 | 1 | 2 | 2 | 1 avail/used entry cho 2 child |
| `M1-append-3` | 3 block liền kề | 1 | 1 | 3 | 3 | |
| `M1-append-4` | 4 block liền kề | 1 | 1 | 4 | 4 | giới hạn 4 block |
| `M2-prepend-4` | submit ngược (1982→1979) | 1 | 1 | 4 | 4 | planner **prepend** 1979..1981 vào anchor 1982 |
| `M3-overflow-5` | 5 block liền kề | 2 | 1 | 4 | 5 | 4 gộp + 1 single, không đọc sai |
| `M3-capacity-edge-3` | 3 block cuối vùng đọc được (1993–1995) | 1 | 1 | 3 | 3 | không vượt biên ảnh |
| `M4-cancel-queued` | 4 block, cancel child giữa (1987) | 2 | 1 | 2 | 3 | child bị hủy **không** dispatch; dải tách 2+1 |
| `M5-orphan-inflight` | owner exit khi lệnh 4 block INFLIGHT | 1 | 1 | 4 | 4 | `orphan_reclaimed=4`, auto-free sau DMA thật |
| `M6-exit-queued` | owner exit khi 4 READ còn QUEUED | 0 | 0 | 0 | 0 | `canceled=4`, không lệnh nào tới thiết bị |
| `M7-stale-handle` | release rồi poll/release/cancel lại | 1 | 0 | 0 | 1 | tất cả trả `ENOENT`, release đúng 1 lần |
| `M-policy-deadline-4` | merge dưới DEADLINE | 1 | 1 | 4 | 4 | |
| `M-policy-scan-4` | merge dưới SCAN | 1 | 1 | 4 | 4 | head SCAN = block cuối dải (1978) |
| `M-switch-under-load-5` | switch FCFS→SCAN khi Q>0, I>0 | 2 | 2 | 5 | 5 | epoch +1, không mất child |
| `M10-device-error-3` | lệnh 3 block trả status lỗi | 1 | 1 | 3 | 0 | cả 3 child `EIO`, `fanout_errors=3`, không DONE giả |
| `M9-pool-exhaustion` | 16 READ liền kề (đầy pool), submit 17 trả `EAGAIN` | 4 | 4 | 16 | 16 | **16 READ = 4 lệnh gộp**, drain `free_req=16` |
| `N3-refuse-inflight` | driver từ chối gộp child đang INFLIGHT | 1 | 1 | 2 | 2 | trả `IO_EINVAL`, trạng thái không đổi |

Mỗi ca còn có dòng `IO-ACCEPT: case=...` với đầy đủ delta counter
(`d_published`, `d_reaped`, `d_merged_blocks`, …), `free_req=16`, `free_desc=8`,
`free_bounce=2`. Toàn bộ 56 checksum child do **host tự tính lại** từ công thức
fixture (`byte = block*17 + i*31 + (i//256)*7`) — không dùng output kernel làm đáp án.

Kết thúc suite:

```text
IO-ACCEPT: accounting submitted=98 completed=81 errors=17 released=98
           canceled=6 orphan=4 fanout=11 free_req=16 free_desc=8 free_bounce=2 PASS
IO-ACCEPT: NOTRUN M8-kill-waiter reason=aio_wait-not-kill-aware
IO-ACCEPT: PASS failures=0
IO-USER-TEST: PASS (rc=0)
```

`fanout=11` = 8 child lỗi từ 2 ca device-error của PTO-41 + 3 child của M10.
Bất biến cuối: `S = C + E = R = 98`, mọi gauge về 0, `free_desc=8`, bounce đủ 2.

### 4.2. Negative control (mutant)

| Mutant | Ý định “phá code” | Ca bắt được | Bằng chứng trong log |
| :--- | :--- | :--- | :--- |
| `n1-no-fanout` | completion chỉ trả child đầu, bỏ fan-out | ca merge đầu tiên | QEMU treo/không có marker PASS ⇒ **timeout = FAIL** (đúng quy tắc “thiếu marker PASS là FAIL”) |
| `n2-early-free` | free descriptor chain hai lần | ca merge đầu tiên | `panic: free_desc 2` |
| `n3-merge-inflight` | bỏ guard “chỉ QUEUED được gộp” | `N3-refuse-inflight` | `panic: io_started` |
| `n4-wrong-offset` | copy sai offset slice từ bounce buffer | ca merge đầu tiên | `IO-MERGE: FAIL child block bytes` → `panic` |

Cả 4 mutant được host ghi `EXPECTED_FAIL` (không cộng vào PASS). Nếu một mutant
không bị bắt, script kết thúc **exit 1** — đã kiểm tra bằng cách assert trong script.

### 4.3. Production và hồi quy

| Hạng mục | Kết quả | Evidence |
| :--- | :---: | :--- |
| `accept` CPU1 / CPU4 | **PASS** (16/16 ca, 56 checksum) | `accept-cpus1.log`, `accept-cpus4.log` |
| Production build: không có `virtio_disk_try_submit_merged_read`, `io_accept_selftest`, `ioq_test_*`, `virtio_test_*` | **PASS** | `manifest.json` §builds.production, `production-cpus3.log` |
| Production boot không chạy test | **PASS** | `production-cpus3.log` |
| Backend-only build `IO_MERGE_READ=1`: có backend, không hook test | **PASS** | `build-backend.log` |
| Hồi quy PTO-41 (`make test-week06-hoang`) | **PASS** CPU1/4, backend, production | `../hoang-pto41/verify-20261129-103349/` |
| Smoke harness (`make test-fast`) | **2 PASS / 0 FAIL** | chạy local, không commit (`results/local/`) |

## 5. Oracle độc lập hoạt động thế nào (giải thích dễ hiểu)

1. **Fixture**: host ghi pattern xác định vào 32 block cuối **bản copy** `fs.img`
   (`byte = block*17 + i*31 + (i>>8)*7`), cắt 4 block cuối của bản copy (để PTO-41 có
   ca device-error thật); **không sửa `fs.img` gốc** — script kiểm SHA sau khi boot.
2. **Kernel chỉ in “actual”** (`IO-ACCEPT: child ... fnv1a=...`, counter delta). Kernel
   cũng tự kiểm byte, nhưng quyết định PASS/FAIL của acceptance nằm ở host.
3. **Host tự tính “expected”**: FNV-1a từng child từ công thức fixture; mô hình
   counter kỳ vọng viết tay theo spec (`CASES` trong script). Nếu kernel in PASS mà
   số/checksum sai → host FAIL. Ngược lại, nếu thiếu marker, timeout, panic →
   FAIL/EXPECTED_FAIL tương ứng.
4. **Mutation testing**: bật `EXTRA_CFLAGS=-DIO_ACCEPT_MUTANT_*` để phá đúng một hành
   vi; chạy lại toàn bộ ca; host **yêu cầu** phải thấy failure ⇒ nếu vẫn PASS nghĩa là
   test yếu.

## 6. Giới hạn và việc còn lại (đọc trước khi nghiệm thu)

1. **M8 (kill waiter/EINTR) = NOT RUN.** `aio_wait` chưa kill-aware (thiết kế
   [`../week03/lifecycle-review.md`](../week03/lifecycle-review.md) §5.5); cần thay đổi
   `kkill`/wakeup và review riêng. Không được ghi M8 là PASS.
2. **Production chưa bật merge.** Planner merge trong nhánh này là **reference
   test-only** (`q.merge` mặc định 0, không có trong build production). PTO-40 (Lợi)
   vẫn là card implementation production; khi PTO-40 đổi cách hình thành command
   (ví dụ tạo `merge_cmd` lúc submit), phải chạy lại đúng bộ oracle này và map lại
   counter (kỳ vọng `commands_created` khác đi).
3. **M10 dùng mock status injection** (`virtio_test_status`) để tạo lỗi thiết bị; ca
   device-error **thật** (đọc vượt capacity QEMU) nằm ở harness PTO-41. Không gộp hai
   loại bằng chứng này thành một.
4. **SCAN merge** mới kiểm bất biến (1 command, checksum, head cuối dải), chưa kiểm
   đầy đủ lý thuyết chọn SCAN khi merge — dành cho protocol/đo tuần 7.
5. **Không có số liệu hiệu năng.** Tick ~100 ms; báo cáo này không kết luận p99/thông
   lượng. Benchmark ≥5 lần/điểm + stress 30 phút là việc tuần 7.
6. **Máy hai (W6-H03) chưa chạy.** Kết quả trên là host dev; cần chạy lại trên laptop
   Ubuntu vật lý cùng SHA — hướng dẫn từng bước ở
   [`../run-on-ubuntu.md`](../run-on-ubuntu.md) §11.
7. **Review bắt buộc trước merge main:** Hoàng review DMA/IRQ/bounce; Lợi review
   queue/ordering/policy; Hiếu review lifecycle/accounting. Báo cáo này chưa thay thế
   review của hai bạn.
8. **Không truy cập Jira** trong phiên này: không đổi trạng thái/comment card; nhóm
   tự cập nhật sau review.

## 7. Tái lập

- **Trên laptop Ubuntu (từng bước, có cả troubleshooting):**
  [`../run-on-ubuntu.md`](../run-on-ubuntu.md) **§11**.
- Một lệnh: `make test-week06-hieu` (≈6–10 phút, 7 build + 7 boot).
- Hoặc tự đặt thư mục kết quả:

  ```bash
  python3 scripts/check-week06-hieu.py \
    --outdir results/week06/hieu-pto42/run-$(date +%Y%m%d-%H%M%S)
  ```

- Code bắt buộc trước khi nghiệm thu: `make clean && make -j4` (production) rồi
  `make test-fast` phải 2/2 PASS. Kết quả mẫu:
  `results/week06/hieu-pto42/run-20261129-103610/`.

## 8. Đối chiếu tiêu chí nghiệm thu W6-I02 / PTO-42

| # | Tiêu chí (kế hoạch tuần 6) | Kết quả |
| :---: | :--- | :--- |
| 1 | Chuyển M1–M10 (và N1–N4) thành ca tự động CPU1/4 | ✅ 16 ca tự động, CPU1 + CPU4 PASS; M8 ghi **NOT RUN** có lý do |
| 2 | Kiểm checksum đủ từng child | ✅ 56 checksum do host tự tính; kernel chỉ in actual |
| 3 | Mutant: sai offset, bỏ fan-out, free sớm/double-free, merge INFLIGHT | ✅ 4 mutant, cả 4 bị bắt (`EXPECTED_FAIL`) |
| 4 | Log expected/actual, summary PASS / EXPECTED_FAIL / NOT RUN | ✅ `summary.md` + `manifest.json` + serial logs |
| 5 | Counter theo child **và** theo command | ✅ `dispatched` theo child; `commands_*`, `merged_*`, `fanout_errors` theo command |
| 6 | Timeout/thiếu marker = FAIL | ✅ N1 chứng minh quy tắc timeout ⇒ FAIL; host kiểm marker bắt buộc |
| 7 | Không partial-success giả | ✅ M10: 3 child `EIO`, `aio_data()==NULL`, completed=0 |
| 8 | Restore ảnh test + production PASS | ✅ boot dùng bản copy, SHA `fs.img` gốc giữ nguyên; production boot PASS, không hook |
| 9 | Mock và READ thật báo riêng; không dùng mock thay DMA acceptance | ✅ merge cases chạy real QEMU DMA; M10 ghi rõ mock injection; PTO-41 có device-error thật |

## 9. Change log

| Ngày | Revision | Nội dung |
| :---: | :--- | :--- |
| 2026-11-29 | `week6/hieu-pto42-oracle` (nền merge PTO-41) | Queue merge planner (test-gated), lifecycle owner/cancel/exit, counter command, selftest 16 ca, oracle host + 4 mutant, runbook Ubuntu §11, evidence PASS CPU1/4 |
