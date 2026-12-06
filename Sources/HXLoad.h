#ifndef HX_LOAD_H
#define HX_LOAD_H

#include "HelixLoader.h"
#include "HXDiscover.h"
#include "HXJournal.h"
#include "HXValidate.h"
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
};

void hxLoadResult(HXLoaderPlan *plan, size_t index, int code, const char *reason);
int hxLoadPublishIntent(HXLoaderPlan *plan);
void hxLoaderRunFromAddress(const void *initializer);
#endif
