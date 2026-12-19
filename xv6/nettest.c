#include "types.h"
#include "user.h"

#define CHECK(x) do { if(!(x)){ printf(2,"FAIL nettest line %d\n", __LINE__); exit(); } } while(0)

int
main(void)
{
  int a, b, f[2], g[2], d;
  char byte;
  CHECK(netstats(0, &b) == -1 && netstats(&a, &a) == -1);
  CHECK(netstats(&a, &b) == 0 && a == 0 && b == 0);
  CHECK(pipe(f) == 0 && pipe(g) == 0);
  CHECK((d = dup(f[0])) >= 0);
  CHECK(write(f[1], "abc", 3) == 3 && write(g[1], "d", 1) == 1);
  CHECK(netstats(&a, &b) == 0 && a == 2 && b == 4);
  printf(1, "queues %d pending %d\n", a, b);
  CHECK(read(d, &byte, 1) == 1);
  close(f[0]);
  CHECK(netstats(&a, &b) == 0 && a == 2 && b == 3);
  close(d);
  CHECK(netstats(&a, &b) == 0 && a == 1 && b == 1);
  close(g[0]);
  CHECK(netstats(&a, &b) == 0 && a == 0 && b == 0);
  printf(1,"PASS nettest\n");
  exit();
}
