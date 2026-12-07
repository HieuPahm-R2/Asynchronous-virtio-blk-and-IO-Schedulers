// kernel/io_bench_test.c: W7-I01 (Hiếu) — protocol đo benchmark READ gộp trên
// nhánh tích hợp (queue PTO-40 + backend PTO-41 + oracle PTO-42) và pilot
// tối thiểu theo kế hoạch tuần 7.
//
// Nguyên tắc (docs/benchmark-protocol.md):
//   - Workload fixture xác định: 32 block cuối ảnh (1968..1999), mỗi block
//     1024 B, byte = block*17 + i*31 + (i>>8)*7 (mod 256). Host ghi fixture
//     vào BẢN COPY fs.img trước khi boot (scripts/check-week07-hieu.py).
//   - 4 reader tiến trình, mỗi reader cửa sổ 4 READ async (tổng 16 = IO_NREQ).
//     Workload 0 = đọc tuần tự liền kề trong dải 8 block của reader; workload 1
//     = ngẫu nhiên theo seed (LCG giống hệt mô hình host).
//   - Mỗi boot chạy đúng IO_BENCH_REPS cửa sổ đo (+IO_BENCH_WARMUP warm-up) để
//     host tách từng "lượt" thành một boot độc lập (IO_BENCH_REPS=1,
//     IO_BENCH_WARMUP=0 trong pilot). t1-t0 đo bằng rdtime 10 MHz (không dùng
//     tick 100 ms cho cửa sổ ngắn). Kernel chỉ IN "actual"; PASS/FAIL và mọi
//     đại lượng dẫn xuất do host tự tính lại (checksum, mô hình block, bất biến
//     command/child, MiB/s...).
//   - Probe độc lập: SCAN ở biên (thứ tự dispatch + event biên) và tuổi DEADLINE
//     giữ qua đổi policy (expiry theo min_t của child cũ nhất). Host so với danh
//     sách kỳ vọng viết tay từ spec D14-D15/D21/D24, không lấy từ trace kernel.
//
// Chỉ build test: -DIO_BENCH_SELFTEST -DIO_MERGE_SELFTEST -DIO_MERGE_READ.
// Production build chỉ thấy translation unit rỗng.
#ifdef IO_BENCH_SELFTEST
#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "fs.h"
#include "proc.h"
#include "virtio.h"
#include "io_request.h"
#include "io_bench_test.h"

#define BENCH_BS 1024
#define BENCH_FIXTURE (FSSIZE - 32) // 1968
#define BENCH_FIXTURE_N 32
#define BENCH_SEG (BENCH_FIXTURE_N / IO_BENCH_READERS)
#define BENCH_FNV_OFFSET 2166136261U
#define BENCH_FNV_PRIME 16777619U
#define BENCH_WATCHDOG_S 60

struct bench_worker_stat {
  int pid;
  uint submitted;
  uint completed;
  uint eagain;
  uint data_errors;
  uint failures;
  uint blocks_hash;
  uint data_sum;
};

static struct bench_worker_stat bench_w[IO_BENCH_READERS];

static struct {
  int live;
  int ready;
  int go;
  int finished;
  int rep;
  uint t0;
  uint t1;
  struct io_snapshot before_snap;
  struct io_snapshot after_snap;
  struct ioq_counters before_q;
  struct ioq_counters after_q;
  struct io_merge_test_snapshot before_ring;
  struct io_merge_test_snapshot after_ring;
} bench;

static struct ioq_trace_ev bench_evs[IOQ_TRACE_N];

static uint
bench_read_ticks(void)
{
  uint t;
  acquire(&tickslock);
  t = ticks;
  release(&tickslock);
  return t;
}

// Byte thứ j của block fixture. Công thức phải giống host (scripts/check-week07-hieu.py).
static uchar
bench_fixture_byte(uint block, uint j)
{
  return (uchar)(block * 17 + j * 31 + (j >> 8) * 7);
}

// FNV-1a 32-bit trên một block 1024 B ĐỌC THẬT từ thiết bị.
static uint
bench_block_fnv(const uchar *data, uint block, uint *bad_bytes)
{
  uint fnv = BENCH_FNV_OFFSET;

  if (data == 0) {
    (*bad_bytes)++;
    return fnv;
  }
  for (uint j = 0; j < BENCH_BS; j++) {
    uchar want = bench_fixture_byte(block, j);
    if (data[j] != want)
      (*bad_bytes)++;
    fnv = (fnv ^ data[j]) * BENCH_FNV_PRIME;
  }
  return fnv;
}

// Block mà reader w đọc ở lần submit thứ seq (0-based). Phải giống host:
//   sequential: base + (seq % BENCH_SEG), base = FIXTURE + w*BENCH_SEG
//   random: LCG 32-bit giống io_stress_test.c (pick_fixture_block)
static uint
bench_block(int w, uint seq)
{
  if (IO_BENCH_WORKLOAD == 0)
    return (uint)(BENCH_FIXTURE + w * BENCH_SEG) + (seq % BENCH_SEG);

  uint x = (uint)IO_BENCH_SEED ^ ((uint)(w + 1) * 0x9e3779b1U) ^ (seq * 0x85ebca6bU);
  x ^= x >> 16;
  x *= 0x7feb352dU;
  x ^= x >> 15;
  return (uint)BENCH_FIXTURE + (x & 31U);
}

// Một mẫu nhất quán: snapshot + counter queue + snapshot ring, cùng một lần giữ io_lock.
static void
bench_sample(struct io_snapshot *snap, struct ioq_counters *qc,
             struct io_merge_test_snapshot *ring)
{
  struct spinlock *lk = virtio_disk_io_lock();

  acquire(lk);
  io_snapshot_locked(snap);
  io_queue_get_counters_locked(qc);
  virtio_merge_test_snapshot_locked(ring);
  release(lk);
}

// Chờ hệ thống rảnh hoàn toàn (drain) với watchdog rdtime.
static int
bench_wait_drain(void)
{
  uint64 start = r_time();

  for (;;) {
    struct io_snapshot s;
    io_get_snapshot(&s);
    if (s.queued == 0 && s.inflight == 0 && s.done == 0 && s.error == 0 &&
        s.free_req == IO_NREQ)
      return 0;
    if (r_time() - start > BENCH_WATCHDOG_S * IO_BENCH_TIME_HZ) {
      printk("IO-BENCH: FAIL drain timeout q=%d i=%d d=%d x=%d free=%d\n", s.queued,
             s.inflight, s.done, s.error, s.free_req);
      return 1;
    }
    yield();
  }
}

// ---------------------------------------------------------------------------
// Worker: 4 tiến trình con của init, mỗi tiến trình giữ IO_BENCH_WINDOW READ
// async trên thiết bị. Worker chỉ in "actual" và tự kiểm pattern fixture.
// ---------------------------------------------------------------------------
static int
bench_run_worker(int w)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_handle h[IO_BENCH_WINDOW];
  uint blk[IO_BENCH_WINDOW];
  int active[IO_BENCH_WINDOW];
  struct bench_worker_stat local;
  uint64 start;
  uint completed = 0;
  uint data_errors = 0;
  uint failures = 0;

  if (w < 0 || w >= IO_BENCH_READERS || myproc() == 0)
    return 1;

  memset(&local, 0, sizeof(local));
  memset(h, 0, sizeof(h));
  memset(active, 0, sizeof(active));
  local.pid = myproc()->pid;
  local.blocks_hash = BENCH_FNV_OFFSET ^ (uint)w;

  // Barrier: worker cuối cùng đặt t0 (rdtime) rồi thả tất cả cùng chạy.
  acquire(lk);
  bench.ready++;
  if (bench.ready == IO_BENCH_READERS) {
    bench.t0 = (uint)r_time();
    bench.go = 1;
  }
  release(lk);
  while (!bench.go)
    yield();
  start = r_time();

  while (completed < IO_BENCH_READS_PER_WORKER && failures == 0) {
    // Nạp đủ cửa sổ: submit liền nhau để READ liền kề có cơ hội gộp (queue
    // PTO-40) khi thiết bị/queue đang bận; EAGAIN thì để vòng reap tiến triển.
    for (int s = 0; s < IO_BENCH_WINDOW && local.submitted < IO_BENCH_READS_PER_WORKER;
         s++) {
      if (active[s])
        continue;
      struct io_handle hh = { -1, 0 };
      uint b = bench_block(w, local.submitted);
      int rc = aio_read_submit(ROOTDEV, b, &hh);

      if (rc == IO_EAGAIN) {
        local.eagain++;
        break;
      }
      if (rc != 0 || hh.id < 0 || hh.id >= IO_NREQ) {
        local.failures++;
        failures++;
        break;
      }
      h[s] = hh;
      blk[s] = b;
      active[s] = 1;
      local.submitted++;
      local.blocks_hash = (local.blocks_hash ^ b) * BENCH_FNV_PRIME;
    }

    // Reap MỌI slot đã xong (không chỉ một) để giảm áp lực EAGAIN khi 16 slot
    // của pool cùng bận; sau đó vòng sau nạp lại cửa sổ.
    int reaped = 0;
    for (int s = 0; s < IO_BENCH_WINDOW; s++) {
      if (!active[s])
        continue;
      int prc = aio_poll(h[s]);
      if (prc == 0)
        continue;
      if (prc < 0) {
        local.failures++;
        failures++;
        active[s] = 0;
        continue;
      }
      int rc = aio_wait(h[s]);
      if (rc != 0) {
        local.failures++;
        failures++;
      } else {
        uint bad = 0;
        uint fnv = bench_block_fnv(aio_data(h[s]), blk[s], &bad);
        data_errors += bad;
        local.data_sum += fnv; // tổng (mod 2^32): độc lập thứ tự hoàn thành
        if (bad) {
          local.failures++;
          failures++;
        }
      }
      if (aio_release(h[s]) != 0) {
        local.failures++;
        failures++;
      }
      active[s] = 0;
      completed++;
      reaped++;
    }
    if (reaped == 0)
      yield();

    if (r_time() - start > BENCH_WATCHDOG_S * IO_BENCH_TIME_HZ) {
      local.failures++;
      failures++;
      break;
    }
  }

  for (int s = 0; s < IO_BENCH_WINDOW; s++) {
    if (!active[s])
      continue;
    (void)aio_wait(h[s]);
    (void)aio_release(h[s]);
    active[s] = 0;
  }

  local.completed = completed;
  local.data_errors = data_errors;
  local.failures = failures;
  acquire(lk);
  bench_w[w] = local;
  bench.finished++;
  release(lk);
  return failures == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Controller (chạy trong tiến trình init).
// ---------------------------------------------------------------------------
static int
bench_setup(void)
{
  if (bench_wait_drain() != 0)
    return 1;
  if (IO_BENCH_PROBES) {
    printk("IO-BENCH: mode=probes target=week7 time_hz=%d\n", (int)IO_BENCH_TIME_HZ);
    return 0;
  }
  if (io_set_policy((enum io_policy)IO_BENCH_POLICY) != 0) {
    printk("IO-BENCH: FAIL set policy %d\n", IO_BENCH_POLICY);
    return 1;
  }
  ioq_test_set_merge(IO_BENCH_MERGE ? 1 : 0); // hook: 1 = bật, 0 = tắt
  printk("IO-BENCH: config policy=%d merge=%d workload=%d readers=%d outstanding=%d "
         "reads=%d reps=%d warmup=%d seed=0x%x time_hz=%d fixture=%d..%d block_size=%d\n",
         IO_BENCH_POLICY, IO_BENCH_MERGE, IO_BENCH_WORKLOAD, IO_BENCH_READERS,
         IO_BENCH_WINDOW, IO_BENCH_READS_PER_WORKER, IO_BENCH_REPS, IO_BENCH_WARMUP,
         (uint)IO_BENCH_SEED, (int)IO_BENCH_TIME_HZ, (int)BENCH_FIXTURE,
         (int)(BENCH_FIXTURE + BENCH_FIXTURE_N - 1), BENCH_BS);
  return 0;
}

static int
bench_begin(int rep)
{
  struct spinlock *lk = virtio_disk_io_lock();

  if (bench_wait_drain() != 0)
    return 1;

  bench_sample(&bench.before_snap, &bench.before_q, &bench.before_ring);
  acquire(lk);
  bench.live = 1;
  bench.ready = 0;
  bench.go = 0;
  bench.finished = 0;
  bench.rep = rep;
  bench.t0 = 0;
  bench.t1 = 0;
  for (int w = 0; w < IO_BENCH_READERS; w++)
    memset(&bench_w[w], 0, sizeof(bench_w[w]));
  release(lk);
  printk("IO-BENCH: begin rep=%d warmup=%d\n", rep, rep < IO_BENCH_WARMUP ? 1 : 0);
  return 0;
}

static int
bench_finish(int rep)
{
  struct io_snapshot after_snap;
  struct ioq_counters after_q;
  struct io_merge_test_snapshot after_ring;
  struct bench_worker_stat ws[IO_BENCH_READERS];
  struct spinlock *lk = virtio_disk_io_lock();
  int failures = 0;
  int finished;

  // t1 ở ngay điểm tiến trình cha thấy mọi worker đã xong; sau đó mới kiểm drain.
  acquire(lk);
  bench.t1 = (uint)r_time();
  finished = bench.finished;
  release(lk);
  if (finished != IO_BENCH_READERS) {
    printk("IO-BENCH: FAIL rep=%d finished=%d/%d\n", rep, finished, IO_BENCH_READERS);
    failures++;
  }
  if (bench_wait_drain() != 0)
    failures++;
  bench_sample(&after_snap, &after_q, &after_ring);
  acquire(lk);
  for (int w = 0; w < IO_BENCH_READERS; w++)
    ws[w] = bench_w[w];
  release(lk);

  uint cycles = bench.t1 - bench.t0;
  uint children = after_snap.submitted - bench.before_snap.submitted;
  uint completed = after_snap.completed - bench.before_snap.completed;
  uint errors = after_snap.errors - bench.before_snap.errors;
  uint released = after_snap.released - bench.before_snap.released;
  uint commands = after_q.commands_dispatched - bench.before_q.commands_dispatched;
  uint commands_created = after_q.commands_created - bench.before_q.commands_created;
  uint merged_commands = after_q.merged_commands - bench.before_q.merged_commands;
  uint merged_blocks = after_q.merged_blocks - bench.before_q.merged_blocks;
  uint eagain = after_q.eagain - bench.before_q.eagain;
  uint merge_eagain = after_q.merge_eagain - bench.before_q.merge_eagain;
  uint merge_fallback = after_q.merge_fallback - bench.before_q.merge_fallback;
  uint merge_append = after_q.merge_append - bench.before_q.merge_append;
  uint merge_prepend = after_q.merge_prepend - bench.before_q.merge_prepend;
  uint wait_ticks = after_snap.latency.wait_sum - bench.before_snap.latency.wait_sum;
  uint service_ticks = after_snap.latency.service_sum - bench.before_snap.latency.service_sum;
  uint latency_samples = after_snap.latency.samples - bench.before_snap.latency.samples;
  uint total_max_ticks = after_snap.latency.total_max;
  uint zero_total = after_snap.latency.zero_total - bench.before_snap.latency.zero_total;
  uint data_errors = 0;
  uint data_sum = 0;
  uint submitted_workers = 0;
  uint completed_workers = 0;
  uint eagain_workers = 0;

  for (int w = 0; w < IO_BENCH_READERS; w++) {
    printk("IO-BENCH: worker rep=%d w=%d pid=%d submitted=%d completed=%d eagain=%d "
           "data_errors=%d failures=%d blocks_hash=0x%x data_sum=0x%x\n",
           rep, w, ws[w].pid, ws[w].submitted, ws[w].completed, ws[w].eagain,
           ws[w].data_errors, ws[w].failures, ws[w].blocks_hash, ws[w].data_sum);
    data_errors += ws[w].data_errors;
    data_sum += ws[w].data_sum;
    submitted_workers += ws[w].submitted;
    completed_workers += ws[w].completed;
    eagain_workers += ws[w].eagain;
    failures += ws[w].failures;
  }

  uint expect_children = (uint)IO_BENCH_READERS * IO_BENCH_READS_PER_WORKER;
  // Bất biến accounting phía kernel (host kiểm lại độc lập toàn bộ các số này).
  if (submitted_workers != expect_children || completed_workers != expect_children ||
      children != expect_children || completed != expect_children ||
      released != expect_children || errors != 0 || data_errors != 0)
    failures++;
  if (commands_created != commands)
    failures++;
  // commands = single + merged; children = single + merged_blocks.
  if (commands != merged_commands + (children - merged_blocks))
    failures++;
  if (after_snap.free_req != IO_NREQ || after_snap.desc.free_desc != NUM ||
      after_ring.free_bounce != 2 || after_snap.queued != 0 ||
      after_snap.inflight != 0 || after_snap.done != 0 || after_snap.error != 0)
    failures++;
  if (IO_BENCH_MERGE == 0) {
    if (merged_commands != 0 || merged_blocks != 0 || commands != children)
      failures++;
  } else if (merged_commands == 0 || merged_blocks < 2 || commands >= children) {
    failures++;
  }

  printk("IO-BENCH: run point=p%d-m%d-w%d rep=%d warmup=%d policy=%d merge=%d "
         "workload=%d readers=%d outstanding=%d seed=0x%x time_hz=%d cycles=%u "
         "children=%u completed=%u commands=%u commands_created=%u merged_commands=%u "
         "merged_blocks=%u single_commands=%u errors=%u data_errors=%d eagain=%u "
         "merge_eagain=%u merge_fallback=%u merge_append=%u merge_prepend=%u "
         "max_inflight=%u wait_ticks=%u service_ticks=%u latency_samples=%u "
         "total_max_ticks=%u zero_total=%u free_req=%u free_desc=%u free_bounce=%d "
         "eagain_workers=%u workload_name=%s data_sum=0x%x %s\n",
         IO_BENCH_POLICY, IO_BENCH_MERGE, IO_BENCH_WORKLOAD, rep,
         rep < IO_BENCH_WARMUP ? 1 : 0, IO_BENCH_POLICY, IO_BENCH_MERGE,
         IO_BENCH_WORKLOAD, IO_BENCH_READERS, IO_BENCH_WINDOW, (uint)IO_BENCH_SEED,
         (int)IO_BENCH_TIME_HZ, cycles, children, completed, commands, commands_created,
         merged_commands, merged_blocks, commands - merged_commands, errors, data_errors,
         eagain, merge_eagain, merge_fallback, merge_append, merge_prepend,
         after_snap.max_inflight, wait_ticks, service_ticks, latency_samples,
         total_max_ticks, zero_total, after_snap.free_req, after_snap.desc.free_desc,
         after_ring.free_bounce, eagain_workers,
         (IO_BENCH_WORKLOAD == 0 ? "seq" : "rand"), data_sum,
         failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}

static int
bench_summary(void)
{
  struct io_snapshot s;
  struct io_merge_test_snapshot ring;
  struct ioq_counters qc;
  struct spinlock *lk = virtio_disk_io_lock();
  int failures = 0;

  if (bench_wait_drain() != 0)
    failures++;
  bench_sample(&s, &qc, &ring);
  if (s.free_req != IO_NREQ || s.desc.free_desc != NUM || ring.free_bounce != 2 ||
      s.queued || s.inflight || s.done || s.error)
    failures++;
  acquire(lk);
  int qn = io_queue_count_locked();
  release(lk);
  if (qn != 0)
    failures++;
  printk("IO-BENCH: drain q=%d i=%d d=%d x=%d free_req=%d free_desc=%d free_bounce=%d "
         "queue=%d status=%s\n",
         s.queued, s.inflight, s.done, s.error, s.free_req, s.desc.free_desc,
         ring.free_bounce, qn, failures == 0 ? "PASS" : "FAIL");
  printk("IO-BENCH: %s failures=%d\n", failures == 0 ? "PASS" : "FAIL", failures);
  return failures == 0 ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Probe độc lập: SCAN ở biên và tuổi DEADLINE giữ qua đổi policy.
// Host so chuỗi sự kiện in ra với danh sách kỳ vọng viết tay từ spec.
// ---------------------------------------------------------------------------
static int
bench_submit(uint block, struct io_handle *h)
{
  int rc = aio_read_submit(ROOTDEV, block, h);

  if (rc != 0) {
    printk("IO-BENCH: FAIL probe submit block=%d rc=%d\n", block, rc);
    return 1;
  }
  return 0;
}

static int
bench_finish_handle(struct io_handle h)
{
  int rc = aio_wait(h);

  if (rc != 0) {
    printk("IO-BENCH: FAIL probe wait rc=%d\n", rc);
    return 1;
  }
  if (aio_release(h) != 0) {
    printk("IO-BENCH: FAIL probe release\n");
    return 1;
  }
  return 0;
}

static void
bench_print_events(int from, int to, char *probe)
{
  for (int k = from; k < to && k < IOQ_TRACE_N; k++) {
    struct ioq_trace_ev *ev = &bench_evs[k];

    if (ev->kind == IOQ_EV_DISPATCH)
      printk("IO-BENCH: probe=%s ev=D block=%d n=%d reason=%d fallback=%d "
             "head_before=%d dir_before=%d\n",
             probe, (int)ev->blockno, (int)ev->nblocks, (int)ev->reason,
             (int)ev->fallback, (int)ev->head_before, (int)ev->dir_before);
    else if (ev->kind == IOQ_EV_BOUNDARY)
      printk("IO-BENCH: probe=%s ev=B boundary=%d dir_before=%d dir_after=%d "
             "head=%d epoch=%d\n",
             probe, (int)ev->boundary, (int)ev->dir_before, (int)ev->dir_after,
             (int)ev->head_before, (int)ev->epoch);
    else if (ev->kind == IOQ_EV_SWITCH)
      printk("IO-BENCH: probe=%s ev=S old=%d new=%d epoch=%d\n", probe,
             (int)ev->old_policy, (int)ev->policy, (int)ev->epoch);
  }
}

// SCAN: head=1000, chiều UP. Hàng đợi 3 command: [1200], [1400..1401], [900].
// Kỳ vọng (host tự tính): D 1200 -> D 1400 n=2 -> B (UP->DOWN, biên 1999)
// -> D 900. Không có READ giả tới biên.
static int
bench_probe_scan(void)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_handle h[4];
  int failures = 0;
  int n0, n1, ncmd, nq;

  if (bench_wait_drain() != 0)
    return 1;
  if (io_set_policy(IO_POLICY_SCAN) != 0) {
    printk("IO-BENCH: FAIL probe scan policy\n");
    return 1;
  }
  ioq_test_set_merge(IOQ_MERGE_MAX_BLOCKS);
  if (bench_wait_drain() != 0)
    return 1;

  // Dispatch singleton 1000 để chốt logical_head=1000, chiều UP.
  int rc = bench_submit(1000, &h[0]);
  if (rc == 0)
    rc = bench_finish_handle(h[0]);
  if (rc != 0) {
    printk("IO-BENCH: probe=scan FAIL head setup\n");
    return 1;
  }
  if (bench_wait_drain() != 0)
    return 1;
  acquire(lk);
  n0 = io_queue_trace_snapshot_locked(bench_evs, IOQ_TRACE_N);
  release(lk);

  ioq_test_hold_dispatch(1);
  memset(h, 0, sizeof(h));
  // [1200] rồi [1400,1401] (gộp append) rồi [900]: 4 child, 3 command.
  failures += bench_submit(1200, &h[0]);
  failures += bench_submit(1400, &h[1]);
  failures += bench_submit(1401, &h[2]);
  failures += bench_submit(900, &h[3]);

  acquire(lk);
  ncmd = io_queue_ncmd_locked();
  nq = io_queue_count_locked();
  release(lk);
  printk("IO-BENCH: probe=scan queue ncmd=%d queued=%d\n", ncmd, nq);
  if (ncmd != 3 || nq != 4)
    failures++;

  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  for (int i = 0; i < 4; i++)
    failures += bench_finish_handle(h[i]);
  if (bench_wait_drain() != 0)
    failures++;

  acquire(lk);
  n1 = io_queue_trace_snapshot_locked(bench_evs, IOQ_TRACE_N);
  release(lk);
  bench_print_events(n0, n1, "scan");
  printk("IO-BENCH: probe=scan %s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}

// DEADLINE: command A=[1400,1401] enqueue lúc t_a; chờ đủ ngưỡng expiry (50 tick
// = 5 s) trong khi dispatch bị giữ; switch DEADLINE->FCFS->DEADLINE (tuổi KHÔNG
// reset, epoch tăng); command B=[1500,1501] enqueue sau. Kỳ vọng: A dispatch
// trước với reason=EXPIRED, B sau với reason=POSITION; tuổi A lúc dispatch >= 50.
static int
bench_probe_deadline(void)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_handle h[4];
  uint t_a, age_a;
  int failures = 0;
  int n0, n1, ncmd, nq;
  int epoch = -1;

  if (bench_wait_drain() != 0)
    return 1;
  if (io_set_policy(IO_POLICY_DEADLINE) != 0) {
    printk("IO-BENCH: FAIL probe deadline policy\n");
    return 1;
  }
  ioq_test_set_merge(IOQ_MERGE_MAX_BLOCKS);
  if (bench_wait_drain() != 0)
    return 1;
  acquire(lk);
  n0 = io_queue_trace_snapshot_locked(bench_evs, IOQ_TRACE_N);
  release(lk);

  ioq_test_hold_dispatch(1);
  memset(h, 0, sizeof(h));
  failures += bench_submit(1400, &h[0]);
  failures += bench_submit(1401, &h[1]);
  t_a = bench_read_ticks();

  uint64 start = r_time();
  while ((int)(bench_read_ticks() - t_a) < IOQ_DL_READ_EXPIRE + 2) {
    if (r_time() - start > 20 * IO_BENCH_TIME_HZ) {
      printk("IO-BENCH: FAIL probe deadline age timeout\n");
      ioq_test_hold_dispatch(0);
      return 1;
    }
    yield();
  }
  age_a = bench_read_ticks() - t_a;

  if (io_set_policy(IO_POLICY_FCFS) != 0 || io_set_policy(IO_POLICY_DEADLINE) != 0) {
    printk("IO-BENCH: FAIL probe deadline switch\n");
    failures++;
  }
  acquire(lk);
  struct ioq_policy_state ps;
  io_queue_get_policy_state_locked(&ps);
  epoch = (int)ps.epoch;
  release(lk);

  failures += bench_submit(1500, &h[2]);
  failures += bench_submit(1501, &h[3]);

  acquire(lk);
  ncmd = io_queue_ncmd_locked();
  nq = io_queue_count_locked();
  for (int k = 0; k < ncmd; k++) {
    struct ioq_cmd_view v;
    if (io_queue_cmd_view_locked(k, &v) == 0)
      printk("IO-BENCH: probe=deadline q k=%d start=%d n=%d\n", k, (int)v.start,
             (int)v.nblocks);
  }
  release(lk);
  printk("IO-BENCH: probe=deadline queue ncmd=%d queued=%d age_a_ticks=%d epoch=%d\n",
         ncmd, nq, (int)age_a, epoch);
  if (ncmd != 2 || nq != 4)
    failures++;

  ioq_test_hold_dispatch(0);
  ioq_test_kick_dispatch();
  for (int i = 0; i < 4; i++)
    failures += bench_finish_handle(h[i]);
  if (bench_wait_drain() != 0)
    failures++;

  acquire(lk);
  n1 = io_queue_trace_snapshot_locked(bench_evs, IOQ_TRACE_N);
  release(lk);
  bench_print_events(n0, n1, "deadline");
  if (age_a < IOQ_DL_READ_EXPIRE) {
    printk("IO-BENCH: FAIL probe deadline age=%d < %d\n", (int)age_a,
           IOQ_DL_READ_EXPIRE);
    failures++;
  }
  printk("IO-BENCH: probe=deadline %s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}

static int
bench_probes(void)
{
  int failures = 0;

  failures += bench_probe_scan();
  failures += bench_probe_deadline();
  printk("IO-BENCH: probes %s failures=%d\n", failures == 0 ? "PASS" : "FAIL",
         failures);
  return failures;
}

// ---------------------------------------------------------------------------
// Entry point: gọi từ init qua syscall test-only SYS_io_selftest.
// ---------------------------------------------------------------------------
int
io_bench_selftest(int op, int arg)
{
  if (op >= IO_BENCH_OP_WORKER_BASE)
    return bench_run_worker(op - IO_BENCH_OP_WORKER_BASE);
  if (op == IO_BENCH_OP_PROBES)
    return bench_probes();
  if (op == IO_BENCH_OP_SETUP)
    return bench_setup();
  if (op == IO_BENCH_OP_BEGIN)
    return bench_begin(arg);
  if (op == IO_BENCH_OP_FINISH)
    return bench_finish(arg);
  if (op == IO_BENCH_OP_SUMMARY)
    return bench_summary();
  return 1;
}

#endif // IO_BENCH_SELFTEST
