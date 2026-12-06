#import <Foundation/Foundation.h>
#include "HelixStore.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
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

#define HX_ELLEKIT_SAFE_FLAG "/var/mobile/.eksafemode"

// The loader's automatic flag is <state>/auto.safe. ElleKit's marker is only
// touched for the production state directory, never for a test directory.
static int safeMode(const char *dir, const char *action) {
    char flag[PATH_MAX];
    if (snprintf(flag, sizeof flag, "%s/auto.safe", dir) >= (int)sizeof flag) { errno = ENAMETOOLONG; return -1; }
    bool production = !strcmp(dir, HX_STATE_DIR);
    if (!action) {
        struct stat st;
        bool helix = !lstat(flag, &st), ellekit = production && !lstat(HX_ELLEKIT_SAFE_FLAG, &st);
        printf("safe mode %s (helix auto flag: %s, ElleKit marker: %s)\n", helix || ellekit ? "on" : "off",
               helix ? "present" : "absent", production ? (ellekit ? "present" : "absent") : "not checked");
        return 0;
    }
    if (!strcmp(action, "on")) {
        if (mkdir(dir, 0755) && errno != EEXIST) return -1;
        int fd = open(flag, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
        if (fd < 0) return -1;
        const char text[] = "Helix safe mode: requested with hx_state safe-mode on\n";
        bool ok = write(fd, text, sizeof text - 1) == (ssize_t)(sizeof text - 1);
        if (close(fd) || !ok) return -1;
        puts("Safe mode on: tweaks stay unloaded in new processes. Respring to apply.");
        return 0;
    }
    if (unlink(flag) && errno != ENOENT) return -1;
    if (production && unlink(HX_ELLEKIT_SAFE_FLAG) && errno != ENOENT) return -1;
    puts("Safe mode off: new processes load tweaks again. Respring to apply.");
    return 0;
}

static int run(int argc, char **argv) {
    const char *dir = HX_STATE_DIR;
    if (argc >= 3 && !strcmp(argv[1], "--state-dir")) {
        dir = argv[2];
        argc -= 2;
        argv += 2;
    }
    if (argc >= 2 && !strcmp(argv[1], "safe-mode")) {
        bool valid = argc == 2 || (argc == 3 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off")));
        if (!valid) { fputs("usage: hx_state [--state-dir DIR] safe-mode [on|off]\n", stderr); return 2; }
        int rc = safeMode(dir, argc == 3 ? argv[2] : NULL);
        if (rc) perror("hx_state safe-mode");
        return rc ? 1 : 0;
    }
    bool json = argc == 2 && !strcmp(argv[1], "--json");
    bool reset = argc == 2 && !strcmp(argv[1], "reset");
    bool retry = (argc == 3 || argc == 4) && !strcmp(argv[1], "unquarantine");
    if (argc != 1 && !json && !reset && !retry) {
        fputs("usage: hx_state [--state-dir DIR] [--json | reset | unquarantine PROCESS [TWEAK] | safe-mode [on|off]]\n", stderr);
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
