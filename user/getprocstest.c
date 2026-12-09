#include "kernel/types.h"
#include "user/user.h"

static struct pinfo info[64];

int
main(void)
{
  int pids[3];
  int created = 0;
  int failures = 0;
  int parent = getpid();
  int sleeping = 0;
  int count;
  int fds[2];

  printf("getprocstest: starting\n");

  if (pipe(fds) < 0) {
    printf("FAIL: pipe\n");
    exit(1);
  }

  // Keep each child blocked on a pipe so its SLEEPING state remains stable.
  for (int i = 0; i < 3; i++) {
    int pid = fork();
    if (pid < 0) {
      printf("FAIL: fork child %d\n", i);
      failures++;
      break;
    }
    if (pid == 0) {
      char ch;
      close(fds[1]);
      if (read(fds[0], &ch, 1) != 1)
        exit(1);
      close(fds[0]);
      exit(0);
    }
    pids[created++] = pid;
  }

  close(fds[0]);
  if (created > 0)
    pause(5);

  count = getprocs(info, 64);
  if (count < 0) {
    printf("FAIL: getprocs(64)\n");
    failures++;
    goto cleanup;
  }
  printf("PASS: getprocs(64) returned %d processes\n", count);

  for (int i = 0; i < created; i++) {
    int found = 0;
    for (int j = 0; j < count; j++) {
      if (info[j].pid == pids[i]) {
        found = 1;
        if (info[j].ppid == parent) {
          printf("PASS: child PID=%d PPID=%d STATE=%d\n",
                 info[j].pid, info[j].ppid, info[j].state);
        } else {
          printf("FAIL: child %d has PPID %d, expected %d\n",
                 pids[i], info[j].ppid, parent);
          failures++;
        }
        if (info[j].state == 2)
          sleeping++;
        break;
      }
    }
    if (!found) {
      printf("FAIL: child %d missing from process list\n", pids[i]);
      failures++;
    }
  }

  if (sleeping > 0)
    printf("PASS: observed %d sleeping child(ren)\n", sleeping);
  else {
    printf("FAIL: no sleeping child observed\n");
    failures++;
  }

  if (getprocs(info, 2) == 2)
    printf("PASS: max smaller than process count\n");
  else {
    printf("FAIL: getprocs(max=2) did not return 2\n");
    failures++;
  }

  count = getprocs(info, 64);
  if (count >= 0 && count < 64)
    printf("PASS: max larger than process count returned %d\n", count);
  else {
    printf("FAIL: unexpected result for max=64: %d\n", count);
    failures++;
  }

  if (getprocs(info, -1) == -1)
    printf("PASS: negative max rejected\n");
  else {
    printf("FAIL: negative max accepted\n");
    failures++;
  }

cleanup:
  write(fds[1], "abc", created);
  close(fds[1]);
  while (wait(0) >= 0)
    ;

  if (failures == 0)
    printf("getprocstest: ALL CHECKS PASSED\n");
  else
    printf("getprocstest: %d CHECK(S) FAILED\n", failures);
  exit(failures == 0 ? 0 : 1);
}
