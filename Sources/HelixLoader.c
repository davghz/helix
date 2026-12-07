// Production entry and orchestration. Safe-mode checks precede identity
// lookup, allocation, journaling and logging in both entry paths.
#include "HXLoad.h"
#include "HXFilter.h"
#include "HelixStore.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *HXLoaderVersion(void) { return HX_LOADER_VERSION; }

static int identify(HXLoaderPlan *p, const char *image, const char *bundle, const void *entry) {
    uint32_t size = sizeof p->executable;
    Dl_info info;
    if (_NSGetExecutablePath(p->executable, &size) || !dladdr(entry, &info) || !info.dli_fname) {
        errno = EIO;
        return -1;
    }
    if (!image) {
        const char *slash = strrchr(p->executable, '/');
        image = slash ? slash + 1 : p->executable;
        CFBundleRef main = CFBundleGetMainBundle();
        CFStringRef identifier = main ? CFBundleGetIdentifier(main) : NULL;
        if (identifier && !CFStringGetCString(identifier, p->bundle, sizeof p->bundle,
                                              kCFStringEncodingUTF8)) {
            errno = EILSEQ;
            return -1;
        }
    }
    if (strlcpy(p->loader, info.dli_fname, sizeof p->loader) >= sizeof p->loader ||
        strlcpy(p->image, image, sizeof p->image) >= sizeof p->image ||
        (bundle && strlcpy(p->bundle, bundle, sizeof p->bundle) >= sizeof p->bundle)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strlcpy(p->report.image, p->image, sizeof p->report.image);
    strlcpy(p->report.bundleID, p->bundle, sizeof p->report.bundleID);
    return 0;
}

static bool alreadyAccepted(const HXLoaderPlan *p, size_t i) {
    const struct stat *current = &p->files.items[i].identity;
    for (size_t j = 0; j < i; ++j) {
        const struct stat *earlier = &p->files.items[j].identity;
        if (p->decisions[j].accepted && current->st_dev == earlier->st_dev &&
            current->st_ino == earlier->st_ino) return true;
    }
    return false;
}

// Every per-candidate problem (unreadable or invalid filter, unreadable or
// invalid partner, a file replaced since discovery, an unreadable policy) skips
// that candidate with a logged reason. Only plan-level allocation failure
// stops preparation; the remaining candidates are always evaluated.
static int decide(HXLoaderPlan *p, size_t i, HXGenome **snapshot) {
    HXCandidate *file = &p->files.items[i];
    HXJournalCandidate *record = &p->decisions[i];
    record->stem = file->stem;
    record->plistPath = file->plist[0] ? file->plist : file->plistEntry;
    record->partnerPath = file->partner[0] ? file->partner : file->partnerEntry;
    int code = HX_RES_UNKNOWN;
    const char *reason = file->filterIssue;
    struct stat readIdentity;
    int match = reason ? HX_FILTER_INVALID :
        hxFilterMatch(file->plist, p->image, p->bundle, &reason, &readIdentity);
    if (match == HX_FILTER_ERROR) {
        // An unreadable filter (EACCES on a 0600 plist, EIO, ...) is this
        // package's problem. Skip it; never take the other tweaks down.
        reason = hxLoadNote(p, i, reason, errno);
        match = HX_FILTER_INVALID;
    } else if (!file->filterIssue && !hxSameFile(&readIdentity, &file->plistIdentity)) {
        reason = hxLoadNote(p, i, "filter plist changed since discovery", ESTALE);
        match = HX_FILTER_INVALID;
    }
    if (match < 0) {
        ++p->report.skipped_bad_filter;
        code = HX_RES_BAD_FILTER;
    } else if (match) {
        ++p->report.matched;
        int valid = file->partnerIssue ? 0 : hxValidate(file->partner, &p->images[i], &reason);
        if (file->partnerIssue) {
            reason = file->partnerIssue;
            ++p->report.skipped_bad_pair;
            code = HX_RES_BAD_PAIR;
        } else if (valid < 0) {
            reason = hxLoadNote(p, i, reason ? reason : "cannot validate partner", errno);
            ++p->report.skipped_bad_pair;
            code = HX_RES_BAD_PAIR;
        } else if (!valid) {
            ++p->report.skipped_not_macho;
            code = HX_RES_NOT_MACHO;
        } else if (!hxSameFile(&file->identity, &p->images[i].identity)) {
            reason = hxLoadNote(p, i, "partner changed since discovery", ESTALE);
            ++p->report.failed;
            code = HX_RES_STATE_ERROR;
        } else {
            HXMachO *image = &p->images[i];
            record->identity = &image->identity;
            record->uuid = image->uuid;
            if (uuid_is_null(image->uuid)) record->sha256 = image->digest;
            if (!*snapshot) {
                *snapshot = malloc(sizeof **snapshot);
                if (!*snapshot) return -1;
                if (hxLoadReadPolicy(p, *snapshot)) {
                    p->policyError = errno ? errno : EIO;
                } else {
                    uuid_copy(p->epoch, (*snapshot)->epoch);
                    p->generation = (*snapshot)->generation;
                }
            }
            HXGene *pair = p->policyError ? NULL : hxGenomeFindPair(*snapshot, p->image, file->stem);
            if (p->policyError) {
                // A corrupt or unreadable (not merely denied) policy store
                // cannot prove that this pair is not quarantined.
                code = HX_RES_STATE_ERROR;
                reason = hxLoadNote(p, i, "cannot read quarantine policy", p->policyError);
                ++p->report.failed;
            } else if (pair && pair->quarantined) {
                code = HX_RES_QUARANTINED;
                reason = "pair quarantine";
                ++p->report.failed;
            } else if (alreadyAccepted(p, i)) {
                reason = "duplicate partner identity";
            } else {
                record->accepted = true;
                ++p->accepted;
                reason = "accepted";
            }
        }
    }
    record->reason = reason;
    hxLoadResult(p, i, code, reason);
    if (match || code != HX_RES_UNKNOWN)
        hxLogWrite(NULL, &p->identity, "stem=%s partner=%s matched=%d decision=%s",
                   file->stem, record->partnerPath, match == 1, reason);
    return 0;
}

static int prepare(const char *first, const char *second, const char *image, const char *bundle,
                   const void *entry, HXLoaderPlan **result, HXLoaderReport *out) {
    HXLoaderPlan *p = calloc(1, sizeof *p);
    HXGenome *snapshot = NULL;
    if (!p) {
        char path[PATH_MAX] = {0};
        uint32_t size = sizeof path;
        Dl_info info = {0};
        _NSGetExecutablePath(path, &size);
        dladdr(entry, &info);
        HXLogIdentity identity = {image, bundle, path, info.dli_fname};
        hxLogWrite(NULL, &identity, "cannot allocate loader plan");
        errno = ENOMEM;
        return -1;
    }
    p->owner = getpid();
    atomic_init(&p->committed, false);
    p->identity = (HXLogIdentity){p->image, p->bundle, p->executable, p->loader};
    if (identify(p, image, bundle, entry)) goto fail;
    if (hxLogIsGUI(&p->identity)) hxLogWrite(NULL, &p->identity, "prepare");
    // A package install can touch a root directory while it is listed. Retry
    // a few times instead of dropping every tweak for this launch.
    int discovered = -1;
    for (int attempt = 0; attempt < 3 && discovered; ++attempt) {
        discovered = hxDiscover(first, second, &p->files);
        if (discovered && errno != ESTALE) break;
    }
    if (discovered) goto fail;
    size_t count = p->files.count;
    if (count) {
        p->decisions = calloc(count, sizeof *p->decisions);
        p->images = calloc(count, sizeof *p->images);
        p->handles = calloc(count, sizeof *p->handles);
        p->notes = calloc(count, sizeof *p->notes);
        if (!p->decisions || !p->images || !p->handles || !p->notes) goto fail;
    }
    p->report.scanned = (uint32_t)count;
    for (size_t i = 0; i < count; ++i) if (decide(p, i, &snapshot)) goto fail;
    if (hxLoadPublishIntent(p)) goto fail;
    free(snapshot);
    if (out) *out = p->report;
    *result = p;
    return 0;
fail: {
        int error = errno;
        hxLogWrite(NULL, &p->identity, "preparation stopped error=%s", strerror(error));
        for (size_t i = 0; p->decisions && i < p->files.count; ++i)
            if (p->decisions[i].accepted) hxLoadResult(p, i, HX_RES_STATE_ERROR, strerror(error));
        p->report.failed += (uint32_t)p->accepted;
        if (out) *out = p->report;
        free(snapshot);
        HXLoaderPlanFreeV1(p);
        errno = error;
        return -1;
    }
}

int HXLoaderPrepareV1(const char *dir, const char *image, const char *bundleID,
                      HXLoaderReport *out, HXLoaderPlan **result) {
    HXGate gate = hxLoadGate();
    if (result) *result = NULL;
    if (out) memset(out, 0, sizeof *out);
    if (gate != HX_GATE_OPEN) {
        if (out) out->safe_mode = 1;
        errno = ECANCELED;
        return -1;
    }
    if (!result || !out || !dir || !*dir || !image || !*image) { errno = EINVAL; return -1; }
    if (hxLoadClaim()) return -1;
    return prepare(dir, NULL, image, bundleID, &HXLoaderPrepareV1, result, out);
}

int HXLoaderRun(const char *dir, const char *image, const char *bundleID, HXLoaderReport *out) {
    HXLoaderPlan *plan;
    if (HXLoaderPrepareV1(dir, image, bundleID, out, &plan)) return -1;
    int count = HXLoaderCommitV1(plan, out);
    int error = errno;
    HXLoaderPlanFreeV1(plan);
    errno = error;
    return count;
}

void hxLoaderRunFromAddress(const void *initializer) {
    // Holding Volume Up at boot (SpringBoard only) closes the gate for this
    // launch before it is read, matching ElleKit's MobileSafety trigger.
    hxSafeVolumeTrigger();
    HXGate gate = hxLoadGate();
    if (gate != HX_GATE_OPEN) {
        hxSafeResident(gate);
        return;
    }
    if (hxLoadClaim()) return;
    HXLoaderPlan *p;
    if (!prepare(HX_TWEAK_DIR, HX_TWEAK_DIR_ALT, NULL, NULL, initializer, &p, NULL)) {
        HXLoaderCommitV1(p, &p->report);
        HXLoaderPlanFreeV1(p);
    }
}

void HXLoaderRunDefaults(void) { hxLoaderRunFromAddress(&HXLoaderRunDefaults); }

#ifdef HX_WITH_CONSTRUCTOR
__attribute__((constructor))
static void hx_loader_boot(void) { hxLoaderRunFromAddress(&hx_loader_boot); }
#endif
