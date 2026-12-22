# ET4290 — Asynchronous virtio-blk và I/O Schedulers trên xv6-riscv

**Đề tài 26128** — Học phần Hệ điều hành (ET4290), học kỳ 20261

Đại học Bách khoa Hà Nội, Trường Điện – Điện tử

Giảng viên hướng dẫn — TS. Phạm Văn Tiến

Nhóm xây dựng phân hệ đọc đĩa bất đồng bộ trên xv6-riscv. Tiến trình có thể gửi nhiều yêu cầu READ, nhận handle và tiếp tục thực thi trước khi lấy kết quả. Kernel hỗ trợ **FCFS**, **SCAN**, **DEADLINE**, chuyển bộ lập lịch lúc runtime và gộp tối đa bốn block liền kề vào một lệnh virtio-blk.

Bản mã nguồn tích hợp dùng để bàn giao ngày **22/12/2026** là [main `48acc8e`](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/tree/48acc8e), đã hợp nhất [PR #22](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/22). Bản xv6-riscv nền được pin tại [`f780d785`](.xv6-commit).

## 1. Kết quả triển khai

| Chức năng | Bản hiện thực |
| --- | --- |
| Asynchronous READ | Request pool tĩnh 16 slot, handle `(id, gen)`, submit đơn hoặc theo batch, poll, wait, release và cancel |
| FCFS | Phục vụ command theo thứ tự enqueue của child cũ nhất |
| SCAN | Quét theo vị trí block logic, ghi sự kiện biên rồi đảo chiều |
| DEADLINE | Ưu tiên command quá hạn 50 ticks, tối đa 4 lượt chọn theo vị trí liên tiếp rồi chọn FIFO |
| Request merging | Gộp 2–4 READ liền kề, kiểm tra capacity, append/prepend, tách và tính lại thứ tự khi cancel |
| Driver virtio-blk | DMA bất đồng bộ, phân biệt owner của descriptor chain, fan-out dữ liệu và lỗi từ command gộp |
| User-space | 9 syscall, `iosched`, `iodemo`, `iobench` và `projecttests` |
| Kiểm thử | Kiểm thử chức năng, hồi quy xv6, oracle độc lập, lỗi tiêm có chủ đích và stress 30 phút |

Khi kernel khởi động, chính sách mặc định là FCFS và `merge_max=1` (tắt gộp). Có thể đổi cả hai cấu hình trực tiếp trong shell xv6.

## 2. Bắt đầu nhanh

Môi trường hỗ trợ là Ubuntu/Debian hoặc Windows chạy WSL2 với Ubuntu 24.04. Cần GNU toolchain RISC-V, QEMU RISC-V, Make và Python 3.

### Clone, build và boot

Chạy trong terminal Linux/WSL:

```bash
git clone https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers.git
cd Asynchronous-virtio-blk-and-IO-Schedulers
git checkout main
git rev-parse --short HEAD

sudo bash scripts/setup-env.sh
make env-check
make -j4 kernel/kernel fs.img
make qemu CPUS=4
```

Có thể dùng `git checkout 48acc8e` để tái lập chính xác bản mã đã kiểm tra khi cập nhật README này. Sau khi QEMU hiển thị `init: starting sh` và prompt `$`, nhập các lệnh demo bên dưới. Thoát QEMU bằng **Ctrl+A**, thả phím, sau đó nhấn **X**.

Hướng dẫn môi trường: [Linux/Ubuntu](docs/run-on-ubuntu.md), [Windows/WSL2](docs/environment.md).

### Demo bảo vệ

Chạy lần lượt trong **shell xv6**, đợi prompt trở lại sau mỗi lệnh:

```text
iosched
iodemo

iosched scan
iosched deadline
iosched fcfs
iosched merge 4

iobench seq fcfs 1 64
iobench seq fcfs 4 64
iobench rand scan 4 64

projecttests
iosched
```

| Chương trình | Nội dung quan sát |
| --- | --- |
| [`iodemo`](user/iodemo.c) | Submit batch 16 READ, bộ đếm request, backpressure `AIO_EAGAIN`, poll/wait, kiểm dữ liệu, stale handle và thu hồi tài nguyên |
| [`iosched`](user/iosched.c) | Policy, epoch, số lần switch, merge_max, số request/command và tài nguyên driver |
| [`iobench`](user/iobench.c) | So sánh throughput và số command khi bật/tắt merge theo workload tuần tự hoặc ngẫu nhiên |
| [`projecttests`](user/projecttests.c) | 28 ca kiểm thử syscall, lifecycle, dữ liệu, scheduler, merging, concurrency và leak check |

Kết quả mong đợi là `IODEMO: PASS` và `PROJECTTESTS SUMMARY: 28 PASS / 0 FAIL`. Với tải tuần tự gồm 256 block, `iobench` giảm từ 256 command khi merge=1 xuống 64 command khi merge=4. Sau khi drain, `free_req=16`, `free_desc=8`, `queued=0`, `inflight=0`.

Trạng thái pending và kết quả cancel trong `iodemo` phụ thuộc vào thời điểm DMA hoàn tất. Nếu request đã INFLIGHT hoặc terminal, cancel trả `AIO_EBUSY`.

## 3. Kiến trúc hệ thống

```mermaid
flowchart TD
    U["User-space: iodemo, iosched, iobench, projecttests"]
    A["Syscall + request pool (16 slot)"]
    Q["Queue + scheduler (FCFS / SCAN / DEADLINE)"]
    D["Virtio driver (READ đơn hoặc gộp)"]
    V["QEMU virtio-blk"]
    S["Đường I/O stock qua buffer cache"]

    U -->|"submit / control"| A
    A -->|"enqueue"| Q
    Q -->|"dispatch"| D
    D -->|"avail ring / MMIO notify"| V
    V -->|"DMA / used ring / IRQ"| D
    D -->|"complete / wakeup"| A
    A -->|"wait / copyout / release"| U
    S -->|"bread / bwrite"| D
```

- **Request pool:** 16 slot tĩnh trong BSS. Owner và generation ngăn thao tác sai tiến trình hoặc sử dụng lại handle cũ.
- **Hàng đợi:** mỗi command chứa 1–4 child. FCFS và DEADLINE bảo toàn thứ tự và tuổi của child cũ nhất khi gộp hoặc chuyển policy.
- **Driver:** virtqueue có 8 descriptor, mỗi lệnh dùng 3 descriptor. Tối đa 2 command đồng thời, tương ứng tối đa 8 child INFLIGHT khi cả hai command gộp đủ 4 block. Driver có hai bounce buffer 4 KiB cho DMA đa block.
- **Đồng bộ:** request pool, queue và driver dùng chung `io_lock` (`disk.vdisk_lock`). IRQ nhận và hoàn tất I/O, còn tiến trình copy dữ liệu ra user-space sau khi wait.
- **Thu hồi:** cancel chỉ hủy được request QUEUED. Khi tiến trình thoát trong lúc request INFLIGHT, kernel đánh dấu orphan và giữ vùng DMA đến khi thiết bị hoàn tất.

Mã nguồn chính gồm [`kernel/io_request.c`](kernel/io_request.c), [`kernel/io_queue.c`](kernel/io_queue.c), [`kernel/virtio_disk.c`](kernel/virtio_disk.c), [`kernel/sysio.c`](kernel/sysio.c). Chi tiết giao diện tại [`kernel/io_request.h`](kernel/io_request.h) và [`kernel/io_user.h`](kernel/io_user.h).

### 9 syscall của dự án

| Syscall | Vai trò |
| --- | --- |
| `aio_submit(dev, blockno, out)` | Gửi một yêu cầu READ, trả handle |
| `aio_submit_batch(dev, blocknos, count, out)` | Gửi theo lô dưới cùng miền khóa |
| `aio_poll(id, gen)` | Kiểm tra trạng thái mà không chờ I/O |
| `aio_wait(id, gen, buf, len)` | Chờ trạng thái terminal và lấy dữ liệu |
| `aio_release(id, gen)` | Thu hồi slot của yêu cầu đã kết thúc |
| `aio_cancel(id, gen)` | Hủy yêu cầu còn QUEUED |
| `io_set_policy(policy)` | Chuyển FCFS, SCAN hoặc DEADLINE |
| `io_set_merge(max_blocks)` | Cấu hình gộp, 1=tắt, 2–4=bật |
| `io_stats(out)` | Đọc counter và trạng thái tài nguyên |

## 4. Kiểm thử và nghiệm thu

### Chạy lại kiểm thử

Thoát QEMU, sau đó chạy trong terminal Linux/WSL:

```bash
make test-fast                      # 5 nhóm test nhanh
python3 tests/runner.py --tag baseline  # boot/shell + usertests -q + grind
make list-tests                     # danh sách case
make test                           # suite mặc định
```

Runner lưu kết quả dưới `results/local/`, gồm `summary.md`, `meta.json` và log serial. Có thể chọn một case bằng `python3 tests/runner.py --case projecttests-cpus4`.

### Kết quả kiểm chứng

| Bộ kiểm thử | Kết quả | Minh chứng / phiên bản |
| --- | --- | --- |
| Build, boot QEMU | PASS | Kiểm tra trên checkout sạch `48acc8e` ngày 22/12/2026 |
| `make test-fast` | 5/5 PASS | Chạy lại trên `48acc8e`; [định nghĩa test production](tests/cases/io_project.py) |
| `projecttests` | 28/28 PASS trên từng cấu hình 1 và 4 vCPU | Hai nhóm test trong test-fast |
| `iodemo` | PASS trên 4 vCPU | Chạy lại trên `48acc8e` ngày 22/12/2026 |
| Hồi quy stock | 6/6 PASS | Chạy lại trên `48acc8e`; `usertests -q` và `grind` 60 s trên 1/4 vCPU, boot/shell |
| PTO-40 | PASS trên 1/4 vCPU, 7/7 mutant EXPECTED_FAIL | [Mock queue, gate c9befc9](results/week07/gate-c9befc9/pto40/summary.md) |
| PTO-41 | 8/8 ca real DMA, 21 checksum | [Manifest tuần 6](results/week06/hoang-pto41/manifest.json) |
| PTO-42 | 16 ca acceptance PASS trên 1/4 vCPU, 4/4 mutant EXPECTED_FAIL | [Run SHA 1eb9d79](results/week07/hieu-oracle/run-20261207-2114/summary.md) |
| Merge-real | 8/8 ca trên 1/4 vCPU | [Manifest gate c9befc9](results/week07/gate-c9befc9/merge-real/manifest.json) |
| Stress 30 phút | PASS, 0 lỗi bất ngờ | [Manifest SHA a408bb7](results/week07/hoang-capacity-stress/stress-30m/manifest.json) |

`EXPECTED_FAIL` trong các bộ negative control nghĩa là oracle phát hiện được lỗi đã tiêm. Các kết quả PTO và stress thuộc những SHA ghi trong minh chứng tương ứng. Xem [chiến lược kiểm thử](docs/testing.md) và [hồ sơ kết quả](results/README.md). Nhật ký kiểm tra ngày 22/12 được lưu cục bộ tại `results/local/readme-final-20261222/`.

### Stress test 30 phút

Bài stress chạy trên QEMU 4 vCPU ngày 06/12/2026, checkout sạch `a408bb7`. Mỗi batch giữ 2 READ đơn INFLIGHT, enqueue 4 block liền kề và đổi policy khi còn tải trước khi kiểm dữ liệu và release.

| Chỉ tiêu | Kết quả |
| --- | ---: |
| Thời gian thực | 1.802,002 s |
| Yêu cầu đọc child được kiểm đúng | 6.319.188 |
| Command thiết bị | 3.159.594 |
| Lần đổi policy | 1.053.198 |
| Lỗi bất ngờ | 0 |
| Tài nguyên sau drain | 16 slot, 8 descriptor, 2 bounce buffer |

Minh chứng được lưu tại [manifest.json](results/week07/hoang-capacity-stress/stress-30m/manifest.json), [serial.log](results/week07/hoang-capacity-stress/stress-30m/serial.log), [báo cáo capacity và stress](docs/week07/hoang-capacity-stress.md).

## 5. Đánh giá hiệu năng

Bộ dữ liệu benchmark mới nhất được lưu trong repository qua PR #22, với Git base SHA `6ff4546` như ghi trong file tổng hợp. Môi trường đo QEMU 4 vCPU, 4 worker × 64 block = 256 KiB/lượt, 3 policy × 2 cấu hình merge × 2 workload × 5 lần lặp. Tổng cộng 60 lượt, không có lỗi.

| Workload | Policy | Merge=1 (KiB/s) | Merge=4 (KiB/s) | Command giảm |
| --- | --- | ---: | ---: | ---: |
| Tuần tự | FCFS | 3.357,6 ± 129,4 | 5.293,6 ± 859,9 | 75,0% |
| Tuần tự | SCAN | 3.531,4 ± 326,1 | 5.537,0 ± 921,1 | 75,0% |
| Tuần tự | DEADLINE | 3.386,8 ± 164,4 | 5.760,2 ± 391,6 | 75,0% |
| Ngẫu nhiên | FCFS | 3.487,8 ± 104,6 | 3.343,6 ± 369,6 | 7,7% |
| Ngẫu nhiên | SCAN | 3.450,4 ± 237,4 | 3.438,4 ± 233,7 | 7,4% |
| Ngẫu nhiên | DEADLINE | 3.386,4 ± 362,3 | 3.484,4 ± 200,1 | 7,2% |

Thông lượng là trung bình ± độ lệch chuẩn của 5 lượt. Với workload tuần tự, 256 child được xử lý bằng 64 command khi gộp 4 block. Workload ngẫu nhiên ít block kề nhau hơn, do đó mức giảm command chỉ khoảng 7,2–7,7%, và throughput dao động giữa các policy.

![Biểu đồ so sánh benchmark của nhóm](results/bench/final/comparison.svg)

Tập dữ liệu gồm bản [tổng hợp](results/bench/final/summary.md), [CSV 60 lượt](results/bench/final/raw.csv), [protocol](docs/week07/benchmark-protocol.md).

Có thể chạy lại ma trận với `python3 scripts/bench-final.py` trên một checkout thử nghiệm. Script ghi kết quả vào `results/bench/final/`, vì vậy nên giữ nguyên bộ dữ liệu đã lưu khi đo lại.

**Giới hạn phương pháp đo.** Trường `lat_mean_us` trong benchmark hiện tại là thời gian xử lý chuẩn hóa theo worker và số block. Để đo độ trễ enqueue-to-complete của từng request với độ phân giải cao, cần bổ sung timestamp theo child và thống kê p50/p95/p99. QEMU TCG không mô phỏng seek-time của HDD, nên tính đúng đắn của SCAN và DEADLINE được kiểm chứng bằng trace/oracle.

## 6. Phân công thành viên

| Thành viên | MSSV | Nhiệm vụ chính | Đóng góp |
| --- | --- | --- | ---: |
| Nguyễn Văn Hoàng | 20233413 | Driver READ async, descriptor, IRQ, DMA đa block, fan-out, capacity và stress | 30% |
| Phạm Quý Lợi | 20233501 | Hàng đợi, FCFS/SCAN/DEADLINE, đổi policy, merge/split/re-key và kiểm thử scheduler | 32% |
| Phạm Trung Hiếu | 20233402 | Request pool, lifecycle, syscalls/CLI, oracle, kiểm thử tích hợp và benchmark | 38% |
| **Tổng** | | | **100%** |

Các liên kết minh chứng đóng góp.

- Hoàng: [PR #5](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/5), [PR #17](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/17), [báo cáo tuần 7](docs/week07/hoang-capacity-stress.md).
- Lợi: [PR #6](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/6), [PR #10](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/10), [PR #16](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/16), [báo cáo tuần 7](docs/week07/report-loi.md).
- Hiếu: [PR #18](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/18), [PR #21](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/21), [PR #22](https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/22), [báo cáo tuần 7](docs/week07/report-hieu.md).

## 7. Cấu trúc mã nguồn và tài liệu

```text
kernel/
  io_request.c / io_request.h    Request pool, handle và lifecycle
  io_queue.c                    Scheduler, runtime switch, merging
  virtio_disk.c                 Async READ, DMA, IRQ, capacity
  sysio.c / io_user.h            Syscall và ABI
user/
  iodemo.c                      Demo luồng I/O bất đồng bộ
  iosched.c                     CLI điều khiển scheduler/merge
  iobench.c                     Benchmark user-space
  projecttests.c                28 ca kiểm thử
tests/                          Harness QEMU và test cases
scripts/                        Setup, oracle, benchmark và stress
docs/                           Thiết kế, kế hoạch và hồ sơ theo tuần
results/                        Dữ liệu, log và manifest nghiệm thu
```

- [Báo cáo cuối kỳ trong kho mã nguồn](Bao_cao_ET4290_De_tai_26128.docx)
- [Danh mục tài liệu dự án](docs/README.md)
- [Thiết kế kiến trúc](docs/architecture.md)
- [Kế hoạch đề tài 26128](docs/plan/01_Bao_cao_ke_hoach_26128.pdf)
- [Test harness và phương pháp nghiệm thu](docs/testing.md)
- [Pin mã nguồn xv6-riscv](.xv6-commit)

## 8. Kết luận và phạm vi còn lại

Nhóm tự đánh giá mức độ đáp ứng kỹ thuật **96,3%** (8/9 yêu cầu đạt đủ, R07 đạt 2/3 tiêu chí). Phần còn thiếu là phép đo độ trễ trực tiếp từng request.

Đường đọc bất đồng bộ hoạt động trên ROOTDEV, dùng chung driver với I/O đồng bộ stock. Các hướng phát triển tiếp theo gồm async WRITE, đồng nhất với buffer cache và write-ahead logging, tăng độ sâu virtqueue, scatter-gather DMA và đo độ trễ trên cùng workload stock.

Mã nguồn xv6-riscv nền được phân phối theo giấy phép trong [LICENSE](LICENSE). Đây là dự án học phần Hệ điều hành ET4290 của nhóm 26128.
