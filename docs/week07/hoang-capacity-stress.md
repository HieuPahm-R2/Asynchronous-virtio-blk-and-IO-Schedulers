# Báo cáo công việc tuần 7

**Nguyễn Văn Hoàng · ET4290 · Đề tài 26128**
**06/12/2026 · Kiểm thử trên QEMU RISC-V tại máy Ubuntu của Hoàng**

## Dung lượng virtio và READ gộp

**Kết quả chính.** Đã lấy giới hạn dung lượng thực từ virtio-blk và sửa queue để hai block sát biên vẫn có kết quả riêng kể cả khi request vượt biên vào hàng đợi trước. Bộ kiểm READ gộp qua scheduler đạt 8/8 ca trên mỗi cấu hình 1 và 4 vCPU. Ca stress xác minh 1.802,002 giây thực trên host.

| Hạng mục | Thực hiện |
| --- | --- |
| Nền tích hợp | Nhánh local `week7/hoang-virtio-capacity-stress` lấy từ đầu PR #16 `8ee7d9f`. Đã đưa bộ test real scheduler của Lợi vào checkout và giải phần xung đột với selftest PTO-42. |
| Đọc dung lượng | Driver đọc hai thanh ghi 32 bit của capacity 64 bit. Dùng `ConfigGeneration` và hàng rào MMIO để kiểm tính nhất quán. Đổi sector 512 B sang block 1 KiB bằng chia lấy phần nguyên và lấy giới hạn nhỏ hơn giữa kết quả và `FSSIZE`. |
| Áp dụng tại queue | Lúc boot, queue nhận biên từ driver. Điều kiện append/prepend kiểm cả block mới lẫn cuối dải đang chờ. Dải ngoài giới hạn đi đường READ đơn để trả EIO đúng child. |
| Mô hình thiết bị | Trên bản sao image, harness cắt 4 block cuối đã xác minh rảnh. Device báo 1.996 block. Block 1995 là block hợp lệ cuối, block 1996 nằm ngoài capacity. Dung lượng được đọc khi boot cho root image cố định. |
| Mã đã kiểm | `a408bb7c759944407ce3d945fc75bc3af05d8481` · checkout sạch. Các kết quả trong báo cáo là kiểm thử local, trước bước review và tích hợp của nhóm. |

### Ca tái hiện lỗi prepend

Trước khi sửa: request đọc block 1996 vào trước, block 1995 vào sau. Ca mới dừng ở `FAIL command count` vì queue gộp hai request. Sau khi sửa: `cap-guard-reverse` có 4 publish và 4 used tính cả hai READ chặn, số lệnh gộp bằng 0. Block 1996 về EIO, block 1995 về DONE với checksum `bd714ec5`. Ca `cap-guard` vẫn gộp 1994–1995 và để 1996 đọc đơn. Ca `device-error-fanout` chủ động dùng biên test cũ để xác nhận QEMU báo lỗi cho cả hai child khi lệnh cố ý đọc vượt dung lượng.

[Đặc tả Virtio MMIO và capacity][spec] · [PR #16 làm nền][pr16]

<!-- page -->

## Nghiệm thu trên cùng commit

| Bộ kiểm | Kết quả quan sát | Ý nghĩa |
| --- | --- | --- |
| Scheduler thật | 8/8 ca, 39 child tại mỗi cấu hình 1 và 4 vCPU. Drain 35 DONE + 4 ERROR = 39 release. | Kiểm FCFS, SCAN, DEADLINE, gộp 2–4 block, biên hai thứ tự và EIO từ thiết bị. 4 ERROR là các ca đã định trước. |
| PTO-41 driver | 8/8 ca và 21 checksum trên mỗi cấu hình 1/4 vCPU. Production và backend-only PASS. | Kiểm đường DMA trực tiếp, checksum, EIO và tái dùng tài nguyên. |
| PTO-42 oracle | 16/16 ca và 56 checksum trên mỗi cấu hình 1/4 vCPU. Bắt đủ 4 mutant N1–N4. | Kiểm cùng nền queue, DMA và vòng đời request. M8 kill/EINTR nằm ngoài bộ nghiệm thu này. |
| PTO-40 queue | 20 ca mock đạt ở 1/4 vCPU. Bắt đủ 7 mutant và hồi quy merge tắt PASS. | Kiểm quy tắc queue, fallback, policy và hồi quy merge tắt. |
| Hồi quy mặc định | 6/6 gồm smoke 2, usertests -q CPU1/4 và grind smoke 60 giây CPU1/4. Các harness kiểm bản mặc định vắng test hooks. | Khởi động, shell/filesystem và kiểm symbol ở các harness. |
| Ma trận lượt ngắn | 20/20 lượt đạt, gồm 10 lượt với 1 vCPU và 10 lượt với 4 vCPU. | Mỗi boot dùng cùng fixture, theo dõi dữ liệu và drain riêng. Tách khỏi số liệu ca 30 phút. |

### Cách chạy lại trên Ubuntu

Chạy từ checkout local có commit `a408bb7`. Dùng thư mục kết quả mới nếu muốn giữ nguyên log cũ.

```bash
python3 scripts/check-week06-merge-real.py --outdir /tmp/w7-real
python3 scripts/check-week06-hoang.py --outdir /tmp/w7-pto41
python3 scripts/check-week06-hieu.py --outdir /tmp/w7-pto42
python3 scripts/check-week06-loi.py --results-dir /tmp/w7-pto40
make test-fast
python3 scripts/check-week07-hoang.py --seconds 1800 --cpus 4 \
  --outdir /tmp/w7-stress
make clean && make -j4 kernel/kernel fs.img
```

Máy thử AMD Ryzen 5 5500U, Ubuntu x86_64, QEMU 8.2.2, RISC-V GCC 13.2.0. Mỗi bộ dùng ảnh QEMU riêng. Các manifest lưu SHA, mode build, lệnh QEMU, hash ảnh và log serial. Ca dài xác minh hash ảnh gốc sau khi chạy.

<!-- page -->

## Stress 30 phút và minh chứng

Mỗi nhóm giữ hai READ đơn INFLIGHT để tạo áp lực descriptor, đưa bốn block liền kề vào queue, đổi policy ngay khi còn QUEUED và INFLIGHT, sau đó thả used ring để dispatch lệnh gộp thật. Kiểm từng byte của sáu READ và release trước nhóm kế tiếp. Số lệnh và số child được kiểm độc lập với thời gian host.

| Chỉ số | Kết quả |
| --- | --- |
| Thời gian và tiến triển | 1.802,002 giây thực, 4 vCPU, 60 heartbeat. |
| READ và số lệnh | 6.319.188 READ đúng dữ liệu qua 3.159.594 lệnh. 1.053.198 lệnh gộp và 1.053.198 lần đổi policy dưới tải. |
| Nhóm theo policy | FCFS 351.066 · SCAN 351.066 · DEADLINE 351.066. |
| Kết thúc | 0 lỗi bất ngờ, release đủ 6.319.188 child. Rảnh 16 slot request, 8 descriptor, 2 bounce. |

![Minh chứng chạy QEMU](../../results/week07/hoang-capacity-stress/trich-log-qemu-30m.png)

Hình dựng từ serial.log và dòng HOST VERIFIED của lượt stress đã hoàn tất. Ảnh Terminal của lượt Hoàng tự chạy được lưu ở trang sau.

### Phạm vi và bàn giao

Ca stress ép điều kiện gộp qua test hook giữ reap, dùng một tiến trình điều khiển và fixture chỉ đọc. Kết quả xác nhận dữ liệu, tiến triển, policy switch và drain trên một máy vật lý. Hiệu năng production, kiểm trên máy thứ hai, theo dõi free pages/inodes trong ca dài và thay đổi dung lượng khi đang chạy chưa nằm trong kết quả này.


<!-- page -->

## Ảnh Terminal do Hoàng chụp

Ảnh ghi lại lệnh Hoàng thực hiện trực tiếp trên commit `a408bb7`. Bộ READ qua scheduler báo **8 ca, 39 child PASS** cho từng cấu hình 1 và 4 vCPU. Harness sau đó ghi nhận capacity 1.996 block, ca sát biên đảo thứ tự đạt và ca stress 4 vCPU đang tiến triển qua các dòng HEARTBEAT.

![Ảnh gốc Terminal của Hoàng](../../results/week07/hoang-capacity-stress/terminal-hoang-capacity-stress-progress-a408bb7.png)

Ảnh chụp trong khi stress đang chạy. Kết quả 1.802,002 giây ở trang trước lấy từ lượt stress đã hoàn tất riêng trên cùng commit.

### Tệp minh chứng trong repo

- Lượt Hoàng chạy trực tiếp: [ảnh Terminal gốc](../../results/week07/hoang-capacity-stress/terminal-hoang-capacity-stress-progress-a408bb7.png) và [manifest cùng log READ qua scheduler 1/4 vCPU](../../results/week07/hoang-capacity-stress/terminal-rerun/).
- Lượt stress đủ 30 phút: [manifest và raw serial](../../results/week07/hoang-capacity-stress/stress-30m/).
- [Báo cáo PDF](report-hoang-capacity-stress.pdf).

[spec]: https://docs.oasis-open.org/virtio/virtio/v1.2/virtio-v1.2.html
[pr16]: https://github.com/HieuPahm-R2/Asynchronous-virtio-blk-and-IO-Schedulers/pull/16
