#import <Foundation/Foundation.h>
#include <mach-o/dyld.h>
#include <stdio.h>
#include <string.h>
#include "HXFilter.h"

static NSString *fixture;
static int failures;

static void check(const char *label, bool passed) {
    printf("%s %s\n", passed ? "PASS" : "FAIL", label);
    if (!passed) ++failures;
}

static void expect(const char *label, NSData *data, int wanted, const char *why) {
    const char *reason = NULL;
    if (![data writeToFile:fixture atomically:NO]) {
        check(label, false);
        return;
    }
    struct stat identity, expected;
    const char *path = [fixture fileSystemRepresentation];
    int actual = hxFilterMatch(path, "SpringBoard", "com.apple.springboard", &reason, &identity);
    bool ok = actual == wanted && reason && strstr(reason, why) && stat(path, &expected) == 0 &&
              identity.st_dev == expected.st_dev && identity.st_ino == expected.st_ino;
    if (!ok) fprintf(stderr, "%s: result %d, reason %s\n", label, actual, reason ?: "(missing)");
    check(label, ok);
}

static NSData *encode(id plist, NSPropertyListFormat format) {
    return [NSPropertyListSerialization dataWithPropertyList:plist format:format options:0 error:NULL];
}

static void filter(const char *label, id restrictions, int wanted, const char *why) {
    expect(label, encode(@{@"Filter": restrictions}, NSPropertyListBinaryFormat_v1_0), wanted, why);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: HXFilterTests scratch-plist-path\n");
        return 2;
    }
    @autoreleasepool {
        fixture = [NSString stringWithUTF8String:argv[1]];
        NSString *absent = [fixture stringByAppendingPathExtension:@"absent"];
        const char *reason = NULL;
        int result = hxFilterMatch([absent fileSystemRepresentation], "Fixture", NULL, &reason, NULL);
        check("missing plist reports an incomplete read separately from a bad filter",
              result == HX_FILTER_ERROR && reason && strstr(reason, "cannot open"));
        NSString *openStep = @"Filter = { Bundles = (\"com.apple.springboard\"); };";
        expect("OpenStep unbraced bundle filter matches com.apple.springboard",
               [openStep dataUsingEncoding:NSUTF8StringEncoding], HX_FILTER_MATCH, "matched");
        expect("XML executable filter matches SpringBoard",
               encode(@{@"Filter": @{@"Executables": @[@"SpringBoard"]}}, NSPropertyListXMLFormat_v1_0),
               HX_FILTER_MATCH, "matched");
        filter("binary bundle list matches its second identifier",
               @{@"Bundles": @[@"com.example.absent", @"com.apple.springboard"]}, HX_FILTER_MATCH, "matched");
        filter("Bundles rejects executable basename SpringBoard",
               @{@"Bundles": @[@"SpringBoard"]}, HX_FILTER_MISS, "bundle");
        filter("Executables rejects bundle identifier com.apple.springboard",
               @{@"Executables": @[@"com.apple.springboard"]}, HX_FILTER_MISS, "executable");
        filter("Executables requires exact case and basename",
               @{@"Executables": @[@"springboard", @"SpringBoard.app", @"/Apps/SpringBoard"]},
               HX_FILTER_MISS, "executable");
        filter("Bundles matches an already-loaded framework",
               @{@"Bundles": @[@"com.apple.Foundation"]}, HX_FILTER_MATCH, "matched");
        filter("Classes matches a registered class", @{@"Classes": @[@"NSObject"]}, HX_FILTER_MATCH, "matched");
        uint32_t images = _dyld_image_count();
        filter("Classes rejects an absent class", @{@"Classes": @[@"HXAbsentFixtureClass"]},
               HX_FILTER_MISS, "class");
        check("absent class lookup leaves loaded image count unchanged", images == _dyld_image_count());
        filter("all supplied targeting keys must match by default",
               @{@"Executables": @[@"SpringBoard"], @"Classes": @[@"HXAbsentFixtureClass"]},
               HX_FILTER_MISS, "class");
        filter("Mode Any accepts one matching target key",
               @{@"Mode": @"Any", @"Executables": @[@"SpringBoard"], @"Classes": @[@"HXAbsentFixtureClass"]},
               HX_FILTER_MATCH, "matched");
        double version = kCFCoreFoundationVersionNumber;
        filter("CoreFoundationVersion includes the lower bound with an open upper bound",
               @{@"Classes": @[@"NSObject"], @"CoreFoundationVersion": @[@(version)]}, HX_FILTER_MATCH, "matched");
        filter("CoreFoundationVersion excludes the upper bound even with Mode Any",
               @{@"Mode": @"Any", @"Classes": @[@"NSObject"], @"CoreFoundationVersion": @[@0, @(version)]},
               HX_FILTER_MISS, "outside");
        filter("CoreFoundationVersion rejects a boolean bound",
               @{@"Classes": @[@"NSObject"], @"CoreFoundationVersion": @[@YES]}, HX_FILTER_INVALID, "bounds");
        filter("matching entry cannot hide malformed array member",
               @{@"Executables": @[@"SpringBoard", @42]}, HX_FILTER_INVALID, "Executables");
        filter("empty target array gives a reason", @{@"Bundles": @[]}, HX_FILTER_INVALID, "Bundles");
        filter("empty Filter gives a reason", @{}, HX_FILTER_INVALID, "no targets");
        expect("missing Filter gives a reason", encode(@{}, NSPropertyListBinaryFormat_v1_0),
               HX_FILTER_INVALID, "missing Filter");
        filter("nondictionary Filter gives a reason", @"SpringBoard", HX_FILTER_INVALID, "dictionary");
        filter("unsupported restriction rejects an otherwise matching filter",
               @{@"Executables": @[@"SpringBoard"], @"Unsupported": @YES}, HX_FILTER_INVALID, "unsupported Filter key");
        filter("unknown Mode gives a reason", @{@"Mode": @"Unknown", @"Classes": @[@"NSObject"]},
               HX_FILTER_INVALID, "Filter.Mode");
        expect("malformed plist gives a reason", [@"{Filter=(" dataUsingEncoding:NSUTF8StringEncoding],
               HX_FILTER_INVALID, "unparseable");
    }
    return failures ? 1 : 0;
}
