// PTO-40 x PTO-41 (Lợi, nhánh ghép tuần 6): READ gộp THẬT đi qua scheduler.
// Khác io_merge_test.c của Hoàng (dựng nhóm child sẵn rồi gọi thẳng driver):
// ở đây request đi bằng aio_read_submit() như caller thật, queue tự gộp
// append/prepend, policy chọn command, dispatcher gọi
// virtio_disk_try_submit_merged_read() khi chain rảnh. Ảnh đĩa là bản sao do
// harness chuẩn bị (fixture 32 block cuối, cắt 4 block cuối => capacity 1996).
//
// Kỹ thuật ép hàng đợi: giữ used ring (virtio_test_hold_used), gửi 2 READ đơn
// "chặn" để chiếm 6/8 descriptor, rồi gửi nhóm cần gộp -> mọi try-submit EAGAIN
// nên nhóm nằm trong queue và được gộp. Thả used ring -> IRQ reap 2 READ chặn
// -> dispatcher phát command gộp. Không có completion giả: status là của QEMU.
//
// Kernel kiểm bất biến (panic nếu sai) và IN: command trong queue, thứ tự
// DISPATCH, checksum từng child, số avail/used. Thứ tự và checksum đúng do
// scripts/check-week06-merge-real.py tính độc lập từ spec + fixture.
// Chỉ build với: make IO_MERGE_SCHED_SELFTEST=1 (kéo theo IO_MERGE_SELFTEST).
#ifdef IO_MERGE_SCHED_SELFTEST
#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "fs.h"
#include "io_request.h"

#define FIXTURE (FSSIZE - 32)
#define CAPACITY (FSSIZE - 4) // harness cắt 4 block cuối của bản sao ảnh
#define BLOCK1 (FIXTURE + 0) // READ chặn: phát ngay lúc queue rỗng, không bị gộp
#define BLOCK2 (FIXTURE + 6)
#define MAXG 6

struct msched_case {
  char *name;
  enum io_policy policy;
  int max_blocks;
  uint cap;
  int n;
  uint blocks[MAXG];  // thứ tự submit
  int expect_cmds;    // số command trong queue trước khi thả used ring
  int expect_merged;  // số command có >= 2 child
};

static struct msched_case cases[] = {
  { "fcfs-2block", IO_POLICY_FCFS, 2, CAPACITY, 2, { FIXTURE + 8, FIXTURE + 9 }, 1, 1 },
  { "fcfs-prepend3", IO_POLICY_FCFS, 4, CAPACITY, 3,
    { FIXTURE + 11, FIXTURE + 10, FIXTURE + 12 }, 1, 1 },
  { "fcfs-limit4", IO_POLICY_FCFS, 4, CAPACITY, 5,
    { FIXTURE + 13, FIXTURE + 14, FIXTURE + 15, FIXTURE + 16, FIXTURE + 17 }, 2, 1 },
  { "scan-2block", IO_POLICY_SCAN, 2, CAPACITY, 3, { FIXTURE + 20, FIXTURE + 21, FIXTURE + 4 },
    2, 1 },
  { "deadline-2block", IO_POLICY_DEADLINE, 2, CAPACITY, 3,
    { FIXTURE + 24, FIXTURE + 25, FIXTURE + 2 }, 2, 1 },
  // Biên capacity: 1995 và 1996 KHÔNG được gộp (1996 ngoài thiết bị).
  { "cap-guard", IO_POLICY_FCFS, 4, 0, 3, { FSSIZE - 6, FSSIZE - 5, FSSIZE - 4 }, 2, 1 },
  // A queued out-of-range singleton must also refuse a valid prepend.
  { "cap-guard-reverse", IO_POLICY_FCFS, 4, 0, 2, { CAPACITY, CAPACITY - 1 }, 2, 0 },
  // Cố ý bỏ biên (cap = FSSIZE): lệnh gộp vượt capacity -> QEMU trả lỗi cho cả
  // lệnh -> fan-out ERROR cho cả hai child (kể cả block 1995 vốn đọc được).
  { "device-error-fanout", IO_POLICY_FCFS, 2, FSSIZE, 2, { FSSIZE - 5, FSSIZE - 4 }, 1, 1 },
};
#define NCASES (sizeof(cases) / sizeof(cases[0]))

static struct ioq_trace_ev evs[IOQ_TRACE_N];

static void
expect(int ok, char *what)
{
  if (!ok) {
    printk("IO-MSCHED: FAIL %s\n", what);
    panic("io_merge_sched_selftest");
  }
}

static uchar
fixture_byte(uint block, uint j)
{
  return (uchar)(block * 17 + j * 31 + (j >> 8) * 7);
}

static void
require_used(uint count)
{
  uint since = ticks;
  while (virtio_test_used_count() < count)
    expect(ticks - since < 30, "device did not post used entries");
}

static void
submit(uint block, struct io_handle *h)
{
  int rc = aio_read_submit(ROOTDEV, block, h);
  expect(rc == 0, "aio_read_submit");
}

// Chờ, kiểm byte theo fixture (hoặc EIO), in checksum, release.
static void
finish(char *name, uint block, struct io_handle h)
{
  int rc = aio_wait(h);

  if (rc == 0) {
    uchar *data = aio_data(h);
    uint fnv = 2166136261U;
    expect(data != 0, "DONE child has data");
    for (uint j = 0; j < BSIZE; j++) {
      expect(data[j] == fixture_byte(block, j), "child bytes match fixture");
      fnv = (fnv ^ data[j]) * 16777619U;
    }
    printk("IO-MSCHED: %s child block=%d result=DONE fnv1a=%x\n", name, block, fnv);
  } else {
    expect(rc == IO_EIO && aio_data(h) == 0, "ERROR child has no data");
    printk("IO-MSCHED: %s child block=%d result=EIO\n", name, block);
  }
  expect(aio_release(h) == 0, "release terminal child");
  expect(aio_poll(h) == IO_ENOENT, "stale handle after release");
}

static void
run_case(struct msched_case *c)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_handle hb1, hb2, hg[MAXG];
  struct io_merge_test_snapshot ring0, ring1;
  struct ioq_counters q0, q1;
  struct ioq_cmd_view v;
  int n0, n1;

  // Sonar c:S836: khởi tạo handle trước khi truyền theo giá trị (submit() ghi đè khi thành công).
  memset(&hb1, 0, sizeof(hb1));
  memset(&hb2, 0, sizeof(hb2));
  memset(hg, 0, sizeof(hg));

  expect(io_set_policy(c->policy) == 0, "set policy");
  acquire(lk);
  uint cap = c->cap ? c->cap : virtio_disk_merge_limit();
  expect(io_queue_set_merge_locked(c->max_blocks, cap) == 0, "set merge");
  expect(io_queue_count_locked() == 0, "queue empty before case");
  virtio_merge_test_snapshot_locked(&ring0);
  io_queue_get_counters_locked(&q0);
  n0 = io_queue_trace_snapshot_locked(evs, IOQ_TRACE_N);
  release(lk);

  virtio_test_hold_used(1);
  submit(BLOCK1, &hb1);
  submit(BLOCK2, &hb2);
  for (int i = 0; i < c->n; i++)
    submit(c->blocks[i], &hg[i]);

  // Nhóm phải nằm trong queue, đã gộp đúng số command.
  acquire(lk);
  expect(io_queue_count_locked() == c->n, "group queued behind blockers");
  expect(io_queue_ncmd_locked() == c->expect_cmds, "command count");
  for (int k = 0; io_queue_cmd_view_locked(k, &v) == 0; k++)
    printk("IO-MSCHED: %s Q k=%d start=%d n=%d\n", c->name, k, v.start, v.nblocks);
  release(lk);

  require_used(2); // QEMU đã xong 2 READ chặn; used ring đang bị giữ
  virtio_test_hold_used(0);

  finish(c->name, BLOCK1, hb1);
  finish(c->name, BLOCK2, hb2);
  for (int i = 0; i < c->n; i++)
    finish(c->name, c->blocks[i], hg[i]);

  acquire(lk);
  virtio_merge_test_snapshot_locked(&ring1);
  io_queue_get_counters_locked(&q1);
  n1 = io_queue_trace_snapshot_locked(evs, IOQ_TRACE_N);
  expect(io_queue_set_merge_locked(1, FSSIZE) == 0, "merge off");
  release(lk);

  uint published = (uint16)(ring1.published - ring0.published);
  uint used = (uint16)(ring1.reaped - ring0.reaped);
  uint merged = q1.merged_commands - q0.merged_commands;
  expect(q1.trace_overflow == q0.trace_overflow, "trace room");
  expect(published == (uint)(2 + c->expect_cmds) && used == published,
         "one avail/used entry per command");
  expect(merged == (uint)c->expect_merged, "merged command count");
  expect(q1.dispatched - q0.dispatched == (uint)(2 + c->n), "children dispatched");
  expect(ring1.free_bounce == 2, "bounce free after case");
  for (int k = n0; k < n1; k++)
    if (evs[k].kind == IOQ_EV_DISPATCH)
      printk("IO-MSCHED: %s D pol=%d blk=%d n=%d fb=%d\n", c->name, evs[k].policy,
             evs[k].blockno, evs[k].nblocks, evs[k].fallback);
  printk("IO-MSCHED: %s published=%d used=%d merged=%d PASS\n", c->name, published, used,
         merged);
}

#ifdef IO_MERGE_STRESS_SECONDS
// qemu virt's timebase is 10 MHz. The host also verifies elapsed wall time.
#define QEMU_TIME_HZ 10000000ULL
#define STRESS_CHILDREN 6
static void
stress_read(uint block, struct io_handle h)
{
  expect(aio_wait(h) == 0, "stress DONE");
  uchar *data = aio_data(h);
  expect(data != 0, "stress child data");
  for (uint j = 0; j < BSIZE; j++)
    expect(data[j] == fixture_byte(block, j), "stress child checksum mismatch");
  expect(aio_release(h) == 0, "stress release");
}

static void
stress_batch(uint start, enum io_policy policy)
{
  uint blocks[STRESS_CHILDREN] = {BLOCK1, BLOCK2, start, start + 1, start + 2, start + 3};
  struct io_handle handles[STRESS_CHILDREN];
  struct spinlock *lk = virtio_disk_io_lock();

  memset(handles, 0, sizeof(handles)); // Sonar c:S836

  virtio_test_hold_used(1);
  for (int i = 0; i < STRESS_CHILDREN; i++)
    submit(blocks[i], &handles[i]);
  acquire(lk);
  expect(io_queue_count_locked() == 4 && io_queue_ncmd_locked() == 1,
         "stress has one queued group of four");
  for (int i = 0; i < 2; i++) {
    struct io_request *r = io_lookup_handle_locked(handles[i]);
    expect(r && r->state == IO_INFLIGHT, "stress switch with inflight");
  }
  expect(io_queue_set_policy_locked(policy) == 0, "stress switch with load");
  release(lk);
  require_used(2);
  virtio_test_hold_used(0);
  for (int i = 0; i < STRESS_CHILDREN; i++)
    stress_read(blocks[i], handles[i]);
}

static void
stress_sched(uint cap)
{
  struct spinlock *lk = virtio_disk_io_lock();
  struct io_snapshot before, after;
  struct io_merge_test_snapshot ring;
  uint batches = 0;
  uint policy_batches[IO_NPOLICY] = {0};

  acquire(lk);
  expect(io_queue_set_merge_locked(4, cap) == 0, "enable stress merge");
  io_snapshot_locked(&before);
  release(lk);

  printk("IO-W7: START requested_s=%d cap=%d\n", IO_MERGE_STRESS_SECONDS, cap);
  uint64 start = r_time();
  uint64 end = start + (IO_MERGE_STRESS_SECONDS + 2) * QEMU_TIME_HZ;
  uint64 next_report = start + 30 * QEMU_TIME_HZ;
  do {
    enum io_policy policy = (batches + 1) % IO_NPOLICY;
    uint block = FIXTURE + 8 + 4 * (batches % 5);
    stress_batch(block, policy);
    policy_batches[policy]++;
    batches++;
    uint64 now = r_time();
    if (now >= next_report) {
      printk("IO-W7: HEARTBEAT elapsed_s=%d batches=%d checksum_ok=%d\n",
             (uint)((now - start) / QEMU_TIME_HZ), batches, batches * STRESS_CHILDREN);
      next_report = now + 30 * QEMU_TIME_HZ;
    }
  } while (r_time() < end);

  acquire(lk);
  io_snapshot_locked(&after);
  virtio_merge_test_snapshot_locked(&ring);
  release(lk);
  uint verified = after.completed - before.completed;
  uint errors = after.errors - before.errors;
  uint released = after.released - before.released;
  uint commands = after.commands_dispatched - before.commands_dispatched;
  uint merged = after.merged_commands - before.merged_commands;
  uint switches = after.policy_switches - before.policy_switches;
  expect(verified == batches * STRESS_CHILDREN && released == verified &&
         after.submitted - before.submitted == verified && errors == 0 &&
         commands == batches * 3 && merged == batches && switches == batches,
         "stress command and child accounting");
  expect(after.free_req == IO_NREQ && after.desc.free_desc == 8 && ring.free_bounce == 2 &&
         after.queued == 0 && after.inflight == 0 && after.done == 0 && after.error == 0,
         "stress drain");
  for (int i = 0; i < IO_NPOLICY; i++)
    expect(policy_batches[i] > 0, "all three policies served merged work");

  printk("IO-W7: DONE batches=%d verified=%d commands=%d merged=%d switches=%d\n",
         batches, verified, commands, merged, switches);
  printk("IO-W7: POLICIES fcfs=%d scan=%d deadline=%d\n",
         policy_batches[IO_POLICY_FCFS], policy_batches[IO_POLICY_SCAN],
         policy_batches[IO_POLICY_DEADLINE]);
  printk("IO-W7: DRAIN errors=%d released=%d free_req=%d free_desc=%d free_bounce=%d\n",
         errors, released, after.free_req, after.desc.free_desc, ring.free_bounce);
  printk("IO-W7: PASS\n");
}
#endif

int
io_merge_sched_selftest(void)
{
  uint cap = virtio_disk_merge_limit();
  expect(cap == CAPACITY, "capacity from virtio config matches trimmed fixture");
  struct spinlock *lk = virtio_disk_io_lock();
  acquire(lk);
  expect(ioq_test_merge_limit_locked() == cap, "queue initialized with device capacity");
  release(lk);
  printk("IO-CAPACITY: block_limit=%d last_valid=%d first_outside=%d\n", cap, cap - 1, cap);
  for (int i = 0; i < NCASES; i++)
    run_case(&cases[i]);
  expect(io_set_policy(IO_POLICY_FCFS) == 0, "restore FCFS");

  struct io_stats st;
  struct io_desc_stats desc;
  struct io_merge_test_snapshot ring;
  acquire(lk);
  io_get_stats_locked(&st);
  virtio_disk_get_stats_locked(&desc);
  virtio_merge_test_snapshot_locked(&ring);
  int qn = io_queue_count_locked();
  release(lk);
  expect(st.free_req == IO_NREQ && desc.free_desc == 8 && ring.free_bounce == 2 && qn == 0 &&
         st.queued == 0 && st.inflight == 0 && st.done == 0 && st.error == 0 &&
         st.released == st.submitted, "all resources recovered");
  printk("IO-MSCHED: drain done=%d error=%d released=%d free_req=%d free_desc=%d "
         "free_bounce=%d\n", st.completed, st.errors, st.released, st.free_req,
         desc.free_desc, ring.free_bounce);
  printk("IO-MSCHED: PASS\n");
#ifdef IO_MERGE_STRESS_SECONDS
  stress_sched(cap);
#endif
  return 0;
}
#endif
