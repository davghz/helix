#import "../HelixExtensionHost.h"
#import <dlfcn.h>

static NSUInteger checks;
static NSUInteger failures;

static void Check(BOOL success, const char *name) {
    if (!success) failures++;
    printf("%s %lu - %s\n", success ? "ok" : "not ok", (unsigned long)++checks, name);
}

static void WriteFilter(NSURL *directory, NSString *name, id filter) {
    NSURL *path = [[directory URLByAppendingPathComponent:name] URLByAppendingPathExtension:@"plist"];
    [@{@"Filter": filter} writeToURL:path error:nil];
}

static BOOL Rejected(HXExtensionHost *host, NSString *name, HXExtensionError expected) {
    NSError *error = nil;
    return ![host loadExtensionNamed:name error:&error] &&
        [error.domain isEqualToString:HXExtensionErrorDomain] && error.code == expected;
}

static BOOL Loaded(HXExtensionHost *host, NSString *name) {
    NSError *error = nil;
    BOOL success = [host loadExtensionNamed:name error:&error];
    if (!success) fprintf(stderr, "%s: %s\n", name.UTF8String, error.localizedDescription.UTF8String);
    return success;
}

static BOOL RunChecks(NSURL *directory, NSURL *library) {
    NSFileManager *files = NSFileManager.defaultManager;
    NSString *hostID = @"com.davghz.helix.extension-fixture";
    NSDictionary *supportedFilter = @{@"Bundles": @[hostID]};
    HXExtensionHost *host = [[HXExtensionHost alloc] initWithDirectory:directory applicationBundleID:hostID];

    for (NSString *name in @[@"Working", @"WrongHost", @"Malformed", @"ExtraKeys", @"MissingFilter"]) {
        NSURL *destination = [[directory URLByAppendingPathComponent:name] URLByAppendingPathExtension:@"dylib"];
        if (![files copyItemAtURL:library toURL:destination error:nil]) return NO;
    }
    WriteFilter(directory, @"Working", supportedFilter);
    WriteFilter(directory, @"WrongHost", @{@"Bundles": @[[@"other." stringByAppendingString:hostID]]});
    WriteFilter(directory, @"ExtraKeys", @{@"Bundles": @[hostID], @"Executables": @[@"Other"]});
    WriteFilter(directory, @"AbsentBinary", supportedFilter);
    WriteFilter(directory, @"AliasedBinary", supportedFilter);
    WriteFilter(directory, @"Retry", supportedFilter);

    NSURL *malformed = [directory URLByAppendingPathComponent:@"Malformed.plist"];
    if (![@"invalid metadata" writeToURL:malformed atomically:YES encoding:NSUTF8StringEncoding error:nil]) return NO;
    NSURL *retry = [directory URLByAppendingPathComponent:@"Retry.dylib"];
    if (![@"invalid library" writeToURL:retry atomically:YES encoding:NSUTF8StringEncoding error:nil]) return NO;
    NSURL *alias = [directory URLByAppendingPathComponent:@"AliasedBinary.dylib"];
    NSURL *working = [directory URLByAppendingPathComponent:@"Working.dylib"];
    if (![files createSymbolicLinkAtURL:alias withDestinationURL:working error:nil]) return NO;

    Check(Rejected(host, @"../Working", HXExtensionInvalidPath), "rejects paths outside the host directory");
    Check(Rejected(host, @"MissingFilter", HXExtensionInvalidPath), "rejects a missing filter");
    Check(Rejected(host, @"AbsentBinary", HXExtensionInvalidPath), "rejects a missing library");
    Check(Rejected(host, @"Malformed", HXExtensionInvalidFilter), "rejects malformed filter data");
    Check(Rejected(host, @"WrongHost", HXExtensionHostMismatch), "requires exact host identity");
    Check(Rejected(host, @"ExtraKeys", HXExtensionInvalidFilter), "rejects unsupported filter conditions");
    Check(Rejected(host, @"AliasedBinary", HXExtensionInvalidPath), "rejects a symlinked library");
    Check(Rejected(host, @"Retry", HXExtensionLoadFailed), "reports native library-load failure");

    if (![files removeItemAtURL:retry error:nil] || ![files copyItemAtURL:library toURL:retry error:nil]) return NO;
    Check(Loaded(host, @"Retry"), "retries successfully after a load failure");
    Check(Loaded(host, @"Working"), "loads the standard plist/dylib pair");
    HXExtensionHost *otherHost = [[HXExtensionHost alloc] initWithDirectory:directory applicationBundleID:hostID];
    Check(Loaded(otherHost, @"Working"), "reuses a successful load across host instances");

    void *handle = dlopen(working.fileSystemRepresentation, RTLD_NOLOAD | RTLD_NOW);
    int (*value)(void) = handle ? (int (*)(void))dlsym(handle, "HXFixtureValue") : NULL;
    Check(value && value() == 42, "calls a real symbol from the loaded fixture");
    if (handle) dlclose(handle);
    return YES;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        setvbuf(stdout, NULL, _IONBF, 0);
        if (argc != 2) return 2;
        NSString *libraryPath = [NSString stringWithUTF8String:argv[1]];
        if (!libraryPath) return 2;
        NSURL *library = [NSURL fileURLWithPath:libraryPath];
        NSURL *directory = [library.URLByDeletingLastPathComponent
            URLByAppendingPathComponent:NSUUID.UUID.UUIDString isDirectory:YES];
        NSFileManager *files = NSFileManager.defaultManager;
        if (![files createDirectoryAtURL:directory withIntermediateDirectories:NO
                              attributes:@{NSFilePosixPermissions: @0700} error:nil]) return 2;
        BOOL ran = RunChecks(directory, library);
        [files removeItemAtURL:directory error:nil];
        printf("%lu/%lu checks passed\n", (unsigned long)(checks - failures), (unsigned long)checks);
        return ran ? (failures ? 1 : 0) : 2;
    }
}
