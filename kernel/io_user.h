#ifndef _IO_USER_H_
#define _IO_USER_H_

// Shared user/kernel ABI for ET4290 async virtio-blk & I/O schedulers.

// Scheduler policy constants (match enum io_policy in kernel/io_request.h).
#define IO_POL_FCFS     0
#define IO_POL_SCAN     1
#define IO_POL_DEADLINE 2

// Error codes returned by async I/O syscalls (match kernel/io_request.h).
#define AIO_EINVAL    (-22)
#define AIO_ENODEV    (-19)
#define AIO_ERANGE    (-34)
#define AIO_ENOENT    (-2)
#define AIO_EAGAIN    (-11)
#define AIO_EIO       (-5)
#define AIO_EBUSY     (-16)
#define AIO_EPERM     (-1)
#define AIO_ECANCELED (-125)
#define AIO_EINTR     (-4)

struct aio_handle {
  int id;
  uint gen;
};

struct io_user_stats {
  uint64 rdtime_now; // 10 MHz QEMU virt cycle counter
  uint ticks_now;    // xv6 timer ticks
  uint policy;       // 0=FCFS, 1=SCAN, 2=DEADLINE
  uint epoch;        // policy switch epoch
  uint policy_switches;
  uint merge_max; // current merge cap (1=off, 2..4=on)
  uint submitted;
  uint completed;
  uint errors;
  uint released;
  uint queued;
  uint inflight;
  uint done;
  uint error;
  uint free_req;
  uint max_inflight;
  uint eagain_pool;
  uint stale_handle;
  uint canceled;
  uint orphan_reclaimed;
  uint owner_denied;
  uint eintr;
  uint enqueued;
  uint dispatched;
  uint commands_created;
  uint commands_dispatched;
  uint merged_commands;
  uint merged_blocks;
  uint merge_fallback;
  uint boundary_events;
  uint dl_expired;
  uint dl_fifo;
  uint free_desc;
  uint completed_stock;
  uint completed_async;
  uint merged_reaped;
  uint fanout_errors;
  uint lat_samples;
  uint lat_wait_sum;
  uint lat_wait_max;
  uint lat_service_sum;
  uint lat_service_max;
  uint lat_total_sum;
  uint lat_total_max;
  uint free_pages;  // kfree_pages_count() for leak checks
  uint free_inodes; // free_inodes_count(ROOTDEV) for leak checks
};

#endif // _IO_USER_H_
