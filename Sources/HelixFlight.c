#include "HelixFlight.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <notify.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

// The wall-clock start time is used only as an equality cookie within a boot.
static uint64_t processStart(pid_t pid) {
    int mib[] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    struct kinfo_proc info = {0};
    size_t size = sizeof info;
    if (sysctl(mib, 4, &info, &size, NULL, 0) || size != sizeof info) return 0;
    struct timeval t = info.kp_proc.p_starttime;
    return (uint64_t)t.tv_sec * 1000000 + t.tv_usec;
}

static size_t flightSize(unsigned count) {
    return offsetof(HXFlight, attempts) + count * sizeof(HXAttempt);
}

static int saveFlight(int dir, const HXFlight *f) {
    char name[48];
    hxFlightName(name, f->id);
    return hxAtomicWrite(dir, name, f, flightSize(f->count));
}

static int readFlight(int dir, const char *name, HXFlight *f) {
    size_t n;
    if (hxReadBlob(dir, name, f, sizeof *f, &n)) return -1;
    char expected[48];
    if (n < flightSize(0)) goto invalid;
    hxFlightName(expected, f->id);
    if (f->version != 1 || !f->count || f->count > HX_MAX_GENES ||
        n != flightSize(f->count) || strcmp(expected, name) || f->pid <= 0 ||
        !memchr(f->image, 0, sizeof f->image) || !f->image[0] ||
        !memchr(f->bundleID, 0, sizeof f->bundleID)) goto invalid;
    for (unsigned i = 0; i < f->count; ++i) {
        HXAttempt *a = &f->attempts[i];
        if (!memchr(a->image, 0, sizeof a->image) || !a->image[0] ||
            !memchr(a->bundleID, 0, sizeof a->bundleID) || a->phase < HX_LOADING || a->phase > HX_FAILED || !a->began ||
            !a->tweak[0] || !memchr(a->tweak, 0, sizeof a->tweak)) goto invalid;
    }
    return 0;
invalid:
    errno = EFTYPE;
    return -1;
}

int hxFlightBegin(HXFlight *f, const char *image, const char *bundleID, const char *tweak) {
    if (f->count >= HX_MAX_GENES) { errno = ENOSPC; return -1; }
    HXGenome *g = malloc(sizeof *g);
    if (!g) return -1;
    int dir = hxStoreOpen(HX_STATE_DIR, g);
    int rc = -1;
    if (dir < 0) goto done;
    HXGene *gene = hxGenomeFindPair(g, image, tweak);
    if (gene && gene->quarantined) { rc = HX_BEGIN_QUARANTINED; goto done; }
    if (!hxGenomeShouldInject(g, image)) {
        hxGenomeEvolve(g);
        rc = hxStoreSave(dir, g) ? -1 : HX_BEGIN_DORMANT;
        goto done;
    }
    bool newPair = gene == NULL;
    gene = hxGenomePair(g, image, bundleID, tweak);
    if (!gene) goto done;
    if (!f->count) {
        f->version = 1;
        f->pid = getpid();
        f->processStart = processStart(f->pid);
        f->generation = g->generation;
        uuid_generate_random(f->id);
        uuid_copy(f->epoch, g->epoch);
        if (hxBootUUID(f->boot)) goto done;
        strcpy(f->image, image);
        strcpy(f->bundleID, bundleID ? bundleID : "");
    } else if (uuid_compare(f->epoch, g->epoch)) {
        errno = ECANCELED;
        goto done;
    }
    HXAttempt *a = &f->attempts[f->count];
    strcpy(a->image, image);
    strcpy(a->bundleID, bundleID ? bundleID : "");
    a->generation = g->generation;
    strcpy(a->tweak, tweak);
    a->began = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    a->phase = HX_LOADING;
    // Reserve capacity before exposing a record, without holding a lock across dlopen.
    if (newPair && hxStoreSave(dir, g)) goto done;
    ++f->count;
    if (saveFlight(dir, f)) { --f->count; goto done; }
    rc = HX_BEGIN_OK;
done:
    if (dir >= 0) close(dir);
    free(g);
    return rc;
}

int hxFlightReturned(HXFlight *f, unsigned index, bool loaded) {
    f->attempts[index].phase = loaded ? HX_RETURNED : HX_FAILED;
    int dir = open(HX_STATE_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return -1;
    int rc = saveFlight(dir, f);
    close(dir);
    return rc;
}

static int finish(int dir, HXGenome *g, const HXFlight *f, unsigned outcome) {
    if (!uuid_compare(f->epoch, g->epoch)) {
        for (unsigned i = 0; i < f->count; ++i) {
            const HXAttempt *a = &f->attempts[i];
            HXGene *p = hxGenomePair(g, a->image, a->bundleID, a->tweak);
            if (!p) return -1;
            // A delayed observation cannot undo a newer success or manual retry.
            uint64_t evidenceTime = outcome == HX_SETTLED ?
                clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) : a->began;
            bool historical = !uuid_compare(p->breakBoot, f->boot) && evidenceTime <= p->breakTime;
            if (a->phase == HX_FAILED || outcome == HX_SETTLED) {
                hxGenomeOutcome(g, p, a->phase == HX_RETURNED, false, !historical);
            } else {
                p->attempts++;
            }
            if (!historical) {
                p->consecutiveCrashes = 0;
                uuid_copy(p->breakBoot, f->boot);
                p->breakTime = evidenceTime;
            }
        }
        hxGenomeEvolve(g);
    } else {
        outcome = HX_UNKNOWN;
    }
    return hxStoreRetire(dir, g, f->id, outcome);
}

int hxFlightSettle(HXFlight *f) {
    if (getpid() != f->pid) { errno = ECHILD; return -1; }
    HXGenome *g = malloc(sizeof *g);
    if (!g) return -1;
    int dir = hxStoreOpen(HX_STATE_DIR, g);
    int rc = -1;
    if (dir >= 0) {
        char name[48];
        hxFlightName(name, f->id);
        if (!faccessat(dir, name, F_OK, 0))
            rc = finish(dir, g, f, HX_SETTLED);
        else if (errno == ENOENT) rc = 0;
        close(dir);
    }
    free(g);
    return rc;
}

static int checkOne(int dir, const char *name, HXGenome *g, HXFlight *f, const uuid_t boot) {
    if (readFlight(dir, name, f)) {
        if (errno == ENOENT) return 0;
        if (errno != EFTYPE) return -1;
        char dest[NAME_MAX + 1];
        if (snprintf(dest, sizeof dest, "invalid-%s", name) >= (int)sizeof dest) return -1;
        printf("unknown %s (invalid record)\n", name);
        return renameat(dir, name, dir, dest);
    }
    char mark[60];
    snprintf(mark, sizeof mark, "exit-%s", name + 7);
    bool sameBoot = !uuid_is_null(boot) && !uuid_compare(boot, f->boot);
    if (!kill(f->pid, 0) || errno == EPERM) {
        uint64_t liveStart = processStart(f->pid);
        bool reused = sameBoot && liveStart && f->processStart && liveStart != f->processStart;
        if (!reused && (sameBoot || uuid_is_null(boot) || uuid_is_null(f->boot))) {
            printf("pending %s pid=%d\n", name, f->pid);
            return 0;
        }
        // A boot or start-time mismatch proves this is a different process.
    } else if (errno != ESRCH) {
        return -1;
    }
    // A legacy flight records a window, but carries no crash incident linking
    // the faulting thread to a tweak. PID disappearance cannot supply it.
    if (finish(dir, g, f, HX_UNKNOWN)) return -1;
    unlinkat(dir, mark, 0);
    printf("unknown %s pid=%d (legacy flight lacks corroborating incident)\n", name, f->pid);
    return 0;
}

static int isFlight(const struct dirent *e) {
    return !strncmp(e->d_name, "flight-", 7);
}

typedef struct {
    struct dirent *entry;
    uint64_t began;
} HXPending;

static int byAttemptTime(const void *left, const void *right) {
    const HXPending *a = left, *b = right;
    if (a->began != b->began) return a->began < b->began ? -1 : 1;
    return strcmp(a->entry->d_name, b->entry->d_name);
}

// Old-boot and invalid records sort first. Apply this boot's evidence in
// observation order to preserve retry and streak watermarks.
static int sweep(const char *directory, int dir, HXGenome *g, HXFlight *f) {
    uuid_t boot = {0};
    hxBootUUID(boot);
    struct dirent **entries = NULL;
    int count = scandir(directory, &entries, isFlight, NULL);
    if (count < 0) return -1;
    if (!count) { free(entries); return 0; }
    HXPending *pending = calloc((size_t)count, sizeof *pending);
    int rc = pending ? 0 : -1;
    if (pending) {
        for (int i = 0; i < count; ++i) {
            pending[i].entry = entries[i];
            if (!readFlight(dir, entries[i]->d_name, f) && !uuid_compare(f->boot, boot))
                pending[i].began = f->attempts[f->count - 1].began;
        }
        qsort(pending, (size_t)count, sizeof *pending, byAttemptTime);
        for (int i = 0; !rc && i < count; ++i)
            rc = checkOne(dir, pending[i].entry->d_name, g, f, boot);
    }
    for (int i = 0; i < count; ++i) free(entries[i]);
    free(entries);
    free(pending);
    return rc;
}

int hxFlightCheck(const char *directory, unsigned threshold) {
    HXGenome *g = malloc(sizeof *g);
    HXFlight *f = malloc(sizeof *f);
    int rc = -1;
    if (!g || !f) goto done;
    if (threshold > HX_MAX_THRESHOLD) { errno = EINVAL; goto done; }
    int dir = hxStoreOpen(directory, g);
    if (dir < 0) goto done;
    bool changed = threshold && g->threshold != threshold;
    if (changed) g->threshold = threshold;
    if (changed && hxStoreSave(dir, g)) { close(dir); goto done; }
    if (changed) notify_post("com.davghz.helix.active");
    rc = sweep(directory, dir, g, f);
    close(dir);
done:
    free(f);
    free(g);
    return rc;
}
