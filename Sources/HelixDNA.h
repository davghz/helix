// Genome format and source API. An empty tweak identifies a legacy process gene.
#ifndef HELIX_DNA_H
#define HELIX_DNA_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <uuid/uuid.h>

#define HELIX_VERSION "1.1.0"
#define HX_MAX_GENES 512
#define HX_FORMAT 2
#define HX_DEFAULT_THRESHOLD 3
#define HX_MAX_THRESHOLD 5
#ifndef HX_STATE_DIR
#define HX_STATE_DIR "/var/mobile/Library/Helix"
#endif

enum { HXQ_REASON_NONE, HXQ_REASON_REPEATED_CRASH };
typedef struct {
    char bundle[192], bundleID[192];
    float fitness;
    uint32_t attempts, successes, crashes;
    uint64_t lastSeen;
    uint8_t enabled;
    char tweak[256];
    uint8_t quarantined, quarantineReason;
    uint32_t consecutiveCrashes;
    uuid_t breakBoot;
    uint64_t breakTime;
} HXGene;

typedef struct {
    uint32_t version, count;
    HXGene genes[HX_MAX_GENES];
    float mutationRate, crashPenalty, loadReward, dormancyThreshold;
    uint32_t generation;
    uint32_t threshold;
    uuid_t epoch;          // reset invalidates observations from earlier epochs
    uuid_t retired;        // replay file retirement after an interrupted commit
    uint32_t disposition;
} HXGenome;

// New source binds to sized v2 entry points. The framework also exports the
// original symbols for clients compiled with 0.3.0's smaller structures.
int hxGenomeLoad(HXGenome *g) __asm__("_hxGenomeLoadV2");
int hxGenomeSave(const HXGenome *g) __asm__("_hxGenomeSaveV2");
HXGene *hxGenomeObserve(HXGenome *g, const char *image, const char *bundleID) __asm__("_hxGenomeObserveV2");
void hxGenomeReport(HXGenome *g, HXGene *gene, bool loaded, bool crashed) __asm__("_hxGenomeReportV2");
void hxGenomeEvolve(HXGenome *g) __asm__("_hxGenomeEvolveV2");
bool hxGenomeShouldInject(const HXGenome *g, const char *image) __asm__("_hxGenomeShouldInjectV2");

void hxGenomeOutcome(HXGenome *g, HXGene *gene, bool loaded, bool crashed, bool updateStreak);
HXGene *hxGenomeFindPair(HXGenome *g, const char *image, const char *tweak);
HXGene *hxGenomePair(HXGenome *g, const char *image, const char *bundleID, const char *tweak);
void hxGenomeInit(HXGenome *g);
#endif
