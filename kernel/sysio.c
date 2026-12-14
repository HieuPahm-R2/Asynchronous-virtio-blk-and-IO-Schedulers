//
// kernel/sysio.c
// User-space syscall interface for ET4290 async virtio-blk & I/O schedulers.
//
#include "types.h"
#include "param.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"
#include "io_request.h"
#include "io_user.h"

// int aio_submit(uint dev, uint blockno, struct aio_handle *out)
uint64
sys_aio_submit(void)
{
  int dev, blockno;
  uint64 uout;
  struct io_handle kh;
  struct aio_handle uh;
  struct proc *p = myproc();
  int rc;

  argint(0, &dev);
  argint(1, &blockno);
  argaddr(2, &uout);
  if (dev < 0 || blockno < 0 || uout == 0)
    return IO_EINVAL;

  rc = aio_read_submit((uint)dev, (uint)blockno, &kh);
  if (rc < 0)
    return rc;

  uh.id = kh.id;
  uh.gen = kh.gen;
  if (copyout(p->pagetable, p->sz, uout, (char *)&uh, sizeof(uh)) < 0) {
    aio_abandon(kh);
    return IO_EINVAL;
  }
  return 0;
}

// int aio_submit_batch(uint dev, uint *blocknos, int count, struct aio_handle *out)
uint64
sys_aio_submit_batch(void)
{
  int dev, count;
  uint64 ublks, uout;
  uint blks[IO_NREQ];
  struct io_handle kh[IO_NREQ];
  struct aio_handle uh[IO_NREQ];
  struct proc *p = myproc();
  int n;

  argint(0, &dev);
  argaddr(1, &ublks);
  argint(2, &count);
  argaddr(3, &uout);
  if (dev < 0 || ublks == 0 || uout == 0 || count < 1 || count > IO_NREQ)
    return IO_EINVAL;

  if (copyin(p->pagetable, p->sz, (char *)blks, ublks, (uint64)count * sizeof(uint)) < 0)
    return IO_EINVAL;

  n = aio_read_submit_batch((uint)dev, blks, count, kh);
  if (n < 0)
    return n;

  for (int i = 0; i < n; i++) {
    uh[i].id = kh[i].id;
    uh[i].gen = kh[i].gen;
  }
  if (copyout(p->pagetable, p->sz, uout, (char *)uh, (uint64)n * sizeof(struct aio_handle)) < 0) {
    for (int i = 0; i < n; i++)
      aio_abandon(kh[i]);
    return IO_EINVAL;
  }
  return n;
}

// int aio_poll(int id, uint gen)
uint64
sys_aio_poll(void)
{
  int id, gen;
  struct io_handle kh;

  argint(0, &id);
  argint(1, &gen);
  kh.id = id;
  kh.gen = (uint)gen;
  return aio_poll(kh);
}

// int aio_wait(int id, uint gen, void *buf, int len)
// Waits for terminal state. On DONE (rc == 0), if buf != 0 copies up to
// min(len, BSIZE) bytes from the kernel staging buffer to user space.
uint64
sys_aio_wait(void)
{
  int id, gen, len;
  uint64 ubuf;
  struct io_handle kh;
  struct proc *p = myproc();
  int rc;

  argint(0, &id);
  argint(1, &gen);
  argaddr(2, &ubuf);
  argint(3, &len);
  if (len < 0 || (ubuf != 0 && len > BSIZE))
    return IO_EINVAL;

  kh.id = id;
  kh.gen = (uint)gen;
  rc = aio_wait(kh);
  if (rc != 0)
    return rc;

  if (ubuf != 0 && len > 0) {
    void *kdata = aio_data(kh);
    if (kdata == 0)
      return IO_ENOENT;
    if (copyout(p->pagetable, p->sz, ubuf, (char *)kdata, (uint64)len) < 0)
      return IO_EINVAL;
  }
  return 0;
}

// int aio_release(int id, uint gen)
uint64
sys_aio_release(void)
{
  int id, gen;
  struct io_handle kh;

  argint(0, &id);
  argint(1, &gen);
  kh.id = id;
  kh.gen = (uint)gen;
  return aio_release(kh);
}

// int aio_cancel(int id, uint gen)
uint64
sys_aio_cancel(void)
{
  int id, gen;
  struct io_handle kh;

  argint(0, &id);
  argint(1, &gen);
  kh.id = id;
  kh.gen = (uint)gen;
  return aio_cancel(kh);
}

// int io_set_policy(int policy)
uint64
sys_io_set_policy(void)
{
  int policy;

  argint(0, &policy);
  return io_set_policy((enum io_policy)policy);
}

// int io_set_merge(int max_blocks)
uint64
sys_io_set_merge(void)
{
  int max_blocks;

  argint(0, &max_blocks);
  return io_set_merge(max_blocks);
}

// int io_stats(struct io_user_stats *out)
uint64
sys_io_stats(void)
{
  uint64 uout;
  struct io_snapshot snap;
  struct io_user_stats u;
  struct proc *p = myproc();

  argaddr(0, &uout);
  if (uout == 0)
    return IO_EINVAL;

  io_get_snapshot(&snap);
  memset(&u, 0, sizeof(u));
  u.rdtime_now = r_time();
  u.ticks_now = snap.ticks_now;
  u.policy = (uint)snap.policy;
  u.epoch = snap.epoch;
  u.policy_switches = snap.policy_switches;
  u.merge_max = snap.merge_max;
  u.submitted = snap.submitted;
  u.completed = snap.completed;
  u.errors = snap.errors;
  u.released = snap.released;
  u.queued = snap.queued;
  u.inflight = snap.inflight;
  u.done = snap.done;
  u.error = snap.error;
  u.free_req = snap.free_req;
  u.max_inflight = snap.max_inflight;
  u.eagain_pool = snap.eagain_pool;
  u.stale_handle = snap.stale_handle;
  u.canceled = snap.canceled;
  u.orphan_reclaimed = snap.orphan_reclaimed;
  u.owner_denied = snap.owner_denied;
  u.eintr = snap.eintr;
  u.enqueued = snap.enqueued;
  u.dispatched = snap.dispatched;
  u.commands_created = snap.commands_created;
  u.commands_dispatched = snap.commands_dispatched;
  u.merged_commands = snap.merged_commands;
  u.merged_blocks = snap.merged_blocks;
  u.merge_fallback = snap.merge_fallback;
  u.boundary_events = snap.boundary_events;
  u.dl_expired = snap.dl_expired;
  u.dl_fifo = snap.dl_fifo;
  u.free_desc = snap.desc.free_desc;
  u.completed_stock = snap.desc.completed_stock;
  u.completed_async = snap.desc.completed_async;
  u.merged_reaped = snap.desc.merged_reaped;
  u.fanout_errors = snap.fanout_errors;
  u.lat_samples = snap.latency.samples;
  u.lat_wait_sum = snap.latency.wait_sum;
  u.lat_wait_max = snap.latency.wait_max;
  u.lat_service_sum = snap.latency.service_sum;
  u.lat_service_max = snap.latency.service_max;
  u.lat_total_sum = snap.latency.total_sum;
  u.lat_total_max = snap.latency.total_max;
  u.free_pages = kfree_pages_count();
  u.free_inodes = free_inodes_count(ROOTDEV);

  if (copyout(p->pagetable, p->sz, uout, (char *)&u, sizeof(u)) < 0)
    return IO_EINVAL;
  return 0;
}
