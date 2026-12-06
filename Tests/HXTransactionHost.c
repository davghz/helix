#include "HXLoad.h"
#include "HXFilter.h"
#include <pthread.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int calls, stopAt, statError;
static char *safeValue = "1";
static const char *const keys[] = {"HX_DISABLE", "DISABLE_TWEAKS", "_MSSafeMode", "_SafeMode",
                                  HX_SAFE_MODE_FLAG, HX_MANUAL_SAFE_FLAG, HX_AUTO_SAFE_FLAG,
                                  HX_ELLEKIT_SAFE_FLAG};

static void visit(const char *key) {
    if (calls >= HX_GATE_ELLEKIT || strcmp(key, keys[calls])) exit(2);
    ++calls;
}

static char *mockEnv(const char *key) {
    visit(key);
    if (calls != stopAt) return NULL;
    return calls <= HX_GATE_DISABLE_TWEAKS ? "" : safeValue;
}

static int mockFlag(const char *path, struct stat *st) {
    (void)st;
    visit(path);
    errno = calls == stopAt ? statError : ENOENT;
    return errno == 0 ? 0 : -1;
}

static int gateTests(void) {
    const char *labels[] = {"all gates allow an ordinary launch",
                            "HX_DISABLE takes precedence even when empty",
                            "DISABLE_TWEAKS precedes filesystem access",
                            "_MSSafeMode requests safe mode before filesystem access",
                            "_SafeMode requests safe mode before filesystem access",
                            "bootstrap flag precedes manual and auto flags",
                            "manual flag precedes auto flag", "auto flag precedes ElleKit marker",
                            "ElleKit marker requests safe mode"};
    for (stopAt = 0; stopAt <= HX_GATE_ELLEKIT; ++stopAt) {
        calls = 0;
        int gate = hxLoadGateWith(mockEnv, mockFlag);
        int pass = gate == stopAt && calls == (stopAt ? stopAt : HX_GATE_ELLEKIT);
        printf("%s %s\n", pass ? "PASS" : "FAIL", labels[stopAt]);
        if (!pass) return 1;
    }
    for (stopAt = HX_GATE_BASE; stopAt <= HX_GATE_MANUAL; ++stopAt) {
        calls = 0;
        statError = EACCES;
        int pass = hxLoadGateWith(mockEnv, mockFlag) == stopAt && calls == stopAt;
        printf("%s indeterminate stat at jailbreak-owned gate %d stops immediately\n", pass ? "PASS" : "FAIL", stopAt);
        if (!pass) return 1;
    }
    // A container sandbox denies mobile's Library: the automatic flag reads
    // as absent and the launch proceeds to the ElleKit marker and loads.
    const int denials[] = {EACCES, EPERM};
    for (size_t i = 0; i < 2; ++i) {
        stopAt = HX_GATE_AUTO;
        calls = 0;
        statError = denials[i];
        int pass = hxLoadGateWith(mockEnv, mockFlag) == HX_GATE_OPEN && calls == HX_GATE_ELLEKIT;
        printf("%s sandbox denial (%s) of the automatic flag is not safe mode\n", pass ? "PASS" : "FAIL",
               denials[i] == EACCES ? "EACCES" : "EPERM");
        if (!pass) return 1;
    }
    stopAt = HX_GATE_AUTO;
    calls = 0;
    statError = EIO;
    int ioPass = hxLoadGateWith(mockEnv, mockFlag) == HX_GATE_AUTO && calls == HX_GATE_AUTO;
    printf("%s other indeterminate stat of the automatic flag still stops\n", ioPass ? "PASS" : "FAIL");
    if (!ioPass) return 1;
    stopAt = HX_GATE_ELLEKIT;
    calls = 0;
    int pass = hxLoadGateWith(mockEnv, mockFlag) == HX_GATE_OPEN && calls == stopAt;
    printf("%s inaccessible ElleKit marker follows upstream's presence check\n", pass ? "PASS" : "FAIL");
    if (!pass) return 1;

    for (stopAt = HX_GATE_MS_SAFE; stopAt <= HX_GATE_SAFE; ++stopAt) {
        char *const inactive[] = {"", "0", "2", "yes"};
        for (size_t i = 0; i < sizeof inactive / sizeof inactive[0]; ++i) {
            safeValue = inactive[i];
            calls = 0;
            if (hxLoadGateWith(mockEnv, mockFlag) != HX_GATE_OPEN) return 1;
        }
        safeValue = " 01";
        calls = 0;
        if (hxLoadGateWith(mockEnv, mockFlag) != stopAt) return 1;
        printf("PASS %s follows numeric safe-mode semantics\n", keys[stopAt - 1]);
    }
    return 0;
}

static const char *fixtureDir;

__attribute__((visibility("default")))
int HXFixtureReenter(void) {
    HXLoaderReport *r = calloc(1, sizeof *r);
    if (!r) return 0;
    int rc = HXLoaderRun(fixtureDir, "SpringBoard", "com.apple.springboard", r);
    int denied = rc < 0 && errno == EALREADY && !r->scanned;
    free(r);
    return denied;
}

static void *raceThread(void *context) {
    int *result = context;
    HXLoaderReport *report = calloc(1, sizeof *report);
    if (!report) return NULL;
    int rc = HXLoaderRun(fixtureDir, "SpringBoard", "com.apple.springboard", report);
    *result = rc == 1 ? 1 : (rc == -1 && errno == EALREADY ? 2 : 0);
    free(report);
    return NULL;
}

static int race(void) {
    pthread_t threads[8];
    int results[8] = {0}, owners = 0, refusals = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (pthread_create(&threads[i], NULL, raceThread, &results[i])) return 1;
    for (unsigned i = 0; i < 8; ++i) {
        if (pthread_join(threads[i], NULL)) return 1;
        owners += results[i] == 1;
        refusals += results[i] == 2;
    }
    printf("owners=%d refusals=%d\n", owners, refusals);
    return 0;
}

// Read a nominated pair without loading it.
static int inspectCandidate(const char *root, const char *alternateRoot, const char *stem,
                            const char *image, const char *bundle) {
    HXDiscovery files;
    if (hxDiscover(root, alternateRoot, &files)) return 1;
    bool ok = false;
    for (size_t i = 0; i < files.count; ++i) {
        const HXCandidate *c = &files.items[i];
        if (strcmp(c->stem, stem)) continue;
        const char *reason;
        HXMachO info;
        ok = !c->filterIssue && !c->partnerIssue &&
             hxFilterMatch(c->plist, image, bundle, &reason, NULL) == HX_FILTER_MATCH &&
             hxValidate(c->partner, &info, &reason) == 1;
        break;
    }
    printf("%s %s filter, pair and Mach-O header for %s\n", ok ? "PASS" : "FAIL", stem, image);
    hxDiscoverFree(&files);
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "gates")) return gateTests();
    if (argc == 3 && !strcmp(argv[1], "diagnose")) {
        char text[512];
        puts(hxLoadSignatureDiagnostic(argv[2], text, sizeof text) ? text : "generic dlopen failure");
        return 0;
    }
    if (argc == 7 && !strcmp(argv[1], "inspect"))
        return inspectCandidate(argv[2], argv[3], argv[4], argv[5], argv[6]);
    if (argc != 3 && !(argc == 4 && !strcmp(argv[1], "run"))) return 2;
    fixtureDir = argv[2];
    if (strcmp(argv[1], "disabled") != 0) {
        unsetenv("HX_DISABLE");
        unsetenv("DISABLE_TWEAKS");
    }
    // This bootstrap consumes both legacy variables during process startup.
    // Supply them in the owned host immediately before the entry under test.
    if (getenv("HX_TEST_MS_SAFE") && setenv("_MSSafeMode", "1", 1)) return 1;
    if (getenv("HX_TEST_SAFE") && setenv("_SafeMode", "1", 1)) return 1;
    if (!strcmp(argv[1], "race")) return race();
    if (!strcmp(argv[1], "constructor") || !strcmp(argv[1], "constructor-wait")) {
        void *loader = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
        if (!loader) { fprintf(stderr, "%s\n", dlerror()); return 1; }
        if (!strcmp(argv[1], "constructor")) return 0;
        // Stay resident like SpringBoard so the parent can deliver a signal.
        puts("ready");
        fflush(stdout);
        for (;;) pause();
    }
    HXLoaderReport *r = calloc(1, sizeof *r);
    if (!r) return 1;
    int rc;
    if (!strcmp(argv[1], "prepare")) {
        HXLoaderPlan *plan;
        if (HXLoaderPrepareV1(fixtureDir, "SpringBoard", "com.apple.springboard", r, &plan))
            return 1;
        puts("prepared");
        fflush(stdout);
        if (getchar() == EOF) return 1;
        rc = HXLoaderCommitV1(plan, r);
        int second = HXLoaderCommitV1(plan, r);
        printf("commit_once=%d\n", second == -1 && errno == EALREADY);
        HXLoaderPlanFreeV1(plan);
    } else {
        rc = HXLoaderRun(fixtureDir, argc == 4 ? argv[3] : "SpringBoard",
                         argc == 4 ? NULL : "com.apple.springboard", r);
    }
    printf("rc=%d safe=%d scanned=%u matched=%u loaded=%u failed=%u code=%d\n", rc,
           r->safe_mode, r->scanned, r->matched, r->loaded, r->failed, r->results[0].code);
    if (argc == 4) printf("detail=%s\n", r->results[0].detail);
    free(r);
    return 0;
}
