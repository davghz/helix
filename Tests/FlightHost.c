// Owned fixture for compatibility with legacy v1 flight records.
#include "HelixFlight.h"
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Synthesize historical pair data through the original writer. New unknown
// exits must never create these holds, but users may already have them.
static int seedHistory(const char *image, const char *tweak, const char *count) {
    char *end;
    long observations = strtol(count, &end, 10);
    if (*end || observations < 1 || observations > 10) return 2;
    HXGenome *history = malloc(sizeof *history);
    if (!history) return 1;
    int dir = hxStoreOpen(HX_STATE_DIR, history);
    int rc = 1;
    if (dir >= 0) {
        HXGene *pair = hxGenomePair(history, image, "", tweak);
        if (pair) {
            for (long i = 0; i < observations; ++i)
                hxGenomeReport(history, pair, false, true);
            rc = hxStoreSave(dir, history) != 0;
        }
        close(dir);
    }
    free(history);
    return rc;
}

static int runFixtures(const char *image, const char *action, int count, char **paths) {
    HXFlight flight = {0};
    int loaded = 0;
    for (int i = 0; i < count; ++i) {
        const char *base = strrchr(paths[i], '/');
        base = base ? base + 1 : paths[i];
        size_t len = strlen(base);
        char stem[sizeof flight.attempts[0].tweak];
        if (len <= 6 || strcmp(base + len - 6, ".dylib") || len - 6 >= sizeof stem)
            return 2;
        memcpy(stem, base, len - 6);
        stem[len - 6] = 0;
        unsigned index = flight.count;
        int begin = hxFlightBegin(&flight, image, "", stem);
        if (begin == HX_BEGIN_QUARANTINED) {
            printf("legacy quarantine %s / %s\n", image, stem);
            continue;
        }
        if (begin != HX_BEGIN_OK) return 1;
        void *handle = dlopen(paths[i], RTLD_LOCAL | RTLD_NOW);
        if (hxFlightReturned(&flight, index, handle != NULL)) return 1;
        if (!handle) {
            fprintf(stderr, "fixture dlopen: %s\n", dlerror());
            return 1;
        }
        ++loaded;
    }
    printf("legacy loaded=%d\n", loaded);
    fflush(stdout);
    if (!strcmp(action, "wait")) pause();
    if (!strcmp(action, "settle") && flight.count) {
        sleep(5);
        return hxFlightSettle(&flight) != 0;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 5 && !strcmp(argv[1], "--seed-history"))
        return seedHistory(argv[2], argv[3], argv[4]);
    if (argc < 4) return 2;
    return runFixtures(argv[1], argv[2], argc - 3, argv + 3);
}
