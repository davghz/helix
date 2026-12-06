// On-device test for the Helix inline hooking engine and its ABI.
// Built and run by Tests/hook/run_device_tests.sh (as mobile, under /var/jb/tmp/hxhook).
#include "HelixLibhooker.h"
#include "HelixSubstrate.h"
#include "HXHook.h"
#include "HXHookPatch.h"
#include "HXHookRebind.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/ucontext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %d: ", __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } else { printf("ok   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef long (*fn1)(long);
extern long fx_bl(long), fx_mixed(long), fx_helper(long), fx_seven(long), fx_tbz(long);
extern fn1 fx_spin_table[32];
extern uint64_t fx_global;

#pragma mark - exe hooks

static fn1 orig_bl;
static long repl_bl(long x) { return orig_bl(x) * 2; }

static fn1 orig_mixed_abs;
static long repl_mixed(long x) { return orig_mixed_abs(x) + 7; }

static fn1 chain1_orig, chain2_orig;
static char chain_log[16];
static long chain1(long x) { strcat(chain_log, "1"); return chain1_orig(x) + 10; }
static long chain2(long x) { strcat(chain_log, "2"); return chain2_orig(x) + 20; }

extern long fx_ldrx(long);
static fn1 orig_ldrx;
static long repl_ldrx(long x) { return orig_ldrx(x) + 1; }

static long mixed_expect(long x) { return ((x & 4) ? 1000 : 0) + (x != 0) + (long)fx_global; }

static void test_exe(void) {
    long before = fx_bl(5);
    MSHookFunction((void *)fx_bl, (void *)repl_bl, (void **)&orig_bl);
    CHECK(orig_bl && orig_bl(5) == before, "exe fx_bl: orig(5) = %ld (want %ld)", orig_bl ? orig_bl(5) : -1, before);
    CHECK(fx_bl(5) == 2 * before, "exe fx_bl hooked: %ld", fx_bl(5));

    // TBZ + ADRP + CBZ in the overwritten 16 bytes (forced 4-word patch).
    hx_hook_force_kind = HX_BR_ABS;
    int err = HXHookFunction((void *)fx_mixed, (void *)repl_mixed, (void **)&orig_mixed_abs);
    hx_hook_force_kind = -1;
    CHECK(err == 0, "fx_mixed 4-word hook err=%d", err);
    long args[] = { 0, 1, 4, 5, 6, 12, -1, 1L << 40 };
    int good = 1;
    for (size_t i = 0; i < sizeof args / sizeof *args; i++) {
        long want = mixed_expect(args[i]);
        if (orig_mixed_abs(args[i]) != want || fx_mixed(args[i]) != want + 7) {
            good = 0;
            printf("   fx_mixed(%ld): orig %ld hooked %ld want %ld\n", args[i], orig_mixed_abs(args[i]),
                   fx_mixed(args[i]), want);
        }
    }
    CHECK(good, "fx_mixed: relocated TBZ/ADRP/CBZ call-original correct over %zu inputs",
          sizeof args / sizeof *args);

    // Chained double hook: second hook relocates the first one's branch.
    long base = fx_tbz(8);
    MSHookFunction((void *)fx_tbz, (void *)chain1, (void **)&chain1_orig);
    MSHookFunction((void *)fx_tbz, (void *)chain2, (void **)&chain2_orig);
    chain_log[0] = 0;
    long r = fx_tbz(8);
    CHECK(chain1_orig && chain2_orig && r == base + 30 && !strcmp(chain_log, "21"),
          "chained double hook: fx_tbz(8) = %ld (want %ld), order %s", r, base + 30, chain_log);
    chain_log[0] = 0;
    r = chain1_orig(8);
    CHECK(r == base && !chain_log[0], "chained: innermost orig = %ld", r);

    // Thread suspension off: trampolines go to a fresh page, never a live one.
    unsigned pages = hx_pool_pages();
    HXHookSetThreadSafety(0);
    MSHookFunction((void *)fx_ldrx, (void *)repl_ldrx, (void **)&orig_ldrx);
    HXHookSetThreadSafety(1);
    CHECK(orig_ldrx && orig_ldrx(0) == 0x0123456789abcdefL && fx_ldrx(0) == 0x0123456789abcdefL + 1 &&
          hx_pool_pages() == pages + 1, "thread safety off: LDR-literal prologue hooked from a fresh pool page");
}

#pragma mark - shared cache

static double (*orig_cfat)(void);
static int cfat_hits;
static double repl_cfat(void) { cfat_hits++; return orig_cfat() + 1.0e6; }

static int (*orig_open)(const char *, int, ...);
static int open_hits;
static int repl_open(const char *path, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if (path && strstr(path, "hxhook")) open_hits++;
    return orig_open(path, flags, mode);
}
static int (*orig_open2)(const char *, int, ...);
static int open2_hits;
static int repl_open2(const char *path, int flags, ...) {
    int mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, int);
        va_end(ap);
    }
    if (path && strstr(path, "hxhook")) open2_hits++;
    return orig_open2(path, flags, mode);
}

static CFTypeRef (*orig_mg)(CFStringRef, CFDictionaryRef);
static int mg_hits;
static CFTypeRef repl_mg(CFStringRef key, CFDictionaryRef options) { mg_hits++; return orig_mg(key, options); }

static void dump_words(const char *name, const void *p) {
    const uint32_t *w = p;
    printf("   %s @%p: %08x %08x %08x %08x %08x\n", name, p, w[0], w[1], w[2], w[3], w[4]);
}

static void test_cache(void) {
    void *cf = dlsym(RTLD_DEFAULT, "CFAbsoluteTimeGetCurrent");
    dump_words("CFAbsoluteTimeGetCurrent", cf);
    double t0 = CFAbsoluteTimeGetCurrent();
    MSHookFunction(cf, (void *)repl_cfat, (void **)&orig_cfat);
    double t1 = CFAbsoluteTimeGetCurrent(), t2 = orig_cfat ? orig_cfat() : 0;
    CHECK(orig_cfat && cfat_hits == 1 && t1 - t0 > 0.9e6 && t1 - t0 < 1.1e6 && t2 - t0 < 100,
          "shared cache CFAbsoluteTimeGetCurrent hooked (delta %.1f, orig delta %.3f)", t1 - t0, t2 - t0);
    dump_words("CFAbsoluteTimeGetCurrent patched", cf);

    // open: TBZ in its first 16 bytes. 4-word patch so the TBZ is relocated,
    // then a natural second hook on top (chained).
    void *op = dlsym(RTLD_DEFAULT, "open");
    dump_words("open", op);
    hx_hook_force_kind = HX_BR_ABS;
    int err = HXHookFunction(op, (void *)repl_open, (void **)&orig_open);
    hx_hook_force_kind = -1;
    CHECK(err == 0, "libsystem_kernel open hooked with 4-word patch (err %d)", err);
    const char *path = "/var/jb/tmp/hxhook/open-test.txt";
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    int ok = fd >= 0 && write(fd, "x", 1) == 1;
    if (fd >= 0) close(fd);
    int fd2 = open(path, O_RDONLY);
    char c = 0;
    ok = ok && fd2 >= 0 && read(fd2, &c, 1) == 1 && c == 'x';
    if (fd2 >= 0) close(fd2);
    int fd3 = open("/var/jb/tmp/hxhook/does-not-exist", O_RDONLY);
    CHECK(ok && open_hits == 3 && fd3 < 0, "open hook: O_CREAT mode forwarded, reads back, hits=%d, ENOENT kept (%d)",
          open_hits, fd3);
    dump_words("open patched", op);
    err = HXHookFunction(op, (void *)repl_open2, (void **)&orig_open2);
    fd = open(path, O_RDONLY);
    if (fd >= 0) close(fd);
    CHECK(err == 0 && fd >= 0 && open2_hits == 1 && open_hits == 4, "open chained second hook: hits %d/%d",
          open2_hits, open_hits);

    // MGCopyAnswer: tail-call thunk (mov x1,#0; b internal) - needs the island path.
    void *mg = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_NOW);
    void *mgf = mg ? dlsym(mg, "MGCopyAnswer") : NULL;
    if (mgf) {
        dump_words("MGCopyAnswer", mgf);
        unsigned islands = hx_hook_islands();
        CFTypeRef before = ((CFTypeRef(*)(CFStringRef, CFDictionaryRef))mgf)(CFSTR("ProductVersion"), NULL);
        err = HXHookFunction(mgf, (void *)repl_mg, (void **)&orig_mg);
        CFTypeRef after = ((CFTypeRef(*)(CFStringRef, CFDictionaryRef))mgf)(CFSTR("ProductVersion"), NULL);
        char buf[64] = "";
        if (after && CFGetTypeID(after) == CFStringGetTypeID())
            CFStringGetCString(after, buf, sizeof buf, kCFStringEncodingUTF8);
        CHECK(err == 0 && mg_hits == 1 && before && after && CFEqual(before, after),
              "MGCopyAnswer thunk hooked (islands %u -> %u), ProductVersion = %s", islands, hx_hook_islands(), buf);
        dump_words("MGCopyAnswer patched", mgf);
        if (before) CFRelease(before);
        if (after) CFRelease(after);
    } else {
        CHECK(0, "MGCopyAnswer not found");
    }
}

#pragma mark - hammering

static fn1 spin_orig[32];
static volatile int hammer_stop;
static long hammer_bad, hammer_calls;

#define R(i) static long spin_repl_##i(long x) { return __atomic_load_n(&spin_orig[i], __ATOMIC_ACQUIRE)(x) + 1000; }
R(0) R(1) R(2) R(3) R(4) R(5) R(6) R(7) R(8) R(9) R(10) R(11) R(12) R(13) R(14) R(15)
R(16) R(17) R(18) R(19) R(20) R(21) R(22) R(23) R(24) R(25) R(26) R(27) R(28) R(29) R(30) R(31)
static fn1 spin_repl[32] = {
    spin_repl_0, spin_repl_1, spin_repl_2, spin_repl_3, spin_repl_4, spin_repl_5, spin_repl_6, spin_repl_7,
    spin_repl_8, spin_repl_9, spin_repl_10, spin_repl_11, spin_repl_12, spin_repl_13, spin_repl_14, spin_repl_15,
    spin_repl_16, spin_repl_17, spin_repl_18, spin_repl_19, spin_repl_20, spin_repl_21, spin_repl_22, spin_repl_23,
    spin_repl_24, spin_repl_25, spin_repl_26, spin_repl_27, spin_repl_28, spin_repl_29, spin_repl_30, spin_repl_31,
};

static void *hammer(void *arg) {
    long x = (long)(uintptr_t)arg * 1000003, bad = 0, calls = 0;
    while (!hammer_stop) {
        for (int i = 0; i < 32; i++) {
            long r = fx_spin_table[i](x);
            if (r != x + 4 && r != x + 1004) bad++;
            fn1 o = __atomic_load_n(&spin_orig[i], __ATOMIC_ACQUIRE);
            if (o && o(x) != x + 4) bad++;
            calls++;
            x++;
        }
    }
    __atomic_add_fetch(&hammer_bad, bad, __ATOMIC_RELAXED);
    __atomic_add_fetch(&hammer_calls, calls, __ATOMIC_RELAXED);
    return NULL;
}

static void test_hammer(void) {
    enum { THREADS = 6 };
    pthread_t threads[THREADS];
    hammer_stop = 0;
    for (long i = 0; i < THREADS; i++) pthread_create(&threads[i], NULL, hammer, (void *)i);
    usleep(50000);
    unsigned fixups = 0;
    int okHooks = 0;
    hx_hook_force_kind = HX_BR_ABS;  // overwrite all four adds: threads park inside
    for (int round = 0; round < 32; round++) {
        // The engine stores the original before the patch goes live, so the
        // replacement can run on another thread the instant the write lands.
        if (HXHookFunction((void *)fx_spin_table[round], (void *)spin_repl[round], (void **)&spin_orig[round]) == 0)
            okHooks++;
        fixups += hx_patch_last_fixups();
        usleep(2000);
    }
    hx_hook_force_kind = -1;
    usleep(50000);
    hammer_stop = 1;
    for (int i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
    int allHooked = 1;
    for (int i = 0; i < 32; i++) allHooked &= fx_spin_table[i](1) == 1005;
    CHECK(okHooks == 32 && allHooked && hammer_bad == 0,
          "hammer: %d threads, %ld calls during 32 hook installs, %ld bad results, %u threads relocated out of patched bytes",
          THREADS, hammer_calls, hammer_bad, fixups);
}

#pragma mark - threads parked inside the patched bytes

typedef long (*readfn)(long, void *, long);
extern long fx_sleep(long, void *, long), fx_callpark(long, void *, long);
static readfn orig_sleep, orig_callpark;
static int sleep_hits, callpark_hits;
static long repl_sleep(long fd, void *buf, long n) { sleep_hits++; return orig_sleep(fd, buf, n); }
static long repl_callpark(long fd, void *buf, long n) { callpark_hits++; return orig_callpark(fd, buf, n); }

typedef struct { readfn fn; int fd; long result; char byte; } park_arg;
static void *park(void *p) {
    park_arg *a = p;
    a->result = a->fn(a->fd, &a->byte, 1);
    return NULL;
}

static void test_parked(void) {
    int p1[2], p2[2];
    pipe(p1);
    pipe(p2);
    park_arg a1 = { (readfn)fx_sleep, p1[0], -1, 0 }, a2 = { (readfn)fx_callpark, p2[0], -1, 0 };
    pthread_t t1, t2;
    pthread_create(&t1, NULL, park, &a1);
    pthread_create(&t2, NULL, park, &a2);
    usleep(200000);  // both blocked in read()
    hx_hook_force_kind = HX_BR_ABS;
    int e1 = HXHookFunction((void *)fx_sleep, (void *)repl_sleep, (void **)&orig_sleep);
    unsigned f1 = hx_patch_last_fixups();
    int e2 = HXHookFunction((void *)fx_callpark, (void *)repl_callpark, (void **)&orig_callpark);
    unsigned f2 = hx_patch_last_fixups();
    hx_hook_force_kind = -1;
    write(p1[1], "a", 1);
    write(p2[1], "b", 1);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    CHECK(!e1 && f1 == 1 && a1.result == 1 && a1.byte == 'a',
          "thread blocked at fx_sleep+8 (PC inside patch) moved to trampoline: fixups %u, read -> %ld '%c'",
          f1, a1.result, a1.byte);
    CHECK(!e2 && f2 == 1 && a2.result == 1 && a2.byte == 'b',
          "saved return address fx_callpark+12 on the stack moved to trampoline: fixups %u, read -> %ld '%c'",
          f2, a2.result, a2.byte);
    write(p1[1], "c", 1);
    write(p2[1], "d", 1);
    char c = 0, d = 0;
    long r1 = fx_sleep(p1[0], &c, 1), r2 = fx_callpark(p2[0], &d, 1);
    CHECK(r1 == 1 && c == 'c' && r2 == 1 && d == 'd' && sleep_hits == 1 && callpark_hits == 1,
          "after resume: hooked fx_sleep/fx_callpark (relocated svc + bl) still read correctly");
}

#pragma mark - refusals and the pluggable writer

static int fallback_calls, primary_calls;
static kern_return_t refusing_fallback(void *dst, const void *src, size_t len) { fallback_calls++; return KERN_PROTECTION_FAILURE; }
static kern_return_t counting_primary(void *dst, const void *src, size_t len) {
    primary_calls++;
    return HXHookMemoryRawFallback ? KERN_FAILURE : KERN_SUCCESS;
}
static long refused_data = 5;

static void test_refusals(void) {
    unsigned long size = 0;
    Dl_info info;
    dladdr((void *)test_refusals, &info);
    uint8_t *writer = getsectiondata(info.dli_fbase, "__TEXT", "__hx_patch", &size);
    uint32_t nop = 0xd503201f;
    void *o = (void *)1;
    HXHookMemoryRawFallback = refusing_fallback;
    MSHookMemory(writer + 8, &nop, 4);
    int e1 = HXHookLastError();
    MSHookFunction(writer, (void *)fx_helper, &o);
    int e2 = HXHookLastError();
    CHECK(writer && e1 == 4 && e2 == 4 && o == NULL && fallback_calls == 2,
          "write into the writer's own page refused cleanly (errors %d/%d), *result NULL, fallback slot tried %d times",
          e1, e2, fallback_calls);
    HXHookMemoryRawFallback = NULL;
    MSHookMemory((void *)0x10, &nop, 4);
    int e3 = HXHookLastError();
    o = (void *)1;
    MSHookFunction((void *)&refused_data, (void *)fx_helper, &o);  // data, not code
    int e4 = HXHookLastError();
    CHECK(e3 == 4 && e4 == 4 && o == NULL && refused_data == 5, "unmapped / non-code targets refused (%d, %d)", e3, e4);

    kern_return_t (*saved)(void *, const void *, size_t) = HXHookMemoryRaw;
    HXHookMemoryRaw = counting_primary;
    long v = 9;
    MSHookMemory(&refused_data, &v, sizeof v);  // counting writer claims success without writing
    int e5 = HXHookLastError();
    HXHookMemoryRaw = saved;
    CHECK(primary_calls == 1 && e5 == 0 && refused_data == 5, "replaced HXHookMemoryRaw receives the write (%d call)",
          primary_calls);
}

#pragma mark - __interpose of a dlopen()ed image

__attribute__((noinline)) static pid_t call_getpid(void) { return getpid(); }

static void test_interpose(const char *dir) {
    char path[1024], late[1024];
    snprintf(path, sizeof path, "%s/HXInterposeFixture.dylib", dir);
    snprintf(late, sizeof late, "%s/HXInterposeLate.dylib", dir);
    pid_t (*gp)(void) = call_getpid;  // goes through this image's GOT on every call
    pid_t real = gp();
    void *h = dlopen(path, RTLD_NOW);
    if (!h) { CHECK(0, "dlopen %s: %s", path, dlerror()); return; }
    pid_t afterOpen = gp();
    const struct mach_header_64 *mh = NULL;
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if (strstr(_dyld_get_image_name(i), "HXInterposeFixture")) mh = (const void *)_dyld_get_image_header(i);
    int slots = hx_apply_interpose(mh);
    pid_t afterApply = gp();
    CHECK(afterOpen == real && slots > 0 && afterApply == real + 1000000,
          "__interpose: dlopen alone %s (%d), hx_apply_interpose rewrote %d slots, getpid -> %d (real %d)",
          afterOpen == real ? "ignored" : "APPLIED?", afterOpen, slots, afterApply, real);
    void *lh = dlopen(late, RTLD_NOW);
    pid_t (*lateGetpid)(void) = lh ? (pid_t (*)(void))dlsym(lh, "hx_late_getpid") : NULL;
    CHECK(lateGetpid && lateGetpid() == real + 1000000, "__interpose reaches an image loaded afterwards: %d",
          lateGetpid ? lateGetpid() : -1);
    CHECK(hx_apply_interpose((const void *)((const char *)mh + 16)) == -1, "hx_apply_interpose rejects a non-image");
}

#pragma mark - memory / libhooker / symbols

static long repl_seven(long x) { return 77; }

__attribute__((noinline, used)) static long hx_private_static_fn(long x) { return x * 3 + 1; }

static int (*orig_getppid_rebind)(void);
static int rebind_hits;
static int repl_getppid(void) { rebind_hits++; return 4242; }

static void test_api(void) {
    uint32_t mov8 = 0xd2800100;  // mov x0, #8
    MSHookMemory((void *)fx_seven, &mov8, 4);
    CHECK(fx_seven(0) == 8 && HXHookLastError() == 0, "MSHookMemory rewrote fx_seven -> %ld", fx_seven(0));

    uint32_t mov9 = 0xd2800120;
    struct LHMemoryPatch patches[2] = { { (void *)fx_seven, &mov9, 4, NULL }, { NULL, &mov9, 4, NULL } };
    CHECK(LHPatchMemory(patches, 2) == 1 && fx_seven(0) == 9, "LHPatchMemory: 1 of 2 applied, fx_seven -> %ld",
          fx_seven(0));

    void *o1 = (void *)1, *o2 = (void *)1;
    extern long fx_cbz(long);
    long cbzBefore = fx_cbz(0);
    struct LHFunctionHook hooks[3] = {
        { NULL, (void *)repl_seven, &o1, NULL },
        { (void *)fx_cbz, (void *)repl_seven, &o2, NULL },
        { (void *)fx_helper, (void *)repl_seven, NULL, &(struct LHFunctionHookOptions){ LHOptionsSetJumpReg, 3 } },
    };
    int n = LHHookFunctions(hooks, 3);
    CHECK(n == 1 && o1 == NULL && o2 && ((fn1)o2)(0) == cbzBefore && fx_cbz(0) == 77 && HXHookLastError() != 0,
          "LHHookFunctions: %d of 3 installed, NULL entry -> oldptr NULL, bad jmp_reg refused (last err %d: %s)",
          n, HXHookLastError(), LHStrError(HXHookLastError()));

    uint32_t code[2] = { 0xd2800540, 0xd65f03c0 };  // mov x0,#42; ret
    void *page = NULL;
    bool ok = LHExecMemory(&page, code, sizeof code);
    CHECK(ok && page && ((fn1)page)(0) == 42, "LHExecMemory runs copied code -> %ld", ok ? ((fn1)page)(0) : -1);

    Dl_info mainInfo;
    dladdr((void *)test_api, &mainInfo);
    void *self = mainInfo.dli_fbase;  // image 0 is Dopamine's systemhook, not us
    fn1 priv = (fn1)MSFindSymbol(self, "_hx_private_static_fn");
    CHECK(priv == hx_private_static_fn && priv(4) == 13, "MSFindSymbol private static in exe: %p", (void *)priv);
    CHECK(MSFindSymbol(self, "hx_private_static_fn") == (void *)hx_private_static_fn, "MSFindSymbol without underscore");
    CHECK(MSFindSymbol(self, "_no_such_symbol_hx") == NULL, "MSFindSymbol miss -> NULL");
    CHECK(MSFindSymbol(NULL, "_hx_private_static_fn") == (void *)hx_private_static_fn, "MSFindSymbol(NULL) symtab scan");
    CHECK(MSFindSymbol((char *)self + 4, "_hx_private_static_fn") == NULL, "MSFindSymbol bad image -> NULL");

    struct hx_rebinding rb = { "getppid", (void *)repl_getppid, (void **)&orig_getppid_rebind };
    int pp = getppid();
    int slots = HXRebindSymbols(&rb, 1);
    int (*volatile gp)(void) = getppid;
    int via = getppid();
    CHECK(slots > 0 && via == 4242 && rebind_hits >= 1 && orig_getppid_rebind && orig_getppid_rebind() == pp,
          "HXRebindSymbols getppid: %d slots, call -> %d, orig -> %d", slots, via,
          orig_getppid_rebind ? orig_getppid_rebind() : -1);
    (void)gp;
}

// Shared-cache local (non-exported) symbols, validated against the image's
// LC_FUNCTION_STARTS (an independent table of every function start).
static int in_function_starts(const struct mach_header_64 *mh, intptr_t slide, uint64_t address) {
    const struct linkedit_data_command *fs = NULL;
    const struct segment_command_64 *text = NULL, *le = NULL;
    const uint8_t *p = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++, p += ((const struct load_command *)p)->cmdsize) {
        const struct load_command *lc = (const void *)p;
        if (lc->cmd == LC_FUNCTION_STARTS) fs = (const void *)lc;
        if (lc->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)lc)->segname, "__TEXT")) text = (const void *)lc;
        if (lc->cmd == LC_SEGMENT_64 && !strcmp(((const struct segment_command_64 *)lc)->segname, "__LINKEDIT")) le = (const void *)lc;
    }
    if (!fs || !text || !le) return -1;
    const uint8_t *data = (const uint8_t *)(uintptr_t)(le->vmaddr + slide - le->fileoff + fs->dataoff);
    const uint8_t *end = data + fs->datasize;
    uint64_t addr = text->vmaddr + slide;
    while (data < end) {
        uint64_t delta = 0;
        int shift = 0;
        do { delta |= (uint64_t)(*data & 0x7f) << shift; shift += 7; } while (*data++ & 0x80 && data < end);
        if (!delta) break;
        addr += delta;
        if (addr == address) return 1;
    }
    return 0;
}

static void test_cache_locals(int argc, char **argv) {
    const void *cf = MSGetImageByName("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation");
    int idx = -1;
    for (uint32_t i = 0; i < _dyld_image_count(); i++) if ((const void *)_dyld_get_image_header(i) == cf) idx = (int)i;
    if (!cf || idx < 0) { CHECK(0, "CoreFoundation image"); return; }
    intptr_t slide = _dyld_get_image_vmaddr_slide((uint32_t)idx);
    int found = 0, starts = 0;
    for (int i = 1; i < argc; i++) {
        void *a = MSFindSymbol((void *)cf, argv[i]);
        Dl_info info;
        int own = a && dladdr(a, &info) && info.dli_fbase == cf;
        int fsHit = a ? in_function_starts(cf, slide, (uint64_t)a) : 0;
        printf("   %-48s %p own=%d function_start=%d\n", argv[i], a, own, fsHit);
        found += own;
        starts += fsHit == 1;
    }
    CHECK(argc > 1 && found == argc - 1 && starts == argc - 1,
          "MSFindSymbol shared-cache local symbols: %d/%d found, %d at LC_FUNCTION_STARTS entries", found, argc - 1, starts);
}

static void on_crash(int sig, siginfo_t *info, void *context) {
    ucontext_t *uc = context;
    char line[256];
    int n = snprintf(line, sizeof line, "CRASH sig %d addr %p pc %#llx lr %#llx thread %p\n", sig, info->si_addr,
                     (unsigned long long)uc->uc_mcontext->__ss.__pc, (unsigned long long)uc->uc_mcontext->__ss.__lr,
                     (void *)pthread_self());
    write(1, line, (size_t)n);
    _exit(128 + sig);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_crash;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGTRAP, &sa, NULL);
    if (argc > 1 && !strcmp(argv[1], "--cf-offset")) {
        const struct mach_header *cf = MSGetImageByName("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation");
        for (uint32_t i = 0; i < _dyld_image_count(); i++)
            if (_dyld_get_image_header(i) == cf)
                printf("%llx\n", (unsigned long long)((uintptr_t)cf - _dyld_get_image_vmaddr_slide(i) - 0x180000000ULL));
        return 0;
    }
    printf("fx_spin_0 %p hammer %p main %p\n", (void *)fx_spin_table[0], (void *)hammer, (void *)main);
    test_exe();
    test_cache();
    test_api();
    test_refusals();
    test_hammer();
    test_parked();
    const char *dir = getenv("HX_FIXTURE_DIR");
    if (dir) test_interpose(dir);
    test_cache_locals(argc, argv);
    printf("pool pages %u, islands %u\n", hx_pool_pages(), hx_hook_islands());
    printf("%d/%d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
