// hxinsert: append an LC_LOAD_DYLIB into header padding of a thin arm64 Mach-O, drop LC_CODE_SIGNATURE-agnostic (ldid re-signs)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <mach-o/loader.h>
int main(int c, char **v) {
  if (c < 4) { fprintf(stderr, "usage: hxinsert in out dylibpath\n"); return 2; }
  FILE *f = fopen(v[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
  unsigned char *b = malloc(n); fread(b, 1, n, f); fclose(f);
  struct mach_header_64 *h = (void *)b;
  if (h->magic != MH_MAGIC_64) { fprintf(stderr, "not thin 64\n"); return 1; }
  // find lowest section file offset = end of available padding
  uint64_t minoff = n; struct load_command *lc = (void *)(h + 1);
  for (uint32_t i = 0; i < h->ncmds; i++, lc = (void *)((char *)lc + lc->cmdsize)) {
    if (lc->cmd == LC_SEGMENT_64) { struct segment_command_64 *s = (void *)lc; struct section_64 *sec = (void *)(s + 1);
      for (uint32_t j = 0; j < s->nsects; j++) if (sec[j].offset && sec[j].offset < minoff) minoff = sec[j].offset; }
    if (lc->cmd == LC_LOAD_DYLIB && !strcmp((char *)lc + ((struct dylib_command *)lc)->dylib.name.offset, v[3])) { fprintf(stderr, "already present\n"); return 1; }
  }
  uint32_t end = sizeof(*h) + h->sizeofcmds, sz = (sizeof(struct dylib_command) + strlen(v[3]) + 1 + 7) & ~7;
  printf("ncmds=%u sizeofcmds=%u padding=%llu need=%u\n", h->ncmds, h->sizeofcmds, minoff - end, sz);
  if (end + sz > minoff) { fprintf(stderr, "no room\n"); return 1; }
  struct dylib_command *d = (void *)(b + end); memset(d, 0, sz);
  d->cmd = LC_LOAD_DYLIB; d->cmdsize = sz; d->dylib.name.offset = sizeof(*d);
  d->dylib.timestamp = 2; d->dylib.current_version = d->dylib.compatibility_version = 0x10000;
  strcpy((char *)(d + 1), v[3]); h->ncmds++; h->sizeofcmds += sz;
  f = fopen(v[2], "wb"); fwrite(b, 1, n, f); fclose(f); puts("ok"); return 0;
}
