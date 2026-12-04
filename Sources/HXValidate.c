#include "HXValidate.h"

#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { maxSlices = 64, maxCommandBytes = 4 * 1024 * 1024 };

typedef struct {
    uint64_t start, size;
    cpu_type_t cpu;
    cpu_subtype_t subtype;
} Slice;

typedef struct {
    int fd;
    int error;  /* I/O failure or an EOF inconsistent with the initial fstat */
} ImageFile;

static int readAt(ImageFile *file, void *buf, size_t len, uint64_t offset) {
    char *p = buf;
    while (len) {
        ssize_t n = pread(file->fd, p, len, (off_t)offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            file->error = n < 0 ? errno : ESTALE;
            return 0;
        }
        p += n;
        offset += n;
        len -= n;
    }
    return 1;
}

int hxSameFile(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
           a->st_ctimespec.tv_sec == b->st_ctimespec.tv_sec &&
           a->st_ctimespec.tv_nsec == b->st_ctimespec.tv_nsec &&
           a->st_mtimespec.tv_sec == b->st_mtimespec.tv_sec &&
           a->st_mtimespec.tv_nsec == b->st_mtimespec.tv_nsec;
}

static int preference(cpu_type_t cpu, cpu_subtype_t subtype) {
    if (cpu != CPU_TYPE_ARM64) return 0;
    const struct mach_header *host = _dyld_get_image_header(0);
    if (!host || host->cputype != CPU_TYPE_ARM64) return 0;
    if ((subtype & ~CPU_SUBTYPE_MASK) == CPU_SUBTYPE_ARM64E &&
        subtype == host->cpusubtype) return 3;
    if (subtype == CPU_SUBTYPE_ARM64_V8) return 2;
    return subtype == CPU_SUBTYPE_ARM64_ALL;
}

static uint32_t field32(uint32_t v, int swap) { return swap ? OSSwapInt32(v) : v; }
static uint64_t field64(uint64_t v, int swap) { return swap ? OSSwapInt64(v) : v; }

static const char *selectSlice(ImageFile *file, uint64_t total, Slice *slice) {
    struct fat_header head;
    if (total < sizeof head || !readAt(file, &head, sizeof head, 0)) return "truncated Mach-O header";
    if (head.magic == MH_MAGIC_64) {
        *slice = (Slice){.size = total};
        return NULL;
    }
    int wide = head.magic == FAT_CIGAM_64 || head.magic == FAT_MAGIC_64;
    int swap = head.magic == FAT_CIGAM_64 || head.magic == FAT_CIGAM;
    if (!wide && !swap && head.magic != FAT_MAGIC) return "unrecognized Mach-O magic";
    uint32_t count = field32(head.nfat_arch, swap);
    size_t stride = wide ? sizeof(struct fat_arch_64) : sizeof(struct fat_arch);
    uint64_t end = sizeof head + (uint64_t)count * stride;
    if (!count || count > maxSlices || end > total) return "invalid fat architecture table";
    Slice seen[maxSlices];
    int best = 0;
    for (uint32_t i = 0; i < count; ++i) {
        union { struct fat_arch narrow; struct fat_arch_64 wide; } arch;
        if (!readAt(file, &arch, stride, sizeof head + i * stride)) return "truncated fat architecture";
        Slice s;
        uint32_t align;
        if (wide) {
            s.cpu = field32(arch.wide.cputype, swap);
            s.subtype = field32(arch.wide.cpusubtype, swap);
            s.start = field64(arch.wide.offset, swap);
            s.size = field64(arch.wide.size, swap);
            align = field32(arch.wide.align, swap);
            if (arch.wide.reserved) return "invalid fat architecture reserved field";
        } else {
            s.cpu = field32(arch.narrow.cputype, swap);
            s.subtype = field32(arch.narrow.cpusubtype, swap);
            s.start = field32(arch.narrow.offset, swap);
            s.size = field32(arch.narrow.size, swap);
            align = field32(arch.narrow.align, swap);
        }
        if (!s.size || s.start < end || s.start > total || s.size > total - s.start ||
            align >= 63 || s.start % (UINT64_C(1) << align)) return "invalid fat slice bounds";
        for (uint32_t j = 0; j < i; ++j) {
            if (s.start < seen[j].start + seen[j].size && seen[j].start < s.start + s.size)
                return "overlapping fat slices";
            if (s.cpu == seen[j].cpu && s.subtype == seen[j].subtype) return "duplicate fat architecture";
        }
        seen[i] = s;
        int rank = preference(s.cpu, s.subtype);
        if (rank > best) { best = rank; *slice = s; }
    }
    return best ? NULL : "no compatible arm64 slice";
}

static int dylibCommand(uint32_t cmd) {
    return cmd == LC_ID_DYLIB || cmd == LC_LOAD_DYLIB || cmd == LC_LOAD_WEAK_DYLIB ||
           cmd == LC_REEXPORT_DYLIB || cmd == LC_LOAD_UPWARD_DYLIB || cmd == LC_LAZY_LOAD_DYLIB;
}

static const char *inspectCommands(const unsigned char *commands, const struct mach_header_64 *h,
                                   HXMachO *info) {
    size_t off = 0;
    int haveUUID = 0;
    for (uint32_t i = 0; i < h->ncmds; ++i) {
        size_t left = h->sizeofcmds - off;
        if (left < sizeof(struct load_command)) return "truncated load command";
        const struct load_command *lc = (const void *)(commands + off);
        if (lc->cmdsize < sizeof *lc || lc->cmdsize > left || lc->cmdsize % 8)
            return "invalid load command bounds";
        if (dylibCommand(lc->cmd)) {
            const struct dylib_command *d = (const void *)lc;
            if (lc->cmdsize < sizeof *d || d->dylib.name.offset < sizeof *d ||
                d->dylib.name.offset >= lc->cmdsize) return "invalid dylib name offset";
            const char *name = (const char *)lc + d->dylib.name.offset;
            const char *end = memchr(name, 0, lc->cmdsize - d->dylib.name.offset);
            if (!end || end == name || end - name >= PATH_MAX) return "invalid dylib name";
            if (lc->cmd == LC_ID_DYLIB) {
                if (info->installName[0]) return "duplicate install name";
                memcpy(info->installName, name, (size_t)(end - name) + 1);
            }
        } else if (lc->cmd == LC_UUID) {
            if (lc->cmdsize != sizeof(struct uuid_command) || haveUUID) return "invalid Mach-O UUID command";
            memcpy(info->uuid, ((const struct uuid_command *)lc)->uuid, sizeof info->uuid);
            haveUUID = 1;
        }
        off += lc->cmdsize;
    }
    if (off != h->sizeofcmds) return "load command count mismatch";
    return info->installName[0] ? NULL : "missing install name";
}

static const char *inspectSlice(ImageFile *file, const Slice *s, HXMachO *info) {
    struct mach_header_64 h;
    if (s->size < sizeof h || !readAt(file, &h, sizeof h, s->start)) return "truncated Mach-O header";
    if (h.magic != MH_MAGIC_64) return "expected native 64-bit slice";
    if (!preference(h.cputype, h.cpusubtype)) return "incompatible CPU or subtype";
    if (s->start && (s->cpu != h.cputype || s->subtype != h.cpusubtype))
        return "fat architecture does not match slice";
    if (h.filetype != MH_DYLIB) return "file type is not MH_DYLIB";
    if (!h.ncmds || h.sizeofcmds > s->size - sizeof h || h.sizeofcmds > maxCommandBytes ||
        h.ncmds > h.sizeofcmds / sizeof(struct load_command)) return "invalid load command area";
    unsigned char *commands = malloc(h.sizeofcmds);
    if (!commands) {
        file->error = ENOMEM;
        return "cannot allocate load commands";
    }
    const char *issue = "truncated load command area";
    if (readAt(file, commands, h.sizeofcmds, s->start + sizeof h))
        issue = inspectCommands(commands, &h, info);
    free(commands);
    return issue;
}

static const char *digestFile(ImageFile *file, uint64_t total, uint8_t *result) {
    CC_SHA256_CTX hash;
    CC_SHA256_Init(&hash);
    unsigned char buf[16384];
    for (uint64_t pos = 0; pos < total;) {
        size_t n = total - pos > sizeof buf ? sizeof buf : (size_t)(total - pos);
        if (!readAt(file, buf, n, pos)) return "cannot read content for digest";
        CC_SHA256_Update(&hash, buf, (CC_LONG)n);
        pos += n;
    }
    CC_SHA256_Final(result, &hash);
    return NULL;
}

int hxValidate(const char *path, HXMachO *info, const char **reason) {
    if (!info || !path) {
        if (reason) *reason = "missing validation input";
        return 0;
    }
    *info = (HXMachO){0};
    ImageFile file = {.fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC)};
    const char *issue = NULL;
    if (file.fd < 0) {
        file.error = errno;
        issue = "cannot open partner";
    } else {
        if (fstat(file.fd, &info->identity)) {
            file.error = errno;
            issue = "cannot stat partner";
        } else if (!S_ISREG(info->identity.st_mode)) {
            issue = "partner is not a regular file";
        } else {
            Slice s;
            uint64_t total = (uint64_t)info->identity.st_size;
            issue = selectSlice(&file, total, &s);
            if (!issue) issue = inspectSlice(&file, &s, info);
            static const uint8_t zero[16] = {0};
            if (!issue && !memcmp(info->uuid, zero, sizeof zero))
                issue = digestFile(&file, total, info->digest);
            struct stat after;
            if (fstat(file.fd, &after)) {
                file.error = errno;
                issue = "cannot recheck partner";
            } else if (!hxSameFile(&after, &info->identity)) {
                file.error = ESTALE;
                issue = "partner changed during validation";
            }
        }
        if (close(file.fd)) {
            file.error = errno;
            issue = "cannot close partner";
        }
    }
    if (reason) *reason = issue;
    if (file.error) { errno = file.error; return -1; }
    return issue == NULL;
}
