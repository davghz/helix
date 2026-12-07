// Own one transaction and its dlopen references for this process.
#include "HXLoad.h"
#include "HelixStore.h"
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

HXGate hxLoadGateWith(char *(*env)(const char *), int (*probe)(const char *, struct stat *)) {
    if (env("HX_DISABLE")) return HX_GATE_DISABLE;
    if (env("DISABLE_TWEAKS")) return HX_GATE_DISABLE_TWEAKS;
    const char *msSafe = env("_MSSafeMode");
    if (msSafe && strtol(msSafe, NULL, 10) == 1) return HX_GATE_MS_SAFE;
    const char *safe = env("_SafeMode");
    if (safe && strtol(safe, NULL, 10) == 1) return HX_GATE_SAFE;
    const char *const flags[] = {HX_SAFE_MODE_FLAG, HX_MANUAL_SAFE_FLAG, HX_AUTO_SAFE_FLAG};
    struct stat st;
    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
        if (probe(flags[i], &st) == 0) return HX_GATE_BASE + i;
        if (errno == ENOENT) continue;
        // The automatic flag lives in mobile's Library, which a container
        // sandbox denies. Denial there means "flag absent", not safe mode.
        // The jailbreak-owned flags stay fail-closed on any other answer.
        if (HX_GATE_BASE + i == HX_GATE_AUTO && (errno == EACCES || errno == EPERM)) continue;
        return HX_GATE_BASE + i;
    }
    // ElleKit checks for an observable marker in mobile's home. A sandbox
    // can deny this lookup even during a normal launch.
    if (probe(HX_ELLEKIT_SAFE_FLAG, &st) == 0) return HX_GATE_ELLEKIT;
    return HX_GATE_OPEN;
}

HXGate hxLoadGate(void) {
    // lstat also disables on a dangling final symlink.
    return hxLoadGateWith(getenv, lstat);
}

static _Atomic(pid_t) transactionOwner;

int hxLoadClaim(void) {
    pid_t pid = getpid();
    pid_t previous = atomic_load(&transactionOwner);
    while (previous != pid) {
        if (atomic_compare_exchange_strong(&transactionOwner, &previous, pid)) return 0;
    }
    errno = EALREADY;
    return -1;
}

void hxLoadResult(HXLoaderPlan *p, size_t i, int code, const char *reason) {
    if (i >= HX_MAX_RESULTS) return;
    HXLoadResult *r = &p->report.results[i];
    strlcpy(r->name, p->files.items[i].stem, sizeof r->name);
    r->code = code;
    r->ok = code == HX_RES_LOADED;
    strlcpy(r->detail, reason, sizeof r->detail);
}

const char *hxLoadNote(HXLoaderPlan *p, size_t i, const char *reason, int error) {
    if (!error || !p->notes) return reason;
    snprintf(p->notes[i], sizeof p->notes[i], "%s: %s", reason, strerror(error));
    return p->notes[i];
}

int hxLoadReadPolicy(HXLoaderPlan *p, HXGenome *g) {
    if (hxStoreReadSnapshot(HX_STATE_DIR, g) >= 0) return 0;
    int error = errno;
    if (error != EACCES && error != EPERM) return -1;
    // A container sandbox denies mobile's Library. No readable policy is the
    // same as no recorded quarantine, and there is no journal either.
    hxGenomeInit(g);
    uuid_clear(g->epoch);
    if (!p->policyDenied) {
        p->policyDenied = true;
        hxLogWrite(NULL, &p->identity, "policy store inaccessible errno=%d error=%s; loading without quarantine policy",
                   error, strerror(error));
    }
    return 0;
}

static bool sameEntry(const char *entry, const char *canonical, const struct stat *expected) {
    struct stat st;
    return !stat(canonical, &st) && hxSameFile(&st, expected) &&
           !stat(entry, &st) && hxSameFile(&st, expected);
}

static int checkFiles(HXLoaderPlan *p, size_t i) {
    const HXCandidate *c = &p->files.items[i];
    if (sameEntry(c->plistEntry, c->plist, &c->plistIdentity) &&
        sameEntry(c->partnerEntry, c->partner, &p->images[i].identity)) return 0;
    errno = ESTALE;
    return -1;
}

// Withdraw an accepted candidate. Its result explains why; the others go on.
static void withdraw(HXLoaderPlan *p, size_t i, int code, const char *reason) {
    const HXCandidate *c = &p->files.items[i];
    if (p->decisions[i].accepted) {
        p->decisions[i].accepted = false;
        --p->accepted;
    }
    p->decisions[i].reason = reason;
    hxLoadResult(p, i, code, reason);
    ++p->report.failed;
    hxLogWrite(NULL, &p->identity, "stem=%s partner=%s skipped=%s", c->stem, c->partner, reason);
}

// A package file replaced between discovery and use (for example dpkg
// upgrading one tweak while an app launches) skips that tweak only.
static void refreshAccepted(HXLoaderPlan *p) {
    for (size_t i = 0; i < p->files.count; ++i)
        if (p->decisions[i].accepted && checkFiles(p, i))
            withdraw(p, i, HX_RES_STATE_ERROR, "package file changed");
}

int hxLoadPublishIntent(HXLoaderPlan *p) {
    if (!p->report.matched) return 0;
    refreshAccepted(p);
    // Evidence is best effort. Eligibility and package identity are still
    // rechecked independently before each load.
    p->journal = hxJournalPrepare(HX_STATE_DIR, &p->identity, p->decisions, p->files.count,
                                  p->epoch, p->generation);
    if (!p->journal) {
        int error = errno;
        hxLogWrite(NULL, &p->identity,
                   "journal unavailable phase=PREPARED errno=%d error=%s",
                   error, strerror(error));
        errno = 0;
    }
    return 0;
}

// 0 = may load, 1 = skip with *reason, -1 = stop the transaction (safe mode).
// A newer policy epoch (hx_state reset) is simply the current policy.
static int mayLoad(HXLoaderPlan *p, size_t i, HXGenome *snapshot, int *code, const char **reason) {
    if (hxLoadGate() != HX_GATE_OPEN) {
        p->report.safe_mode = 1;
        errno = ECANCELED;
        return -1;
    }
    if (hxLoadReadPolicy(p, snapshot)) {
        *code = HX_RES_STATE_ERROR;
        *reason = hxLoadNote(p, i, "cannot read quarantine policy", errno);
        return 1;
    }
    HXGene *pair = hxGenomeFindPair(snapshot, p->image, p->files.items[i].stem);
    if (pair && pair->quarantined) {
        *code = HX_RES_QUARANTINED;
        *reason = "pair quarantine";
        return 1;
    }
    if (checkFiles(p, i)) {
        *code = HX_RES_STATE_ERROR;
        *reason = "package file changed";
        return 1;
    }
    return 0;
}

static bool signatureReason(const char *reason) {
    static const char *const prefixes[] = {
        "mapped file has no cdhash", "no cdhash", "completely unsigned",
        "code signature invalid", "invalid code signature", "invalid signature",
        "code signature is invalid", "code signature missing", "missing code signature",
        "no code signature", "slice does not have a code signature",
    };
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i)
        if (!strncasecmp(reason, prefixes[i], strlen(prefixes[i]))) return true;
    return false;
}

static bool explainSignature(const char *path, const char *end, char *out, size_t capacity) {
    const char *name = end;
    while (name > path && name[-1] != '/') --name;
    if (name == end) return false;
    snprintf(out, capacity, "Missing or invalid code signature. Ad-hoc sign %.*s",
             (int)(end - name), name);
    return true;
}

// dyld names each attempted image, including dependencies. Match the reason
// separately from those filenames and unrelated policy failures such as a
// different Team ID on an otherwise signed image.
bool hxLoadSignatureDiagnostic(const char *message, char *out, size_t capacity) {
    if (!message || !out || !capacity) return false;
    const char *prefix = "code signature in ";
    const char *marker = "' not valid for use in process: ";
    if (!strncmp(message, prefix, strlen(prefix))) {
        // This diagnostic also occurs without a "tried" list. A build UUID
        // in angle brackets may separate "in" from the opening quote.
        const char *path = message + strlen(prefix);
        if (*path == '<') {
            const char *endUUID = strstr(path, "> ");
            if (!endUUID) return false;
            path = endUUID + 2;
        }
        if (*path++ != '\'') return false;
        const char *end = strstr(path, marker);
        return end && signatureReason(end + strlen(marker)) &&
               explainSignature(path, end, out, capacity);
    }
    const char *attempt = strstr(message, "tried: '");
    if (!attempt) return false;
    attempt += strlen("tried: '");
    while (*attempt) {
        const char *end = strstr(attempt, "' (");
        if (!end) return false;
        const char *reason = end + 3;
        const char *next = strstr(reason, "), '");
        if (!strncmp(reason, prefix, strlen(prefix))) {
            const char *policy = strstr(reason, marker);
            if (policy && (!next || policy < next)) reason = policy + strlen(marker);
        }
        if (signatureReason(reason)) return explainSignature(attempt, end, out, capacity);
        if (!next) return false;
        attempt = next + strlen("), '");
    }
    return false;
}

static void evidenceLost(HXLoaderPlan *p, const char *phase) {
    int error = errno;
    hxJournalClose(p->journal);
    p->journal = NULL;
    hxLogWrite(NULL, &p->identity, "journal unavailable phase=%s errno=%d error=%s",
               phase, error, strerror(error));
}

// Returns -1 only when a safe-mode gate closed; a skipped candidate returns 0.
// dyld ignores __interpose in images loaded by dlopen. If the tweak just loaded
// carries a non-empty __DATA(_CONST),__interpose section, hand its header to the
// Helix framework, which rebinds those pairs across all images. Tweaks without
// interposes never cause Helix.framework to be loaded from here.
#define HX_FRAMEWORK_PATH "/var/jb/Library/Frameworks/Helix.framework/Helix"
// Only images that appeared during this dlopen are examined (indices from
// `before`), so path spelling (/var/jb vs its resolved preboot path) is moot.
static void hxApplyInterposeOne(HXLoaderPlan *p, const char *stem, const struct mach_header_64 *mh);
static void hxApplyInterpose(HXLoaderPlan *p, const char *stem, uint32_t before) {
    uint32_t count = _dyld_image_count();
    for (uint32_t j = before; j < count; j++)
        hxApplyInterposeOne(p, stem, (const struct mach_header_64 *)_dyld_get_image_header(j));
}

static void hxApplyInterposeOne(HXLoaderPlan *p, const char *stem, const struct mach_header_64 *mh) {
    if (!mh) return;
    unsigned long size = 0;
    if (!getsectiondata(mh, "__DATA", "__interpose", &size) || !size) {
        size = 0;
        if (!getsectiondata(mh, "__DATA_CONST", "__interpose", &size) || !size) return;
    }
    int (*apply)(const struct mach_header_64 *) =
        (int (*)(const struct mach_header_64 *))dlsym(RTLD_DEFAULT, "hx_apply_interpose");
    if (!apply) {
        void *helix = dlopen(HX_FRAMEWORK_PATH, RTLD_NOW | RTLD_GLOBAL);
        if (helix) apply = (int (*)(const struct mach_header_64 *))dlsym(helix, "hx_apply_interpose");
    }
    int rc = apply ? apply(mh) : -1;
    hxLogWrite(NULL, &p->identity, "stem=%s interpose_bytes=%lu applied=%d", stem, size, rc);
}

static int loadOne(HXLoaderPlan *p, size_t i, HXGenome *snapshot) {
    const HXCandidate *c = &p->files.items[i];
    const unsigned char *uuid = p->images[i].uuid;
    int code = HX_RES_UNKNOWN;
    const char *reason = NULL;
    int verdict = mayLoad(p, i, snapshot, &code, &reason);
    if (verdict < 0) return -1;
    if (verdict) {
        withdraw(p, i, code, reason);
        return 0;
    }
    if (hxJournalRecord(p->journal, HX_JOURNAL_BEGIN, (uint32_t)i, uuid, 0))
        evidenceLost(p, "BEGIN");
    verdict = mayLoad(p, i, snapshot, &code, &reason);
    if (verdict < 0) return -1;
    if (verdict) {
        // Close the BEGIN window so the evidence never reads as a death.
        if (hxJournalFailed(p->journal, (uint32_t)i, uuid, code, reason))
            evidenceLost(p, "FAILED");
        withdraw(p, i, code, reason);
        return 0;
    }
    // No process lock or store lock is held across third-party code.
    hxSafeLoading(c->stem);
    dlerror();
    uint32_t imagesBefore = _dyld_image_count();
    void *handle = dlopen(c->partner, RTLD_NOW | RTLD_LOCAL);
    hxSafeLoading(NULL);
    char detail[HX_JOURNAL_DETAIL_MAX + 1];
    const char *message = handle ? "loaded" : dlerror();
    char signature[NAME_MAX + 80];
    bool badSignature = !handle && message && hxLoadSignatureDiagnostic(message, signature, sizeof signature);
    code = handle ? HX_RES_LOADED : HX_RES_DLOPEN_FAIL;
    if (badSignature) code = HX_RES_CODE_SIGNATURE;
    strlcpy(detail, message ? message : "dlopen failed", sizeof detail);
    int rc = handle ? hxJournalRecord(p->journal, HX_JOURNAL_RETURNED, (uint32_t)i, uuid, 0)
                    : hxJournalFailed(p->journal, (uint32_t)i, uuid,
                                      badSignature ? HX_RES_CODE_SIGNATURE : -1, detail);
    if (rc) evidenceLost(p, handle ? "RETURNED" : "FAILED");
    if (handle) {
        p->handles[i] = handle;
        ++p->report.loaded;
        hxApplyInterpose(p, c->stem, imagesBefore);
    } else {
        ++p->report.failed;
    }
    const char *explanation = badSignature ? signature : detail;
    hxLoadResult(p, i, code, explanation);
    if (badSignature)
        hxLogWrite(NULL, &p->identity, "stem=%s partner=%s reason=code_signature code=%d result=%s",
                   c->stem, c->partner, code, explanation);
    else
        hxLogWrite(NULL, &p->identity, "stem=%s partner=%s result=%s", c->stem, c->partner, detail);
    return 0;
}

int HXLoaderCommitV1(HXLoaderPlan *p, HXLoaderReport *out) {
    HXGate gate = hxLoadGate();
    if (!p || !out || p->owner != getpid()) { errno = EINVAL; return -1; }
    if (atomic_exchange(&p->committed, true)) { errno = EALREADY; return -1; }
    int rc = -1;
    uint32_t blocked = UINT32_MAX;
    HXGenome *snapshot = NULL;
    if (gate != HX_GATE_OPEN) {
        p->report.safe_mode = 1;
        *out = p->report;
        errno = ECANCELED;
        return -1;
    }
    refreshAccepted(p);
    bool springBoard = false;
    if (p->accepted && !(snapshot = malloc(sizeof *snapshot))) goto done;
    springBoard = p->accepted && hxSafeIsSpringBoard(p->image);
    if (springBoard) hxSafeArm();
    for (size_t i = 0; i < p->files.count; ++i) {
        if (p->decisions[i].accepted && loadOne(p, i, snapshot)) {
            blocked = (uint32_t)i;
            goto done;
        }
    }
    rc = (int)p->report.loaded;
done:
    if (springBoard) hxSafeSettle(HX_SAFE_SETTLE_SECONDS);
    if (rc < 0) {
        int error = errno;
        if (blocked != UINT32_MAX) {
            if (blocked < HX_MAX_RESULTS && p->report.results[blocked].code == HX_RES_UNKNOWN)
                hxLoadResult(p, blocked, HX_RES_STATE_ERROR, strerror(error));
            ++p->report.failed;
        }
        if (p->journal) hxJournalRecord(p->journal, HX_JOURNAL_PARTIAL, blocked, NULL, error);
        hxLogWrite(NULL, &p->identity, "commit stopped loaded=%u error=%s",
                   p->report.loaded, strerror(error));
        errno = error;
    } else if (hxLogIsGUI(&p->identity) || p->report.matched) {
        hxLogWrite(NULL, &p->identity, "scanned=%u matched=%u loaded=%u failed=%u",
                   p->report.scanned, p->report.matched, p->report.loaded, p->report.failed);
    }
    free(snapshot);
    *out = p->report;
    return rc;
}

void HXLoaderPlanFreeV1(HXLoaderPlan *p) {
    if (!p) return;
    hxJournalClose(p->journal);
    // Releasing the bookkeeping array does not decrement dyld's references.
    free(p->handles);
    free(p->images);
    free(p->decisions);
    free(p->notes);
    hxDiscoverFree(&p->files);
    free(p);
}

// ---------------------------------------------------------------------------
// SpringBoard safe mode (ElleKit MobileSafety parity, without its UI).
//
// While SpringBoard loads its tweaks, and for a settle period afterwards, a
// crash signal writes the automatic flag (HX_AUTO_SAFE_FLAG, falling back to
// ElleKit's /var/mobile/.eksafemode) and is then re-raised under the previous
// disposition. The next SpringBoard launch is gated closed. In that safe-mode
// SpringBoard, SIGTERM/SIGINT (a user respring, ldrestart, logout) removes both
// flags so the following launch loads tweaks again. `hx_state safe-mode off`
// is the explicit alternative. Everything in the handlers is async-signal-safe.

static const int crashSignals[] = {SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGEMT, SIGFPE,
                                   SIGBUS, SIGSEGV, SIGSYS};
enum { crashSignalCount = sizeof crashSignals / sizeof crashSignals[0] };
static struct sigaction previousCrash[crashSignalCount];
static atomic_bool crashArmed;
static const char *volatile loadingStem;

bool hxSafeIsSpringBoard(const char *image) {
    return image && !strcmp(image, "SpringBoard");
}

static size_t append(char *buf, size_t used, size_t cap, const char *text) {
    while (text && *text && used + 1 < cap) buf[used++] = *text++;
    return used;
}

static size_t appendNumber(char *buf, size_t used, size_t cap, int value) {
    char digits[12];
    size_t n = 0;
    unsigned v = value < 0 ? 0u : (unsigned)value;
    do { digits[n++] = (char)('0' + v % 10); v /= 10; } while (v && n < sizeof digits);
    while (n && used + 1 < cap) buf[used++] = digits[--n];
    return used;
}

static bool writeFlag(const char *path, const char *text, size_t length) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    while (length) {
        ssize_t n = write(fd, text, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        text += n;
        length -= (size_t)n;
    }
    close(fd);
    return true;
}

static void crashHandler(int sig) {
    int saved = errno;
    char text[400];
    size_t used = append(text, 0, sizeof text, "Helix safe mode: SpringBoard received signal ");
    used = appendNumber(text, used, sizeof text, sig);
    const char *stem = loadingStem;
    if (stem) {
        used = append(text, used, sizeof text, " while loading ");
        used = append(text, used, sizeof text, stem);
    } else {
        used = append(text, used, sizeof text, " shortly after loading tweaks");
    }
    used = append(text, used, sizeof text, "\n");
    if (!writeFlag(HX_AUTO_SAFE_FLAG, text, used))
        writeFlag(HX_ELLEKIT_SAFE_FLAG, text, used);
    for (size_t i = 0; i < crashSignalCount; ++i) {
        if (crashSignals[i] == sig) sigaction(sig, &previousCrash[i], NULL);
    }
    errno = saved;
    // The signal stays blocked until return, so this re-raise is delivered
    // under the restored disposition; a hardware fault simply re-faults.
    raise(sig);
}

// The signal handlers and the settle timer below point into this image, but
// the dyld hook that inserts the loader may dlclose() it once its constructor
// returns (Dopamine's systemhook does). An unmapped loader leaves sa_handler and
// the pending dispatch_after_f pointing at whatever dyld maps there next: the
// timer then faults with SIGILL, the SIGILL handler address faults again with
// SIGILL blocked, and the thread re-faults at one PC forever (a full core in
// SpringBoard). Pin the image before handing out any such pointer; if it cannot
// be pinned, install nothing.
//
// The extra reference is deliberately never released: on iOS 15 dyld, an
// RTLD_NODELETE upgrade requested while the image's own initializer is still
// running does not survive the outer dlclose (measured on device: the image is
// unmapped anyway), whereas a held reference keeps it mapped.
static void *volatile selfHandle;

static bool hxPinSelf(void) {
    static atomic_int pinned;  // 0 unknown, 1 pinned, -1 failed
    int state = atomic_load(&pinned);
    if (state) return state > 0;
    Dl_info info;
    void *handle = NULL;
    if (dladdr((const void *)&hxPinSelf, &info) && info.dli_fname)
        handle = dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_NODELETE | RTLD_LAZY);
    selfHandle = handle;
    state = handle ? 1 : -1;
    atomic_store(&pinned, state);
    return state > 0;
}

void hxSafeArm(void) {
    if (!hxPinSelf()) return;
    bool expected = false;
    if (!atomic_compare_exchange_strong(&crashArmed, &expected, true)) return;
    struct sigaction action = {0};
    action.sa_handler = crashHandler;
    sigemptyset(&action.sa_mask);
    action.sa_flags = SA_ONSTACK;
    for (size_t i = 0; i < crashSignalCount; ++i)
        sigaction(crashSignals[i], &action, &previousCrash[i]);
}

void hxSafeLoading(const char *stem) {
    loadingStem = stem;
}

static void disarm(void *context) {
    (void)context;
    if (!atomic_load(&crashArmed)) return;
    for (size_t i = 0; i < crashSignalCount; ++i) {
        struct sigaction current;
        // Leave a handler that a tweak installed on top of ours in place.
        if (!sigaction(crashSignals[i], NULL, &current) && current.sa_handler == crashHandler)
            sigaction(crashSignals[i], &previousCrash[i], NULL);
    }
}

void hxSafeSettle(unsigned seconds) {
    if (!atomic_load(&crashArmed)) return;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)seconds * NSEC_PER_SEC),
                     dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, disarm);
}

static void exitSafeMode(int sig) {
    int saved = errno;
    unlink(HX_AUTO_SAFE_FLAG);
    unlink(HX_ELLEKIT_SAFE_FLAG);
    signal(sig, SIG_DFL);
    errno = saved;
    raise(sig);
}

void hxSafeResident(HXGate gate) {
    if (gate != HX_GATE_AUTO && gate != HX_GATE_ELLEKIT) return;
    char path[PATH_MAX];
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size)) return;
    const char *slash = strrchr(path, '/');
    if (!hxSafeIsSpringBoard(slash ? slash + 1 : path)) return;
    if (!hxPinSelf()) return;  // exitSafeMode must outlive a dlclose of the loader
    char reason[256] = "unreadable";
    int fd = open(gate == HX_GATE_AUTO ? HX_AUTO_SAFE_FLAG : HX_ELLEKIT_SAFE_FLAG,
                  O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd >= 0) {
        ssize_t n = read(fd, reason, sizeof reason - 1);
        reason[n > 0 ? n : 0] = 0;
        if (n <= 0) strlcpy(reason, "no reason recorded", sizeof reason);
        close(fd);
    }
    HXLogIdentity identity = {"SpringBoard", NULL, path, NULL};
    hxLogWrite(NULL, &identity, "safe mode active gate=%s reason=%s; respring or `hx_state safe-mode off` exits",
               gate == HX_GATE_AUTO ? "auto" : "ellekit", reason);
    struct sigaction action = {0};
    action.sa_handler = exitSafeMode;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
}
