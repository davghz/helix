#import <Foundation/Foundation.h>
#include "HelixStore.h"
#include <errno.h>
#include <time.h>
#include <unistd.h>

static int list(const HXGenome *g, bool json) {
    NSMutableArray *rows = [NSMutableArray array];
    if (!json) printf("Generation %u, active threshold %u\n", g->generation, g->threshold);
    for (unsigned i = 0; i < g->count; ++i) {
        const HXGene *p = &g->genes[i];
        const char *reason = p->quarantineReason ? "repeated_crash" : "none";
        if (json) {
            NSString *process = [NSString stringWithUTF8String:p->bundle];
            NSString *bundle = [NSString stringWithUTF8String:p->bundleID];
            NSString *tweak = [NSString stringWithUTF8String:p->tweak];
            if (!process || !bundle || !tweak) { errno = EILSEQ; return -1; }
            [rows addObject:@{@"process":process, @"bundleID":bundle, @"tweak":tweak,
                @"fitness":@(p->fitness), @"attempts":@(p->attempts), @"successes":@(p->successes),
                @"crashes":@(p->crashes), @"consecutiveCrashes":@(p->consecutiveCrashes),
                @"quarantined":[NSNumber numberWithBool:p->quarantined], @"reason":@(reason),
                @"enabled":[NSNumber numberWithBool:p->enabled], @"lastSeen":@(p->lastSeen)}];
        } else {
            printf("%s / %s  fitness=%.2f attempts=%u successes=%u crashes=%u streak=%u "
                   "enabled=%u quarantined=%u reason=%s\n", p->bundle,
                   p->tweak[0] ? p->tweak : "(process)", p->fitness, p->attempts,
                   p->successes, p->crashes, p->consecutiveCrashes, p->enabled, p->quarantined, reason);
        }
    }
    if (json) {
        NSDictionary *object = @{@"version":@(g->version), @"generation":@(g->generation),
            @"activeThreshold":@(g->threshold), @"genes":rows};
        NSData *data = [NSJSONSerialization dataWithJSONObject:object options:NSJSONWritingSortedKeys error:NULL];
        if (!data || fwrite(data.bytes, 1, data.length, stdout) != data.length) return -1;
        putchar('\n');
    }
    return 0;
}

static int unquarantine(HXGenome *g, const char *image, const char *tweak) {
    unsigned matched = 0;
    uuid_t boot;
    if (hxBootUUID(boot)) return -1;
    for (unsigned i = 0; i < g->count; ++i) {
        HXGene *p = &g->genes[i];
        if (strcmp(image, p->bundle) || (tweak && strcmp(tweak, p->tweak))) continue;
        p->quarantined = 0;
        p->quarantineReason = HXQ_REASON_NONE;
        p->consecutiveCrashes = 0;
        p->enabled = 1;
        uuid_copy(p->breakBoot, boot);
        p->breakTime = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
        matched++;
    }
    if (!matched) { errno = ENOENT; return -1; }
    return 0;
}

static int run(int argc, char **argv) {
    const char *dir = HX_STATE_DIR;
    if (argc >= 3 && !strcmp(argv[1], "--state-dir")) {
        dir = argv[2];
        argc -= 2;
        argv += 2;
    }
    bool json = argc == 2 && !strcmp(argv[1], "--json");
    bool reset = argc == 2 && !strcmp(argv[1], "reset");
    bool retry = (argc == 3 || argc == 4) && !strcmp(argv[1], "unquarantine");
    if (argc != 1 && !json && !reset && !retry) {
        fputs("usage: hx_state [--state-dir DIR] [--json | reset | unquarantine PROCESS [TWEAK]]\n", stderr);
        return 2;
    }
    HXGenome *g = malloc(sizeof *g);
    if (!g) return 1;
    if (!reset && !retry) {
        int rc = hxStoreReadSnapshot(dir, g) < 0 ? -1 : list(g, json);
        free(g);
        if (rc) perror("hx_state");
        return rc ? 1 : 0;
    }
    int fd = hxStoreOpen(dir, g);
    int rc = -1;
    if (fd >= 0) {
        if (reset) {
            unsigned active = g->threshold;
            hxGenomeInit(g);
            g->threshold = active;
            rc = hxStoreSave(fd, g);
            if (!rc) puts("Reset learned genes and strategy.");
        } else if (retry) {
            rc = unquarantine(g, argv[2], argc == 4 ? argv[3] : NULL);
            if (!rc) rc = hxStoreSave(fd, g);
            if (!rc) puts("Cleared quarantine and crash streak for matching genes.");
        }
        close(fd);
    }
    free(g);
    if (rc) perror("hx_state");
    return rc ? 1 : 0;
}

int main(int argc, char **argv) {
    @autoreleasepool { return run(argc, argv); }
}
