#import "HelixExtensionHost.h"
#import <dlfcn.h>
#import <sys/stat.h>

NSErrorDomain const HXExtensionErrorDomain = @"com.davghz.helix.extension";

static BOOL HXFail(NSError **error, HXExtensionError code, NSString *message) {
    if (error) *error = [NSError errorWithDomain:HXExtensionErrorDomain
                                           code:code
                                       userInfo:@{NSLocalizedDescriptionKey: message}];
    return NO;
}

static BOOL HXIsRegularFile(NSURL *url) {
    struct stat info;
    return lstat(url.fileSystemRepresentation, &info) == 0 && S_ISREG(info.st_mode);
}

@implementation HXExtensionHost {
    NSURL *_directory;
    NSString *_bundleID;
}

- (instancetype)initWithDirectory:(NSURL *)directory applicationBundleID:(NSString *)bundleID {
    if ((self = [super init])) {
        _directory = directory.isFileURL ? directory.URLByStandardizingPath : nil;
        _bundleID = [bundleID copy];
    }
    return self;
}

- (BOOL)loadExtensionNamed:(NSString *)name error:(NSError **)error {
    NSCharacterSet *alphabet = [NSCharacterSet characterSetWithCharactersInString:
        @"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"];
    if (!_directory || name.length == 0 || name.length > 96 ||
        [name rangeOfCharacterFromSet:alphabet.invertedSet].location != NSNotFound) {
        return HXFail(error, HXExtensionInvalidPath, @"Choose one extension by its filename stem.");
    }

    NSURL *filterURL = [[_directory URLByAppendingPathComponent:name] URLByAppendingPathExtension:@"plist"];
    NSURL *libraryURL = [[_directory URLByAppendingPathComponent:name] URLByAppendingPathExtension:@"dylib"];
    if (!HXIsRegularFile(filterURL) || !HXIsRegularFile(libraryURL)) {
        return HXFail(error, HXExtensionInvalidPath, @"The extension needs a regular .plist and .dylib pair.");
    }

    NSDictionary *metadata = [NSDictionary dictionaryWithContentsOfURL:filterURL error:nil];
    NSDictionary *filter = metadata[@"Filter"];
    if (![filter isKindOfClass:NSDictionary.class] || filter.count != 1) {
        return HXFail(error, HXExtensionInvalidFilter, @"This host accepts only a bundle filter.");
    }
    id bundles = filter[@"Bundles"];
    if (![bundles isKindOfClass:NSArray.class] || [bundles count] == 0) {
        return HXFail(error, HXExtensionInvalidFilter, @"Expected a nonempty Filter.Bundles list.");
    }
    for (id candidate in bundles) {
        if (![candidate isKindOfClass:NSString.class] || [candidate length] == 0) {
            return HXFail(error, HXExtensionInvalidFilter, @"Filter.Bundles must contain bundle identifiers.");
        }
    }
    if (_bundleID.length == 0 || ![bundles containsObject:_bundleID]) {
        return HXFail(error, HXExtensionHostMismatch, @"The extension does not declare this host.");
    }

    // Keep only one reference per path. Do not hold the lock while extension
    // initializers run because they can call back into the host.
    static NSLock *lock;
    static NSMutableSet<NSString *> *opened;
    static NSMutableSet<NSString *> *opening;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        lock = [NSLock new];
        opened = [NSMutableSet new];
        opening = [NSMutableSet new];
    });
    NSString *path = libraryURL.URLByResolvingSymlinksInPath.path;
    [lock lock];
    if ([opened containsObject:path]) {
        [lock unlock];
        return YES;
    }
    if ([opening containsObject:path]) {
        [lock unlock];
        return HXFail(error, HXExtensionLoadFailed, @"The extension is already initializing.");
    }
    [opening addObject:path];
    [lock unlock];

    void *handle = NULL;
    @try {
        handle = dlopen(path.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL);
        if (handle) return YES;
        const char *detail = dlerror();
        NSString *message = detail ? [NSString stringWithUTF8String:detail] : nil;
        return HXFail(error, HXExtensionLoadFailed, message ?: @"The runtime could not open the library.");
    } @finally {
        [lock lock];
        [opening removeObject:path];
        if (handle) [opened addObject:path];
        [lock unlock];
    }
}

@end
