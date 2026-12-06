// HXHookRebind.c - fishhook-style rebinding and __interpose application.
//
// Lock order: the dyld add-image callback may run with dyld's lock held, so
// it never takes the registry mutex (the registry is append-only and read
// lock-free) and only takes the writer lock, whose holders never call dyld.
#include "HXHookRebind.h"
#include "HXHook.h"
#include "HXHookPatch.h"

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/nlist.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#define HX_STRIP(p) ((uint64_t)ptrauth_strip((void *)(p), ptrauth_key_asia))
#else
#define HX_STRIP(p) ((uint64_t)(uintptr_t)(p))
#endif

#define HX_REBIND_MAX 1024
#define HX_REBIND_BATCH 64

typedef struct {
    char *symbol;           // with leading '_'
    uint64_t replacement;   // stripped
    void *replacementRaw;   // as given (signed on arm64e)
    uint64_t replacee;      // stripped address to match by value, or 0
    const void *exclude;    // image whose pointers are left alone, or NULL
} hx_rebind_entry;

static hx_rebind_entry gEntries[HX_REBIND_MAX];
static unsigned gEntryCount;  // published with release ordering
static pthread_mutex_t gRegistryLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t gCallbackOnce = PTHREAD_ONCE_INIT;

typedef struct {
    hx_write_op ops[HX_REBIND_BATCH];
    uint64_t values[HX_REBIND_BATCH];
    size_t count;
    int written;
} hx_batch;

static void flush(hx_batch *b) {
    if (!b->count) return;
    if (hx_patch_write(b->ops, b->count, NULL, HX_SUSPEND_NEVER) == HX_OK)
        b->written += (int)b->count;
    else {  // retry individually so one refused page does not drop the rest
        for (size_t i = 0; i < b->count; i++)
            if (hx_patch_write(&b->ops[i], 1, NULL, HX_SUSPEND_NEVER) == HX_OK) b->written++;
    }
    b->count = 0;
}

static int is_pointer_section(const struct section_64 *s) {
    uint32_t type = s->flags & SECTION_TYPE;
    return type == S_LAZY_SYMBOL_POINTERS || type == S_NON_LAZY_SYMBOL_POINTERS;
}

// Walks one image's symbol-pointer sections. If probe is non-NULL nothing is
// written: the first non-lazy slot bound to entries[0] (and not already
// redirected) is stored there instead.
static int rebind_image(const struct mach_header_64 *mh, intptr_t slide,
                        const hx_rebind_entry *entries, unsigned count, uint64_t *probe) {
    if (!mh || mh->magic != MH_MAGIC_64 || !count) return 0;
    const struct symtab_command *symtab = NULL;
    const struct dysymtab_command *dysymtab = NULL;
    const struct segment_command_64 *linkedit = NULL;
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) symtab = (const void *)lc;
        else if (lc->cmd == LC_DYSYMTAB) dysymtab = (const void *)lc;
        else if (lc->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)lc)->segname, SEG_LINKEDIT))
            linkedit = (const void *)lc;
        p += lc->cmdsize;
    }
    if (!symtab || !dysymtab || !linkedit || !dysymtab->nindirectsyms) return 0;
    uintptr_t base = (uintptr_t)(linkedit->vmaddr + (uint64_t)slide - linkedit->fileoff);
    const struct nlist_64 *syms = (const void *)(base + symtab->symoff);
    const char *strings = (const char *)(base + symtab->stroff);
    const uint32_t *indirect = (const uint32_t *)(base + dysymtab->indirectsymoff);

    hx_batch batch;
    batch.count = 0;
    batch.written = 0;
    p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++, p += ((const struct load_command *)p)->cmdsize) {
        const struct segment_command_64 *seg = (const void *)p;
        if (seg->cmd != LC_SEGMENT_64) continue;
        const struct section_64 *sect = (const struct section_64 *)(seg + 1);
        for (uint32_t s = 0; s < seg->nsects; s++) {
            if (!is_pointer_section(&sect[s])) continue;
#if __has_feature(ptrauth_calls)
            if (!strncmp(sect[s].sectname, "__auth", 6)) continue;  // address-diversified PAC slots
#endif
            int lazy = (sect[s].flags & SECTION_TYPE) == S_LAZY_SYMBOL_POINTERS;
            uint64_t *slots = (uint64_t *)(uintptr_t)(sect[s].addr + (uint64_t)slide);
            uint64_t nslots = sect[s].size / sizeof(uint64_t);
            for (uint64_t k = 0; k < nslots; k++) {
                uint64_t idx = (uint64_t)sect[s].reserved1 + k;
                if (idx >= dysymtab->nindirectsyms) break;
                uint32_t symIndex = indirect[idx];
                const char *name = NULL;
                if (!(symIndex & (INDIRECT_SYMBOL_ABS | INDIRECT_SYMBOL_LOCAL)) && symIndex < symtab->nsyms) {
                    uint32_t strx = syms[symIndex].n_un.n_strx;
                    if (strx && strx < symtab->strsize) name = strings + strx;
                }
                uint64_t value = HX_STRIP(slots[k]);
                for (unsigned e = 0; e < count; e++) {
                    const hx_rebind_entry *en = &entries[e];
                    if ((const void *)mh == en->exclude || value == en->replacement) continue;
                    int match = (name && !strcmp(name, en->symbol)) || (en->replacee && value == en->replacee);
                    if (!match) continue;
                    if (probe) {
                        if (!lazy && !*probe) *probe = value;
                        break;
                    }
                    if (batch.count == HX_REBIND_BATCH) flush(&batch);
                    batch.values[batch.count] = (uint64_t)(uintptr_t)en->replacementRaw;
                    batch.ops[batch.count] = (hx_write_op){ &slots[k], &batch.values[batch.count], 8, -1 };
                    batch.count++;
                    break;
                }
            }
        }
    }
    flush(&batch);
    return batch.written;
}

static void on_add_image(const struct mach_header *mh, intptr_t slide) {
    unsigned count = __atomic_load_n(&gEntryCount, __ATOMIC_ACQUIRE);
    if (count) rebind_image((const struct mach_header_64 *)mh, slide, gEntries, count, NULL);
}

static void register_callback(void) { _dyld_register_func_for_add_image(on_add_image); }

// Appends entries and applies them to every loaded image.
static int add_and_apply(hx_rebind_entry *fresh, unsigned n) {
    hx_patch_prepare();
    pthread_once(&gCallbackOnce, register_callback);  // replays with an empty registry: no-op
    pthread_mutex_lock(&gRegistryLock);
    unsigned start = gEntryCount;
    if (start + n > HX_REBIND_MAX) {
        pthread_mutex_unlock(&gRegistryLock);
        return -1;
    }
    memcpy(&gEntries[start], fresh, n * sizeof *fresh);
    __atomic_store_n(&gEntryCount, start + n, __ATOMIC_RELEASE);
    int total = 0;
    uint32_t images = _dyld_image_count();
    for (uint32_t i = 0; i < images; i++)
        total += rebind_image((const struct mach_header_64 *)_dyld_get_image_header(i),
                              _dyld_get_image_vmaddr_slide(i), &gEntries[start], n, NULL);
    pthread_mutex_unlock(&gRegistryLock);
    return total;
}

static char *underscored(const char *name) {
    size_t len = strlen(name);
    char *s = malloc(len + 2);
    if (!s) return NULL;
    s[0] = '_';
    memcpy(s + 1, name, len + 1);
    return s;
}

int HXRebindSymbols(struct hx_rebinding *rebindings, size_t count) {
    if (!rebindings || !count || count > HX_REBIND_MAX) return -1;
    hx_rebind_entry *fresh = calloc(count, sizeof *fresh);
    if (!fresh) return -1;
    unsigned n = 0;
    for (size_t i = 0; i < count; i++) {
        if (!rebindings[i].name || !*rebindings[i].name || !rebindings[i].replacement) continue;
        hx_rebind_entry *e = &fresh[n];
        e->symbol = underscored(rebindings[i].name);
        if (!e->symbol) continue;
        e->replacementRaw = rebindings[i].replacement;
        e->replacement = HX_STRIP(rebindings[i].replacement);
        if (rebindings[i].replaced) {
            // The previous binding: an already-bound non-lazy slot (so chains
            // of rebinds call each other), else the exported definition.
            uint64_t previous = 0;
            uint32_t images = _dyld_image_count();
            for (uint32_t k = 0; k < images && !previous; k++)
                rebind_image((const struct mach_header_64 *)_dyld_get_image_header(k),
                             _dyld_get_image_vmaddr_slide(k), e, 1, &previous);
            void *original = previous ? (void *)(uintptr_t)previous : dlsym(RTLD_DEFAULT, rebindings[i].name);
#if __has_feature(ptrauth_calls)
            if (original) original = ptrauth_sign_unauthenticated(ptrauth_strip(original, ptrauth_key_asia), ptrauth_key_asia, 0);
#endif
            *rebindings[i].replaced = original;
        }
        n++;
    }
    int total = n ? add_and_apply(fresh, n) : 0;
    free(fresh);
    return total;
}

int hx_apply_interpose(const struct mach_header_64 *mh) {
    uint32_t images = _dyld_image_count();
    intptr_t slide = 0;
    int found = 0;
    for (uint32_t i = 0; i < images && !found; i++) {
        if ((const void *)_dyld_get_image_header(i) == (const void *)mh) {
            slide = _dyld_get_image_vmaddr_slide(i);
            found = 1;
        }
    }
    if (!found || mh->magic != MH_MAGIC_64) return -1;
    const struct section_64 *section = NULL;
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds && !section; i++, p += ((const struct load_command *)p)->cmdsize) {
        const struct segment_command_64 *seg = (const void *)p;
        if (seg->cmd != LC_SEGMENT_64) continue;
        const struct section_64 *sect = (const struct section_64 *)(seg + 1);
        for (uint32_t s = 0; s < seg->nsects; s++)
            if (!strncmp(sect[s].sectname, "__interpose", 16) &&
                (!strncmp(seg->segname, "__DATA", 6) || !strncmp(seg->segname, "__AUTH", 6)))
                section = &sect[s];
    }
    if (!section) return 0;
    const struct { void *replacement; void *replacee; } *tuples =
        (const void *)(uintptr_t)(section->addr + (uint64_t)slide);
    size_t ntuples = section->size / sizeof *tuples;
    if (!ntuples || ntuples > HX_REBIND_MAX) return ntuples ? -1 : 0;
    hx_rebind_entry *fresh = calloc(ntuples, sizeof *fresh);
    if (!fresh) return -1;
    unsigned n = 0;
    for (size_t i = 0; i < ntuples; i++) {
        if (!tuples[i].replacement || !tuples[i].replacee) continue;
        hx_rebind_entry *e = &fresh[n];
        Dl_info info;
        uint64_t replacee = HX_STRIP(tuples[i].replacee);
        // Match by bound value always; also by name so still-lazy slots are caught.
        if (dladdr((void *)(uintptr_t)replacee, &info) && info.dli_sname &&
            HX_STRIP(info.dli_saddr) == replacee)
            e->symbol = underscored(info.dli_sname);
        else
            e->symbol = strdup("");
        if (!e->symbol) continue;
        e->replacementRaw = tuples[i].replacement;
        e->replacement = HX_STRIP(tuples[i].replacement);
        e->replacee = replacee;
        e->exclude = mh;
        n++;
    }
    int total = n ? add_and_apply(fresh, n) : 0;
    free(fresh);
    if (total >= 0) hx_hook_log("interpose: %u tuples from %p, %d slots rewritten", n, (const void *)mh, total);
    return total;
}
