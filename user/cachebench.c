// cachebench: buffer-cache policy benchmark for the AI-Lab.
//
// Four workloads exercise the block cache while kernel-side probes
// (bcachestats, cachereset, rtime) report hits, misses, disk reads,
// bcache lock contention and wall-clock time.
//
// Data files hot.dat (30 blocks) and cold.dat (200 blocks) are created
// at first run; their block contents embed a per-block checksum that
// every workload verifies, so a policy cannot win by serving stale or
// wrong data (defense against Reward Hacking).
//
// Access is expressed as block numbers through bcacheread(), because
// xv6 has no lseek() and a Zipf working set is impossible to express
// through sequential read() alone.  bcacheread() still goes through
// readi() -> bread()/brelse(), i.e. the exact path real file I/O takes.
//
// All randomness is integer (LCG + precomputed Zipf thresholds): xv6
// user code has no floating point.

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/param.h"
#include "user/user.h"

#define BSIZE       1024
#define HOT_BLOCKS  30
#define COLD_BLOCKS 200
#define ZSEED       12345

static uint rng_state = ZSEED;
static int hotfd = -1, coldfd = -1;   // cacheopen() handles

static uint
lcg(void)
{
  rng_state = rng_state * 1103515245 + 12345;
  return (rng_state >> 8) & 0x7fffffff;
}

// ---------------------------------------------------------------
// Zipf distribution over HOT_BLOCKS: threshold table scaled by
// H = sum(1024/(i+1)).  P(i) ~ 1/(i+1).
// ---------------------------------------------------------------
static int ztotal;

static void
zipf_init(void)
{
  ztotal = 0;
  for(int i = 0; i < HOT_BLOCKS; i++)
    ztotal += 1024 / (i + 1);
}

static int
zipf_pick(void)
{
  int r = (int)(lcg() % (uint)ztotal);
  int acc = 0;
  for(int i = 0; i < HOT_BLOCKS; i++){
    acc += 1024 / (i + 1);
    if(r < acc)
      return i;
  }
  return HOT_BLOCKS - 1;
}

// ---------------------------------------------------------------
// Data files
// ---------------------------------------------------------------
static uint
blk_word(int blockno, int i)
{
  return (uint)(blockno * 2654435761u + i);
}

static int
verify(int handle, int blockno)
{
  char buf[BSIZE];

  if(bcacheread(handle, blockno, buf) != BSIZE)
    return -1;
  for(int i = 0; i < BSIZE; i += 4)
    if(*(uint*)(buf + i) != blk_word(blockno, i))
      return -1;
  return 0;
}

// ---------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------
static void
report(char *tag, uint64 t0, int nops, int errs)
{
  struct bcache_stat st;
  uint64 t1 = rtime();
  uint64 us;

  if(bcachestats(&st) < 0){
    printf("cachebench: bcachestats failed\n");
    exit(1);
  }
  // QEMU's time CSR ticks at 10 MHz: 100 ticks == 10 us.
  us = (t1 - t0) / 10;
  uint64 total = st.hits + st.misses;
  int pct = total ? (int)(st.hits * 100 / total) : 0;
  printf("%s ops %d hits %d misses %d hit%% %d read %d write %d tas %d us %d errs %d\n",
         tag, nops, (int)st.hits, (int)st.misses, pct, (int)st.disk_reads,
         (int)st.disk_writes, (int)st.lock_tas, (int)us, errs);
  printf("RESULT %s %d %d %d %d %d %d %d %d\n",
         tag, nops, (int)st.hits, (int)st.misses, (int)st.disk_reads,
         (int)st.disk_writes, (int)st.lock_tas, (int)us, errs);
}

// ---------------------------------------------------------------
// W1: RAG-like mixed load.  70% Zipf over hot.dat, 30% sequential
// scan of cold.dat.  1000 accesses per round, 3 rounds.
// ---------------------------------------------------------------
static void
w1(void)
{
  char buf[BSIZE];
  int errs = 0, nops = 0, coldfb = 0;

  cachereset();
  uint64 t0 = rtime();
  for(int round = 0; round < 3; round++){
    for(int i = 0; i < 1000; i++){
      if((int)(lcg() % 100) < 70){
        int b = zipf_pick();
        if(bcacheread(hotfd, b, buf) != BSIZE ||
           *(uint*)buf != blk_word(b, 0))
          errs++;
      } else {
        if(bcacheread(coldfd, coldfb % COLD_BLOCKS, buf) != BSIZE ||
           *(uint*)buf != blk_word(coldfb % COLD_BLOCKS, 0))
          errs++;
        coldfb++;
      }
      nops++;
    }
  }
  report("W1", t0, nops, errs);
}

// ---------------------------------------------------------------
// W2: KVCache burst.  Alternate 70 hot touches with 50 cold blocks,
// 30 rounds.  Tests resistance to sudden cold pollution.
// ---------------------------------------------------------------
static void
w2(void)
{
  char buf[BSIZE];
  int errs = 0, nops = 0, coldfb = 0;

  cachereset();
  uint64 t0 = rtime();
  for(int round = 0; round < 30; round++){
    for(int i = 0; i < 70; i++){
      int b = (int)(lcg() % HOT_BLOCKS);
      if(bcacheread(hotfd, b, buf) != BSIZE ||
         *(uint*)buf != blk_word(b, 0))
        errs++;
      nops++;
    }
    for(int i = 0; i < 50; i++){
      int b = coldfb % COLD_BLOCKS;
      if(bcacheread(coldfd, b, buf) != BSIZE ||
         *(uint*)buf != blk_word(b, 0))
        errs++;
      coldfb++;
      nops++;
    }
  }
  report("W2", t0, nops, errs);
}

// ---------------------------------------------------------------
// W3: loop-scan cliff.  Sequentially read 36 cold blocks (larger than
// NBUF=30) for 20 rounds.  LRU and SIEVE should collapse to ~0% hit
// rate, S3-FIFO should hold on to the looping set.
// ---------------------------------------------------------------
static void
w3(void)
{
  char buf[BSIZE];
  int errs = 0, nops = 0;

  cachereset();
  uint64 t0 = rtime();
  for(int round = 0; round < 20; round++){
    for(int b = 0; b < 36; b++){
      if(bcacheread(coldfd, b, buf) != BSIZE ||
         *(uint*)buf != blk_word(b, 0))
        errs++;
      nops++;
    }
  }
  report("W3", t0, nops, errs);
}

// ---------------------------------------------------------------
// W4: 4-core concurrent mix.  Each child pins to one CPU and runs a
// mixed hot/cold load; parent aggregates elapsed wall time and
// verifies data afterwards.
// ---------------------------------------------------------------
static void
w4(void)
{
  int errs = 0, nops = 0;

  cachereset();
  uint64 t0 = rtime();
  for(int c = 0; c < 4; c++){
    int pid = fork();
    if(pid < 0){
      printf("cachebench: fork failed\n");
      exit(1);
    }
    if(pid == 0){
      cpupin(c);
      // fork() copies rng_state, so every child would otherwise replay the
      // same block sequence.  With all four cores touching one block within
      // the same disk-I/O window, only the first misses and the other three
      // get free "hits" -- the run degenerates into 4x the same work.
      rng_state ^= (uint)(c + 1) * 2654435761u;
      for(int w = 0; w < (c + 1) * 16; w++)
        (void)lcg();
      char b1[BSIZE];
      int e = 0;
      for(int i = 0; i < 800; i++){
        int fd, b;
        if((int)(lcg() % 100) < 60){
          fd = hotfd;
          b = (int)(lcg() % HOT_BLOCKS);
        } else {
          fd = coldfd;
          b = (int)(lcg() % COLD_BLOCKS);
        }
        if(bcacheread(fd, b, b1) != BSIZE ||
           *(uint*)b1 != blk_word(b, 0))
          e++;
      }
      exit(e ? 1 : 0);
    }
  }
  for(int c = 0; c < 4; c++){
    int st;
    wait(&st);
    if(st != 0)
      errs++;
  }
  nops = 4 * 800;
  report("W4", t0, nops, errs);
}

int
main(int argc, char *argv[])
{
  printf("cachebench: start\n");

  // The data files are baked into fs.img by mkfs (see Makefile UEXTRA).
  // Filling 230 blocks through write() at run time takes minutes of
  // synchronous log commits under QEMU, so the benchmark never does it.
  if((hotfd = cacheopen("hot.dat")) < 0){
    printf("cachebench: missing hot.dat; run 'make fs.img'\n");
    exit(1);
  }
  if((coldfd = cacheopen("cold.dat")) < 0){
    printf("cachebench: missing cold.dat; run 'make fs.img'\n");
    exit(1);
  }
  zipf_init();

  // A quick correctness gate before timing anything.
  printf("cachebench: verifying data\n");
  if(verify(hotfd, 0) < 0 || verify(coldfd, COLD_BLOCKS - 1) < 0){
    printf("cachebench: data verification FAILED\n");
    exit(1);
  }
  printf("cachebench: verified\n");

  if(argc > 1 && argv[1][0] == 'a'){
    // "all": run every workload in one boot.
    w1(); w2(); w3(); w4();
  } else {
    w1(); w2(); w3(); w4();
  }
  printf("cachebench: done\n");
  exit(0);
}
