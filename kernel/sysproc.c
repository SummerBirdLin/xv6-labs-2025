#include "types.h"
#include "riscv.h"
#include "param.h"
#include "defs.h"
#include "memlayout.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "buf.h"
#include "proc.h"
#ifdef PGTBL_SOL
#include "riscv.h"
#endif
#include "vm.h"

uint64
sys_exit(void)
{
  int n;
  argint(0, &n);
  kexit(n);
  return 0;  // not reached
}

uint64
sys_getpid(void)
{
  return myproc()->pid;
}

uint64
sys_fork(void)
{
  return kfork();
}

uint64
sys_wait(void)
{
  uint64 p;
  argaddr(0, &p);
  return kwait(p);
}

uint64
sys_sbrk(void)
{
  uint64 addr;
  int t;
  int n;

  argint(0, &n);
  argint(1, &t);
  addr = myproc()->sz;

  if(t == SBRK_EAGER || n < 0) {
    if(growproc(n) < 0) {
      return -1;
    }
  } else {
    // Lazily allocate memory for this process: increase its memory
    // size but don't allocate memory. If the processes uses the
    // memory, vmfault() will allocate it.
    if(addr + n < addr)
      return -1;
    myproc()->sz += n;
  }
  return addr;
}

uint64
sys_pause(void)
{
  int n;
  uint ticks0;


  argint(0, &n);
  if(n < 0)
    n = 0;
  acquire(&tickslock);
  ticks0 = ticks;
  while(ticks - ticks0 < n){
    if(killed(myproc())){
      release(&tickslock);
      return -1;
    }
    sleep(&ticks, &tickslock);
  }
  release(&tickslock);
  return 0;
}


#ifdef LAB_PGTBL
int
sys_pgpte(void)
{
  uint64 va;
  struct proc *p;  

  p = myproc();
  argaddr(0, &va);
  pte_t *pte = pgpte(p->pagetable, va);
  if(pte != 0) {
      return (uint64) *pte;
  }
  return 0;
}
#endif

#ifdef LAB_PGTBL
int
sys_kpgtbl(void)
{
  struct proc *p;  

  p = myproc();
  vmprint(p->pagetable);
  return 0;
}
#endif


uint64
sys_kill(void)
{
  int pid;

  argint(0, &pid);
  return kkill(pid);
}

// return how many clock tick interrupts have occurred
// since start.
uint64
sys_uptime(void)
{
  uint xticks;

  acquire(&tickslock);
  xticks = ticks;
  release(&tickslock);
  return xticks;
}

#ifdef LAB_LOCK
uint64
sys_cpupin(void)
{
  struct proc *p = myproc();
  int cpu;

  argint(0, &cpu);
  if (cpu < 0 || cpu >= NCPU)
    return -1;
  acquire(&p->lock);
  p->pincpu = &cpus[cpu];
  release(&p->lock);
  return 0;
}
#endif

// AI-Lab buffer cache probes.
uint64
sys_bcachestats(void)
{
  uint64 addr;
  argaddr(0, &addr);
  return bcache_stat_copyout(addr);
}

// cacheopen(path): pin the named file's inode in the probe table and
// return a small handle.  Doing namei once instead of per read keeps
// directory-block and inode-block traffic out of the cache counters.
uint64
sys_cacheopen(void)
{
  char path[MAXPATH];
  uint64 addr;

  argaddr(0, &addr);
  if(fetchstr(addr, path, MAXPATH) < 0)
    return -1;
  return bcache_open(path);
}

uint64
sys_cachereset(void)
{
  bcache_reset_stats();
  return 0;
}

// bcacheread(handle, blockno, buf): read one block of a file opened
// with cacheopen().  The block address was resolved at cacheopen()
// time, so this performs exactly one bget()/brelse() pair through the
// ordinary buffer-cache path.
uint64
sys_bcacheread(void)
{
  int handle, blockno, n = -1;
  uint64 ubuf;
  uint dev, addr;

  argint(0, &handle);
  argint(1, &blockno);
  argaddr(2, &ubuf);
  dev = bcache_probe_dev(handle);
  addr = bcache_probe_addr(handle, blockno);
  if(dev == 0 || addr == 0)
    return -1;
  struct buf *bp = bread(dev, addr);
  if(either_copyout(1, ubuf, bp->data, BSIZE) != -1)
    n = BSIZE;
  brelse(bp);
  return n;
}

// bcachewrite(handle, blockno, buf): overwrite one block through the
// logging path, so a write workload also exercises the buffer cache.
uint64
sys_bcachewrite(void)
{
  int handle, blockno, n = -1;
  uint64 ubuf;
  uint dev, addr;

  argint(0, &handle);
  argint(1, &blockno);
  argaddr(2, &ubuf);
  dev = bcache_probe_dev(handle);
  addr = bcache_probe_addr(handle, blockno);
  if(dev == 0 || addr == 0)
    return -1;
  begin_op();
  {
    struct buf *bp = bread(dev, addr);
    if(either_copyin(bp->data, 1, ubuf, BSIZE) != -1){
      log_write(bp);
      n = BSIZE;
    }
    brelse(bp);
  }
  end_op();
  return n;
}

// High-resolution wall clock (RISC-V "time" CSR, ~10 MHz under QEMU).
uint64
sys_rtime(void)
{
  return r_time();
}
