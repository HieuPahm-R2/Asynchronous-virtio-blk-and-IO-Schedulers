# Kế Hoạch 1 Tuần Chuẩn Bị Bảo Vệ Đồ Án ET4290 — Phạm Trung Hiếu (20233402)

**Đề tài 26128:** Asynchronous `virtio-blk` và I/O Schedulers (`FCFS`, `SCAN`, `DEADLINE`, Request Merging) trên `xv6-riscv`.  
**Mục tiêu bảo vệ:**
1. Nắm chắc **100% từng dòng code** trong các file mình phụ trách (tránh bị nhân hệ số cá nhân `≤ 0.8` theo rubric).
2. Hiểu sâu **giao diện và luồng chạy xuyên suốt 3 tầng** (User Syscall → Request Pool → Queue/Scheduler → Virtio Driver → IRQ).
3. Rèn phản xạ **đọc code nhanh + sửa code trực tiếp (live coding)** khi giảng viên đặt câu hỏi tình huống hoặc yêu cầu thay đổi hành vi tại chỗ.

---

## Bản Đồ Code Cần Làm Chủ

| Mức ưu tiên | File | Vai trò & Trọng tâm phải thuộc lòng |
| :---: | :--- | :--- |
| **Cốt lõi (của Hiếu)** | `kernel/io_request.h`, `kernel/io_request.c` | Request pool tĩnh 16 slot (BSS), generation handle (chống ABA), single-lock `io_lock`, `aio_read_submit`, `aio_read_submit_batch`, `aio_poll`, `aio_wait` (`sleep_prepare` + M8 `IO_EINTR`), `aio_cancel`, `aio_abandon`, `io_owner_exit` (`IO_REQ_ORPHAN`), `io_async_completed_locked`, `io_snapshot_locked`, bất biến kế toán `S=Q+I+C+E`. |
| **Cốt lõi (của Hiếu)** | `kernel/sysio.c`, `kernel/io_user.h` | 9 syscall user-space (`aio_submit`, `aio_submit_batch`, `aio_poll`, `aio_wait`, `aio_release`, `aio_cancel`, `io_set_policy`, `io_set_merge`, `io_stats`), kiểm tra tham số trước khi cấp slot, rollback `aio_abandon` khi `copyout` lỗi. |
| **Cốt lõi (của Hiếu)** | `user/projecttests.c`, `user/iosched.c`, `user/iobench.c` | 28 ca test user-space, leak check (`free_pages`, `free_inodes`), CLI chuyển policy/merge runtime, benchmark `rdtime` 10 MHz. |
| **Liên tầng (Lợi)** | `kernel/io_queue.c` | `ioq_cmd` (1–4 block), `merge_target_locked` (append/prepend, `merge_cap`), `io_queue_remove_locked` (tách command khi cancel giữa dải + re-key), FCFS / SCAN (đảo chiều ở biên) / DEADLINE (`EXPIRE=50`, `BATCH=4`, giữ tuổi qua switch), fallback về child cũ nhất khi `IO_EAGAIN`. |
| **Liên tầng (Hoàng)** | `kernel/virtio_disk.c` | Chuỗi 3 descriptor (header/data/status), `IO_HEAD_STOCK` vs `IO_HEAD_ASYNC` vs `IO_HEAD_ASYNC_MERGED`, bounce buffer cho merged READ, `virtio_disk_intr` reap + fan-out + gọi lại `io_dispatch_locked`. |

---

## Lịch Trình 7 Ngày (2,5–3 giờ / ngày)

### Ngày 1 — Luồng Chạy Tổng Thể End-to-End & Kiến Trúc Lock
- **Đọc & vẽ lại bằng tay (không nhìn tài liệu):**
  - Vẽ sơ đồ 1 request đi từ `user/iobench.c` → `usys.S` (`ecall`) → `syscall()` → `sys_aio_submit_batch()` → `aio_read_submit_batch()` → `io_queue_enqueue_locked()` → `io_dispatch_locked()` → `virtio_disk_try_submit_merged_read()` → QEMU DMA → `virtio_disk_intr()` → `io_async_completed_locked()` → `wakeup(req)` → `aio_wait()` → `copyout()`.
- **Nắm vững quy tắc lock (`io_lock`):**
  - Tại sao chỉ có **1 spinlock duy nhất** (`virtio_disk_io_lock()` = `&disk.vdisk_lock`)? → Loại bỏ hoàn toàn deadlock do đảo thứ tự lock giữa queue, pool và IRQ driver.
  - Quy tắc hàm hậu tố `_locked`: bắt buộc giữ `io_lock`, tuyệt đối không `sleep()`, không `kalloc()`, không `copyin`/`copyout`.
  - Quy tắc `io_owner_exit(pid)` trong `kernel/proc.c`: gọi **trước** khi `kexit()` lấy `p->lock` để không vi phạm thứ tự lock `io_lock -> p->lock` (vì `wakeup()` bên trong `io_lock` có thể chạm `p->lock`).
- **Bài tập tự kiểm cuối ngày 1:** Tự gõ lại trên giấy vòng đời trạng thái: `FREE → ALLOCATED → QUEUED → INFLIGHT → DONE|ERROR → FREE`, ghi rõ hàm nào thực hiện mỗi mũi tên.

### Ngày 2 — Đọc Sâu `kernel/io_request.c` & `kernel/sysio.c` (Từng Dòng Code)
- **Đọc kỹ từng hàm trong `kernel/io_request.c`:**
  1. `io_next_gen()`: tại sao bỏ qua `0`? (Generation `0` không bao giờ hợp lệ; handle cũ sau release luôn bị `io_lookup_handle_locked` trả `IO_ENOENT`).
  2. `aio_wait()`: đọc từng dòng mẫu `sleep_prepare(req)` → `release(lk)` → `sleep()` → `acquire(lk)` → kiểm tra `killed(myproc())` trả `IO_EINTR` và kiểm tra phòng thủ `req->gen != h.gen`.
  3. `aio_cancel()` vs `aio_abandon()` vs `io_owner_exit()`: phân biệt rõ xử lý khi slot đang ở `QUEUED` (gỡ khỏi queue + `IO_ECANCELED`) vs `INFLIGHT` (không thể abort virtio-blk → gắn cờ `IO_REQ_ORPHAN` để IRQ tự thu hồi sau khi DMA xong) vs `DONE/ERROR` (thu hồi ngay).
  4. `io_snapshot_locked()`: 3 bất biến kế toán bắt buộc phải đọc thuộc:
     - `S = Q + I + C + E`
     - `C + E = R + D + X`
     - `IO_NREQ = F + Q + I + D + X`
- **Đọc kỹ `kernel/sysio.c`:**
  - Tại sao `sys_aio_submit` phải gọi `aio_abandon(kh)` nếu `copyout` thất bại? (Nếu không gọi, slot đã submit sẽ bị rò rỉ cho tới khi tiến trình thoát).
- **Bài tập tự kiểm cuối ngày 2:** Giải thích bằng miệng trong 3 phút cơ chế chống **lost wakeup** và chống **use-after-free DMA** khi tiến trình bị `kill()` giữa chừng.

### Ngày 3 — Đọc Hiểu Giao Diện Sang `io_queue.c` (Scheduler & Merge)
- **Đọc 4 vùng trọng tâm trong `kernel/io_queue.c`:**
  1. `merge_target_locked()` (append `end+1` / prepend `start-1`, điều kiện `q.merge_max >= 2`, `blockno < q.merge_cap`, không chồng lấn).
  2. `io_queue_remove_locked()`: khi cancel 1 block ở giữa command 3–4 block → **split** thành 2 command, mỗi nửa tính lại `min_seq` / `min_t` (re-key) và chèn lại đúng thứ tự `min_seq`.
  3. 3 chính sách trong `pick_*`:
     - **FCFS:** chọn command đầu danh sách (`min_seq` nhỏ nhất).
     - **SCAN:** ưu tiên command chứa `logical_head`, sau đó tìm gần nhất theo chiều `UP`/`DOWN`; nếu hết thì ghi nhận `IOQ_EV_BOUNDARY`, đảo chiều (không gửi READ giả ra biên).
     - **DEADLINE:** ưu tiên command có child hết hạn (`ticks - min_t >= 50`), sau đó chọn `start` nhỏ nhất tối đa `IOQ_DL_BATCH = 4` lần liên tiếp, đạt ngưỡng thì ép chọn FIFO để tránh đói.
  4. `io_dispatch_locked()`: khi `virtio_disk_try_submit_merged_read` trả `IO_EAGAIN` (hết bounce buffer hoặc descriptor) → **fallback** tách child cũ nhất gửi READ đơn để đảm bảo tiến độ.
- **Bài tập tự kiểm cuối ngày 3:** Cho hàng đợi gồm 4 request `(blk=500,t=0)`, `(blk=100,t=1)`, `(blk=101,t=2)`, `(blk=900,t=60)`, `head=400, dir=UP`, `merge=4`. Tự chạy tay thứ tự dispatch cho cả 3 policy: FCFS, SCAN, DEADLINE.

### Ngày 4 — Đọc Hiểu `virtio_disk.c` & Hệ Thống Kiểm Thử/Mutant
- **Đọc `kernel/virtio_disk.c`:**
  - Cấu trúc 3 descriptor (`virtq_desc`): desc 0 = `virtio_blk_req` header, desc 1 = data buffer (1024 B hoặc bounce buffer 4096 B), desc 2 = 1-byte status.
  - Bảng `owner[NUM]` (`IO_HEAD_STOCK`, `IO_HEAD_ASYNC`, `IO_HEAD_ASYNC_MERGED`): tại sao stock `virtio_disk_rw()` tự reclaim chain của nó còn async thì **IRQ** (`virtio_disk_intr`) reclaim?
  - Merged READ fan-out trong `virtio_disk_intr()`: copy từng 1024 B từ bounce buffer sang `child[i]->data`, gọi `io_async_completed_locked(child[i], status)`, trả bounce buffer + descriptor chain, rồi gọi `io_dispatch_locked()`.
- **Đọc lại các mutant trong `tests/mutants/`:**
  - Xem nhanh 4 mutant N1–N4 của PTO-42 và 7 mutant `mg-m1..m7` của PTO-40 để nhớ **những lỗi tinh vi nhất** mà hệ thống có thể mắc nếu code sai (ví dụ: không fan-out lỗi, free sớm trước DMA, quên re-key khi split, đếm nhầm command thay vì child).

### Ngày 5 — Luyện Live Coding & Thích Ứng Yêu Cầu Sửa Code (Thực Hành Trên Máy)
*Tạo một nhánh nháp `git checkout -b practice/defense-drills` (sau khi tập xong thì xoá nhánh nháp, không đụng `main`) và tự làm **5 bài tập sửa code tính giờ (mỗi bài 15–20 phút)**:*

1. **Drill 1 (Thêm counter mới — 15 phút):** Thêm bộ đếm `batch_submits` (số lần gọi `aio_read_submit_batch`) vào `io_stats` → `io_snapshot` → `io_user_stats` → in ra trong `iosched`. Build & kiểm `projecttests` vẫn PASS 28/28.
2. **Drill 2 (Thay đổi tham số scheduler — 15 phút):** Thêm syscall hoặc tham số chỉnh `IOQ_DL_BATCH` từ 4 thành 2; giải thích tác động lên throughput và độ công bằng (fairness).
3. **Drill 3 (Chẩn đoán bug cấy sẵn — 20 phút):** Tự cố tình phá 1 dòng trong `kernel/io_request.c`:
   - (a) Bỏ `req->gen = io_next_gen(req->gen);` → chạy `projecttests` → xem ca nào FAIL (`T09-stale-handle`) và giải thích.
   - (b) Bỏ `if (killed(myproc()))` trong `aio_wait` → xem điều gì xảy ra ở `T16-m8-kill-waiter`.
4. **Drill 4 (Viết thêm 1 test case mới — 15 phút):** Viết thêm `T29` vào `user/projecttests.c` kiểm tra `aio_submit_batch` với `count = 0`, `count = 17`, `blocknos = 0` trả về `AIO_EINVAL` và không rò rỉ slot.
5. **Drill 5 (Sửa `iobench` tại chỗ — 15 phút):** Thêm chế độ đo đọc xen kẽ (`blk = 100, 1900, 101, 1899, ...`) vào `user/iobench.c` để minh hoạ sự khác biệt thứ tự phục vụ giữa FCFS và SCAN.

### Ngày 6 — Luyện Trả Lời 15 Câu Hỏi Phản Biện Khó Của Giảng Viên
Tập trả lời thành tiếng (mỗi câu 30–60 giây, đi thẳng vào kỹ thuật + chỉ đúng tên hàm/file):

1. **Tại sao không dùng `kalloc()` cấp phát `struct io_request` động mà dùng mảng tĩnh `io_pool[16]` trong BSS?**
   → Tránh thất bại cấp phát bộ nhớ trên đường I/O, địa chỉ DMA `req->data` cố định suốt vòng đời boot, không có phân mảnh/leak trang (`free_pages` bất biến), và kiểm soát áp lực tài nguyên bằng `IO_EAGAIN` rõ ràng.
2. **Nếu tiến trình gọi `aio_submit()` xong bị `kill()` khi DMA đang chạy (`INFLIGHT`), chuyện gì xảy ra? Có bị ghi đè RAM của tiến trình khác không?**
   → Không. `aio_wait()` thấy `killed(p)` trả `IO_EINTR`, tiến trình vào `kexit()` gọi `io_owner_exit(pid)`. Với slot `INFLIGHT`, `io_owner_exit()` **không** giải phóng ngay mà chỉ gắn cờ `IO_REQ_ORPHAN`. DMA vẫn ghi an toàn vào `req->data` trong BSS; khi IRQ `virtio_disk_intr()` hoàn tất DMA và thu hồi descriptor, `io_async_completed_locked()` thấy `IO_REQ_ORPHAN` mới gọi `io_slot_free_locked()`.
3. **Tại sao phải dùng cặp `(id, gen)` thay vì chỉ truyền `id`?**
   → Chống bài toán ABA / stale handle. Khi slot `id` được giải phóng và cấp phát lại cho request mới, `gen` tăng lên (bỏ qua 0), nên handle cũ gọi `aio_poll`/`aio_release` sẽ bị `io_lookup_handle_locked()` từ chối bằng `IO_ENOENT` thay vì thao tác nhầm lên request mới.
4. **Cơ chế chống lost wakeup trong `aio_wait()` hoạt động thế nào trên bản xv6 mới này?**
   → Bản xv6 này dùng `sleep_prepare(req)` **trong khi vẫn giữ `io_lock`**, sau đó mới `release(lk)` rồi `sleep()`. Nếu IRQ xảy ra ngay giữa `release(lk)` và `sleep()`, `wakeup(req)` sẽ thấy tiến trình đã đăng ký trên channel `req` và đánh dấu thức dậy, nên `sleep()` không bị ngủ mãi mãi.
5. **Đường async READ có làm hỏng buffer cache (`bread`/`bwrite`) và `usertests`/`grind` không?**
   → Không. Đường stock `virtio_disk_rw()` giữ nguyên, dùng chung `vdisk_lock` (`io_lock`) và được phân biệt bằng `owner[head] = IO_HEAD_STOCK` vs `IO_HEAD_ASYNC`. Stock `usertests -q` (CPUS=1 & CPUS=4) và `grind` đều PASS không hồi quy.
6. **Tại sao `aio_submit_batch()` lại cần thiết bên cạnh `aio_submit()`?**
   → Trên QEMU TCG, nếu user gửi từng syscall `aio_submit()` rời rạc, thiết bị hoàn tất 1 block trước khi syscall tiếp theo kịp vào kernel nên hàng đợi luôn trống. `aio_submit_batch()` đưa cả nhóm request vào hàng dưới 1 lần giữ `io_lock` rồi mới `io_dispatch_locked()`, giúp merging gộp 4 block thành 1 lệnh DMA (giảm **75%** số lệnh tuần tự) và để SCAN/DEADLINE có tập request để sắp xếp.
7. **Nếu lệnh gộp 4 block gặp lỗi thiết bị (`status != 0`), chuyện gì xảy ra với 4 child?**
   → `virtio_disk_intr()` fan-out lỗi cho cả 4 child: mỗi child đều nhận `IO_ERROR`, tăng `fanout_errors`, và được `wakeup(child)` để không waiter nào bị treo.
8. **Khi chuyển policy ở runtime (`io_set_policy`), các request đang `QUEUED` và `INFLIGHT` xử lý ra sao?**
   → `io_queue_set_policy_locked()` chỉ đổi `q.policy`, tăng `epoch`/`switches`, ghi `IOQ_EV_SWITCH`. Các request `INFLIGHT` hoàn tất bình thường; các request `QUEUED` giữ nguyên `id/gen/seq/t_enqueue` (nên tuổi DEADLINE được bảo toàn qua lần chuyển policy). Chuyển sang SCAN đặt `logical_head = last_block`, `dir = UP`; chuyển sang DEADLINE đặt `batch_count = 0`.
9. **Chuyện gì xảy ra nếu 1 lệnh gộp bị `IO_EAGAIN` khi submit xuống driver (ví dụ hết bounce buffer)?**
   → `io_dispatch_locked()` không đánh mất command mà thực hiện **fallback**: tách child cũ nhất (`min_seq`) gửi như 1 READ đơn 3-descriptor để đảm bảo luôn tiến triển, các child còn lại giữ nguyên trong queue.
10. **Tại sao trên QEMU TCG, SCAN và FCFS có throughput gần nhau khi tắt merge?**
    → Vì QEMU TCG mô phỏng đĩa trên file RAM/host (không có thời gian dịch đầu từ vật lý `seek time`). Hiệu quả của SCAN/DEADLINE được chứng minh bằng **oracle thứ tự dispatch độc lập** (kiểm chứng mọi event `DISPATCH`/`BOUNDARY`/`EXPIRED`/`FIFO`), còn hiệu quả của **merging** thể hiện rõ qua việc giảm **75% số lệnh virtio-blk** và tăng throughput tuần tự từ ~3.8 MiB/s lên ~5.2–6.0 MiB/s.

### Ngày 7 — Diễn Tập Toàn Bộ Demo 20 Phút & Kiểm Tra Môi Trường
- **Chạy lại kịch bản demo trực tiếp (tính giờ đúng 20 phút):**
  1. `make clean && make` (build 1 lệnh, sạch warning).
  2. `make test-fast` → 5/5 PASS (`projecttests` 28/28 trên CPUS=1 và CPUS=4, leak check 0 page / 0 inode).
  3. `make qemu CPUS=4` → gõ tay trong shell xv6:
     - `iosched` → xem trạng thái ban đầu (`FCFS`, `merge_max=1`).
     - `iosched scan` → `iosched deadline` → `iosched merge 4` → chứng minh chuyển policy/merge runtime.
     - `iobench demo 64` → trình diễn so sánh trực tiếp `STOCK`, `FCFS`, `SCAN`, `DEADLINE` (merge 1 vs 4), chỉ ra **75.0% command reduction** và tốc độ tăng rõ rệt.
  4. Mở `results/bench/final/comparison.svg` và `results/bench/final/summary.md` giải thích số liệu 5 lần lặp (mean ± std).
- **Checklist trước giờ bảo vệ:**
  - Pin laptop đầy, nguồn cắm sẵn, font terminal phóng to dễ đọc (`14–16pt`).
  - Mở sẵn 4 tab editor: `kernel/io_request.c`, `kernel/sysio.c`, `kernel/io_queue.c`, `kernel/virtio_disk.c`.
  - Kiểm tra `git status` sạch và nhớ đúng SHA commit cuối cùng trên GitHub.
