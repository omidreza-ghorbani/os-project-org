#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

#define MLFQ_RR_QUANTUM 5
#ifndef MLFQ_AGING_TICKS
#define MLFQ_AGING_TICKS 800
#endif

#define CFS_NICE_0_WEIGHT 1024
#define CFS_SCHED_PERIOD 12
#define CFS_MIN_GRAN 2

struct cpu cpus[NCPU];

struct proc proc[NPROC];

struct proc *initproc;

int nextpid = 1;
struct spinlock pid_lock;

extern void forkret(void);
static void freeproc(struct proc *p);
static uint64 sched_ticks(void);
#ifdef SCHEDULER_CFS
static uint64 cfs_min_vruntime(void);
#endif

extern char trampoline[]; // trampoline.S

// helps ensure that wakeups of wait()ing
// parents are not lost. helps obey the
// memory model when using p->parent.
// must be acquired before any p->lock.
struct spinlock wait_lock;

// Allocate a page for each process's kernel stack.
// Map it high in memory, followed by an invalid
// guard page.
void
proc_mapstacks(pagetable_t kpgtbl)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    char *pa = kalloc();
    if (pa == 0)
      panic("kalloc");
    uint64 va = KSTACK((int)(p - proc));
    kvmmap(kpgtbl, va, (uint64)pa, PGSIZE, PTE_R | PTE_W);
  }
}

// initialize the proc table.
void
procinit(void)
{
  struct proc *p;

  initlock(&pid_lock, "nextpid");
  initlock(&wait_lock, "wait_lock");
  for (p = proc; p < &proc[NPROC]; p++) {
    initlock(&p->lock, "proc");
    p->state = UNUSED;
    p->kstack = KSTACK((int)(p - proc));
  }
}

// Must be called with interrupts disabled,
// to prevent race with process being moved
// to a different CPU.
int
cpuid()
{
  int id = r_tp();
  return id;
}

// Return this CPU's cpu struct.
// Interrupts must be disabled.
struct cpu *
mycpu(void)
{
  int id = cpuid();
  struct cpu *c = &cpus[id];
  return c;
}

// Return the current struct proc *, or zero if none.
struct proc *
myproc(void)
{
  push_off();
  struct cpu *c = mycpu();
  struct proc *p = c->proc;
  pop_off();
  return p;
}

int
allocpid()
{
  int pid;

  acquire(&pid_lock);
  pid = nextpid;
  nextpid = nextpid + 1;
  release(&pid_lock);

  return pid;
}

// Look in the process table for an UNUSED proc.
// If found, initialize state required to run in the kernel,
// and return with p->lock held.
// If there are no free procs, or a memory allocation fails, return 0.
static struct proc *
allocproc(void)
{
  struct proc *p;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->state == UNUSED) {
      goto found;
    } else {
      release(&p->lock);
    }
  }
  return 0;

found:
  p->pid = allocpid();
  p->state = USED;

  // Initialize scheduling metadata.
  p->queue = 3;
  p->queue_enter_tick = 0;
  p->wait_ticks = 0;
  p->last_wait_tick = 0;
  p->burst_time = 2;
  p->confidence = 50;
  p->quantum_ticks = 0;
  p->vruntime = 0;
  p->nice = 0;
  p->weight = CFS_NICE_0_WEIGHT;
  p->cfs_slice = CFS_MIN_GRAN;
  p->cfs_ticks = 0;

  // Allocate a trapframe page.
  if ((p->trapframe = (struct trapframe *)kalloc()) == 0) {
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // An empty user page table.
  p->pagetable = proc_pagetable(p);
  if (p->pagetable == 0) {
    freeproc(p);
    release(&p->lock);
    return 0;
  }

  // Set up new context to start executing at forkret,
  // which returns to user space.
  memset(&p->context, 0, sizeof(p->context));
  p->context.ra = (uint64)forkret;
  p->context.sp = p->kstack + PGSIZE;

  return p;
}

// free a proc structure and the data hanging from it,
// including user pages.
// p->lock must be held.
static void
freeproc(struct proc *p)
{
  if (p->trapframe)
    kfree((void *)p->trapframe);
  p->trapframe = 0;
  if (p->pagetable)
    proc_freepagetable(p->pagetable, p->sz);
  p->pagetable = 0;
  p->sz = 0;
  p->pid = 0;
  p->name[0] = 0;
  p->chan = 0;
  p->killed = 0;
  p->xstate = 0;

  // Clear scheduling metadata.
  p->queue = 0;
  p->queue_enter_tick = 0;
  p->wait_ticks = 0;
  p->last_wait_tick = 0;
  p->burst_time = 0;
  p->confidence = 0;
  p->quantum_ticks = 0;
  p->vruntime = 0;
  p->nice = 0;
  p->weight = 0;
  p->cfs_slice = 0;
  p->cfs_ticks = 0;

  p->state = UNUSED;
}

// Copy information about existing processes to user space.
int
kgetprocs(uint64 dst, int max)
{
  struct proc *p;
  struct pinfo info;
  int count = 0;

  if (max < 0)
    return -1;

  for (p = proc; p < &proc[NPROC] && count < max; p++) {
    int valid = 0;

    acquire(&wait_lock);
    acquire(&p->lock);

    if (p->state != UNUSED) {
      info.pid = p->pid;
      info.ppid = p->parent ? p->parent->pid : 0;
      info.state = p->state;
      info.size = p->sz;
      safestrcpy(info.name, p->name, sizeof(info.name));
      info.queue = p->queue;
      info.wait_ticks = p->wait_ticks;
      info.burst_time = p->burst_time;
      info.confidence = p->confidence;
      info.nice = p->nice;
      info.vruntime = p->vruntime;
      valid = 1;
    }

    release(&p->lock);
    release(&wait_lock);

    if (valid) {
      struct proc *current = myproc();

      if (copyout(current->pagetable,
            current->sz,
            dst + count * sizeof(info),
            (char *)&info,
            sizeof(info)) < 0)
	  return -1;

      count++;
    }
  }

  return count;
}

// Create a user page table for a given process, with no user memory,
// but with trampoline and trapframe pages.
pagetable_t
proc_pagetable(struct proc *p)
{
  pagetable_t pagetable;

  // An empty page table.
  pagetable = uvmcreate();
  if (pagetable == 0)
    return 0;

  // map the trampoline code (for system call return)
  // at the highest user virtual address.
  // only the supervisor uses it, on the way
  // to/from user space, so not PTE_U.
  if (mappages(pagetable, TRAMPOLINE, PGSIZE, (uint64)trampoline,
               PTE_R | PTE_X) < 0) {
    uvmfree(pagetable, 0);
    return 0;
  }

  // map the trapframe page just below the trampoline page, for
  // trampoline.S.
  if (mappages(pagetable, TRAPFRAME, PGSIZE, (uint64)(p->trapframe),
               PTE_R | PTE_W) < 0) {
    uvmunmap(pagetable, TRAMPOLINE, 1, 0);
    uvmfree(pagetable, 0);
    return 0;
  }

  return pagetable;
}

// Free a process's page table, and free the
// physical memory it refers to.
void
proc_freepagetable(pagetable_t pagetable, uint64 sz)
{
  uvmunmap(pagetable, TRAMPOLINE, 1, 0);
  uvmunmap(pagetable, TRAPFRAME, 1, 0);
  uvmfree(pagetable, sz);
}

// Set up first user process.
void
userinit(void)
{
  struct proc *p;

  p = allocproc();
  initproc = p;

  p->cwd = namei("/");

  // The init process starts in Q1.
  p->queue = 1;
  p->queue_enter_tick = 0;
  p->wait_ticks = 0;
  p->last_wait_tick = 0;
  p->quantum_ticks = 0;

  p->state = RUNNABLE;

  release(&p->lock);
}

// Grow or shrink user memory by n bytes.
// Return 0 on success, -1 on failure.
int
growproc(int n)
{
  uint64 sz;
  struct proc *p = myproc();

  sz = p->sz;
  if (n > 0) {
    if (sz + n > TRAPFRAME) {
      return -1;
    }
    if ((sz = uvmalloc(p->pagetable, sz, sz + n, PTE_W)) == 0) {
      return -1;
    }
  } else if (n < 0) {
    sz = uvmdealloc(p->pagetable, sz, sz + n);
  }
  p->sz = sz;
  return 0;
}

// Create a new process, copying the parent.
// Sets up child kernel stack to return as if from fork() system call.
int
kfork(void)
{
  int i, pid;
  struct proc *np;
  struct proc *p = myproc();

  // Allocate process.
  if ((np = allocproc()) == 0) {
    return -1;
  }

  // Copy user memory from parent to child.
  if (uvmcopy(p->pagetable, np->pagetable, p->sz) < 0) {
    freeproc(np);
    release(&np->lock);
    return -1;
  }
  np->sz = p->sz;

  // copy saved user registers.
  *(np->trapframe) = *(p->trapframe);

  // Cause fork to return 0 in the child.
  np->trapframe->a0 = 0;

  // increment reference counts on open file descriptors.
  for (i = 0; i < NOFILE; i++)
    if (p->ofile[i])
      np->ofile[i] = filedup(p->ofile[i]);
  np->cwd = idup(p->cwd);

  safestrcpy(np->name, p->name, sizeof(p->name));

  pid = np->pid;

  release(&np->lock);

  acquire(&wait_lock);
  np->parent = p;
  release(&wait_lock);

  uint64 now = sched_ticks();
#ifdef SCHEDULER_CFS
  uint64 min_vruntime = cfs_min_vruntime();
#endif

  acquire(&np->lock);
  np->queue = (p == initproc) ? 1 : 3;
  np->queue_enter_tick = now;
  np->wait_ticks = 0;
  np->last_wait_tick = now;
  np->quantum_ticks = 0;
#ifdef SCHEDULER_CFS
  if (np->vruntime < min_vruntime)
    np->vruntime = min_vruntime;
#endif
  np->state = RUNNABLE;
  release(&np->lock);

  return pid;
}

// Pass p's abandoned children to init.
// Caller must hold wait_lock.
void
reparent(struct proc *p)
{
  struct proc *pp;

  for (pp = proc; pp < &proc[NPROC]; pp++) {
    if (pp->parent == p) {
      pp->parent = initproc;
      wakeup(initproc);
    }
  }
}

// Exit the current process.  Does not return.
// An exited process remains in the zombie state
// until its parent calls wait().
void
kexit(int status)
{
  struct proc *p = myproc();

  if (p == initproc)
    panic("init exiting");

  // Close all open files.
  for (int fd = 0; fd < NOFILE; fd++) {
    if (p->ofile[fd]) {
      struct file *f = p->ofile[fd];
      fileclose(f);
      p->ofile[fd] = 0;
    }
  }

  begin_op();
  iput(p->cwd);
  end_op();
  p->cwd = 0;

  acquire(&wait_lock);

  // Give any children to init.
  reparent(p);

  // Parent might be sleeping in wait().
  wakeup(p->parent);

  acquire(&p->lock);

  p->xstate = status;
  p->state = ZOMBIE;

  release(&wait_lock);

  // Jump into the scheduler, never to return.
  sched();
  panic("zombie exit");
}

// Wait for a child process to exit and return its pid.
// Return -1 if this process has no children.
int
kwait(uint64 addr)
{
  struct proc *pp;
  int havekids, pid;
  struct proc *p = myproc();

  acquire(&wait_lock);

  for (;;) {
    // Scan through table looking for exited children.
    havekids = 0;
    for (pp = proc; pp < &proc[NPROC]; pp++) {
      if (pp->parent == p) {
        // make sure the child isn't still in exit() or swtch().
        acquire(&pp->lock);

        havekids = 1;
        if (pp->state == ZOMBIE) {
          // Found one.
          pid = pp->pid;
          if (addr != 0 &&
              copyout(p->pagetable, p->sz, addr, (char *)&pp->xstate,
                      sizeof(pp->xstate)) < 0) {
            release(&pp->lock);
            release(&wait_lock);
            return -1;
          }
          pp->parent = 0;
          freeproc(pp);
          release(&pp->lock);
          release(&wait_lock);
          return pid;
        }
        release(&pp->lock);
      }
    }

    // No point waiting if we don't have any children.
    if (!havekids || killed(p)) {
      release(&wait_lock);
      return -1;
    }

    // Wait for a child to exit.
    sleep_prepare(p); //DOC: wait-sleep
    release(&wait_lock);
    sleep();
    acquire(&wait_lock);
  }
}

// Return the current global tick count.
static uint64
sched_ticks(void)
{
  uint64 now;

  acquire(&tickslock);
  now = ticks;
  release(&tickslock);

  return now;
}

#ifdef SCHEDULER_CFS
static const uint32 cfs_weights[40] = {
  88761, 71755, 56483, 46273, 36291,
  29154, 23254, 18705, 14949, 11916,
  9548, 7620, 6100, 4904, 3906,
  3121, 2501, 1991, 1586, 1277,
  1024, 820, 655, 526, 423,
  335, 272, 215, 172, 137,
  110, 87, 70, 56, 45,
  36, 29, 23, 18, 15
};

static uint32
cfs_weight_for_nice(int nice)
{
  int index = nice + 20;

  if (index < 0)
    index = 0;
  if (index > 39)
    index = 39;
  return cfs_weights[index];
}

// Return the lowest virtual runtime among runnable and running processes.
static uint64
cfs_min_vruntime(void)
{
  struct proc *p;
  uint64 min = ~(uint64)0;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if ((p->state == RUNNABLE || p->state == RUNNING) &&
        p->vruntime < min)
      min = p->vruntime;
    release(&p->lock);
  }

  return min == ~(uint64)0 ? 0 : min;
}
#endif

#ifdef SCHEDULER_MLFQ
// Simple pseudo-random generator for probabilistic SJF.
static uint32
sched_rand(void)
{
  static uint32 seed = 123456789;

  acquire(&tickslock);
  seed = seed * 1664525 + 1013904223;
  uint32 value = seed;
  release(&tickslock);

  return value;
}

#endif
// Decide whether the current process should be preempted.
int
should_preempt(void)
{
  struct proc *p = myproc();
  int preempt = 0;

  if (p == 0)
    return 0;

  acquire(&p->lock);

#ifdef SCHEDULER_MLFQ
  if (p->queue == 3) {
    preempt = 0;
  } else {
    p->quantum_ticks++;

    if (p->queue == 1)
      preempt = p->quantum_ticks >= MLFQ_RR_QUANTUM;
    else
      preempt = 1;

#ifdef MLFQ_TRACE
    if (p->queue == 1 && preempt)
      printk("MLFQ RR quantum: PID=%d ticks=%d\n", p->pid,
             p->quantum_ticks);
#endif
  }
#elif defined(SCHEDULER_CFS)
  uint32 weight = p->weight ? p->weight : CFS_NICE_0_WEIGHT;
  p->vruntime += ((uint64)CFS_NICE_0_WEIGHT * CFS_NICE_0_WEIGHT) / weight;
  p->cfs_ticks++;
  preempt = p->cfs_ticks >= p->cfs_slice;
#else
  preempt = 1;
#endif

  release(&p->lock);
  return preempt;
}

// Select the next runnable process according to MLFQ.
#ifdef SCHEDULER_MLFQ
static struct proc *
choose_mlfq(uint64 now)
{
  struct proc *p;
  struct proc *candidates[NPROC];
  int bursts[NPROC];
  int confidences[NPROC];
  int pids[NPROC];
  int n = 0;

  // Update waiting time and apply aging promotions.
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->state == RUNNABLE) {
      if (now >= p->last_wait_tick)
        p->wait_ticks += now - p->last_wait_tick;

      p->last_wait_tick = now;

      if (p->queue == 3 && p->wait_ticks >= MLFQ_AGING_TICKS) {
        p->queue = 2;
        p->wait_ticks = 0;
        p->last_wait_tick = now;
        p->queue_enter_tick = now;
#ifdef MLFQ_TRACE
        printk("MLFQ AGE: PID=%d queue=3->2\n", p->pid);
#endif
      } else if (p->queue == 2 && p->wait_ticks >= MLFQ_AGING_TICKS) {
        p->queue = 1;
        p->wait_ticks = 0;
        p->last_wait_tick = now;
        p->queue_enter_tick = now;
#ifdef MLFQ_TRACE
        printk("MLFQ AGE: PID=%d queue=2->1\n", p->pid);
#endif
      }
    }

    release(&p->lock);
  }

  // Q1: Round Robin, using a rotating process-table starting point.
  static int rr_next = 0;
  int start;

  acquire(&tickslock);
  start = rr_next;
  release(&tickslock);

  for (int i = 0; i < NPROC; i++) {
    int index = (start + i) % NPROC;
    p = &proc[index];

    acquire(&p->lock);
    int eligible = p->state == RUNNABLE && p->queue == 1;
    release(&p->lock);

    if (eligible) {
      acquire(&tickslock);
      rr_next = (index + 1) % NPROC;
      release(&tickslock);

      return p;
    }
  }

  // Q2: collect runnable processes for probabilistic SJF.
  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->state == RUNNABLE && p->queue == 2 && n < NPROC) {
      candidates[n] = p;
      bursts[n] = p->burst_time;
      confidences[n] = p->confidence;
      pids[n] = p->pid;
      n++;
    }

    release(&p->lock);
  }

  // Sort Q2 candidates by ascending burst time.
  for (int i = 1; i < n; i++) {
    struct proc *cp = candidates[i];
    int cb = bursts[i];
    int cc = confidences[i];
    int cpid = pids[i];
    int j = i - 1;

    while (j >= 0 && bursts[j] > cb) {
      candidates[j + 1] = candidates[j];
      bursts[j + 1] = bursts[j];
      confidences[j + 1] = confidences[j];
      pids[j + 1] = pids[j];
      j--;
    }

    candidates[j + 1] = cp;
    bursts[j + 1] = cb;
    confidences[j + 1] = cc;
    pids[j + 1] = cpid;
  }

  for (int i = 0; i < n; i++) {
    if (i == n - 1 ||
        (sched_rand() % 100) <= (uint32)confidences[i]) {
      printk("SJF: PID=%d burst=%d confidence=%d\n",
             pids[i], bursts[i], confidences[i]);
      return candidates[i];
    }
  }

  // Q3: FCFS, choose the process that entered the queue earliest.
  struct proc *best = 0;
  uint64 earliest = ~(uint64)0;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->state == RUNNABLE && p->queue == 3 &&
        (best == 0 || p->queue_enter_tick < earliest)) {
      best = p;
      earliest = p->queue_enter_tick;
    }

    release(&p->lock);
  }

  return best;
}

#endif
#ifdef SCHEDULER_CFS
static struct proc *
choose_cfs(uint64 *slice)
{
  struct proc *p;
  struct proc *best = 0;
  uint64 min_vruntime = ~(uint64)0;
  uint64 total_weight = 0;
  uint32 best_weight = CFS_NICE_0_WEIGHT;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->state == RUNNABLE) {
      uint32 weight = p->weight ? p->weight : CFS_NICE_0_WEIGHT;
      total_weight += weight;

      if (best == 0 || p->vruntime < min_vruntime ||
          (p->vruntime == min_vruntime && p->pid < best->pid)) {
        best = p;
        min_vruntime = p->vruntime;
        best_weight = weight;
      }
    }

    release(&p->lock);
  }

  if (best != 0) {
    *slice = (CFS_SCHED_PERIOD * best_weight) / total_weight;
    if (*slice < CFS_MIN_GRAN)
      *slice = CFS_MIN_GRAN;
  } else {
    *slice = 0;
  }

  return best;
}
#endif
// Per-CPU process scheduler.
// Each CPU calls scheduler() after setting itself up.
// Scheduler never returns.  It loops, doing:
//  - choose a process to run.
//  - swtch to start running that process.
//  - eventually that process transfers control
//    via swtch back to the scheduler.
void
scheduler(void)
{
  struct proc *p;
  struct cpu *c = mycpu();

  c->proc = 0;
  for (;;) {
    // The most recent process to run may have had interrupts
    // turned off; enable them to avoid a deadlock if all
    // processes are waiting. Then turn them back off
    // to avoid a possible race between an interrupt
    // and wfi.
    intr_on();
    intr_off();

    int found = 0;

#ifdef SCHEDULER_MLFQ
    p = choose_mlfq(sched_ticks());

    if (p != 0) {
      acquire(&p->lock);

      // Recheck state because another CPU may have selected it.
      if (p->state == RUNNABLE) {
        p->state = RUNNING;

        // Waiting time is counted only while the process is RUNNABLE.
        p->wait_ticks = 0;
        p->last_wait_tick = 0;
        p->quantum_ticks = 0;

        c->proc = p;
        swtch(&c->context, &p->context);

        mycpu()->intena = 0;
        c->proc = 0;
        found = 1;
      }

      release(&p->lock);
    }
#elif defined(SCHEDULER_CFS)
    uint64 cfs_slice;
    p = choose_cfs(&cfs_slice);

    if (p != 0) {
      acquire(&p->lock);

      if (p->state == RUNNABLE) {
        p->state = RUNNING;
        p->cfs_slice = cfs_slice;
        p->cfs_ticks = 0;
        c->proc = p;
        swtch(&c->context, &p->context);

        mycpu()->intena = 0;
        c->proc = 0;
        found = 1;
      }

      release(&p->lock);
    }
#else
    for (p = proc; p < &proc[NPROC]; p++) {
      acquire(&p->lock);
      if (p->state == RUNNABLE) {
        p->state = RUNNING;
        c->proc = p;
        swtch(&c->context, &p->context);

        mycpu()->intena = 0;
        c->proc = 0;
        found = 1;
      }
      release(&p->lock);
    }
#endif
    if (found == 0) {
      // nothing to run; stop running on this core until an interrupt.
      asm volatile("wfi");
    }
  }
}

// Switch to scheduler.  Must hold only p->lock
// and have changed proc->state. Saves and restores
// intena because intena is a property of this
// kernel thread, not this CPU. It should
// be proc->intena and proc->noff, but that would
// break in the few places where a lock is held but
// there's no process.
void
sched(void)
{
  int intena;
  struct proc *p = myproc();

  if (!holding(&p->lock))
    panic("sched p->lock");
  if (mycpu()->noff != 1)
    panic("sched locks");
  if (p->state == RUNNING)
    panic("sched RUNNING");
  if (intr_get())
    panic("sched interruptible");

  intena = mycpu()->intena;
  swtch(&p->context, &mycpu()->context);
  mycpu()->intena = intena;
}

// Give up the CPU for one scheduling round.
void
yield(void)
{
  struct proc *p = myproc();
  uint64 now = sched_ticks();

  acquire(&p->lock);
  p->state = RUNNABLE;

  // Restart waiting-time tracking after giving up the CPU.
  p->wait_ticks = 0;
  p->last_wait_tick = now;
  p->queue_enter_tick = now;
  p->quantum_ticks = 0;

  sched();
  release(&p->lock);
}

// A fork child's very first scheduling by scheduler()
// will swtch to forkret.
void
forkret(void)
{
  extern char userret[];
  static int first = 1;
  struct proc *p = myproc();

  // Still holding p->lock from scheduler.
  release(&p->lock);

  if (first) {
    first = 0;

    // File system initialization must be run in the context of a
    // regular process (e.g., because it calls sleep), and thus cannot
    // be run from main().
    fsinit(ROOTDEV);

    // We can invoke kexec() now that file system is initialized.
    // Put the return value (argc) of kexec into a0.
    p->trapframe->a0 = kexec("/init", (char *[]){"/init", 0});
    if (p->trapframe->a0 == -1) {
      panic("exec");
    }
  }

  // return to user space, mimicing usertrap()'s return.
  prepare_return();
  uint64 satp = MAKE_SATP(p->pagetable);
  uint64 trampoline_userret = TRAMPOLINE + (userret - trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
}

// Register current process as waiting for wakeups on chan.
void
sleep_prepare(void *chan)
{
  struct proc *p = myproc();

  acquire(&p->lock);
  if (chan == 0)
    panic("sleep_prepare: zero chan");
  p->chan = chan;
  release(&p->lock);
}

// Put the thread to sleep.  Assumes sleep_prepare() was called before.
// If the channel registered by sleep_prepare() has been woken up in
// the meantime, do not go to sleep, and instead return immediately.
void
sleep(void)
{
  struct proc *p = myproc();

  acquire(&p->lock);
  if (p->chan != 0) {
    p->state = SLEEPING;
    sched();
  }
  release(&p->lock);
}

// Wake up all processes sleeping on channel chan.
void
wakeup(void *chan)
{
  struct proc *p;
  uint64 now = ticks;
#ifdef SCHEDULER_CFS
  uint64 min_vruntime = cfs_min_vruntime();
#endif

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->chan == chan) {
      p->chan = 0;

      if (p->state == SLEEPING) {
        p->state = RUNNABLE;

        // Start a fresh waiting period after wakeup.
        p->wait_ticks = 0;
        p->last_wait_tick = now;
        p->queue_enter_tick = now;
        p->quantum_ticks = 0;
#ifdef SCHEDULER_CFS
        if (p->vruntime < min_vruntime)
          p->vruntime = min_vruntime;
#endif
      }
    }
    release(&p->lock);
  }
}

// Kill the process with the given pid.
// The victim won't exit until it tries to return
// to user space (see usertrap() in trap.c).
int
kkill(int pid)
{
  struct proc *p;
  uint64 now = sched_ticks();
#ifdef SCHEDULER_CFS
  uint64 min_vruntime = cfs_min_vruntime();
#endif

  if (pid == 0)
    return -1;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);
    if (p->pid == pid) {
      p->killed = 1;
      if (p->state == SLEEPING) {
        p->state = RUNNABLE;
        p->wait_ticks = 0;
        p->last_wait_tick = now;
        p->queue_enter_tick = now;
        p->quantum_ticks = 0;
#ifdef SCHEDULER_CFS
        if (p->vruntime < min_vruntime)
          p->vruntime = min_vruntime;
#endif
      }
      release(&p->lock);
      return 0;
    }
    release(&p->lock);
  }
  return -1;
}

void
setkilled(struct proc *p)
{
  acquire(&p->lock);
  p->killed = 1;
  release(&p->lock);
}

int
killed(struct proc *p)
{
  int k;

  acquire(&p->lock);
  k = p->killed;
  release(&p->lock);
  return k;
}

// Copy to either a user address, or kernel address,
// depending on usr_dst.
// Returns 0 on success, -1 on error.
int
either_copyout(int user_dst, uint64 dst, void *src, uint64 len)
{
  struct proc *p = myproc();
  if (user_dst) {
    return copyout(p->pagetable, p->sz, dst, src, len);
  } else {
    memmove((char *)dst, src, len);
    return 0;
  }
}

// Copy from either a user address, or kernel address,
// depending on usr_src.
// Returns 0 on success, -1 on error.
int
either_copyin(void *dst, int user_src, uint64 src, uint64 len)
{
  struct proc *p = myproc();
  if (user_src) {
    return copyin(p->pagetable, p->sz, dst, src, len);
  } else {
    memmove(dst, (char *)src, len);
    return 0;
  }
}

// Print a process listing to console.  For debugging.
// Runs when user types ^P on console.
// No lock to avoid wedging a stuck machine further.
void
procdump(void)
{
  static char *states[] = {
    // clang-format off
    [UNUSED]    = "unused",
    [USED]      = "used",
    [SLEEPING]  = "sleep ",
    [RUNNABLE]  = "runble",
    [RUNNING]   = "run   ",
    [ZOMBIE]    = "zombie"
    // clang-format on
  };
  struct proc *p;
  char *state;

  printk("\n");
  for (p = proc; p < &proc[NPROC]; p++) {
    if (p->state == UNUSED)
      continue;
    if (p->state >= 0 && p->state < NELEM(states) && states[p->state])
      state = states[p->state];
    else
      state = "???";
#ifdef SCHEDULER_CFS
    printk("%d %s %s nice=%d weight=%u vruntime=%lu\n",
           p->pid, state, p->name, p->nice, p->weight, p->vruntime);
#else
    printk("%d %s %s\n", p->pid, state, p->name);
#endif
  }
}

// Temporary implementation; full CFS nice handling will be added later.
int
ksetnice(int pid, int value)
{
  struct proc *p;

  if (pid <= 0 || value < -20 || value > 19)
    return -1;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->pid == pid && p->state != UNUSED) {
      p->nice = value;
#ifdef SCHEDULER_CFS
      p->weight = cfs_weight_for_nice(value);
#endif
      release(&p->lock);
      return 0;
    }

    release(&p->lock);
  }

  return -1;
}
int
ksetburst(int pid, int burst, int confidence)
{
  struct proc *p;

  if (pid <= 0 || burst <= 0 || confidence < 0 || confidence > 100)
    return -1;

  for (p = proc; p < &proc[NPROC]; p++) {
    acquire(&p->lock);

    if (p->pid == pid && p->state != UNUSED) {
      p->burst_time = burst;
      p->confidence = confidence;
      release(&p->lock);
      return 0;
    }

    release(&p->lock);
  }

  return -1;
}
