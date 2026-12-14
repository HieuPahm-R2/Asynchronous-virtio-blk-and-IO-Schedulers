//
// user/iosched.c
// Runtime I/O scheduler & merge control CLI for ET4290.
//
// Usage:
//   iosched                  - print current scheduler, merge, and I/O stats
//   iosched fcfs|scan|deadline - switch scheduler policy at runtime
//   iosched merge <1..4>     - set merge max blocks (1=off, 2..4=on)
//
#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/io_user.h"
#include "user/user.h"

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

static void
print_stats(void)
{
  struct io_user_stats st;
  if (io_stats(&st) < 0) {
    printf("iosched: io_stats failed\n");
    exit(1);
  }
  printf("policy=%s epoch=%d switches=%d merge_max=%d\n",
         policy_name(st.policy), st.epoch, st.policy_switches, st.merge_max);
  printf("requests: submitted=%d completed=%d errors=%d released=%d\n",
         st.submitted, st.completed, st.errors, st.released);
  printf("slots:    free_req=%d queued=%d inflight=%d done=%d error=%d max_inflight=%d\n",
         st.free_req, st.queued, st.inflight, st.done, st.error, st.max_inflight);
  printf("commands: dispatched=%d merged_cmds=%d merged_blocks=%d fallback=%d\n",
         st.commands_dispatched, st.merged_commands, st.merged_blocks, st.merge_fallback);
  printf("driver:   free_desc=%d completed_stock=%d completed_async=%d merged_reaped=%d\n",
         st.free_desc, st.completed_stock, st.completed_async, st.merged_reaped);
  printf("lifecycle: canceled=%d orphan=%d owner_denied=%d eintr=%d\n",
         st.canceled, st.orphan_reclaimed, st.owner_denied, st.eintr);
  printf("resources: free_pages=%d free_inodes=%d\n",
         st.free_pages, st.free_inodes);
}

int
main(int argc, char *argv[])
{
  if (argc == 1) {
    print_stats();
    exit(0);
  }

  if (strcmp(argv[1], "fcfs") == 0) {
    int rc = io_set_policy(IO_POL_FCFS);
    if (rc < 0) {
      printf("iosched: set fcfs failed (%d)\n", rc);
      exit(1);
    }
    printf("iosched: switched to FCFS\n");
    print_stats();
    exit(0);
  }
  if (strcmp(argv[1], "scan") == 0) {
    int rc = io_set_policy(IO_POL_SCAN);
    if (rc < 0) {
      printf("iosched: set scan failed (%d)\n", rc);
      exit(1);
    }
    printf("iosched: switched to SCAN\n");
    print_stats();
    exit(0);
  }
  if (strcmp(argv[1], "deadline") == 0) {
    int rc = io_set_policy(IO_POL_DEADLINE);
    if (rc < 0) {
      printf("iosched: set deadline failed (%d)\n", rc);
      exit(1);
    }
    printf("iosched: switched to DEADLINE\n");
    print_stats();
    exit(0);
  }
  if (strcmp(argv[1], "merge") == 0 && argc == 3) {
    int m = atoi(argv[2]);
    int rc = io_set_merge(m);
    if (rc < 0) {
      printf("iosched: set merge %d failed (%d)\n", m, rc);
      exit(1);
    }
    printf("iosched: merge_max set to %d\n", m);
    print_stats();
    exit(0);
  }

  printf("usage: iosched [fcfs|scan|deadline|merge <1..4>]\n");
  exit(1);
}
