#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

FOUNDATION_EXPORT NSErrorDomain const HXExtensionErrorDomain;

typedef NS_ERROR_ENUM(HXExtensionErrorDomain, HXExtensionError) {
    HXExtensionInvalidPath = 1,
    HXExtensionInvalidFilter,
    HXExtensionHostMismatch,
    HXExtensionLoadFailed,
};

/// An explicit entry point for an app to load an approved extension into
/// its own process. The caller owns the directory, chooses the extension,
/// and is responsible for approving the code and its dependencies.
@interface HXExtensionHost : NSObject

- (instancetype)initWithDirectory:(NSURL *)directory
               applicationBundleID:(NSString *)bundleID NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;

/// Expects <name>.plist and <name>.dylib in the directory. Filters must
/// contain an exact match to this host's bundle identifier.
/// A successfully opened library is retained for the lifetime of the process.
- (BOOL)loadExtensionNamed:(NSString *)name error:(NSError **)error;

@end
NS_ASSUME_NONNULL_END
