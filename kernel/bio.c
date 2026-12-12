// Buffer cache.
//
// The buffer cache is a linked list of buf structures holding
// cached copies of disk block contents.  Caching disk blocks
// in memory reduces the number of disk reads and also provides
// a synchronization point for disk blocks used by multiple processes.
//
// Interface:
// * To get a buffer for a particular disk block, call bread.
// * After changing buffer data, call bwrite to write it to disk.
// * When done with the buffer, call brelse.
// * Do not use the buffer after calling brelse.
// * Only one process at a time can use a buffer,
//     so do not keep them longer than necessary.


#include "types.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "riscv.h"
#include "defs.h"
#include "fs.h"
#include "buf.h"
#include "file.h"
#include "proc.h"

// AI-Lab: implementation switch.  0 = stock global LRU (baseline),
// 1 = SIEVE, 2 = S3-FIFO.  Select with -DBCACHE_POLICY=N on the make
// command line so every variant builds from identical sources.
#ifndef BCACHE_POLICY
#define BCACHE_POLICY 0
#endif

// AI-Lab: S3-FIFO queue split.  Small queue = BCACHE_SMALL_PCT% of NBUF.
#ifndef BCACHE_SMALL_PCT
#define BCACHE_SMALL_PCT 10
#endif

// AI-Lab: S3-FIFO ghost queue capacity (entries, not 1KB buffers).
#ifndef GHOST_CAP
#define GHOST_CAP (4*NBUF)
#endif

// AI-Lab: hash buckets to shorten the bget() membership scan.  Buckets
// index into the same buffer array; the intrusive list remains the
// authoritative LRU/FIFO order.  0 disables (single linear scan).
#ifndef BCACHE_NBUCKET
#define BCACHE_NBUCKET 13
#endif

#define Q_FREE  0
#define Q_SMALL 1
#define Q_MAIN  2

// AI-Lab: statistics reported by bcachestats().
struct bcache_stats {
  uint64 hits;
  uint64 misses;
  uint64 disk_reads;
  uint64 disk_writes;
  uint64 lock_tas;
};

static struct bcache_stats bstats;

// AI-Lab: bucket lists for the membership scan.  Each bucket is a
// singly linked list threaded through buf->hnext, independent of the
// eviction-order list (prev/next).  Guarded by bcache.lock.
struct bhdr {
  struct buf *head;
};

static struct bhdr bhash[BCACHE_NBUCKET];

// AI-Lab: ghost queue for S3-FIFO (block identities, not data).
struct ghostent {
  uint dev;
  uint blockno;
  int valid;
};

struct {
  struct spinlock lock;
  struct buf buf[NBUF];

  // Eviction-order list.  For LRU: sorted most-to-least recent.
  // For SIEVE: single FIFO (head.next is oldest).  For S3-FIFO:
  // Small segment first, then Main segment.
  struct buf head;

  struct ghostent ghost[GHOST_CAP];
  int ghost_head;
  int ghost_count;

} bcache;

// ---------------------------------------------------------------
// List and hash helpers
// ---------------------------------------------------------------

static inline uint
bhashidx(uint dev, uint blockno)
{
  return ((blockno * 31) ^ (dev * 131)) % BCACHE_NBUCKET;
}

static void
bhash_insert(struct buf *b)
{
  struct bhdr *h = &bhash[bhashidx(b->dev, b->blockno)];
  b->hnext = h->head;
  h->head = b;
}

// AI-Lab: currently unused by the LRU path but kept for policy variants.
static void __attribute__((unused))
bhash_remove(struct buf *b)
{
  struct bhdr *h = &bhash[bhashidx(b->dev, b->blockno)];
  struct buf **pp = &h->head;
  while(*pp && *pp != b)
    pp = &(*pp)->hnext;
  if(*pp)
    *pp = b->hnext;
  b->hnext = 0;
}

static struct buf*
bhash_lookup(uint dev, uint blockno)
{
  for(struct buf *b = bhash[bhashidx(dev, blockno)].head; b; b = b->hnext)
    if(b->dev == dev && b->blockno == blockno)
      return b;
  return 0;
}

// Detach b from the eviction-order list.
static void
list_remove(struct buf *b)
{
  b->prev->next = b->next;
  b->next->prev = b->prev;
}

// Append b at the tail (oldest end for FIFO policies).
static void __attribute__((unused))
list_push_tail(struct buf *b)
{
  b->next = &bcache.head;
  b->prev = bcache.head.prev;
  bcache.head.prev->next = b;
  bcache.head.prev = b;
}

// Prepend b at the head (most-recent end for LRU).
static void __attribute__((unused))
list_push_head(struct buf *b)
{
  b->next = bcache.head.next;
  b->prev = &bcache.head;
  bcache.head.next->prev = b;
  bcache.head.next = b;
}

static int __attribute__((unused))
list_empty(void)
{
  return bcache.head.next == &bcache.head;
}

// ---------------------------------------------------------------
// S3-FIFO ghosts
// ---------------------------------------------------------------
#if BCACHE_POLICY == 2
static int
ghost_lookup(uint dev, uint blockno)
{
  for(int i = 0; i < GHOST_CAP; i++)
    if(bcache.ghost[i].valid && bcache.ghost[i].dev == dev &&
       bcache.ghost[i].blockno == blockno)
      return i;
  return -1;
}

static void
ghost_remove(int i)
{
  if(i >= 0)
    bcache.ghost[i].valid = 0;
}

static void
ghost_insert(uint dev, uint blockno)
{
  int i = bcache.ghost_head;
  bcache.ghost[i].dev = dev;
  bcache.ghost[i].blockno = blockno;
  bcache.ghost[i].valid = 1;
  bcache.ghost_head = (i + 1) % GHOST_CAP;
  if(bcache.ghost_count < GHOST_CAP)
    bcache.ghost_count++;
}
#endif

void
binit(void)
{
  struct buf *b;

  initlock(&bcache.lock, "bcache");

  memset(&bstats, 0, sizeof(bstats));
  memset(bcache.ghost, 0, sizeof(bcache.ghost));
  memset(bhash, 0, sizeof(bhash));
  bcache.ghost_head = 0;
  bcache.ghost_count = 0;

  // Create linked list of buffers
  bcache.head.prev = &bcache.head;
  bcache.head.next = &bcache.head;
  for(b = bcache.buf; b < bcache.buf+NBUF; b++){
    b->next = bcache.head.next;
    b->prev = &bcache.head;
    b->freq = 0;
    b->visited = 0;
    b->qtype = Q_FREE;
    b->hnext = 0;
    initsleeplock(&b->lock, "buffer");
    bcache.head.next->prev = b;
    bcache.head.next = b;
  }
}

// ---------------------------------------------------------------
// Policy-specific allocation of a buffer for (dev, blockno).
// Called with bcache.lock held; returns a buffer with refcnt == 1
// that has NOT yet been added to any hash bucket, or 0 on failure.
// Every path must preserve: total live buffers == NBUF.
// ---------------------------------------------------------------

#if BCACHE_POLICY == 1
// SIEVE: single FIFO queue and a hand that sweeps from oldest to newest.
// Visited buffers are cleared and skipped once; unvisited evictables are
// recycled.
static struct buf *sieve_hand;

static struct buf*
sieve_alloc(uint dev, uint blockno)
{
  struct buf *b, *victim = 0;

  if(sieve_hand == 0 || sieve_hand == &bcache.head)
    sieve_hand = bcache.head.next;   // oldest end

  for(int scanned = 0; scanned < 2 * NBUF; scanned++){
    if(sieve_hand == &bcache.head)
      sieve_hand = bcache.head.next;
    b = sieve_hand;
    if(b->refcnt > 0){
      sieve_hand = b->next;
      continue;
    }
    if(b->visited){
      b->visited = 0;
      sieve_hand = b->next;
      continue;
    }
    victim = b;
    sieve_hand = b->next;
    break;
  }

  if(victim == 0){
    // Every buffer was visited this pass or is pinned: do a plain
    // unpinned scan so we never fail unless all NBUF are pinned.
    for(b = bcache.head.next; b != &bcache.head; b = b->next)
      if(b->refcnt == 0){
        victim = b;
        break;
      }
  }
  if(victim == 0)
    return 0;

  bhash_remove(victim);         // drop the old (dev, blockno) bucket entry
  // SIEVE is a FIFO: a newly admitted block goes to the tail (youngest
  // end), independent of where the hand stopped.
  list_remove(victim);
  list_push_tail(victim);
  victim->dev = dev;
  victim->blockno = blockno;
  victim->valid = 0;
  victim->refcnt = 1;
  victim->visited = 0;
  victim->freq = 0;
  victim->qtype = Q_FREE;
  return victim;
}
#endif

#if BCACHE_POLICY == 2
// ---- S3-FIFO ----------------------------------------------------
// One doubly linked list, two segments: Small (front) then Main (back).
// Rather than trusting a counter, the segment boundary is recomputed by
// walking the list.  NBUF is 30, so an O(NBUF) walk is free and removes
// a whole class of "counter drifted from the list" bugs.
//
// Per-buffer state:
//   qtype   Q_FREE / Q_SMALL / Q_MAIN
//   freq    saturating 2-bit access count (only meaningful in Small)
//
// Invariant: every buffer is on the list exactly once, and the list is
// [Small*][Main*].  A buffer is only ever detached immediately before
// it is re-inserted or handed to the caller.

static int
s3fifo_small_cap(void)
{
  int n = NBUF * BCACHE_SMALL_PCT / 100;
  if(n < 1)
    n = 1;
  if(n >= NBUF)
    n = NBUF - 1;
  return n;
}

// Count Small buffers by walking the list (source of truth).
static int
s3fifo_count_small(void)
{
  int n = 0;
  for(struct buf *p = bcache.head.next; p != &bcache.head; p = p->next)
    if(p->qtype == Q_SMALL)
      n++;
  return n;
}

// Insert at the very front (oldest end of Small).  Not used by the
// current admission policy but kept for experiments that admit new
// blocks at the oldest end.
static void __attribute__((unused))
s3fifo_small_push_front(struct buf *b)
{
  b->qtype = Q_SMALL;
  b->next = bcache.head.next;
  b->prev = &bcache.head;
  bcache.head.next->prev = b;
  bcache.head.next = b;
}

// Insert at the back of the Small segment, i.e. just before the first
// Main buffer (or at the very tail if Main is empty).
static void
s3fifo_small_push_back(struct buf *b)
{
  struct buf *p = &bcache.head;
  while(p->next != &bcache.head && p->next->qtype == Q_SMALL)
    p = p->next;
  b->qtype = Q_SMALL;
  b->next = p->next;
  b->prev = p;
  p->next->prev = b;
  p->next = b;
}

// Evict one buffer from the Small segment.  Pinned buffers are rotated
// to the back of Small; freq>0 buffers are promoted to Main; the first
// freq==0 unpinned buffer becomes the victim.  Returns a detached
// buffer with refcnt==0, or 0 if no Small buffer can be freed.
static struct buf*
s3fifo_evict_small(void)
{
  int scanned = 0;

  // Each lap either evicts, promotes, or rotates a pinned buffer.
  // Promotions shrink Small and pinned rotations only cycle the pinned
  // subset, so 4 laps over NBUF is a safe upper bound here as well.
  while(scanned++ < 4 * NBUF){
    // Oldest Small buffer = first Q_SMALL on the list.
    struct buf *b = bcache.head.next;
    while(b != &bcache.head && b->qtype != Q_SMALL)
      b = b->next;
    if(b == &bcache.head)
      return 0;                       // no Small segment left

    if(b->refcnt > 0){
      // Pinned: move to the back of Small so the scan advances.
      list_remove(b);
      s3fifo_small_push_back(b);
      continue;
    }
    if(b->freq > 0){
      // Claimed a second chance: promote to Main.
      b->freq = 0;
      list_remove(b);
      b->qtype = Q_MAIN;
      list_push_tail(b);
      continue;
    }
    // Genuine victim: remember its identity in the ghost queue.
    ghost_insert(b->dev, b->blockno);
    list_remove(b);
    b->qtype = Q_FREE;
    return b;
  }
  return 0;
}

// Evict one buffer from the Main segment using the clock-like second
// chance rule (decrement freq, rotate to the tail).  Returns a detached
// buffer or 0.
static struct buf*
s3fifo_evict_main(void)
{
  int scanned = 0;

  // freq is capped at 3.  A block needs (freq + 1) visits to be evicted:
  // three to decrement 3->2->1->0, and one more to take it at zero.  So
  // the worst case is (MAX_FREQ + 1) * NBUF = 4 * NBUF visits, not 3.
  while(scanned++ < 4 * NBUF){
    // Oldest Main buffer.
    struct buf *b = bcache.head.next;
    while(b != &bcache.head && b->qtype != Q_MAIN)
      b = b->next;
    if(b == &bcache.head)
      return 0;

    if(b->refcnt > 0 || b->freq > 0){
      if(b->refcnt == 0)
        b->freq--;
      list_remove(b);
      list_push_tail(b);
      continue;
    }
    list_remove(b);
    b->qtype = Q_FREE;
    return b;
  }
  return 0;
}

static struct buf*
s3fifo_alloc(uint dev, uint blockno)
{
  struct buf *b = 0;
  int into_main = 0;

  // Cold start: reuse a buffer that has never been filled.  Such a
  // buffer is still linked, so detach it here (the evict paths below
  // already return detached buffers).
  for(b = bcache.head.next; b != &bcache.head; b = b->next)
    if(b->qtype == Q_FREE){
      list_remove(b);
      break;
    }
  if(b == &bcache.head)
    b = 0;

  // Ghost hit: a previously evicted block is coming back.  Admit it
  // straight to Main instead of restarting in Small.
  if(b == 0 && ghost_lookup(dev, blockno) >= 0)
    into_main = 1;

  if(b == 0){
    // Keep Small at its target size by evicting from it; otherwise take
    // from Main.  Both fall back to the other when they come up empty,
    // so the only way to fail is if every buffer is pinned.
    if(s3fifo_count_small() >= s3fifo_small_cap())
      b = s3fifo_evict_small();
    else
      b = s3fifo_evict_main();
    if(b == 0)
      b = s3fifo_evict_main();
    if(b == 0)
      b = s3fifo_evict_small();
  }
  if(b == 0)
    return 0;                         // caller panics; all NBUF pinned

  if(into_main)
    ghost_remove(ghost_lookup(dev, blockno));

  // b is detached and Q_FREE at this point.
  bhash_remove(b);
  b->dev = dev;
  b->blockno = blockno;
  b->valid = 0;
  b->refcnt = 1;
  b->freq = 0;
  b->visited = 0;
  if(into_main){
    b->qtype = Q_MAIN;
    list_push_tail(b);
  } else {
    s3fifo_small_push_back(b);
  }
  return b;
}
#endif

#if BCACHE_POLICY == 0
// Stock LRU: evict the least recently used unpinned buffer.
static struct buf*
lru_alloc(uint dev, uint blockno)
{
  struct buf *b;
  for(b = bcache.head.prev; b != &bcache.head; b = b->prev){
    if(b->refcnt == 0){
      bhash_remove(b);          // drop the old (dev, blockno) bucket entry
      b->dev = dev;
      b->blockno = blockno;
      b->valid = 0;
      b->refcnt = 1;
      return b;
    }
  }
  return 0;
}
#endif

// Look through buffer cache for block on device dev.
// If not found, allocate a buffer.
// In either case, return locked buffer.
static struct buf*
bget(uint dev, uint blockno)
{
  struct buf *b;

  acquire(&bcache.lock);

  // Is the block already cached?  The hash bucket shortens the scan.
  if((b = bhash_lookup(dev, blockno)) != 0){
    b->refcnt++;
    bstats.hits++;
#if BCACHE_POLICY == 0
    // LRU: move to the most-recent end.
    list_remove(b);
    list_push_head(b);
#elif BCACHE_POLICY == 1
    // SIEVE: mark visited; the hand gives it a second chance.
    b->visited = 1;
#elif BCACHE_POLICY == 2
    // S3-FIFO: saturating 2-bit frequency.  No list movement.
    if(b->freq < 3)
      b->freq++;
#endif
    release(&bcache.lock);
    acquiresleep(&b->lock);
    return b;
  }

  // Not cached: recycle a buffer according to the policy.
  bstats.misses++;

#if BCACHE_POLICY == 0
  b = lru_alloc(dev, blockno);
#elif BCACHE_POLICY == 1
  b = sieve_alloc(dev, blockno);
#else
  b = s3fifo_alloc(dev, blockno);
#endif

  if(b == 0){
    release(&bcache.lock);
    panic("bget: no buffers");
  }

#if BCACHE_POLICY == 0
  // LRU keeps its list sorted by recency: new buffers go to the head.
  // lru_alloc() returned a buffer still linked at the tail, so detach
  // and move it to the head.
  list_remove(b);
  list_push_head(b);
#endif

  bhash_insert(b);
  release(&bcache.lock);
  acquiresleep(&b->lock);
  return b;
}

// Return a locked buf with the contents of the indicated block.
struct buf*
bread(uint dev, uint blockno)
{
  struct buf *b;

  b = bget(dev, blockno);
  if(!b->valid) {
    virtio_disk_rw(b, 0);
    b->valid = 1;
  }
  return b;
}

// Write b's contents to disk.  Must be locked.
void
bwrite(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("bwrite");
  virtio_disk_rw(b, 1);
}

// Release a locked buffer.
// LRU: move to the most-recently-used end.
// SIEVE and S3-FIFO: no movement at release; ordering is FIFO at insert.
void
brelse(struct buf *b)
{
  if(!holdingsleep(&b->lock))
    panic("brelse");

  releasesleep(&b->lock);

  acquire(&bcache.lock);
  b->refcnt--;
#if BCACHE_POLICY == 0
  if (b->refcnt == 0) {
    // no one is waiting for it: move to the head of the LRU list.
    list_remove(b);
    list_push_head(b);
  }
#endif
  release(&bcache.lock);
}

void
bpin(struct buf *b) {
  acquire(&bcache.lock);
  b->refcnt++;
  release(&bcache.lock);
}

void
bunpin(struct buf *b) {
  acquire(&bcache.lock);
  b->refcnt--;
  release(&bcache.lock);
}

// ---------------------------------------------------------------
// AI-Lab probes
// ---------------------------------------------------------------

// Called from virtio_disk_rw() with write==0 for reads, 1 for writes.
// Lock-free counters; exactness is not required for the benchmark.
void
bcache_note_diskrw(int write)
{
  if(write)
    bstats.disk_writes++;
  else
    bstats.disk_reads++;
}

// Copy stats to user memory.  The spinlock counters live in the bcache
// lock itself (LAB_LOCK build); read them without taking the lock so the
// probe does not perturb what it measures.
int
bcache_stat_copyout(uint64 addr)
{
  struct bcache_stat ks;
  struct proc *p = myproc();

  ks.hits = bstats.hits;
  ks.misses = bstats.misses;
  ks.disk_reads = bstats.disk_reads;
  ks.disk_writes = bstats.disk_writes;
#ifdef LAB_LOCK
  ks.lock_tas = atomic_read4((int*)&bcache.lock.nts);
#else
  ks.lock_tas = 0;
#endif
  ks.nbuf = NBUF;

  if(copyout(p->pagetable, addr, (char*)&ks, sizeof(ks)) < 0)
    return -1;
  return 0;
}

void
bcache_reset_stats(void)
{
  acquire(&bcache.lock);
  memset(&bstats, 0, sizeof(bstats));
  release(&bcache.lock);
}

// Probe table: resolve a file's logical-to-physical block map once so
// a benchmark can issue per-block reads without paying namei() or the
// indirect-block bread() that bmap() performs on every access.  Each
// probe read then causes exactly one bget(), which is what the policy
// comparison needs.
#define NPROBE      8
#define PROBE_BLKS  256

struct probe {
  uint dev;
  uint nblocks;
  uint addr[PROBE_BLKS];
};

static struct probe probes[NPROBE];

int
bcache_open(char *path)
{
  struct inode *ip;
  struct probe *pr = 0;
  int i, slot = -1;

  begin_op();
  if((ip = namei(path)) == 0){
    end_op();
    return -1;
  }
  ilock(ip);
  for(i = 0; i < NPROBE; i++){
    if(probes[i].dev == 0){
      slot = i;
      break;
    }
  }
  if(slot < 0){
    iunlock(ip);
    end_op();
    return -1;
  }
  pr = &probes[slot];
  pr->dev = ip->dev;
  pr->nblocks = ip->size / BSIZE;
  if(pr->nblocks > PROBE_BLKS)
    pr->nblocks = PROBE_BLKS;
  for(i = 0; i < (int)pr->nblocks; i++)
    pr->addr[i] = bmap_public(ip, (uint)i);
  iunlock(ip);
  iput(ip);
  end_op();
  return slot;
}

// Physical block number for a probe access, or 0 if out of range.
uint
bcache_probe_addr(int handle, int blockno)
{
  if(handle < 0 || handle >= NPROBE)
    return 0;
  if(blockno < 0 || blockno >= (int)probes[handle].nblocks)
    return 0;
  return probes[handle].addr[blockno];
}

uint
bcache_probe_dev(int handle)
{
  if(handle < 0 || handle >= NPROBE)
    return 0;
  return probes[handle].dev;
}
