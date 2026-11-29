// kernel/io_queue_merge_test.c: self-test MOCK cho PTO-40 (Lợi, tuần 6):
// command/child trong queue, gộp append/prepend, tách khi cancel giữa dải,
// fallback READ đơn khi lệnh gộp bị EAGAIN, và ba policy trên command (D24).
//
// Driver giả: 2 chain (như NUM=8 / 3 descriptor), mỗi chain nhận một READ đơn
// hoặc một lệnh gộp; lệnh gộp cần thêm một bounce (mặc định 2). Driver giả
// kiểm đúng contract của virtio_disk_try_submit_merged_read() bên PTO-41
// (2..4 child QUEUED, cùng ROOTDEV, liền kề, không trùng) và trả IO_EINVAL nếu
// queue đưa nhóm sai. Đồng hồ giả cho DEADLINE.
//
// Kernel chỉ kiểm BẤT BIẾN (khóa command, commit khớp trace, mỗi child đúng một
// lần, tuổi/seq/gen giữ nguyên) và IN trace/nhóm child; THỨ TỰ và cách gộp đúng
// do oracle Python tests/cases/ioq_merge.py tự mô phỏng từ contract D24.
// MOCK: không nói gì về DMA thật; READ 2 block thật là PTO-41 + nhánh ghép.
// Chỉ build khi bật: EXTRA_CFLAGS=-DIOQ_SELFTEST.

#ifdef IOQ_SELFTEST

#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "fs.h"
#include "io_request.h"
#include "io_queue_test.h"

#define MNREQ   IO_NREQ // đủ 16 child cho ca bão hòa
#define MCHAINS 2       // 8 descriptor / 3 = 2 chain đồng thời
#define MBOUNCE 2       // 2 bounce 4 KiB như PTO-41
#define MNOPS   48
#define MNSUB   32

enum {
  M_END = 0,
  M_ADD,    // arg: blockno
  M_TICK,   // arg: tick
  M_CAP,    // arg: số chain mở; rồi dispatch
  M_BNC,    // arg: số bounce dùng được; rồi dispatch
  M_DONE,   // hoàn tất chain có chỉ số cao nhất đang bận
  M_SW,     // arg: policy
  M_CANCEL, // arg: chỉ số request (thứ tự ADD) bị gỡ khi còn QUEUED
  M_MERGE,  // arg: max_blocks (cap = FSSIZE)
  M_MCAP,   // arg: cap_blocks (giữ max hiện tại)
  M_SNAP,   // in danh sách command
  M_DRAIN,
};

struct m_op {
  int op;
  int arg;
};

struct m_case {
  char *name;
  int policy;
  uint head; // SCAN: head ban đầu (chiều UP trừ khi dir = DOWN)
  int dir;
  struct m_op ops[MNOPS];
};

#define A(b)  { M_ADD, (b) }
#define T(n)  { M_TICK, (n) }
#define C(n)  { M_CAP, (n) }
#define B(n)  { M_BNC, (n) }
#define DN    { M_DONE, 0 }
#define SW(p) { M_SW, (p) }
#define X(i)  { M_CANCEL, (i) }
#define MG(n) { M_MERGE, (n) }
#define MC(n) { M_MCAP, (n) }
#define SN    { M_SNAP, 0 }
#define DR    { M_DRAIN, 0 }
#define F  IO_POLICY_FCFS
#define S  IO_POLICY_SCAN
#define DL IO_POLICY_DEADLINE
#define UP IO_DIR_UP
#define DW IO_DIR_DOWN

// Fixture giống hệt tests/cases/ioq_merge.py (MERGE_CASES).
static struct m_case m_cases[] = {
  // Merge tắt: block liền kề vẫn là command 1 block (hồi quy hành vi tuần 4).
  { "mg-off", F, 0, UP, { C(0), A(10), A(11), A(12), SN, C(2), DR } },
  // Mốc đầu: 2 block liền kề -> 1 command, 2 child, 1 DISPATCH n=2.
  { "mg-append2", F, 0, UP, { MG(2), C(0), A(10), A(11), SN, C(2), DR } },
  // Prepend: block nhỏ hơn đến sau; offset theo block, khóa = child cũ nhất.
  { "mg-prepend", F, 0, UP, { MG(4), C(0), A(21), A(20), SN, C(2), DR } },
  // Giới hạn: max 2 -> [30,31] [32,33]; max 4 -> [40..43] [44].
  { "mg-limit2", F, 0, UP, { MG(2), C(0), A(30), A(31), A(32), A(33), SN, C(2), DR } },
  { "mg-limit4", F, 0, UP, { MG(4), C(0), A(40), A(41), A(42), A(43), A(44), SN, C(2), DR } },
  // Không liền kề + không regroup: 41 nối vào [40] (cũ hơn), không nối [42].
  { "mg-gap", F, 0, UP, { MG(4), C(0), A(40), A(42), A(41), SN, C(2), DR } },
  // Vùng trùng: block 50 lần hai có command riêng.
  { "mg-overlap", F, 0, UP, { MG(4), C(0), A(50), A(51), A(50), SN, C(2), DR } },
  // Biên capacity (cap 1996 như ảnh fs.img của PTO-41) và biên FSSIZE.
  { "mg-cap", F, 0, UP, { MG(4), MC(1996), C(0), A(1994), A(1995), A(1996), A(1997), SN,
                          MC(FSSIZE), A(1998), A(1999), SN, C(2), DR } },
  // Cancel child giữa dải: tách [60] [62]; không dispatch child đã hủy.
  { "mg-cancel-mid", F, 0, UP, { MG(4), C(0), A(60), A(61), A(62), X(1), SN, C(2), DR } },
  // Cancel đầu/cuối: thu hẹp, không tách.
  { "mg-cancel-end", F, 0, UP, { MG(4), C(0), A(70), A(71), A(72), A(73), X(0), X(3), SN, C(2),
                                 DR } },
  // Cancel child cũ nhất: command được khóa lại theo child còn lại và đổi chỗ.
  { "mg-cancel-rekey", F, 0, UP, { MG(4), C(0), A(81), A(90), A(80), SN, X(0), SN, C(1), DR } },
  // Hết bounce: lệnh gộp EAGAIN -> child cũ nhất đi dạng READ đơn.
  { "mg-fallback", F, 0, UP, { MG(4), C(0), B(0), A(100), A(101), C(1), SN, B(2), DR } },
  // Fallback chọn child cũ nhất ở GIỮA dải -> tách hai phía.
  { "mg-fallback-mid", F, 0, UP, { MG(4), C(0), B(0), A(111), A(110), A(112), C(1), SN, DR } },
  // Hết chain: cả lệnh gộp và fallback đều EAGAIN -> không commit gì.
  { "mg-eagain", F, 0, UP, { MG(4), C(0), A(120), A(121), SN, C(1), A(5), DN, DR } },
  // SCAN UP: vị trí = start; command chứa head đi trước; head sau = end.
  { "mg-scan-up", S, 40, UP, { MG(4), C(0), A(70), A(71), A(20), A(21), A(39), A(40), A(41), A(90),
                               SN, C(1), DR } },
  // SCAN DOWN: vị trí = end; head sau = start; biên 0 rồi đảo chiều.
  { "mg-scan-down", S, 40, DW, { MG(4), C(0), A(30), A(31), A(10), A(60), A(61), SN, C(1), DR } },
  // DEADLINE: tuổi command = child cũ nhất; child trẻ nối vào vẫn đi cùng.
  { "mg-dl-age", DL, 0, UP, { MG(4), C(0), A(200), T(60), A(10), A(201), SN, C(1), DR } },
  // DEADLINE POSITION/FIFO đếm theo command.
  { "mg-dl-batch", DL, 0, UP, { MG(2), C(0), A(900), A(50), A(51), A(40), A(41), A(30), A(31),
                                A(20), A(21), A(10), A(11), C(1), DR } },
  // Switch khi có tải với command gộp: không regroup, không đổi tuổi/seq.
  { "mg-switch", F, 0, UP, { MG(4), C(0), A(300), A(301), A(100), A(101), A(500), A(501), A(502),
                             C(1), SW(S), SN, DN, SW(DL), T(60), DN, SW(F), DR } },
  // Bão hòa 16 child liền kề: 4 command x 4 block, drain sạch.
  { "mg-saturate", F, 0, UP, { MG(4), C(0), A(400), A(401), A(402), A(403), A(404), A(405),
                               A(406), A(407), A(408), A(409), A(410), A(411), A(412), A(413),
                               A(414), A(415), SN, C(2), DR } },
};
#define NMCASE (sizeof(m_cases) / sizeof(m_cases[0]))

#undef A
#undef T
#undef C
#undef B
#undef DN
#undef SW
#undef X
#undef MG
#undef MC
#undef SN
#undef DR
#undef F
#undef S
#undef DL
#undef UP
#undef DW

static struct spinlock mtest_lock;
static struct io_request mreqs[MNREQ];
static int maccepted[MNREQ];
static int mcanceled[MNREQ];
static uint mt0[MNREQ], mseq0[MNREQ], mgen0[MNREQ];

// Chain giả: n == 0 rảnh; n == 1 READ đơn; n >= 2 lệnh gộp (giữ một bounce).
static struct {
  int n;
  int kid[IOQ_MERGE_MAX_BLOCKS];
} chain[MCHAINS];
static int chain_cap;  // số chain đang mở
static int bounce_cap; // số bounce dùng được
static int bad_group;  // số lần queue đưa nhóm sai contract PTO-41

// Nhật ký submit driver nhận: thứ tự và nhóm child.
static struct {
  int n;
  int kid[IOQ_MERGE_MAX_BLOCKS];
} subs[MNSUB];
static int nsubs;
static uint mfake_now;
static int mfails;
static struct ioq_trace_ev mevs[IOQ_TRACE_N];

static uint
mclock(void)
{
  return mfake_now;
}

static int
free_chain(void)
{
  for (int i = 0; i < MCHAINS && i < chain_cap; i++)
    if (chain[i].n == 0)
      return i;
  return -1;
}

static int
bounce_busy(void)
{
  int b = 0;

  for (int i = 0; i < MCHAINS; i++)
    if (chain[i].n >= 2)
      b++;
  return b;
}

static void
log_sub(int n, struct io_request *const *kids)
{
  if (nsubs >= MNSUB)
    panic("ioq_merge: too many submits");
  subs[nsubs].n = n;
  for (int i = 0; i < n; i++)
    subs[nsubs].kid[i] = kids[i]->id;
  nsubs++;
}

static int
msubmit(struct io_request *r)
{
  int s = free_chain();

  if (r->state != IO_QUEUED)
    bad_group++;
  if (s < 0)
    return IO_EAGAIN;
  chain[s].n = 1;
  chain[s].kid[0] = r->id;
  r->state = IO_INFLIGHT;
  maccepted[r->id]++;
  log_sub(1, &r);
  return 0;
}

// Cùng kiểm hợp lệ như virtio_disk_try_submit_merged_read() (PTO-41).
static int
msubmit_merged(struct io_request *const *kids, int n)
{
  uint first = FSSIZE, seen = 0;

  if (kids == 0 || n < 2 || n > IOQ_MERGE_MAX_BLOCKS) {
    bad_group++;
    return IO_EINVAL;
  }
  for (int i = 0; i < n; i++) {
    if (kids[i] == 0 || kids[i]->state != IO_QUEUED || kids[i]->op != IO_OP_READ ||
        kids[i]->dev != ROOTDEV || kids[i]->blockno >= FSSIZE) {
      bad_group++;
      return IO_EINVAL;
    }
    if (kids[i]->blockno < first)
      first = kids[i]->blockno;
  }
  for (int i = 0; i < n; i++) {
    uint off = kids[i]->blockno - first;
    if (off >= (uint)n || (seen & (1U << off))) {
      bad_group++;
      return IO_EINVAL;
    }
    seen |= 1U << off;
  }
  int s = free_chain();
  if (s < 0 || bounce_busy() >= bounce_cap)
    return IO_EAGAIN;
  chain[s].n = n;
  for (int i = 0; i < n; i++) {
    chain[s].kid[i] = kids[i]->id;
    kids[i]->state = IO_INFLIGHT;
    maccepted[kids[i]->id]++;
  }
  log_sub(n, kids);
  return 0;
}

static int
minflight(void)
{
  int c = 0;

  for (int i = 0; i < MCHAINS; i++)
    if (chain[i].n)
      c++;
  return c;
}

// IRQ giả: chain cao nhất đang bận hoàn tất; fan-out DONE cho mọi child.
static void
mcomplete(void)
{
  for (int s = MCHAINS - 1; s >= 0; s--) {
    if (chain[s].n == 0)
      continue;
    for (int i = 0; i < chain[s].n; i++) {
      mreqs[chain[s].kid[i]].status = 0;
      mreqs[chain[s].kid[i]].state = IO_DONE;
    }
    chain[s].n = 0;
    io_dispatch_locked();
    return;
  }
}

static void
mcheck(char *c, char *name, int ok)
{
  printk("IOQMERGE %s CHK %s %s\n", c, name, ok ? "PASS" : "FAIL");
  if (!ok)
    mfails++;
}

// Bất biến của danh sách command (D24.1): khóa = child cũ nhất, child[i] có
// block start+i, mọi child QUEUED, hàng xếp min_seq tăng hẳn, tổng block = count.
static int
cmd_invariants(int max_blocks)
{
  struct ioq_cmd_view v;
  int total = 0, ncmd = io_queue_ncmd_locked();
  uint prev_seq = 0;

  for (int k = 0; k < ncmd; k++) {
    if (io_queue_cmd_view_locked(k, &v) != 0)
      return 0;
    if (v.nblocks < 1 || (int)v.nblocks > max_blocks || (k > 0 && v.min_seq <= prev_seq))
      return 0;
    uint ms = 0, mt = 0;
    for (int i = 0; i < (int)v.nblocks; i++) {
      int id = v.child[i];
      if (id < 0 || id >= MNREQ || mreqs[id].state != IO_QUEUED ||
          mreqs[id].blockno != v.start + i)
        return 0;
      if (i == 0 || mreqs[id].enqueue_seq < ms)
        ms = mreqs[id].enqueue_seq;
      if (i == 0 || (int)(mreqs[id].t_enqueue - mt) < 0)
        mt = mreqs[id].t_enqueue;
    }
    if (ms != v.min_seq || mt != v.min_t)
      return 0;
    prev_seq = v.min_seq;
    total += v.nblocks;
  }
  return io_queue_cmd_view_locked(ncmd, &v) == -1 && total == io_queue_count_locked();
}

// Trạng thái đã commit phải khớp phát lại trace; dispatched đếm CHILD.
static int
mcommit_consistent(int policy0, uint head0, int dir0)
{
  struct ioq_policy_state ps;
  struct ioq_scan_state ss;
  struct ioq_counters c;
  int n, nd = 0, ns = 0, pol = policy0, dir = dir0, has_last = 0;
  uint head = head0, batch = 0, epoch = 0, nchild = 0, merged = 0;

  io_queue_get_policy_state_locked(&ps);
  io_queue_get_scan_state_locked(&ss);
  io_queue_get_counters_locked(&c);
  n = io_queue_trace_snapshot_locked(mevs, IOQ_TRACE_N);
  for (int k = 0; k < n; k++) {
    struct ioq_trace_ev *e = &mevs[k];
    if (e->kind == IOQ_EV_DISPATCH) {
      nd++;
      nchild += e->nblocks;
      if (e->nblocks >= 2)
        merged++;
      has_last = 1;
    } else if (e->kind == IOQ_EV_SWITCH) {
      ns++;
      pol = e->policy;
    }
    head = e->head_after;
    dir = e->dir_after;
    batch = e->batch_after;
    epoch = e->epoch;
  }
  return ps.policy == pol && ss.policy == pol && ps.epoch == epoch && ps.batch_count == batch &&
         ss.logical_head == head && ss.direction == dir && ps.has_last == has_last &&
         c.dispatched == nchild && c.commands_dispatched == (uint)nd &&
         c.merged_commands == merged && c.policy_switches == (uint)ns && c.trace_overflow == 0;
}

static void
print_cmds(char *name)
{
  struct ioq_cmd_view v;

  for (int k = 0; io_queue_cmd_view_locked(k, &v) == 0; k++) {
    printk("IOQMERGE %s Q k=%d start=%d n=%d mseq=%d mt=%d ch=", name, k, v.start, v.nblocks,
           v.min_seq, v.min_t);
    for (int i = 0; i < (int)v.nblocks; i++)
      printk("%d%s", v.child[i], i + 1 < (int)v.nblocks ? "," : "");
    printk("\n");
  }
  printk("IOQMERGE %s QEND ncmd=%d count=%d\n", name, io_queue_ncmd_locked(),
         io_queue_count_locked());
}

static void
run_mcase(struct m_case *mc)
{
  struct ioq_counters c;
  int nreq = 0, ok_inv = 1, ok_commit = 1, ok_age = 1, ok_drain, max_blocks = 1;
  uint cap = FSSIZE;

  acquire(&mtest_lock);
  io_queue_init();
  io_queue_set_submit_for_test(msubmit);
  io_queue_set_submit_merged_for_test(msubmit_merged);
  io_queue_set_clock_for_test(mclock);
  io_queue_set_policy(mc->policy);
  io_queue_set_scan_start_for_test(mc->head, mc->dir);
  mfake_now = 1000;
  memset(chain, 0, sizeof(chain));
  memset(mreqs, 0, sizeof(mreqs));
  memset(maccepted, 0, sizeof(maccepted));
  memset(mcanceled, 0, sizeof(mcanceled));
  nsubs = 0;
  bad_group = 0;
  chain_cap = MCHAINS;
  bounce_cap = MBOUNCE;

  for (int k = 0; k < MNOPS && mc->ops[k].op != M_END; k++) {
    const struct m_op *op = &mc->ops[k];
    switch (op->op) {
    case M_ADD:
      if (nreq >= MNREQ)
        panic("ioq_merge: fixture too big");
      mreqs[nreq].id = nreq;
      mreqs[nreq].gen = 1;
      mreqs[nreq].op = IO_OP_READ;
      mreqs[nreq].dev = ROOTDEV;
      mreqs[nreq].blockno = op->arg;
      mreqs[nreq].head = IO_NIL;
      mreqs[nreq].state = IO_ALLOCATED;
      io_queue_enqueue_locked(&mreqs[nreq]);
      mt0[nreq] = mreqs[nreq].t_enqueue;
      mseq0[nreq] = mreqs[nreq].enqueue_seq;
      mgen0[nreq] = mreqs[nreq].gen;
      nreq++;
      io_dispatch_locked(); // như aio_read_submit
      break;
    case M_TICK:
      mfake_now += op->arg;
      break;
    case M_CAP:
      chain_cap = op->arg;
      io_dispatch_locked();
      break;
    case M_BNC:
      bounce_cap = op->arg;
      io_dispatch_locked();
      break;
    case M_DONE:
      mcomplete();
      break;
    case M_SW:
      io_queue_set_policy_locked((enum io_policy)op->arg);
      break;
    case M_CANCEL:
      if (op->arg < 0 || op->arg >= nreq || mreqs[op->arg].state != IO_QUEUED)
        panic("ioq_merge: bad cancel fixture");
      io_queue_remove_locked(&mreqs[op->arg]);
      mreqs[op->arg].state = IO_SLOT_FREE; // mock: cancel = rời queue, không dispatch
      mcanceled[op->arg] = 1;
      break;
    case M_MERGE:
      if (io_queue_set_merge_locked(op->arg, cap) != 0)
        panic("ioq_merge: set_merge");
      max_blocks = op->arg;
      break;
    case M_MCAP:
      if (io_queue_set_merge_locked(max_blocks, (uint)op->arg) != 0)
        panic("ioq_merge: set_merge cap");
      cap = (uint)op->arg;
      break;
    case M_SNAP:
      print_cmds(mc->name);
      break;
    case M_DRAIN:
      chain_cap = MCHAINS;
      bounce_cap = MBOUNCE;
      io_dispatch_locked();
      for (int guard = 0; guard < 100 && minflight() > 0; guard++)
        mcomplete();
      break;
    }
    if (!cmd_invariants(max_blocks < 1 ? 1 : IOQ_MERGE_MAX_BLOCKS))
      ok_inv = 0;
    if (!mcommit_consistent(mc->policy, mc->head, mc->dir))
      ok_commit = 0;
  }

  io_queue_get_counters_locked(&c);
  int ncancel = 0;
  ok_drain = io_queue_count_locked() == 0 && io_queue_ncmd_locked() == 0 && minflight() == 0 &&
             c.enqueued == (uint)nreq;
  for (int i = 0; i < nreq; i++) {
    if (mcanceled[i]) {
      ncancel++;
      if (maccepted[i] != 0)
        ok_drain = 0;
    } else if (maccepted[i] != 1 || mreqs[i].state != IO_DONE) {
      ok_drain = 0;
    }
    if (mreqs[i].t_enqueue != mt0[i] || mreqs[i].enqueue_seq != mseq0[i] ||
        mreqs[i].gen != mgen0[i])
      ok_age = 0;
  }
  if (c.dispatched != (uint)(nreq - ncancel) || c.removed != (uint)ncancel)
    ok_drain = 0;
  int n = io_queue_trace_snapshot_locked(mevs, IOQ_TRACE_N);
  io_queue_init();
  io_queue_set_clock_for_test(0);
  io_queue_set_submit_merged_for_test(0);
  io_queue_set_submit_for_test(0);
  release(&mtest_lock);

  mcheck(mc->name, "cmd-invariants", ok_inv);
  mcheck(mc->name, "commit-matches-trace", ok_commit);
  mcheck(mc->name, "drain-each-once", ok_drain);
  mcheck(mc->name, "age-seq-gen-kept", ok_age);
  mcheck(mc->name, "driver-contract", bad_group == 0);
  for (int k = 0; k < nsubs; k++) {
    printk("IOQMERGE %s SUB k=%d n=%d ch=", mc->name, k, subs[k].n);
    for (int i = 0; i < subs[k].n; i++)
      printk("%d%s", subs[k].kid[i], i + 1 < subs[k].n ? "," : "");
    printk("\n");
  }
  for (int k = 0; k < n; k++) {
    struct ioq_trace_ev *e = &mevs[k];
    if (e->kind == IOQ_EV_DISPATCH)
      printk("IOQMERGE %s EV D pol=%d rsn=%d seq=%d blk=%d n=%d fb=%d hb=%d ha=%d db=%d da=%d "
             "bat=%d ep=%d\n",
             mc->name, e->policy, e->reason, e->seq, e->blockno, e->nblocks, e->fallback,
             e->head_before, e->head_after, e->dir_before, e->dir_after, e->batch_after,
             e->epoch);
    else if (e->kind == IOQ_EV_BOUNDARY)
      printk("IOQMERGE %s EV B bnd=%d hb=%d ha=%d db=%d da=%d ep=%d\n", mc->name, e->boundary,
             e->head_before, e->head_after, e->dir_before, e->dir_after, e->epoch);
    else
      printk("IOQMERGE %s EV S old=%d new=%d hb=%d ha=%d da=%d bat=%d ep=%d\n", mc->name,
             e->old_policy, e->policy, e->head_before, e->head_after, e->dir_after,
             e->batch_after, e->epoch);
  }
  printk("IOQMERGE %s CNT disp=%d cmds=%d mc=%d mb=%d app=%d pre=%d split=%d fb=%d meg=%d "
         "rm=%d eagain=%d\n",
         mc->name, c.dispatched, c.commands_dispatched, c.merged_commands, c.merged_blocks,
         c.merge_append, c.merge_prepend, c.merge_split, c.merge_fallback, c.merge_eagain,
         c.removed, c.eagain);
  printk("IOQMERGE %s END n=%d\n", mc->name, n);
}

// Đối số sai của io_queue_set_merge_locked() không được đổi gì.
static void
run_merge_config_case(void)
{
  int ok = 1;

  acquire(&mtest_lock);
  io_queue_init();
  if (io_queue_set_merge_locked(0, FSSIZE) != IO_EINVAL) ok = 0;
  if (io_queue_set_merge_locked(IOQ_MERGE_MAX_BLOCKS + 1, FSSIZE) != IO_EINVAL) ok = 0;
  if (io_queue_set_merge_locked(2, 0) != IO_EINVAL) ok = 0;
  if (io_queue_set_merge_locked(2, FSSIZE + 1) != IO_EINVAL) ok = 0;
  if (io_queue_set_merge_locked(IOQ_MERGE_MAX_BLOCKS, FSSIZE) != 0) ok = 0;
  if (io_queue_set_merge_locked(1, FSSIZE) != 0) ok = 0;
  io_queue_init();
  release(&mtest_lock);
  mcheck("mg-config", "einval-no-change", ok);
}

void
ioq_merge_selftest(void)
{
  initlock(&mtest_lock, "ioq_merge_test");
  run_merge_config_case();
  for (int i = 0; i < NMCASE; i++)
    run_mcase(&m_cases[i]);
  printk("IOQMERGE DONE fail=%d\n", mfails);
}

#endif // IOQ_SELFTEST
