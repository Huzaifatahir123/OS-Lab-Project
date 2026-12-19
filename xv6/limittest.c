#include "types.h"
#include "user.h"

#define CHECK(x) do { if(!(x)){ printf(2,"FAIL limittest line %d\n", __LINE__); exit(); } } while(0)

int
main(void)
{
  int pid;
  CHECK(forklimit(-1) == -1 && forklimit(10000) == -1);
  CHECK(forklimit(0) == 0 && fork() == -1);
  CHECK(forklimit(1) == 0);
  pid = fork();
  if(pid == 0) exit();
  CHECK(pid > 0 && fork() == -1);
  CHECK(wait() == pid);
  pid = fork();
  if(pid == 0) exit();
  CHECK(pid > 0 && wait() == pid);
  printf(1, "cap 1 blocked extra fork, wait restored slot\n");
  printf(1,"PASS limittest\n");
  exit();
}
