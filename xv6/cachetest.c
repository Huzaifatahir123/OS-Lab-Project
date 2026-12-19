#include "types.h"
#include "user.h"

#define CHECK(x) do { if(!(x)){ printf(2,"FAIL cachetest line %d\n", __LINE__); exit(); } } while(0)

int
main(void)
{
  struct sys_mem_info before, busy, after;
  uint low;
  CHECK(cachestat(0) == -1 && cachestat((void*)-1) == -1);
  CHECK(cachestat(&before) == 0 && before.free_pages > 8);
  low = before.free_pages - 4;
  CHECK(sbrk(8*4096) != (char*)-1);
  CHECK(cachestat(&busy) == 0 && busy.free_pages <= low);
  // Release the demonstration cache when the low watermark is crossed.
  if(busy.free_pages <= low)
    CHECK(sbrk(-8*4096) != (char*)-1);
  CHECK(cachestat(&after) == 0 && after.free_pages >= busy.free_pages + 8);
  printf(1, "free pages %d -> %d -> %d\n", before.free_pages,
         busy.free_pages, after.free_pages);
  printf(1,"PASS cachetest\n");
  exit();
}
