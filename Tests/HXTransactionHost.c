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
static const char *const keys[] = {"HX_DISABLE", "DISABLE_TWEAKS", HX_SAFE_MODE_FLAG,
                                  HX_MANUAL_SAFE_FLAG, HX_AUTO_SAFE_FLAG};

static void visit(const char *key) {
    if (calls >= 5 || strcmp(key, keys[calls])) exit(2);
    ++calls;
}

static char *mockEnv(const char *key) {
    visit(key);
    return calls == stopAt ? "" : NULL;
}

static int mockFlag(const char *path, struct stat *st) {
    (void)st;
    visit(path);
    errno = calls == stopAt ? statError : ENOENT;
    return errno == 0 ? 0 : -1;
}

static int gateTests(void) {
    const char *labels[] = {"all five gates allow only definite absence",
                            "HX_DISABLE takes precedence even when empty",
                            "DISABLE_TWEAKS precedes filesystem access",
                            "bootstrap flag precedes manual and auto flags",
                            "manual flag precedes auto flag", "auto flag checked last"};
    for (stopAt = 0; stopAt <= 5; ++stopAt) {
        calls = 0;
        int gate = hxLoadGateWith(mockEnv, mockFlag);
        int pass = gate == stopAt && calls == (stopAt ? stopAt : 5);
        printf("%s %s\n", pass ? "PASS" : "FAIL", labels[stopAt]);
        if (!pass) return 1;
    }
    for (stopAt = 3; stopAt <= 5; ++stopAt) {
        calls = 0;
        statError = EACCES;
        int pass = hxLoadGateWith(mockEnv, mockFlag) == stopAt && calls == stopAt;
        printf("%s indeterminate stat at gate %d stops immediately\n", pass ? "PASS" : "FAIL", stopAt);
        if (!pass) return 1;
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

// Inspect the two actual consumers with no call to the load module.
static int inspectInstalled(const char *root) {
    HXDiscovery files;
    if (hxDiscover(root, "/var/jb/Library/MobileSubstrate/DynamicLibraries", &files)) return 1;
    int found = 0;
    for (size_t i = 0; i < files.count; ++i) {
        const HXCandidate *c = &files.items[i];
        bool springboard = !strcmp(c->stem, "CustomCoverLS");
        if (!springboard && strcmp(c->stem, "PreferenceLoader")) continue;
        const char *image = springboard ? "SpringBoard" : "Preferences";
        const char *bundle = springboard ? "com.apple.springboard" : "com.apple.Preferences";
        const char *reason;
        HXMachO info;
        bool ok = !c->filterIssue && !c->partnerIssue &&
                  hxFilterMatch(c->plist, image, bundle, &reason, NULL) == HX_FILTER_MATCH &&
                  hxValidate(c->partner, &info, &reason) == 1;
        printf("%s installed %s filter, pair and Mach-O header for %s\n",
               ok ? "PASS" : "FAIL", c->stem, image);
        if (ok) ++found;
    }
    hxDiscoverFree(&files);
    return found == 2 ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "gates")) return gateTests();
    if (argc == 3 && !strcmp(argv[1], "diagnose")) {
        char text[512];
        puts(hxLoadSignatureDiagnostic(argv[2], text, sizeof text) ? text : "generic dlopen failure");
        return 0;
    }
    if (argc != 3 && !(argc == 4 && !strcmp(argv[1], "run"))) return 2;
    fixtureDir = argv[2];
    if (!strcmp(argv[1], "inspect")) return inspectInstalled(fixtureDir);
    if (strcmp(argv[1], "disabled") != 0) {
        unsetenv("HX_DISABLE");
        unsetenv("DISABLE_TWEAKS");
    }
    if (!strcmp(argv[1], "race")) return race();
    if (!strcmp(argv[1], "constructor")) {
        void *loader = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
        if (!loader) { fprintf(stderr, "%s\n", dlerror()); return 1; }
        return 0;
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
