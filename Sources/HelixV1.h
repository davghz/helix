#ifndef HELIX_V1_H
#define HELIX_V1_H
#include "HelixDNA.h"
#define HX_V1_MAX_GENES 256

// Frozen arm64 layout from 0.3.0, including ABI padding before the tail.
typedef struct {
    char bundle[192], bundleID[192];
    float fitness;
    uint32_t attempts, successes, crashes;
    uint64_t lastSeen;
    uint8_t enabled;
} V1Gene;

typedef struct {
    uint32_t version, count;
    V1Gene genes[HX_V1_MAX_GENES];
    float mutationRate, crashPenalty, loadReward, dormancyThreshold;
    uint32_t generation;
} V1Genome;
_Static_assert(sizeof(V1Genome) == 106528, "v1 layout changed");

void hxExpandV1(HXGenome *g, const V1Genome *old);
#endif
