//
// user/projecttests.c
// Comprehensive one-command user-space test suite for ET4290 (Project 26128):
// Asynchronous virtio-blk and I/O schedulers (FCFS, SCAN, DEADLINE, Merge).
//
// Prints PASS/FAIL per case (28 cases), covering:
//   - Functional tests for all 8 new syscalls
//   - Invalid arguments & error codes
//   - Ownership, lifecycle (cancel, exit cleanup, orphan reclaim, M8 kill/EINTR)
//   - Multi-outstanding concurrency & runtime policy switch under load (10+ iters)
//   - Request merging ON vs OFF & command reduction
//   - Resource-leak checks (free pages, free inodes, request slots, descriptors)
//
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fs.h"
#include "kernel/io_user.h"
#include "user/user.h"

static int n_pass = 0;
static int n_fail = 0;

static void
report(const char *name, int ok)
{
  if (ok) {
    printf("PROJECTTEST %s: PASS\n", name);
    n_pass++;
  } else {
    printf("PROJECTTEST %s: FAIL\n", name);
    n_fail++;
  }
}

static uint
fnv1a(const uchar *buf, int len)
{
  uint h = 2166136261u;
  for (int i = 0; i < len; i++) {
    h ^= buf[i];
    h *= 16777619u;
  }
  return h;
}

static int
read_block_sync(uint blockno, uchar *buf)
{
  struct aio_handle h;
  if (aio_submit(1, blockno, &h) != 0)
    return -1;
  if (aio_wait(h.id, h.gen, buf, BSIZE) != 0) {
    aio_release(h.id, h.gen);
    return -1;
  }
  if (aio_release(h.id, h.gen) != 0)
    return -1;
  return 0;
}

// Wait until subsystem drains to idle (used after async child exit/kill).
static int
wait_drain(void)
{
  struct io_user_stats st;
  for (int i = 0; i < 200; i++) {
    if (io_stats(&st) == 0 && st.queued == 0 && st.inflight == 0 &&
        st.done == 0 && st.error == 0 && st.free_req == 16 && st.free_desc == 8)
      return 1;
    pause(1);
  }
  return 0;
}

// T01: Basic submit + wait + release on superblock (block 1), check FSMAGIC.
static int
t01_basic_superblock(void)
{
  struct aio_handle h;
  uchar buf[BSIZE];
  memset(buf, 0, sizeof(buf));
  if (aio_submit(1, 1, &h) != 0)
    return 0;
  if (aio_wait(h.id, h.gen, buf, BSIZE) != 0)
    return 0;
  struct superblock *sb = (struct superblock *)buf;
  int ok = (sb->magic == FSMAGIC && sb->size > 0 && sb->ninodes > 0);
  if (aio_release(h.id, h.gen) != 0)
    return 0;
  return ok;
}

// T02: aio_poll returns 0 or 1 while live, and 1 after aio_wait.
static int
t02_poll_lifecycle(void)
{
  struct aio_handle h;
  if (aio_submit(1, 2, &h) != 0)
    return 0;
  int p0 = aio_poll(h.id, h.gen);
  if (p0 != 0 && p0 != 1)
    return 0;
  if (aio_wait(h.id, h.gen, 0, 0) != 0)
    return 0;
  int p1 = aio_poll(h.id, h.gen);
  if (aio_release(h.id, h.gen) != 0)
    return 0;
  return p1 == 1;
}

// T03: aio_wait with NULL buffer (buf == 0, len == 0) succeeds.
static int
t03_wait_null_buf(void)
{
  struct aio_handle h;
  if (aio_submit(1, 3, &h) != 0)
    return 0;
  int rc = aio_wait(h.id, h.gen, 0, 0);
  int r2 = aio_release(h.id, h.gen);
  return (rc == 0 && r2 == 0);
}

// T04: aio_wait partial copyout (len = 64) matches first 64 bytes of full read.
static int
t04_wait_partial_copy(void)
{
  uchar full[BSIZE], part[64];
  if (read_block_sync(1, full) != 0)
    return 0;
  struct aio_handle h;
  memset(part, 0xaa, sizeof(part));
  if (aio_submit(1, 1, &h) != 0)
    return 0;
  if (aio_wait(h.id, h.gen, part, 64) != 0)
    return 0;
  if (aio_release(h.id, h.gen) != 0)
    return 0;
  return memcmp(full, part, 64) == 0;
}

// T05: Invalid device arguments.
static int
t05_invalid_dev(void)
{
  struct aio_handle h;
  int r1 = aio_submit(99, 1, &h);
  int r2 = aio_submit(0, 1, &h);
  int r3 = aio_submit((uint)-1, 1, &h);
  return (r1 == AIO_ENODEV && r2 == AIO_ENODEV && r3 == AIO_EINVAL);
}

// T06: Invalid blockno arguments.
static int
t06_invalid_blockno(void)
{
  struct aio_handle h;
  int r1 = aio_submit(1, 2000, &h);
  int r2 = aio_submit(1, 999999, &h);
  int r3 = aio_submit(1, (uint)-1, &h);
  return (r1 == AIO_ERANGE && r2 == AIO_ERANGE && r3 == AIO_EINVAL);
}

// T07: Invalid user pointer in aio_submit (NULL and unmapped VA), zero slot leak.
static int
t07_invalid_submit_ptr(void)
{
  struct io_user_stats s0, s1;
  io_stats(&s0);
  int r1 = aio_submit(1, 1, 0);
  int r2 = aio_submit(1, 1, (struct aio_handle *)0xffffffff0000ULL);
  if (!wait_drain())
    return 0;
  io_stats(&s1);
  return (r1 == AIO_EINVAL && r2 == AIO_EINVAL && s1.free_req == 16 &&
          s1.free_req == s0.free_req);
}

// T08: Invalid aio_wait arguments (negative len, >BSIZE len, bad user buf VA).
static int
t08_invalid_wait_args(void)
{
  struct aio_handle h;
  uchar buf[BSIZE];
  if (aio_submit(1, 1, &h) != 0)
    return 0;
  int r1 = aio_wait(h.id, h.gen, buf, -1);
  int r2 = aio_wait(h.id, h.gen, buf, BSIZE + 1);
  int r3 = aio_wait(h.id, h.gen, (void *)0xffffffff0000ULL, 64);
  int r4 = aio_wait(h.id, h.gen, buf, BSIZE);
  int r5 = aio_release(h.id, h.gen);
  return (r1 == AIO_EINVAL && r2 == AIO_EINVAL && r3 == AIO_EINVAL &&
          r4 == 0 && r5 == 0);
}

// T09: Stale handle rejected after release across all handle syscalls.
static int
t09_stale_handle(void)
{
  struct aio_handle h;
  if (aio_submit(1, 1, &h) != 0)
    return 0;
  if (aio_wait(h.id, h.gen, 0, 0) != 0)
    return 0;
  if (aio_release(h.id, h.gen) != 0)
    return 0;
  int r1 = aio_poll(h.id, h.gen);
  int r2 = aio_wait(h.id, h.gen, 0, 0);
  int r3 = aio_release(h.id, h.gen);
  int r4 = aio_cancel(h.id, h.gen);
  return (r1 == AIO_ENOENT && r2 == AIO_ENOENT && r3 == AIO_ENOENT &&
          r4 == AIO_ENOENT);
}

// T10: Out-of-range id and mismatched generation rejected with AIO_ENOENT.
static int
t10_bad_handle_id_gen(void)
{
  struct aio_handle h;
  if (aio_submit(1, 1, &h) != 0)
    return 0;
  int r1 = aio_poll(-1, 1);
  int r2 = aio_poll(16, 1);
  int r3 = aio_poll(h.id, h.gen + 100);
  int r4 = aio_release(h.id, h.gen + 100);
  aio_wait(h.id, h.gen, 0, 0);
  aio_release(h.id, h.gen);
  return (r1 == AIO_ENOENT && r2 == AIO_ENOENT && r3 == AIO_ENOENT &&
          r4 == AIO_ENOENT);
}

// T11: Cancel on terminal (DONE) handle returns AIO_EBUSY; slot remains valid until release.
static int
t11_cancel_terminal_ebusy(void)
{
  struct aio_handle h;
  if (aio_submit(1, 4, &h) != 0)
    return 0;
  if (aio_wait(h.id, h.gen, 0, 0) != 0)
    return 0;
  int rc = aio_cancel(h.id, h.gen);
  int rel = aio_release(h.id, h.gen);
  return (rc == AIO_EBUSY && rel == 0);
}

// T12: Pool exhaustion: 16 outstanding succeed, 17th returns AIO_EAGAIN, all 16 complete.
static int
t12_pool_exhaustion(void)
{
  struct aio_handle h[16];
  struct aio_handle extra;
  int ok = 1;
  for (int i = 0; i < 16; i++) {
    if (aio_submit(1, (uint)(10 + i), &h[i]) != 0) {
      ok = 0;
      for (int j = 0; j < i; j++) {
        aio_wait(h[j].id, h[j].gen, 0, 0);
        aio_release(h[j].id, h[j].gen);
      }
      return 0;
    }
  }
  int r17 = aio_submit(1, 30, &extra);
  if (r17 != AIO_EAGAIN)
    ok = 0;
  for (int i = 0; i < 16; i++) {
    if (aio_wait(h[i].id, h[i].gen, 0, 0) != 0)
      ok = 0;
    if (aio_release(h[i].id, h[i].gen) != 0)
      ok = 0;
  }
  return ok && wait_drain();
}

// T13: Cross-process ownership enforcement (AIO_EPERM).
static int
t13_owner_eperm(void)
{
  struct aio_handle h;
  struct io_user_stats s0, s1;
  io_stats(&s0);
  if (aio_submit(1, 5, &h) != 0)
    return 0;
  if (aio_wait(h.id, h.gen, 0, 0) != 0) {
    aio_release(h.id, h.gen);
    return 0;
  }
  int pid = fork();
  if (pid < 0) {
    aio_release(h.id, h.gen);
    return 0;
  }
  if (pid == 0) {
    int c1 = (aio_poll(h.id, h.gen) == AIO_EPERM);
    int c2 = (aio_wait(h.id, h.gen, 0, 0) == AIO_EPERM);
    int c3 = (aio_release(h.id, h.gen) == AIO_EPERM);
    int c4 = (aio_cancel(h.id, h.gen) == AIO_EPERM);
    exit((c1 && c2 && c3 && c4) ? 0 : 1);
  }
  int st = 1;
  wait(&st);
  int rel = aio_release(h.id, h.gen);
  io_stats(&s1);
  return (st == 0 && rel == 0 && s1.owner_denied >= s0.owner_denied + 4);
}

// T14: Process exit with DONE handles auto-reclaims all slots (no leak).
static int
t14_exit_done_reclaim(void)
{
  int pid = fork();
  if (pid < 0)
    return 0;
  if (pid == 0) {
    struct aio_handle h[8];
    for (int i = 0; i < 8; i++) {
      if (aio_submit(1, (uint)(20 + i), &h[i]) != 0)
        exit(1);
    }
    for (int i = 0; i < 8; i++)
      aio_wait(h[i].id, h[i].gen, 0, 0);
    // Intentionally exit without calling aio_release!
    exit(0);
  }
  int st = 1;
  wait(&st);
  return (st == 0 && wait_drain());
}

// T15: Process exit with INFLIGHT/QUEUED handles auto-reclaims via cancel/orphan.
static int
t15_exit_live_orphan_reclaim(void)
{
  int pid = fork();
  if (pid < 0)
    return 0;
  if (pid == 0) {
    struct aio_handle h[12];
    for (int i = 0; i < 12; i++)
      aio_submit(1, (uint)(40 + i), &h[i]);
    // Exit immediately while requests are QUEUED/INFLIGHT!
    exit(0);
  }
  int st = 1;
  wait(&st);
  return (st == 0 && wait_drain());
}

// T16: M8 kill-aware aio_wait: killing a process in aio_wait loop exits cleanly without leaks.
static int
t16_m8_kill_waiter(void)
{
  int pid = fork();
  if (pid < 0)
    return 0;
  if (pid == 0) {
    for (int round = 0; round < 500; round++) {
      struct aio_handle h[4];
      for (int i = 0; i < 4; i++)
        aio_submit(1, (uint)(60 + (round + i) % 32), &h[i]);
      for (int i = 0; i < 4; i++) {
        int rc = aio_wait(h[i].id, h[i].gen, 0, 0);
        if (rc == AIO_EINTR)
          exit(0);
        aio_release(h[i].id, h[i].gen);
      }
    }
    exit(0);
  }
  pause(1);
  kill(pid);
  int st = 0;
  wait(&st);
  return wait_drain();
}

// T17: io_set_policy valid transitions + no-op same policy.
static int
t17_policy_switch_valid(void)
{
  struct io_user_stats s0, s1, s2, s3;
  io_set_policy(IO_POL_FCFS);
  io_stats(&s0);
  // Same policy is no-op
  if (io_set_policy(IO_POL_FCFS) != 0)
    return 0;
  io_stats(&s1);
  if (s1.epoch != s0.epoch || s1.policy != IO_POL_FCFS)
    return 0;
  // Switch to SCAN
  if (io_set_policy(IO_POL_SCAN) != 0)
    return 0;
  io_stats(&s2);
  if (s2.epoch != s1.epoch + 1 || s2.policy != IO_POL_SCAN)
    return 0;
  // Switch to DEADLINE then back to FCFS
  if (io_set_policy(IO_POL_DEADLINE) != 0)
    return 0;
  if (io_set_policy(IO_POL_FCFS) != 0)
    return 0;
  io_stats(&s3);
  return (s3.epoch == s2.epoch + 2 && s3.policy == IO_POL_FCFS);
}

// T18: io_set_policy invalid arguments leave policy and epoch unchanged.
static int
t18_policy_switch_invalid(void)
{
  struct io_user_stats s0, s1;
  io_set_policy(IO_POL_FCFS);
  io_stats(&s0);
  int r1 = io_set_policy(-1);
  int r2 = io_set_policy(3);
  int r3 = io_set_policy(999);
  io_stats(&s1);
  return (r1 == AIO_EINVAL && r2 == AIO_EINVAL && r3 == AIO_EINVAL &&
          s1.policy == s0.policy && s1.epoch == s0.epoch);
}

// T19: io_set_merge valid (1..4) and invalid (0, -1, 5, 99).
static int
t19_merge_config_valid_invalid(void)
{
  struct io_user_stats st;
  if (io_set_merge(4) != 0)
    return 0;
  io_stats(&st);
  if (st.merge_max != 4)
    return 0;
  int r1 = io_set_merge(0);
  int r2 = io_set_merge(-1);
  int r3 = io_set_merge(5);
  int r4 = io_set_merge(99);
  io_stats(&st);
  int ok = (r1 == AIO_EINVAL && r2 == AIO_EINVAL && r3 == AIO_EINVAL &&
            r4 == AIO_EINVAL && st.merge_max == 4);
  io_set_merge(1);
  return ok;
}

// T20: io_stats invalid pointers and accounting invariants.
static int
t20_stats_invariants(void)
{
  int r1 = io_stats(0);
  int r2 = io_stats((struct io_user_stats *)0xffffffff0000ULL);
  struct io_user_stats st;
  if (io_stats(&st) != 0)
    return 0;
  int inv1 = (st.submitted == st.queued + st.inflight + st.completed + st.errors);
  int inv2 = (st.completed + st.errors == st.released + st.done + st.error);
  int inv3 = (st.free_req + st.queued + st.inflight + st.done + st.error == 16);
  return (r1 == AIO_EINVAL && r2 == AIO_EINVAL && inv1 && inv2 && inv3);
}

// T21: Multi-outstanding data integrity (16 blocks simultaneously vs baseline).
static int
t21_multi_outstanding_integrity(void)
{
  uint ref_hash[16];
  uchar buf[BSIZE];
  for (int i = 0; i < 16; i++) {
    if (read_block_sync((uint)(1 + i), buf) != 0)
      return 0;
    ref_hash[i] = fnv1a(buf, BSIZE);
  }
  struct aio_handle h[16];
  for (int i = 0; i < 16; i++) {
    if (aio_submit(1, (uint)(1 + i), &h[i]) != 0)
      return 0;
  }
  int ok = 1;
  for (int i = 0; i < 16; i++) {
    if (aio_wait(h[i].id, h[i].gen, buf, BSIZE) != 0)
      ok = 0;
    if (fnv1a(buf, BSIZE) != ref_hash[i])
      ok = 0;
    if (aio_release(h[i].id, h[i].gen) != 0)
      ok = 0;
  }
  return ok;
}

// T22: Request merging ON (merge=4): contiguous burst produces merged commands + exact data.
static int
t22_merge_on_reduction(void)
{
  uint ref_hash[16];
  uchar buf[BSIZE];
  io_set_policy(IO_POL_FCFS);
  io_set_merge(1);
  for (int i = 0; i < 16; i++) {
    if (read_block_sync((uint)(100 + i), buf) != 0)
      return 0;
    ref_hash[i] = fnv1a(buf, BSIZE);
  }

  io_set_merge(4);
  struct io_user_stats s0, s1;
  io_stats(&s0);
  int ok = 1;
  uint blks[16];
  for (int i = 0; i < 16; i++)
    blks[i] = (uint)(100 + i);
  // Submit 4 batches of 16 contiguous blocks under one io_lock window so
  // the queue merges adjacent blocks into 4-block DMA commands deterministically.
  for (int r = 0; r < 4; r++) {
    struct aio_handle h[16];
    int n = aio_submit_batch(1, blks, 16, h);
    if (n != 16) {
      ok = 0;
      break;
    }
    for (int i = 0; i < n; i++) {
      if (aio_wait(h[i].id, h[i].gen, buf, BSIZE) != 0)
        ok = 0;
      if (fnv1a(buf, BSIZE) != ref_hash[i])
        ok = 0;
      if (aio_release(h[i].id, h[i].gen) != 0)
        ok = 0;
    }
  }
  io_stats(&s1);
  io_set_merge(1);
  uint d_cmds = s1.commands_dispatched - s0.commands_dispatched;
  uint d_children = s1.dispatched - s0.dispatched;
  uint d_merged = s1.merged_commands - s0.merged_commands;
  return (ok && d_children == 64 && d_merged > 0 && d_cmds < d_children);
}

// T23: Request merging OFF (merge=1): zero merged commands, commands == children.
static int
t23_merge_off_invariant(void)
{
  io_set_policy(IO_POL_FCFS);
  io_set_merge(1);
  struct io_user_stats s0, s1;
  io_stats(&s0);
  struct aio_handle h[16];
  for (int i = 0; i < 16; i++) {
    if (aio_submit(1, (uint)(100 + i), &h[i]) != 0)
      return 0;
  }
  for (int i = 0; i < 16; i++) {
    if (aio_wait(h[i].id, h[i].gen, 0, 0) != 0)
      return 0;
    if (aio_release(h[i].id, h[i].gen) != 0)
      return 0;
  }
  io_stats(&s1);
  uint d_cmds = s1.commands_dispatched - s0.commands_dispatched;
  uint d_children = s1.dispatched - s0.dispatched;
  uint d_merged = s1.merged_commands - s0.merged_commands;
  return (d_children == 16 && d_cmds == 16 && d_merged == 0);
}

// T24: SCAN scheduler end-to-end real I/O across disk with integrity check.
static int
t24_scan_real_io(void)
{
  uint blocks[12] = {500, 100, 900, 50, 1500, 200, 1000, 300, 1200, 400, 800, 10};
  uint ref_hash[12];
  uchar buf[BSIZE];
  for (int i = 0; i < 12; i++) {
    if (read_block_sync(blocks[i], buf) != 0)
      return 0;
    ref_hash[i] = fnv1a(buf, BSIZE);
  }
  if (io_set_policy(IO_POL_SCAN) != 0)
    return 0;
  struct aio_handle h[12];
  for (int i = 0; i < 12; i++) {
    if (aio_submit(1, blocks[i], &h[i]) != 0)
      return 0;
  }
  int ok = 1;
  for (int i = 0; i < 12; i++) {
    if (aio_wait(h[i].id, h[i].gen, buf, BSIZE) != 0)
      ok = 0;
    if (fnv1a(buf, BSIZE) != ref_hash[i])
      ok = 0;
    if (aio_release(h[i].id, h[i].gen) != 0)
      ok = 0;
  }
  io_set_policy(IO_POL_FCFS);
  return ok;
}

// T25: DEADLINE scheduler end-to-end real I/O across disk with integrity check.
static int
t25_deadline_real_io(void)
{
  uint blocks[12] = {1500, 10, 1200, 50, 900, 100, 800, 200, 500, 300, 400, 1000};
  uint ref_hash[12];
  uchar buf[BSIZE];
  for (int i = 0; i < 12; i++) {
    if (read_block_sync(blocks[i], buf) != 0)
      return 0;
    ref_hash[i] = fnv1a(buf, BSIZE);
  }
  if (io_set_policy(IO_POL_DEADLINE) != 0)
    return 0;
  struct aio_handle h[12];
  for (int i = 0; i < 12; i++) {
    if (aio_submit(1, blocks[i], &h[i]) != 0)
      return 0;
  }
  int ok = 1;
  for (int i = 0; i < 12; i++) {
    if (aio_wait(h[i].id, h[i].gen, buf, BSIZE) != 0)
      ok = 0;
    if (fnv1a(buf, BSIZE) != ref_hash[i])
      ok = 0;
    if (aio_release(h[i].id, h[i].gen) != 0)
      ok = 0;
  }
  io_set_policy(IO_POL_FCFS);
  return ok;
}

// T26: Concurrency stress: 4 processes x 10 iterations x 4 outstanding reads + integrity.
static int
t26_concurrency_stress_10x(void)
{
  uint ref_hash[16];
  uchar buf[BSIZE];
  for (int i = 0; i < 16; i++) {
    if (read_block_sync((uint)(200 + i), buf) != 0)
      return 0;
    ref_hash[i] = fnv1a(buf, BSIZE);
  }
  io_set_merge(4);
  int pids[4];
  for (int w = 0; w < 4; w++) {
    int pid = fork();
    if (pid < 0)
      return 0;
    if (pid == 0) {
      uchar lbuf[BSIZE];
      for (int iter = 0; iter < 10; iter++) {
        struct aio_handle h[4];
        int sub = 0;
        for (int i = 0; i < 4; i++) {
          uint idx = (uint)((w * 4 + i + iter) % 16);
          int rc = aio_submit(1, 200 + idx, &h[sub]);
          if (rc == AIO_EAGAIN)
            break;
          if (rc < 0)
            exit(1);
          sub++;
        }
        for (int i = 0; i < sub; i++) {
          uint idx = (uint)((w * 4 + i + iter) % 16);
          if (aio_wait(h[i].id, h[i].gen, lbuf, BSIZE) != 0)
            exit(1);
          if (fnv1a(lbuf, BSIZE) != ref_hash[idx])
            exit(1);
          if (aio_release(h[i].id, h[i].gen) != 0)
            exit(1);
        }
      }
      exit(0);
    }
    pids[w] = pid;
  }
  int ok = 1;
  for (int w = 0; w < 4; w++) {
    int st = 1;
    wait(&st);
    if (st != 0)
      ok = 0;
  }
  (void)pids;
  io_set_merge(1);
  return ok && wait_drain();
}

// T27: Runtime policy switch under load: 4 readers + 1 switcher across 12 rounds.
static int
t27_switch_under_load(void)
{
  int spid = fork();
  if (spid < 0)
    return 0;
  if (spid == 0) {
    for (int i = 0; i < 12; i++) {
      io_set_policy(i % 3);
      io_set_merge((i & 1) ? 4 : 1);
      pause(1);
    }
    exit(0);
  }
  int pids[4];
  for (int w = 0; w < 4; w++) {
    int pid = fork();
    if (pid < 0)
      return 0;
    if (pid == 0) {
      for (int iter = 0; iter < 10; iter++) {
        struct aio_handle h[3];
        int sub = 0;
        for (int i = 0; i < 3; i++) {
          int rc = aio_submit(1, (uint)(300 + w * 10 + i), &h[sub]);
          if (rc == AIO_EAGAIN)
            break;
          if (rc < 0)
            exit(1);
          sub++;
        }
        for (int i = 0; i < sub; i++) {
          if (aio_wait(h[i].id, h[i].gen, 0, 0) != 0)
            exit(1);
          if (aio_release(h[i].id, h[i].gen) != 0)
            exit(1);
        }
      }
      exit(0);
    }
    pids[w] = pid;
  }
  int ok = 1;
  for (int i = 0; i < 5; i++) {
    int st = 1;
    wait(&st);
    if (st != 0)
      ok = 0;
  }
  (void)pids;
  io_set_policy(IO_POL_FCFS);
  io_set_merge(1);
  return ok && wait_drain();
}

int
main(int argc, char *argv[])
{
  (void)argc;
  (void)argv;
  struct io_user_stats before, after;

  // Reset to clean defaults and capture baseline resource counts.
  io_set_policy(IO_POL_FCFS);
  io_set_merge(1);
  wait_drain();
  if (io_stats(&before) != 0) {
    printf("PROJECTTEST init: FAIL (io_stats)\n");
    exit(1);
  }
  printf("=== ET4290 projecttests (before: free_pages=%d free_inodes=%d free_req=%d free_desc=%d) ===\n",
         before.free_pages, before.free_inodes, before.free_req, before.free_desc);

  report("T01-basic-superblock", t01_basic_superblock());
  report("T02-poll-lifecycle", t02_poll_lifecycle());
  report("T03-wait-null-buf", t03_wait_null_buf());
  report("T04-wait-partial-copy", t04_wait_partial_copy());
  report("T05-invalid-dev", t05_invalid_dev());
  report("T06-invalid-blockno", t06_invalid_blockno());
  report("T07-invalid-submit-ptr", t07_invalid_submit_ptr());
  report("T08-invalid-wait-args", t08_invalid_wait_args());
  report("T09-stale-handle", t09_stale_handle());
  report("T10-bad-handle-id-gen", t10_bad_handle_id_gen());
  report("T11-cancel-terminal-ebusy", t11_cancel_terminal_ebusy());
  report("T12-pool-exhaustion", t12_pool_exhaustion());
  report("T13-owner-eperm", t13_owner_eperm());
  report("T14-exit-done-reclaim", t14_exit_done_reclaim());
  report("T15-exit-live-orphan-reclaim", t15_exit_live_orphan_reclaim());
  report("T16-m8-kill-waiter", t16_m8_kill_waiter());
  report("T17-policy-switch-valid", t17_policy_switch_valid());
  report("T18-policy-switch-invalid", t18_policy_switch_invalid());
  report("T19-merge-config-valid-invalid", t19_merge_config_valid_invalid());
  report("T20-stats-invariants", t20_stats_invariants());
  report("T21-multi-outstanding-integrity", t21_multi_outstanding_integrity());
  report("T22-merge-on-reduction", t22_merge_on_reduction());
  report("T23-merge-off-invariant", t23_merge_off_invariant());
  report("T24-scan-real-io", t24_scan_real_io());
  report("T25-deadline-real-io", t25_deadline_real_io());
  report("T26-concurrency-stress-10x", t26_concurrency_stress_10x());
  report("T27-switch-under-load", t27_switch_under_load());

  // T28: Resource-leak check (pages, inodes, request slots, virtio descriptors).
  int drained = wait_drain();
  io_stats(&after);
  int no_leaks = (drained &&
                  after.free_pages == before.free_pages &&
                  after.free_inodes == before.free_inodes &&
                  after.free_req == 16 &&
                  after.free_desc == 8 &&
                  after.queued == 0 &&
                  after.inflight == 0);
  printf("=== resource check (after: free_pages=%d free_inodes=%d free_req=%d free_desc=%d) ===\n",
         after.free_pages, after.free_inodes, after.free_req, after.free_desc);
  report("T28-resource-leak-check", no_leaks);

  printf("PROJECTTESTS SUMMARY: %d PASS / %d FAIL\n", n_pass, n_fail);
  exit(n_fail == 0 ? 0 : 1);
}
