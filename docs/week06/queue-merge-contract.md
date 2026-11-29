# PTO-40 — Contract queue command/child và gộp READ (D24)

**Card:** PTO-40 (Lợi chủ trì). **Review:** Hiếu (oracle/semantics), Hoàng (interface submit,
giới hạn descriptor). **Nền:** `origin/main` `f5a1c04`. **Nhánh:** `week6/loi-pto40-queue`.
**Backend:** PTO-41 `virtio_disk_try_submit_merged_read()` (nhánh `week6/hoang-pto41-multi-block-dma`).

> Trạng thái: **đã code và test MOCK** trên nhánh PTO-40; **READ 2-4 block thật qua scheduler đã
> chạy** trên nhánh ghép `week6/loi-integration-2block` (PTO-40 + PTO-41). Chưa có review chéo.
> Cancel ở mức queue đã có (`io_queue_remove_locked`); `aio_cancel`/owner/exit (M4-M8) **chưa có**
> ở request layer, xem §7.

Tài liệu này bổ sung D18 (trace), D21 (deadline), D22 (switch), D23 (counters) và chốt cách hiện
thực các điểm của `docs/week05/merge-owner-cancel.md` §3.2-§3.3 phía queue. Header là nguồn
chính: `kernel/io_request.h` khối "W6 PTO-40". Hai bên lệch thì sửa cả hai trong cùng PR.

## D24.1 Đối tượng

| Khái niệm | Ở đâu | Ghi chú |
| --- | --- | --- |
| **Child** | slot `struct io_request` trong pool 16 | Caller giữ handle `(id, gen)`. API public không đổi. |
| **Command** | `struct ioq_cmd` nội bộ `io_queue.c` (16 entry tĩnh) | 1..`IOQ_MERGE_MAX_BLOCKS` (=4) block liền kề, `child[i]` là block `start+i`. Không có handle. |
| **Hàng đợi** | danh sách command xếp theo `min_seq` tăng dần | Đúng **một entry / command**. Child không bao giờ xuất hiện rời trước policy. |

Khóa của command = **child cũ nhất**: `min_seq` (seq nhỏ nhất) và `min_t` (`t_enqueue` cũ nhất,
so wrap-safe). Khóa được tính lại sau **mọi** thay đổi tập child. Không đổi layout
`struct io_request` (không thêm field): ánh xạ child → command nằm trong queue (`cmd_of[id]`).

## D24.2 Khi nào gộp

Merge **tắt mặc định** (`max_blocks = 1`): mọi command có đúng 1 child, hành vi trùng tuần 4.
Bật bằng `io_queue_set_merge_locked(max_blocks, cap_blocks)` (test) hoặc build
`-DIOQ_MERGE_BLOCKS=2..4` (chỉ khi có `IO_MERGE_READ` hoặc `IOQ_SELFTEST`; production thiếu
backend thì `IO_EINVAL`, build lỗi nếu ép cờ). Cấu hình chỉ áp cho enqueue **sau**; command
đang có không bị regroup.

Request mới `r` được nhập vào command `c` khi **tất cả** đúng:

1. merge bật, `r` là READ, `dev == ROOTDEV`, `r.blockno < cap_blocks`;
2. `c` còn trong hàng (tức mọi child QUEUED) và `c.nblocks < max_blocks`;
3. `r.blockno == end(c) + 1` (**append**) hoặc `r.blockno + 1 == start(c)` (**prepend**).

Duyệt theo thứ tự hàng: nếu cả hai phía đều được thì **command cũ hơn thắng**. Không nối hai
command có sẵn với nhau. **Vùng trùng**: block đã có trong `c` (hoặc nằm trong dải) không thỏa
điều 3, nên request đó có command riêng (hai READ cùng block vẫn là hai lệnh).

`cap_blocks` là biên dải gộp (mặc định `FSSIZE`). Lý do có biên riêng: lệnh gộp vượt capacity
thiết bị thì QEMU trả lỗi cho **cả lệnh** nên mọi child `ERROR`, kể cả block đọc được nếu đi
đơn. Đã đo trên QEMU (§8, ca `device-error-fanout` và `cap-guard`). Đề xuất cho Hoàng: driver
đọc `capacity` từ virtio config và queue dùng `min(FSSIZE, capacity)`.

## D24.3 Policy trên command

| Policy | Chọn | Tie | Commit sau khi driver nhận |
| --- | --- | --- | --- |
| FCFS | command đầu hàng (`min_seq` nhỏ nhất) | — | — |
| SCAN | (1) command **chứa** head; (2) gần nhất theo chiều: vị trí UP = `start`, DOWN = `end`; (3) biên logic rồi đảo chiều | thứ tự hàng (= `min_seq`) | head = `end` (UP) / `start` (DOWN) |
| DEADLINE | expired theo `min_t` (expiry sớm nhất); batch ≥ 4 → FIFO đầu hàng; không thì `start` thấp nhất | thứ tự hàng | `batch_count` đếm theo **command** |

`last_block` (dùng khi vào SCAN, D22) = block cuối mà đầu đọc dừng: `end` khi chiều UP, `start`
khi DOWN. Với command 1 block mọi quy tắc trùng D14/D21 cũ (đã chạy lại oracle tuần 2-4 + I01,
§8). Switch không đụng queue: không regroup, không đổi `seq/t_enqueue/gen`.

## D24.4 Gỡ child khi còn QUEUED (cancel/cleanup)

`io_queue_remove_locked(req)` (D17) nay hiểu command:

| Vị trí child trong dải | Kết quả |
| --- | --- |
| command 1 block | bỏ command |
| đầu hoặc cuối | thu hẹp `start/nblocks` |
| giữa | **tách** `[start, b-1]` và `[b+1, end]` (`merge_split++`) |

Mỗi phần khóa lại theo child cũ nhất **của nó** và chèn lại theo `min_seq`. Ví dụ ca
`mg-cancel-rekey`: `[80,81]` có `min_seq` 1 từ block 81; gỡ 81 thì `[80]` mang seq 3 và đi
**sau** `[90]` (seq 2). Request vẫn ở state QUEUED khi hàm trả về; request layer quyết định state
tiếp theo (hiện chưa có `aio_cancel`, §7).

## D24.5 Dispatch, EAGAIN và fallback

```
pick command c theo policy (hàm thuần)
n == 1  -> virtio_disk_try_submit_read(child)
n >= 2  -> virtio_disk_try_submit_merged_read(child[0..n-1], n)   // sắp theo block
           IO_EAGAIN -> merge_eagain++, thử child CŨ NHẤT dạng READ đơn (fallback)
IO_EAGAIN (sau fallback nếu có) -> eagain++, dừng, KHÔNG commit gì
IO_EINVAL hoặc mã khác            -> panic (queue chỉ đưa nhóm hợp lệ: lỗi contract)
nhận -> commit: boundary (nếu có), gỡ command (hoặc gỡ child fallback như D24.4),
        một DISPATCH event, head/batch/last_block
```

Fallback gửi child **cũ nhất** để giữ đúng vị trí FCFS và tuổi của dải. Nếu child đó ở giữa
thì dải tách (ca `mg-fallback-mid`). Với `NUM = 8`, thiếu bounce gần như luôn đi kèm thiếu
descriptor (2 lệnh gộp giữ 6/8), nên fallback trên QEMU thật hiếm khi thành công; nó vẫn cần
để không giữ cả dải khi chỉ thiếu bounce (MOCK `mg-fallback`).

## D24.6 Trace và counter

`struct ioq_trace_ev` thêm (append) `nblocks` (1 = READ đơn) và `fallback`. **Một** DISPATCH
event cho mỗi command: `seq = min_seq`, `blockno = start`. Oracle cũ chỉ đọc `seq/blockno` vẫn
đúng khi merge tắt.

`struct ioq_counters` thêm (append): `commands_dispatched`, `merged_commands`, `merged_blocks`,
`merge_append`, `merge_prepend`, `merge_split`, `merge_fallback`, `merge_eagain`, `removed`.
**`dispatched` vẫn đếm child** (`+= nblocks`), nên `S = Q + I + C + E` của D23 giữ nguyên theo
child. Driver: `completed_async` đếm used entry (PTO-41), `completed/errors` đếm child.

## D24.7 Khóa và ngữ cảnh

Không đổi D6: một `io_lock`; mọi hàm `_locked` chạy được trong IRQ, không ngủ/cấp phát/printk.
Pool command tĩnh 16 entry (`IOQ_NCMD = IO_NREQ`): mỗi command có ≥ 1 child nên không thể hết;
khi tách, command cũ có ≥ 3 child nên tổng vẫn ≤ 16. BSS thêm khoảng 16 × 32 B + 16 × 4 B.

## §7 Ngoài phạm vi PTO-40 / còn mở

| Hạng mục | Trạng thái | Ai |
| --- | --- | --- |
| `aio_cancel`, owner, exit, orphan (M4-M6) | Queue sẵn sàng (D24.4); request layer **chưa có** | Hiếu đầu mối, Lợi hỗ trợ unlink |
| Kill-aware wait (M8) | NOT RUN, chờ cơ chế wakeup được review | Hiếu |
| Capacity từ virtio config | đề xuất (§D24.2) | Hoàng |
| Bão hòa 16 child READ thật | MOCK có (`mg-saturate`), thật NOT RUN | Hiếu (PTO-42) |
| Bật merge mặc định | **Không** trong tuần 6 | nhóm |

## §8 Bằng chứng

| Lệnh | Nội dung |
| --- | --- |
| `python3 scripts/check-week06-loi.py` | MOCK 20 ca + config, CPUS=1/4; hồi quy merge tắt (oracle tuần 2, 3, 4, I01); 7 mutant `mg-*` EXPECTED_FAIL; production không có hook/backend gộp |
| `python3 scripts/check-week06-merge-real.py --outdir …` | nhánh ghép: 7 ca READ thật qua scheduler, 1 và 4 vCPU, 35 child, checksum FNV-1a từng child, avail = used = số command |
| `check-week03-scan.py`, `check-week04-policy.py`, `check-week04-oracle-hieu.py` | mutant tuần 3-4 đã sinh lại cho layout command, vẫn EXPECTED_FAIL |

Log và SHA cụ thể: `results/week06/loi-pto40/` và báo cáo tuần 6.
