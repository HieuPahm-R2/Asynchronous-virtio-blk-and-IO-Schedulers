# Báo cáo cá nhân tuần 7 — Phạm Quý Lợi

Kỳ: 30/11–06/12/2026 (chuyển tiếp 07–09/12) · Vai trò: PR #16 (PTO-40), tích hợp queue + capacity, tổng hợp số liệu
Bản hoàn thiện 07/12/2026 22:00. Phần P1 chưa đo (stock, SCAN, DEADLINE, nhiều reader, đọc/ghi hỗn hợp) chuyển sang tuần 8 theo mốc chuyển tiếp 07–09/12 của kế hoạch.

## 1. Việc được giao và trạng thái

| Mức | Việc theo kế hoạch | Đầu ra | Trạng thái |
| --- | --- | --- | --- |
| P0 | Sửa PR: mở issue Reliability cụ thể, ghi vị trí và cách sửa | `c:S1763` ở `kernel/io_queue.c` (`return` sau `panic` noreturn), sửa ở `2f21974`. Sau khi đưa test vào, Sonar báo thêm `c:S836` ở `kernel/io_merge_sched_test.c` (`io_handle` chưa khởi tạo truyền theo giá trị), sửa ở `62a7fbd`. SonarCloud trên `1eb9d79`: Quality Gate passed, 0 bug | Xong |
| P0 | Đưa `check-week06-merge-real.py` + selftest từ nhánh demo sang PR #16; giữ một đường gộp D24 và hook oracle | `scripts/check-week06-merge-real.py`, `kernel/io_merge_sched_test.c` (`adee50c`); queue chỉ còn đường gộp command/child của D24, hook `ioq_test_*` của PTO-42 giữ nguyên | Xong |
| P0 | Chốt hợp đồng queue: ghép capacity của Hoàng; kiểm append/prepend, tách khi cancel giữa dải, fallback child cũ nhất khi EAGAIN, SCAN hai chiều, DEADLINE giữ tuổi qua switch | Merge `f61a54e` (Hoàng) vào PR ở `c9befc9`; queue dùng biên `min(FSSIZE, capacity_blocks)`. Kiểm bằng bộ PTO-40 (mục 3) | Xong |
| P1 | Tổng hợp số liệu: bảng stock/FCFS/SCAN/DEADLINE theo workload, điều kiện chạy, lý do loại lượt, bàn giao PR + SHA + bảng đối chiếu | Mục 4–6 | Xong phần có dữ liệu (pilot FCFS 20 lượt). Các ô chưa đo ghi NOT RUN, chuyển tuần 8 (mục 7) |

## 2. Cổng nghiệm thu bản ghép

SHA chốt: **`c9befc9`** (code) / **`1eb9d79`** (= `c9befc9` + log kết quả, không đổi code). Nhánh `week6/loi-pto40-queue` (PR #16). Từ 07/12 21:39, `main` = `11ddbac` đã chứa toàn bộ commit này (qua PR #19 của Hiếu, dựng trên `1eb9d79`).

| Cổng | Tiêu chí (kế hoạch) | Kết quả | SHA · máy · toolchain | Chủ trì |
| --- | --- | --- | --- | --- |
| Gate PR | Review chéo; Reliability đạt; build mặc định boot sạch, `make test-fast` 2/2 | Sonar: Gate passed, 0 bug. `make test-fast` 2/2 PASS. PR đã Merged; **chưa có review chính thức trên GitHub** (mục 6) | `c9befc9` · Lợi (WSL2 Ubuntu 24.04) · `riscv64-linux-gnu-gcc` 13.3.0 · QEMU 8.2.2 | Lợi |
| Queue và policy | PTO-40 ở 1/4 vCPU: 20 ca mock đạt, 7 mutant bị bắt; đúng thứ tự FCFS/SCAN/DEADLINE, tuổi/epoch khi switch, không commit khi EAGAIN | **PASS**: 20/20 ca CPU1 và CPU4, kèm hồi quy tuần 2–4 + I01; 7/7 mutant bị bắt. Log `results/week07/gate-c9befc9/pto40/` | `c9befc9` · Lợi · như trên | Lợi |
| DMA qua scheduler | 7 ca demo ở 1/4 vCPU trên SHA ghép; một head cho lệnh gộp; checksum từng child; ca sát biên; EIO đúng nhóm | **PASS** trên máy Lợi: 8 ca (7 ca demo + 1 ca capacity) / 39 child, CPU1 và CPU4. Ca biên: `block_limit=1996`, child block 1996 trả EIO, `published=3 used=3 merged=1`. Log `results/week07/gate-c9befc9/merge-real/`. Lượt của Hoàng trên SHA này: **chưa thấy log** | `c9befc9` · Lợi | Hoàng |
| Lifecycle và oracle | PTO-42 16 ca ở 1/4 vCPU; N1–N4 EXPECTED_FAIL; M8 ghi NOT RUN riêng | **PASS** (Hiếu): 16/16 ca, 56 checksum, CPU1/4; N1–N4 EXPECTED_FAIL; production sạch. **M8 kill/EINTR: NOT RUN**. Log `results/week07/hieu-oracle/run-20261207-2114/` | `1eb9d79` · Hiếu (WSL2) · `riscv64-linux-gnu-` | Hiếu |
| Drain và hồi quy | Q=I=D=X=0; S=C+E=R; rảnh 16 slot / 8 desc / 2 bounce; ca stock, READ đơn, switch có tải, build merge off | Drain READ thật: `done=35 error=4 released=39 free_req=16 free_desc=8 free_bounce=2` (CPU4). Pilot: mọi lượt Q=I=D=X=0, 16/8/2. Build production (merge off) boot sạch. **Stress 30 phút / switch có tải trên SHA ghép: chưa thấy log của Hoàng** | `c9befc9`, `1eb9d79` | Hoàng + Hiếu |

Ghi chú bằng chứng:
- Manifest lượt chạy của Lợi ghi `source_tree_dirty: true` vì thư mục `results/` chưa commit lúc chạy. Code không đổi: log được commit ngay sau ở `1eb9d79`, và Hiếu chạy lại trên `1eb9d79` với `dirty=""`.
- CPU1 và CPU4 trên cùng một host không tính là hai máy. Trên SHA ghép, Hiếu (oracle) và Lợi (queue + READ thật) đều đã chạy, nhưng mỗi người chạy một bộ khác nhau, nên chưa có hai máy chạy **cùng một bộ**.

## 3. Hợp đồng queue: từng yêu cầu được kiểm bằng gì

Ca trong bộ PTO-40 (`IOQMERGE`, log `pto40/merge-cpus1.log`, `merge-cpus4.log`):

| Yêu cầu của kế hoạch | Ca | Mutant bị bắt | Kết quả |
| --- | --- | --- | --- |
| Gộp append/prepend | `mg-append2`, `mg-prepend`, `mg-limit2`, `mg-limit4`, `mg-gap`, `mg-overlap` | — | PASS |
| Tách khi cancel giữa dải | `mg-cancel-mid`, `mg-cancel-end`, `mg-cancel-rekey` | `mg-m2-split-drop`, `mg-m1-no-rekey` | PASS |
| Fallback child cũ nhất khi EAGAIN, không commit | `mg-eagain`, `mg-fallback`, `mg-fallback-mid`, `mg-saturate` | `mg-m4-fallback-lowest` | PASS |
| Giữ biên capacity | `mg-cap` + ca capacity READ thật | `mg-m3-ignore-cap` | PASS |
| SCAN hai chiều | `mg-scan-up`, `mg-scan-down` | `mg-m5-scan-head-start` | PASS |
| DEADLINE giữ tuổi qua đổi policy | `mg-dl-age`, `mg-dl-batch`, `mg-switch` | `mg-m6-dl-age-newest` | PASS |
| Merge tắt thì như cũ; đếm child, không đếm command | `mg-off` | `mg-m7-count-commands` | PASS |

## 4. P1 — Bảng số liệu theo workload

Ma trận mục tiêu của kế hoạch là 7 cấu hình (stock + 3 policy × merge off/on) × 4 workload × 5 lượt. Tuần 7 chỉ đo được phần pilot FCFS:

| Cấu hình | Tuần tự | Ngẫu nhiên | Nhiều reader | Đọc/ghi hỗn hợp |
| --- | --- | --- | --- | --- |
| stock | NOT RUN | NOT RUN | NOT RUN | NOT RUN |
| FCFS merge off | **2.787 ± 0.054 MiB/s** | **2.806 ± 0.056 MiB/s** | NOT RUN | NOT RUN |
| FCFS merge on | **2.937 ± 0.050 MiB/s** | **2.769 ± 0.037 MiB/s** | NOT RUN | NOT RUN |
| SCAN merge off/on | NOT RUN (probe thứ tự ở biên PASS) | NOT RUN | NOT RUN | NOT RUN |
| DEADLINE merge off/on | NOT RUN (probe tuổi qua switch PASS) | NOT RUN | NOT RUN | NOT RUN |

Chi tiết 4 điểm pilot (mean ± std của 5 lượt):

| Điểm | Policy | Merge | Workload | MiB/s | Giảm lệnh | Lệnh TB | Lệnh gộp TB | Thời gian đo TB | max_inflight |
| --- | --- | :---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `p0-m0-w0` | FCFS | off | tuần tự | 2.787 ± 0.054 | 0% | 4096.0 | 0 | 1.436 s | 2 |
| `p0-m1-w0` | FCFS | on | tuần tự | 2.937 ± 0.050 | 9.52% ± 0.96 | 3706.0 | 304.4 | 1.362 s | 8 |
| `p0-m0-w1` | FCFS | off | ngẫu nhiên | 2.806 ± 0.056 | 0% | 4096.0 | 0 | 1.426 s | 2 |
| `p0-m1-w1` | FCFS | on | ngẫu nhiên | 2.769 ± 0.037 | 2.87% ± 0.23 | 3978.4 | 109.6 | 1.445 s | 6 |

Đọc số liệu:
- Gộp READ giảm số lệnh thiết bị khoảng 9,5% khi đọc tuần tự và khoảng 2,9% khi đọc ngẫu nhiên, đúng kỳ vọng vì chỉ gộp block liền kề.
- Throughput tuần tự tăng khoảng 5% khi bật merge (2.787 → 2.937 MiB/s, chênh lệch lớn hơn độ lệch chuẩn). Với đọc ngẫu nhiên, chênh lệch nằm trong độ lệch chuẩn, nên không kết luận khác biệt.
- Đây là QEMU, không phải đĩa thật: không kết luận về seek vật lý. Chưa báo p50/p95/p99.

## 5. Điều kiện chạy và lượt bị loại

| Mục | Giá trị |
| --- | --- |
| SHA đo | `d143850` (nhánh Hiếu dựng trên `1eb9d79`, chỉ thêm code benchmark), manifest `dirty=""` |
| Máy | Hiếu: WSL2 (`Linux-5.15.167.4-microsoft-standard-WSL2`), QEMU 8.2.2, `riscv64-linux-gnu-` |
| CPU / reader / outstanding | 4 vCPU / 4 reader / 4 |
| Seed | `0x26128007` (host tính lại workload độc lập) |
| Dữ liệu mỗi lượt | 4.194.304 byte = 4096 child × 1 KiB, đọc thẳng qua `aio_read_submit`, không qua buffer cache |
| Timer | `rdtime` 10 MHz (xem `docs/week07/benchmark-protocol.md` §5) |
| Cách lặp | Mỗi điểm: 1 build sạch + 6 boot riêng; mỗi boot một cửa sổ đo |
| Lượt bị loại | 4 lượt (1 warm-up/điểm, `cache_mode=warmup`). **Lý do:** lượt đầu chạm mọi block của điểm để các lượt đo cùng ở trạng thái `warm`. Lượt bị loại vẫn giữ trong `raw.csv` |
| Lượt hợp lệ | 20 (4 điểm × 5), 0 lỗi, mọi lượt khớp checksum dữ liệu (`data_sum_ok=1`) và hash block (`blocks_hash_ok=1`) |
| Kiểm cuối mỗi lượt | Q=I=D=X=0, free_req=16, free_desc=8, free_bounce=2 |
| Raw và biểu đồ | `results/bench/hieu-week07/raw.csv` (đủ cột tối thiểu của kế hoạch: sha, host, cpus, policy, merge_cap, workload, seed, readers, outstanding, cache_mode, seconds, bytes_done, children, commands, errors), `throughput-command-reduction.svg` |

Số liệu do Hiếu đo (W7-I01). Lợi tổng hợp và đối chiếu, chưa chạy lại trên máy mình.

## 6. Bàn giao: PR, SHA chốt, đối chiếu Jira

| Card | PR | SHA chốt | Bằng chứng | Trạng thái |
| --- | --- | --- | --- | --- |
| PTO-40 (Lợi) | #16 | `c9befc9` / `1eb9d79` | `results/week07/gate-c9befc9/` | **Merged** (GitHub, kiểm 07/12 21:55); code trong `main` `11ddbac` |
| PTO-41 (Hoàng) | #17 (+ nhánh capacity `f61a54e`) | `1eb9d79` | READ thật qua scheduler (mục 2) | Đã vào main |
| PTO-42 (Hiếu) | #18, #19 | `1eb9d79` | `results/week07/hieu-oracle/run-20261207-2114/` | Đã vào main |

Review chéo PR #16 theo kế hoạch: Hoàng review đường dispatch, Hiếu review policy + counters. Trên GitHub, PR #16 hiển thị **"No reviews"**: chưa có review chính thức nào trước khi merge. Bằng chứng kiểm chéo thay thế: Hiếu chạy toàn bộ oracle PTO-42 trên đúng head PR (`1eb9d79`, PASS) và dựng PR #19 trên SHA đó; Lợi đã review cách nối capacity của Hoàng (comment trên PR #16). Đề nghị Hoàng và Hiếu để lại review sau merge (review hồi cứu) ở tuần 8.

Jira cũ đã ngưng: đối chiếu PTO-40/41/42 với bảng trên khi nhập vào Jira mới.

## 7. Chuyển sang tuần 8

| Việc | Người | Ghi chú |
| --- | --- | --- |
| Đo SCAN và DEADLINE (merge off/on × tuần tự/ngẫu nhiên) | Lợi | Script `check-week07-hieu.py` đã hỗ trợ policy 1/2, chỉ cần thêm điểm vào danh sách `PILOT`; chạy trên máy Lợi để có luôn lượt máy thứ hai cho FCFS |
| Đo stock, nhiều reader, đọc/ghi hỗn hợp | Hiếu (harness) + Lợi (tổng hợp) | Script hiện chưa hỗ trợ; cần bổ sung workload và cấu hình stock |
| Stress 30 phút và switch có tải trên SHA ghép | Hoàng (W7-H02) | Chưa thấy log trên GitHub tới 07/12 21:55 |
| Một bộ test chạy trên hai máy vật lý cùng SHA | Cả nhóm | |
| Review hồi cứu PR #16 | Hoàng, Hiếu | |
| M8 kill/EINTR | Hiếu | Vẫn NOT RUN |
| Đối chiếu PTO-40/41/42 trên Jira mới | Lợi | Theo bảng mục 6 |

## 8. Giờ làm thực tế

| Ngày | Việc | Giờ |
| --- | --- | --- |
| 06/12 | Sửa 2 lỗi Sonar, đưa test READ thật, ghép capacity, chạy gate (commit 15:17–20:45) | 6 |
| 07/12 | Tổng hợp số liệu, báo cáo | 1,5 |
| **Tổng** | | **7,5** |

Giờ ước tính theo thời điểm commit và làm việc; sửa lại nếu khác thực tế.
