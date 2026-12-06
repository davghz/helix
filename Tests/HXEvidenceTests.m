#import <Foundation/Foundation.h>
#include "HXJournal.h"
#include <CommonCrypto/CommonDigest.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uuid/uuid.h>

static int failures;

static void check(bool ok, const char *label) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) failures++;
}

static uint64_t le(const unsigned char *p, size_t width) {
    uint64_t n = 0;
    for (size_t i = 0; i < width; ++i) n |= (uint64_t)p[i] << (8*i);
    return n;
}

static NSString *child(NSString *parent, NSString *name) {
    return [parent stringByAppendingPathComponent:name];
}

static NSData *readFile(NSString *dir, NSString *name) {
    return [NSData dataWithContentsOfFile:child(dir, name)];
}

static void testLog(NSString *dir, const HXLogIdentity *gui) {
    NSString *file = child(dir, @"logs/loader.log");
    mode_t previous = umask(0077);
    int sinks = hxLogWrite(file.fileSystemRepresentation, gui,
                           "matched=Panel partner=/Package/Panel.dylib result=loaded");
    umask(previous);
    check(sinks == (HX_LOG_FILE | HX_LOG_SYSTEM), "GUI event appended and sent to os_log");
    NSString *line = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:NULL];
    check([line containsString:@"image=SpringBoard bundle=com.apple.springboard"] &&
          [line containsString:@"executable=/System/Library/CoreServices/SpringBoard.app/SpringBoard"] &&
          [line containsString:@"loader=/Fixture/TweakLoader.dylib"] &&
          [line containsString:@"matched=Panel partner=/Package/Panel.dylib result=loaded\n"],
          "GUI file line identifies process, loader, match, partner and result");
    struct stat st;
    check(!stat(file.fileSystemRepresentation, &st) && (st.st_mode & 0777) == 0644 &&
          st.st_uid == geteuid(), "new log is owner-writable only (0644) under restrictive umask");
    check(!stat(child(dir, @"logs").fileSystemRepresentation, &st) &&
          (st.st_mode & 0777) == 0755, "missing log directory created with shared traversal");
    HXLogIdentity cli = {"Fixture", "", "/bin/Fixture", "/Fixture/TweakLoader.dylib"};
    chmod(file.fileSystemRepresentation, 0666);
    check(hxLogWrite(file.fileSystemRepresentation, &cli, "repair") == HX_LOG_FILE &&
          !stat(file.fileSystemRepresentation, &st) && (st.st_mode & 0777) == 0644,
          "owner append repairs a legacy world-writable 0666 log to 0644");
    NSString *fallbackDir = child(dir, @"gui-fallback");
    mkdir(fallbackDir.fileSystemRepresentation, 0755);
    NSString *foreign = child(fallbackDir, @"loader.log");
    [@"" writeToFile:foreign atomically:NO encoding:NSUTF8StringEncoding error:NULL];
    chmod(foreign.fileSystemRepresentation, 0444);
    check(hxLogWrite(foreign.fileSystemRepresentation, gui, "gui denied") == HX_LOG_SYSTEM &&
          !stat(foreign.fileSystemRepresentation, &st) && st.st_size == 0,
          "GUI append to a log it cannot write still reaches os_log");
    chmod(file.fileSystemRepresentation, 0444);
    check(hxLogWrite(file.fileSystemRepresentation, &cli, "denied") == HX_LOG_SYSTEM,
          "non-GUI append denied to mobile falls back to os_log");
    chmod(file.fileSystemRepresentation, 0666);
    check(hxLogWrite(file.fileSystemRepresentation, &cli, "second\nline") == HX_LOG_FILE,
          "next append succeeds after a permission failure");
    NSString *both = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:NULL];
    check(line && [both hasPrefix:line] && [both hasSuffix:@"second?line\n"],
          "append retains first record and escapes embedded newlines");
    bool seeded = !truncate(file.fileSystemRepresentation, 262144);
    check(seeded && hxLogWrite(file.fileSystemRepresentation, &cli, "after rotation") == HX_LOG_FILE &&
          !stat(child(dir, @"logs/loader.log.1").fileSystemRepresentation, &st) && st.st_size == 262144 &&
          !stat(file.fileSystemRepresentation, &st) && st.st_size < 262144,
          "size rotation preserves earlier log and appends to new file");
}

static void testJournal(NSString *dir, const HXLogIdentity *cli) {
    NSString *base = child(dir, @"state");
    NSString *partner = child(dir, @"Panel.dylib");
    [@"fixture" writeToFile:partner atomically:NO encoding:NSUTF8StringEncoding error:NULL];
    struct stat st;
    if (stat(partner.fileSystemRepresentation, &st)) { check(false, "journal fixture"); return; }
    uuid_t uuid, epoch;
    uuid_generate(uuid);
    uuid_generate(epoch);
    const HXJournalCandidate candidates[] = {
        {.stem="Other\"\\\n\303\251", .plistPath="/Fixture/Other.plist", .reason="no filter match"},
        {.stem="Panel", .plistPath="/Fixture/Panel.plist", .partnerPath=partner.fileSystemRepresentation,
         .accepted=true, .reason="matched", .identity=&st, .uuid=uuid}
    };
    HXJournal *j = hxJournalPrepare(base.fileSystemRepresentation, cli, candidates, 2, epoch, 9);
    if (!j) perror("hxJournalPrepare");
    check(j != NULL, "prepare durably publishes the launch");
    if (!j) return;
    NSString *flights = child(base, @"v3/flights");
    NSArray<NSString *> *launches = [[NSFileManager defaultManager] contentsOfDirectoryAtPath:flights error:NULL];
    if (launches.count != 1) { check(false, "unique launch directory"); hxJournalClose(j); return; }
    NSString *launch = child(flights, launches.firstObject);
    struct stat parent, instance;
    check(!stat(flights.fileSystemRepresentation, &parent) && (parent.st_mode & 07777) == 01777 &&
          !stat(launch.fileSystemRepresentation, &instance) && (instance.st_mode & 0777) == 0700,
          "shared sticky parent contains a private launch directory");
    NSData *json = readFile(launch, @"intent.json");
    NSDictionary *intent = json ? [NSJSONSerialization JSONObjectWithData:json options:0 error:NULL] : nil;
    NSArray *rows = intent[@"candidates"];
    check([intent[@"bundleID"] isEqual:@"org.helix.fixture"] && [intent[@"policyGeneration"] intValue] == 9 &&
          [intent[@"processStartUsec"] unsignedLongLongValue] > 0 && [intent[@"pid"] intValue] == getpid() &&
          rows.count == 2 && [rows[0][@"reason"] isEqual:@"no filter match"] &&
          [rows[1][@"partnerPath"] isEqual:partner] && [rows[1][@"identity"][@"inode"] unsignedLongLongValue] == st.st_ino,
          "manifest freezes ordered accepts, skips and file/process identities");
    check([rows[0][@"stem"] isEqual:[NSString stringWithUTF8String:candidates[0].stem]],
          "manifest JSON round-trips quotes, backslashes, controls and UTF-8");
    NSData *prepared = readFile(launch, @"flight.bin");
    const unsigned char *bytes = prepared.bytes;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(json.bytes, (CC_LONG)json.length, digest);
    check(prepared.length == 160 && !memcmp(bytes, "HXFL", 4) && le(bytes + 4, 2) == 2 &&
          le(bytes + 6, 2) == 160 && le(bytes + 8, 8) == 1 && le(bytes + 16, 4) == HX_JOURNAL_PREPARED &&
          le(bytes + 20, 4) == UINT32_MAX && !memcmp(bytes + 88, epoch, 16) &&
          !memcmp(bytes + 128, digest, sizeof digest), "PREPARED wire record binds exact intent with SHA-256");
    check(hxJournalRecord(j, HX_JOURNAL_BEGIN, 0, NULL, 0) < 0 &&
          hxJournalRecord(j, HX_JOURNAL_RETURNED, 1, uuid, 0) < 0,
          "journal rejects skipped candidate and result before BEGIN");
    check(!hxJournalRecord(j, HX_JOURNAL_BEGIN, 1, uuid, 0), "BEGIN is published before candidate execution");
    NSData *begin = readFile(launch, @"flight.bin");
    bytes = begin.bytes;
    check(begin.length == 160 && le(bytes + 16, 4) == HX_JOURNAL_BEGIN && le(bytes + 20, 4) == 1 &&
          le(bytes + 48, 8) && !memcmp(bytes + 104, uuid, 16) &&
          [begin isEqual:readFile(launch, @"00000000000000000002.bin")], "reader can identify the outstanding attempt");
    char detail[HX_JOURNAL_DETAIL_MAX + 16];
    memset(detail, 'x', sizeof detail - 1);
    detail[sizeof detail - 1] = 0;
    detail[0] = (char)0xff; // Preserve arbitrary dyld bytes.
    check(!hxJournalFailed(j, 1, uuid, -1, detail), "FAILED is published after a loader failure");
    NSData *errorText = readFile(launch, @"00000000000000000003.error");
    check(errorText.length == HX_JOURNAL_DETAIL_MAX &&
          !memcmp(errorText.bytes, detail, HX_JOURNAL_DETAIL_MAX),
          "acknowledged FAILED retains bounded raw dlerror detail for its sequence");
    NSData *failed = readFile(launch, @"flight.bin");
    bytes = failed.bytes;
    check(failed.length == 160 && le(bytes + 120, 4) == UINT32_MAX && le(bytes + 16, 4) == HX_JOURNAL_FAILED &&
          [prepared isEqual:readFile(launch, @"00000000000000000001.bin")] &&
          [begin isEqual:readFile(launch, @"00000000000000000002.bin")] && [json isEqual:readFile(launch, @"intent.json")],
          "later publications preserve intent and prior sequence records");
    check(!hxJournalRecord(j, HX_JOURNAL_PARTIAL, UINT32_MAX, NULL, EIO) &&
          hxJournalRecord(j, HX_JOURNAL_BEGIN, 1, uuid, 0) < 0, "PARTIAL ends the journal");
    hxJournalClose(j);
    check(!hxJournalPrepare(partner.fileSystemRepresentation, cli, candidates, 2, epoch, 9),
          "unusable flight root prevents preparation");
    HXJournalCandidate invalid = {.stem="bad\xff"};
    errno = 0;
    check(!hxJournalPrepare(base.fileSystemRepresentation, cli, &invalid, 1, epoch, 9) && errno == EILSEQ,
          "invalid UTF-8 prevents publishing a corrupt manifest");
}

int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: HXEvidenceTests EMPTY_FIXTURE_DIR\n"); return 2; }
    @autoreleasepool {
        NSString *dir = [NSString stringWithUTF8String:argv[1]];
        HXLogIdentity gui = {"SpringBoard", "com.apple.springboard",
                             "/System/Library/CoreServices/SpringBoard.app/SpringBoard",
                             "/Fixture/TweakLoader.dylib"};
        testLog(dir, &gui);
        HXLogIdentity cli = {"JournalFixture", "org.helix.fixture", "/Fixture/JournalFixture",
                             "/Fixture/TweakLoader.dylib"};
        testJournal(dir, &cli);
    }
    return failures != 0;
}
