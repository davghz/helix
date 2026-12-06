// bl: follow BL targets from fopen (2 levels) and name them; shows whether libc reaches open via a GOT stub or direct branch
#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>
static void walk(uint32_t *p, int depth) {
  for (int k = 0; k < 300; k++) { uint32_t i = p[k];
    if ((i & 0xfc000000) == 0x94000000 || (i & 0xfc000000) == 0x14000000) { int64_t o = (int64_t)((int32_t)(i << 6)) >> 4; uint32_t *t = (uint32_t *)((char *)(p + k) + o);
      Dl_info d; dladdr(t, &d); printf("%*s%s %p -> %s (%s) first=%08x\n", depth * 2, "", (i >> 31) ? "BL" : "B", t, d.dli_sname ? d.dli_sname : "?", d.dli_fname ? d.dli_fname : "?", t[0]);
      if (depth < 1 && d.dli_sname && (i >> 31)) walk(t, depth + 1); }
    if (i == 0xd65f03c0) break; }
}
int main(void) { walk((uint32_t *)(uintptr_t)fopen, 0); }
