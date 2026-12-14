// Finite asynchronous request pool with generation handles
//
// Pool/wait integrated with queue/driver:
// The pool state is protected by the ONE io_lock domain from the driver
#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "io_request.h"

// Invariant: the whole pool lives in BSS so every header/status/buffer address
// is stable for the entire boot. No kalloc on this path.
static struct io_request io_pool[IO_NREQ];

// Incremented counters; queued/inflight/free_req are derived from slot states
// on demand so they cannot drift from the pool.
static struct io_stats io_counters;

// W4-I01: latency aggregates of terminal async reads (ticks, D24). Written only
// from io_async_completed_locked() under io_lock.
static struct io_latency_stats io_latency;

#ifdef IO_HW_SELFTEST
static void (*io_hw_wait_hook)(void);

void
io_hw_set_wait_hook(void (*fn)(void))
{
  struct spinlock *lk = virtio_disk_io_lock();
  acquire(lk);
  io_hw_wait_hook = fn;
  release(lk);
}
#endif

#ifdef IO_SELFTEST
// TEST-ONLY: hooks used by kernel/io_request_test.c
// to drive completion deterministically. Declared here because aio_wait() uses
// them before their definitions below.
static void (*io_wait_gap_fn)(struct io_request *);
static struct io_request *io_timer_req;
static int io_timer_status;
static int io_timer_delay;
static void io_test_wait_gap_hook(struct io_request *req);
static int io_test_slept;
#endif

// Generation 0 is never valid: start at 1 and skip 0 on wrap. A slot has to be
// released 2^32-1 times before an old handle could alias again;
static uint
io_next_gen(uint gen)
{
  gen++;
  if (gen == 0)
    gen = 1;
  return gen;
}

// W6-I01: return a slot to the pool without a caller-held handle. Every
// auto-free path (cancel while QUEUED, owner exit, ORPHAN completion) funnels
// through here so released++/gen++ happen exactly once per terminal request.
static void
io_slot_free_locked(struct io_request *req)
{
  io_counters.released++;
  req->gen = io_next_gen(req->gen);
  req->state = IO_SLOT_FREE;
  req->op = IO_OP_READ;
  req->status = 0;
  req->dev = 0;
  req->blockno = 0;
  req->enqueue_seq = 0;
  req->next = IO_NIL;
  req->head = IO_NIL;
  req->t_enqueue = 0;
  req->t_dispatch = 0;
  req->t_complete = 0;
  req->waiters = 0;
  req->owner_pid = -1;
  req->flags = 0;
}

// W6-I01: owner check for the public handle API. Slots staged by kernel-internal
// tests have owner_pid = -1 and are never restricted to one process.
static int
io_owner_ok_locked(struct io_request *req)
{
  if (req->owner_pid < 0)
    return 1;
  if (myproc() == 0 || myproc()->pid != req->owner_pid) {
    io_counters.owner_denied++;
    return 0;
  }
  return 1;
}

// One-time boot init. Called from main() once, after virtio_disk_init() (so the
// driver lock exists) and before userinit(). Boot CPU only; no concurrency yet.
void
io_init(void)
{
  struct spinlock *lk = virtio_disk_io_lock();

  acquire(lk);
  memset(&io_counters, 0, sizeof(io_counters));
  memset(&io_latency, 0, sizeof(io_latency));
  for (int i = 0; i < IO_NREQ; i++) {
    struct io_request *req = &io_pool[i];
    memset(req, 0, sizeof(*req));
    req->id = i;
    req->gen = 1;
    req->state = IO_SLOT_FREE;
    req->op = IO_OP_READ;
    req->next = IO_NIL;
    req->head = IO_NIL;
    req->owner_pid = -1;
    req->flags = 0;
  }
  io_queue_init();
  release(lk);
}

// Public unit is blockno. Validate before consuming a slot or modifying *out.
// Queue/driver share this lock, so IRQ cannot see a half-initialised request.
int
aio_read_submit(uint dev, uint blockno, struct io_handle *out)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;

  if (out == 0 || myproc() == 0)
    return IO_EINVAL;
  if (dev != ROOTDEV)
    return IO_ENODEV;
  if (blockno >= FSSIZE)
    return IO_ERANGE;
  acquire(lk);
  req = io_alloc_slot_locked();
  if (req == 0) {
    release(lk);
    return IO_EAGAIN;
  }
  req->dev = dev;
  req->blockno = blockno;
  req->owner_pid = myproc()->pid; // W6-I01: owner for cancel/exit/owner check
  req->flags = 0;
  io_counters.submitted++;
  io_queue_enqueue_locked(req);
  out->id = req->id;
  out->gen = req->gen;
  io_dispatch_locked();
  release(lk);
  return 0;
}

// Submit a batch of 1..IO_NREQ READ requests under a single io_lock window so
// adjacent blocks can merge in the queue and SCAN/DEADLINE can reorder the
// batch before the first dispatch. Returns the number of submitted requests
// (1..count), or a negative IO_E* error if none could be submitted.
int
aio_read_submit_batch(uint dev, const uint *blocknos, int count, struct io_handle *out)
{
  struct spinlock *lk = virtio_disk_io_lock();
  int n = 0;

  if (blocknos == 0 || out == 0 || myproc() == 0 || count < 1 || count > IO_NREQ)
    return IO_EINVAL;
  if (dev != ROOTDEV)
    return IO_ENODEV;
  for (int i = 0; i < count; i++) {
    if (blocknos[i] >= FSSIZE)
      return IO_ERANGE;
  }

  acquire(lk);
  for (int i = 0; i < count; i++) {
    struct io_request *req = io_alloc_slot_locked();
    if (req == 0)
      break;
    req->dev = dev;
    req->blockno = blocknos[i];
    req->owner_pid = myproc()->pid;
    req->flags = 0;
    io_counters.submitted++;
    io_queue_enqueue_locked(req);
    out[n].id = req->id;
    out[n].gen = req->gen;
    n++;
  }
  if (n > 0)
    io_dispatch_locked();
  release(lk);
  return (n > 0) ? n : IO_EAGAIN;
}

#ifdef IO_MERGE_SELFTEST
// The driver selftest stages candidates without a scheduler merge policy.
struct io_request *
io_merge_test_stage_locked(uint blockno)
{
  if (!holding(virtio_disk_io_lock()))
    panic("io merge stage lock");
  struct io_request *req = io_alloc_slot_locked();
  if (req == 0)
    panic("io merge test pool full");
  req->dev = ROOTDEV;
  req->blockno = blockno;
  req->t_enqueue = ticks;
  req->state = IO_QUEUED;
  io_counters.submitted++;
  return req;
}
#endif

void
io_started_locked(struct io_request *req, int head)
{
  uint n = 0;

  if (!holding(virtio_disk_io_lock()) || req->state != IO_QUEUED)
    panic("io_started");
  req->head = head;
  req->state = IO_INFLIGHT;
  req->t_dispatch = ticks; // debug ticks only, not a latency benchmark
  for (int i = 0; i < IO_NREQ; i++)
    n += io_pool[i].state == IO_INFLIGHT;
  if (n > io_counters.max_inflight)
    io_counters.max_inflight = n;
}

// Try to take a FREE slot. Returns NULL if the pool is full: no sleep, no
// panic, no partial state change (contract D8, T02).
struct io_request *
io_alloc_slot_locked(void)
{
  for (int i = 0; i < IO_NREQ; i++) {
    struct io_request *req = &io_pool[i];
    if (req->state != IO_SLOT_FREE)
      continue;

    // Do not leak the previous request's disk data to the next caller. The
    // contents are still undefined until DONE (contract D2), this just makes
    // early reads deterministic instead of returning stale disk blocks.
    memset(req->data, 0, sizeof(req->data));
    req->state = IO_ALLOCATED;
    req->op = IO_OP_READ;
    req->status = 0;
    req->dev = 0;
    req->blockno = 0;
    req->enqueue_seq = 0;
    req->next = IO_NIL;
    req->head = IO_NIL;
    req->t_enqueue = 0;
    req->t_dispatch = 0;
    req->t_complete = 0;
    req->waiters = 0;
    req->owner_pid = -1;
    req->flags = 0;
    return req;
  }

  io_counters.eagain_pool++;
  return 0;
}

// Validate a handle before any dereference: index in range, slot in use and
// generation match. Never trust caller-provided ids (T03).
struct io_request *
io_lookup_handle_locked(struct io_handle h)
{
  if (h.id < 0 || h.id >= IO_NREQ) {
    io_counters.stale_handle++;
    return 0;
  }

  struct io_request *req = &io_pool[h.id];
  if (req->state == IO_SLOT_FREE || req->gen != h.gen) {
    io_counters.stale_handle++;
    return 0;
  }
  return req;
}

// Release a terminal slot. DONE/ERROR only: DONE is not FREE because the
// caller still needs the result until it releases (contract D5, T04).
int
io_release_locked(struct io_handle h)
{
  struct io_request *req = io_lookup_handle_locked(h);
  if (req == 0)
    return IO_ENOENT;
  if (req->state != IO_DONE && req->state != IO_ERROR)
    return IO_EBUSY;
  if (req->waiters != 0)
    return IO_EBUSY;

  io_slot_free_locked(req);
  return 0;
}

// Public release wrapper (I01 slice of the I02 API): takes io_lock itself.
int
aio_release(struct io_handle h)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;
  int rc;

  acquire(lk);
  req = io_lookup_handle_locked(h);
  if (req == 0)
    rc = IO_ENOENT;
  else if (!io_owner_ok_locked(req))
    rc = IO_EPERM;
  else
    rc = io_release_locked(h);
  release(lk);
  return rc;
}

// W6-I01: cancel a QUEUED request owned by the caller. The slot becomes a
// normal terminal ERROR slot and stays owned by the caller until aio_release();
// an INFLIGHT request cannot be aborted (virtio-blk has no abort) -> EBUSY.
int
aio_cancel(struct io_handle h)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;
  int rc;

  acquire(lk);
  req = io_lookup_handle_locked(h);
  if (req == 0)
    rc = IO_ENOENT;
  else if (!io_owner_ok_locked(req))
    rc = IO_EPERM;
  else if (req->state != IO_QUEUED)
    rc = IO_EBUSY;
  else {
    io_queue_remove_locked(req);
    req->status = IO_ECANCELED;
    req->state = IO_ERROR;
    req->t_complete = ticks;
    io_counters.errors++;
    io_counters.canceled++;
    wakeup(req);
    rc = 0;
  }
  release(lk);
  return rc;
}

// W6-I01: give the handle back without consuming the result.
int
aio_abandon(struct io_handle h)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;
  int rc = 0;

  acquire(lk);
  req = io_lookup_handle_locked(h);
  if (req == 0)
    rc = IO_ENOENT;
  else if (!io_owner_ok_locked(req))
    rc = IO_EPERM;
  else if (req->state == IO_QUEUED) {
    io_queue_remove_locked(req);
    req->status = IO_ECANCELED;
    io_counters.errors++;
    io_counters.canceled++;
    wakeup(req);
    io_slot_free_locked(req);
  } else if (req->state == IO_INFLIGHT) {
    // virtio-blk has no abort: mark the slot and let the IRQ completion free it
    // after the DMA buffer/descriptor have actually been returned.
    req->flags |= IO_REQ_ORPHAN;
  } else {
    io_slot_free_locked(req);
  }
  release(lk);
  return rc;
}

// W6-I01: called from kexit() before p->lock (see docs/week03/lifecycle-review
// §5.6 for the lock-order argument). Never frees an INFLIGHT slot: it only sets
// ORPHAN, and the IRQ completion path auto-frees it after the device is done.
void
io_owner_exit(int pid)
{
  struct spinlock *lk = virtio_disk_io_lock();

  if (pid < 0)
    return;
  acquire(lk);
  for (int i = 0; i < IO_NREQ; i++) {
    struct io_request *req = &io_pool[i];
    if (req->state == IO_SLOT_FREE || req->owner_pid != pid)
      continue;
    if (req->state == IO_QUEUED) {
      io_queue_remove_locked(req);
      req->status = IO_ECANCELED;
      io_counters.errors++;
      io_counters.canceled++;
      wakeup(req);
      io_slot_free_locked(req);
    } else if (req->state == IO_INFLIGHT) {
      req->flags |= IO_REQ_ORPHAN; // never free before the DMA completes
    } else {
      io_slot_free_locked(req); // DONE/ERROR: nobody will release it now
    }
  }
  release(lk);
}


// W4-L02 (D22): runtime policy switch for kernel control code (no syscall yet).
// Takes io_lock itself, so it serialises with submit, dispatch and the IRQ
// completion path on every CPU. Process context; never call with io_lock held.
int
io_set_policy(enum io_policy policy)
{
  struct spinlock *lk = virtio_disk_io_lock();
  int rc;

  acquire(lk);
  rc = io_queue_set_policy_locked(policy);
  release(lk);
  return rc;
}

int
io_set_merge(int max_blocks)
{
  struct spinlock *lk = virtio_disk_io_lock();
  int rc;

  acquire(lk);
  rc = io_queue_set_merge_locked(max_blocks, virtio_disk_merge_limit());
  release(lk);
  return rc;
}

// Snapshot of the request-layer counters for tests T02/T11. queued/inflight/
// free_req are derived from the slot states so accounting cannot drift.
// W4-I01: body moved to io_get_stats_locked() so the unified snapshot can read
// these counters without acquiring io_lock a second time (D23).
void
io_get_stats_locked(struct io_stats *out)
{
  struct io_stats s;

  if (out == 0)
    return;

  s = io_counters;
  s.queued = 0;
  s.inflight = 0;
  s.free_req = 0;
  s.done = 0;
  s.error = 0;
  for (int i = 0; i < IO_NREQ; i++) {
    switch (io_pool[i].state) {
    case IO_SLOT_FREE:
      s.free_req++;
      break;
    case IO_QUEUED:
      s.queued++;
      break;
    case IO_INFLIGHT:
      s.inflight++;
      break;
    case IO_DONE:
      s.done++;
      break;
    case IO_ERROR:
      s.error++;
      break;
    default:
      break;
    }
  }
  *out = s;
}

// Public wrapper: process context, takes io_lock itself.
void
io_get_stats(struct io_stats *out)
{
  struct spinlock *lk = virtio_disk_io_lock();

  if (out == 0)
    return;

  acquire(lk);
  io_get_stats_locked(out);
  release(lk);
}

// W4-I01 (D23): one consistent snapshot of request + queue/policy + driver +
// latency. Requires io_lock held; makes exactly one lock domain observation, so
// a caller never mixes counters from two different instants. In a test build the
// queue selftest may hold its private test_lock while calling the public
// io_get_snapshot(); the lock order test_lock -> io_lock is safe because no
// io_lock path ever takes test_lock (reviewed by Hoàng for the driver side).
void
io_snapshot_locked(struct io_snapshot *out)
{
  struct io_stats st;
  struct ioq_counters qc;
  struct ioq_policy_state ps;

  if (out == 0)
    return;

  memset(out, 0, sizeof(*out));
  io_get_stats_locked(&st);
  io_queue_get_counters_locked(&qc);
  io_queue_get_policy_state_locked(&ps);
  virtio_disk_get_stats_locked(&out->desc);

  out->ticks_now = ticks;
  out->submitted = st.submitted;
  out->completed = st.completed;
  out->errors = st.errors;
  out->released = st.released;
  out->max_inflight = st.max_inflight;
  out->eagain_pool = st.eagain_pool;
  out->stale_handle = st.stale_handle;
  out->queued = st.queued;
  out->inflight = st.inflight;
  out->done = st.done;
  out->error = st.error;
  out->free_req = st.free_req;
  out->enqueued = qc.enqueued;
  out->dispatched = qc.dispatched;
  out->eagain = qc.eagain;
  out->boundary_events = qc.boundary_events;
  out->policy_switches = qc.policy_switches;
  out->dl_expired = qc.dl_expired;
  out->dl_fifo = qc.dl_fifo;
  out->trace_overflow = qc.trace_overflow;
  out->policy = ps.policy;
  out->epoch = ps.epoch;
  out->batch_count = ps.batch_count;
  out->last_block = ps.last_block;
  out->has_last = ps.has_last;
  out->latency = io_latency;
  // W6-I02 command-level and lifecycle counters (same single io_lock window).
  out->commands_created = qc.commands_created;
  out->commands_dispatched = qc.commands_dispatched;
  out->merged_commands = qc.merged_commands;
  out->merged_blocks = qc.merged_blocks;
  out->merge_fallback = qc.merge_fallback;
  out->canceled = st.canceled;
  out->orphan_reclaimed = st.orphan_reclaimed;
  out->owner_denied = st.owner_denied;
  out->fanout_errors = out->desc.fanout_errors;
  out->eintr = st.eintr;
  out->merge_max = (uint)io_queue_get_merge_max_locked();
}

// Public wrapper: process context; takes io_lock exactly once.
void
io_get_snapshot(struct io_snapshot *out)
{
  struct spinlock *lk = virtio_disk_io_lock();

  if (out == 0)
    return;

  acquire(lk);
  io_snapshot_locked(out);
  release(lk);
}

// Non-blocking status check (W2-I02, T05). Never sleeps, never frees the slot:
//   1 = DONE, 0 = QUEUED/INFLIGHT, IO_EIO = ERROR, IO_ENOENT = stale handle.
int
aio_poll(struct io_handle h)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;
  int rc;

  acquire(lk);
  req = io_lookup_handle_locked(h);
  if (req == 0)
    rc = IO_ENOENT;
  else if (!io_owner_ok_locked(req))
    rc = IO_EPERM;
  else if (req->state == IO_DONE)
    rc = 1;
  else if (req->state == IO_ERROR)
    rc = IO_EIO;
  else
    rc = 0;
  release(lk);
  return rc;
}

// Process-context wait for a terminal state (W2-I02, T05/T06). Never holds
// io_lock across sleep(): the pin's sleep_prepare()/release()/sleep()/acquire()
// pattern closes the lost-wakeup window. Single consumer in the MVP: a second
// concurrent wait (waiters != 0) is refused with IO_EBUSY.
int
aio_wait(struct io_handle h)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;
  int rc;

  if (myproc() == 0)
    return IO_EINVAL; // IRQ/scheduler context: never wait without a process

  acquire(lk);
  req = io_lookup_handle_locked(h);
  if (req == 0) {
    release(lk);
    return IO_ENOENT;
  }
  if (!io_owner_ok_locked(req)) {
    release(lk);
    return IO_EPERM;
  }
  if (req->waiters != 0) {
    release(lk);
    return IO_EBUSY;
  }
  req->waiters = 1;

  while (req->state == IO_QUEUED || req->state == IO_INFLIGHT) {
    if (killed(myproc())) {
      io_counters.eintr++;
      req->waiters = 0;
      release(lk);
      return IO_EINTR;
    }
    sleep_prepare(req); // register the channel while still holding io_lock
#ifdef IO_HW_SELFTEST
    if (io_hw_wait_hook != 0) {
      void (*fn)(void) = io_hw_wait_hook;
      io_hw_wait_hook = 0;
      fn(); // controlled reaping of an already-used real DMA chain
    }
#endif
#ifdef IO_SELFTEST
    io_test_wait_gap_hook(req); // one-shot completion in the prepare->sleep gap
    io_test_slept = 1;
#endif
    release(lk);
    sleep();
    acquire(lk);
    // The slot cannot be released while waiters == 1, so the generation must
    // still match; check defensively instead of dereferencing a reused slot.
    if (req->gen != h.gen) {
      req->waiters = 0;
      release(lk);
      return IO_ENOENT;
    }
  }

  rc = (req->state == IO_DONE) ? 0 : IO_EIO;
  req->waiters = 0;
  release(lk);
  return rc;
}

// Return the pool-owned staging buffer for a valid handle, else NULL. The
// caller reads it after DONE and before aio_release(); never frees it (D2).
void *
aio_data(struct io_handle h)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;
  void *data;

  acquire(lk);
  req = io_lookup_handle_locked(h);
  data = (req != 0 && io_owner_ok_locked(req) && req->state == IO_DONE) ? req->data : 0;
  release(lk);
  return data;
}

// W4-I01 (D24): aggregate one terminal request. Caller holds io_lock; the three
// intervals are well-defined because t_enqueue is set in io_queue_enqueue_locked,
// t_dispatch in io_started_locked (driver publish) and t_complete just above.
// uint subtraction is wrap-safe in the D21 age domain (< 2^31 ticks).
static void
io_latency_record_locked(struct io_request *req)
{
  uint wait = req->t_dispatch - req->t_enqueue;   // QUEUED -> published
  uint service = req->t_complete - req->t_dispatch; // published -> terminal
  uint total = req->t_complete - req->t_enqueue;  // end-to-end

  io_latency.samples++;
  io_latency.wait_sum += wait;
  if (wait > io_latency.wait_max)
    io_latency.wait_max = wait;
  io_latency.service_sum += service;
  if (service > io_latency.service_max)
    io_latency.service_max = service;
  io_latency.total_sum += total;
  if (total > io_latency.total_max)
    io_latency.total_max = total;
  if (total == 0)
    io_latency.zero_total++; // same-tick sample: resolution lower bound, not 0 ms
}

// Canonical request completion transition (contract D7). The driver (W2-H02)
// calls this from virtio_disk_intr() after validating the head mapping and
// copying the 1-byte device status; the test hook calls it from the gap/timer
// hooks. Must run with io_lock held; never sleeps itself (wakeup only).
void
io_async_completed_locked(struct io_request *req, int dev_status)
{
  if (req == 0 || req->state != IO_INFLIGHT)
    panic("io_async_completed");

  if (dev_status == 0) {
    req->status = 0;
    req->state = IO_DONE;
    io_counters.completed++;
  } else {
    req->status = dev_status;
    req->state = IO_ERROR;
    io_counters.errors++;
  }
  req->t_complete = ticks;
  io_latency_record_locked(req);
  // W6-I01: owner died while this request was INFLIGHT. The DMA is complete and
  // the driver has already returned the chain/bounce buffer, so the slot can be
  // reclaimed now -- exactly once -- without any caller-held handle.
  if (req->flags & IO_REQ_ORPHAN) {
    io_counters.orphan_reclaimed++;
    io_slot_free_locked(req);
    return;
  }
  wakeup(req);
}

#ifdef IO_SELFTEST
// ---------------------------------------------------------------------------
// TEST-ONLY hooks (see io_request.h). Defined only in -DIO_SELFTEST builds.
// ---------------------------------------------------------------------------

// One-shot hook consumed by aio_wait() inside the sleep_prepare()->sleep()
// window; fn runs with io_lock held and must not sleep.
static void
io_test_wait_gap_hook(struct io_request *req)
{
  void (*fn)(struct io_request *) = io_wait_gap_fn;

  if (fn == 0)
    return;
  io_wait_gap_fn = 0;
  fn(req);
}

void
io_test_set_wait_hook(void (*fn)(struct io_request *))
{
  io_wait_gap_fn = fn;
}

int
io_test_take_slept_flag(void)
{
  int v = io_test_slept;

  io_test_slept = 0;
  return v;
}

// Timer-driven completion: arm a request to be completed from clockintr() after
// delay_ticks ticks, so a waiter that is really SLEEPING is woken by an
// interrupt (T06b). Controlled by a tick countdown, not a wall-clock guess.
void
io_test_arm_timer_completion(struct io_handle h, int status, int delay_ticks)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;

  acquire(lk);
  req = io_lookup_handle_locked(h);
  if (req != 0 && req->state == IO_INFLIGHT) {
    io_timer_req = req;
    io_timer_status = status;
    io_timer_delay = delay_ticks;
  }
  release(lk);
}

void
io_test_timer_tick(void)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_request *req;

  if (cpuid() != 0 || io_timer_req == 0)
    return;
  if (io_timer_delay > 0) {
    io_timer_delay--;
    return;
  }
  if (holding(lk))
    return; // this CPU already holds io_lock; retry on the next tick
  acquire(lk);
  req = io_timer_req;
  io_timer_req = 0;
  if (req != 0 && req->state == IO_INFLIGHT)
    io_async_completed_locked(req, io_timer_status);
  release(lk);
}
#endif // IO_SELFTEST
