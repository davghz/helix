// fh.c: minimal fishhook-style rebinding over every loaded image (lazy + non-lazy pointer sections via indirect symtab)
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <string.h>
#include <stdint.h>
static int rebind_image(const struct mach_header_64 *h, intptr_t slide, const char *name, void *repl, void **orig) {
  const struct load_command *lc = (void *)(h + 1); const struct segment_command_64 *le = 0; const struct symtab_command *st = 0; const struct dysymtab_command *dy = 0;
  for (uint32_t i = 0; i < h->ncmds; i++, lc = (void *)((char *)lc + lc->cmdsize)) {
    if (lc->cmd == LC_SEGMENT_64 && !strcmp(((struct segment_command_64 *)lc)->segname, "__LINKEDIT")) le = (void *)lc;
    if (lc->cmd == LC_SYMTAB) st = (void *)lc; if (lc->cmd == LC_DYSYMTAB) dy = (void *)lc; }
  if (!le || !st || !dy || !dy->nindirectsyms) return 0;
  uintptr_t base = slide + le->vmaddr - le->fileoff;
  struct nlist_64 *syms = (void *)(base + st->symoff); char *strs = (char *)(base + st->stroff); uint32_t *ind = (uint32_t *)(base + dy->indirectsymoff);
  int n = 0; lc = (void *)(h + 1);
  for (uint32_t i = 0; i < h->ncmds; i++, lc = (void *)((char *)lc + lc->cmdsize)) {
    if (lc->cmd != LC_SEGMENT_64) continue; const struct segment_command_64 *sg = (void *)lc; const struct section_64 *s = (void *)(sg + 1);
    for (uint32_t j = 0; j < sg->nsects; j++) {
      uint32_t t = s[j].flags & SECTION_TYPE; if (t != S_LAZY_SYMBOL_POINTERS && t != S_NON_LAZY_SYMBOL_POINTERS) continue;
      void **slots = (void **)(slide + s[j].addr);
      for (uint64_t k = 0; k < s[j].size / 8; k++) {
        uint32_t si = ind[s[j].reserved1 + k]; if (si & (INDIRECT_SYMBOL_ABS | INDIRECT_SYMBOL_LOCAL)) continue;
        const char *sn = strs + syms[si].n_un.n_strx; if (sn[0] != '_' || strcmp(sn + 1, name)) continue;
        if (orig && !*orig && slots[k] != repl) *orig = slots[k];
        if (vm_protect(mach_task_self(), (vm_address_t)&slots[k] & ~(vm_page_size - 1), vm_page_size, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY)) continue;
        slots[k] = repl; n++; } } }
  return n;
}
int hx_rebind_all(const char *name, void *repl, void **orig) {
  int n = 0; for (uint32_t i = 0; i < _dyld_image_count(); i++) n += rebind_image((void *)_dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i), name, repl, orig); return n;
}
