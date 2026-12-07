// Behavioral host test for the Substrate/libhooker ObjC message-hook ABI:
// MSHookMessageEx, the legacy MSHookMessage (IMP return + prefix trampoline),
// libblackjack's LBHookMessage (real LIBHOOKER_ERR return), and MSHookClassPair.
// Built against the real Sources with ASAN+UBSan; the Apple ObjC runtime does
// the swizzling. Exit 0 = every contract held.
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <stdio.h>

#include "HelixSubstrate.h"
#include "HelixLibhooker.h"

static int failures;
#define CHECK(cond, msg) do { \
    if (cond) { printf("  ok: %s\n", msg); } \
    else { printf("  FAIL: %s\n", msg); failures++; } } while (0)

typedef int (*IntMsg)(id, SEL);

// --- fixtures ------------------------------------------------------------

@interface HXBase : NSObject @end
@implementation HXBase
- (int)answer { return 1; }
+ (int)klassAnswer { return 50; }
@end

@interface HXChild : HXBase @end   // inherits -answer, no override
@implementation HXChild
@end

@interface HXLegacy : NSObject @end
@implementation HXLegacy
- (int)value { return 7; }
@end

@interface HXPairTarget : NSObject @end
@implementation HXPairTarget
- (int)greet { return 1; }
@end

@interface HXPairHook : NSObject @end
@implementation HXPairHook
- (int)greet { return 99; }
@end

// --- replacements --------------------------------------------------------

static int repl_answer(id self, SEL _cmd) { (void)self; (void)_cmd; return 2; }
static int repl_child(id self, SEL _cmd) { (void)self; (void)_cmd; return 3; }
static int repl_klass(id self, SEL _cmd) { (void)self; (void)_cmd; return 60; }
static int repl_value(id self, SEL _cmd) { (void)self; (void)_cmd; return 8; }

int main(void) {
    @autoreleasepool {
        // 1. MSHookMessageEx replaces an inherited instance method: the override
        //    lands on the child, the base is untouched, orig calls through.
        printf("MSHookMessageEx (inherited instance method)\n");
        IMP childOrig = NULL;
        MSHookMessageEx([HXChild class], @selector(answer), (IMP)repl_child, &childOrig);
        CHECK(childOrig != NULL, "returns the inherited original IMP");
        CHECK([[HXChild new] answer] == 3, "child now runs the replacement");
        CHECK([[HXBase new] answer] == 1, "base implementation is left intact");
        CHECK(childOrig && ((IntMsg)childOrig)([HXChild new], @selector(answer)) == 1,
              "original IMP still returns 1");

        // 2. MSHookMessageEx on a directly-defined instance method.
        printf("MSHookMessageEx (direct instance method)\n");
        IMP baseOrig = NULL;
        MSHookMessageEx([HXBase class], @selector(answer), (IMP)repl_answer, &baseOrig);
        CHECK(baseOrig != NULL && ((IntMsg)baseOrig)([HXBase new], @selector(answer)) == 1,
              "original callable returns 1");
        CHECK([[HXBase new] answer] == 2, "base now runs the replacement");

        // 3. MSHookMessageEx on a class method (no instance method of that name).
        printf("MSHookMessageEx (class method path)\n");
        IMP klassOrig = NULL;
        MSHookMessageEx([HXBase class], @selector(klassAnswer), (IMP)repl_klass, &klassOrig);
        CHECK(klassOrig != NULL, "class-method original returned");
        CHECK([HXBase klassAnswer] == 60, "class method now replaced");
        CHECK(klassOrig && ((IntMsg)klassOrig)([HXBase class], @selector(klassAnswer)) == 50,
              "class-method original returns 50");

        // 4. MSHookMessageEx on an absent selector installs a placeholder.
        printf("MSHookMessageEx (missing selector -> placeholder added)\n");
        SEL ghost = @selector(hxGhostSelectorA);
        CHECK(![HXBase instancesRespondToSelector:ghost], "selector absent before");
        IMP sentinel = (IMP)0x1;
        MSHookMessageEx([HXBase class], ghost, (IMP)repl_answer, &sentinel);
        CHECK(sentinel == NULL, "original reported NULL");
        CHECK([HXBase instancesRespondToSelector:ghost], "selector installed after");

        // 5. Legacy MSHookMessage: returns the original IMP and, with a prefix,
        //    publishes the original under <prefix><selector>.
        printf("MSHookMessage (legacy IMP return + prefix trampoline)\n");
        IMP legacyOrig = MSHookMessage([HXLegacy class], @selector(value), (IMP)repl_value, "hxorig_");
        CHECK(legacyOrig != NULL, "returns original IMP");
        CHECK([[HXLegacy new] value] == 8, "replacement active");
        CHECK(legacyOrig && ((IntMsg)legacyOrig)([HXLegacy new], @selector(value)) == 7,
              "returned original IMP calls through to 7");
        SEL renamed = sel_registerName("hxorig_value");
        CHECK([HXLegacy instancesRespondToSelector:renamed], "prefix trampoline installed");
        IMP tramp = class_getMethodImplementation([HXLegacy class], renamed);
        CHECK(tramp && ((IntMsg)tramp)([HXLegacy new], renamed) == 7,
              "prefix trampoline calls the original (7)");

        // 6. LBHookMessage returns the real LIBHOOKER_ERR (not void), hooks an
        //    existing method, and does NOT add a placeholder when absent.
        printf("LBHookMessage (error return + no placeholder)\n");
        IMP lbOrig = NULL;
        enum LIBHOOKER_ERR ok = LBHookMessage([HXLegacy class], @selector(value),
                                              (IMP)repl_answer, &lbOrig);
        CHECK(ok == LIBHOOKER_OK, "existing selector -> LIBHOOKER_OK");
        CHECK(lbOrig != NULL, "existing selector -> original returned");

        SEL ghost2 = @selector(hxGhostSelectorB);
        IMP lbMiss = (IMP)0x1;
        enum LIBHOOKER_ERR miss = LBHookMessage([HXLegacy class], ghost2, (IMP)repl_answer, &lbMiss);
        CHECK(miss == LIBHOOKER_ERR_SELECTOR_NOT_FOUND, "absent selector -> SELECTOR_NOT_FOUND");
        CHECK(lbMiss == NULL, "absent selector -> *old NULL");
        CHECK(![HXLegacy instancesRespondToSelector:ghost2], "absent selector NOT installed (ElleKit semantics)");
        CHECK(HXHookLastError() == LIBHOOKER_ERR_SELECTOR_NOT_FOUND, "last error recorded");

        enum LIBHOOKER_ERR bad = LBHookMessage(nil, @selector(value), (IMP)repl_answer, NULL);
        CHECK(bad == LIBHOOKER_ERR_NO_SYMBOL, "NULL class -> LIBHOOKER_ERR_NO_SYMBOL");

        // 7. MSHookClassPair copies the hook class's instance methods onto target.
        printf("MSHookClassPair (instance methods copied)\n");
        MSHookClassPair([HXPairTarget class], [HXPairHook class], [NSObject class]);
        CHECK([[HXPairTarget new] greet] == 99, "target now runs the hook's -greet");

        // 8. NULL-argument guards do not crash and report nothing hooked.
        printf("argument guards\n");
        IMP g = (IMP)0x1;
        MSHookMessageEx(nil, @selector(value), (IMP)repl_answer, &g);
        CHECK(g == NULL, "MSHookMessageEx(nil) clears *result");
        CHECK(MSHookMessage(nil, @selector(value), (IMP)repl_answer, NULL) == NULL,
              "MSHookMessage(nil) returns NULL");
    }
    if (failures) { printf("objc-message: %d FAILURES\n", failures); return 1; }
    printf("objc-message: all contracts held\n");
    return 0;
}
