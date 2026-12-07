#ifndef HX_LOAD_H
#define HX_LOAD_H

#include "HelixLoader.h"
#include "HXDiscover.h"
#include "HXJournal.h"
#include "HXValidate.h"
#include "HelixStore.h"
#include <stdatomic.h>
#include <sys/types.h>
#include <uuid/uuid.h>

#ifndef HX_SAFE_MODE_FLAG
#define HX_SAFE_MODE_FLAG "/var/jb/basebin/.safe_mode"
#endif
#ifndef HX_MANUAL_SAFE_FLAG
#define HX_MANUAL_SAFE_FLAG "/var/jb/var/lib/helix/manual.safe"
#endif
#ifndef HX_AUTO_SAFE_FLAG
#define HX_AUTO_SAFE_FLAG "/var/mobile/Library/Helix/auto.safe"
#endif
#ifndef HX_ELLEKIT_SAFE_FLAG
#define HX_ELLEKIT_SAFE_FLAG "/var/mobile/.eksafemode"
#endif
// After SpringBoard's tweaks return, a crash within this many seconds still
// raises the automatic safe-mode flag (ElleKit raises it for any crash).
#ifndef HX_SAFE_SETTLE_SECONDS
#define HX_SAFE_SETTLE_SECONDS 30
#endif

typedef enum {
    HX_GATE_OPEN, HX_GATE_DISABLE, HX_GATE_DISABLE_TWEAKS,
    HX_GATE_MS_SAFE, HX_GATE_SAFE, HX_GATE_BASE, HX_GATE_MANUAL, HX_GATE_AUTO,
    HX_GATE_ELLEKIT
} HXGate;
HXGate hxLoadGateWith(char *(*env)(const char *), int (*probe)(const char *, struct stat *));
HXGate hxLoadGate(void);
int hxLoadClaim(void);
bool hxLoadSignatureDiagnostic(const char *message, char *out, size_t capacity);

struct HXLoaderPlan {
    pid_t owner;
    atomic_bool committed;
    HXLogIdentity identity;
    char image[PATH_MAX], bundle[PATH_MAX], executable[PATH_MAX], loader[PATH_MAX];
    HXDiscovery files;
    HXJournalCandidate *decisions;
    HXMachO *images;
    void **handles;
    HXLoaderReport report;
    size_t accepted;
    uuid_t epoch;
    uint32_t generation;
    HXJournal *journal;
    char (*notes)[160];     // per-candidate reason text that carries an errno
    bool policyDenied;      // the sandbox denied the policy store; logged once
    int policyError;        // sticky errno of an unreadable (not denied) policy store
};

void hxLoadResult(HXLoaderPlan *plan, size_t index, int code, const char *reason);
int hxLoadPublishIntent(HXLoaderPlan *plan);
void hxLoaderRunFromAddress(const void *initializer);
// Format "reason: strerror(error)" into the candidate's note. 0 returns reason.
const char *hxLoadNote(HXLoaderPlan *plan, size_t index, const char *reason, int error);
// Read the quarantine policy. A sandbox denial reads as an empty policy.
int hxLoadReadPolicy(HXLoaderPlan *plan, HXGenome *snapshot);

// SpringBoard safe mode. Arm installs crash handlers that raise the automatic
// flag; Disarm restores them after the settle period. Resident runs only when a
// flag gate is closed: in SpringBoard it clears both flags on SIGTERM/SIGINT.
bool hxSafeIsSpringBoard(const char *image);
void hxSafeArm(void);
void hxSafeLoading(const char *stem);
void hxSafeSettle(unsigned seconds);
void hxSafeResident(HXGate gate);

// Volume-up-held-at-boot trigger (ElleKit MobileSafety parity). Called from the
// loader entry before the gate is read: in SpringBoard only, if Volume Up is
// held it writes the automatic safe flag so this launch comes up in safe mode.
// The decision is factored out as a pure, host-tested predicate: a probe of 1
// means the button is down, 0 means up, -1 means the state could not be read.
void hxSafeVolumeTrigger(void);
bool hxSafeVolumeShouldTrigger(bool isSpringBoard, int volumeProbe);
#endif
