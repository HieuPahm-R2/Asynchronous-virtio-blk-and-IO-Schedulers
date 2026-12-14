//
// kernel/io_request.h
// W2-G01 contract: asynchronous block READ request layer for xv6-riscv.
//
// Implemented by the integrated week-2 request, queue and driver layers. This header is
// the single source of truth for the week-2 async interface, buffer ownership
// and locking rules. The prose contract is docs/week02/interface.md; if the two
// ever disagree, fix both in the same PR.
//
// Week 3 (W3-G01) extends this header with the SCAN policy contract types and
// queue primitives (see "W3-G01" blocks below and docs/week03/interface.md
// D11-D20). Those declarations are a contract for W3-L01; the queue still runs
// FCFS in this revision and killing/cancelling requests is design-only (W3-I01).
//
// Who implements what (week 2):
//   io_request.c  - pool/state/handle, poll/wait/release, stats   (Hiếu, W2-I01/I02)
//   io_queue.c    - pending queue, FCFS dispatcher, enqueue_seq   (Lợi,  W2-L01)
//   virtio_disk.c - try-submit READ, descriptor owner/reclaim,
//                   IRQ completion, io_lock accessor             (Hoàng, W2-H01/H02)
//
// MVP scope (chốt, không mở rộng trong tuần 2):
//   - kernel-level C API only, no user syscall;
//   - READ one block, BSIZE = 1024 bytes, one device (ROOTDEV);
//   - FCFS queue; WRITE/log keeps the stock synchronous path;
//   - the async READ path does NOT replace bread() (buffer-cache coherence is
//     an open design item); tests read a fixed, read-only fixture.
//
// Locking: exactly one spinlock in this prototype, called io_lock and owned by
// the virtio driver (virtio_disk_io_lock()). It protects the request pool, the
// pending queue, request states, the descriptor allocator/rings/owner map and
// b->disk. There is no second async lock and no nested io lock. Functions whose
// name ends in _locked must be called with io_lock already held; they must not
// acquire it again. Never sleep while holding io_lock: follow
//   sleep_prepare(chan); release(io_lock); sleep(); acquire(io_lock);
// The detailed lock table and error contract are in docs/week02/interface.md.
//
#ifndef _IO_REQUEST_H_
#define _IO_REQUEST_H_

// Include order (xv6 convention: headers do not include each other):
//   types.h, param.h, fs.h (BSIZE), spinlock.h, then this header.
// This keeps the project aligned with buf.h/virtio.h and avoids double-including
// upstream headers that have no include guards.
struct spinlock; // defined in spinlock.h; only a pointer is used here

// Number of software request slots. Finite on purpose: a full pool must return
// IO_EAGAIN, not sleep, not panic. Slot bytes: 16 * sizeof(struct io_request)
// = 16 * 1080 B = 17 280 B (~16.9 KiB) of static BSS; no kalloc on this path.
// This is an example value from the week-2 plan, fixed by the contract until
// re-measured; changing it is a contract change.
#define IO_NREQ 16

// The async MVP transfers exactly one on-disk block per request.
#if BSIZE != 1024
#error "io_request.h: async READ MVP requires BSIZE == 1024"
#endif

// Public address unit is blockno (not sector). The only conversion for async
// requests happens in the virtio disk driver: sector = blockno * 2 on the
// pinned driver. Do not multiply twice: the request layer never stores sector.
#define IO_SECTORS_PER_BLOCK (BSIZE / 512)

// Sentinel for "no queue link" / "no descriptor head".
#define IO_NIL (-1)

// Negative return codes used by this API. Values match Linux/xv6 user errno so a
// future syscall layer can translate them, but the kernel does not include
// <errno.h> (none exists in xv6). Callers must treat only 0 as success.
#define IO_EINVAL (-22) // bad argument (dev/blockno/handle pointer)
#define IO_ENODEV (-19) // dev != ROOTDEV (one device in the MVP)
#define IO_ERANGE (-34) // blockno >= FSSIZE (outside device capacity)
#define IO_ENOENT (-2)  // stale/invalid handle (id/gen mismatch or free slot)
#define IO_EAGAIN (-11) // transient resource shortage (pool full); retry later
#define IO_EIO    (-5)  // terminal device error (virtio status != 0)
#define IO_EBUSY  (-16) // release/wait refused while the request is still live
// W6-I01 (owner/cancel/exit cleanup, docs/week03/lifecycle-review.md §5.3):
#define IO_EPERM     (-1)   // handle not owned by the calling process
#define IO_ECANCELED (-125) // terminal status of a request cancelled while QUEUED
#define IO_EINTR     (-4)   // wait interrupted because process was killed

// Request lifecycle (single global spinlock protects all of it):
//   FREE -> ALLOCATED -> QUEUED -> INFLIGHT -> DONE | ERROR -> FREE
// ALLOCATED is a transient state inside aio_read_submit() and is never observed
// by another CPU. DONE/ERROR still occupy a pool slot until aio_release().
enum io_state {
  IO_SLOT_FREE = 0,
  IO_ALLOCATED,
  IO_QUEUED,
  IO_INFLIGHT,
  IO_DONE,
  IO_ERROR,
};

// Operation tag. The MVP accepts only IO_OP_READ; the field exists so a later
// WRITE/merge extension does not change the struct layout.
enum io_op {
  IO_OP_READ = 0,
  IO_OP_WRITE = 1,
};

// Owner tag stored by the driver per descriptor chain head. Exactly one owner
// may reclaim a chain: async = IRQ, stock = the caller of virtio_disk_rw().
enum io_head_owner {
  IO_HEAD_FREE = 0,
  IO_HEAD_STOCK,
  IO_HEAD_ASYNC,
  IO_HEAD_ASYNC_MERGED,
};

// Handle returned to the caller. The caller must present the same (id, gen)
// pair to every later call; a stale handle is rejected, never dereferenced.
struct io_handle {
  int id;   // 0 .. IO_NREQ-1
  uint gen; // slot generation at submit time (>= 1)
};

// One pool slot + its private DMA staging buffer. The pool owns both; the
// caller never supplies or frees a buffer. Layout is a contract: fields may be
// appended, but existing fields must not be reordered silently.
struct io_request {
  int id;                // index in io_pool[], stable for slot lifetime
  uint gen;              // bumped on every release; never 0
  enum io_state state;   // see enum io_state; protected by io_lock
  enum io_op op;         // IO_OP_READ in the MVP
  int status;            // 0 = OK; >0 virtio device status; <0 internal error
  uint dev;              // ROOTDEV
  uint blockno;          // public unit; sector derived once in the driver
  uint enqueue_seq;      // FCFS order, monotonic, assigned by io_queue.c
  int next;              // pending-queue link (index or IO_NIL)
  int head;              // virtio descriptor head while INFLIGHT, else IO_NIL
  uint t_enqueue;        // debug/measurement, ticks at enqueue
  uint t_dispatch;       // debug/measurement, ticks at publish
  uint t_complete;       // debug/measurement, ticks at terminal state
  uint waiters;          // 0 or 1 in the MVP (single consumer contract)
  uchar data[BSIZE];     // DMA staging buffer, stable address (inside pool BSS)
  // ---- W6-I01/W6-I02 (appended; existing fields above keep their offsets) ----
  int owner_pid;  // pid of the submitting process; -1 = kernel-internal staging
  uint flags;     // IO_REQ_* flags below; cleared on every slot reset
};

// W6-I01 lifecycle flags. ORPHAN means the owner died while the request was
// INFLIGHT: virtio-blk cannot abort, so the IRQ completion must fan the result
// out and then auto-free the slot (never free early, never lose the wakeup).
#define IO_REQ_ORPHAN 0x1u
// Debug marker: the request was dispatched as a child of a merged READ command.
#define IO_REQ_MERGED 0x2u

// Request-layer counters for tests T02/T03/T11. Filled by io_get_stats() in
// process context; io_get_stats() takes io_lock itself.
struct io_stats {
  uint submitted;     // successful aio_read_submit() calls (handles handed out)
  uint completed;     // requests that reached DONE
  uint errors;        // requests that reached ERROR
  uint queued;        // current QUEUED count (snapshot)
  uint inflight;      // current INFLIGHT count (snapshot)
  uint max_inflight;  // high-water mark since boot (evidence for R01)
  uint free_req;      // IO_NREQ - (submitted - released)
  uint eagain_pool;   // rejected submits due to a full pool
  uint stale_handle;  // calls rejected with IO_ENOENT
  uint released;      // cumulative terminal slots released (not a gauge)
  uint done;          // current DONE slots, still owned until release
  uint error;         // current ERROR slots, still owned until release
  // ---- W6-I01/W6-I02 (appended; see docs/week06/hieu-pto42.md) ----
  uint canceled;         // QUEUED requests cancelled by their owner
  uint orphan_reclaimed; // INFLIGHT requests auto-freed after owner exit
  uint owner_denied;     // API calls rejected with IO_EPERM
  uint eintr;            // kill-aware waits interrupted (NOT implemented: 0)
};

// Driver counters for T08/T11 (owner: W2-H02). Filled in process context by
// virtio_disk_get_stats(), which takes io_lock itself.
struct io_desc_stats {
  uint free_desc;       // current free descriptor count, 0..NUM
  uint eagain_desc;     // try-submit attempts that lacked 3 descriptors
  uint completed_stock; // used-ring entries owned by the stock path
  uint completed_async; // used-ring entries owned by the async path
  uint head_reuse;      // async heads re-published before caller release (T08)
  // ---- W6-I02 (appended) ----
  uint merged_reaped;   // used-ring commands with 2..4 children reaped
  uint fanout_errors;   // child requests made ERROR by a failed merged command
};

// ---------------------------------------------------------------------------
// W3-G01 (week 3): SCAN policy contract. Semantics are in
// docs/week03/interface.md D11-D20; the declarations below are the interface
// that W3-L01 implements in kernel/io_queue.c. They are a contract only: the
// queue/dispatcher in this revision still runs FCFS. Production default stays
// FCFS; SCAN may only be selected in a test build before the first enqueue
// (D19). Week 4 (W4-L01/L02) adds DEADLINE and the runtime switch (D21/D22).
// ---------------------------------------------------------------------------
enum io_policy {
  IO_POLICY_FCFS = 0,
  IO_POLICY_SCAN = 1,
  IO_POLICY_DEADLINE = 2, // W4-L01: age threshold + bounded position batch (D21)
};
#define IO_NPOLICY 3

// Logical seek direction. +1 = increasing blockno, -1 = decreasing blockno.
enum io_dir {
  IO_DIR_DOWN = -1,
  IO_DIR_UP = 1,
};

// Bounded committed-event trace for the SCAN oracle (D18). Events are written
// under io_lock and copied out in process context; the IRQ path never prints.
#define IOQ_TRACE_N 64

enum ioq_event_kind {
  IOQ_EV_DISPATCH = 1, // one request committed to the driver
  IOQ_EV_BOUNDARY = 2, // logical boundary hit; direction flips after commit
  IOQ_EV_SWITCH = 3,   // W4-L02: committed runtime policy switch (D22)
};

// W4-L01: why the deadline policy picked a request (D21). Other policies use
// IOQ_RSN_NONE. Recorded only for committed DISPATCH events.
enum ioq_reason {
  IOQ_RSN_NONE = 0,
  IOQ_RSN_EXPIRED = 1,  // oldest expired request (earliest expiry, tie seq)
  IOQ_RSN_POSITION = 2, // lowest blockno (tie seq), inside the batch limit
  IOQ_RSN_FIFO = 3,     // batch limit reached: oldest QUEUED request (FIFO)
};

// W4-L01 proposed D21 values (review in W4-G01 before freezing). Unit: xv6
// timer ticks; an age threshold, not a real-time completion guarantee.
#define IOQ_DL_READ_EXPIRE 50
#define IOQ_DL_BATCH 4

struct ioq_trace_ev {
  enum ioq_event_kind kind;
  enum io_policy policy;
  uint seq;         // enqueue_seq of the dispatched request; 0 for BOUNDARY
  uint blockno;     // blockno of the dispatched request; 0 for BOUNDARY
  uint head_before; // logical head before the committed event
  uint head_after;  // logical head after the committed event
  enum io_dir dir_before;
  enum io_dir dir_after;
  uint boundary; // 0 or FSSIZE-1 for BOUNDARY; 0 otherwise
  // W4 (appended, layout above unchanged):
  enum ioq_reason reason;  // DISPATCH under DEADLINE; IOQ_RSN_NONE otherwise
  uint batch_after;        // deadline batch_count after the event
  enum io_policy old_policy; // SWITCH: policy before; otherwise = policy
  uint epoch;              // policy epoch after the event (SWITCH bumps it)
  // W6-I02 (appended, layout above unchanged): one DISPATCH event per *command*.
  uint start;   // first block of the command's contiguous range
  uint nblocks; // 1 for a single READ, 2..4 for a merged READ command
  // W6 PTO-40 (appended after PTO-42's start/nblocks):
  uint fallback; // DISPATCH: 1 if a merged command fell back to one child READ
};

// Observable SCAN state for review/tests (snapshot under io_lock, D18/D20).
struct ioq_scan_state {
  enum io_policy policy;
  uint logical_head; // committed head, 0..FSSIZE-1
  enum io_dir direction;
  uint boundary_events; // cumulative committed boundary events
};

// W4-L01/L02: observable deadline/switch state (snapshot under io_lock).
struct ioq_policy_state {
  enum io_policy policy;
  uint epoch;          // 0 at boot; +1 per committed (non no-op) switch
  uint switches;       // cumulative committed switches (== epoch in the MVP)
  uint batch_count;    // consecutive POSITION picks under DEADLINE
  uint last_block;     // blockno of the last successful dispatch, any policy
  int has_last;        // 0 until the first successful dispatch
};

// ---------------------------------------------------------------------------
// W4-I01 (week 4): unified snapshot + latency aggregates.
// Contract: docs/week04/interface.md D23 (accounting/snapshot) and D24
// (measurement units). Every field below is observed under the SAME io_lock
// acquisition; never rebuild a snapshot by mixing separate public calls.
// ---------------------------------------------------------------------------

// Latency aggregates of terminal async READs, in xv6 timer ticks (the pinned
// QEMU timer fires every 1e6 cycles = 100 ms/tick, so a tick is the measurement
// resolution, not a promise about device service time). Recorded once per
// terminal request under io_lock; uint subtraction is wrap-safe in the D21 age
// domain (< 2^31 ticks).
struct io_latency_stats {
  uint samples;     // number of terminal requests included in the sums
  uint wait_sum;    // sum(t_dispatch - t_enqueue): time spent QUEUED
  uint wait_max;    // max queue wait (0 samples => 0)
  uint service_sum; // sum(t_complete - t_dispatch): INFLIGHT -> terminal
  uint service_max;
  uint total_sum;   // sum(t_complete - t_enqueue): end-to-end
  uint total_max;
  uint zero_total;  // samples whose total == 0 (tick too coarse: lower bound)
};

// One consistent observation of the whole async subsystem (W4-I01, D23).
// Naming follows the week-4 accounting contract:
//   S/C/E/R = submitted/completed/errors/released (cumulative, never decrease)
//   Q/I/D/X = queued/inflight/done/error slots      (current gauges)
//   F       = free_req slots, fd = desc.free_desc
// Invariants while no cancel exists (docs/week04/interface.md D23):
//   S = Q + I + C + E            C + E = R + D + X
//   IO_NREQ = F + Q + I + D + X
// After drain of an idle subsystem: S = C + E = R, Q=I=D=X=0, F=IO_NREQ, fd=NUM.
struct io_snapshot {
  uint ticks_now; // time base of this snapshot (ticks, read under io_lock)
  // request layer: cumulative
  uint submitted;
  uint completed;
  uint errors;
  uint released;
  uint max_inflight;
  uint eagain_pool;
  uint stale_handle;
  // request layer: current slots
  uint queued;
  uint inflight;
  uint done;
  uint error;
  uint free_req;
  // queue/dispatcher: cumulative
  uint enqueued;
  uint dispatched;
  uint eagain;
  uint boundary_events;
  uint policy_switches;
  uint dl_expired;
  uint dl_fifo;
  uint trace_overflow;
  // current policy state (D21/D22)
  enum io_policy policy;
  uint epoch;
  uint batch_count;
  uint last_block;
  int has_last;
  // driver descriptor pool
  struct io_desc_stats desc;
  // timing aggregates
  struct io_latency_stats latency;
  // ---- W6-I02 (appended): command-level and lifecycle counters ----
  // commands_created/dispatched count every device command (single or merged);
  // merged_commands/merged_blocks count only commands with 2..4 children;
  // dispatched still counts *child* requests, so S = Q+I+C+E keeps holding.
  uint commands_created;
  uint commands_dispatched;
  uint merged_commands;
  uint merged_blocks;
  uint merge_fallback;   // merged attempt declined, single READ used instead
  uint canceled;         // = request-layer canceled
  uint orphan_reclaimed; // = request-layer orphan_reclaimed
  uint owner_denied;     // = request-layer owner_denied
  uint fanout_errors;    // = driver fanout_errors
  uint eintr;            // = request-layer eintr (kill-aware aio_wait)
  uint merge_max;        // current queue merge_max (1=off, 2..4=on)
};

// ---------------------------------------------------------------------------
// Public async API (kernel context). Implemented in kernel/io_request.c.
// Context: process context unless stated otherwise. None of these may be called
// with io_lock held; each takes the lock itself.
// ---------------------------------------------------------------------------

// One-time boot init: zero the pool, init stats, init the pending queue.
// Called from main() once, after virtio_disk_init() and before userinit().
// Context: boot CPU, no concurrency; may take io_lock. No allocation, no sleep
// beyond initlock-free boot activity.
void io_init(void);

// Submit one READ of blockno on device dev. Returns 0 on success (handle stored
// in *out) or a negative IO_E* code. On any error *out is left untouched.
// - IO_EINVAL: out == 0, dev/blockno invalid form
// - IO_ENODEV: dev != ROOTDEV
// - IO_ERANGE: blockno >= FSSIZE
// - IO_EAGAIN: pool full (free_req == 0); no slot consumed, counters unchanged
// The request may already be INFLIGHT or still QUEUED when this returns; this
// call never waits for the device.
int aio_read_submit(uint dev, uint blockno, struct io_handle *out);
int aio_read_submit_batch(uint dev, const uint *blocknos, int count, struct io_handle *out);

// Non-blocking status check. Returns 1 for DONE, 0 for QUEUED/INFLIGHT,
// IO_EIO for ERROR, or IO_E* for an invalid/stale handle. Never sleeps, never
// frees the slot, never modifies the request.
int aio_poll(struct io_handle h);

// Wait for terminal state and return 0 for DONE or IO_EIO for ERROR. Returns
// immediately if the request already completed (complete-before-wait). Process
// context only; returns IO_EINVAL if called with no current process. Does NOT
// release the request; the caller must still call aio_release(). Never sleeps
// while holding io_lock; uses the sleep_prepare/release/sleep/acquire pattern.
// A second concurrent aio_wait() on the same handle returns IO_EBUSY (single
// consumer in the MVP).
int aio_wait(struct io_handle h);

// Release a terminal request back to the pool. Returns 0, or:
// - IO_EBUSY: state is QUEUED/INFLIGHT, or waiters != 0
// - IO_E*: invalid/stale handle
// On success: state -> FREE, generation bumped (never 0), handle becomes stale,
// the data pointer from aio_data() is invalid from this point on.
int aio_release(struct io_handle h);

// Return the request's staging buffer (BSIZE bytes) only in DONE; NULL for
// pending/error/invalid handles. The pointer stays valid until aio_release().
// Contents are defined only after DONE (aio_wait()==0 / aio_poll()==1) and the
// caller must treat them as read-only; the pool frees the slot, not the caller.
void *aio_data(struct io_handle h);

// ---------------------------------------------------------------------------
// W6-I01 (owner/cancel/exit, docs/week03/lifecycle-review.md §5.3-§5.6).
// Process context, takes io_lock itself. The owner is the pid recorded by
// aio_read_submit(); every public handle API above checks it (IO_EPERM).
// ---------------------------------------------------------------------------

// Cancel a QUEUED request owned by the caller: unlink it from the pending queue
// under io_lock, mark it ERROR with status IO_ECANCELED, errors++/canceled++,
// wakeup. The slot is kept until aio_release() (same lifetime as any terminal
// request). INFLIGHT/terminal -> IO_EBUSY (virtio-blk has no abort). Stale ->
// IO_ENOENT; another process' handle -> IO_EPERM.
int aio_cancel(struct io_handle h);

// Give a handle back without reading the result. QUEUED: cancel + auto-free.
// INFLIGHT: set IO_REQ_ORPHAN; the IRQ completion fans the terminal state out
// and auto-frees the slot (never before the DMA is complete). Terminal: free.
// Returns 0 or an IO_E* error (owner check as above).
int aio_abandon(struct io_handle h);

// Called by kexit() for the exiting process, before it takes p->lock and in
// process context. Scans all IO_NREQ slots owned by pid:
//   QUEUED   -> unlink, ERROR/IO_ECANCELED, errors++, canceled++, auto-free;
//   INFLIGHT -> set ORPHAN (the IRQ completion auto-frees after DMA);
//   terminal -> auto-free now.
// Returns after every owned slot is either FREE or marked ORPHAN. Idempotent.
void io_owner_exit(int pid);

// Fill *out with request-layer counters. Process context; takes io_lock.
void io_get_stats(struct io_stats *out);

// W4-I01: same as io_get_stats() but the caller already holds io_lock. The
// gauges Q/I/D/X/F are derived from slot states, so they cannot drift from the
// pool. No sleep, no allocation, no print. Implemented in io_request.c.
void io_get_stats_locked(struct io_stats *out);

// New in W4-I01: one consistent snapshot of request + queue/policy + driver +
// latency under a single io_lock acquisition (D23). io_get_snapshot() is the
// process-context entry point and takes io_lock; io_snapshot_locked() requires
// the caller to hold io_lock (it is safe from a test/IRQ-adjacent context that
// already serialises against the driver). Neither sleeps, allocates or prints.
void io_get_snapshot(struct io_snapshot *out);
void io_snapshot_locked(struct io_snapshot *out);

// Snapshot of driver counters (descriptor pressure, owner split, head reuse).
// Process context; takes io_lock. Implemented in virtio_disk.c by W2-H02.
void virtio_disk_get_stats(struct io_desc_stats *out);

// W4-I01: locked helper for the unified snapshot; requires io_lock held.
// Reviewed by Hoàng (driver lock/timing) because it replaces a second
// acquisition inside io_snapshot_locked(). Implemented in virtio_disk.c.
void virtio_disk_get_stats_locked(struct io_desc_stats *out);

// ---------------------------------------------------------------------------
// Request-layer internal helpers (W2-I01, implemented in kernel/io_request.c).
// Callers MUST hold io_lock; the _locked suffix states that precondition.
// These are the primitives that aio_read_submit()/aio_poll()/aio_wait()/
// aio_release() (W2-I02) and the kernel sefltest build on. They never sleep,
// never allocate and never touch the device.
// ---------------------------------------------------------------------------

// Pick a FREE slot, mark it IO_ALLOCATED, initialise every field (staging
// buffer zeroed, head/next = IO_NIL) and return it. The generation is NOT
// bumped here: it belongs to the slot and changes only on release, so a handle
// from an older occupancy stays stale across reuse.
// Returns NULL when all IO_NREQ slots are in use and increments
// stats.eagain_pool; the caller maps that to IO_EAGAIN.
struct io_request *io_alloc_slot_locked(void);

// Validate (id in range, slot in use, generation match) and return the slot.
// Never dereferences an out-of-range index. Returns NULL for a stale/invalid
// handle and increments stats.stale_handle; callers map that to IO_ENOENT.
struct io_request *io_lookup_handle_locked(struct io_handle h);

// Release a terminal slot (DONE/ERROR only, waiters == 0) back to the pool:
// bump the generation (never 0), reset the slot to FREE, invalidate the handle.
// Returns 0, IO_EBUSY (still live or has a waiter) or IO_ENOENT (stale).
// Descriptor chains are already reclaimed by the IRQ before DONE, so this
// function never touches virtqueue state (contract D7).
int io_release_locked(struct io_handle h);

// ---------------------------------------------------------------------------
// Request <-> queue contract. Implemented in kernel/io_queue.c (W2-L01).
// All *_locked functions require io_lock held; they never sleep or allocate.
// ---------------------------------------------------------------------------

// One-time queue init (called by io_init()).
void io_queue_init(void);

// Append req to the FCFS pending queue: state = QUEUED, monotonic enqueue_seq,
// next link. Caller has already validated fields. Context: io_lock held.
void io_queue_enqueue_locked(struct io_request *req);

// Dispatch as many QUEUED requests as the driver accepts, in enqueue_seq order.
// Stops at the first IO_EAGAIN (keeps the request at the head, keeps its
// enqueue_seq) and never busy-spins. Must be called with io_lock held from:
//   1. aio_read_submit() after enqueue,
//   2. virtio_disk_intr() after a completion was handled and its chain reclaimed,
//   3. virtio_disk_rw() after the stock caller reclaims its chain (W2-H02/G02).
void io_dispatch_locked(void);

// Current number of QUEUED requests. Context: io_lock held.
int io_queue_count_locked(void);

// Queue/policy counters (D20). Written by kernel/io_queue.c under io_lock and
// copied out in the same lock domain; included in the W4-I01 unified snapshot.
// Counters are cumulative and never decremented.
struct ioq_counters {
  uint enqueued;        // requests appended to the pending queue
  uint dispatched;      // requests the driver accepted (committed DISPATCH)
  uint eagain;          // dispatch loops that stopped on IO_EAGAIN
  uint boundary_events; // committed logical BOUNDARY events (SCAN)
  uint trace_overflow;  // committed events dropped because the trace was full
  uint policy_switches; // committed runtime switches (no-op/invalid excluded)
  uint dl_expired;      // DEADLINE dispatches chosen as expired
  uint dl_fifo;         // DEADLINE dispatches forced by the batch limit (FIFO)
  // ---- W6-I02 (appended): command-level counters ----
  uint commands_created;    // device commands committed (single or merged)
  uint commands_dispatched; // device commands accepted by the driver
  uint merged_commands;     // commands with 2..4 children
  uint merged_blocks;       // total blocks carried by merged commands
  uint merge_fallback;      // merged attempt declined; single READ dispatched
  // ---- W6 PTO-40 (appended, D24). `dispatched` above still counts CHILD
  // requests (+nblocks per command) so S = Q + I + C + E stays per-request.
  // merge_fallback above: merged EAGAIN -> oldest child sent as single READ.
  uint merge_append;        // enqueues appended to the tail block of a command
  uint merge_prepend;       // enqueues prepended before the start of a command
  uint merge_split;         // middle-of-range detaches that split a command
  uint merge_eagain;        // merged try-submits refused with IO_EAGAIN
  uint removed;             // QUEUED children removed (D17: cancel/cleanup)
};

// Copy the committed queue counters. Context: io_lock held; no sleep/alloc.
void io_queue_get_counters_locked(struct ioq_counters *out);

// Copy the DISPATCH order (enqueue_seq) of committed events, up to max entries.
// Context: io_lock held. The full typed trace is io_queue_trace_snapshot_locked.
int io_queue_trace_locked(uint *out, int max);

// ---------------------------------------------------------------------------
// W3-G01 (week 3): queue additions required by SCAN (implemented by W3-L01).
// All *_locked functions require io_lock held; they never sleep or allocate.
// Semantics: docs/week03/interface.md D14-D19.
// ---------------------------------------------------------------------------

// Remove one QUEUED request from any queue position (D17). Must preserve the
// head/tail/count/by_id/next invariants and the enqueue_seq of every remaining
// request. Returns void; it is a contract violation to pass a non-QUEUED
// request. Used by SCAN tests and by the future cancel/orphan cleanup (W3-I01).
// W6 PTO-40: if req is a child of a merged command, only req leaves: an end
// block shrinks the command, a middle block splits it into two commands. Every
// remaining child keeps seq/t_enqueue; each part is re-keyed by its own oldest
// child and re-inserted in min_seq order. Nothing is dispatched here.
void io_queue_remove_locked(struct io_request *req);

// Snapshot the committed SCAN state (head/direction/policy/boundary count).
// Context: io_lock held.
void io_queue_get_scan_state_locked(struct ioq_scan_state *out);

// Copy up to max committed trace events for the independent oracle (D18).
// Returns the number of events copied (<= max); context: io_lock held.
int io_queue_trace_snapshot_locked(struct ioq_trace_ev *out, int max);

// W4-L02 (D22): runtime policy switch while requests are QUEUED and INFLIGHT.
// Validates the enum before any mutation (IO_EINVAL, nothing changes); the
// same policy is a no-op (returns 0, no epoch/counter/event). Otherwise commits
// policy, epoch+1, switches+1 and one SWITCH event under io_lock. It never
// touches the queue (no re-enqueue, id/gen/seq/t_enqueue unchanged) nor any
// INFLIGHT request. Entering SCAN: head = last successful dispatch block (or 0),
// direction = UP. Entering DEADLINE: batch_count = 0. Does not dispatch: the
// next pick (submit/completion) uses the new policy. Context: io_lock held.
int io_queue_set_policy_locked(enum io_policy policy);

// Snapshot of deadline/switch state. Context: io_lock held.
void io_queue_get_policy_state_locked(struct ioq_policy_state *out);

// ---------------------------------------------------------------------------
// W6 PTO-40 (Lợi): queue commands and READ merge (D24, docs/week06/
// queue-merge-contract.md). The queue holds exactly ONE entry per command; a
// command covers 1..IOQ_MERGE_MAX_BLOCKS contiguous blocks, each block one
// child request (the slot whose handle the caller holds). Children are never
// visible to a policy on their own. Policy keys of a command:
//   FCFS     min_seq (oldest child)          tie: list order (= min_seq)
//   DEADLINE oldest child t_enqueue, expiry  POSITION: lowest start
//   SCAN     UP: start, DOWN: end; a command containing the head is picked
//            first; after dispatch head = end (UP) or start (DOWN)
// Merge is OFF unless enabled (max_blocks 1). Only QUEUED READs on ROOTDEV that
// extend a command at end+1 (append) or start-1 (prepend), stay below cap and
// do not overlap the command are merged. A duplicate/overlapping block gets its
// own command. Children keep their own seq/t_enqueue/gen forever.
// ---------------------------------------------------------------------------
#define IOQ_MERGE_MAX_BLOCKS 4 // 4 x BSIZE = 4096 B, one bounce buffer

// Configure merge for FUTURE enqueues (existing commands are not regrouped).
// max_blocks 1 = off, 2..IOQ_MERGE_MAX_BLOCKS = on; cap_blocks bounds the
// merged range (exclusive, 1..FSSIZE; pass FSSIZE or the device capacity).
// Returns IO_EINVAL, without any change, for a bad argument or when this build
// has no merged backend (neither IO_MERGE_READ nor IOQ_SELFTEST).
// Context: io_lock held.
int io_queue_set_merge_locked(int max_blocks, uint cap_blocks);
int io_queue_get_merge_max_locked(void);

// Snapshot of one queue command for tests/oracle (index 0 = list head).
// Returns 0, or -1 when idx >= number of commands. Context: io_lock held.
struct ioq_cmd_view {
  uint start;
  uint nblocks;
  uint min_seq;
  uint min_t;
  int child[IOQ_MERGE_MAX_BLOCKS]; // request id of block start+i
};
int io_queue_cmd_view_locked(int idx, struct ioq_cmd_view *out);
int io_queue_ncmd_locked(void);

// Process-context wrapper: takes io_lock itself. Kernel control only in week 4
// (no user syscall yet). Production boots FCFS; nothing calls this by default.
int io_set_policy(enum io_policy policy);
int io_set_merge(int max_blocks);

#if defined(IOQ_SELFTEST) || defined(IO_HW_SELFTEST)
// TEST-ONLY: select the policy before the first request is enqueued (queue
// must be empty; panics in test builds otherwise). Boot/test config only (D19);
// use io_queue_set_policy_locked()/io_set_policy() to switch under load (D22).
void io_queue_set_policy(enum io_policy policy);
#endif

// ---------------------------------------------------------------------------
// Request <-> driver contract. Implemented in kernel/virtio_disk.c (W2-H01/H02)
// and kernel/io_request.c (completion callback). All _locked functions require
// io_lock held; the IRQ path must not sleep, allocate, copyin/copyout or printk.
// ---------------------------------------------------------------------------

// THE single lock domain for the async prototype: returns &disk.vdisk_lock.
// It is the same lock the stock driver and virtio_disk_intr() already use, so
// there is exactly one lock and no lock-order inversion between queue and driver.
// Implemented by W2-H01; callable after virtio_disk_init().
struct spinlock *virtio_disk_io_lock(void);
// Whole filesystem blocks, capped at FSSIZE, from the boot device config.
uint virtio_disk_merge_limit(void);

// Try to publish req (already QUEUED, op READ, blockno set) as one 3-descriptor
// chain (header/data/status). On success sets state = INFLIGHT, req->head and
// the per-head owner map BEFORE publishing to the avail ring, fences, notifies
// the device and returns 0. On shortage of descriptors it rolls back every
// descriptor it took, leaves the request untouched (still QUEUED) and returns
// IO_EAGAIN. Never sleeps, never partially publishes. Context: io_lock held,
// process or IRQ context (the dispatcher runs from both); never sleeps.
int virtio_disk_try_submit_read(struct io_request *req);

#ifdef IO_MERGE_READ
#define IO_MERGE_MAX_CHILDREN 4

// The caller selects QUEUED reads from one contiguous ROOTDEV range and
// retains the lock across this call and unlinking of accepted INFLIGHT requests
// from the pending list, as in the single-read dispatcher. Child order may be
// arbitrary. IO_EINVAL and IO_EAGAIN leave all children queued and unpublished.
int virtio_disk_try_submit_merged_read(struct io_request *const *children, int count);
#endif

// Complete one async request that the driver just reaped from the used ring.
// The driver has already validated the head->request mapping and copied the
// 1-byte device status into dev_status. Sets DONE (dev_status == 0) or ERROR,
// records req->status/t_complete, bumps completed/errors, wakeup(req). Does not
// touch descriptors and does not dispatch; the caller handles the chain and
// then calls io_dispatch_locked(). IRQ context, io_lock held, no sleep.
void io_async_completed_locked(struct io_request *req, int dev_status);

// Driver transition before publishing the chain. Same io_lock held; updates
// max_inflight while simultaneous INFLIGHT states are still observable.
void io_started_locked(struct io_request *req, int head);

#if defined(IO_HW_SELFTEST) || defined(IO_POLICY_STRESS_SELFTEST) || defined(IO_MERGE_SELFTEST)
// Test-only controls over real device completions. Holding used processing
// does not prevent DMA: buffers/chains stay live until actual reaping.
void virtio_test_hold_used(int hold);
uint virtio_test_used_count(void);
void virtio_test_reverse_pair(void);
uint virtio_test_reversed(void);
void virtio_test_status(struct io_handle h, int status);
void virtio_test_unhold_locked(void);
void io_hw_set_wait_hook(void (*fn)(void));
int io_hw_selftest(void);
#endif

#ifdef IO_MERGE_SELFTEST
struct io_merge_test_snapshot {
  uint16 published;
  uint16 reaped;
  uint used_head;
  int free_bounce;
};
void virtio_merge_test_snapshot_locked(struct io_merge_test_snapshot *out);
struct io_request *io_merge_test_stage_locked(uint blockno);
int io_merge_selftest(void);

// W6-I02 acceptance hooks for the queue-side merge planner and lifecycle cases.
// All of them are test-only (never compiled into a production kernel).
// Enable/disable merging at runtime (default: off, so FCFS/SCAN/deadline keep
// their week-3/4 behavior bit-for-bit until a test explicitly turns it on).
void ioq_test_set_merge(int on);
// While held, io_dispatch_locked() returns immediately, so a test can make a
// group of adjacent READs reach QUEUED together and then merge them in one
// controlled dispatch (ioq_test_kick_dispatch()).
void ioq_test_hold_dispatch(int hold);
int ioq_test_dispatch_held(void);
void ioq_test_kick_dispatch(void);
#endif

#ifdef IO_ACCEPT_SELFTEST
// W6-I02 acceptance suite: merged-READ oracle cases M1-M10 + negative controls
// N1-N3 and lifecycle cases (cancel/orphan/done-on-exit/stale). Runs from the
// init process through SYS_io_selftest; prints IO-ACCEPT: ... markers that the
// host-side independent oracle (scripts/check-week06-hieu.py) checks.
int io_accept_selftest(void);
#endif

#ifdef IO_BENCH_SELFTEST
// W7-I01 (Hiếu): benchmark protocol/pilot entry. Runs from the init process
// through SYS_io_selftest; prints IO-BENCH: ... actual markers that the host
// oracle (scripts/check-week07-hieu.py) recomputes independently.
int io_bench_selftest(int op, int arg);
#endif

#ifdef IO_MERGE_SCHED_SELFTEST
// PTO-40 x PTO-41: READ gộp thật đi qua aio_read_submit + queue (Lợi).
uint ioq_test_merge_limit_locked(void);
int io_merge_sched_selftest(void);
#endif

// ---------------------------------------------------------------------------
// TEST-ONLY hooks for `make test-io` (W2-I02). Compiled only with
// -DIO_SELFTEST; never present in a production kernel. They let the kernel
// selftest drive completion deterministically without a real device/IRQ:
//   - a one-shot hook called INSIDE aio_wait(), after sleep_prepare() and
//     before release()+sleep(), to exercise the lost-wakeup window (T06a);
//   - a timer-tick completion so a real sleeping waiter is woken by an
//     interrupt (T06b, controlled by a tick countdown, not a lucky delay);
//   - a flag the selftest uses to prove the sleep path was entered.
// ---------------------------------------------------------------------------
#ifdef IO_SELFTEST
// fn(req) runs with io_lock held, in process context, must not sleep.
void io_test_set_wait_hook(void (*fn)(struct io_request *));
// Arm completion of h after delay_ticks timer ticks (status 0 = DONE, else
// ERROR). Must be called from process context; the request must be INFLIGHT.
void io_test_arm_timer_completion(struct io_handle h, int status, int delay_ticks);
// 1 if the last aio_wait() reached the sleep() path; clears the flag.
int io_test_take_slept_flag(void);
// Called from clockintr() on every timer tick in a -DIO_SELFTEST build.
void io_test_timer_tick(void);
#endif

#endif // _IO_REQUEST_H_
