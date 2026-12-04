// Binary bridge for framework clients with caller-allocated 0.3.0 genomes.
#include "HelixV1.h"
#include "HelixStore.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int v1Load(V1Genome *) __asm__("_hxGenomeLoad");
int v1Save(const V1Genome *) __asm__("_hxGenomeSave");
V1Gene *v1Observe(V1Genome *, const char *, const char *) __asm__("_hxGenomeObserve");
void v1Report(V1Genome *, V1Gene *, bool, bool) __asm__("_hxGenomeReport");
void v1Evolve(V1Genome *) __asm__("_hxGenomeEvolve");
bool v1ShouldInject(const V1Genome *, const char *) __asm__("_hxGenomeShouldInject");

static void compact(const HXGenome *g, V1Genome *old) {
    memset(old, 0, sizeof *old);
    old->version = 1;
    old->generation = g->generation;
    old->mutationRate = g->mutationRate;
    old->crashPenalty = g->crashPenalty;
    old->loadReward = g->loadReward;
    old->dormancyThreshold = g->dormancyThreshold;
    for (unsigned i = 0; i < g->count; ++i)
        if (!g->genes[i].tweak[0] && old->count < HX_V1_MAX_GENES)
            memcpy(&old->genes[old->count++], &g->genes[i], offsetof(V1Gene, enabled) + 1);
}

int v1Load(V1Genome *old) {
    HXGenome *g = malloc(sizeof *g);
    if (!g) return -1;
    int rc = hxGenomeLoad(g);
    unsigned processes = 0;
    for (unsigned i = 0; i < g->count; ++i) processes += !g->genes[i].tweak[0];
    if (processes > HX_V1_MAX_GENES) {
        rc = -1;
        errno = EOVERFLOW;
    }
    compact(g, old);
    free(g);
    return rc;
}

int v1Save(const V1Genome *old) {
    if (old->count > HX_V1_MAX_GENES) { errno = EINVAL; return -1; }
    HXGenome *g = malloc(sizeof *g);
    if (!g) return -1;
    int fd = hxStoreOpen(HX_STATE_DIR, g);
    int rc = -1;
    if (fd >= 0) {
        unsigned kept = 0;
        unsigned originalCount = g->count;
        for (unsigned i = 0; i < g->count; ++i)
            if (g->genes[i].tweak[0]) g->genes[kept++] = g->genes[i];
        if (originalCount - kept <= HX_V1_MAX_GENES && old->count <= HX_MAX_GENES - kept) {
            for (unsigned i = 0; i < old->count; ++i) {
                HXGene *p = &g->genes[kept++];
                memset(p, 0, sizeof *p);
                memcpy(p, &old->genes[i], offsetof(V1Gene, enabled) + 1);
            }
            g->count = kept;
            g->generation = old->generation;
            g->mutationRate = old->mutationRate;
            g->loadReward = old->loadReward;
            g->crashPenalty = old->crashPenalty;
            g->dormancyThreshold = old->dormancyThreshold;
            rc = hxStoreSave(fd, g);
        } else errno = ENOSPC;
        close(fd);
    }
    free(g);
    return rc;
}

V1Gene *v1Observe(V1Genome *old, const char *image, const char *bundleID) {
    if (old->count > HX_V1_MAX_GENES) return NULL;
    HXGenome *g = malloc(sizeof *g);
    if (!g) return NULL;
    hxExpandV1(g, old);
    HXGene *p = hxGenomeObserve(g, image, bundleID);
    V1Gene *result = NULL;
    if (p && p - g->genes < HX_V1_MAX_GENES) {
        result = &old->genes[p - g->genes];
        compact(g, old);
    }
    free(g);
    return result;
}

void v1Report(V1Genome *old, V1Gene *gene, bool loaded, bool crashed) {
    if (!gene || old->count > HX_V1_MAX_GENES) return;
    HXGenome *g = malloc(sizeof *g);
    if (!g) return;
    hxExpandV1(g, old);
    HXGene converted = {0};
    memcpy(&converted, gene, offsetof(V1Gene, enabled) + 1);
    hxGenomeReport(g, &converted, loaded, crashed);
    memcpy(gene, &converted, offsetof(V1Gene, enabled) + 1);
    free(g);
}

void v1Evolve(V1Genome *old) {
    if (old->count > HX_V1_MAX_GENES) return;
    HXGenome *g = malloc(sizeof *g);
    if (!g) return;
    hxExpandV1(g, old);
    hxGenomeEvolve(g);
    compact(g, old);
    free(g);
}

bool v1ShouldInject(const V1Genome *old, const char *image) {
    if (!image || !*image || old->count > HX_V1_MAX_GENES) return false;
    for (unsigned i = 0; i < old->count; ++i)
        if (!strcmp(old->genes[i].bundle, image)) return old->genes[i].enabled != 0;
    return true;
}
