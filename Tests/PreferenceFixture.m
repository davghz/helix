// Replace only the CFPreferences domain transport in the test builds.
// HX_TEST_PREF_FILE always names a file in the test's temporary directory.
#import <Foundation/Foundation.h>
#include "HelixPreferences.h"

static NSString *path(void) { return @(getenv("HX_TEST_PREF_FILE")); }

CFPropertyListRef HXTestCopy(CFStringRef key, CFStringRef domain) {
    if (!CFEqual(domain, HX_PREF_DOMAIN)) abort();
    id value = [NSDictionary dictionaryWithContentsOfFile:path()][(__bridge NSString *)key];
    return CFBridgingRetain(value);
}
void HXTestSet(CFStringRef key, CFPropertyListRef value, CFStringRef domain) {
    if (!CFEqual(domain, HX_PREF_DOMAIN)) abort();
    NSMutableDictionary *prefs = [[NSDictionary dictionaryWithContentsOfFile:path()] mutableCopy];
    if (!prefs) prefs = [NSMutableDictionary dictionary];
    prefs[(__bridge NSString *)key] = (__bridge id)value;
    if (![prefs writeToFile:path() atomically:YES]) abort();
}
Boolean HXTestSync(CFStringRef domain) { return CFEqual(domain, HX_PREF_DOMAIN); }
