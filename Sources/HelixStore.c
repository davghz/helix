#include "HelixStore.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "HelixV1.h"

const char *const hxDispositions[] = { "", "settled", "crash", "unknown" };

int hxBootUUID(uuid_t id) {
    uuid_string_t text = {0};
    size_t size = sizeof text;
    if (sysctlbyname("kern.bootsessionuuid", text, &size, NULL, 0) ||
        !memchr(text, 0, sizeof text) || uuid_parse(text, id)) return -1;
    return 0;
}

void hxGenomeInit(HXGenome *g) {
    memset(g, 0, sizeof *g);
    g->version = HX_FORMAT;
    g->mutationRate = 0.08f;
    g->crashPenalty = 2.5f;
    g->loadReward = 1;
    g->dormancyThreshold = -1;
    g->threshold = HX_DEFAULT_THRESHOLD;
    uuid_generate_random(g->epoch);
}

int hxReadBlob(int dir, const char *name, void *data, size_t capacity, size_t *length) {
    // Callers branch on *length, so it must be initialized before any early
    // return. Leaving it untouched made the v1 migration branch unreachable.
    if (length) *length = 0;
    if (dir < 0) { errno = EBADF; return -1; }
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -1;
    struct stat st;
    int rc = fstat(fd, &st);
    if (!rc && (!S_ISREG(st.st_mode) || st.st_size < 0 || (uint64_t)st.st_size > capacity)) {
        errno = EFTYPE;
        rc = -1;
    }
    size_t got = 0;
    while (!rc && got < (size_t)st.st_size) {
        ssize_t n = read(fd, (char *)data + got, st.st_size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { if (!n) errno = EIO; rc = -1; break; }
        got += (size_t)n;
    }
    int error = errno;
    close(fd);
    errno = error;
    *length = got;
    return rc;
}

int hxAtomicWrite(int dir, const char *name, const void *data, size_t size) {
    uuid_t id;
    uuid_string_t token;
    uuid_generate_random(id);
    uuid_unparse_lower(id, token);
    char tmp[48];
    snprintf(tmp, sizeof tmp, ".tmp-%s", token);
    int fd = openat(dir, tmp, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t sent = 0;
    while (sent < size) {
        ssize_t n = write(fd, (const char *)data + sent, size - sent);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sent += (size_t)n;
    }
    int rc = sent == size ? fsync(fd) : -1;
    if (close(fd)) rc = -1;
    if (!rc) rc = renameat(dir, tmp, dir, name);
    if (rc) {
        int error = errno;
        unlinkat(dir, tmp, 0);
        errno = error;
    }
    return rc;
}

static bool valid(const HXGenome *g);

int hxStoreSave(int dir, const HXGenome *g) {
    if (g->version != HX_FORMAT || !valid(g)) { errno = EFTYPE; return -1; }
    return hxAtomicWrite(dir, "genome.bin", g, sizeof *g);
}

void hxFlightName(char *dst, const uuid_t id) {
    uuid_string_t token;
    uuid_unparse_lower(id, token);
    snprintf(dst, 48, "flight-%s", token);
}

static int retireFile(int dir, const HXGenome *g) {
    if (uuid_is_null(g->retired)) return 0;
    char name[48], archive[80];
    hxFlightName(name, g->retired);
    int rc;
    if (g->disposition == HX_SETTLED) {
        rc = unlinkat(dir, name, 0);
    } else {
        snprintf(archive, sizeof archive, "archive-%s-%s", hxDispositions[g->disposition], name + 7);
        rc = renameat(dir, name, dir, archive);
    }
    return rc && errno != ENOENT ? -1 : 0;
}

int hxStoreRetire(int dir, HXGenome *g, const uuid_t id, unsigned outcome) {
    uuid_copy(g->retired, id);
    g->disposition = outcome;
    if (hxStoreSave(dir, g)) return -1;
    return retireFile(dir, g);
}

static bool valid(const HXGenome *g) {
    if (uuid_is_null(g->epoch) || g->count > HX_MAX_GENES || g->threshold < 1 || g->threshold > HX_MAX_THRESHOLD ||
        g->disposition > HX_UNKNOWN || (!uuid_is_null(g->retired) && !g->disposition) ||
        !isfinite(g->mutationRate) || !isfinite(g->crashPenalty) ||
        !isfinite(g->loadReward) || !isfinite(g->dormancyThreshold)) return false;
    for (unsigned i = 0; i < g->count; ++i) {
        const HXGene *p = &g->genes[i];
        // An unnamed gene is harmless legacy noise (0.3.0 recorded genes it
        // could not name). Rejecting it made a real on-disk genome unsavable.
        if (!memchr(p->bundle, 0, sizeof p->bundle) ||
            !memchr(p->bundleID, 0, sizeof p->bundleID) ||
            !memchr(p->tweak, 0, sizeof p->tweak) || !isfinite(p->fitness) ||
            p->enabled > 1 || p->quarantined > 1 || p->quarantineReason > HXQ_REASON_REPEATED_CRASH) return false;
    }
    return true;
}

void hxExpandV1(HXGenome *g, const V1Genome *old) {
    hxGenomeInit(g);
    g->count = old->count;
    for (unsigned i = 0; i < g->count; ++i) {
        // Copy through enabled, excluding the old structure's tail padding.
        memcpy(&g->genes[i], &old->genes[i], offsetof(V1Gene, enabled) + 1);
    }
    g->generation = old->generation;
    g->mutationRate = old->mutationRate;
    g->crashPenalty = old->crashPenalty;
    g->loadReward = old->loadReward;
    g->dormancyThreshold = old->dormancyThreshold;
}

static int lockDirectory(const char *path) {
    if (mkdir(path, 0755) && errno != EEXIST) return -1;
    int fd = open(path, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX)) {
        if (errno == EINTR) continue;
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

// Writers migrate and replay under the directory lock. Readers open a single
// inode published by rename and never modify the directory. Allocate the
// decoder on the heap: loader constructors can run on small pthread stacks.
static int readGenome(int dir, HXGenome *g, bool writer) {
    union { V1Genome v1; HXGenome v2; } *buf = malloc(sizeof *buf);
    if (!buf) return -1;
    size_t n;
    int rc = -1;
    if (hxReadBlob(dir, "genome.bin", buf, sizeof *buf, &n)) {
        if (errno == ENOENT) {
            hxGenomeInit(g);
            if (!writer) uuid_clear(g->epoch);
            rc = 0;
        }
    } else if (n == sizeof(V1Genome) && buf->v1.version == 1 &&
               buf->v1.count <= HX_V1_MAX_GENES) {
        hxExpandV1(g, &buf->v1);
        if (!valid(g)) errno = EFTYPE;
        else if (writer) rc = hxStoreSave(dir, g) ? -1 : 1;
        else { uuid_clear(g->epoch); rc = 1; }
    } else if (n == sizeof *g && buf->v2.version == HX_FORMAT && valid(&buf->v2)) {
        memcpy(g, &buf->v2, sizeof *g);
        rc = writer && retireFile(dir, g) ? -1 : 1;
    } else {
        errno = EFTYPE;
    }
    free(buf);
    return rc;
}

int hxStoreReadSnapshot(const char *path, HXGenome *g) {
    int dir = open(path, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
    if (dir < 0) {
        if (errno != ENOENT) return -1;
        hxGenomeInit(g);
        uuid_clear(g->epoch);
        return 0;
    }
    int rc = readGenome(dir, g, false);
    int error = errno;
    close(dir);
    errno = error;
    return rc;
}

static int openGenome(const char *path, HXGenome *g, int *loaded) {
    int dir = lockDirectory(path);
    if (dir < 0) return -1;
    *loaded = readGenome(dir, g, true);
    if (*loaded < 0) {
        int error = errno;
        close(dir);
        errno = error;
        return -1;
    }
    return dir;
}

int hxStoreOpen(const char *path, HXGenome *g) {
    int loaded;
    return openGenome(path, g, &loaded);
}

int hxGenomeLoad(HXGenome *g) {
    int loaded;
    int dir = openGenome(HX_STATE_DIR, g, &loaded);
    if (dir < 0) {
        int error = errno;
        hxGenomeInit(g);
        errno = error;
        return -1;
    }
    close(dir);
    return loaded;
}

int hxGenomeSave(const HXGenome *g) {
    HXGenome *disk = malloc(sizeof *disk);
    if (!disk) return -1;
    int dir = hxStoreOpen(HX_STATE_DIR, disk);
    int rc = -1;
    if (dir >= 0) {
        // Old source callers may initialize the original fields by hand.
        uuid_t epoch;
        uuid_copy(epoch, disk->epoch);
        *disk = *g;
        if (disk->version == 1) {
            disk->version = HX_FORMAT;
            disk->threshold = HX_DEFAULT_THRESHOLD;
            uuid_copy(disk->epoch, epoch);
        }
        rc = hxStoreSave(dir, disk);
        close(dir);
    }
    free(disk);
    return rc;
}
