//
// driver for qemu's virtio disk device.
// uses qemu's mmio interface to virtio.
//
// qemu ... -drive file=fs.img,if=none,format=raw,id=x0 -device virtio-blk-device,drive=x0,bus=virtio-mmio-bus.0
//

#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "buf.h"
#include "virtio.h"
#include "io_request.h"

// the address of virtio mmio register r.
#define R(r) ((volatile uint32 *)(VIRTIO0 + (r)))

#ifdef IO_MERGE_READ
#define MERGE_BUFFERS 2
struct merged_read {
  // A nonzero count pins the buffer and its child map until the used head.
  int count;
  struct {
    struct io_request *req;
    uint gen;
    uint offset;
  } child[IO_MERGE_MAX_CHILDREN];
  uchar data[IO_MERGE_MAX_CHILDREN * BSIZE];
};
#endif

static struct disk {
  // a set (not a ring) of DMA descriptors, with which the
  // driver tells the device where to read and write individual
  // disk operations. there are NUM descriptors.
  // most commands consist of a "chain" (a linked list) of a couple of
  // these descriptors.
  struct virtq_desc *desc;

  // a ring in which the driver writes descriptor numbers
  // that the driver would like the device to process.  it only
  // includes the head descriptor of each chain. the ring has
  // NUM elements.
  struct virtq_avail *avail;

  // a ring in which the device writes descriptor numbers that
  // the device has finished processing (just the head of each chain).
  // there are NUM used ring entries.
  struct virtq_used *used;

  // our own book-keeping.
  char free[NUM];  // is a descriptor free?
  uint16 used_idx; // we've looked this far in used[2..NUM].

  // track info about in-flight operations,
  // for use when completion interrupt arrives.
  // indexed by first descriptor index of chain.
  struct {
    struct buf *b;
    struct io_request *req;
    uint gen;
    enum io_head_owner owner;
    uchar status;
#ifdef IO_MERGE_READ
    struct merged_read *merge;
#endif
  } info[NUM];

  // A completed request retains its result until release even if its head is
  // reused. Pool addresses are static; generation validates this old pointer.
  struct {
    struct io_request *req;
    uint gen;
  } last_async[NUM];
  struct io_desc_stats stats;
#ifdef IO_MERGE_READ
  struct merged_read merge[MERGE_BUFFERS];
#endif
#if defined(IO_HW_SELFTEST) || defined(IO_POLICY_STRESS_SELFTEST) || defined(IO_MERGE_SELFTEST)
  int hold_used;
  int reverse_pair;
  uint reversed;
  int override_valid[NUM];
  int override_status[NUM];
#endif

  // disk command headers.
  // one-for-one with descriptors, for convenience.
  struct virtio_blk_req ops[NUM];

  uint merge_limit_blocks; // device capacity clamped to FSSIZE at boot
  struct spinlock vdisk_lock;

} disk;

// Virtio-MMIO v2 exposes le64 capacity (512-byte sectors) as two aligned
// 32-bit reads. Retry if the device changed its configuration mid-read.
static uint
read_merge_limit(void)
{
  uint32 gen, low, high;
  do {
    gen = *R(VIRTIO_MMIO_CONFIG_GENERATION);
    io_fence();
    low = *R(VIRTIO_MMIO_CONFIG);
    high = *R(VIRTIO_MMIO_CONFIG + sizeof(uint32));
    io_fence();
  } while (gen != *R(VIRTIO_MMIO_CONFIG_GENERATION));

  uint64 sectors = ((uint64)high << 32) | low;
  uint64 blocks = sectors / IO_SECTORS_PER_BLOCK;
  return blocks < FSSIZE ? blocks : FSSIZE;
}

// Boot-time capacity limit for the fixed root image (no live resize support).
uint
virtio_disk_merge_limit(void)
{
  return disk.merge_limit_blocks;
}

void
virtio_disk_init(void)
{
  uint32 status = 0;

  initlock(&disk.vdisk_lock, "virtio_disk");

  if (*R(VIRTIO_MMIO_MAGIC_VALUE) != 0x74726976 ||
      *R(VIRTIO_MMIO_VERSION) != 2 || *R(VIRTIO_MMIO_DEVICE_ID) != 2 ||
      *R(VIRTIO_MMIO_VENDOR_ID) != 0x554d4551) {
    panic("could not find virtio disk");
  }

  // reset device
  *R(VIRTIO_MMIO_STATUS) = status;

  // set ACKNOWLEDGE status bit
  status |= VIRTIO_CONFIG_S_ACKNOWLEDGE;
  *R(VIRTIO_MMIO_STATUS) = status;

  // set DRIVER status bit
  status |= VIRTIO_CONFIG_S_DRIVER;
  *R(VIRTIO_MMIO_STATUS) = status;

  // negotiate features
  uint64 features = *R(VIRTIO_MMIO_DEVICE_FEATURES);
  features &= ~(1 << VIRTIO_BLK_F_RO);
  features &= ~(1 << VIRTIO_BLK_F_SCSI);
  features &= ~(1 << VIRTIO_BLK_F_FLUSH);
  features &= ~(1 << VIRTIO_BLK_F_CONFIG_WCE);
  features &= ~(1 << VIRTIO_BLK_F_MQ);
  features &= ~(1 << VIRTIO_F_ANY_LAYOUT);
  features &= ~(1 << VIRTIO_RING_F_EVENT_IDX);
  features &= ~(1 << VIRTIO_RING_F_INDIRECT_DESC);
  *R(VIRTIO_MMIO_DRIVER_FEATURES) = features;

  // tell device that feature negotiation is complete.
  status |= VIRTIO_CONFIG_S_FEATURES_OK;
  *R(VIRTIO_MMIO_STATUS) = status;

  // re-read status to ensure FEATURES_OK is set.
  status = *R(VIRTIO_MMIO_STATUS);
  if (!(status & VIRTIO_CONFIG_S_FEATURES_OK))
    panic("virtio disk FEATURES_OK unset");

  // initialize queue 0.
  *R(VIRTIO_MMIO_QUEUE_SEL) = 0;

  // ensure queue 0 is not in use.
  if (*R(VIRTIO_MMIO_QUEUE_READY))
    panic("virtio disk should not be ready");

  // check maximum queue size.
  uint32 max = *R(VIRTIO_MMIO_QUEUE_NUM_MAX);
  if (max == 0)
    panic("virtio disk has no queue 0");
  if (max < NUM)
    panic("virtio disk max queue too short");

  // allocate and zero queue memory.
  disk.desc = kalloc();
  disk.avail = kalloc();
  disk.used = kalloc();
  if (!disk.desc || !disk.avail || !disk.used)
    panic("virtio disk kalloc");
  memset(disk.desc, 0, PGSIZE);
  memset(disk.avail, 0, PGSIZE);
  memset(disk.used, 0, PGSIZE);

  // set queue size.
  *R(VIRTIO_MMIO_QUEUE_NUM) = NUM;

  // write physical addresses.
  *R(VIRTIO_MMIO_QUEUE_DESC_LOW) = (uint64)disk.desc;
  *R(VIRTIO_MMIO_QUEUE_DESC_HIGH) = (uint64)disk.desc >> 32;
  *R(VIRTIO_MMIO_DRIVER_DESC_LOW) = (uint64)disk.avail;
  *R(VIRTIO_MMIO_DRIVER_DESC_HIGH) = (uint64)disk.avail >> 32;
  *R(VIRTIO_MMIO_DEVICE_DESC_LOW) = (uint64)disk.used;
  *R(VIRTIO_MMIO_DEVICE_DESC_HIGH) = (uint64)disk.used >> 32;

  // queue is ready.
  *R(VIRTIO_MMIO_QUEUE_READY) = 0x1;

  // all NUM descriptors start out unused.
  for (int i = 0; i < NUM; i++)
    disk.free[i] = 1;

  // tell device we're completely ready.
  status |= VIRTIO_CONFIG_S_DRIVER_OK;
  *R(VIRTIO_MMIO_STATUS) = status;

  disk.merge_limit_blocks = read_merge_limit();

  // plic.c and trap.c arrange for interrupts from VIRTIO0_IRQ.
}

// The single lock domain for the async request layer (W2-G01 contract D6).
// This is the lock the stock driver already uses for disk.free[], the rings,
// disk.used_idx, info[head] and b->disk; io_request.c/io_queue.c must use the
// same lock so there is no queue<->driver lock-order inversion.
// Early W2-H01 slice landed with W2-I01 to unblock the pool test.
struct spinlock *
virtio_disk_io_lock(void)
{
  return &disk.vdisk_lock;
}

// find a free descriptor, mark it non-free, return its index.
static int
alloc_desc()
{
  for (int i = 0; i < NUM; i++) {
    if (disk.free[i]) {
      disk.free[i] = 0;
      return i;
    }
  }
  return -1;
}

// mark a descriptor as free.
static void
free_desc(int i)
{
  if (i >= NUM)
    panic("free_desc 1");
  if (disk.free[i])
    panic("free_desc 2");
  disk.desc[i].addr = 0;
  disk.desc[i].len = 0;
  disk.desc[i].flags = 0;
  disk.desc[i].next = 0;
  disk.free[i] = 1;
  wakeup(&disk.free[0]);
}

// free a chain of descriptors.
static void
free_chain(int i)
{
  while (1) {
    int flag = disk.desc[i].flags;
    int nxt = disk.desc[i].next;
    free_desc(i);
    if (flag & VRING_DESC_F_NEXT)
      i = nxt;
    else
      break;
  }
}

// allocate three descriptors (they need not be contiguous).
// disk transfers always use three descriptors.
static int
alloc3_desc(int *idx)
{
  for (int i = 0; i < 3; i++) {
    idx[i] = alloc_desc();
    if (idx[i] < 0) {
      for (int j = 0; j < i; j++)
        free_desc(idx[j]);
      return -1;
    }
  }
  return 0;
}

void
virtio_disk_rw(struct buf *b, int write)
{
  uint64 sector = b->blockno * (BSIZE / 512);

  acquire(&disk.vdisk_lock);

  // the spec's Section 5.2 says that legacy block operations use
  // three descriptors: one for type/reserved/sector, one for the
  // data, one for a 1-byte status result.

  // allocate the three descriptors.
  int idx[3];
  while (1) {
    if (alloc3_desc(idx) == 0) {
      break;
    }
    sleep_prepare(&disk.free[0]);
    release(&disk.vdisk_lock);
    sleep();
    acquire(&disk.vdisk_lock);
  }

  // format the three descriptors.
  // qemu's virtio-blk.c reads them.

  struct virtio_blk_req *buf0 = &disk.ops[idx[0]];

  if (write)
    buf0->type = VIRTIO_BLK_T_OUT; // write the disk
  else
    buf0->type = VIRTIO_BLK_T_IN; // read the disk
  buf0->reserved = 0;
  buf0->sector = sector;

  disk.desc[idx[0]].addr = (uint64)buf0;
  disk.desc[idx[0]].len = sizeof(struct virtio_blk_req);
  disk.desc[idx[0]].flags = VRING_DESC_F_NEXT;
  disk.desc[idx[0]].next = idx[1];

  disk.desc[idx[1]].addr = (uint64)b->data;
  disk.desc[idx[1]].len = BSIZE;
  if (write)
    disk.desc[idx[1]].flags = 0; // device reads b->data
  else
    disk.desc[idx[1]].flags = VRING_DESC_F_WRITE; // device writes b->data
  disk.desc[idx[1]].flags |= VRING_DESC_F_NEXT;
  disk.desc[idx[1]].next = idx[2];

  disk.info[idx[0]].status = 0xff; // device writes 0 on success
  disk.desc[idx[2]].addr = (uint64)&disk.info[idx[0]].status;
  disk.desc[idx[2]].len = 1;
  disk.desc[idx[2]].flags = VRING_DESC_F_WRITE; // device writes the status
  disk.desc[idx[2]].next = 0;

  // record struct buf for virtio_disk_intr().
  b->disk = 1;
  disk.info[idx[0]].b = b;
  disk.info[idx[0]].owner = IO_HEAD_STOCK;

  // tell the device the first index in our chain of descriptors.
  disk.avail->ring[disk.avail->idx % NUM] = idx[0];

  io_fence();

  // tell the device another avail ring entry is available.
  disk.avail->idx += 1; // not % NUM ...

  io_fence();

  *R(VIRTIO_MMIO_QUEUE_NOTIFY) = 0; // value is queue number

  // Wait for virtio_disk_intr() to say request has finished.
  while (b->disk == 1) {
    sleep_prepare(b);
    release(&disk.vdisk_lock);
    sleep();
    acquire(&disk.vdisk_lock);
  }

  disk.info[idx[0]].b = 0;
  disk.info[idx[0]].owner = IO_HEAD_FREE;
  free_chain(idx[0]);

  // Stock chains are reclaimed here, not in IRQ. This can unblock an async
  // request even when no producer makes another submit call (contract D7).
  io_dispatch_locked();

  release(&disk.vdisk_lock);
}

static void
prepare_read_chain(int idx[3], uint blockno, void *data, uint length)
{
  int head = idx[0];
  struct virtio_blk_req *op = &disk.ops[head];
  op->type = VIRTIO_BLK_T_IN;
  op->reserved = 0;
  op->sector = (uint64)blockno * IO_SECTORS_PER_BLOCK;
  disk.desc[head].addr = (uint64)op;
  disk.desc[head].len = sizeof(*op);
  disk.desc[head].flags = VRING_DESC_F_NEXT;
  disk.desc[head].next = idx[1];
  disk.desc[idx[1]].addr = (uint64)data;
  disk.desc[idx[1]].len = length;
  disk.desc[idx[1]].flags = VRING_DESC_F_WRITE | VRING_DESC_F_NEXT;
  disk.desc[idx[1]].next = idx[2];
  disk.info[head].status = 0xff;
  disk.desc[idx[2]].addr = (uint64)&disk.info[head].status;
  disk.desc[idx[2]].len = 1;
  disk.desc[idx[2]].flags = VRING_DESC_F_WRITE;
  disk.desc[idx[2]].next = 0;
}

static void
publish_read(int head)
{
  disk.avail->ring[disk.avail->idx % NUM] = head;
  io_fence();
  disk.avail->idx++;
  io_fence();
  *R(VIRTIO_MMIO_QUEUE_NOTIFY) = 0;
}

// PTO-12: publish exactly one READ without waiting. The same allocator and
// lock are shared with stock; alloc3_desc rolls back a partial reservation.
int
virtio_disk_try_submit_read(struct io_request *req)
{
  int idx[3];

  if (!holding(&disk.vdisk_lock) || req == 0 ||
      req->state != IO_QUEUED || req->op != IO_OP_READ ||
      req->dev != ROOTDEV || req->blockno >= FSSIZE)
    panic("virtio async submit");
  if (alloc3_desc(idx) < 0) {
    disk.stats.eagain_desc++;
    return IO_EAGAIN;
  }
  int head = idx[0];
  if (disk.info[head].owner != IO_HEAD_FREE)
    panic("virtio async owner");

  struct io_request *old = disk.last_async[head].req;
  if (old != 0 && old->gen == disk.last_async[head].gen &&
      (old->state == IO_DONE || old->state == IO_ERROR))
    disk.stats.head_reuse++;

  prepare_read_chain(idx, req->blockno, req->data, BSIZE);

  // Publish the owner and state first: the device may complete immediately.
  disk.info[head].b = 0;
  disk.info[head].req = req;
  disk.info[head].gen = req->gen;
  disk.info[head].owner = IO_HEAD_ASYNC;
  io_started_locked(req, head);
  publish_read(head);
  return 0;
}

#ifdef IO_MERGE_READ
int
virtio_disk_try_submit_merged_read(struct io_request *const *children, int count)
{
  if (!holding(&disk.vdisk_lock))
    panic("virtio merge lock");
  if (children == 0 || count < 2 || count > IO_MERGE_MAX_CHILDREN)
    return IO_EINVAL;

  uint first = FSSIZE;
  for (int i = 0; i < count; i++) {
    struct io_request *req = children[i];
#ifndef IO_ACCEPT_MUTANT_INFLIGHT
    if (req == 0 || req->state != IO_QUEUED || req->op != IO_OP_READ ||
        req->dev != ROOTDEV || req->blockno >= FSSIZE)
      return IO_EINVAL;
#else
    // N3 mutant (IO_ACCEPT_MUTANT_INFLIGHT): the QUEUED-only guard is dropped,
    // so an already-INFLIGHT child can be double-published. The acceptance
    // suite's N3 case must catch this; the mutant never ships.
    if (req == 0 || req->op != IO_OP_READ || req->dev != ROOTDEV ||
        req->blockno >= FSSIZE)
      return IO_EINVAL;
#endif
    if (req->blockno < first)
      first = req->blockno;
  }

  uint seen = 0;
  for (int i = 0; i < count; i++) {
    uint block_offset = children[i]->blockno - first;
    if (block_offset >= (uint)count || (seen & (1U << block_offset)))
      return IO_EINVAL;
    seen |= 1U << block_offset;
  }

  struct merged_read *merge = 0;
  for (int i = 0; i < MERGE_BUFFERS; i++) {
    if (disk.merge[i].count == 0) {
      merge = &disk.merge[i];
      break;
    }
  }
  if (merge == 0)
    return IO_EAGAIN;

  int idx[3];
  if (alloc3_desc(idx) < 0) {
    disk.stats.eagain_desc++;
    return IO_EAGAIN;
  }
  int head = idx[0];
  if (disk.info[head].owner != IO_HEAD_FREE)
    panic("virtio merge owner");

  merge->count = count;
  for (int i = 0; i < count; i++) {
    struct io_request *req = children[i];
    merge->child[i].req = req;
    merge->child[i].gen = req->gen;
    merge->child[i].offset = (req->blockno - first) * BSIZE;
    io_started_locked(req, head);
  }

  prepare_read_chain(idx, first, merge->data, count * BSIZE);
  disk.info[head].merge = merge;
  disk.info[head].owner = IO_HEAD_ASYNC_MERGED;
  publish_read(head);
  return 0;
}

static void
complete_merged_read(uint head, int status)
{
  struct merged_read *merge = disk.info[head].merge;
  int count;

  if (merge == 0 || merge->count < 2 || merge->count > IO_MERGE_MAX_CHILDREN)
    panic("virtio merge completion");
  count = merge->count;
#ifdef IO_ACCEPT_MUTANT_EARLY_FREE
  // N2 mutant: free the descriptor chain twice (the explicit extra free_chain
  // at the end of this function). free_desc() panics on the second free, so the
  // acceptance suite reports the mutant as detected; it never ships.
  merge->count = 0;
#endif
  for (int i = 0; i < count; i++) {
    struct io_request *req = merge->child[i].req;
    if (req == 0 || req->gen != merge->child[i].gen ||
        req->state != IO_INFLIGHT || req->head != (int)head)
      panic("virtio merge mapping");
#ifdef IO_ACCEPT_MUTANT_NO_FANOUT
    // N1 mutant: only the first child ever becomes terminal; the trailing
    // children stay INFLIGHT, so the acceptance suite must time out/fail.
    if (i > 0)
      continue;
#endif

    if (status == 0) {
#ifdef IO_ACCEPT_MUTANT_OFFSET
      // N4 mutant: copy every child from the wrong bounce-buffer slice; the
      // host-side independent oracle must reject the per-child checksums.
      uint off = (merge->child[i].offset + BSIZE) % (3 * BSIZE);
      memmove(req->data, merge->data + off, BSIZE);
#else
      memmove(req->data, merge->data + merge->child[i].offset, BSIZE);
#endif
    }
    // W6-I01: clear the shared head before the terminal transition; the
    // completion callback may auto-free the slot for an ORPHAN child.
    req->head = IO_NIL;
    io_async_completed_locked(req, status);
  }
  disk.stats.completed_async++;
  disk.stats.merged_reaped++;
  if (status != 0)
    disk.stats.fanout_errors += (uint)count;
  disk.info[head].merge = 0;
  disk.info[head].owner = IO_HEAD_FREE;
  free_chain(head);
#ifdef IO_ACCEPT_MUTANT_EARLY_FREE
  free_chain(head); // N2: second free -> panic("free_desc 2")
#endif
  merge->count = 0;
}
#endif

// PTO-13: never infer a request from completion order. Only the owner of this
// exact used head can reclaim its chain. The pool/result lifetime is separate.
static void
reap_head_locked(uint head)
{
  if (head >= NUM || disk.free[head])
    panic("virtio used head");
  int status = disk.info[head].status;
  if (disk.info[head].owner == IO_HEAD_STOCK) {
    struct buf *b = disk.info[head].b;
    if (status != 0)
      panic("virtio_disk_intr status"); // preserve stock semantics
    if (b == 0 || b->disk != 1)
      panic("virtio stock completion");
    b->disk = 0;
    disk.stats.completed_stock++;
    wakeup(b);
    return;
  }
#if defined(IO_HW_SELFTEST) || defined(IO_POLICY_STRESS_SELFTEST) || defined(IO_MERGE_SELFTEST)
  if (disk.override_valid[head]) {
    status = disk.override_status[head];
    disk.override_valid[head] = 0;
  }
#endif
#ifdef IO_MERGE_READ
  if (disk.info[head].owner == IO_HEAD_ASYNC_MERGED) {
    complete_merged_read(head, status);
    return;
  }
#endif
  if (disk.info[head].owner == IO_HEAD_ASYNC) {
    struct io_request *req = disk.info[head].req;
    if (req == 0 || req->gen != disk.info[head].gen ||
        req->state != IO_INFLIGHT || req->head != (int)head)
      panic("virtio async mapping");
    disk.last_async[head].req = req;
    disk.last_async[head].gen = req->gen;
    disk.info[head].req = 0;
    disk.info[head].gen = 0;
    disk.info[head].owner = IO_HEAD_FREE;
    req->head = IO_NIL;
    free_chain(head); // hardware already placed this head in the used ring
    disk.stats.completed_async++;
    io_async_completed_locked(req, status); // terminal status before wakeup
  } else {
    panic("virtio completion owner");
  }
}

static void
drain_used_locked(void)
{
  while (disk.used_idx != disk.used->idx) {
    io_fence();
#if defined(IO_HW_SELFTEST) || defined(IO_POLICY_STRESS_SELFTEST) || defined(IO_MERGE_SELFTEST)
    // Test-only: reverse consumption of TWO REAL used entries after DMA. This
    // tests mapping, not a claim that QEMU itself completed out of order.
    if (disk.reverse_pair && (uint16)(disk.used->idx - disk.used_idx) >= 2) {
      uint a = disk.used->ring[disk.used_idx % NUM].id;
      uint b = disk.used->ring[(disk.used_idx + 1) % NUM].id;
      disk.used_idx += 2;
      disk.reverse_pair = 0;
      disk.reversed++;
      reap_head_locked(b);
      reap_head_locked(a);
      continue;
    }
#endif
    uint head = disk.used->ring[disk.used_idx % NUM].id;
    disk.used_idx++;
    reap_head_locked(head);
  }
  io_dispatch_locked();
}

void
virtio_disk_intr()
{
  acquire(&disk.vdisk_lock);

  // the device won't raise another interrupt until we tell it
  // we've seen this interrupt, which the following line does.
  // this may race with the device writing new entries to
  // the "used" ring, in which case we may process the new
  // completion entries in this interrupt, and have nothing to do
  // in the next interrupt, which is harmless.
  *R(VIRTIO_MMIO_INTERRUPT_ACK) = *R(VIRTIO_MMIO_INTERRUPT_STATUS) & 0x3;

  io_fence();
#if defined(IO_HW_SELFTEST) || defined(IO_POLICY_STRESS_SELFTEST) || defined(IO_MERGE_SELFTEST)
  if (!disk.hold_used)
#endif
    drain_used_locked();
  release(&disk.vdisk_lock);
}

// W4-I01: locked form used by io_snapshot_locked() so the unified snapshot sees
// descriptors and request/queue counters under ONE io_lock acquisition. The
// caller must hold io_lock (== &disk.vdisk_lock); this helper does not acquire.
void
virtio_disk_get_stats_locked(struct io_desc_stats *out)
{
  if (out == 0)
    return;
  *out = disk.stats;
  out->free_desc = 0;
  for (int i = 0; i < NUM; i++)
    out->free_desc += disk.free[i] != 0;
}

void
virtio_disk_get_stats(struct io_desc_stats *out)
{
  if (out == 0)
    return;
  acquire(&disk.vdisk_lock);
  virtio_disk_get_stats_locked(out);
  release(&disk.vdisk_lock);
}

#if defined(IO_HW_SELFTEST) || defined(IO_POLICY_STRESS_SELFTEST) || defined(IO_MERGE_SELFTEST)
void
virtio_test_hold_used(int hold)
{
  acquire(&disk.vdisk_lock);
  disk.hold_used = hold;
  // IRQ was acknowledged while held, so explicitly reap real entries that
  // arrived in that interval. No hardware/DMA completion is fabricated.
  if (!hold) {
    io_fence();
    drain_used_locked();
  }
  release(&disk.vdisk_lock);
}

void
virtio_test_unhold_locked(void)
{
  if (!holding(&disk.vdisk_lock))
    panic("test unhold lock");
  disk.hold_used = 0;
  io_fence();
  drain_used_locked();
}

uint
virtio_test_used_count(void)
{
  acquire(&disk.vdisk_lock);
  io_fence();
  uint n = (uint16)(disk.used->idx - disk.used_idx);
  release(&disk.vdisk_lock);
  return n;
}

void
virtio_test_reverse_pair(void)
{
  acquire(&disk.vdisk_lock);
  disk.reverse_pair = 1;
  release(&disk.vdisk_lock);
}

uint
virtio_test_reversed(void)
{
  acquire(&disk.vdisk_lock);
  uint n = disk.reversed;
  release(&disk.vdisk_lock);
  return n;
}

void
virtio_test_status(struct io_handle h, int status)
{
  acquire(&disk.vdisk_lock);
  struct io_request *req = io_lookup_handle_locked(h);
  if (req == 0 || req->state != IO_INFLIGHT || req->head < 0)
    panic("virtio test status");
  disk.override_valid[req->head] = 1;
  disk.override_status[req->head] = status;
  release(&disk.vdisk_lock);
}
#endif

#ifdef IO_MERGE_SELFTEST
void
virtio_merge_test_snapshot_locked(struct io_merge_test_snapshot *out)
{
  if (!holding(&disk.vdisk_lock))
    panic("virtio merge snapshot lock");
  out->published = disk.avail->idx;
  out->reaped = disk.used_idx;
  out->used_head = disk.used->ring[(disk.used_idx + NUM - 1) % NUM].id;
  out->free_bounce = 0;
  for (int i = 0; i < MERGE_BUFFERS; i++)
    out->free_bounce += disk.merge[i].count == 0;
}
#endif
