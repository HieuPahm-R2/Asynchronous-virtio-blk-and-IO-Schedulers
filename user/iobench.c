//
// user/iobench.c
// User-space benchmark & runtime scheduler comparison demo for ET4290.
//
// Usage:
//   iobench demo                     - compare stock, FCFS, SCAN, DEADLINE (merge 1 & 4)
//   iobench <seq|rand> <fcfs|scan|deadline> <merge 1..4> [blocks_per_worker]
//
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/fs.h"
#include "kernel/io_user.h"
#include "user/user.h"

#define BENCH_WORKERS 4
#define BENCH_OUTSTANDING 4
#define BENCH_BASE_BLOCK 100
#define BENCH_SPAN_BLOCKS 64
#define RDTIME_HZ 10000000ULL // 10 MHz QEMU virt timebase

static uint
lcg_next(uint *state)
{
  *state = (*state) * 1664525u + 1013904223u;
  return *state;
}

static const char *
pol_str(int pol)
{
  if (pol == IO_POL_FCFS)
    return "FCFS";
  if (pol == IO_POL_SCAN)
    return "SCAN";
  if (pol == IO_POL_DEADLINE)
    return "DEADLINE";
  return "UNKNOWN";
}

static int
parse_policy(const char *s)
{
  if (strcmp(s, "fcfs") == 0)
    return IO_POL_FCFS;
  if (strcmp(s, "scan") == 0)
    return IO_POL_SCAN;
  if (strcmp(s, "deadline") == 0)
    return IO_POL_DEADLINE;
  return -1;
}

static void
run_async_point(const char *wname, int is_rand, int pol, int merge_max, int per_worker)
{
  struct io_user_stats s0, s1;
  int pids[BENCH_WORKERS];
  int pipes[BENCH_WORKERS][2];

  if (io_set_policy(pol) < 0) {
    printf("iobench: io_set_policy(%d) failed\n", pol);
    exit(1);
  }
  if (io_set_merge(merge_max) < 0) {
    printf("iobench: io_set_merge(%d) failed\n", merge_max);
    exit(1);
  }

  if (io_stats(&s0) < 0) {
    printf("iobench: io_stats before failed\n");
    exit(1);
  }

  for (int w = 0; w < BENCH_WORKERS; w++) {
    if (pipe(pipes[w]) < 0) {
      printf("iobench: pipe failed\n");
      exit(1);
    }
    int pid = fork();
    if (pid < 0) {
      printf("iobench: fork failed\n");
      exit(1);
    }
    if (pid == 0) {
      close(pipes[w][0]);
      struct aio_handle h[BENCH_OUTSTANDING];
      uint blks[BENCH_OUTSTANDING];
      uchar buf[BSIZE];
      uint seed = 0x26128007u + (uint)(w * 997);
      int done = 0;
      int errs = 0;

      while (done < per_worker) {
        int batch = per_worker - done;
        if (batch > BENCH_OUTSTANDING)
          batch = BENCH_OUTSTANDING;
        for (int i = 0; i < batch; i++) {
          if (is_rand) {
            blks[i] = BENCH_BASE_BLOCK + (lcg_next(&seed) % BENCH_SPAN_BLOCKS);
          } else {
            blks[i] = BENCH_BASE_BLOCK + (uint)(w * 16 + ((done + i) % 16));
          }
        }
        int submitted = aio_submit_batch(1, blks, batch, h);
        if (submitted == AIO_EAGAIN) {
          pause(1);
          continue;
        }
        if (submitted < 0) {
          errs++;
          break;
        }
        for (int i = 0; i < submitted; i++) {
          int rc = aio_wait(h[i].id, h[i].gen, buf, BSIZE);
          if (rc < 0)
            errs++;
          if (aio_release(h[i].id, h[i].gen) < 0)
            errs++;
          done++;
        }
      }
      uint64 res[3] = {0, 0, (uint64)errs};
      write(pipes[w][1], res, sizeof(res));
      close(pipes[w][1]);
      exit(errs ? 1 : 0);
    }
    close(pipes[w][1]);
    pids[w] = pid;
  }

  uint64 total_lat_sum = 0;
  uint64 max_lat = 0;
  int total_errs = 0;
  for (int w = 0; w < BENCH_WORKERS; w++) {
    uint64 res[3] = {0, 0, 0};
    read(pipes[w][0], res, sizeof(res));
    close(pipes[w][0]);
    int st = 0;
    wait(&st);
    total_lat_sum += res[0];
    if (res[1] > max_lat)
      max_lat = res[1];
    total_errs += (int)res[2];
    if (st != 0)
      total_errs++;
  }
  (void)pids;

  if (io_stats(&s1) < 0) {
    printf("iobench: io_stats after failed\n");
    exit(1);
  }

  uint64 elapsed_cycles = s1.rdtime_now - s0.rdtime_now;
  uint64 elapsed_us = elapsed_cycles / (RDTIME_HZ / 1000000ULL);
  if (elapsed_us == 0)
    elapsed_us = 1;
  uint total_blocks = (uint)(BENCH_WORKERS * per_worker);
  // KiB/s = total_blocks * 1000000 / elapsed_us (since 1 block = 1 KiB)
  uint64 kib_s = ((uint64)total_blocks * 1000000ULL) / elapsed_us;
  uint cmds = s1.commands_dispatched - s0.commands_dispatched;
  uint mcmds = s1.merged_commands - s0.merged_commands;
  uint mblks = s1.merged_blocks - s0.merged_blocks;
  uint children = s1.dispatched - s0.dispatched;
  uint red_x10 = 0; // tenths of a percent
  if (children > 0 && children >= cmds)
    red_x10 = ((children - cmds) * 1000u) / children;
  uint64 lat_mean = (elapsed_us * BENCH_WORKERS) / total_blocks;
  (void)total_lat_sum;
  (void)max_lat;

  printf("IOBENCH policy=%s merge=%d workload=%s blocks=%d elapsed_us=%d kib_s=%d "
         "children=%d cmds=%d merged_cmds=%d merged_blks=%d cmd_red_pct=%d.%d "
         "lat_mean_us=%d errors=%d\n",
         pol_str(pol), merge_max, wname, total_blocks, (int)elapsed_us, (int)kib_s,
         children, cmds, mcmds, mblks, red_x10 / 10, red_x10 % 10,
         (int)lat_mean, total_errs);
}

static void
run_stock_point(int nblocks)
{
  struct io_user_stats s0, s1;
  uchar buf[BSIZE];
  int fd = open("README", O_RDONLY);
  if (fd < 0) {
    printf("iobench: cannot open README\n");
    exit(1);
  }
  io_stats(&s0);
  int total_read = 0;
  for (int i = 0; i < nblocks; i++) {
    int n = read(fd, buf, BSIZE);
    if (n <= 0) {
      close(fd);
      fd = open("README", O_RDONLY);
      n = read(fd, buf, BSIZE);
    }
    if (n > 0)
      total_read += n;
  }
  close(fd);
  io_stats(&s1);
  uint64 elapsed_us = (s1.rdtime_now - s0.rdtime_now) / (RDTIME_HZ / 1000000ULL);
  if (elapsed_us == 0)
    elapsed_us = 1;
  uint64 kib_s = ((uint64)(total_read / 1024) * 1000000ULL) / elapsed_us;
  printf("IOBENCH policy=STOCK merge=1 workload=file_read blocks=%d elapsed_us=%d kib_s=%d\n",
         total_read / 1024, (int)elapsed_us, (int)kib_s);
}

int
main(int argc, char *argv[])
{
  if (argc >= 2 && strcmp(argv[1], "demo") == 0) {
    int per_worker = (argc >= 3) ? atoi(argv[2]) : 64;
    printf("=== ET4290 Runtime Scheduler & Merge Comparison Demo ===\n");
    run_stock_point(per_worker * BENCH_WORKERS);
    run_async_point("seq", 0, IO_POL_FCFS, 1, per_worker);
    run_async_point("seq", 0, IO_POL_FCFS, 4, per_worker);
    run_async_point("seq", 0, IO_POL_SCAN, 1, per_worker);
    run_async_point("seq", 0, IO_POL_SCAN, 4, per_worker);
    run_async_point("seq", 0, IO_POL_DEADLINE, 1, per_worker);
    run_async_point("seq", 0, IO_POL_DEADLINE, 4, per_worker);
    run_async_point("rand", 1, IO_POL_FCFS, 1, per_worker);
    run_async_point("rand", 1, IO_POL_FCFS, 4, per_worker);
    run_async_point("rand", 1, IO_POL_SCAN, 4, per_worker);
    run_async_point("rand", 1, IO_POL_DEADLINE, 4, per_worker);
    // Restore default boot state (FCFS, merge off)
    io_set_policy(IO_POL_FCFS);
    io_set_merge(1);
    printf("=== DEMO COMPLETE ===\n");
    exit(0);
  }

  if (argc >= 4) {
    int is_rand = (strcmp(argv[1], "rand") == 0) ? 1 : 0;
    int pol = parse_policy(argv[2]);
    int merge_max = atoi(argv[3]);
    int per_worker = (argc >= 5) ? atoi(argv[4]) : 128;
    if (pol < 0 || merge_max < 1 || merge_max > 4 || per_worker <= 0) {
      printf("usage: iobench <seq|rand> <fcfs|scan|deadline> <1..4> [blocks_per_worker]\n");
      exit(1);
    }
    run_async_point(is_rand ? "rand" : "seq", is_rand, pol, merge_max, per_worker);
    io_set_policy(IO_POL_FCFS);
    io_set_merge(1);
    exit(0);
  }

  printf("usage:\n");
  printf("  iobench demo [blocks_per_worker]\n");
  printf("  iobench <seq|rand> <fcfs|scan|deadline> <merge 1..4> [blocks_per_worker]\n");
  exit(1);
}
