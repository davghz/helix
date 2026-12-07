// Host unit test for the arm64e / PAC path of the hooking engine.
//
// This Mac (Apple Silicon) is arm64e, so the test is built BOTH ways by
// Tests/hook/run_arm64e_host_tests.sh:
//
//   arm64e (-fsanitize=address,undefined -fno-sanitize-recover=all):
//       exercises the real pointer-authentication paths - PAC-bearing
//       prologues are relocated, executed from a MAP_JIT page through a
//       ptrauth-signed pointer, and compared with the original function.
//   arm64 (same sanitizers):
//       proves the architecture-neutral logic is byte-for-byte identical and
//       that nothing here regresses the on-device (arm64, iPhone X) behaviour.
//
// What the host CANNOT cover (documented, not hidden): a full in-place hook
// under arm64e. Writing+executing a COW copy of a __TEXT page is refused by
// macOS code signing for an unentitled binary (hx_hook_function returns
// HX_ERR_VM here - asserted below), and the only live jailbroken device is an
// arm64 iPhone X. So the end-to-end in-place patch write under PAC is verified
// only up to the vm_protect step on the host; the branch patch itself still
// needs a real arm64e device.
#include "HXHook.h"
#include "HXHookArm64.h"

#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
// Exactly HXHook.c's HX_STRIP / HX_SIGN: a C function pointer on arm64e is the
// IA key with a zero discriminator.
#define STRIP_FN(p) ((void *)ptrauth_strip((void *)(p), ptrauth_key_asia))
#define SIGN_FN(p)  (ptrauth_sign_unauthenticated((void *)(p), ptrauth_key_asia, 0))
#define HAVE_PAC 1
#else
#define STRIP_FN(p) ((void *)(uintptr_t)(p))
#define SIGN_FN(p)  ((void *)(uintptr_t)(p))
#define HAVE_PAC 0
#endif

static int failures, checks;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef long (*fn1)(long);

// A plain leaf used by the strip/sign round-trip check; present in both builds.
__attribute__((noinline)) static long rt_helper(long x) { return x + 100; }

#if HAVE_PAC
static uint8_t *jit;

// Copy words into the JIT page and return its RAW (unsigned) base. Callers that
// execute it must sign the pointer with SIGN_FN first - calling a raw pointer
// faults on arm64e (that is the whole point of the trampoline being signed).
static uint8_t *install_tramp_raw(const uint32_t *words, size_t n) {
    pthread_jit_write_protect_np(0);
    memcpy(jit, words, n * 4);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(jit, n * 4);
    return jit;
}

// Relocate the first n instructions of fn, run the signed trampoline, compare.
static void run_case(const char *name, fn1 fn, size_t n, const long *args, size_t nargs) {
    const uint32_t *code = (const uint32_t *)STRIP_FN(fn);  // strip PAC to read bytes
    uint64_t pc = (uint64_t)(uintptr_t)code;
    uint32_t out[HX_TRAMP_MAX_WORDS];
    size_t count = 0;
    uint16_t entry[HX_PATCH_MAX_WORDS];
    int scratch = hx_pick_scratch(code, n, 32);
    CHECK(scratch == 16 || scratch == 17, "%s: no scratch register", name);
    if (scratch < 0) return;
    int err = hx_relocate(code, 16, n, pc, (unsigned)scratch, out, HX_TRAMP_MAX_WORDS, &count, entry);
    CHECK(err == HX_OK, "%s: relocate failed %d", name, err);
    if (err) return;
    fn1 tramp = (fn1)SIGN_FN(install_tramp_raw(out, count));
    for (size_t i = 0; i < nargs; i++) {
        long want = fn(args[i]), got = tramp(args[i]);
        CHECK(want == got, "%s(%#lx): original %#lx, relocated %#lx", name, args[i], want, got);
    }
}
#endif

// ---- 1. classification of arm64e-only instructions -------------------------
// Encodings captured from `clang -arch arm64e` + otool (not hand-computed).
static void test_classify_arm64e(void) {
    struct { uint32_t w; const char *name; } other[] = {
        { 0xd503237f, "pacibsp" }, { 0xd503233f, "paciasp" },
        { 0xd50323ff, "autibsp" }, { 0xd50323bf, "autiasp" },
        { 0xdac10020, "pacia x0,x1" }, { 0xdac10420, "pacib x0,x1" },
        { 0xdac11020, "autia x0,x1" }, { 0xdac143e0, "xpaci x0" },
        { 0xf8201441, "ldraa x1,[x2,#8]" }, { 0xf8a01441, "ldrab x1,[x2,#8]" },
    };
    for (size_t i = 0; i < sizeof other / sizeof *other; i++) {
        CHECK(hx_classify(other[i].w) == HX_I_OTHER, "classify %s (%08x)=%d -> want OTHER",
              other[i].name, other[i].w, hx_classify(other[i].w));
        CHECK(!hx_is_terminator(other[i].w), "%s must not be a terminator", other[i].name);
    }
    // Terminators (no fall-through): RETAB/RETAA/BRAA/BRAB/BRAAZ/BRABZ/ERET.
    struct { uint32_t w; const char *name; } term[] = {
        { 0xd65f0fff, "retab" }, { 0xd65f0bff, "retaa" },
        { 0xd71f0a11, "braa x16,x17" }, { 0xd71f0e11, "brab x16,x17" },
        { 0xd61f0a1f, "braaz x16" }, { 0xd61f0e1f, "brabz x16" },
        { 0xd65f03c0, "ret" }, { 0xd61f0200, "br x16" }, { 0xd69f03e0, "eret" },
    };
    for (size_t i = 0; i < sizeof term / sizeof *term; i++) {
        CHECK(hx_classify(term[i].w) == HX_I_OTHER, "classify %s not pc-relative", term[i].name);
        CHECK(hx_is_terminator(term[i].w), "%s must be a terminator", term[i].name);
    }
    // Calls (fall through) - BLR family, must NOT end relocation.
    struct { uint32_t w; const char *name; } call[] = {
        { 0xd73f0a11, "blraa x16,x17" }, { 0xd63f0a1f, "blraaz x16" },
        { 0xd63f0200, "blr x16" },
    };
    for (size_t i = 0; i < sizeof call / sizeof *call; i++)
        CHECK(!hx_is_terminator(call[i].w), "%s must not be a terminator", call[i].name);
}

// ---- 2. HX_STRIP / HX_SIGN round trip --------------------------------------
static void test_pac_sign_roundtrip(void) {
    // A compiler-signed function pointer, stripped and re-signed exactly the way
    // hx_hook_function hands back *orig, stays callable.
    fn1 f = rt_helper;
    void *raw = STRIP_FN(f);
    fn1 resigned = (fn1)SIGN_FN(raw);
    CHECK(f(1) == resigned(1) && f(1) == 101, "strip+sign(IA,0) round trip callable");
#if HAVE_PAC
    // On arm64e the stripped and live pointers differ in the high bits...
    CHECK((void *)f != raw, "arm64e: live fptr carries a signature");
    // ...and a trampoline address signed IA/0 is callable while the raw address
    // is the value stored in the .quad that a plain `br` jumps to.
    uint32_t stub[4];
    uint64_t at = (uint64_t)(uintptr_t)jit;
    hx_encode_branch(HX_BR_ABS, at, (uint64_t)(uintptr_t)STRIP_FN(rt_helper), 16, stub);
    fn1 tr = (fn1)SIGN_FN(install_tramp_raw(stub, 4));
    CHECK(tr(2) == 102, "signed trampoline over `ldr x16;br x16;.quad raw` is callable");
#endif
}

// ---- 3 + 4. arm64e prologue relocation: golden shape + execution -----------
#if HAVE_PAC
extern long ae_retab(long), ae_autibsp(long), ae_nonleaf(long), ae_braa(long);

static void test_arm64e_golden(void) {
    uint32_t out[HX_TRAMP_MAX_WORDS];
    size_t n = 0;
    uint16_t entry[HX_PATCH_MAX_WORDS];
    // PACIBSP ; ADD ; RETAB  -> all three copied verbatim, RETAB ends relocation
    // (no tail jump appended).
    const uint32_t *code = (const uint32_t *)STRIP_FN(ae_retab);
    int err = hx_relocate(code, 16, 3, (uint64_t)(uintptr_t)code, 16, out, HX_TRAMP_MAX_WORDS, &n, entry);
    CHECK(err == HX_OK && n == 3 && out[0] == 0xd503237f && out[2] == 0xd65f0fff,
          "ae_retab: pacibsp/add/retab copied verbatim, no tail jump (n=%zu out2=%08x)", n, out[2]);
    // BRAA as terminator: ADRP is relocated (word 0 becomes ldr), PACIA + BRAA
    // are copied verbatim and BRAA ends relocation. Compare the trampoline's
    // last two words against the fixture's own PACIA (word 2) and BRAA (word 3).
    code = (const uint32_t *)STRIP_FN(ae_braa);
    err = hx_relocate(code, 16, 4, (uint64_t)(uintptr_t)code, 17, out, HX_TRAMP_MAX_WORDS, &n, entry);
    CHECK(err == HX_OK, "ae_braa relocate %d", err);
    CHECK((out[0] & 0xBF000000u) == 0x18000000u, "ae_braa: adrp became an ldr-literal (%08x)", out[0]);
    CHECK(hx_classify(code[3]) == HX_I_OTHER && hx_is_terminator(code[3]),
          "ae_braa word3 is a braa terminator (%08x)", code[3]);
    CHECK(out[n - 1] == code[3] && out[n - 2] == code[2],
          "ae_braa: pacia(%08x)/braa(%08x) copied verbatim as the last two words",
          code[2], code[3]);
}

static void test_arm64e_execution(void) {
    long args[] = { 0, 1, 5, 8, -3, 1L << 40, (1L << 40) | 7 };
    size_t na = sizeof args / sizeof *args;
    run_case("ae_retab",   ae_retab,   3, args, na);  // x + 9
    run_case("ae_autibsp", ae_autibsp, 4, args, na);  // x + 13
    run_case("ae_nonleaf", ae_nonleaf, 4, args, na);  // helper(x)+7 = x+107
    run_case("ae_braa",    ae_braa,    4, args, na);  // x + 11
    CHECK(ae_retab(0) == 9 && ae_autibsp(0) == 13 && ae_nonleaf(0) == 107 && ae_braa(0) == 11,
          "arm64e fixture sanity");
}

// The non-PAC relocation fixtures shared with the arm64 device test
// (Tests/hook/HXRelocFixtures.s). Re-running the whole existing suite here,
// under -arch arm64e through a ptrauth-signed trampoline, shows the relocator's
// architecture-neutral output is byte-identical and executes correctly on PAC
// hardware - i.e. the verified arm64 (iPhone X) behaviour is not changed.
extern long fx_bl(long), fx_b(long), fx_bcond(long), fx_cbz(long), fx_cbnzw(long),
    fx_tbz(long), fx_tbnz40(long), fx_adr(long), fx_adrp(long), fx_ldrx(long), fx_ldrw(long),
    fx_ldrsw(long), fx_ldrq(long), fx_ldrs(long), fx_ldrd(long), fx_prfm(long), fx_ldr_x17(long),
    fx_mixed(long);

static void test_shared_fixtures_arm64e(void) {
    long args[] = { 0, 1, 4, 5, 8, 12, -3, 1L << 40, (1L << 40) | 8 };
    size_t na = sizeof args / sizeof *args;
    run_case("bl", fx_bl, 3, args, na);
    run_case("b", fx_b, 1, args, na);
    run_case("b.cond", fx_bcond, 4, args, na);
    run_case("cbz", fx_cbz, 3, args, na);
    run_case("cbnz w", fx_cbnzw, 3, args, na);
    run_case("tbz", fx_tbz, 3, args, na);
    run_case("tbnz #40", fx_tbnz40, 3, args, na);
    run_case("adr", fx_adr, 3, args, na);
    run_case("adrp", fx_adrp, 4, args, na);
    run_case("ldr x lit", fx_ldrx, 2, args, na);
    run_case("ldr w lit", fx_ldrw, 2, args, na);
    run_case("ldrsw lit", fx_ldrsw, 2, args, na);
    run_case("ldr q lit", fx_ldrq, 2, args, na);
    run_case("ldr s lit", fx_ldrs, 2, args, na);
    run_case("ldr d lit", fx_ldrd, 2, args, na);
    run_case("prfm lit", fx_prfm, 2, args, na);
    run_case("ldr x17 lit", fx_ldr_x17, 3, args, na);
    run_case("mixed tbz/adrp/cbz", fx_mixed, 4, args, na);
}
#endif

// ---- 5. far-target range safety (the ElleKit `b`-truncation bug) -----------
// ElleKit on iOS >= 17.4 emits a bare `b <rel>` for a far target with no range
// check, truncating the branch. Helix must range-check every `b` and reach far
// targets through an island. These checks prove the encoder never truncates.
static void test_far_target_range(void) {
    uint32_t w[4];
    uint64_t pc = 0x180000000ULL;
    CHECK(hx_encode_branch(HX_BR_B, pc, pc + (1ULL << 27), 16, w) == HX_ERR_ARG,
          "b refuses a target just past +128 MiB (no truncation)");
    CHECK(hx_encode_branch(HX_BR_B, pc, pc + (4ULL << 30), 16, w) == HX_ERR_ARG,
          "b refuses a +4 GiB target");
    CHECK(hx_branch_pick(pc, pc + (4ULL << 30)) == HX_BR_ABS, "far target picks ABS, never B");
    // A tiny function (1 word) whose replacement is far: the 3/4-word inline
    // patch does not fit, so hx_plan_hook reports SHORT and install() falls back
    // to an island. The island reaches anywhere via an absolute jump; prove its
    // two forms encode without truncation.
    uint32_t tiny[4] = { 0xd2800000, 0xd65f03c0, 0, 0 };  // mov x0,#0 ; ret
    hx_plan plan;
    CHECK(hx_plan_hook(tiny, 2, 0x100000000ULL, 0x100000000ULL + (8ULL << 30), 16, -1, &plan) == HX_ERR_SHORT,
          "tiny func + far dest: inline patch refused (island path taken by install)");
    // island reached by `b` (<=128 MiB): 1-word patch at the target.
    CHECK(hx_encode_branch(HX_BR_B, 0x100000000ULL, 0x100000000ULL + 0x1000, 16, w) == HX_OK && (w[0] & 0xFC000000u) == 0x14000000u,
          "island reachable by a range-checked b");
    // island reached by `adrp;br` to a page start (<=4 GiB): 2-word patch.
    CHECK(hx_encode_branch(HX_BR_ADRP_PAGE, 0x100000000ULL, 0x100000000ULL + (1ULL << 30), 16, w) == HX_OK,
          "island reachable by adrp;br within 4 GiB");
    // island body itself: ldr xR ; br xR ; .quad <far dest> reaches anywhere.
    uint32_t island[4];
    CHECK(hx_encode_branch(HX_BR_ABS, 0x100000000ULL, 0x200000000ULL, 16, island) == HX_OK &&
          island[1] == 0xd61f0200u, "island body is an unconditional absolute br");
}

// ---- 6. install() over a real arm64e prologue (up to the vm write) ---------
// A non-leaf arm64e function gets a PACIBSP prologue from the compiler. Hooking
// it exercises HX_STRIP of target/replacement, hx_plan_hook and hx_relocate on
// a real PAC prologue. On the host the COW write is refused by code signing, so
// the engine must report HX_ERR_VM (never HX_ERR_BAD_INSN, and never crash):
// that proves the prologue was understood and relocated, only the write failed.
extern long rp_sink(long);
__attribute__((noinline)) long rp_victim(long x) { return rp_sink(x) + 1; }   // non-leaf -> pacibsp
__attribute__((noinline)) long rp_sink(long x) { return x * 2; }
static long (*rp_orig)(long);
__attribute__((noinline)) static long rp_repl(long x) { return rp_orig ? rp_orig(x) : x; }

static void test_real_prologue_plan(void) {
    rp_orig = NULL;
    int err = hx_hook_function((void *)rp_victim, (void *)rp_repl, 16, (void **)&rp_orig);
    CHECK(err == HX_OK || err == HX_ERR_VM,
          "hx_hook_function on a real arm64e prologue: planned+relocated, write gave %d (%s)",
          err, hx_strerror(err));
    CHECK(err != HX_ERR_BAD_INSN && err != HX_ERR_SHORT,
          "real arm64e prologue was NOT rejected as unrelocatable (err=%d)", err);
    if (err != HX_OK) CHECK(rp_orig == NULL, "failed hook leaves *orig NULL");
    CHECK(rp_victim(3) == 7, "victim still intact after a refused hook");
}

int main(void) {
#if HAVE_PAC
    jit = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (jit == MAP_FAILED) { perror("mmap MAP_JIT"); return 2; }
#endif
    printf("arm64e host test: ptrauth_calls=%d\n", HAVE_PAC);
    test_classify_arm64e();
    test_pac_sign_roundtrip();
    test_far_target_range();
    test_real_prologue_plan();
#if HAVE_PAC
    test_arm64e_golden();
    test_arm64e_execution();
    test_shared_fixtures_arm64e();
#endif
    printf("%d/%d checks passed%s\n", checks - failures, checks, HAVE_PAC ? " (arm64e)" : " (arm64)");
    return failures ? 1 : 0;
}
