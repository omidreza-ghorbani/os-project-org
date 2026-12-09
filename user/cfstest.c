#include "kernel/types.h"
#include "user/user.h"

#define TEST_TICKS 100

struct sample {
  int nice;
  int loops;
};

int
main(void)
{
  int p[2];
  int values[2] = {0, 5};
  int loops_nice0 = -1;
  int loops_nice5 = -1;
  int failures = 0;

  if (setnice(-1, 0) != -1 || setnice(1, 20) != -1 ||
      setnice(99999, 0) != -1) {
    printf("FAIL: setnice accepted an invalid argument\n");
    failures++;
  } else {
    printf("PASS: setnice rejects invalid PID and nice values\n");
  }

  if (pipe(p) < 0) {
    printf("FAIL: pipe\n");
    exit(1);
  }

  for (int i = 0; i < 2; i++) {
    int pid = fork();
    if (pid < 0) {
      printf("FAIL: fork\n");
      failures++;
      break;
    }
    if (pid == 0) {
      struct sample result;
      int me = getpid();
      int count = 0;
      uint64 start;

      close(p[0]);
      if (setnice(me, values[i]) < 0) {
        printf("FAIL: setnice(%d, %d)\n", me, values[i]);
        exit(1);
      }

      start = uptime();
      while (uptime() - start < TEST_TICKS)
        count++;

      result.nice = values[i];
      result.loops = count;
      if (write(p[1], &result, sizeof(result)) != sizeof(result))
        exit(1);
      close(p[1]);
      exit(0);
    }
  }

  close(p[1]);
  for (int i = 0; i < 2; i++) {
    struct sample result;
    if (read(p[0], &result, sizeof(result)) != sizeof(result)) {
      printf("FAIL: could not read child result\n");
      failures++;
      break;
    }
    if (result.nice == 0)
      loops_nice0 = result.loops;
    else if (result.nice == 5)
      loops_nice5 = result.loops;
  }
  close(p[0]);

  wait(0);
  wait(0);

  if (loops_nice0 <= 0 || loops_nice5 <= 0) {
    printf("FAIL: missing child loop counts (%d, %d)\n",
           loops_nice0, loops_nice5);
    failures++;
  } else {
    printf("nice=0 loops=%d, nice=5 loops=%d\n",
           loops_nice0, loops_nice5);
#ifdef SCHEDULER_CFS
    if (loops_nice0 >= 2 * loops_nice5 &&
        loops_nice0 <= 5 * loops_nice5) {
      printf("PASS: CFS weighted CPU share is approximately 1024:335\n");
    } else {
      printf("FAIL: CFS loop ratio is outside the expected range\n");
      failures++;
    }
#else
    if (loops_nice0 <= 2 * loops_nice5 &&
        loops_nice5 <= 2 * loops_nice0) {
      printf("PASS: RR gives both children approximately equal CPU time\n");
    } else {
      printf("FAIL: RR loop ratio is outside the expected range\n");
      failures++;
    }
#endif
  }

  if (failures == 0)
    printf("cfstest: ALL CHECKS PASSED\n");
  else
    printf("cfstest: %d CHECK(S) FAILED\n", failures);
  exit(failures == 0 ? 0 : 1);
}
