//
// user/iodemo.c
// Live step-by-step Asynchronous I/O demonstration for ET4290 defense.
//
// Usage:
//   iodemo                                   - run with current policy & merge_max
//   iodemo [fcfs|scan|deadline] [1..4 | merge <1..4>] [seq|scatter]
//
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fs.h"
#include "kernel/io_user.h"
#include "user/user.h"

#define DEMO_BATCH 16
#define RDTIME_MHZ 10ULL

enum demo_pattern {
  PAT_AUTO = 0,
  PAT_SCATTER = 1,
  PAT_SEQ = 2,
};

struct demo_opts {
  int policy; // -1 = keep active kernel policy
  int merge;  // -1 = keep active kernel merge_max
  enum demo_pattern pat;
};

static char
to_lower(char c)
{
  if (c >= 'A' && c <= 'Z')
    return c - 'A' + 'a';
  return c;
}

static int
streq_nocase(const char *a, const char *b)
{
  while (*a && *b) {
    if (to_lower(*a) != to_lower(*b))
      return 0;
    a++;
    b++;
  }
  return *a == 0 && *b == 0;
}

static int
starts_with_nocase(const char *s, const char *prefix)
{
  while (*prefix) {
    if (*s == 0 || to_lower(*s) != to_lower(*prefix))
      return 0;
    s++;
    prefix++;
  }
  return 1;
}

static int
parse_int_range(const char *s, int lo, int hi, int *out)
{
  int val = 0;

  if (s == 0 || *s == 0)
    return 0;
  for (const char *p = s; *p; p++) {
    if (*p < '0' || *p > '9')
      return 0;
    val = val * 10 + (*p - '0');
    if (val > hi)
      return 0;
  }
  if (val < lo || val > hi)
    return 0;
  *out = val;
  return 1;
}

static const char *
policy_name(uint p)
{
  if (p == IO_POL_FCFS)
    return "FCFS";
  if (p == IO_POL_SCAN)
    return "SCAN";
  if (p == IO_POL_DEADLINE)
    return "DEADLINE";
  return "UNKNOWN";
}

static const char *
pattern_name(enum demo_pattern pat)
{
  return (pat == PAT_SEQ) ? "seq" : "scatter";
}

static int
parse_policy(const char *s)
{
  if (streq_nocase(s, "fcfs"))
    return IO_POL_FCFS;
  if (streq_nocase(s, "scan"))
    return IO_POL_SCAN;
  if (streq_nocase(s, "deadline"))
    return IO_POL_DEADLINE;
  return -1;
}

static void
print_usage(void)
{
  printf("usage: iodemo [fcfs|scan|deadline] [1..4 | merge <1..4>] [seq|scatter]\n");
}

static void
parse_args(int argc, char *argv[], struct demo_opts *opts)
{
  opts->policy = -1;
  opts->merge = -1;
  opts->pat = PAT_AUTO;

  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    int val = 0;

    if (streq_nocase(arg, "-h") || streq_nocase(arg, "--help") ||
        streq_nocase(arg, "help")) {
      print_usage();
      exit(0);
    }
    if ((val = parse_policy(arg)) >= 0) {
      if (opts->policy != -1) {
        print_usage();
        exit(1);
      }
      opts->policy = val;
      continue;
    }
    if (streq_nocase(arg, "seq") || streq_nocase(arg, "contig")) {
      if (opts->pat != PAT_AUTO) {
        print_usage();
        exit(1);
      }
      opts->pat = PAT_SEQ;
      continue;
    }
    if (streq_nocase(arg, "scatter")) {
      if (opts->pat != PAT_AUTO) {
        print_usage();
        exit(1);
      }
      opts->pat = PAT_SCATTER;
      continue;
    }
    if (streq_nocase(arg, "merge")) {
      if (opts->merge != -1 || i + 1 >= argc ||
          !parse_int_range(argv[++i], 1, 4, &val)) {
        print_usage();
        exit(1);
      }
      opts->merge = val;
      continue;
    }
    if (starts_with_nocase(arg, "merge=") &&
        parse_int_range(arg + 6, 1, 4, &val)) {
      if (opts->merge != -1) {
        print_usage();
        exit(1);
      }
      opts->merge = val;
      continue;
    }
    if (parse_int_range(arg, 1, 4, &val)) {
      if (opts->merge != -1) {
        print_usage();
        exit(1);
      }
      opts->merge = val;
      continue;
    }
    print_usage();
    exit(1);
  }
}

static void
fill_blocks(uint *blks, int *state_done, enum demo_pattern pat)
{
  // Keep block 1 (superblock) at slot 0 so step [4] always verifies FSMAGIC.
  // Scatter spaces blocks by 25 to avoid merging; seq uses contiguous 100..114
  // so merge_max=2..4 coalesces them into multi-block DMA commands.
  blks[0] = 1;
  state_done[0] = 0;
  for (int i = 1; i < DEMO_BATCH; i++) {
    if (pat == PAT_SEQ)
      blks[i] = (uint)(100 + (i - 1));
    else
      blks[i] = (uint)(100 + i * 25);
    state_done[i] = 0;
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

// Simulated CPU computation done by the process while disk DMA runs in background.
static uint
cpu_work_chunk(uint acc, int iters)
{
  for (int i = 0; i < iters; i++) {
    acc = acc * 1664525u + 1013904223u;
    acc ^= (acc >> 13);
  }
  return acc;
}

static int
restore_config(const struct demo_opts *opts, const struct io_user_stats *s_init)
{
  int restored = 0;

  if (opts->policy >= 0 && (uint)opts->policy != s_init->policy) {
    if (io_set_policy((int)s_init->policy) < 0)
      return -1;
    restored = 1;
  }
  if (opts->merge >= 1 && (uint)opts->merge != s_init->merge_max) {
    if (io_set_merge((int)s_init->merge_max) < 0)
      return -1;
    restored = 1;
  }
  return restored;
}

static void
fail_exit(const struct demo_opts *opts, const struct io_user_stats *s_init)
{
  restore_config(opts, s_init);
  exit(1);
}

int
main(int argc, char *argv[])
{
  struct demo_opts opts;
  struct io_user_stats s_init, s0, s1, s2;
  struct aio_handle h[DEMO_BATCH];
  struct aio_handle extra;
  uint blks[DEMO_BATCH];
  int poll_init[DEMO_BATCH];
  int state_done[DEMO_BATCH];
  uchar buf[BSIZE];

  parse_args(argc, argv, &opts);

  if (io_stats(&s_init) < 0) {
    printf("iodemo: io_stats failed\n");
    exit(1);
  }

  if (opts.policy >= 0 && io_set_policy(opts.policy) < 0) {
    printf("iodemo: io_set_policy(%d) failed\n", opts.policy);
    exit(1);
  }
  if (opts.merge >= 1 && io_set_merge(opts.merge) < 0) {
    printf("iodemo: io_set_merge(%d) failed\n", opts.merge);
    fail_exit(&opts, &s_init);
  }

  if (io_stats(&s0) < 0) {
    printf("iodemo: io_stats failed\n");
    fail_exit(&opts, &s_init);
  }

  enum demo_pattern pat = opts.pat;
  if (pat == PAT_AUTO)
    pat = (s0.merge_max >= 2) ? PAT_SEQ : PAT_SCATTER;
  fill_blocks(blks, state_done, pat);

  printf("=== ET4290 Live Asynchronous I/O Trace ===\n");
  printf("[0] Config: policy=%s merge_max=%u pattern=%s (epoch=%u switches=%u)\n",
         policy_name(s0.policy), s0.merge_max, pattern_name(pat),
         s0.epoch, s0.policy_switches);
  printf("    Before submit: free_req=%d free_desc=%d free_pages=%d free_inodes=%d\n",
         s0.free_req, s0.free_desc, s0.free_pages, s0.free_inodes);

  // 1. Submit 16 async READs in one non-blocking call.
  uint64 t0 = s0.rdtime_now;
  int nsub = aio_submit_batch(1, blks, DEMO_BATCH, h);
  if (nsub != DEMO_BATCH) {
    printf("iodemo: aio_submit_batch failed (%d)\n", nsub);
    fail_exit(&opts, &s_init);
  }

  // Capture immediate mid-flight stats, overflow EAGAIN, cancel, and poll states
  // BEFORE printing (UART print takes many cycles and would let QEMU finish DMA).
  io_stats(&s1);
  uint64 submit_us = (s1.rdtime_now - t0) / RDTIME_MHZ;
  int overflow_rc = aio_submit(1, 1, &extra);
  int cancel_rc = aio_cancel(h[DEMO_BATCH - 1].id, h[DEMO_BATCH - 1].gen);
  int pending_at_submit = 0;
  for (int i = 0; i < DEMO_BATCH; i++) {
    if (i == DEMO_BATCH - 1 && cancel_rc == 0) {
      poll_init[i] = AIO_ECANCELED;
      continue;
    }
    poll_init[i] = aio_poll(h[i].id, h[i].gen);
    if (poll_init[i] == 0)
      pending_at_submit++;
  }

  printf("[1] Non-blocking submit_batch(%d): returned=%d handles in %lu us (did NOT block for disk!)\n",
         DEMO_BATCH, nsub, submit_us);
  printf("    Mid-flight kernel stats: free_req=%d queued=%d inflight=%d done=%d free_desc=%d max_inflight=%d\n",
         s1.free_req, s1.queued, s1.inflight, s1.done, s1.free_desc, s1.max_inflight);
  printf("    Immediate aio_poll(): pending=%d/%d, ready=%d/%d\n",
         pending_at_submit, DEMO_BATCH, DEMO_BATCH - pending_at_submit, DEMO_BATCH);

  // 2. Show pool exhaustion (AIO_EAGAIN) and aio_cancel().
  printf("[2] Pool backpressure & cancel:\n");
  printf("    17th aio_submit() while 16 slots busy -> rc=%d (%s)\n",
         overflow_rc, overflow_rc == AIO_EAGAIN ? "AIO_EAGAIN: non-blocking pool full" : "UNEXPECTED");
  if (cancel_rc == 0) {
    printf("    aio_cancel(h[15] id=%d gen=%u) -> rc=0 (canceled while QUEUED!)\n",
           h[DEMO_BATCH - 1].id, h[DEMO_BATCH - 1].gen);
  } else {
    printf("    aio_cancel(h[15] id=%d gen=%u) -> rc=%d (AIO_EBUSY: already INFLIGHT/DONE)\n",
           h[DEMO_BATCH - 1].id, h[DEMO_BATCH - 1].gen, cancel_rc);
  }

  // 3. CPU-I/O overlap: do CPU computation while polling async completions.
  printf("[3] CPU-I/O overlap loop (CPU computes while virtio-blk completes async READs):\n");
  uint cpu_acc = 0x26128u;
  uint cpu_iters = 0;
  int pass = 0;
  int completed_cnt = 0;
  while (completed_cnt < DEMO_BATCH) {
    pass++;
    cpu_acc = cpu_work_chunk(cpu_acc, 4000);
    cpu_iters += 4000;
    int prev = completed_cnt;
    completed_cnt = 0;
    for (int i = 0; i < DEMO_BATCH; i++) {
      if (state_done[i]) {
        completed_cnt++;
        continue;
      }
      int p = aio_poll(h[i].id, h[i].gen);
      if (p == 1 || p < 0) {
        state_done[i] = 1;
        completed_cnt++;
      }
    }
    if (pass == 1 || completed_cnt != prev || completed_cnt == DEMO_BATCH) {
      printf("    pass=%d cpu_iters=%u ready=%d/%d pending=%d\n",
             pass, cpu_iters, completed_cnt, DEMO_BATCH, DEMO_BATCH - completed_cnt);
    }
  }
  printf("    CPU overlap digest=0x%x after %u iterations\n", cpu_acc, cpu_iters);

  // 4. Reap buffers with aio_wait(), verify superblock & checksums, release handles.
  printf("[4] Reap results (aio_wait), verify integrity & release handles:\n");
  int verified = 0;
  int canceled_reaped = 0;
  for (int i = 0; i < DEMO_BATCH; i++) {
    memset(buf, 0, sizeof(buf));
    int rc = aio_wait(h[i].id, h[i].gen, buf, BSIZE);
    if (i == DEMO_BATCH - 1 && cancel_rc == 0) {
      if (rc != AIO_ECANCELED) {
        printf("iodemo: expected AIO_ECANCELED on h[15], got %d\n", rc);
        fail_exit(&opts, &s_init);
      }
      canceled_reaped = 1;
      printf("    h[%d] blk=%u (id=%d,gen=%u) -> status=%d (AIO_ECANCELED)\n",
             i, blks[i], h[i].id, h[i].gen, rc);
    } else {
      if (rc != 0) {
        printf("iodemo: aio_wait failed on h[%d]: %d\n", i, rc);
        fail_exit(&opts, &s_init);
      }
      uint sum = fnv1a(buf, BSIZE);
      if (i == 0) {
        struct superblock *sb = (struct superblock *)buf;
        if (sb->magic != FSMAGIC) {
          printf("iodemo: bad superblock magic 0x%x\n", sb->magic);
          fail_exit(&opts, &s_init);
        }
        printf("    h[0] blk=1 (id=%d,gen=%u) -> status=0 FSMAGIC=0x%x fnv1a=0x%x\n",
               h[0].id, h[0].gen, sb->magic, sum);
      } else if (i == 1 || i == DEMO_BATCH - 2) {
        printf("    h[%d] blk=%u (id=%d,gen=%u) -> status=0 fnv1a=0x%x\n",
               i, blks[i], h[i].id, h[i].gen, sum);
      }
      verified++;
    }
    if (aio_release(h[i].id, h[i].gen) != 0) {
      printf("iodemo: aio_release failed on h[%d]\n", i);
      fail_exit(&opts, &s_init);
    }
  }
  printf("    Verified %d data blocks + %d canceled slot; all %d handles released.\n",
         verified, canceled_reaped, DEMO_BATCH);

  // 5. Stale handle protection check (calling aio_poll on already-released handle).
  int stale_rc = aio_poll(h[0].id, h[0].gen);
  printf("[5] Stale handle check: aio_poll(released h[0] id=%d gen=%u) -> rc=%d (%s)\n",
         h[0].id, h[0].gen, stale_rc,
         stale_rc == AIO_ENOENT ? "AIO_ENOENT: ABA prevented" : "UNEXPECTED");

  // 6. Final resource leak check & scheduler/merge summary.
  io_stats(&s2);
  uint d_cmds = s2.commands_dispatched - s0.commands_dispatched;
  uint d_mcmds = s2.merged_commands - s0.merged_commands;
  uint d_mblks = s2.merged_blocks - s0.merged_blocks;
  uint d_reaped = s2.merged_reaped - s0.merged_reaped;
  uint d_fallback = s2.merge_fallback - s0.merge_fallback;
  uint d_boundary = s2.boundary_events - s0.boundary_events;
  uint d_dl_exp = s2.dl_expired - s0.dl_expired;
  uint d_dl_fifo = s2.dl_fifo - s0.dl_fifo;

  int ok = (overflow_rc == AIO_EAGAIN &&
            stale_rc == AIO_ENOENT &&
            s2.free_req == 16 &&
            s2.queued == 0 &&
            s2.inflight == 0 &&
            s2.done == 0 &&
            s2.error == 0 &&
            s2.free_desc == 8 &&
            s2.free_pages == s0.free_pages &&
            s2.free_inodes == s0.free_inodes);

  printf("[6] Sched/Merge delta: cmds=%u merged_cmds=%u merged_blks=%u merged_reaped=%u fallback=%u\n",
         d_cmds, d_mcmds, d_mblks, d_reaped, d_fallback);
  printf("    Policy events delta: boundary=%u dl_expired=%u dl_fifo=%u\n",
         d_boundary, d_dl_exp, d_dl_fifo);
  printf("    Final stats: free_req=%d queued=%d inflight=%d free_desc=%d free_pages=%d free_inodes=%d\n",
         s2.free_req, s2.queued, s2.inflight, s2.free_desc, s2.free_pages, s2.free_inodes);

  int restored = restore_config(&opts, &s_init);
  if (restored < 0)
    ok = 0;
  else if (restored > 0)
    printf("    Restored previous config: policy=%s merge_max=%u\n",
           policy_name(s_init.policy), s_init.merge_max);

  printf("IODEMO: %s\n", ok ? "PASS" : "FAIL");
  exit(ok ? 0 : 1);
}
