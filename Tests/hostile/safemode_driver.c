// Host test for the SpringBoard safe-mode UX logic added for ElleKit parity.
// Exercises the two pieces that are pure enough to run off-device:
//   1. hxSafeVolumeShouldTrigger  - the volume-up trigger decision (must never
//      fire except on a SpringBoard launch with the button positively down).
//   2. hxLoadGateWith             - that a written automatic/ElleKit flag closes
//      the gate to exactly the dispositions the resident handles (AUTO/ELLEKIT),
//      while a manual flag maps elsewhere and env routes still work.
//
// Compiled against the real Sources/HXLoad.c with ASAN+UBSan by run.sh, with
// the HX_*_SAFE_FLAG paths redirected under a temp dir via -D. The IOKit poll
// and the UIKit indicator cannot run here (no HID service, no UIKit); they are
// compiled for link coverage but never called.
#include "HXLoad.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// --- stubs for loader machinery HXLoad.c links against but we do not drive ---
int hxStoreReadSnapshot(const char *d, HXGenome *g) { (void)d; (void)g; return 0; }
void hxGenomeInit(HXGenome *g) { (void)g; }
HXGene *hxGenomeFindPair(HXGenome *g, const char *i, const char *t) { (void)g; (void)i; (void)t; return 0; }
int hxLogWrite(const char *p, const HXLogIdentity *id, const char *f, ...) { (void)p; (void)id; (void)f; return 0; }
bool hxLogIsGUI(const HXLogIdentity *id) { (void)id; return false; }
HXJournal *hxJournalPrepare(const char *s, const HXLogIdentity *id, const HXJournalCandidate *c,
                            size_t n, const unsigned char *e, uint32_t g) {
    (void)s; (void)id; (void)c; (void)n; (void)e; (void)g; return 0;
}
int hxJournalRecord(HXJournal *j, HXJournalPhase p, uint32_t i, const unsigned char *u, int32_t r) {
    (void)j; (void)p; (void)i; (void)u; (void)r; return 0;
}
int hxJournalFailed(HXJournal *j, uint32_t i, const unsigned char *u, int32_t r, const char *d) {
    (void)j; (void)i; (void)u; (void)r; (void)d; return 0;
}
void hxJournalClose(HXJournal *j) { (void)j; }
void hxDiscoverFree(HXDiscovery *o) { (void)o; }
int hxSameFile(const struct stat *a, const struct stat *b) { (void)a; (void)b; return 0; }

static char *emptyEnv(const char *n) { (void)n; return 0; }
static const char *g_safeMode;   // value returned for "_SafeMode"
static char *safeModeEnv(const char *n) {
    return (g_safeMode && !strcmp(n, "_SafeMode")) ? (char *)g_safeMode : 0;
}

static int fails;
#define CHECK(cond) do { if (!(cond)) { printf("   FAIL: %s (line %d)\n", #cond, __LINE__); fails++; } } while (0)

static void touch(const char *p) {
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { (void)!write(fd, "x", 1); close(fd); }
}
static void clearFlags(void) {
    unlink(HX_AUTO_SAFE_FLAG); unlink(HX_ELLEKIT_SAFE_FLAG);
    unlink(HX_MANUAL_SAFE_FLAG); unlink(HX_SAFE_MODE_FLAG);
}

int main(void) {
    // 1. Trigger decision: only (SpringBoard, button down) may fire. An absent
    //    or unreadable button (-1) and a released button (0) never trigger, and
    //    no non-SpringBoard process ever triggers.
    CHECK(hxSafeVolumeShouldTrigger(true, 1) == true);
    CHECK(hxSafeVolumeShouldTrigger(true, 0) == false);
    CHECK(hxSafeVolumeShouldTrigger(true, -1) == false);
    CHECK(hxSafeVolumeShouldTrigger(false, 1) == false);
    CHECK(hxSafeVolumeShouldTrigger(false, 0) == false);
    CHECK(hxSafeVolumeShouldTrigger(false, -1) == false);

    // 2. Flag handling / gate mapping with a real lstat probe over redirected
    //    flag paths. Writing the automatic flag (what the trigger and the crash
    //    handler both write) must close the gate to HX_GATE_AUTO.
    clearFlags();
    CHECK(hxLoadGateWith(emptyEnv, lstat) == HX_GATE_OPEN);

    touch(HX_AUTO_SAFE_FLAG);
    CHECK(hxLoadGateWith(emptyEnv, lstat) == HX_GATE_AUTO);
    clearFlags();

    touch(HX_ELLEKIT_SAFE_FLAG);
    CHECK(hxLoadGateWith(emptyEnv, lstat) == HX_GATE_ELLEKIT);
    clearFlags();

    touch(HX_MANUAL_SAFE_FLAG);
    CHECK(hxLoadGateWith(emptyEnv, lstat) == HX_GATE_MANUAL);
    clearFlags();

    g_safeMode = "1";
    CHECK(hxLoadGateWith(safeModeEnv, lstat) == HX_GATE_SAFE);
    g_safeMode = 0;

    // The indicator + respring-clear resident acts only on the this-boot
    // dispositions, which must stay distinct from the persistent manual one.
    CHECK(HX_GATE_AUTO != HX_GATE_MANUAL);
    CHECK(HX_GATE_ELLEKIT != HX_GATE_MANUAL);

    if (fails) { printf("   SAFE-MODE DRIVER: %d FAILURE(S)\n", fails); return 1; }
    puts("   SAFE-MODE DRIVER: all checks passed");
    return 0;
}
