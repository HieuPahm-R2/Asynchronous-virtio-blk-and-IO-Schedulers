//
// user/iodemo.c
// Live step-by-step Asynchronous I/O demonstration for ET4290 defense.
//
// Shows:
//   1. Non-blocking multi-request submission (aio_submit_batch x16)
//   2. Mid-flight kernel state (free_req=0, queued/inflight/max_inflight)
//   3. Pool exhaustion backpressure (17th submit -> AIO_EAGAIN) & aio_cancel
//   4. CPU-I/O overlap: doing CPU work while polling via aio_poll()
//   5. Data verification (superblock FSMAGIC + FNV-1a), aio_release, and
//      stale-handle protection (AIO_ENOENT after release)
//   6. Zero resource leak check (free_pages, free_inodes, free_req, free_desc)
//
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fs.h"
#include "kernel/io_user.h"
#include "user/user.h"

#define DEMO_BATCH 16
#define RDTIME_MHZ 10ULL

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

int
main(int argc, char *argv[])
{
  (void)argc;
  (void)argv;

  struct io_user_stats s0, s1, s2;
  struct aio_handle h[DEMO_BATCH];
  struct aio_handle extra;
  uint blks[DEMO_BATCH];
  int poll_init[DEMO_BATCH];
  int state_done[DEMO_BATCH];
  uchar buf[BSIZE];

  // Scattered blocks starting at block 1 (superblock) to exercise multi-outstanding
  // scheduling and avoid coalescing all 16 into 4 commands.
  blks[0] = 1;
  for (int i = 1; i < DEMO_BATCH; i++) {
    blks[i] = (uint)(100 + i * 25);
    state_done[i] = 0;
  }
  state_done[0] = 0;

  io_set_policy(IO_POL_FCFS);
  io_set_merge(1);
  if (io_stats(&s0) < 0) {
    printf("iodemo: io_stats failed\n");
    exit(1);
  }

  printf("=== ET4290 Live Asynchronous I/O Trace ===\n");
  printf("[0] Before submit: free_req=%d free_desc=%d free_pages=%d free_inodes=%d\n",
         s0.free_req, s0.free_desc, s0.free_pages, s0.free_inodes);

  // 1. Submit 16 async READs in one non-blocking call.
  uint64 t0 = s0.rdtime_now;
  int nsub = aio_submit_batch(1, blks, DEMO_BATCH, h);
  if (nsub != DEMO_BATCH) {
    printf("iodemo: aio_submit_batch failed (%d)\n", nsub);
    exit(1);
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
        exit(1);
      }
      canceled_reaped = 1;
      printf("    h[%d] blk=%u (id=%d,gen=%u) -> status=%d (AIO_ECANCELED)\n",
             i, blks[i], h[i].id, h[i].gen, rc);
    } else {
      if (rc != 0) {
        printf("iodemo: aio_wait failed on h[%d]: %d\n", i, rc);
        exit(1);
      }
      uint sum = fnv1a(buf, BSIZE);
      if (i == 0) {
        struct superblock *sb = (struct superblock *)buf;
        if (sb->magic != FSMAGIC) {
          printf("iodemo: bad superblock magic 0x%x\n", sb->magic);
          exit(1);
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
      exit(1);
    }
  }
  printf("    Verified %d data blocks + %d canceled slot; all %d handles released.\n",
         verified, canceled_reaped, DEMO_BATCH);

  // 5. Stale handle protection check (calling aio_poll on already-released handle).
  int stale_rc = aio_poll(h[0].id, h[0].gen);
  printf("[5] Stale handle check: aio_poll(released h[0] id=%d gen=%u) -> rc=%d (%s)\n",
         h[0].id, h[0].gen, stale_rc,
         stale_rc == AIO_ENOENT ? "AIO_ENOENT: ABA prevented" : "UNEXPECTED");

  // 6. Final resource leak check.
  io_stats(&s2);
  int ok = (overflow_rc == AIO_EAGAIN &&
            stale_rc == AIO_ENOENT &&
            s2.free_req == 16 &&
            s2.queued == 0 &&
            s2.inflight == 0 &&
            s2.done == 0 &&
            s2.free_desc == 8 &&
            s2.free_pages == s0.free_pages &&
            s2.free_inodes == s0.free_inodes);

  printf("[6] Final stats: free_req=%d queued=%d inflight=%d free_desc=%d free_pages=%d free_inodes=%d\n",
         s2.free_req, s2.queued, s2.inflight, s2.free_desc, s2.free_pages, s2.free_inodes);
  printf("IODEMO: %s\n", ok ? "PASS" : "FAIL");
  exit(ok ? 0 : 1);
}
