//
// kernel/io_accept_test.c -- W6-I02 acceptance selftest for PTO-42.
//
// Runs only in the -DIO_ACCEPT_SELFTEST build (never in production, never in the
// PTO-41 backend-only build). Two layers:
//
//   1. Calls io_merge_selftest() first: the PTO-41 driver-backend cases still run
//      (real QEMU DMA, one used entry per merged command, checksums, EAGAIN,
//      EINVAL). Their output is the IO-MERGE: ... block.
//   2. Runs the PTO-42 cases: merged READ through the *queue* (2/3/4 blocks,
//      prepend, overflow fallback, capacity edge, three policies, switch under
//      load), lifecycle (cancel QUEUED, INFLIGHT orphan, done-on-exit,
//      stale/double release, pool exhaustion), device-error fan-out, and the
//      negative-control guard (refuse to merge an INFLIGHT child).
//
// The kernel checks its own invariants and prints one structured line per case
// (`IO-ACCEPT: case=...`). The host-side independent oracle in
// scripts/check-week06-hieu.py recomputes the expected child checksums, command
// counts and accounting from the fixture/formula spec, and compares them with
// the printed actual values; it also builds four mutants and asserts that the
// matching case catches each one.
//
// Test-only code: it may busy-wait on a bounded tick count and panic on a
// timeout so a faulty kernel/mutant stops the boot deterministically.
//
#ifdef IO_ACCEPT_SELFTEST

#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "virtio.h"
#include "io_request.h"

#define ACC_MAX_CHILDREN 4
#define ACC_MAX_SUBMIT IO_NREQ
#define ACC_WAIT_TICKS 100 // ~10 s at 100 ms/tick: generous for QEMU TCG
#define FIXTURE_BASE 1968  // first block the host fixture writes
// The host copies the image and truncates its last 4 blocks (PTO-41 device-error
// case), so the highest block that a real DMA can read is FSSIZE-1-4 = 1995.
#define FIXTURE_TRIM 4
#define FIXTURE_LAST (FSSIZE - 1 - FIXTURE_TRIM)

struct acc_group {
  int n;
  uint block[ACC_MAX_SUBMIT];
  struct io_handle h[ACC_MAX_SUBMIT];
};

// One measurement window: request-layer + driver snapshots before the case, and
// the failure count at entry so the case can report PASS/FAIL on its own.
struct acc_win {
  struct io_snapshot req0;
  struct io_merge_test_snapshot drv0;
  int f0;
};

static int acc_failures;

static void
acc_fail(const char *casename, const char *what)
{
  printk("IO-ACCEPT: FAIL case=%s check=%s\n", casename, what);
  acc_failures++;
}

static void
acc_check(int ok, const char *casename, const char *what)
{
  if (!ok)
    acc_fail(casename, what);
}

#define ACC_EQ(name, got, want, what) acc_check((int)(got) == (int)(want), (name), (what))

static void
acc_drv(struct io_merge_test_snapshot *out)
{
  struct spinlock *lk = virtio_disk_io_lock();

  acquire(lk);
  virtio_merge_test_snapshot_locked(out);
  release(lk);
}

static void
acc_win_begin(struct acc_win *w)
{
  io_get_snapshot(&w->req0);
  acc_drv(&w->drv0);
  w->f0 = acc_failures;
}

static int
acc_case_passed(struct acc_win *w)
{
  return acc_failures == w->f0;
}

static void
acc_delta_check(const char *name, struct acc_win *w, const char *what)
{
  struct io_snapshot a;
  struct io_merge_test_snapshot da;

  io_get_snapshot(&a);
  acc_drv(&da);
  printk("IO-ACCEPT: case=%s d_submitted=%d d_completed=%d d_errors=%d "
         "d_released=%d d_commands=%d d_merged_cmds=%d d_merged_blocks=%d "
         "d_dispatched=%d d_canceled=%d d_orphan=%d d_fanout=%d d_fallback=%d "
         "d_epoch=%d d_published=%d d_reaped=%d last_block=%d free_req=%d "
         "free_desc=%d free_bounce=%d %s\n",
         name,
         (int)(a.submitted - w->req0.submitted),
         (int)(a.completed - w->req0.completed),
         (int)(a.errors - w->req0.errors),
         (int)(a.released - w->req0.released),
         (int)(a.commands_dispatched - w->req0.commands_dispatched),
         (int)(a.merged_commands - w->req0.merged_commands),
         (int)(a.merged_blocks - w->req0.merged_blocks),
         (int)(a.dispatched - w->req0.dispatched),
         (int)(a.canceled - w->req0.canceled),
         (int)(a.orphan_reclaimed - w->req0.orphan_reclaimed),
         (int)(a.fanout_errors - w->req0.fanout_errors),
         (int)(a.merge_fallback - w->req0.merge_fallback),
         (int)(a.epoch - w->req0.epoch),
         (int)(da.published - w->drv0.published),
         (int)(da.reaped - w->drv0.reaped),
         (int)a.last_block,
         (int)a.free_req,
         (int)a.desc.free_desc,
         (int)da.free_bounce,
         acc_case_passed(w) ? "PASS" : "FAIL");
  (void)what;
}

// Bounded wait for one child. Returns 0 for DONE, IO_EIO for ERROR, or aborts
// the boot on timeout/stale so a missing completion is a loud FAIL, not a hang.
static int
acc_wait_one(const char *name, struct io_handle h)
{
  uint start = ticks;

  for (;;) {
    int p = aio_poll(h);

    if (p == 1)
      return 0;
    if (p == IO_EIO)
      return IO_EIO;
    if (p < 0) {
      acc_fail(name, "wait-stale-handle");
      return p;
    }
    if ((int)(ticks - start) > ACC_WAIT_TICKS) {
      printk("IO-ACCEPT: ABORT case=%s check=wait-timeout\n", name);
      panic("io_accept wait timeout");
    }
  }
}

// Independent fixture check: the host writes block b byte i as
// (b*17 + i*31 + (i/256)*7) mod 256 and knows the expected FNV-1a; the kernel
// only reports the actual checksum, so the host remains the oracle.
static int
acc_verify_child(const char *name, uint block, struct io_handle h)
{
  uchar *data = aio_data(h);
  uint sum = 2166136261U;

  if (data == 0) {
    acc_fail(name, "done-without-data");
    return -1;
  }
  for (uint i = 0; i < BSIZE; i++) {
    uchar want = (uchar)(block * 17 + i * 31 + (i >> 8) * 7);
    if (data[i] != want) {
      acc_fail(name, "child-byte-mismatch");
      return -1;
    }
    sum = (sum ^ data[i]) * 16777619U;
  }
  printk("IO-ACCEPT: child case=%s block=%d bytes=%d fnv1a=%x\n", name,
         (int)block, BSIZE, sum);
  return 0;
}

static void
acc_release_all(const char *name, struct acc_group *g)
{
  for (int i = 0; i < g->n; i++)
    ACC_EQ(name, aio_release(g->h[i]), 0, "release");
}

// Submit `count` single-block READs while the dispatcher is held so they are
// all QUEUED when the controlled dispatch runs.
static void
acc_queue_group(const char *name, struct acc_group *g, uint first, int count,
                int reverse)
{
  g->n = 0;
  for (int i = 0; i < count; i++) {
    uint block = reverse ? first + (uint)(count - 1 - i) : first + (uint)i;
    int rc = aio_read_submit(ROOTDEV, block, &g->h[i]);

    ACC_EQ(name, rc, 0, "submit");
    if (rc != 0)
      return;
    ACC_EQ(name, aio_poll(g->h[i]), 0, "child queued");
    g->block[i] = block;
    g->n++;
  }
}

// Wait, verify and release a group of successful children; fills *completed.
static void
acc_finish_ok(const char *name, struct acc_group *g, int *completed)
{
  for (int i = 0; i < g->n; i++) {
    if (acc_wait_one(name, g->h[i]) == 0) {
      (*completed)++;
      acc_verify_child(name, g->block[i], g->h[i]);
    } else {
      acc_fail(name, "child-terminal");
    }
  }
  acc_release_all(name, g);
}

// ---------------------------------------------------------------------------
// M1/M2: merged READ through the queue, append and prepend order.
// ---------------------------------------------------------------------------
static void
case_merge_append(const char *name, uint first, int count)
{
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  struct io_merge_test_snapshot da;
  int completed = 0;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, first, count, 0);
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);

  io_get_snapshot(&a);
  acc_drv(&da);
  ACC_EQ(name, a.commands_dispatched - w.req0.commands_dispatched, 1, "one-device-command");
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "one-merged-command");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, count, "merged-blocks");
  ACC_EQ(name, a.dispatched - w.req0.dispatched, count, "children-dispatched");
  ACC_EQ(name, a.completed - w.req0.completed, count, "completed");
  ACC_EQ(name, a.errors - w.req0.errors, 0, "no-errors");
  ACC_EQ(name, da.published - w.drv0.published, 1, "one-published");
  ACC_EQ(name, da.reaped - w.drv0.reaped, 1, "one-reaped");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  ACC_EQ(name, a.desc.free_desc, NUM, "free-desc-drained");
  ACC_EQ(name, da.free_bounce, 2, "free-bounce-drained");
  acc_check(completed == count, name, "completed-count");
  acc_delta_check(name, &w, "append");
}

static void
case_merge_prepend(void)
{
  const char *name = "M2-prepend-4";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  struct io_merge_test_snapshot da;
  int completed = 0;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  // Newest (highest) block submitted first => FCFS anchor is the top block and
  // the planner has to grow the range by prepending lower blocks.
  acc_queue_group(name, &g, FIXTURE_BASE + 11, 4, 1); // 1979,1978,1977,1976
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);

  io_get_snapshot(&a);
  acc_drv(&da);
  ACC_EQ(name, a.commands_dispatched - w.req0.commands_dispatched, 1, "one-device-command");
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "one-merged-command");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 4, "merged-blocks");
  ACC_EQ(name, a.dispatched - w.req0.dispatched, 4, "children-dispatched");
  ACC_EQ(name, a.completed - w.req0.completed, 4, "completed");
  ACC_EQ(name, da.published - w.drv0.published, 1, "one-published");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_check(completed == 4, name, "completed-count");
  acc_delta_check(name, &w, "prepend");
}

// ---------------------------------------------------------------------------
// M3: overflow (5 adjacent => 4 merged + 1 single) and capacity edge.
// ---------------------------------------------------------------------------
static void
case_merge_overflow(void)
{
  const char *name = "M3-overflow-5";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  struct io_merge_test_snapshot da;
  int completed = 0;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 12, 5, 0); // 1980..1984
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);

  io_get_snapshot(&a);
  acc_drv(&da);
  ACC_EQ(name, a.commands_dispatched - w.req0.commands_dispatched, 2, "merge-4-plus-single");
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "one-merged-command");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 4, "merged-blocks");
  ACC_EQ(name, a.dispatched - w.req0.dispatched, 5, "children-dispatched");
  ACC_EQ(name, a.completed - w.req0.completed, 5, "completed");
  ACC_EQ(name, da.published - w.drv0.published, 2, "two-published");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_check(completed == 5, name, "completed-count");
  acc_delta_check(name, &w, "overflow");
}

static void
case_capacity_edge(void)
{
  const char *name = "M3-capacity-edge-3";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_LAST - 2, 3, 0); // 1993..1995: last readable blocks
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);

  io_get_snapshot(&a);
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "merged-at-capacity-edge");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 3, "merged-blocks");
  ACC_EQ(name, a.completed - w.req0.completed, 3, "completed");
  ACC_EQ(name, a.errors - w.req0.errors, 0, "no-errors");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_check(completed == 3, name, "completed-count");
  acc_delta_check(name, &w, "capacity");
}

// ---------------------------------------------------------------------------
// M4: cancel one QUEUED child in the middle of a would-be merged range.
// ---------------------------------------------------------------------------
static void
case_cancel_queued(void)
{
  const char *name = "M4-cancel-queued";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 17, 4, 0); // 1985..1988
  ACC_EQ(name, aio_cancel(g.h[2]), 0, "cancel-middle-child");
  ACC_EQ(name, aio_poll(g.h[2]), IO_EIO, "canceled-child-error");
  ACC_EQ(name, (aio_data(g.h[2]) == 0), 1, "canceled-child-no-data");
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();

  // The canceled block splits the range: [1985,1986] merge, 1988 single.
  for (int i = 0; i < g.n; i++) {
    if (i == 2)
      continue;
    if (acc_wait_one(name, g.h[i]) == 0) {
      completed++;
      acc_verify_child(name, g.block[i], g.h[i]);
    } else {
      acc_fail(name, "surviving-child-terminal");
    }
  }
  for (int i = 0; i < g.n; i++) {
    if (i == 2)
      ACC_EQ(name, aio_poll(g.h[i]), IO_EIO, "canceled-still-terminal");
    ACC_EQ(name, aio_release(g.h[i]), 0, "release-child");
  }

  io_get_snapshot(&a);
  ACC_EQ(name, a.completed - w.req0.completed, 3, "completed");
  ACC_EQ(name, a.errors - w.req0.errors, 1, "canceled-error");
  ACC_EQ(name, a.canceled - w.req0.canceled, 1, "canceled-counter");
  ACC_EQ(name, a.commands_dispatched - w.req0.commands_dispatched, 2, "two-commands");
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "merged-2-blocks");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 2, "merged-blocks");
  ACC_EQ(name, a.dispatched - w.req0.dispatched, 3, "canceled-not-dispatched");
  ACC_EQ(name, a.released - w.req0.released, 4, "released-all");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_check(completed == 3, name, "surviving-count");
  acc_delta_check(name, &w, "cancel");
}

// ---------------------------------------------------------------------------
// M5: owner exits while its merged command is INFLIGHT => ORPHAN, then the IRQ
// completion fans out and auto-frees; no early free, no leaked slot.
// ---------------------------------------------------------------------------
static void
case_orphan_inflight(void)
{
  const char *name = "M5-orphan-inflight";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  uint start;

  acc_win_begin(&w);
  virtio_test_hold_used(1);
  // Queue the whole group first and dispatch it as ONE merged command, then stop
  // acking the used ring so the command stays INFLIGHT while the owner exits.
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 21, 4, 0); // 1989..1992
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  ACC_EQ(name, aio_poll(g.h[0]), 0, "group-inflight-before-exit");
  io_owner_exit(myproc()->pid);
  io_owner_exit(myproc()->pid); // idempotent: nothing left to mark
  virtio_test_hold_used(0);     // reap the real DMA completion now

  // The completion must auto-free all four slots without any caller release.
  start = ticks;
  for (;;) {
    io_get_snapshot(&a);
    if (a.inflight == 0 && a.free_req == IO_NREQ)
      break;
    if ((int)(ticks - start) > ACC_WAIT_TICKS) {
      printk("IO-ACCEPT: ABORT case=%s check=orphan-drain-timeout\n", name);
      panic("io_accept orphan drain");
    }
  }
  for (int i = 0; i < g.n; i++) {
    ACC_EQ(name, aio_poll(g.h[i]), IO_ENOENT, "orphan-handle-stale");
    ACC_EQ(name, aio_release(g.h[i]), IO_ENOENT, "orphan-release-stale");
  }
  io_get_snapshot(&a);
  ACC_EQ(name, a.completed - w.req0.completed, 4, "completed-after-fanout");
  ACC_EQ(name, a.errors - w.req0.errors, 0, "no-errors");
  ACC_EQ(name, a.orphan_reclaimed - w.req0.orphan_reclaimed, 4, "orphan-reclaimed");
  ACC_EQ(name, a.released - w.req0.released, 4, "auto-released-once");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 4, "merged-blocks");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_delta_check(name, &w, "orphan");
}

// ---------------------------------------------------------------------------
// M6: owner exits while the merged READs are still QUEUED => cancel + auto-free,
// nothing reaches the device.
// ---------------------------------------------------------------------------
static void
case_exit_queued(void)
{
  const char *name = "M6-exit-queued";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 24, 4, 0); // 1992..1995
  io_owner_exit(myproc()->pid);
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch(); // queue is empty: must dispatch nothing

  for (int i = 0; i < g.n; i++) {
    ACC_EQ(name, aio_poll(g.h[i]), IO_ENOENT, "queued-handle-stale");
    ACC_EQ(name, aio_release(g.h[i]), IO_ENOENT, "queued-release-stale");
  }
  io_get_snapshot(&a);
  ACC_EQ(name, a.completed - w.req0.completed, 0, "nothing-completed");
  ACC_EQ(name, a.errors - w.req0.errors, 4, "canceled-as-error");
  ACC_EQ(name, a.canceled - w.req0.canceled, 4, "canceled-counter");
  ACC_EQ(name, a.released - w.req0.released, 4, "auto-released-once");
  ACC_EQ(name, a.commands_dispatched - w.req0.commands_dispatched, 0, "nothing-dispatched");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 0, "no-merged-blocks");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_delta_check(name, &w, "exit-queued");
}

// ---------------------------------------------------------------------------
// M7: stale handle after a completed single READ: poll/release/cancel all say
// ENOENT and the slot was released exactly once (no double free).
// ---------------------------------------------------------------------------
static void
case_stale_handle(void)
{
  const char *name = "M7-stale-handle";
  struct acc_win w;
  struct io_handle h;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  ACC_EQ(name, aio_read_submit(ROOTDEV, FIXTURE_BASE + 1, &h), 0, "submit-single");
  if (acc_wait_one(name, h) == 0) {
    completed = 1;
    acc_verify_child(name, FIXTURE_BASE + 1, h);
  }
  ACC_EQ(name, aio_release(h), 0, "release");
  ACC_EQ(name, aio_poll(h), IO_ENOENT, "poll-stale");
  ACC_EQ(name, aio_release(h), IO_ENOENT, "release-twice-stale");
  ACC_EQ(name, aio_cancel(h), IO_ENOENT, "cancel-stale");
  io_get_snapshot(&a);
  ACC_EQ(name, a.released - w.req0.released, 1, "released-once");
  ACC_EQ(name, a.completed - w.req0.completed, 1, "completed-once");
  ACC_EQ(name, a.errors - w.req0.errors, 0, "no-errors");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  acc_check(completed == 1, name, "completed-count");
  acc_delta_check(name, &w, "stale");
}

// ---------------------------------------------------------------------------
// Policy matrix: merged READ under DEADLINE and SCAN, and a switch under load.
// ---------------------------------------------------------------------------
static void
case_policy_deadline(void)
{
  const char *name = "M-policy-deadline-4";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  ACC_EQ(name, io_set_policy(IO_POLICY_DEADLINE), 0, "enter-deadline");
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 2, 4, 0); // 1970..1973
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);
  io_get_snapshot(&a);
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "merged-under-deadline");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 4, "merged-blocks");
  ACC_EQ(name, a.completed - w.req0.completed, 4, "completed");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  ACC_EQ(name, io_set_policy(IO_POLICY_FCFS), 0, "restore-fcfs");
  acc_check(completed == 4, name, "completed-count");
  acc_delta_check(name, &w, "deadline");
}

static void
case_policy_scan(void)
{
  const char *name = "M-policy-scan-4";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  ACC_EQ(name, io_set_policy(IO_POLICY_SCAN), 0, "enter-scan");
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 7, 4, 0); // 1975..1978
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);
  io_get_snapshot(&a);
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 1, "merged-under-scan");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 4, "merged-blocks");
  ACC_EQ(name, a.completed - w.req0.completed, 4, "completed");
  // SCAN moves UP through the merged range: logical head/final block = top.
  ACC_EQ(name, a.last_block, FIXTURE_BASE + 10, "scan-logical-head");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  ACC_EQ(name, io_set_policy(IO_POLICY_FCFS), 0, "restore-fcfs");
  acc_check(completed == 4, name, "completed-count");
  acc_delta_check(name, &w, "scan");
}

static void
case_switch_under_load(void)
{
  const char *name = "M-switch-under-load-5";
  struct acc_win w;
  struct acc_group a_grp, b_grp;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  virtio_test_hold_used(1);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &a_grp, FIXTURE_BASE + 12, 2, 0); // 1980,1981 merged INFLIGHT
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &b_grp, FIXTURE_BASE + 14, 3, 0); // 1982..1984 QUEUED
  ACC_EQ(name, io_set_policy(IO_POLICY_SCAN), 0, "switch-with-Q-and-I");
  ACC_EQ(name, io_set_policy(IO_POLICY_SCAN), 0, "switch-noop");
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  virtio_test_hold_used(0);

  acc_finish_ok(name, &a_grp, &completed);
  acc_finish_ok(name, &b_grp, &completed);
  io_get_snapshot(&a);
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 2, "two-merged-commands");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 5, "merged-blocks");
  ACC_EQ(name, a.completed - w.req0.completed, 5, "no-child-lost");
  ACC_EQ(name, a.errors - w.req0.errors, 0, "no-errors");
  ACC_EQ(name, a.epoch - w.req0.epoch, 1, "exactly-one-committed-switch");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  ACC_EQ(name, io_set_policy(IO_POLICY_FCFS), 0, "restore-fcfs");
  acc_check(completed == 5, name, "completed-count");
  acc_delta_check(name, &w, "switch");
}

// ---------------------------------------------------------------------------
// M10: device error on a merged 3-block command => all three children ERROR,
// no partial success, data unreadable, bounce/descriptor returned.
// ---------------------------------------------------------------------------
static void
case_device_error(void)
{
  const char *name = "M10-device-error-3";
  struct acc_win w;
  struct acc_group g;
  struct io_snapshot a;
  int all_error = 1;

  acc_win_begin(&w);
  virtio_test_hold_used(1);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 23, 3, 0); // 1991..1993
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  ACC_EQ(name, aio_poll(g.h[0]), 0, "group-inflight");
  virtio_test_status(g.h[0], 1); // device status != 0 for the whole command
  virtio_test_hold_used(0);

  for (int i = 0; i < g.n; i++) {
    if (acc_wait_one(name, g.h[i]) != IO_EIO)
      all_error = 0;
    if (aio_data(g.h[i]) != 0)
      all_error = 0;
  }
  acc_release_all(name, &g);

  io_get_snapshot(&a);
  ACC_EQ(name, a.completed - w.req0.completed, 0, "no-false-done");
  ACC_EQ(name, a.errors - w.req0.errors, 3, "all-children-error");
  ACC_EQ(name, a.fanout_errors - w.req0.fanout_errors, 3, "fanout-errors");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, 3, "merged-blocks");
  ACC_EQ(name, a.released - w.req0.released, 3, "released-all");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  ACC_EQ(name, a.desc.free_desc, NUM, "free-desc-drained");
  acc_check(all_error, name, "no-partial-success");
  acc_delta_check(name, &w, "device-error");
}

// ---------------------------------------------------------------------------
// M9: pool exhaustion under maximum merge load (16 slots => 4 merged commands),
// EAGAIN reported for the 17th submit, everything drains afterwards.
// ---------------------------------------------------------------------------
static void
case_pool_exhaustion(void)
{
  const char *name = "M9-pool-exhaustion";
  struct acc_win w;
  struct acc_group g;
  struct io_handle extra;
  struct io_snapshot a;
  int completed = 0;

  acc_win_begin(&w);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE, IO_NREQ, 0); // 1968..1983
  ACC_EQ(name, aio_read_submit(ROOTDEV, FIXTURE_BASE, &extra), IO_EAGAIN,
         "17th-submit-eagain");
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  acc_finish_ok(name, &g, &completed);

  io_get_snapshot(&a);
  ACC_EQ(name, a.merged_commands - w.req0.merged_commands, 4, "four-merged-commands");
  ACC_EQ(name, a.merged_blocks - w.req0.merged_blocks, IO_NREQ, "all-blocks-merged");
  ACC_EQ(name, a.dispatched - w.req0.dispatched, IO_NREQ, "all-children-dispatched");
  ACC_EQ(name, a.completed - w.req0.completed, IO_NREQ, "all-completed");
  ACC_EQ(name, a.errors - w.req0.errors, 0, "no-errors");
  ACC_EQ(name, a.eagain_pool - w.req0.eagain_pool, 1, "one-pool-eagain");
  ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  ACC_EQ(name, a.desc.free_desc, NUM, "free-desc-drained");
  acc_check(completed == IO_NREQ, name, "completed-count");
  acc_delta_check(name, &w, "pool");
}

// ---------------------------------------------------------------------------
// N3 negative-control guard: the driver must refuse to merge a child that is
// already INFLIGHT (IO_ACCEPT_MUTANT_INFLIGHT drops that guard and must be
// caught by this case).
// ---------------------------------------------------------------------------
static void
case_refuse_inflight_merge(void)
{
  const char *name = "N3-refuse-inflight";
  struct acc_win w;
  struct acc_group g, extra;
  struct io_request *group[2];
  struct spinlock *lk;
  int rc;
  int completed = 0;

  acc_win_begin(&w);
  virtio_test_hold_used(1);
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &g, FIXTURE_BASE + 22, 2, 0); // 1990,1991 merged INFLIGHT
  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  ioq_test_hold_dispatch(1);
  acc_queue_group(name, &extra, FIXTURE_BASE + 24, 1, 0); // 1992 QUEUED
  ioq_test_hold_dispatch(0);

  lk = virtio_disk_io_lock();
  acquire(lk);
  // [1991 (upper INFLIGHT child), 1992 (QUEUED)]: contiguous, so the driver
  // reaches its state guard instead of failing the range check first.
  group[0] = io_lookup_handle_locked(g.h[1]);
  group[1] = io_lookup_handle_locked(extra.h[0]);
  if (group[0] == 0 || group[1] == 0)
    rc = IO_ENOENT;
  else
    rc = virtio_disk_try_submit_merged_read(group, 2);
  release(lk);
  ACC_EQ(name, rc, IO_EINVAL, "inflight-child-rejected");

  // Cleanup: cancel the queued sibling, then let the real merged command finish.
  ACC_EQ(name, aio_cancel(extra.h[0]), 0, "cancel-queued-sibling");
  ACC_EQ(name, aio_release(extra.h[0]), 0, "release-canceled-sibling");
  virtio_test_hold_used(0);
  acc_finish_ok(name, &g, &completed);
  {
    struct io_snapshot a;

    io_get_snapshot(&a);
    ACC_EQ(name, a.inflight, 0, "no-inflight-left");
    ACC_EQ(name, a.queued, 0, "no-queued-left");
    ACC_EQ(name, a.free_req, IO_NREQ, "free-req-drained");
  }
  ACC_EQ(name, completed, 2, "merged-command-completed");
  acc_delta_check(name, &w, "guard");
}

// ---------------------------------------------------------------------------
// Final accounting: the week-4 invariants still hold after cancel/orphan merges.
// ---------------------------------------------------------------------------
static void
acc_accounting(void)
{
  const char *name = "ACCOUNTING";
  int f0 = acc_failures;
  struct io_snapshot s;
  struct io_merge_test_snapshot d;

  io_get_snapshot(&s);
  acc_drv(&d);
  ACC_EQ(name, s.queued, 0, "queued-zero");
  ACC_EQ(name, s.inflight, 0, "inflight-zero");
  ACC_EQ(name, s.done + s.error, 0, "terminal-gauges-zero");
  ACC_EQ(name, s.free_req, IO_NREQ, "free-req");
  ACC_EQ(name, s.desc.free_desc, NUM, "free-desc");
  ACC_EQ(name, d.free_bounce, 2, "free-bounce");
  ACC_EQ(name, (int)(s.submitted - (s.queued + s.inflight + s.completed + s.errors)),
         0, "S=Q+I+C+E");
  ACC_EQ(name, (int)(s.completed + s.errors -
                     (s.released + s.done + s.error)),
         0, "C+E=R+D+X");
  printk("IO-ACCEPT: accounting submitted=%d completed=%d errors=%d released=%d "
         "canceled=%d orphan=%d fanout=%d free_req=%d free_desc=%d free_bounce=%d %s\n",
         (int)s.submitted, (int)s.completed, (int)s.errors, (int)s.released,
         (int)s.canceled, (int)s.orphan_reclaimed, (int)s.fanout_errors,
         (int)s.free_req, (int)s.desc.free_desc, (int)d.free_bounce,
         acc_failures == f0 ? "PASS" : "FAIL");
}

// ---------------------------------------------------------------------------
// Entry point: run the PTO-41 backend suite, then the PTO-42 acceptance cases.
// ---------------------------------------------------------------------------
int
io_accept_selftest(void)
{
  printk("IO-ACCEPT: BEGIN build=accept merge=1 fixture_base=%d cpus=%d\n",
         FIXTURE_BASE, (int)cpuid() + 1);

  // Layer 1: PTO-41 driver-backend contract (prints IO-MERGE: ... PASS).
  if (io_merge_selftest() != 0) {
    printk("IO-ACCEPT: FAIL backend-suite\n");
    return 1;
  }

  // Layer 2: queue-side merge + lifecycle acceptance.
  ioq_test_set_merge(1);
  ioq_test_hold_dispatch(0);

  case_merge_append("M1-append-2", FIXTURE_BASE, 2);       // 1968,1969
  case_merge_append("M1-append-3", FIXTURE_BASE + 2, 3);   // 1970..1972
  case_merge_append("M1-append-4", FIXTURE_BASE + 4, 4);   // 1972..1975
  case_merge_prepend();                                    // 1976..1979
  case_merge_overflow();                                   // 1980..1984
  case_capacity_edge();                                    // 1997..1999
  case_cancel_queued();                                    // 1985..1988
  case_orphan_inflight();                                  // 1989..1992
  case_exit_queued();                                      // 1992..1995
  case_stale_handle();                                     // 1969
  case_policy_deadline();                                  // 1970..1973
  case_policy_scan();                                      // 1975..1978
  case_switch_under_load();                                // 1980,1981 + 1982..1984
  case_device_error();                                     // 1995..1997
  case_pool_exhaustion();                                  // 1968..1983
  case_refuse_inflight_merge();                            // 1990,1991 + 1992
  acc_accounting();

  // M8 (kill waiter / EINTR) is NOT RUN: aio_wait is not kill-aware in this
  // revision (docs/week03/lifecycle-review §5.5), so there is nothing to assert.
  printk("IO-ACCEPT: NOTRUN M8-kill-waiter reason=aio_wait-not-kill-aware\n");

  if (acc_failures == 0) {
    printk("IO-ACCEPT: PASS failures=0\n");
    return 0;
  }
  printk("IO-ACCEPT: FAIL failures=%d\n", acc_failures);
  return acc_failures;
}

#endif // IO_ACCEPT_SELFTEST
