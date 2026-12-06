// Own one transaction and its dlopen references for this process.
#include "HXLoad.h"
#include "HelixStore.h"
#include <dlfcn.h>
#include <errno.h>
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
    for (size_t i = 0; i < sizeof flags / sizeof flags[0]; ++i)
        if (probe(flags[i], &st) == 0 || errno != ENOENT) return HX_GATE_BASE + i;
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

static bool sameEntry(const char *entry, const char *canonical, const struct stat *expected) {
    struct stat st;
    return !stat(canonical, &st) && hxSameFile(&st, expected) &&
           !stat(entry, &st) && hxSameFile(&st, expected);
}

static int checkFiles(HXLoaderPlan *p, size_t i) {
    const HXCandidate *c = &p->files.items[i];
    if (sameEntry(c->plistEntry, c->plist, &c->plistIdentity) &&
        sameEntry(c->partnerEntry, c->partner, &p->images[i].identity)) return 0;
    hxLoadResult(p, i, HX_RES_STATE_ERROR, "package file changed");
    hxLogWrite(NULL, &p->identity, "package file changed stem=%s partner=%s", c->stem, c->partner);
    errno = ESTALE;
    return -1;
}

static int checkAllFiles(HXLoaderPlan *p, uint32_t *blocked) {
    for (size_t i = 0; i < p->files.count; ++i) {
        if (p->decisions[i].accepted && checkFiles(p, i)) {
            if (blocked) *blocked = (uint32_t)i;
            return -1;
        }
    }
    return 0;
}

int hxLoadPublishIntent(HXLoaderPlan *p) {
    if (!p->report.matched) return 0;
    if (checkAllFiles(p, NULL)) return -1;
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

static int checkPolicy(HXLoaderPlan *p, size_t i, HXGenome *snapshot) {
    if (hxStoreReadSnapshot(HX_STATE_DIR, snapshot) < 0) return -1;
    if (uuid_compare(snapshot->epoch, p->epoch)) { errno = ESTALE; return -1; }
    HXGene *pair = hxGenomeFindPair(snapshot, p->image, p->files.items[i].stem);
    if (pair && pair->quarantined) { errno = ECANCELED; return -1; }
    return 0;
}

static int mayLoad(HXLoaderPlan *p, size_t i, HXGenome *snapshot) {
    if (hxLoadGate() != HX_GATE_OPEN) {
        p->report.safe_mode = 1;
        errno = ECANCELED;
        return -1;
    }
    if (checkPolicy(p, i, snapshot)) return -1;
    return checkFiles(p, i);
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

static int loadOne(HXLoaderPlan *p, size_t i, HXGenome *snapshot) {
    const HXCandidate *c = &p->files.items[i];
    const unsigned char *uuid = p->images[i].uuid;
    if (mayLoad(p, i, snapshot)) return -1;
    if (hxJournalRecord(p->journal, HX_JOURNAL_BEGIN, (uint32_t)i, uuid, 0))
        evidenceLost(p, "BEGIN");
    if (mayLoad(p, i, snapshot)) return -1;
    // No process lock or store lock is held across third-party code.
    dlerror();
    void *handle = dlopen(c->partner, RTLD_NOW | RTLD_LOCAL);
    char detail[HX_JOURNAL_DETAIL_MAX + 1];
    const char *message = handle ? "loaded" : dlerror();
    char signature[NAME_MAX + 80];
    bool badSignature = !handle && message && hxLoadSignatureDiagnostic(message, signature, sizeof signature);
    int code = handle ? HX_RES_LOADED : HX_RES_DLOPEN_FAIL;
    if (badSignature) code = HX_RES_CODE_SIGNATURE;
    strlcpy(detail, message ? message : "dlopen failed", sizeof detail);
    int rc = handle ? hxJournalRecord(p->journal, HX_JOURNAL_RETURNED, (uint32_t)i, uuid, 0)
                    : hxJournalFailed(p->journal, (uint32_t)i, uuid,
                                      badSignature ? HX_RES_CODE_SIGNATURE : -1, detail);
    if (rc) evidenceLost(p, handle ? "RETURNED" : "FAILED");
    if (handle) {
        p->handles[i] = handle;
        ++p->report.loaded;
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
    if (checkAllFiles(p, &blocked)) goto done;
    if (p->accepted && !(snapshot = malloc(sizeof *snapshot))) goto done;
    for (size_t i = 0; i < p->files.count; ++i) {
        if (p->decisions[i].accepted && loadOne(p, i, snapshot)) {
            blocked = (uint32_t)i;
            goto done;
        }
    }
    rc = (int)p->report.loaded;
done:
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
    hxDiscoverFree(&p->files);
    free(p);
}
