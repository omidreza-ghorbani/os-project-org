#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

static struct pinfo info[64];

static char *states[] = {
  "UNUSED",
  "USED",
  "SLEEPING",
  "RUNNABLE",
  "RUNNING",
  "ZOMBIE"
};

int
main(void)
{
  int n = getprocs(info, 64);

  if (n < 0) {
    fprintf(2, "ps: getprocs failed\n");
    exit(1);
  }

  printf("PID PPID STATE SIZE NAME QUEUE WAIT BURST CONF NICE VRUNTIME\n");

  for (int i = 0; i < n; i++) {
    int st = info[i].state;

  printf("%d %d %s %d %s %d %d %d %d %d %lu\n",
      info[i].pid,
      info[i].ppid,
      st >= 0 && st <= 5 ? states[st] : "?",
      (int)info[i].size,
      info[i].name,
      info[i].queue,
      (int)info[i].wait_ticks,
      info[i].burst_time,
      info[i].confidence,
      info[i].nice,
      info[i].vruntime);
  }

  exit(0);
}
