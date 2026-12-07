# Nghiệm thu PTO-42 trên SHA tích hợp — W7-I01 (P0)

| Hạng mục | Giá trị |
| :--- | :--- |
| Việc | **P0 của Hiếu, kế hoạch tuần 7** — “Nghiệm thu đúng SHA. Chạy oracle PTO-42 đầy đủ và N1–N4 trên bản tích hợp. So lại counters child/command, lỗi status tiêm và lifecycle cancel, owner, orphan/exit. Ghi M8 kill/EINTR là NOT RUN.” |
| Người thực hiện | **Phạm Trung Hiếu (20233402)** |
| Nhánh làm việc | `week7/hieu-oracle-benchmark` (base = head PR #16) |
| SHA nền (SHA tích hợp) | `1eb9d7937195c24e92a42501ef319a1214542911` — head nhánh `week6/loi-pto40-queue` (PR #16): **queue PTO-40 + backend PTO-41 + oracle/lifecycle PTO-42 + giới hạn capacity tuần 7**; main `52c8f74` đã merge vào nhánh PR |
| Ngày chạy | 07/12/2026 (ngày chốt lỗi/chạy lại gate theo kế hoạch tuần 7 trang 4) |
| Kết quả | **PASS** 16/16 ca trên CPU1 và CPU4, 56 checksum child do host tự tính; **4/4 mutant EXPECTED_FAIL**; production build/boot sạch; **M8 NOT RUN** |
| Evidence | [`results/week07/hieu-oracle/run-20261207-2114/`](../../results/week07/hieu-oracle/run-20261207-2114/summary.md) — 7 serial log + `manifest.json` + `summary.md` + `source.patch` |

> **Vì sao nghiệm thu trên nhánh PR #16 chứ không phải `main`?** Kế hoạch tuần 7 (trang 1)
> yêu cầu “chốt một SHA có queue PTO-40, backend PTO-41 và oracle PTO-42” và chạy nghiệm
> thu trên SHA đó. Tại thời điểm chạy, PR #16 (PTO-40) còn **Open**; head nhánh PR là bản
> duy nhất có đủ ba thành phần đã ghép main. Kết quả này là cổng “Lifecycle và oracle”
> (kế hoạch trang 3) cho SHA tích hợp, không thay đổi trạng thái Jira/Sonar.

## 1. Kết quả PASS / EXPECTED_FAIL / NOT RUN

| Hạng mục | Kết quả | Log |
| :--- | :---: | :--- |
| Oracle PTO-42, CPU1 (16 ca, 56 checksum child) | **PASS** | `accept-cpus1.log` |
| Oracle PTO-42, CPU4 (16 ca, 56 checksum child) | **PASS** | `accept-cpus4.log` |
| Mutant N1 `no-fanout` | **EXPECTED_FAIL** (detected: missing-pass) | `mutant-n1-no-fanout-cpus1.log` |
| Mutant N2 `early-free` | **EXPECTED_FAIL** (detected: panic) | `mutant-n2-early-free-cpus1.log` |
| Mutant N3 `merge-inflight` | **EXPECTED_FAIL** (detected: panic) | `mutant-n3-merge-inflight-cpus1.log` |
| Mutant N4 `wrong-offset` | **EXPECTED_FAIL** (detected: panic) | `mutant-n4-wrong-offset-cpus1.log` |
| Backend-only build `IO_MERGE_READ=1` có backend, không hook test | **PASS** | `build-backend.log` |
| Production build/boot: không merge, không hook test, không output test | **PASS** | `build-production.log`, `production-cpus3.log` |
| **M8 kill/EINTR** | **NOT RUN** — `aio_wait` chưa kill-aware (M8 giữ riêng, không tính PASS) | marker trong `accept-cpus1.log` |

Kết thúc suite (giống bản tuần 6, cùng mô hình oracle):

```text
IO-ACCEPT: accounting submitted=98 completed=81 errors=17 released=98 canceled=6 orphan=4
           fanout=11 free_req=16 free_desc=8 free_bounce=2 PASS
IO-ACCEPT: NOTRUN M8-kill-waiter reason=aio_wait-not-kill-aware
IO-ACCEPT: PASS failures=0
IO-USER-TEST: PASS (rc=0)
```

## 2. Counters child/command so lại trên SHA tích hợp

Đây là phần P0 yêu cầu “so lại counters child/command”. Với queue PTO-40, đơn vị hàng đợi
là **command** (1–4 child liền kề), nên `d_commands` là số lệnh thiết bị còn `d_submitted`
là số child. Trích từ `accept-cpus1.log` (CPU4 giống hệt):

| Ca | Child (submit/done/err) | Lệnh thiết bị | Lệnh gộp | Block gộp | avail/used |
| :--- | :---: | ---: | ---: | ---: | ---: |
| `M1-append-2` | 2/2/0 | 1 | 1 | 2 | 1/1 |
| `M1-append-3` | 3/3/0 | 1 | 1 | 3 | 1/1 |
| `M1-append-4` | 4/4/0 | 1 | 1 | 4 | 1/1 |
| `M2-prepend-4` | 4/4/0 | 1 | 1 | 4 | 1/1 |
| `M3-overflow-5` | 5/5/0 | 2 | 1 | 4 | 2/2 |
| `M3-capacity-edge-3` | 3/3/0 | 1 | 1 | 3 | 1/1 |
| `M4-cancel-queued` | 4/3/1 | 2 | 1 | 2 | 2/2 |
| `M5-orphan-inflight` | 4/4/0 | 1 | 1 | 4 | 1/1 |
| `M6-exit-queued` | 4/0/4 | 0 | 0 | 0 | 0/0 |
| `M7-stale-handle` | 1/1/0 | 1 | 0 | 0 | 1/1 |
| `M-policy-deadline-4` | 4/4/0 | 1 | 1 | 4 | 1/1 |
| `M-policy-scan-4` | 4/4/0 | 1 | 1 | 4 | 1/1 |
| `M-switch-under-load-5` | 5/5/0 | 2 | 2 | 5 | 2/2 |
| `M10-device-error-3` | 3/0/3 | 1 | 1 | 3 | 1/1 |
| `M9-pool-exhaustion` | 16/16/0 | 4 | 4 | 16 | 4/4 |
| `N3-refuse-inflight` | 3/2/1 | 1 | 1 | 2 | 1/1 |
| **Tổng riêng bộ PTO-42** | **69** | **21** | **18** | — | — |

Bất biến được host kiểm (không tin output kernel):

- `d_commands = d_merged_cmds + single_cmds`; `d_submitted = single_cmds + d_merged_blocks`
  đúng cho mọi ca.
- `M9`: 16 READ đi trong **4 lệnh gộp** (4 block/lệnh) — 1 avail + 1 used entry cho mỗi lệnh.
- `M3-overflow-5`: 5 block → 1 lệnh gộp 4 + 1 READ đơn = 2 lệnh.
- `M10`: 3 child `EIO`, `fanout_errors=3`, không có DONE giả.
- `S = C + E = R = 98`, `Q=I=D=X=0`, `free_req=16`, `free_desc=8`, `free_bounce=2`.

## 3. Lifecycle cancel/owner/orphan/exit trên SHA tích hợp

| Nhóm | Ca | Bằng chứng |
| :--- | :--- | :--- |
| cancel QUEUED giữa dải | `M4-cancel-queued` | child bị hủy không dispatch; dải tách 2+1; `canceled=1` |
| orphan khi INFLIGHT | `M5-orphan-inflight` | `orphan=4`; slot chỉ auto-free sau DMA thật |
| exit khi QUEUED | `M6-exit-queued` | `canceled=4`, commands=0 (không lệnh nào tới thiết bị) |
| stale handle / double release | `M7-stale-handle` | poll/release/cancel đều `ENOENT`, release đúng 1 lần |
| owner check | toàn bộ API | không có `IO_EPERM` sai trong acceptance; `owner_denied` được kiểm ở suite tuần 6 |
| switch có tải | `M-switch-under-load-5` | epoch +1, không mất child, không đổi seq/tuổi |
| device error fan-out | `M10-device-error-3` | 3 child `EIO`, `fanout_errors=3` |

## 4. Khác biệt so với evidence tuần 6 (vì sao phải chạy lại)

1. **Queue PTO-40 thay cách hình thành command**: tuần 6 planner merge là reference trong
   build test; trên SHA tích hợp, merge nằm trong `io_queue.c` production-path (D24).
   Bộ ca `io_accept_test.c` không đổi, nhưng counter command/child phải được kiểm lại trên
   implementation mới — bảng §2 là kết quả kiểm đó.
2. **Giới hạn capacity tuần 7** (Hoàng) truyền `min(FSSIZE, capacity_blocks)` cho queue;
   ca `M3-capacity-edge-3` vẫn PASS (block 1993–1995 DONE, không vượt biên).
3. Không thay đổi nào ở `io_accept_test.c` giữa tuần 6 và SHA tích hợp (kiểm bằng `git diff`),
   nên dùng lại đúng bộ 16 ca + 4 mutant là hợp lệ.

## 5. Giới hạn (đọc trước khi trích dẫn)

1. **M8 kill/EINTR = NOT RUN** — `aio_wait` chưa kill-aware; cần thay đổi `kkill`/wakeup
   và review riêng. Không được ghi M8 là PASS.
2. **M10 dùng mock status injection** (`virtio_test_status`) cho lỗi thiết bị; ca device-error
   thật nằm ở harness PTO-41. Không gộp hai loại bằng chứng.
3. **Chưa phải nghiệm thu main**: PR #16 còn Open; khi PR đổi code (sửa Reliability/Sonar,
   fallback, capacity) phải chạy lại đúng script này trên SHA mới.
4. **Không truy cập Jira/Sonar/Drive** trong phiên này: không đổi trạng thái card; phần
   SonarCloud Reliability là việc của Lợi theo kế hoạch.
5. Benchmark không nằm trong tài liệu này — xem [`benchmark-protocol.md`](benchmark-protocol.md)
   và [`report-hieu.md`](report-hieu.md) §4.

## 6. Tái lập

```bash
git fetch origin
git checkout week7/hieu-oracle-benchmark   # hoặc PR #16 head 1eb9d79 + commit của Hiếu
python3 scripts/check-week06-hieu.py \
  --outdir results/week07/hieu-oracle/run-$(date +%Y%m%d-%H%M%S)
# hoặc: make test-week07-hieu-oracle   (~5–8 phút, 7 build + 7 boot)
```

Cây làm việc kết thúc ở **production build** (script tự rebuild trong `finally`);
`manifest.json` ghi `head`, `branch`, `dirty` (phải rỗng khi chạy trên cây sạch),
toolchain, QEMU và SHA256 toàn bộ source liên quan.

## 7. Change log

| Ngày | Revision | Nội dung |
| :---: | :--- | :--- |
| 2026-12-07 | `1eb9d79` (base PR #16) | Chạy lại toàn bộ PTO-42 + N1–N4 trên SHA tích hợp; 16/16 PASS CPU1/4, 56 checksum; 4/4 mutant EXPECTED_FAIL; M8 NOT RUN; production sạch |
