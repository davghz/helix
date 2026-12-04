// Exercise the real controller and private class binding in a fixture process.
#import <UIKit/UIKit.h>
#include <dlfcn.h>
#include "HelixPreferences.h"

@protocol HXPaneRead <NSObject>
- (id)saved:(id)specifier;
- (id)active:(id)specifier;
- (void)save:(id)value specifier:(id)specifier;
- (id)specifiers;
- (UIAlertController *)thresholdResetAlert;
- (void)restoreThreshold;
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2 || argc > 3) return 2;
        if (!dlopen("/System/Library/PrivateFrameworks/Preferences.framework/Preferences",
                    RTLD_NOW | RTLD_GLOBAL)) { puts(dlerror()); return 1; }
        NSBundle *bundle = [NSBundle bundleWithPath:@(argv[1])];
        NSError *error = nil;
        if (![bundle loadAndReturnError:&error]) {
            fprintf(stderr, "%s\n", error.description.UTF8String);
            return 1;
        }
        id<HXPaneRead> controller = [[bundle.principalClass alloc] init];
        if (!controller) return 1;
        if (argc == 3) {
            if (!strcmp(argv[2], "save")) [controller save:@2 specifier:nil];
            else if (!strcmp(argv[2], "reset")) [controller restoreThreshold];
            else if (!strcmp(argv[2], "prompt")) {
                UIAlertController *alert = [controller thresholdResetAlert];
                printf("%s | %s | %s\n", alert.title.UTF8String,
                       [alert.actions[0].title UTF8String], [alert.actions[1].title UTF8String]);
            } else return 2;
        }
        printf("rows=%lu saved=%s active=%s\n", (unsigned long)[[controller specifiers] count],
               [[[controller saved:nil] description] UTF8String] ?: "invalid",
               [[[controller active:nil] description] UTF8String]);
    }
    return 0;
}
