// HXHookSymbols.c - LC_SYMTAB and shared-cache local symbol lookup.
#include "HXHookSymbols.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/nlist.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif

extern const void *_dyld_get_shared_cache_range(size_t *length);

int hx_image_index(const void *header) {
    if (!header) return -1;
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++)
        if ((const void *)_dyld_get_image_header(i) == header) return (int)i;
    return -1;
}

typedef struct {
    const struct mach_header_64 *mh;
    intptr_t slide;
    const struct symtab_command *symtab;
    const struct segment_command_64 *linkedit;
    const struct section_64 *sections[256];  // n_sect is 1-based
    unsigned nsections;
} hx_image;

static int load_image(uint32_t index, hx_image *img) {
    memset(img, 0, sizeof *img);
    img->mh = (const struct mach_header_64 *)_dyld_get_image_header(index);
    if (!img->mh || img->mh->magic != MH_MAGIC_64) return -1;
    img->slide = _dyld_get_image_vmaddr_slide(index);
    const uint8_t *p = (const uint8_t *)(img->mh + 1);
    for (uint32_t i = 0; i < img->mh->ncmds; i++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_SYMTAB) {
            img->symtab = (const struct symtab_command *)lc;
        } else if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *seg = (const struct segment_command_64 *)lc;
            if (!strcmp(seg->segname, SEG_LINKEDIT)) img->linkedit = seg;
            const struct section_64 *sect = (const struct section_64 *)(seg + 1);
            for (uint32_t s = 0; s < seg->nsects && img->nsections < 255; s++)
                img->sections[++img->nsections] = &sect[s];
        }
        p += lc->cmdsize;
    }
    return 0;
}

static void *callable(const hx_image *img, const struct nlist_64 *sym, intptr_t slide) {
    uint64_t address = sym->n_value + (uint64_t)slide;
#if __has_feature(ptrauth_calls)
    if (sym->n_sect && sym->n_sect <= img->nsections &&
        (img->sections[sym->n_sect]->flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS)))
        return ptrauth_sign_unauthenticated((void *)address, ptrauth_key_asia, 0);
#else
    (void)img;
#endif
    return (void *)(uintptr_t)address;
}

// 2 = exact spelling, 1 = equal after dropping one leading '_' on each side.
static int name_match(const char *candidate, const char *want) {
    if (!strcmp(candidate, want)) return 2;
    const char *a = candidate[0] == '_' ? candidate + 1 : candidate;
    const char *b = want[0] == '_' ? want + 1 : want;
    return strcmp(a, b) == 0;
}

static int defined(const struct nlist_64 *sym) {
    return !(sym->n_type & N_STAB) && (sym->n_type & N_TYPE) == N_SECT;
}

static void *scan(const hx_image *img, const struct nlist_64 *syms, uint32_t nsyms,
                  const char *strings, uint64_t strsize, const char *name, intptr_t slide) {
    const struct nlist_64 *loose = NULL;
    for (uint32_t i = 0; i < nsyms; i++) {
        const struct nlist_64 *sym = &syms[i];
        if (!defined(sym) || !sym->n_un.n_strx || sym->n_un.n_strx >= strsize) continue;
        int m = name_match(strings + sym->n_un.n_strx, name);
        if (m == 2) return callable(img, sym, slide);
        if (m && !loose) loose = sym;
    }
    return loose ? callable(img, loose, slide) : NULL;
}

static void *symtab_lookup(const hx_image *img, const char *name) {
    const struct symtab_command *st = img->symtab;
    const struct segment_command_64 *le = img->linkedit;
    if (!st || !le || !st->nsyms) return NULL;
    uint64_t lo = le->fileoff, hi = le->fileoff + le->filesize;
    if (st->symoff < lo || st->symoff + (uint64_t)st->nsyms * sizeof(struct nlist_64) > hi ||
        st->stroff < lo || (uint64_t)st->stroff + st->strsize > hi)
        return NULL;
    uintptr_t base = (uintptr_t)(le->vmaddr + (uint64_t)img->slide - le->fileoff);
    return scan(img, (const struct nlist_64 *)(base + st->symoff), st->nsyms,
                (const char *)(base + st->stroff), st->strsize, name, img->slide);
}

#pragma mark - shared cache local symbols

#define MH_DYLIB_IN_CACHE_FLAG 0x80000000u

typedef struct {
    uint32_t nlistOffset, nlistCount, stringsOffset, stringsSize, entriesOffset, entriesCount;
} hx_local_info;

static const char *cache_path(char *buffer, size_t size) {
    const char *(*path)(void) = (const char *(*)(void))dlsym(RTLD_DEFAULT, "dyld_shared_cache_file_path");
    const char *p = path ? path() : NULL;
#if __has_feature(ptrauth_calls)
    if (!p) p = "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64e";
#else
    if (!p) p = "/System/Library/Caches/com.apple.dyld/dyld_shared_cache_arm64";
#endif
    if (strlen(p) >= size) return NULL;
    strcpy(buffer, p);
    return buffer;
}

static void *cache_local_lookup(const hx_image *img, const char *name) {
    if (!(img->mh->flags & MH_DYLIB_IN_CACHE_FLAG)) return NULL;
    size_t cacheLength = 0;
    const uint8_t *cache = _dyld_get_shared_cache_range(&cacheLength);
    if (!cache || memcmp(cache, "dyld_v1", 7)) return NULL;
    uint32_t mappingOffset;
    memcpy(&mappingOffset, cache + 0x10, 4);
    uint64_t unslidBase, localOffset;
    memcpy(&unslidBase, cache + mappingOffset, 8);  // mappings[0].address
    memcpy(&localOffset, cache + 0x48, 8);
    if ((uintptr_t)img->mh < (uintptr_t)cache || (uintptr_t)img->mh >= (uintptr_t)cache + cacheLength)
        return NULL;

    // Local symbols are either in the main cache file or (iOS 15+) in a
    // separate .symbols file whose UUID the main header records at 0x190.
    char path[1024];
    if (!cache_path(path, sizeof path - 8)) return NULL;
    const uint8_t *wantUUID = cache + 0x58;
    if (!localOffset) {
        if (mappingOffset < 0x1A0) return NULL;
        strcat(path, ".symbols");
        wantUUID = cache + 0x190;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    void *result = NULL;
    uint8_t header[0x200];
    if (pread(fd, header, sizeof header, 0) != (ssize_t)sizeof header ||
        memcmp(header, "dyld_v1", 7) || memcmp(header + 0x58, wantUUID, 16)) {
        close(fd);
        return NULL;
    }
    uint32_t fileMappingOffset;
    uint64_t lso, lss;
    memcpy(&fileMappingOffset, header + 0x10, 4);
    memcpy(&lso, header + 0x48, 8);
    memcpy(&lss, header + 0x50, 8);
    off_t pageOffset = (off_t)(lso & ~(uint64_t)(getpagesize() - 1));
    size_t mapLength = (size_t)(lss + (lso - (uint64_t)pageOffset));
    if (!lso || !lss) { close(fd); return NULL; }
    uint8_t *map = mmap(NULL, mapLength, PROT_READ, MAP_PRIVATE, fd, pageOffset);
    close(fd);
    if (map == MAP_FAILED) return NULL;
    const uint8_t *region = map + (lso - (uint64_t)pageOffset);
    hx_local_info info;
    memcpy(&info, region, sizeof info);
    uint64_t imageOffset = (uint64_t)(uintptr_t)img->mh - (uint64_t)img->slide - unslidBase;
    int wide = fileMappingOffset >= 0x190;  // dyld_cache_local_symbols_entry_64
    size_t entrySize = wide ? 16 : 12;
    if ((uint64_t)info.entriesOffset + (uint64_t)info.entriesCount * entrySize > lss ||
        (uint64_t)info.nlistOffset + (uint64_t)info.nlistCount * sizeof(struct nlist_64) > lss ||
        (uint64_t)info.stringsOffset + info.stringsSize > lss)
        goto out;
    for (uint32_t i = 0; i < info.entriesCount; i++) {
        const uint8_t *e = region + info.entriesOffset + i * entrySize;
        uint64_t dylibOffset = 0;
        uint32_t start, count;
        if (wide) {
            memcpy(&dylibOffset, e, 8);
            memcpy(&start, e + 8, 4);
            memcpy(&count, e + 12, 4);
        } else {
            uint32_t off32;
            memcpy(&off32, e, 4);
            dylibOffset = off32;
            memcpy(&start, e + 4, 4);
            memcpy(&count, e + 8, 4);
        }
        if (dylibOffset != imageOffset) continue;
        if ((uint64_t)start + count > info.nlistCount) break;
        result = scan(img, (const struct nlist_64 *)(region + info.nlistOffset) + start, count,
                      (const char *)region + info.stringsOffset, info.stringsSize, name, img->slide);
        break;
    }
out:
    munmap(map, mapLength);
    return result;
}

void *hx_find_symbol_in_image(uint32_t index, const char *name, int useCacheLocals) {
    hx_image img;
    if (!name || !*name || load_image(index, &img)) return NULL;
    void *found = symtab_lookup(&img, name);
    if (!found && useCacheLocals) found = cache_local_lookup(&img, name);
    return found;
}
