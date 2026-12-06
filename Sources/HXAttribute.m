// See HXAttribute.h. Written to compile identically with and without ARC: it
// only uses autoreleased Foundation objects inside one autorelease pool.
#import <Foundation/Foundation.h>
#include "HXAttribute.h"
#include "HXSpool.h"
#include "HelixStore.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

enum { FrameBytes = 160, ChunkPayload = 120, FileLimit = 8 * 1024 * 1024, SeenLimit = 65536 };
enum { PhasePrepared = 1, PhaseBegin, PhaseReturned, PhaseFailed, PhasePartial };
static const uint8_t flightMagic[8] = {'H', 'X', 'F', 'L', 2, 0, FrameBytes, 0};
static const uint8_t dataMagic[8] = {'H', 'X', 'J', 'D', 1, 0, FrameBytes, 0};

static uint64_t le(const uint8_t *p, size_t width) {
    uint64_t v = 0;
    for (size_t i = 0; i < width; ++i) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static NSData *readLimited(int dir, const char *name) {
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return nil;
    struct stat st;
    NSMutableData *data = nil;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size <= FileLimit) {
        data = [NSMutableData dataWithLength:(NSUInteger)st.st_size];
        size_t got = 0;
        while (got < data.length) {
            ssize_t n = read(fd, (uint8_t *)data.mutableBytes + got, data.length - got);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got += (size_t)n;
        }
        data.length = got;
    }
    close(fd);
    return data;
}

// launch UUID (NSData) -> {records: {seq: frame}, chunks: {offset: frame}, dir}
static NSMutableDictionary *entryFor(NSMutableDictionary *launches, NSData *launch) {
    NSMutableDictionary *entry = launches[launch];
    if (!entry) {
        entry = [NSMutableDictionary dictionaryWithDictionary:@{
            @"records": [NSMutableDictionary dictionary], @"chunks": [NSMutableDictionary dictionary]}];
        launches[launch] = entry;
    }
    return entry;
}

static void addFrame(NSMutableDictionary *launches, const uint8_t *frame) {
    bool flight = !memcmp(frame, flightMagic, 8);
    NSData *launch = [NSData dataWithBytes:frame + (flight ? 72 : 16) length:16];
    static const uint8_t zero[16];
    if (!memcmp(launch.bytes, zero, 16)) return;
    uint64_t seq = le(frame + 8, 8);
    NSData *bytes = [NSData dataWithBytes:frame length:FrameBytes];
    NSMutableDictionary *entry = entryFor(launches, launch);
    if (flight) {
        NSMutableDictionary *records = entry[@"records"];
        NSData *prior = records[@(seq)];
        if (prior && ![prior isEqual:bytes]) entry[@"conflict"] = @YES;
        records[@(seq)] = bytes;
    } else if (seq == 1) {  // only the manifest is needed here
        NSMutableDictionary *chunks = entry[@"chunks"];
        chunks[@(le(frame + 36, 4))] = bytes;
    }
}

// Same framing rules as Tools/read_gui_flights.py: prefer a complete frame on a
// known boundary; a header inside the next 160 bytes marks a torn append.
static void scanSpool(NSData *data, NSMutableDictionary *launches) {
    const uint8_t *bytes = data.bytes;
    size_t length = data.length, pos = 0;
    // Cache the next match of each header so a spool holding only one frame
    // type is not rescanned to its end for every frame.
    const uint8_t *fl = memmem(bytes, length, flightMagic, 8);
    const uint8_t *jd = memmem(bytes, length, dataMagic, 8);
    while (pos + 8 <= length) {
        if (fl && fl < bytes + pos) fl = memmem(bytes + pos, length - pos, flightMagic, 8);
        if (jd && jd < bytes + pos) jd = memmem(bytes + pos, length - pos, dataMagic, 8);
        const uint8_t *hit = !fl ? jd : (!jd ? fl : (fl < jd ? fl : jd));
        if (!hit) break;
        size_t start = (size_t)(hit - bytes), boundary = start + FrameBytes;
        bool aligned = boundary == length;
        if (boundary < length) {
            size_t n = length - boundary < 8 ? length - boundary : 8;
            aligned = !memcmp(bytes + boundary, flightMagic, n) || !memcmp(bytes + boundary, dataMagic, n);
        }
        size_t next = boundary < length ? boundary : length;
        if (!aligned) {
            size_t limit = boundary + 7 < length ? boundary + 7 : length;
            for (size_t i = start + 1; i + 8 <= limit; ++i) {
                if (!memcmp(bytes + i, flightMagic, 8) || !memcmp(bytes + i, dataMagic, 8)) {
                    next = i;
                    break;
                }
            }
        }
        if (next - start == FrameBytes) addFrame(launches, bytes + start);
        pos = next;
    }
}

static NSData *manifestFromChunks(NSDictionary *chunks) {
    NSData *first = chunks[@0];
    if (!first) return nil;
    uint64_t total = le((const uint8_t *)first.bytes + 32, 4);
    if (!total || total > FileLimit || chunks.count != (total + ChunkPayload - 1) / ChunkPayload) return nil;
    NSMutableData *raw = [NSMutableData dataWithCapacity:(NSUInteger)total];
    for (uint64_t offset = 0; offset < total; offset += ChunkPayload) {
        NSData *chunk = chunks[@(offset)];
        if (!chunk || le((const uint8_t *)chunk.bytes + 32, 4) != total) return nil;
        uint64_t n = total - offset < ChunkPayload ? total - offset : ChunkPayload;
        [raw appendBytes:(const uint8_t *)chunk.bytes + 40 length:(NSUInteger)n];
    }
    return raw;
}

static void scanDirectories(const char *stateDir, NSMutableDictionary *launches) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/v3/flights", stateDir);
    int flights = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (flights < 0) return;
    DIR *listing = fdopendir(dup(flights));
    struct dirent *e;
    while (listing && (e = readdir(listing))) {
        uuid_t id;
        if (e->d_name[0] == '.' || uuid_parse(e->d_name, id)) continue;
        // Another uid's launch directory is private (0700). Skip it.
        int launchDir = openat(flights, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (launchDir < 0) continue;
        NSData *intent = readLimited(launchDir, "intent.json");
        DIR *files = intent ? fdopendir(dup(launchDir)) : NULL;
        NSMutableDictionary *entry = nil;
        struct dirent *f;
        while (files && (f = readdir(files))) {
            size_t n = strlen(f->d_name);
            if (n != 24 || strcmp(f->d_name + 20, ".bin")) continue;
            NSData *frame = readLimited(launchDir, f->d_name);
            if (frame.length != FrameBytes || memcmp(frame.bytes, flightMagic, 8)) continue;
            if (!entry) entry = entryFor(launches, [NSData dataWithBytes:id length:16]);
            addFrame(launches, frame.bytes);
        }
        if (files) closedir(files);
        if (entry) {
            entry[@"manifest"] = intent;
            entry[@"dir"] = [NSString stringWithUTF8String:e->d_name];
        }
        close(launchDir);
    }
    if (listing) closedir(listing);
    close(flights);
}

static void removeLaunchDirectory(const char *stateDir, NSString *name) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/v3/flights/%s", stateDir, name.UTF8String);
    int dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return;
    struct stat st;
    if (fstat(dir, &st) || st.st_uid != geteuid()) { close(dir); return; }
    DIR *listing = fdopendir(dir);
    struct dirent *e;
    while (listing && (e = readdir(listing)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) unlinkat(dirfd(listing), e->d_name, 0);
    if (listing) closedir(listing);
    else close(dir);
    rmdir(path);
}

static uuid_t *parseUUID(id value, uuid_t out) {
    if (![value isKindOfClass:[NSString class]] || uuid_parse([value UTF8String], out)) return NULL;
    return (uuid_t *)out;
}

// 1: the recorded process is still running, 0: it is gone, -1: cannot tell.
static int processAlive(pid_t pid, uint64_t start) {
    if (kill(pid, 0) && errno == ESRCH) return 0;
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    struct kinfo_proc info;
    size_t size = sizeof info;
    if (sysctl(mib, 4, &info, &size, NULL, 0)) return errno == ESRCH ? 0 : -1;
    if (size != sizeof info) return 0;
    uint64_t live = (uint64_t)info.kp_proc.p_starttime.tv_sec * 1000000 + info.kp_proc.p_starttime.tv_usec;
    return live == start ? 1 : 0;
}

// Decode one launch into a verdict. Returns nil while the launch is pending
// or cannot be interpreted; otherwise a dictionary describing what to apply.
static NSDictionary *decide(NSData *launch, NSDictionary *entry, const uuid_t boot) {
    if (entry[@"conflict"]) return nil;
    NSData *raw = entry[@"manifest"] ?: manifestFromChunks(entry[@"chunks"]);
    if (!raw) return nil;
    NSDictionary *m = [NSJSONSerialization JSONObjectWithData:raw options:0 error:NULL];
    if (![m isKindOfClass:[NSDictionary class]]) return nil;
    NSString *image = m[@"image"], *bundleID = m[@"bundleID"];
    NSArray *candidates = m[@"candidates"];
    NSNumber *pidValue = m[@"pid"], *startValue = m[@"processStartUsec"];
    uuid_t launchBoot, epoch, named;
    if (![image isKindOfClass:[NSString class]] || ![bundleID isKindOfClass:[NSString class]] ||
        ![candidates isKindOfClass:[NSArray class]] || ![pidValue isKindOfClass:[NSNumber class]] ||
        ![startValue isKindOfClass:[NSNumber class]] || !parseUUID(m[@"bootUUID"], launchBoot) ||
        !parseUUID(m[@"policyEpoch"], epoch) || !parseUUID(m[@"launchUUID"], named) ||
        memcmp(named, launch.bytes, 16)) return nil;
    NSDictionary *records = entry[@"records"];
    NSArray *order = [records.allKeys sortedArrayUsingSelector:@selector(compare:)];
    if (!order.count) return nil;
    NSUInteger accepted = 0;
    for (NSDictionary *c in candidates) {
        if (![c isKindOfClass:[NSDictionary class]] || ![c[@"stem"] isKindOfClass:[NSString class]]) return nil;
        accepted += [c[@"accepted"] boolValue];
    }
    pid_t pid = pidValue.intValue;
    uint64_t start = startValue.unsignedLongLongValue;
    long active = -1;
    uint64_t beginTime = 0;
    bool stopped = false, incomplete = false;
    NSUInteger outcomes = 0;
    NSMutableArray *returned = [NSMutableArray array];
    uint64_t expected = 1;
    for (NSNumber *key in order) {
        const uint8_t *f = [records[key] bytes];
        if (key.unsignedLongLongValue != expected++ || le(f + 24, 4) != (uint32_t)pid ||
            memcmp(f + 88, epoch, 16)) return nil;
        incomplete |= le(f + 28, 4) != 0;
        uint32_t phase = (uint32_t)le(f + 16, 4), index = (uint32_t)le(f + 20, 4);
        if (phase != PhasePrepared && phase != PhasePartial && index >= candidates.count) return nil;
        switch (phase) {
            case PhaseBegin: active = index; beginTime = le(f + 40, 8); break;
            case PhaseReturned:
            case PhaseFailed:
                if (active != (long)index) return nil;
                active = -1;
                ++outcomes;
                if (phase == PhaseReturned) [returned addObject:candidates[index][@"stem"]];
                break;
            case PhasePartial: stopped = true; active = -1; break;
            default: break;
        }
    }
    bool sameBoot = !memcmp(launchBoot, boot, 16);
    bool complete = stopped || outcomes >= accepted;
    int alive = sameBoot && !incomplete ? processAlive(pid, start) : 0;
    if (alive < 0 || (alive == 1 && !complete)) return nil;  // still loading, or unknown
    NSMutableDictionary *verdict = [NSMutableDictionary dictionaryWithDictionary:@{
        @"image": image, @"bundleID": bundleID, @"returned": returned,
        @"epoch": [NSData dataWithBytes:epoch length:16], @"boot": [NSData dataWithBytes:launchBoot length:16],
        @"start": @(start)}];
    // Only a same-boot death with a fully identified, still-open BEGIN window
    // is attributed. A previous-boot window (panic, reboot) proves nothing.
    if (active >= 0 && sameBoot && !incomplete && alive == 0) {
        verdict[@"crashed"] = candidates[active][@"stem"];
        verdict[@"beginTime"] = @(beginTime);
    }
    if (entry[@"dir"]) verdict[@"dir"] = entry[@"dir"];
    return verdict;
}

static bool historical(const HXGene *p, NSData *boot, uint64_t time) {
    return !memcmp(p->breakBoot, boot.bytes, 16) && time <= p->breakTime;
}

static bool apply(HXGenome *g, NSDictionary *verdict) {
    NSData *epoch = verdict[@"epoch"];
    static const uint8_t zero[16];
    // A launch from before `hx_state reset` belongs to a discarded policy.
    if (memcmp(epoch.bytes, zero, 16) && memcmp(epoch.bytes, g->epoch, 16)) return false;
    const char *image = [verdict[@"image"] UTF8String], *bundleID = [verdict[@"bundleID"] UTF8String];
    bool changed = false;
    NSData *boot = verdict[@"boot"];
    for (NSString *stem in verdict[@"returned"]) {
        HXGene *p = hxGenomeFindPair(g, image, stem.UTF8String);
        // Successes only end a streak; they never create pair records.
        if (p && p->consecutiveCrashes && !p->quarantined) {
            p->consecutiveCrashes = 0;
            changed = true;
        }
    }
    NSString *crashed = verdict[@"crashed"];
    if (!crashed) return changed;
    HXGene *p = hxGenomePair(g, image, bundleID, crashed.UTF8String);
    if (!p) {
        printf("cannot record attributed death process=%s tweak=%s: %s\n", image, crashed.UTF8String, strerror(errno));
        return changed;
    }
    if (historical(p, boot, [verdict[@"beginTime"] unsignedLongLongValue])) return changed;
    bool before = p->quarantined;
    hxGenomeOutcome(g, p, false, true, true);
    printf("attributed death process=%s tweak=%s streak=%u threshold=%u\n", image, crashed.UTF8String,
           p->consecutiveCrashes, g->threshold);
    if (p->quarantined && !before)
        printf("quarantined process=%s tweak=%s after %u attributed deaths\n", image, crashed.UTF8String,
               p->consecutiveCrashes);
    return true;
}

static void collect(const char *stateDir, NSMutableDictionary *launches) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", stateDir, HX_SPOOL_NAME);
    int current = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    // Rotation holds an exclusive lock on the stable current inode.
    if (current < 0 || !flock(current, LOCK_SH | LOCK_NB)) {
        int dir = open(stateDir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dir >= 0) {
            NSData *previous = readLimited(dir, HX_SPOOL_PREVIOUS);
            NSData *now = readLimited(dir, HX_SPOOL_NAME);
            if (previous) scanSpool(previous, launches);
            if (now) scanSpool(now, launches);
            close(dir);
        }
    }
    if (current >= 0) close(current);
    scanDirectories(stateDir, launches);
}

// Runs under the store lock (dir). Returns 0 or -1 with errno.
static int attributeLocked(const char *stateDir, int dir, HXGenome *g, uint8_t *seen,
                           NSDictionary *launches, const uuid_t boot) {
    size_t length = 0;
    if (hxReadBlob(dir, HX_ATTRIB_SEEN_NAME, seen, SeenLimit * 16, &length) && errno != ENOENT &&
        errno != EFTYPE) return -1;
    NSMutableSet *old = [NSMutableSet set];
    for (size_t i = 0; i + 16 <= length; i += 16) [old addObject:[NSData dataWithBytes:seen + i length:16]];
    NSMutableArray *verdicts = [NSMutableArray array];
    NSMutableSet *kept = [NSMutableSet set];
    for (NSData *launch in launches) {
        if ([old containsObject:launch]) { [kept addObject:launch]; continue; }
        NSDictionary *verdict = decide(launch, launches[launch], boot);
        if (!verdict) continue;
        NSMutableDictionary *v = [NSMutableDictionary dictionaryWithDictionary:verdict];
        v[@"launch"] = launch;
        [verdicts addObject:v];
    }
    // Apply in process start order so streaks follow the launch order.
    [verdicts sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        return [a[@"start"] compare:b[@"start"]];
    }];
    for (NSDictionary *v in verdicts) [kept addObject:v[@"launch"]];
    // Launches that are no longer retained are forgotten, which bounds the file.
    if (kept.count != old.count || verdicts.count) {
        NSMutableData *out = [NSMutableData data];
        for (NSData *launch in kept) {
            if (out.length >= SeenLimit * 16) break;
            [out appendData:launch];
        }
        // Record first: a crash before the genome save undercounts rather
        // than counting a death twice.
        if (hxAtomicWrite(dir, HX_ATTRIB_SEEN_NAME, out.bytes, out.length)) return -1;
    }
    bool changed = false;
    for (NSDictionary *v in verdicts) changed |= apply(g, v);
    if (changed && hxStoreSave(dir, g)) return -1;
    for (NSDictionary *v in verdicts)
        if (v[@"dir"]) removeLaunchDirectory(stateDir, v[@"dir"]);
    return 0;
}

int hxAttributeJournals(const char *stateDir) {
    uuid_t boot = {0};
    if (hxBootUUID(boot)) return -1;
    HXGenome *g = malloc(sizeof *g);
    uint8_t *seen = malloc(SeenLimit * 16);
    int rc = -1;
    if (g && seen) {
        @autoreleasepool {
            NSMutableDictionary *launches = [NSMutableDictionary dictionary];
            collect(stateDir, launches);
            int dir = hxStoreOpen(stateDir, g);
            if (dir >= 0) {
                rc = attributeLocked(stateDir, dir, g, seen, launches, boot);
                int error = errno;
                close(dir);
                errno = error;
            }
        }
    }
    int error = errno;
    free(seen);
    free(g);
    errno = error;
    return rc;
}
