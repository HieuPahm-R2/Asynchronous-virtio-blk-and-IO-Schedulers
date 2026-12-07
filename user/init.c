// init: The initial user-level program

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/spinlock.h"
#include "kernel/sleeplock.h"
#include "kernel/fs.h"
#include "kernel/file.h"
#include "user/user.h"
#include "kernel/fcntl.h"

#if !defined(IO_BENCH_SELFTEST) && (defined(IO_SELFTEST) || defined(IO_HW_SELFTEST) || defined(IO_MERGE_SELFTEST))
// Test-only syscall (W2-I02): runs the kernel request-layer poll/wait selftest
// from process context. Production init never calls it.
int io_selftest(void);
#elif defined(IO_STRESS_SELFTEST)
// W3-H02 test-only multi-producer stress entry.
int io_selftest(int);
#define IO_STRESS_NWORKERS 4
static void
run_io_stress_selftest(void)
{
  int rc = io_selftest(-1);
  int fail = (rc != 0);
  int spawned = 0;

  for (int w = 0; w < IO_STRESS_NWORKERS; w++) {
    int cpid = fork();
    if (cpid < 0) {
      printf("IO-STRESS: fork failed for worker %d\n", w);
      fail = 1;
      break;
    }
    if (cpid == 0)
      exit(io_selftest(w));
    spawned++;
  }
#ifdef IO_POLICY_STRESS_SELFTEST
  // Parent is a controller while the four producers are alive, not a fifth
  // producer. The build keeps this entry inaccessible in production.
  if (io_selftest(-3) != 0)
    fail = 1;
#endif
  for (int w = 0; w < spawned; w++) {
    int st = -1;
    int child_pid = wait(&st);
    if (child_pid < 0 || st != 0)
      fail = 1;
  }
  if (io_selftest(-2) != 0)
    fail = 1;
  printf("IO-USER-TEST: %s (rc=%d)\n", fail == 0 ? "PASS" : "FAIL", fail);
}
#elif defined(IO_BENCH_SELFTEST)
// W7-I01 (Hiếu): protocol đo benchmark READ gộp + pilot. Test-only; production
// init never calls it. Mỗi boot chạy IO_BENCH_REPS cửa sổ đo (host đặt 1 để tách
// từng lượt thành một boot độc lập).
#include "kernel/io_bench_test.h"
int io_selftest(int, int);

static void
run_io_bench_selftest(void)
{
  int fail = 0;

#if IO_BENCH_PROBES
  // Chế độ probe độc lập SCAN/DEADLINE (host so với expected viết tay).
  if (io_selftest(IO_BENCH_OP_PROBES, 0) != 0)
    fail = 1;
#else
  int spawned = 0;

  if (io_selftest(IO_BENCH_OP_SETUP, 0) != 0)
    fail = 1;
  for (int rep = 0; rep < IO_BENCH_WARMUP + IO_BENCH_REPS; rep++) {
    if (io_selftest(IO_BENCH_OP_BEGIN, rep) != 0)
      fail = 1;
    spawned = 0;
    for (int w = 0; w < IO_BENCH_READERS; w++) {
      int cpid = fork();
      if (cpid < 0) {
        printf("IO-BENCH: fork failed for worker %d\n", w);
        fail = 1;
        break;
      }
      if (cpid == 0)
        exit(io_selftest(IO_BENCH_OP_WORKER_BASE + w, 0));
      spawned++;
    }
    for (int w = 0; w < spawned; w++) {
      int st = -1;
      int child_pid = wait(&st);
      if (child_pid < 0 || st != 0)
        fail = 1;
    }
    if (io_selftest(IO_BENCH_OP_FINISH, rep) != 0)
      fail = 1;
  }
  if (io_selftest(IO_BENCH_OP_SUMMARY, 0) != 0)
    fail = 1;
#endif // IO_BENCH_PROBES
  printf("IO-USER-TEST: %s (rc=%d)\n", fail == 0 ? "PASS" : "FAIL", fail);
}
#endif

char *argv[] = {"sh", 0};

int
main(void)
{
  int pid, wpid;

  if (open("console", O_RDWR) < 0) {
    mknod("console", CONSOLE, 0);
    open("console", O_RDWR);
  }
  dup(0); // stdout
  dup(0); // stderr

#if !defined(IO_BENCH_SELFTEST) && (defined(IO_SELFTEST) || defined(IO_HW_SELFTEST) || defined(IO_MERGE_SELFTEST))
  {
    int rc = io_selftest();
    printf("IO-USER-TEST: %s (rc=%d)\n", rc == 0 ? "PASS" : "FAIL", rc);
  }
#elif defined(IO_STRESS_SELFTEST)
  run_io_stress_selftest();
#elif defined(IO_BENCH_SELFTEST)
  run_io_bench_selftest();
#endif

  for (;;) {
    printf("init: starting sh\n");
    pid = fork();
    if (pid < 0) {
      printf("init: fork failed\n");
      exit(1);
    }
    if (pid == 0) {
      exec("sh", argv);
      printf("init: exec sh failed\n");
      exit(1);
    }

    for (;;) {
      // this call to wait() returns if the shell exits,
      // or if a parentless process exits.
      wpid = wait((int *)0);
      if (wpid == pid) {
        // the shell exited; restart it.
        break;
      } else if (wpid < 0) {
        printf("init: wait returned an error\n");
        exit(1);
      } else {
        // it was a parentless process; do nothing.
      }
    }
  }
}
