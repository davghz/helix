// Public Substrate ABI. Function hooks require a qualified external writer.
#include "HelixSubstrate.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <mach-o/nlist.h>
#include <mach-o/loader.h>
#include <mach/vm_region.h>
#include <mach/vm_map.h>
#include <sys/mman.h>
#include <pthread.h>
#include <objc/runtime.h>

#pragma mark - image + symbol lookup

void *MSGetImageByName(const char *path) {
    if (!path) return NULL;
    // exact path match against loaded images
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *name = _dyld_get_image_name(i);
        if (name && strcmp(name, path) == 0)
            return (void *)_dyld_get_image_header(i);
    }
    // fall back to substring (callers often pass a framework basename)
    for (uint32_t i = 0; i < n; i++) {
        const char *name = _dyld_get_image_name(i);
        if (name && strstr(name, path))
            return (void *)_dyld_get_image_header(i);
    }
    // and finally a real dlopen, which also covers not-yet-loaded libraries
    void *h = dlopen(path, RTLD_LAZY);
    if (h) {
        Dl_info info;
        if (dladdr(h, &info) && info.dli_fbase) return (void *)info.dli_fbase;
    }
    return NULL;
}

static struct nlist_64 *hx_find_symtab(const struct mach_header_64 *hdr,
                                       const char **strtab_out,
                                       uint32_t *strsize_out) {
    const uint8_t *p = (const uint8_t *)hdr + sizeof(struct mach_header_64);
    for (uint32_t i = 0; i < hdr->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) {
            const struct symtab_command *st = (const struct symtab_command *)lc;
            *strtab_out = (const char *)((const uint8_t *)hdr + st->stroff);
            *strsize_out = st->strsize;
            return (struct nlist_64 *)((uint8_t *)hdr + st->symoff);
        }
        p += lc->cmdsize;
    }
    return NULL;
}

void *MSFindSymbol(void *image, const char *name) {
    const struct mach_header_64 *hdr = (const struct mach_header_64 *)image;
    if (!hdr || !name) return NULL;

    // handles "Framework.Class" and "__Z..." and "_symbol" alike
    if (strchr(name, '.') && hdr->filetype != MH_DYLIB) {
        // Class.method style: resolve through the objc runtime
        char cls[256];
        const char *dot = strchr(name, '.');
        size_t len = (size_t)(dot - name);
        if (len >= sizeof cls) len = sizeof cls - 1;
        memcpy(cls, name, len);
        cls[len] = 0;
        Class c = objc_getClass(cls);
        if (c) return (void *)c;
    }

    const char *strtab = NULL;
    uint32_t strsize = 0;
    struct nlist_64 *sym = hx_find_symtab(hdr, &strtab, &strsize);
    if (!sym) {
        // stripped image: at least try the global namespace
        return dlsym(RTLD_DEFAULT, name);
    }

    const struct symtab_command *st = NULL;
    {
        const uint8_t *p = (const uint8_t *)hdr + sizeof(struct mach_header_64);
        for (uint32_t i = 0; i < hdr->ncmds; i++) {
            const struct load_command *lc = (const struct load_command *)p;
            if (lc->cmd == LC_SYMTAB) { st = (const struct symtab_command *)lc; break; }
            p += lc->cmdsize;
        }
    }
    if (!st) return dlsym(RTLD_DEFAULT, name);

    const char *want = (*name == '_') ? name + 1 : name;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        uint32_t strx = sym[i].n_un.n_strx;
        if (!strx || strx >= strsize) continue;
        const char *cand = strtab + strx;
        const char *c = (*cand == '_') ? cand + 1 : cand;
        if (strcmp(c, want) == 0) {
            if (sym[i].n_type & N_STAB) continue;
            return (void *)(uintptr_t)sym[i].n_value;
        }
    }
    return dlsym(RTLD_DEFAULT, name);
}

// The legacy void ABI has no status return. Leave the original unavailable
// until a supported writer can perform the operation and supply it.
void MSHookFunction(void *symbol, void *replace, void **result) {
    (void)symbol;
    (void)replace;
    if (result) *result = NULL;
    errno = ENOTSUP;
}

#pragma mark - objc method hooking

void MSHookMessageEx(Class cls, SEL sel, IMP imp, IMP *result) {
    if (!cls || !sel || !imp) {
        if (result) *result = NULL;
        return;
    }
    Method m = class_getInstanceMethod(cls, sel);
    if (m) {
        IMP old = method_getImplementation(m);
        if (result) *result = old;
        class_replaceMethod(cls, sel, imp, method_getTypeEncoding(m));
        return;
    }
    // class method
    Method cm = class_getClassMethod(cls, sel);
    if (cm) {
        IMP old = method_getImplementation(cm);
        if (result) *result = old;
        class_replaceMethod(object_getClass((id)cls), sel, imp, method_getTypeEncoding(cm));
        return;
    }
    // not implemented yet: install it so the hook still takes effect if the
    // method appears later, and report NULL as the original
    if (result) *result = NULL;
    class_addMethod(cls, sel, imp, "v@:");
}

void MSHookClassPair(Class target, Class hook, Class base) {
    (void)base;
    if (!target || !hook) return;
    unsigned int n = 0;
    Method *methods = class_copyMethodList(hook, &n);
    for (unsigned int i = 0; i < n; i++) {
        SEL sel = method_getName(methods[i]);
        IMP imp = method_getImplementation(methods[i]);
        MSHookMessageEx(target, sel, imp, NULL);
    }
    free(methods);
}
