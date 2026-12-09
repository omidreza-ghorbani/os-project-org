#include "kernel/types.h"
#include "user/user.h"

#ifndef MLFQ_AGING_TICKS
#define MLFQ_AGING_TICKS 800
#endif

#define CHILDREN 3
#define WORK_TICKS (2 * MLFQ_AGING_TICKS + 30)
#define ZOMBIE_STATE 5

static struct pinfo info[64];

static struct pinfo *
lookup(int pid, int count)
{
  for (int i = 0; i < count; i++)
    if (info[i].pid == pid)
      return &info[i];
  return 0;
}

int
main(void)
{
  int pids[CHILDREN];
  int bursts[CHILDREN] = {10, 1, 5};
  int created = 0;
  int failures = 0;
  int parent = getpid();
  int count;
  int all_zombie = 0;
  uint64 deadline;

  printf("mlfqtest: start; aging threshold=%d ticks\n", MLFQ_AGING_TICKS);

  // Keep the test process behind the three children in Q2's SJF ordering.
  if (setburst(parent, 100, 0) < 0) {
    printf("FAIL: could not configure test process\n");
    exit(1);
  }

  // Children inherit Q3. The parent stays on CPU until all metadata is set,
  // so their initial queue and burst values can be checked deterministically.
  for (int i = 0; i < CHILDREN; i++) {
    int pid = fork();
    if (pid < 0) {
      printf("FAIL: fork child %d\n", i);
      failures++;
      break;
    }
    if (pid == 0) {
      uint64 end = uptime() + WORK_TICKS;
      volatile uint64 work = 0;
      while (uptime() < end)
        for (int j = 0; j < 1000; j++)
          work += j;
      exit(0);
    }

    pids[created++] = pid;
    if (setburst(pid, bursts[i], 100) < 0) {
      printf("FAIL: setburst for PID %d\n", pid);
      failures++;
    }
  }

  if (created != CHILDREN) {
    while (wait(0) >= 0)
      ;
    printf("mlfqtest: FAILED to create all children\n");
    exit(1);
  }

  count = getprocs(info, 64);
  if (count < 0) {
    printf("FAIL: getprocs before scheduling children\n");
    failures++;
  } else {
    for (int i = 0; i < created; i++) {
      struct pinfo *p = lookup(pids[i], count);
      if (p && p->queue == 3 && p->burst_time == bursts[i] &&
          p->confidence == 100) {
        printf("PASS: PID %d starts in Q3, burst=%d confidence=100\n",
               pids[i], p->burst_time);
      } else {
        printf("FAIL: PID %d initial queue or SJF metadata\n", pids[i]);
        failures++;
      }
    }
  }

  printf("mlfqtest: expected first SJF choice: PID %d, burst=1\n", pids[1]);

  // Sleeping lets the runnable children age while the scheduler makes
  // decisions. At the end, inspect zombie metadata before wait() reaps it.
  deadline = uptime() + WORK_TICKS + 4 * MLFQ_AGING_TICKS + 100;
  while (uptime() < deadline) {
    count = getprocs(info, 64);
    if (count < 0) {
      printf("FAIL: getprocs while waiting for children\n");
      failures++;
      break;
    }

    all_zombie = 1;
    for (int i = 0; i < created; i++) {
      struct pinfo *p = lookup(pids[i], count);
      if (p == 0 || p->state != ZOMBIE_STATE) {
        all_zombie = 0;
        break;
      }
    }
    if (all_zombie)
      break;
    pause(1);
  }

  if (!all_zombie) {
    printf("FAIL: children did not finish before timeout\n");
    failures++;
  } else {
    count = getprocs(info, 64);
    for (int i = 1; i < CHILDREN; i++) {
      struct pinfo *p = lookup(pids[i], count);
      if (p && p->queue == 1)
        printf("PASS: waiting PID %d aged to Q1\n", pids[i]);
      else {
        printf("FAIL: waiting PID %d did not reach Q1\n", pids[i]);
        failures++;
      }
    }
  }

  while (wait(0) >= 0)
    ;

  if (failures == 0)
    printf("mlfqtest: ALL CHECKS PASSED\n");
  else
    printf("mlfqtest: %d CHECK(S) FAILED\n", failures);
  exit(failures == 0 ? 0 : 1);
}
