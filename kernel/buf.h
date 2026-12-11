struct buf {
  int valid;   // has data been read from disk?
  int disk;    // does disk "own" buf?
  uint dev;
  uint blockno;
  struct sleeplock lock;
  uint refcnt;
  struct buf *prev; // eviction-order list
  struct buf *next;
  struct buf *hnext; // AI-Lab: hash bucket chain (membership scan)
  uchar data[BSIZE];
  // AI-Lab: per-policy metadata (unused by the stock LRU implementation).
  uint freq;     // S3-FIFO: 2-bit saturating access count
  uchar visited; // SIEVE: set on access, cleared on second chance
  uchar qtype;   // S3-FIFO: Q_FREE / Q_SMALL / Q_MAIN
};

// AI-Lab: buffer-cache statistics reported by bcachestats().
// Must stay in sync with user/cachebench.c.
struct bcache_stat {
  uint64 hits;        // bget() calls that found the block cached
  uint64 misses;      // bget() calls that had to recycle a buffer
  uint64 disk_reads;  // virtio_disk_rw() calls with write == 0
  uint64 disk_writes; // virtio_disk_rw() calls with write == 1
  uint64 lock_tas;    // bcache.lock #test-and-set spins
  uint64 nbuf;        // total buffers
};
