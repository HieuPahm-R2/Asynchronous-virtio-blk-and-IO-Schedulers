// kernel/io_queue.c: pending queue + dispatcher (W2-L01 FCFS, W3-L01 SCAN logic,
// W4-L01 deadline, W4-L02 runtime switch, W6 PTO-40 command/merge; Lợi).
// Contract: kernel/io_request.h, docs/week02/interface.md (D5, D6, D8),
// docs/week03/interface.md (D11-D20), docs/week04/interface.md (D21/D22) và
// docs/week06/queue-merge-contract.md (D24, PTO-40).
//
// Queue chỉ quyết định THỨ TỰ và gọi driver. Không cấp/thu hồi slot (việc của
// io_request.c) và không đụng descriptor/bounce (việc của virtio_disk.c).
// Mọi hàm *_locked: người gọi đang giữ io_lock (= virtio_disk_io_lock()),
// không acquire lại, không ngủ, không cấp phát, không printk (có thể chạy trong IRQ).
//
// W6 (D24): phần tử của hàng đợi là COMMAND, không phải request. Một command
// phủ 1..IOQ_MERGE_MAX_BLOCKS block liền kề; mỗi block là một child (slot mà
// caller giữ handle). Merge tắt (max_blocks = 1) thì mọi command có đúng một
// child và hành vi giống hệt tuần 4. Danh sách command luôn xếp theo min_seq
// (seq của child cũ nhất) nên "thứ tự liên kết = thứ tự seq" vẫn đúng cho
// tie-break của cả ba policy.
//
// Policy (trên command):
//   - FCFS (mặc định, production): command có min_seq nhỏ nhất = đầu hàng.
//   - SCAN logic (chỉ chọn được trong build test, D19): vị trí theo chiều,
//     UP dùng start, DOWN dùng end. Command chứa logical_head được chọn trước.
//     Hết ứng viên thì ghi sự kiện biên logic (0 hoặc FSSIZE-1) rồi đảo chiều.
//     Không phát READ giả tới biên (D15). Sau dispatch head = end (UP)/start (DOWN).
//   - DEADLINE (D21): tuổi command = tuổi child cũ nhất (min_t). Có command quá
//     hạn thì lấy expiry sớm nhất, hòa theo min_seq. Không có: start thấp nhất;
//     sau IOQ_DL_BATCH lần chọn theo vị trí liên tiếp thì lấy FIFO cũ nhất.
// Chọn (pick) là hàm thuần; head/direction/batch/trace/unlink chỉ được commit SAU
// khi driver nhận. IO_EAGAIN không commit gì cả (D16). Command gộp bị EAGAIN thì
// thử gửi child cũ nhất dạng READ đơn (fallback, D24.5); vẫn EAGAIN thì dừng.

#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "io_request.h"
#include "io_queue_test.h"

#define IOQ_NCMD IO_NREQ // mỗi command có >= 1 child nên không bao giờ vượt pool

#if defined(IO_MERGE_READ) && IO_MERGE_MAX_CHILDREN != IOQ_MERGE_MAX_BLOCKS
#error "io_queue.c: queue merge limit must equal the driver child limit"
#endif

#ifndef IOQ_MERGE_BLOCKS
#define IOQ_MERGE_BLOCKS 1 // production: merge tắt; build test bật bằng -DIOQ_MERGE_BLOCKS=2
#endif
#if IOQ_MERGE_BLOCKS < 1 || IOQ_MERGE_BLOCKS > IOQ_MERGE_MAX_BLOCKS
#error "io_queue.c: IOQ_MERGE_BLOCKS out of range"
#endif
#if IOQ_MERGE_BLOCKS > 1 && !defined(IO_MERGE_READ) && !defined(IOQ_SELFTEST)
#error "io_queue.c: IOQ_MERGE_BLOCKS > 1 needs the merged backend (IO_MERGE_READ)"
#endif

struct ioq_cmd {
  int used;
  int next;      // command kế tiếp trong hàng (chỉ số cmds[]), IO_NIL ở cuối
  uint start;    // block đầu của dải
  uint nblocks;  // 1..IOQ_MERGE_MAX_BLOCKS
  int child[IOQ_MERGE_MAX_BLOCKS]; // id request của block start+i
  uint min_seq;  // enqueue_seq nhỏ nhất trong các child (khóa FCFS/tie)
  uint min_t;    // t_enqueue cũ nhất trong các child (khóa DEADLINE)
};

static struct {
  int head;                          // command đầu hàng (min_seq nhỏ nhất), IO_NIL nếu rỗng
  int tail;                          // command cuối hàng
  int count;                         // số request (child) QUEUED
  int ncmd;                          // số command trong hàng
  uint next_seq;                     // enqueue_seq kế tiếp, bắt đầu từ 1
  struct io_request *by_id[IO_NREQ]; // id -> request đang nằm trong hàng
  int cmd_of[IO_NREQ];               // id -> command chứa request, IO_NIL nếu không
  struct ioq_cmd cmds[IOQ_NCMD];
  struct ioq_counters cnt;

  // Cấu hình merge cho các enqueue SAU (D24.2).
  int merge_max;  // 1 = tắt
  uint merge_cap; // dải gộp phải < merge_cap (FSSIZE hoặc capacity thiết bị)
#ifdef IO_MERGE_READ
  // PTO-42 (Hiếu) test-only brake: while set, io_dispatch_locked() returns at
  // once so the acceptance suite can queue a whole group before dispatching.
  int hold_dispatch;
#endif

  // Trạng thái điều phối đã commit (D13). FCFS không dùng head/direction.
  enum io_policy policy;
  uint logical_head;
  enum io_dir direction;

  // W4-L01/L02: trạng thái deadline/switch đã commit.
  uint batch_count; // số lần DEADLINE chọn theo vị trí liên tiếp
  uint last_block;  // block cuối của dispatch thành công gần nhất, mọi policy
  int has_last;     // 0 cho tới dispatch thành công đầu tiên
  uint epoch;       // +1 mỗi lần switch đã commit

  // Trace hữu hạn các sự kiện đã commit (D18); tràn thì đếm, không ghi đè.
  struct ioq_trace_ev trace[IOQ_TRACE_N];
  int ntrace;
} q;

// Driver nhận request. Bản thật gọi thẳng try-submit của Hoàng (W2-H01,
// PTO-41); build self-test thay bằng driver giả, không cần driver thật để link.
#ifdef IOQ_SELFTEST
static int (*submit_fn)(struct io_request *);
static int (*submit_merged_fn)(struct io_request *const *, int);

void
io_queue_set_submit_for_test(int (*fn)(struct io_request *))
{
  submit_fn = fn;
}

void
io_queue_set_submit_merged_for_test(int (*fn)(struct io_request *const *, int))
{
  submit_merged_fn = fn;
}
#else
#define submit_fn virtio_disk_try_submit_read
#ifdef IO_MERGE_READ
#define submit_merged_fn virtio_disk_try_submit_merged_read
#else
// Không có backend gộp: merge_max luôn là 1 nên hàm này không bao giờ được gọi.
static int
submit_merged_fn(struct io_request *const *children, int count)
{
  panic("io_queue: merged submit without backend");
  return IO_EINVAL;
}
#endif
#endif

// Nguồn thời gian của deadline = ticks của xv6 (đơn vị tick, ~100 ms trên QEMU
// mặc định của pin). Đọc một word KHÔNG lấy tickslock, giống t_enqueue tuần 2:
// giữ io_lock rồi acquire tickslock sẽ mở thêm một thứ tự khóa không cần thiết.
// Build self-test có thể thay bằng đồng hồ giả để fixture xác định.
#ifdef IOQ_SELFTEST
static uint (*clock_fn)(void);

void
io_queue_set_clock_for_test(uint (*fn)(void))
{
  clock_fn = fn;
}

static uint
now_locked(void)
{
  return clock_fn ? clock_fn() : ticks;
}
#else
static uint
now_locked(void)
{
  return ticks;
}
#endif

// Tuổi wrap-safe của command = tuổi child cũ nhất: đúng khi tuổi thực < 2^31
// tick (miền đã chốt ở D21).
static int
dl_expired(struct ioq_cmd *c, uint now)
{
  return (int)(now - c->min_t) >= IOQ_DL_READ_EXPIRE;
}

static struct io_request *
child_req(struct ioq_cmd *c, int i)
{
  return q.by_id[c->child[i]];
}

static uint
cmd_end(struct ioq_cmd *c)
{
  return c->start + c->nblocks - 1;
}

void
io_queue_init(void)
{
  memset(&q, 0, sizeof(q));
  q.head = IO_NIL;
  q.tail = IO_NIL;
  q.next_seq = 1;
  for (int i = 0; i < IO_NREQ; i++)
    q.cmd_of[i] = IO_NIL;
  q.merge_max = IOQ_MERGE_BLOCKS; // production: 1 = tắt
  q.merge_cap = virtio_disk_merge_limit();
  q.policy = IO_POLICY_FCFS; // D13/D19: production luôn FCFS
  q.logical_head = 0;
  q.direction = IO_DIR_UP;
}

static int
cmd_alloc_locked(void)
{
  for (int i = 0; i < IOQ_NCMD; i++) {
    if (!q.cmds[i].used) {
      memset(&q.cmds[i], 0, sizeof(q.cmds[i]));
      q.cmds[i].used = 1;
      q.cmds[i].next = IO_NIL;
      return i;
    }
  }
  panic("io_queue: no command"); // ncmd <= số child <= IO_NREQ
  return IO_NIL;
}

static void
cmd_free_locked(int ci)
{
  q.cmds[ci].used = 0;
}

// Khóa của command = child cũ nhất. Gọi lại sau MỌI thay đổi tập child.
static void
cmd_rekey_locked(struct ioq_cmd *c)
{
  for (int i = 0; i < (int)c->nblocks; i++) {
    struct io_request *r = child_req(c, i);
    if (i == 0 || r->enqueue_seq < c->min_seq)
      c->min_seq = r->enqueue_seq;
    if (i == 0 || (int)(r->t_enqueue - c->min_t) < 0)
      c->min_t = r->t_enqueue;
  }
}

// Chèn command vào hàng theo min_seq tăng dần. Command mới tạo luôn có min_seq
// lớn nhất nên đi vào cuối (O(1)); chỉ command vừa tách/thu hẹp mới phải duyệt.
static void
list_insert_locked(int ci)
{
  struct ioq_cmd *c = &q.cmds[ci];
  int prev = IO_NIL, cur = q.head;

  if (q.tail != IO_NIL && q.cmds[q.tail].min_seq < c->min_seq) {
    c->next = IO_NIL; // đường thường: command mới, nối sau tail
    q.cmds[q.tail].next = ci;
    q.tail = ci;
    q.ncmd++;
    return;
  }
  while (cur != IO_NIL && q.cmds[cur].min_seq < c->min_seq) {
    prev = cur;
    cur = q.cmds[cur].next;
  }
  c->next = cur;
  if (prev == IO_NIL)
    q.head = ci;
  else
    q.cmds[prev].next = ci;
  if (cur == IO_NIL)
    q.tail = ci;
  q.ncmd++;
}

static void
list_unlink_locked(int ci)
{
  int prev = IO_NIL, cur;

  for (cur = q.head; cur != IO_NIL && cur != ci; cur = q.cmds[cur].next)
    prev = cur;
  if (cur == IO_NIL)
    panic("io_queue_unlink: missing");
  if (prev == IO_NIL)
    q.head = q.cmds[ci].next;
  else
    q.cmds[prev].next = q.cmds[ci].next;
  if (q.tail == ci)
    q.tail = prev;
  q.cmds[ci].next = IO_NIL;
  q.ncmd--;
}

// D24.2: tìm command nhận req theo append (end+1) hoặc prepend (start-1).
// Duyệt theo thứ tự hàng (min_seq) nên nếu cả hai phía đều được thì command cũ
// hơn thắng; không nối hai command lại với nhau (không regroup).
static int
merge_target_locked(struct io_request *req, int *prepend)
{
  if (q.merge_max < 2 || req->op != IO_OP_READ || req->dev != ROOTDEV ||
      req->blockno >= q.merge_cap)
    return IO_NIL;
  for (int ci = q.head; ci != IO_NIL; ci = q.cmds[ci].next) {
    struct ioq_cmd *c = &q.cmds[ci];
    // An out-of-range singleton can still be queued for the single READ path.
    // A later in-range prepend must not absorb it into a merged command.
    if ((int)c->nblocks >= q.merge_max || cmd_end(c) >= q.merge_cap)
      continue;
    if (c->start + c->nblocks == req->blockno) {
      *prepend = 0;
      return ci;
    }
    if (req->blockno + 1 == c->start) {
      *prepend = 1;
      return ci;
    }
  }
  return IO_NIL;
}

// Thêm req vào hàng. Merge tắt (hoặc không có dải liền kề): command mới ở CUỐI
// hàng; vì enqueue_seq tăng dần, đầu hàng luôn là command có seq nhỏ nhất.
// Merge bật: req thành child của command có sẵn; khóa command không đổi vì req
// trẻ nhất. Queue không bao giờ đầy: số child <= IO_NREQ = số slot của pool.
void
io_queue_enqueue_locked(struct io_request *req)
{
  int ci, prepend = 0;

  if (req->state != IO_ALLOCATED)
    panic("io_queue_enqueue: state");
  if (req->id < 0 || req->id >= IO_NREQ || q.by_id[req->id] != 0)
    panic("io_queue_enqueue: id");

  req->enqueue_seq = q.next_seq++; // dưới io_lock -> không bao giờ trùng
  req->t_enqueue = now_locked(); // tuổi deadline tính từ đây, không reset (D21/D22)
  req->next = IO_NIL;
  req->state = IO_QUEUED;
  q.by_id[req->id] = req;
  q.count++;
  q.cnt.enqueued++;

  ci = merge_target_locked(req, &prepend);
  if (ci != IO_NIL) {
    struct ioq_cmd *c = &q.cmds[ci];
    if (prepend) {
      for (int i = (int)c->nblocks; i > 0; i--)
        c->child[i] = c->child[i - 1];
      c->child[0] = req->id;
      c->start = req->blockno;
      q.cnt.merge_prepend++;
    } else {
      c->child[c->nblocks] = req->id;
      q.cnt.merge_append++;
    }
    c->nblocks++;
    q.cmd_of[req->id] = ci;
    cmd_rekey_locked(c); // không đổi (req trẻ nhất), giữ để bất biến hiển nhiên
    return;
  }

  ci = cmd_alloc_locked();
  q.cmds[ci].start = req->blockno;
  q.cmds[ci].nblocks = 1;
  q.cmds[ci].child[0] = req->id;
  q.cmd_of[req->id] = ci;
  cmd_rekey_locked(&q.cmds[ci]);
  list_insert_locked(ci);
}

// Gỡ một child khỏi command của nó (D24.4). Block đầu/cuối: thu hẹp. Block
// giữa: tách thành [start, b-1] và [b+1, end]. Mỗi phần được tính lại khóa
// theo child cũ nhất CỦA NÓ và chèn lại theo min_seq. Không đổi seq/t_enqueue
// của child nào. req không còn trong hàng sau khi trả về.
static void
detach_locked(struct io_request *req)
{
  if (req->id < 0 || req->id >= IO_NREQ || q.by_id[req->id] != req ||
      q.cmd_of[req->id] == IO_NIL)
    panic("io_queue_unlink: not queued");

  int ci = q.cmd_of[req->id];
  struct ioq_cmd *c = &q.cmds[ci];
  int k = (int)(req->blockno - c->start);
  int n = (int)c->nblocks;

  if (k < 0 || k >= n || c->child[k] != req->id)
    panic("io_queue_unlink: child map");

  list_unlink_locked(ci);
  q.by_id[req->id] = 0;
  q.cmd_of[req->id] = IO_NIL;
  req->next = IO_NIL;
  q.count--;

  if (n == 1) {
    cmd_free_locked(ci);
    return;
  }
  if (k == 0) {
    for (int i = 0; i < n - 1; i++)
      c->child[i] = c->child[i + 1];
    c->start++;
    c->nblocks--;
  } else if (k == n - 1) {
    c->nblocks--;
  } else {
    int di = cmd_alloc_locked();
    struct ioq_cmd *d = &q.cmds[di];
    d->start = req->blockno + 1;
    d->nblocks = (uint)(n - k - 1);
    for (int i = 0; i < (int)d->nblocks; i++) {
      d->child[i] = c->child[k + 1 + i];
      q.cmd_of[d->child[i]] = di;
    }
    c->nblocks = (uint)k;
    cmd_rekey_locked(d);
    list_insert_locked(di);
    q.cnt.merge_split++;
  }
  cmd_rekey_locked(c);
  list_insert_locked(ci);
}

// D17: gỡ đúng một request QUEUED ở vị trí bất kỳ (test unlink, cancel về sau).
// Không gỡ INFLIGHT/DONE/ERROR: driver/IRQ sở hữu chúng. Request vẫn ở state
// QUEUED; người gọi (cancel/cleanup tương lai) tự quyết định state tiếp theo.
// W6: child của command gộp chỉ rời một mình (thu hẹp hoặc tách, D24.4).
void
io_queue_remove_locked(struct io_request *req)
{
  if (req->state != IO_QUEUED)
    panic("io_queue_remove: state");
  detach_locked(req);
  q.cnt.removed++;
}

// Policy FCFS: command đầu hàng.
static struct ioq_cmd *
fcfs_pick_locked(void)
{
  return q.head == IO_NIL ? 0 : &q.cmds[q.head];
}

// Vị trí của command theo chiều quét: biên mà đầu đọc gặp trước.
static uint
scan_pos(struct ioq_cmd *c, enum io_dir dir)
{
  return dir == IO_DIR_UP ? c->start : cmd_end(c);
}

// Ứng viên gần head nhất theo chiều dir (D14 bước 2). Duyệt theo thứ tự hàng
// = thứ tự min_seq, chỉ thay khi "gần hơn" hẳn, nên cùng vị trí thì giữ seq nhỏ.
static struct ioq_cmd *
scan_nearest_locked(enum io_dir dir)
{
  struct ioq_cmd *best = 0;

  for (int ci = q.head; ci != IO_NIL; ci = q.cmds[ci].next) {
    struct ioq_cmd *c = &q.cmds[ci];
    uint p = scan_pos(c, dir);
    if (dir == IO_DIR_UP) {
      if (p > q.logical_head && (best == 0 || p < scan_pos(best, dir)))
        best = c;
    } else {
      if (p < q.logical_head && (best == 0 || p > scan_pos(best, dir)))
        best = c;
    }
  }
  return best;
}

// SCAN logic (D14/D15, D24.3), hàm thuần: không sửa trạng thái.
// *newdir = chiều sau khi chọn; *boundary = 1 nếu phải ghi sự kiện biên trước
// khi dispatch candidate (chỉ commit nếu driver nhận).
static struct ioq_cmd *
scan_pick_locked(enum io_dir *newdir, int *boundary)
{
  struct ioq_cmd *c;

  *newdir = q.direction;
  *boundary = 0;
  if (q.head == IO_NIL)
    return 0;

  // Bước 1: command chứa head (single: block == head), min_seq nhỏ nhất.
  // Mỗi command hoặc chứa head, hoặc nằm hẳn trên/dưới head, nên bước 3 luôn
  // có ứng viên.
  for (int ci = q.head; ci != IO_NIL; ci = q.cmds[ci].next) {
    c = &q.cmds[ci];
    if (c->start <= q.logical_head && q.logical_head <= cmd_end(c))
      return c;
  }

  // Bước 2: gần nhất theo chiều hiện tại.
  if ((c = scan_nearest_locked(q.direction)) != 0)
    return c;

  // Bước 3: biên logic tạm, đảo chiều rồi chọn lại.
  *boundary = 1;
  *newdir = q.direction == IO_DIR_UP ? IO_DIR_DOWN : IO_DIR_UP;
  if ((c = scan_nearest_locked(*newdir)) == 0)
    panic("io_queue: scan no candidate"); // queue khác rỗng => không thể xảy ra
  return c;
}

// DEADLINE (D21, D24.3), hàm thuần: trả candidate và lý do; không sửa batch/trace.
static struct ioq_cmd *
deadline_pick_locked(uint now, enum ioq_reason *rsn)
{
  struct ioq_cmd *best = 0;

  *rsn = IOQ_RSN_NONE;
  if (q.head == IO_NIL)
    return 0;

  // Bước 1: expired có expiry sớm nhất (tuổi = child cũ nhất), hòa min_seq.
  for (int ci = q.head; ci != IO_NIL; ci = q.cmds[ci].next) {
    struct ioq_cmd *c = &q.cmds[ci];
    if (!dl_expired(c, now))
      continue;
    if (best == 0 || (int)(c->min_t - best->min_t) < 0)
      best = c;
  }
  if (best) {
    *rsn = IOQ_RSN_EXPIRED;
    return best;
  }

  // Bước 2: chạm giới hạn batch -> FIFO cũ nhất (đầu hàng, min_seq nhỏ nhất).
  if (q.batch_count >= IOQ_DL_BATCH) {
    *rsn = IOQ_RSN_FIFO;
    return &q.cmds[q.head];
  }

  // Bước 3: start thấp nhất, hòa min_seq (chỉ thay khi nhỏ hơn hẳn).
  for (int ci = q.head; ci != IO_NIL; ci = q.cmds[ci].next) {
    struct ioq_cmd *c = &q.cmds[ci];
    if (best == 0 || c->start < best->start)
      best = c;
  }
  *rsn = IOQ_RSN_POSITION;
  return best;
}

static void
trace_add_locked(struct ioq_trace_ev *ev)
{
  if (q.ntrace < IOQ_TRACE_N)
    q.trace[q.ntrace++] = *ev;
  else
    q.cnt.trace_overflow++;
}

#ifdef IO_POLICY_HW_SELFTEST
void
ioq_hw_trace_reset_locked_for_test(void)
{
  if (q.count != 0)
    panic("real trace reset: queued");
  q.ntrace = 0;
}
#endif


// Child cũ nhất của command (min_seq): child được gửi khi fallback (D24.5).
static struct io_request *
cmd_oldest_locked(struct ioq_cmd *c)
{
  for (int i = 0; i < (int)c->nblocks; i++)
    if (child_req(c, i)->enqueue_seq == c->min_seq)
      return child_req(c, i);
  panic("io_queue: no oldest child");
}

// Gửi xuống driver càng nhiều càng tốt theo policy.
// Gặp IO_EAGAIN (sau fallback, nếu có) thì dừng và KHÔNG commit gì: command ở
// nguyên chỗ, child giữ enqueue_seq, vẫn QUEUED; head/direction/trace/boundary
// giữ nguyên. Lần completion/submit sau sẽ gọi lại hàm này; không spin chờ.
void
io_dispatch_locked(void)
{
  struct ioq_cmd *c;
  enum io_dir newdir;
  enum ioq_reason rsn;
  int boundary;

#ifdef IO_MERGE_READ
  if (q.hold_dispatch)
    return;
#endif

  for (;;) {
    // Recheck expired trước MỖI lần chọn (D21): now đọc lại mỗi vòng.
    newdir = q.direction;
    boundary = 0;
    rsn = IOQ_RSN_NONE;
    if (q.policy == IO_POLICY_SCAN)
      c = scan_pick_locked(&newdir, &boundary);
    else if (q.policy == IO_POLICY_DEADLINE)
      c = deadline_pick_locked(now_locked(), &rsn);
    else
      c = fcfs_pick_locked();
    if (c == 0)
      return; // queue rỗng: không boundary, không đổi head/direction (R1)

    int n = (int)c->nblocks;
    struct io_request *kids[IOQ_MERGE_MAX_BLOCKS];
    for (int i = 0; i < n; i++) {
      kids[i] = child_req(c, i);
      if (kids[i] == 0 || kids[i]->state != IO_QUEUED)
        panic("io_dispatch: state");
    }

    struct io_request *single = 0; // != 0: gửi một child dạng READ đơn
    int fallback = 0;
    int rc;
    if (n == 1) {
      single = kids[0];
      rc = submit_fn(single);
    } else {
      rc = submit_merged_fn(kids, n);
      if (rc == IO_EAGAIN) {
        // D24.5: thiếu bounce/descriptor cho lệnh gộp. Không giữ cả dải chờ:
        // thử child cũ nhất dạng READ đơn (giữ đúng vị trí FCFS/tuổi của dải).
        q.cnt.merge_eagain++;
        single = cmd_oldest_locked(c);
        fallback = 1;
        rc = submit_fn(single);
      }
    }
    if (rc == IO_EAGAIN) {
      q.cnt.eagain++;
      return;
    }
    if (rc != 0)
      panic("io_dispatch: submit"); // contract: try-submit chỉ trả 0 hoặc IO_EAGAIN
    // Driver đã đặt INFLIGHT trước khi publish. Thiết bị có thể đã báo xong
    // (DONE/ERROR), nhưng không thể vẫn còn QUEUED.
    if (single) {
      if (single->state == IO_QUEUED)
        panic("io_dispatch: accepted but QUEUED");
    } else {
      for (int i = 0; i < n; i++)
        if (kids[i]->state == IO_QUEUED)
          panic("io_dispatch: merged child QUEUED");
    }

    // ---- commit (driver đã nhận) ----
    struct ioq_trace_ev ev;
    if (boundary) {
      memset(&ev, 0, sizeof(ev));
      ev.kind = IOQ_EV_BOUNDARY;
      ev.policy = q.policy;
      ev.head_before = ev.head_after = q.logical_head; // không có I/O tới biên
      ev.dir_before = q.direction;
      ev.dir_after = newdir;
      ev.boundary = q.direction == IO_DIR_UP ? FSSIZE - 1 : 0;
      ev.old_policy = q.policy;
      ev.batch_after = q.batch_count;
      ev.epoch = q.epoch;
      trace_add_locked(&ev);
      q.cnt.boundary_events++;
      q.direction = newdir;
    }

    uint ev_seq, ev_start, ev_n, last;
    if (single) {
      ev_seq = single->enqueue_seq;
      ev_start = single->blockno;
      ev_n = 1;
      last = single->blockno;
      detach_locked(single); // single thường: bỏ command; fallback: thu hẹp/tách
      if (fallback)
        q.cnt.merge_fallback++;
    } else {
      int ci = (int)(c - q.cmds);
      ev_seq = c->min_seq;
      ev_start = c->start;
      ev_n = (uint)n;
      // Đầu đọc dừng ở biên cuối theo chiều đi: UP -> end, DOWN -> start.
      last = q.direction == IO_DIR_UP ? cmd_end(c) : c->start;
      list_unlink_locked(ci);
      for (int i = 0; i < n; i++) {
        q.by_id[kids[i]->id] = 0;
        q.cmd_of[kids[i]->id] = IO_NIL;
        kids[i]->next = IO_NIL;
      }
      for (int i = 0; i < n; i++)
        kids[i]->flags |= IO_REQ_MERGED;
      q.count -= n;
      cmd_free_locked(ci);
      q.cnt.merged_commands++;
      q.cnt.merged_blocks += (uint)n;
    }

    memset(&ev, 0, sizeof(ev));
    ev.kind = IOQ_EV_DISPATCH;
    ev.policy = q.policy;
    ev.seq = ev_seq;
    ev.blockno = ev_start;
    ev.start = ev_start;
    ev.nblocks = ev_n;
    ev.fallback = (uint)fallback;
    ev.head_before = q.logical_head;
    ev.dir_before = q.direction;
    if (q.policy == IO_POLICY_SCAN)
      q.logical_head = last;
    if (q.policy == IO_POLICY_DEADLINE) {
      if (rsn == IOQ_RSN_POSITION) {
        q.batch_count++;
      } else {
        q.batch_count = 0; // EXPIRED/FIFO mở batch mới
        if (rsn == IOQ_RSN_EXPIRED)
          q.cnt.dl_expired++;
        else
          q.cnt.dl_fifo++;
      }
    }
    // D22: nhớ block dispatch cuối ở MỌI policy (logical_head chỉ đổi ở SCAN).
    q.last_block = last;
    q.has_last = 1;
    ev.head_after = q.logical_head;
    ev.dir_after = q.direction;
    ev.reason = rsn;
    ev.batch_after = q.batch_count;
    ev.old_policy = q.policy;
    ev.epoch = q.epoch;
    trace_add_locked(&ev);
    q.cnt.dispatched += ev_n; // đếm CHILD (D24.6)
    q.cnt.commands_created++;
    q.cnt.commands_dispatched++;
  }
}

// D24.2: cấu hình merge cho các enqueue sau. Kiểm hết đối số TRƯỚC khi đổi.
int
io_queue_set_merge_locked(int max_blocks, uint cap_blocks)
{
  if (max_blocks < 1 || max_blocks > IOQ_MERGE_MAX_BLOCKS)
    return IO_EINVAL;
  if (cap_blocks == 0 || cap_blocks > FSSIZE)
    return IO_EINVAL;
#if !defined(IO_MERGE_READ) && !defined(IOQ_SELFTEST)
  if (max_blocks > 1)
    return IO_EINVAL; // build không có backend gộp
#endif
  q.merge_max = max_blocks;
  q.merge_cap = cap_blocks;
  return 0;
}

int
io_queue_get_merge_max_locked(void)
{
  return q.merge_max;
}

#ifdef IO_MERGE_SCHED_SELFTEST
uint
ioq_test_merge_limit_locked(void)
{
  if (!holding(virtio_disk_io_lock()))
    panic("merge limit lock");
  return q.merge_cap;
}
#endif

int
io_queue_ncmd_locked(void)
{
  return q.ncmd;
}

int
io_queue_cmd_view_locked(int idx, struct ioq_cmd_view *out)
{
  int ci = q.head;

  for (int i = 0; ci != IO_NIL && i < idx; i++)
    ci = q.cmds[ci].next;
  if (idx < 0 || ci == IO_NIL)
    return -1;
  memset(out, 0, sizeof(*out));
  out->start = q.cmds[ci].start;
  out->nblocks = q.cmds[ci].nblocks;
  out->min_seq = q.cmds[ci].min_seq;
  out->min_t = q.cmds[ci].min_t;
  for (int i = 0; i < IOQ_MERGE_MAX_BLOCKS; i++)
    out->child[i] = i < (int)q.cmds[ci].nblocks ? q.cmds[ci].child[i] : IO_NIL;
  return 0;
}

int
io_queue_count_locked(void)
{
  return q.count;
}

void
io_queue_get_counters_locked(struct ioq_counters *out)
{
  *out = q.cnt;
}

// Trace kiểu tuần 2: enqueue_seq của các DISPATCH theo thứ tự (oracle FCFS cũ).
int
io_queue_trace_locked(uint *out, int max)
{
  int n = 0;

  for (int i = 0; i < q.ntrace && n < max; i++)
    if (q.trace[i].kind == IOQ_EV_DISPATCH)
      out[n++] = q.trace[i].seq;
  return n;
}

void
io_queue_get_scan_state_locked(struct ioq_scan_state *out)
{
  out->policy = q.policy;
  out->logical_head = q.logical_head;
  out->direction = q.direction;
  out->boundary_events = q.cnt.boundary_events;
}

int
io_queue_trace_snapshot_locked(struct ioq_trace_ev *out, int max)
{
  int n = q.ntrace < max ? q.ntrace : max;

  for (int i = 0; i < n; i++)
    out[i] = q.trace[i];
  return n;
}

void
io_queue_get_policy_state_locked(struct ioq_policy_state *out)
{
  out->policy = q.policy;
  out->epoch = q.epoch;
  out->switches = q.cnt.policy_switches;
  out->batch_count = q.batch_count;
  out->last_block = q.last_block;
  out->has_last = q.has_last;
}

static int
policy_valid(int policy)
{
  return policy == IO_POLICY_FCFS || policy == IO_POLICY_SCAN ||
         policy == IO_POLICY_DEADLINE;
}

// W4-L02 (D22): đổi policy khi đang có tải, tại điểm giữa hai lần dispatch
// (người gọi giữ io_lock nên không có pick nào đang chạy dở). Không đụng queue
// hay request: id/gen/seq/t_enqueue giữ nguyên, INFLIGHT của policy cũ hoàn tất
// bình thường qua IRQ. Không dispatch ở đây; lần pick kế tiếp dùng policy mới.
int
io_queue_set_policy_locked(enum io_policy policy)
{
  struct ioq_trace_ev ev;

  if (!policy_valid(policy))
    return IO_EINVAL; // kiểm enum TRƯỚC mọi thay đổi
  if (policy == q.policy)
    return 0; // no-op: không tăng epoch/counter, không ghi event

  memset(&ev, 0, sizeof(ev));
  ev.kind = IOQ_EV_SWITCH;
  ev.old_policy = q.policy;
  ev.policy = policy;
  ev.head_before = q.logical_head;
  ev.dir_before = q.direction;

  if (policy == IO_POLICY_SCAN) {
    q.logical_head = q.has_last ? q.last_block : 0;
    q.direction = IO_DIR_UP;
  }
  if (policy == IO_POLICY_DEADLINE)
    q.batch_count = 0;
  q.policy = policy;
  q.epoch++;
  q.cnt.policy_switches++;

  ev.head_after = q.logical_head;
  ev.dir_after = q.direction;
  ev.batch_after = q.batch_count;
  ev.epoch = q.epoch;
  trace_add_locked(&ev);
  return 0;
}

#if defined(IOQ_SELFTEST) || defined(IO_HW_SELFTEST)
// TEST-ONLY (D19): chọn policy trước request đầu tiên (cấu hình boot/test,
// không phải switch: không tăng epoch, không ghi event). Đổi khi có tải thì
// dùng io_queue_set_policy_locked() (D22).
void
io_queue_set_policy(enum io_policy policy)
{
  if (q.count != 0 || q.cnt.enqueued != 0)
    panic("io_queue_set_policy: queue used");
  if (!policy_valid(policy))
    panic("io_queue_set_policy: policy");
  q.policy = policy;
}
#endif

#ifdef IOQ_SELFTEST
// TEST-ONLY: đặt head/direction ban đầu cho fixture oracle (ví dụ head=40).
// Cùng điều kiện như set_policy: chỉ khi queue chưa từng nhận request.
void
io_queue_set_scan_start_for_test(uint head, int dir)
{
  if (q.count != 0 || q.cnt.enqueued != 0)
    panic("io_queue_set_scan_start: queue used");
  if (head >= FSSIZE || (dir != IO_DIR_UP && dir != IO_DIR_DOWN))
    panic("io_queue_set_scan_start: arg");
  q.logical_head = head;
  q.direction = dir;
}
#endif

#ifdef IO_MERGE_SELFTEST
// ---------------------------------------------------------------------------
// PTO-42 (Hiếu) test-only controls for the acceptance suite
// (kernel/io_accept_test.c). None of these symbols exists in a production or
// backend-only build. With the PTO-40 queue, "merge on" means later enqueues
// may join a QUEUED READ command up to IOQ_MERGE_MAX_BLOCKS blocks (D24.2).
// ---------------------------------------------------------------------------
void
ioq_test_set_merge(int on)
{
  struct spinlock *lk = virtio_disk_io_lock();
  acquire(lk);
  if (io_queue_set_merge_locked(on ? IOQ_MERGE_MAX_BLOCKS : 1, q.merge_cap) != 0)
    panic("ioq_test_set_merge");
  release(lk);
}

void
ioq_test_hold_dispatch(int hold)
{
  struct spinlock *lk = virtio_disk_io_lock();
  acquire(lk);
  q.hold_dispatch = hold != 0;
  release(lk);
}

int
ioq_test_dispatch_held(void)
{
  int v;

  acquire(virtio_disk_io_lock());
  v = q.hold_dispatch;
  release(virtio_disk_io_lock());
  return v;
}

void
ioq_test_kick_dispatch(void)
{
  struct spinlock *lk = virtio_disk_io_lock();
  acquire(lk);
  io_dispatch_locked();
  release(lk);
}
#endif
