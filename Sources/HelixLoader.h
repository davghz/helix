// HelixLoader.h - the system tweak loader.
//
// This is the library Dopamine's systemhook.dylib inserts into every process.
// It is the thing that actually reads filter plists and dlopen()s tweak
// dylibs. Everything here is deliberately testable from an owned process:
// HXLoaderRun takes an explicit directory and process identity, so the engine
// can be exercised without being inserted anywhere.
#ifndef HELIX_LOADER_H
#define HELIX_LOADER_H

#include <stdint.h>

#define HX_LOADER_VERSION "1.0.0"
#define HX_MAX_RESULTS 256

// Outcome codes for one candidate pair.
enum {
    HX_RES_UNKNOWN      = 0,
    HX_RES_LOADED       = 1,   // dlopen succeeded
    HX_RES_NOT_MACHO    = 2,   // partner exists but is not a mach-o image
    HX_RES_BAD_PAIR     = 3,   // .dylib partner missing or not a regular file
    HX_RES_DLOPEN_FAIL  = 4,   // dlopen returned NULL
    HX_RES_DORMANT      = 5,   // reserved legacy outcome
    HX_RES_QUARANTINED  = 7,
    HX_RES_STATE_ERROR  = 8,
    HX_RES_CODE_SIGNATURE = 9, // dyld reported a missing or invalid code signature
    HX_RES_BAD_FILTER   = 6,   // plist did not parse / no usable Filter
};

typedef struct {
    char name[64];      // plist stem
    int  ok;            // 1 == loaded
    int  code;          // enum above
    char detail[192];   // dlerror() text or the reason
} HXLoadResult;

typedef struct {
    uint32_t scanned;          // *.plist files examined
    uint32_t matched;          // filter accepted this process
    uint32_t loaded;           // dlopen succeeded
    uint32_t failed;           // matched but not loaded
    uint32_t skipped_bad_pair;
    uint32_t skipped_not_macho;
    uint32_t skipped_bad_filter;
    uint32_t dormant;          // reserved legacy counter
    int      safe_mode;        // 1 == loader refused to run at all
    char     image[192];
    char     bundleID[192];
    HXLoadResult results[HX_MAX_RESULTS];
} HXLoaderReport;

// Scan `dir` as `image`/`bundleID`. Returns the number of tweaks loaded, or a
// negative value only on refusal (safe mode, EALREADY, preparation failure).
// A per-tweak problem skips that tweak and is reported in out->results.
__attribute__((visibility("default")))
int HXLoaderRun(const char *dir, const char *image, const char *bundleID,
                HXLoaderReport *out);

// Prepare attempts to record the complete intent before any constructor runs.
// A process can claim one transaction, including an empty or abandoned one.
// Commit and free require a successful prepare. The owner frees the plan
// after all users return. Commit is single-use, including on failure.
// On an aborted commit, out->loaded reports any successful earlier calls.
typedef struct HXLoaderPlan HXLoaderPlan;
__attribute__((visibility("default")))
int HXLoaderPrepareV1(const char *dir, const char *image, const char *bundleID,
                      HXLoaderReport *out, HXLoaderPlan **plan);
__attribute__((visibility("default")))
int HXLoaderCommitV1(HXLoaderPlan *plan, HXLoaderReport *out);
__attribute__((visibility("default")))
void HXLoaderPlanFreeV1(HXLoaderPlan *plan);

// Constructor entry for the two default package roots.
__attribute__((visibility("default")))
void HXLoaderRunDefaults(void);

__attribute__((visibility("default")))
const char *HXLoaderVersion(void);

#endif
