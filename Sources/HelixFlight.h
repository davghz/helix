#ifndef HELIX_FLIGHT_H
#define HELIX_FLIGHT_H
#include "HelixStore.h"
#include <sys/types.h>

enum { HX_LOADING = 1, HX_RETURNED, HX_FAILED };
typedef struct {
    uint64_t began;
    char image[192], bundleID[192], tweak[256];
    uint32_t generation;
    uint32_t phase;
} HXAttempt;

typedef struct {
    uint32_t version, count, generation;
    int32_t pid;
    uuid_t id, boot, epoch;
    uint64_t processStart;
    char image[192], bundleID[192];
    HXAttempt attempts[HX_MAX_GENES];
} HXFlight;

enum { HX_BEGIN_OK, HX_BEGIN_QUARANTINED, HX_BEGIN_DORMANT };
int hxFlightBegin(HXFlight *f, const char *image, const char *bundleID, const char *tweak);
int hxFlightReturned(HXFlight *f, unsigned index, bool loaded);
int hxFlightSettle(HXFlight *f);
// Pass zero to keep the last valid active threshold.
int hxFlightCheck(const char *directory, unsigned threshold);
#endif
