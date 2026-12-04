#include "HXDiscover.h"
#include "HXValidate.h"

#include <errno.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static void check(const char *name, int ok) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) ++failures;
}

static void setup(int ok, const char *label) {
    if (!ok) { perror(label); exit(2); }
}

static void file(const char *name, const void *data, size_t size) {
    FILE *f = fopen(name, "wb");
    setup(f != NULL, name);
    setup(fwrite(data, 1, size, f) == size, name);
    setup(fclose(f) == 0, name);
    setup(chmod(name, 0600) == 0, name);
}

static unsigned char *readFixture(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    setup(f != NULL, path);
    struct stat st;
    setup(!fstat(fileno(f), &st) && st.st_size >= (off_t)sizeof(struct mach_header_64), path);
    *size = (size_t)st.st_size;
    unsigned char *bytes = malloc(*size);
    setup(bytes != NULL, "readFixture");
    setup(fread(bytes, 1, *size, f) == *size && !fclose(f), path);
    return bytes;
}

static void rejected(const char *label, const void *data, size_t size) {
    file("image", data, size);
    HXMachO info;
    const char *reason = NULL;
    check(label, hxValidate("image", &info, &reason) == 0 && reason && *reason);
}

static void validate(const char *path) {
    HXMachO info;
    const char *reason;
    int missing = hxValidate("missing", &info, &reason);
    check("vanished candidate fails whole preparation", missing == -1 && errno == ENOENT && reason);
    int valid = hxValidate(path, &info, &reason) == 1;
    check("signed arm64 dylib has an install name and build identity", valid &&
          info.installName[0] && (memcmp(info.uuid, (uint8_t[16]){0}, 16) ||
                                  memcmp(info.digest, (uint8_t[32]){0}, 32)));
    size_t size;
    unsigned char *bytes = readFixture(path, &size);
    unsigned char *copy = malloc(size);
    setup(copy != NULL, "malloc");
    memcpy(copy, bytes, size);
    struct mach_header_64 *h = (void *)copy;
    const struct mach_header_64 *original = (const void *)bytes;
    setup(h->magic == MH_MAGIC_64, "fixture requires a thin arm64 image");

    rejected("four-byte Mach-O prefix rejected", copy, 4);
    h->cputype = CPU_TYPE_X86_64;
    rejected("wrong CPU rejected", copy, size);
    h->cputype = CPU_TYPE_ARM64;
    h->cpusubtype = 0x123456;
    rejected("unsupported arm64 subtype rejected", copy, size);
    h->cpusubtype = original->cpusubtype;
    h->filetype = MH_EXECUTE;
    rejected("arm64 executable rejected", copy, size);
    h->filetype = MH_DYLIB;

    struct load_command *lc = (void *)(h + 1);
    lc->cmdsize = UINT32_MAX;
    rejected("load command extending beyond slice rejected", copy, size);
    memcpy(copy, bytes, size);
    for (uint32_t i = 0; i < h->ncmds; ++i) {
        if (lc->cmd == LC_ID_DYLIB) break;
        lc = (void *)((unsigned char *)lc + lc->cmdsize);
    }
    setup((unsigned char *)lc < copy + sizeof *h + h->sizeofcmds, "fixture install name");
    lc->cmd = LC_LOAD_DYLIB;
    rejected("missing install name rejected", copy, size);
    lc->cmd = LC_ID_DYLIB;
    ((struct dylib_command *)lc)->dylib.name.offset = lc->cmdsize;
    rejected("out-of-bounds install name rejected", copy, size);
    memcpy(copy, bytes, size);
    lc = (void *)(h + 1);
    for (uint32_t i = 0; i < h->ncmds; ++i) {
        if (lc->cmd == LC_UUID) lc->cmd = 0;
        lc = (void *)((unsigned char *)lc + lc->cmdsize);
    }
    file("image", copy, size);
    check("UUID-less image gets a content digest", hxValidate("image", &info, &reason) == 1 &&
          !memcmp(info.uuid, (uint8_t[16]){0}, 16) && memcmp(info.digest, (uint8_t[32]){0}, 32));
    free(copy);

    enum { start = 4096 };
    unsigned char *fat = calloc(1, start + size);
    setup(fat != NULL, "fat image");
    struct fat_header *fh = (void *)fat;
    *fh = (struct fat_header){OSSwapHostToBigInt32(FAT_MAGIC), OSSwapHostToBigInt32(1)};
    struct fat_arch *arch = (void *)(fh + 1);
    *arch = (struct fat_arch){OSSwapHostToBigInt32(CPU_TYPE_ARM64),
        OSSwapHostToBigInt32(original->cpusubtype), OSSwapHostToBigInt32(start),
        OSSwapHostToBigInt32((uint32_t)size), OSSwapHostToBigInt32(12)};
    memcpy(fat + start, bytes, size);
    file("image", fat, start + size);
    check("bounded fat arm64 slice accepted", hxValidate("image", &info, &reason) == 1);
    rejected("truncated fat table rejected", fat, sizeof *fh + 2);
    rejected("fat slice beyond end of file rejected", fat, start + size - 1);
    free(fat);
    free(bytes);
}

static const HXCandidate *named(const HXDiscovery *d, const char *stem) {
    for (size_t i = 0; i < d->count; ++i)
        if (!strcmp(stem, d->items[i].stem)) return &d->items[i];
    return NULL;
}

static void discover(void) {
    setup(!mkdir("first", 0700) && !mkdir("second", 0700), "tweak directories");
    setup(!symlink("first", "alias"), "root alias");
    file("first/Zeta.plist", "z", 1);
    file("first/Zeta.dylib", "Z", 1);
    HXDiscovery d;
    setup(!hxDiscover("first", "alias", &d), "aliased roots");
    check("two root spellings enumerate one plist", d.count == 1 && !d.items[0].filterIssue &&
          !d.items[0].partnerIssue && !strcmp(d.items[0].stem, "Zeta"));
    hxDiscoverFree(&d);
    file("second/Alpha.plist", "a", 1);
    file("second/Alpha", "A", 1);
    setup(!link("first/Zeta.plist", "second/Zeta.plist") &&
          !link("first/Zeta.dylib", "second/Zeta.dylib"), "hard link");
    setup(!hxDiscover("second", "first", &d), "union");
    check("distinct roots form a sorted union and hard-linked pairs collapse",
          d.count == 2 && !strcmp(d.items[0].stem, "Alpha") && !d.items[0].partnerIssue &&
          !strcmp(d.items[1].stem, "Zeta"));
    hxDiscoverFree(&d);
    setup(!unlink("second/Zeta.dylib"), "unlink fixture hard link");
    file("second/Zeta.dylib", "x", 1);
    setup(!hxDiscover("second", "first", &d), "conflicting roots");
    check("conflicting duplicate stem rejects both and names both plist paths",
          d.count == 3 && d.items[1].filterIssue && d.items[2].filterIssue &&
          strstr(d.items[1].filterIssue, "first/Zeta.plist") && strstr(d.items[1].filterIssue, "second/Zeta.plist"));
    hxDiscoverFree(&d);
    file("first/Escape.plist", "e", 1);
    file("outside", "x", 1);
    setup(!symlink("../outside", "first/Escape.dylib"), "escape");
    file("first/Allowed.plist", "a", 1);
    setup(!symlink("../second/Alpha", "first/Allowed.dylib"), "inside alias");
    file("first/Dangling.plist", "d", 1);
    setup(!symlink("absent", "first/Dangling.dylib"), "dangling");
    file("first/Dangling", "d", 1);
    file("first/Fifo.plist", "f", 1);
    setup(!mkfifo("first/Fifo.dylib", 0600), "fifo");
    file("first/Writable.plist", "w", 1);
    setup(!mkdir("first/nested", 0700), "nested");
    file("first/nested/binary", "w", 1);
    setup(!chmod("first/nested", 0777) && !symlink("nested/binary", "first/Writable.dylib"), "writable parent");
    setup(!hxDiscover("first", "second", &d), "partner checks");
    const HXCandidate *allowed = named(&d, "Allowed"), *escape = named(&d, "Escape"),
                      *dangling = named(&d, "Dangling"), *fifo = named(&d, "Fifo"),
                      *writable = named(&d, "Writable");
    check("in-root package alias records canonical partner", allowed && !allowed->partnerIssue &&
          strstr(allowed->partner, "/second/Alpha") && strstr(allowed->partnerEntry, "first/Allowed.dylib"));
    check("path escape rejected", escape && escape->partnerIssue);
    check("dangling preferred partner cannot select fallback", dangling && dangling->partnerIssue);
    check("nonregular partner rejected", fifo && fifo->partnerIssue);
    check("writable parent rejected", writable && writable->partnerIssue);
    hxDiscoverFree(&d);
    check("incomplete directory union yields zero candidates",
          hxDiscover("first", "outside", &d) < 0 && !d.count && !d.items);
}

int main(int argc, char **argv) {
    if (argc != 3) { fputs("usage: HXFilesTests EMPTY_DIRECTORY ABSOLUTE_FIXTURE_DYLIB\n", stderr); return 2; }
    setup(!chdir(argv[1]), "fixture directory");
    validate(argv[2]);
    discover();
    return failures ? 1 : 0;
}
