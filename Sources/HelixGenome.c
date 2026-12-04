#include "HelixDNA.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

static uint64_t hx_now(void) { return (uint64_t)time(NULL); }

// xorshift, seeded per-process so two Helixes don't mutate in lockstep
static _Thread_local uint32_t hx_rand_state;
static uint32_t hx_rand(void) {
    if (!hx_rand_state) {
        hx_rand_state = (uint32_t)time(NULL) ^ ((uint32_t)getpid() << 16) ^ 0x9e3779b9u;
        if (!hx_rand_state) hx_rand_state = 1;
    }
    uint32_t x = hx_rand_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    hx_rand_state = x;
    return x;
}
static float hx_randf(void) { return (hx_rand() >> 8) / 16777216.0f; }

HXGene *hxGenomeFindPair(HXGenome *g, const char *image, const char *tweak) {
    for (uint32_t i = 0; i < g->count; i++)
        if (!strcmp(g->genes[i].bundle, image) && !strcmp(g->genes[i].tweak, tweak))
            return &g->genes[i];
    return NULL;
}

HXGene *hxGenomeObserve(HXGenome *g, const char *image, const char *bundleID) {
    return hxGenomePair(g, image, bundleID, "");
}

HXGene *hxGenomePair(HXGenome *g, const char *image, const char *bundleID, const char *tweak) {
    if (!image || !*image || strlen(image) >= sizeof g->genes[0].bundle ||
        !tweak || strlen(tweak) >= sizeof g->genes[0].tweak ||
        (bundleID && strlen(bundleID) >= sizeof g->genes[0].bundleID)) {
        errno = EINVAL;
        return NULL;
    }
    HXGene *gene = hxGenomeFindPair(g, image, tweak);
    if (gene) {
        gene->lastSeen = hx_now();
        return gene;
    }
    if (g->count >= HX_MAX_GENES) { errno = ENOSPC; return NULL; }

    gene = &g->genes[g->count++];
    memset(gene, 0, sizeof *gene);
    strncpy(gene->bundle, image, sizeof gene->bundle - 1);
    if (bundleID) strncpy(gene->bundleID, bundleID, sizeof gene->bundleID - 1);
    strcpy(gene->tweak, tweak);
    gene->fitness = 0.0f;
    gene->enabled = 1;      // unknown process: worth one try
    gene->lastSeen = hx_now();
    return gene;
}

void hxGenomeReport(HXGenome *g, HXGene *gene, bool loaded, bool crashed) {
    hxGenomeOutcome(g, gene, loaded, crashed, true);
}

void hxGenomeOutcome(HXGenome *g, HXGene *gene, bool loaded, bool crashed, bool updateStreak) {
    if (!gene) return;
    gene->attempts++;
    if (loaded) gene->successes++;
    if (crashed) gene->crashes++;

    // reward/penalise, then decay toward zero so old evidence fades
    float delta = 0.0f;
    if (loaded && !crashed) delta += g->loadReward;
    if (crashed) delta -= g->crashPenalty;
    if (!loaded && !crashed) delta -= 0.25f;   // wasted attempt
    gene->fitness = gene->fitness * 0.85f + delta;

    if (gene->tweak[0]) {
        if (!updateStreak) return;
        if (crashed) {
            if (gene->consecutiveCrashes < UINT32_MAX) gene->consecutiveCrashes++;
            if (gene->consecutiveCrashes >= g->threshold) {
                gene->quarantined = 1;
                gene->quarantineReason = HXQ_REASON_REPEATED_CRASH;
                gene->enabled = 0;
            }
        } else {
            gene->consecutiveCrashes = 0;
        }
        return;
    }
    if (gene->fitness < g->dormancyThreshold) gene->enabled = 0;
}

void hxGenomeEvolve(HXGenome *g) {
    g->generation++;
    uint32_t mutated = 0;
    (void)mutated;

    for (uint32_t i = 0; i < g->count; i++) {
        HXGene *gene = &g->genes[i];

        if (gene->tweak[0]) continue;  // pair retries are controlled by quarantine

        // diversity: occasionally wake a dormant gene to re-test it
        if (!gene->enabled && hx_randf() < g->mutationRate * 0.5f) {
            gene->enabled = 1;
            gene->fitness *= 0.5f;
            mutated++;
            continue;
        }
        // mutation: a healthy gene can be down-weighted if it keeps crashing
        if (gene->enabled && hx_randf() < g->mutationRate) {
            if (gene->attempts >= 3 &&
                (float)gene->crashes / (float)gene->attempts > 0.34f) {
                gene->fitness -= g->crashPenalty;
                gene->enabled = 0;
                mutated++;
            }
        }
    }

    // the strategy itself drifts: if we are crashing a lot, get conservative
    uint32_t totalAttempts = 0, totalCrashes = 0;
    for (uint32_t i = 0; i < g->count; i++) {
        totalAttempts += g->genes[i].attempts;
        totalCrashes  += g->genes[i].crashes;
    }
    if (totalAttempts > 0) {
        float crashRate = (float)totalCrashes / (float)totalAttempts;
        if (crashRate > 0.25f) {
            g->mutationRate = fmaxf(0.02f, g->mutationRate * 0.9f);
            g->dormancyThreshold = fmaxf(-4.0f, g->dormancyThreshold - 0.1f);
            g->crashPenalty = fminf(8.0f, g->crashPenalty * 1.05f);
        } else if (crashRate < 0.05f) {
            g->mutationRate = fminf(0.30f, g->mutationRate * 1.02f);
        }
    }
}

bool hxGenomeShouldInject(const HXGenome *g, const char *image) {
    if (!image || !*image) return false;
    for (uint32_t i = 0; i < g->count; i++) {
        if (!g->genes[i].tweak[0] && !strcmp(g->genes[i].bundle, image))
            return g->genes[i].enabled != 0;
    }
    return true;   // unseen process: one free try, we learn from it
}
