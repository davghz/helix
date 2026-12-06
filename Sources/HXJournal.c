#include <CoreFoundation/CoreFoundation.h>
#include "HXJournal.h"
#include "HXSpool.h"

#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <uuid/uuid.h>

typedef struct {
    bool accepted;
    uuid_t uuid;
} JournalEntry;

struct HXJournal {
    int dir, spool;
    pid_t pid;
    uint32_t active, nextIndex, count;
    uint64_t start, sequence;
    uuid_t boot, launch, epoch;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    bool stopped, incompleteIdentity;
    JournalEntry entries[];
};

static int syncDirectory(int dir) {
    if (!fsync(dir) || errno == EINVAL || errno == ENOTSUP) return 0;
    return -1;
}

static int closeWithError(int fd) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
}

// Sticky shared parent, private per-launch directory. Never chmod an existing
// entry, and reject a symlink at every directory opened under the state root.
static int directory(int parent, const char *name, mode_t mode, bool unique) {
    int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    int dir = -1;
    bool created = false;
    if (!unique) {
        dir = openat(parent, name, flags);
        if (dir < 0 && errno != ENOENT) return -1;
    }
    if (dir < 0) {
        created = !mkdirat(parent, name, 0700);
        if (!created && (unique || errno != EEXIST)) return -1;
        dir = openat(parent, name, flags);
    }
    if (dir < 0) return -1;
    // A root daemon must not leave mobile's shared state root or v3 root-owned.
    if (created && mode == 0755 && geteuid() == 0)
        (void)fchown(dir, HX_LOG_OWNER_UID, HX_LOG_OWNER_UID);
    if (created && (fchmod(dir, mode) || syncDirectory(dir))) return closeWithError(dir);
    struct stat st;
    if (fstat(dir, &st)) return closeWithError(dir);
    if ((st.st_mode & 0022) && !(mode == 01777 && (st.st_mode & S_ISVTX))) {
        errno = EPERM;
        return closeWithError(dir);
    }
    if (created && parent != AT_FDCWD && syncDirectory(parent))
        return closeWithError(dir);
    return dir;
}

// Remove one finished launch directory: only the files a journal writes.
static void removeLaunch(int flights, const char *name) {
    int dir = openat(flights, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return;
    DIR *listing = fdopendir(dir);
    if (!listing) { close(dir); return; }
    struct dirent *e;
    while ((e = readdir(listing)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) unlinkat(dirfd(listing), e->d_name, 0);
    closedir(listing);
    unlinkat(flights, name, AT_REMOVEDIR);
}

// Bound retention per writer identity. Each uid keeps at most
// HX_FLIGHTS_PER_UID launch directories; the oldest one of this uid is
// evicted before a new one is created. hx_attrib consumes mobile's sooner.
static void boundFlights(int flights) {
    int dup = fcntl(flights, F_DUPFD_CLOEXEC, 0);
    if (dup < 0) return;
    DIR *listing = fdopendir(dup);
    if (!listing) { close(dup); return; }
    uid_t self = geteuid();
    unsigned mine = 0;
    char oldest[NAME_MAX + 1] = "";
    struct timespec oldestTime = {0};
    struct dirent *e;
    while ((e = readdir(listing))) {
        if (e->d_name[0] == '.') continue;
        struct stat st;
        if (fstatat(flights, e->d_name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(st.st_mode) ||
            st.st_uid != self) continue;
        ++mine;
        if (!oldest[0] || st.st_mtimespec.tv_sec < oldestTime.tv_sec ||
            (st.st_mtimespec.tv_sec == oldestTime.tv_sec && st.st_mtimespec.tv_nsec < oldestTime.tv_nsec)) {
            strlcpy(oldest, e->d_name, sizeof oldest);
            oldestTime = st.st_mtimespec;
        }
    }
    closedir(listing);
    if (mine >= HX_FLIGHTS_PER_UID && oldest[0]) removeLaunch(flights, oldest);
}

static int openLaunchDirectory(const char *stateDir, const uuid_t launch) {
    int root = directory(AT_FDCWD, stateDir, 0755, false);
    if (root < 0) return -1;
    int v3 = directory(root, "v3", 0755, false);
    closeWithError(root);
    if (v3 < 0) return -1;
    int flights = directory(v3, "flights", 01777, false);
    closeWithError(v3);
    if (flights < 0) return -1;
    boundFlights(flights);
    uuid_string_t name;
    uuid_unparse_lower(launch, name);
    int dir = directory(flights, name, 0700, true);
    closeWithError(flights);
    return dir;
}

static int writeAll(int fd, const unsigned char *bytes, size_t len) {
    while (len) {
        ssize_t n = write(fd, bytes, len);
        if (n == -1 && errno == EINTR) continue;
        if (n <= 0) { if (!n) errno = EIO; return -1; }
        len -= (size_t)n;
        bytes += n;
    }
    return 0;
}

// Only the journal writer uses this launch directory. Publication is exclusive
// even when restarting after an incomplete filesystem operation.
static int immutableFile(int dir, const char *name, const void *data, size_t len) {
    const char *tmp = ".publishing";
    int fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    int rc = fchmod(fd, 0600);
    if (!rc) rc = writeAll(fd, data, len);
    if (!rc) rc = fsync(fd);
    if (rc) closeWithError(fd);
    else rc = close(fd);
    if (!rc) rc = renameatx_np(dir, tmp, dir, name, RENAME_EXCL);
    if (rc) {
        int saved = errno;
        unlinkat(dir, tmp, 0);
        errno = saved;
        return -1;
    }
    return syncDirectory(dir);
}

static void little(unsigned char *out, uint64_t val, size_t width) {
    for (size_t i = 0; i < width; i++, val >>= 8) out[i] = (unsigned char)val;
}

// The observer owns creation and compaction. O_NONBLOCK also prevents an
// unexpected FIFO from hanging the client before it can verify the inode.
static int openSpool(const char *stateDir) {
    char path[PATH_MAX];
    if (snprintf(path, sizeof path, "%s/%s", stateDir, HX_SPOOL_NAME) >= (int)sizeof path) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = open(path, O_WRONLY | O_APPEND | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st)) return closeWithError(fd);
    if (!S_ISREG(st.st_mode) || st.st_uid != HX_SPOOL_MOBILE_UID || st.st_nlink != 1 ||
        (st.st_mode & 07777) != 0600) {
        errno = EPERM;
        return closeWithError(fd);
    }
    return fd;
}

enum { FrameBytes = 160, DataHeader = 40, PayloadBytes = FrameBytes - DataHeader };

// HXFL is the original schema 2. HXJD v1 carries the manifest at sequence 1,
// or the raw dyld detail for the corresponding FAILED sequence. Each write
// appends one frame. Never split a short write across competing appenders.
static int appendFrames(HXJournal *j, const void *data, size_t length, bool chunks) {
    int fd = j->spool;
    if (flock(fd, LOCK_SH | LOCK_NB)) return -1;
    int rc = 0;
    const unsigned char *src = data;
    for (size_t offset = 0; offset < length;) {
        // Concurrent clients share the inode. Recheck each frame so the
        // overshoot is bounded by one in-progress append per writer.
        struct stat st;
        if (fstat(fd, &st)) { rc = -1; break; }
        if (st.st_size >= HX_SPOOL_ROTATE_BYTES) { errno = ENOSPC; rc = -1; break; }
        unsigned char frame[FrameBytes] = {0};
        const unsigned char *bytes = src;
        size_t n = length;
        if (chunks) {
            memcpy(frame, "HXJD", 4);
            little(frame + 4, 1, 2);
            little(frame + 6, FrameBytes, 2);
            little(frame + 8, j->sequence + 1, 8);
            memcpy(frame + 16, j->launch, 16);
            little(frame + 32, length, 4);
            little(frame + 36, offset, 4);
            n = length - offset;
            if (n > PayloadBytes) n = PayloadBytes;
            memcpy(frame + DataHeader, src + offset, n);
            bytes = frame;
        }
        ssize_t written = write(fd, bytes, FrameBytes);
        if (written != FrameBytes) {
            if (written >= 0) errno = EIO;
            rc = -1;
            break;
        }
        offset += n;
    }
    int error = errno;
    if (flock(fd, LOCK_UN) && !rc) return -1;
    errno = error;
    return rc;
}

static int publish(HXJournal *j, HXJournalPhase phase, uint32_t index, int32_t result) {
    unsigned char wire[FrameBytes] = {0};
    uint64_t thread;
    int threadError = pthread_threadid_np(NULL, &thread);
    if (threadError) { errno = threadError; return -1; }
    memcpy(wire, "HXFL", 4);
    little(wire + 4, 2, 2);
    little(wire + 6, sizeof wire, 2);
    little(wire + 8, j->sequence + 1, 8);
    little(wire + 16, phase, 4);
    little(wire + 20, index, 4);
    little(wire + 24, (uint32_t)j->pid, 4);
    little(wire + 28, j->incompleteIdentity ? 1 : 0, 4);
    little(wire + 32, j->start, 8);
    little(wire + 40, clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW), 8);
    little(wire + 48, thread, 8);
    memcpy(wire + 56, j->boot, 16);
    memcpy(wire + 72, j->launch, 16);
    memcpy(wire + 88, j->epoch, 16);
    if (index < j->count) memcpy(wire + 104, j->entries[index].uuid, 16);
    little(wire + 120, (uint32_t)result, 4);
    memcpy(wire + 128, j->digest, sizeof j->digest);
    if (j->spool >= 0) {
        if (appendFrames(j, wire, sizeof wire, false)) return -1;
        ++j->sequence;
        return 0;
    }
    char name[48];
    snprintf(name, sizeof name, "%020llu.bin", (unsigned long long)j->sequence + 1);
    if (immutableFile(j->dir, name, wire, sizeof wire)) return -1;
    if (linkat(j->dir, name, j->dir, ".latest", 0) ||
        renameat(j->dir, ".latest", j->dir, "flight.bin") || syncDirectory(j->dir))
        return -1;
    j->sequence++;
    return 0;
}

static int processIdentity(HXJournal *j) {
    uuid_string_t boot;
    size_t bytes = sizeof boot;
    if (sysctlbyname("kern.bootsessionuuid", boot, &bytes, NULL, 0)) return -1;
    if (bytes > sizeof boot || !memchr(boot, 0, bytes) || uuid_parse(boot, j->boot)) {
        errno = EFTYPE;
        return -1;
    }
    int mib[] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, j->pid };
    struct kinfo_proc info;
    bytes = sizeof info;
    if (sysctl(mib, 4, &info, &bytes, NULL, 0)) return -1;
    if (bytes != sizeof info || info.kp_proc.p_starttime.tv_sec <= 0) {
        errno = ESRCH;
        return -1;
    }
    j->start = (uint64_t)info.kp_proc.p_starttime.tv_sec * 1000000 + info.kp_proc.p_starttime.tv_usec;
    return 0;
}

// Field names and numeric metadata below are generated locally. Every string
// supplied by the process or the filesystem passes through this encoder.
static int jsonField(FILE *out, const char *key, const char *value) {
    const unsigned char *str = (const unsigned char *)(value ? value : "");
    // Most paths are ASCII. Validate multibyte input before exposing the JSON.
    for (const unsigned char *p = str; *p; ++p) {
        if (*p < 0x80) continue;
        CFStringRef checked = CFStringCreateWithBytes(NULL, str, (CFIndex)strlen((const char *)str),
                                                     kCFStringEncodingUTF8, false);
        if (!checked) { errno = EILSEQ; return -1; }
        CFRelease(checked);
        break;
    }
    fprintf(out, ",\"%s\":\"", key);
    for (; *str; ++str) {
        if (*str == '"' || *str == '\\') fputc('\\', out);
        if (*str < 0x20) fprintf(out, "\\u%04x", *str);
        else fputc(*str, out);
    }
    return fputc('"', out) == EOF ? -1 : 0;
}

static int jsonCandidate(FILE *out, const HXJournalCandidate *c, uint32_t i, JournalEntry *entry) {
    if (i) fputc(',', out);
    fprintf(out, "{\"index\":%u,\"accepted\":%s", i, c->accepted ? "true" : "false");
    if (jsonField(out, "stem", c->stem) || jsonField(out, "plistPath", c->plistPath) ||
        jsonField(out, "partnerPath", c->partnerPath) || jsonField(out, "reason", c->reason))
        return -1;
    entry->accepted = c->accepted;
    if (c->uuid) {
        uuid_string_t name;
        uuid_copy(entry->uuid, c->uuid);
        uuid_unparse_lower(c->uuid, name);
        fprintf(out, ",\"uuid\":\"%s\"", name);
    }
    if (c->sha256) {
        fputs(",\"sha256\":\"", out);
        for (size_t n = 0; n < CC_SHA256_DIGEST_LENGTH; ++n) fprintf(out, "%02x", c->sha256[n]);
        fputc('"', out);
    }
    const struct stat *s = c->identity;
    if (s) {
        fprintf(out, ",\"identity\":{\"device\":%jd,\"inode\":%ju,\"size\":%jd,"
                     "\"mtimeSeconds\":%jd,\"mtimeNanos\":%ld,\"ctimeSeconds\":%jd,\"ctimeNanos\":%ld}",
                (intmax_t)s->st_dev, (uintmax_t)s->st_ino, (intmax_t)s->st_size,
                (intmax_t)s->st_mtimespec.tv_sec, s->st_mtimespec.tv_nsec,
                (intmax_t)s->st_ctimespec.tv_sec, s->st_ctimespec.tv_nsec);
    }
    return fputc('}', out) == EOF ? -1 : 0;
}

static int jsonManifest(FILE *out, HXJournal *j, const HXLogIdentity *id,
                        const HXJournalCandidate *candidates, uint32_t generation) {
    uuid_string_t launch, boot, epoch;
    uuid_unparse_lower(j->launch, launch);
    uuid_unparse_lower(j->boot, boot);
    uuid_unparse_lower(j->epoch, epoch);
    fprintf(out, "{\"schema\":1,\"launchUUID\":\"%s\",\"bootUUID\":\"%s\",\"policyEpoch\":\"%s\","
                 "\"policyGeneration\":%u,\"indexGeneration\":null,\"pid\":%d,\"processStartUsec\":%" PRIu64,
            launch, boot, epoch, generation, j->pid, j->start);
    if (jsonField(out, "image", id->image) || jsonField(out, "bundleID", id->bundleID) ||
        jsonField(out, "executablePath", id->executablePath) || jsonField(out, "loaderPath", id->loaderPath))
        return -1;
    fputs(",\"candidates\":[", out);
    for (uint32_t i = 0; i < j->count; ++i) {
        if (jsonCandidate(out, candidates + i, i, j->entries + i)) return -1;
    }
    fputs("]}", out);
    return ferror(out) ? -1 : 0;
}

static int manifest(HXJournal *j, const HXLogIdentity *id, const HXJournalCandidate *candidates,
                    uint32_t generation) {
    char *data = NULL;
    size_t length = 0;
    FILE *out = open_memstream(&data, &length);
    if (!out) return -1;
    int rc = jsonManifest(out, j, id, candidates, generation);
    int error = errno;
    if (fclose(out)) return -1; // The buffer is undefined after a failed close.
    if (rc) errno = error;
    else if (length > UINT32_MAX) { errno = EFBIG; rc = -1; }
    else {
        CC_SHA256(data, (CC_LONG)length, j->digest);
        rc = j->spool >= 0 ? appendFrames(j, data, length, true)
                           : immutableFile(j->dir, "intent.json", data, length);
    }
    error = errno;
    free(data);
    errno = error;
    return rc;
}

HXJournal *hxJournalPrepare(const char *stateDir, const HXLogIdentity *id,
                            const HXJournalCandidate *candidates, size_t count,
                            const unsigned char *policyEpoch, uint32_t generation) {
    if (!stateDir || !id || !count || !candidates || count > UINT32_MAX ||
        count > (SIZE_MAX - sizeof(HXJournal)) / sizeof(JournalEntry)) {
        errno = EINVAL;
        return NULL;
    }
    HXJournal *j = calloc(1, sizeof *j + count * sizeof(JournalEntry));
    if (!j) return NULL;
    j->dir = -1;
    j->spool = -1;
    j->pid = getpid();
    j->count = (uint32_t)count;
    j->active = UINT32_MAX;
    bool gui = hxLogIsGUI(id);
    if (processIdentity(j)) {
        if (!gui) goto failed;
        j->incompleteIdentity = true;
    }
    uuid_generate_random(j->launch);
    if (policyEpoch) uuid_copy(j->epoch, policyEpoch);
    if (gui) {
        j->spool = openSpool(stateDir);
        if (j->spool < 0) goto failed;
    } else {
        j->dir = openLaunchDirectory(stateDir, j->launch);
        if (j->dir < 0) goto failed;
    }
    if (manifest(j, id, candidates, generation)) goto failed;
    if (publish(j, HX_JOURNAL_PREPARED, UINT32_MAX, 0)) goto failed;
    return j;
failed:
    {
        int error = errno;
        hxJournalClose(j);
        errno = error;
        return NULL;
    }
}

static int record(HXJournal *j, HXJournalPhase phase, uint32_t index,
                  const unsigned char *uuid, int32_t result, const char *detail) {
    // No journal means no evidence was obtainable (sandboxed GUI process).
    // That must never stop a load - see hxLoadPublishIntent.
    if (!j) return 0;
    if (j->stopped || j->pid != getpid() ||
        (index >= j->count && !(phase == HX_JOURNAL_PARTIAL && index == UINT32_MAX))) {
        errno = EINVAL;
        return -1;
    }
    if (uuid && (index >= j->count || uuid_compare(uuid, j->entries[index].uuid))) {
        errno = EINVAL;
        return -1;
    }
    bool valid = false;
    switch (phase) {
    case HX_JOURNAL_BEGIN:
        valid = j->active == UINT32_MAX && index >= j->nextIndex && j->entries[index].accepted;
        break;
    case HX_JOURNAL_RETURNED:
    case HX_JOURNAL_FAILED:
        valid = j->active == index;
        break;
    case HX_JOURNAL_PARTIAL:
        valid = true;
        break;
    default: break;
    }
    if (!valid) { errno = EINVAL; return -1; }
    if (phase == HX_JOURNAL_FAILED) {
        char name[48];
        snprintf(name, sizeof name, "%020llu.error", (unsigned long long)j->sequence + 1);
        if (!detail || !detail[0]) detail = "dlopen failed";
        size_t length = strnlen(detail, HX_JOURNAL_DETAIL_MAX);
        int rc = j->spool >= 0 ? appendFrames(j, detail, length, true)
                               : immutableFile(j->dir, name, detail, length);
        if (rc) {
            j->stopped = true;
            return -1;
        }
    }
    if (publish(j, phase, index, result)) {
        j->stopped = true;
        return -1;
    }
    if (phase == HX_JOURNAL_BEGIN) j->active = index;
    else if (phase == HX_JOURNAL_PARTIAL) j->stopped = true;
    else {
        j->active = UINT32_MAX;
        j->nextIndex = index + 1;
    }
    return 0;
}

int hxJournalRecord(HXJournal *j, HXJournalPhase phase, uint32_t index,
                    const unsigned char *uuid, int32_t result) {
    return record(j, phase, index, uuid, result, NULL);
}

int hxJournalFailed(HXJournal *j, uint32_t index, const unsigned char *uuid,
                    int32_t result, const char *detail) {
    return record(j, HX_JOURNAL_FAILED, index, uuid, result, detail);
}

void hxJournalClose(HXJournal *j) {
    if (j) {
        if (j->dir >= 0) close(j->dir);
        if (j->spool >= 0) close(j->spool);
        free(j);
    }
}
