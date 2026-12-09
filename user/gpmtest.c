#include "kernel/types.h"
#include "user/user.h"

int
main(void)
{
  struct pinfo info[16];

  int small = getprocs(info, 1);
  if (small != 1) {
    printf("FAIL: max=1 returned %d\n", small);
    exit(1);
  }
  printf("PASS: max=1 returned 1 process\n");

  int large = getprocs(info, 16);
  if (large <= small || large > 16) {
    printf("FAIL: max=16 returned %d\n", large);
    exit(1);
  }
  printf("PASS: max=16 returned %d processes\n", large);

  int zero = getprocs(info, 0);
  if (zero != 0) {
    printf("FAIL: max=0 returned %d\n", zero);
    exit(1);
  }
  printf("PASS: max=0 returned 0\n");

  int negative = getprocs(info, -1);
  if (negative != -1) {
    printf("FAIL: max=-1 returned %d\n", negative);
    exit(1);
  }
  printf("PASS: max=-1 returned -1\n");

  int bad_buffer = getprocs((struct pinfo *)1, 1);
  if (bad_buffer != -1) {
    printf("FAIL: invalid user buffer returned %d\n", bad_buffer);
    exit(1);
  }
  printf("PASS: invalid user buffer rejected\n");

  printf("getprocs max test: ALL PASSED\n");
  exit(0);
}
