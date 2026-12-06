// Host unit tests for Sources/HXHookArm64.c (macOS arm64).
//
//   clang -arch arm64 -O1 -ISources Tests/hook/HXRelocTests.c \
//         Tests/hook/HXRelocFixtures.s Sources/HXHookArm64.c -o hxreloc && ./hxreloc
//
// Two kinds of checks: golden encodings (expected words taken from llvm-mc),
// and execution: each fixture's prologue is relocated into a MAP_JIT page far
// from the fixture, called, and compared with the fixture itself.
#include "HXHookArm64.h"

#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

static int failures, checks;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void expect_words(const char *what, const uint32_t *got, size_t ngot,
                         const uint32_t *want, size_t nwant) {
    int same = ngot == nwant && !memcmp(got, want, nwant * 4);
    CHECK(same, "%s: words differ", what);
    if (!same) {
        printf("   got :");
        for (size_t i = 0; i < ngot; i++) printf(" %08x", got[i]);
        printf("\n   want:");
        for (size_t i = 0; i < nwant; i++) printf(" %08x", want[i]);
        printf("\n");
    }
}

typedef long (*fn1)(long);
extern long fx_helper(long), fx_bl(long), fx_b(long), fx_bcond(long), fx_cbz(long), fx_cbnzw(long),
    fx_tbz(long), fx_tbnz40(long), fx_adr(long), fx_adrp(long), fx_ldrx(long), fx_ldrw(long),
    fx_ldrsw(long), fx_ldrq(long), fx_ldrs(long), fx_ldrd(long), fx_prfm(long), fx_ldr_x17(long),
    fx_inregion(long), fx_loop(long), fx_inbound(long), fx_ret_early(long), fx_mixed(long);

static uint8_t *jit;

static fn1 install_tramp(const uint32_t *words, size_t n) {
    pthread_jit_write_protect_np(0);
    memcpy(jit, words, n * 4);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(jit, n * 4);
    return (fn1)(void *)jit;
}

// Relocate the first n instructions of fn, run the trampoline, compare.
static void run_case(const char *name, fn1 fn, size_t n, const long *args, size_t nargs) {
    const uint32_t *code = (const uint32_t *)(void *)fn;
    uint32_t out[HX_TRAMP_MAX_WORDS];
    size_t count = 0;
    uint16_t entry[HX_PATCH_MAX_WORDS];
    int scratch = hx_pick_scratch(code, n, 32);
    int err = hx_relocate(code, 16, n, (uint64_t)code, (unsigned)scratch, out, HX_TRAMP_MAX_WORDS, &count, entry);
    CHECK(err == HX_OK, "%s: relocate failed %d", name, err);
    if (err) return;
    fn1 tramp = install_tramp(out, count);
    for (size_t i = 0; i < nargs; i++) {
        long want = fn(args[i]), got = tramp(args[i]);
        CHECK(want == got, "%s(%#lx): original %#lx, relocated %#lx", name, args[i], want, got);
    }
}

static void test_encoder(void) {
    uint32_t w[4];
    // b
    CHECK(hx_encode_branch(HX_BR_B, 0x1000, 0x100c, 16, w) == HX_OK && w[0] == 0x14000003, "b +12");
    CHECK(hx_encode_branch(HX_BR_B, 0x1000, 0xffc, 16, w) == HX_OK && w[0] == 0x17ffffff, "b -4");
    uint64_t pc = 0x180000000ULL;
    CHECK(hx_branch_reaches(HX_BR_B, pc, pc + (1ULL << 27) - 4), "b max forward");
    CHECK(!hx_branch_reaches(HX_BR_B, pc, pc + (1ULL << 27)), "b +128MiB out of range");
    CHECK(hx_branch_reaches(HX_BR_B, pc, pc - (1ULL << 27)), "b max backward");
    CHECK(!hx_branch_reaches(HX_BR_B, pc, pc - (1ULL << 27) - 4), "b -128MiB-4 out of range");
    CHECK(hx_encode_branch(HX_BR_B, pc, pc + (1ULL << 27), 16, w) == HX_ERR_ARG, "b refuses out of range");
    CHECK(hx_encode_branch(HX_BR_B, pc, pc - (1ULL << 27), 16, w) == HX_OK && w[0] == 0x16000000, "b -128MiB");
    CHECK(!hx_branch_reaches(HX_BR_B, 0x1000, 0x1002), "misaligned dest");
    // adrp + add + br x16; golden from llvm-mc at pc 0
    uint32_t adrp[3] = { 0xb0091a30, 0x9119e210, 0xd61f0200 };
    CHECK(hx_encode_branch(HX_BR_ADRP, 0, 0x12345678, 16, w) == HX_OK, "adrp encode");
    expect_words("adrp+add+br", w, 3, adrp, 3);
    // adrp round trip, negative and edge page deltas
    uint64_t dests[] = { pc + 0xFFFFF000ULL + 0xABC, pc - 0x100000000ULL, pc + 0x1234, pc - 4 };
    for (size_t i = 0; i < 4; i++) {
        uint64_t t = 0;
        int ok = hx_encode_branch(HX_BR_ADRP, pc, dests[i], 17, w) == HX_OK;
        CHECK(ok && hx_insn_target(w[0], pc, &t) && t + (dests[i] & 0xFFF) == dests[i] &&
              ((w[1] >> 10) & 0xFFF) == (dests[i] & 0xFFF) && w[2] == 0xd61f0220,
              "adrp round trip %#llx", (unsigned long long)dests[i]);
    }
    CHECK(!hx_branch_reaches(HX_BR_ADRP, pc, pc + 0x100000000ULL), "adrp +4GiB out of range");
    CHECK(hx_branch_reaches(HX_BR_ADRP, pc, pc - 0x100000000ULL), "adrp -4GiB in range");
    CHECK(hx_branch_pick(pc, pc + 0x200000000ULL) == HX_BR_ABS, "far picks abs");
    CHECK(hx_branch_pick(pc, pc + 0x10000000ULL) == HX_BR_ADRP, "256MiB picks adrp");
    CHECK(hx_branch_pick(pc, pc + 0x100) == HX_BR_B, "near picks b");
    // ldr x16, #8 ; br x16 ; .quad
    uint32_t abs[4] = { 0x58000050, 0xd61f0200, 0x89abcdef, 0x01234567 };
    CHECK(hx_encode_branch(HX_BR_ABS, pc, 0x0123456789abcdefULL & ~3ULL, 16, w) == HX_OK, "abs encode");
    abs[2] = 0x89abcdec;
    expect_words("ldr+br+quad", w, 4, abs, 4);
    CHECK(hx_encode_branch(HX_BR_ABS, pc, 0x1000, 31, w) == HX_ERR_ARG, "abs refuses sp/xzr");
    // adrp xR, page ; br xR (island at a page start)
    CHECK(hx_encode_branch(HX_BR_ADRP_PAGE, 0, 0x12345000, 16, w) == HX_OK && w[0] == 0xb0091a30 &&
          w[1] == 0xd61f0200 && hx_branch_words(HX_BR_ADRP_PAGE) == 2, "adrp+br page golden");
    CHECK(hx_encode_branch(HX_BR_ADRP_PAGE, 0, 0x12345010, 16, w) == HX_ERR_ARG, "adrp+br needs a page start");
    // MGCopyAnswer on 19G82: mov x1,#0 ; b internal ; <next function>
    uint32_t thunk[6] = { 0xd2800001, 0x17fffea6, 0xd100c3ff, 0xa9014ff4, 0xa9027bfd, 0xd65f03c0 };
    uint64_t mg = 0x1913979a4ULL;
    hx_plan plan;
    CHECK(hx_plan_hook(thunk, 6, mg, 0x1002697ccULL, 16, -1, &plan) == HX_ERR_SHORT, "thunk: 3-word patch refused");
    CHECK(hx_plan_hook(thunk, 6, mg, mg & ~0xFFFULL, 16, HX_BR_ADRP_PAGE, &plan) == HX_OK && plan.patchWords == 2 &&
          plan.trampWords == 5 && plan.tramp[0] == 0xd2800001, "thunk: 2-word island patch, mov + abs jump");
    uint64_t t;
    CHECK(plan.tramp[1] == 0x58000051 && ((uint64_t)plan.tramp[4] << 32 | plan.tramp[3]) ==
          (hx_insn_target(0x17fffea6, mg + 4, &t), t), "thunk: tail call relocated to its absolute target");
}

static void test_classify(void) {
    struct { uint32_t w; hx_insn_class c; const char *name; } cases[] = {
        { 0x14000003, HX_I_B, "b" }, { 0x97ffffff, HX_I_BL, "bl -4" },
        { 0x54000040, HX_I_BCOND, "b.eq" }, { 0x54800001, HX_I_BCOND, "b.ne -1MiB" },
        { 0x54000050, HX_I_UNKNOWN_PCREL, "bc.eq" },
        { 0xb4000043, HX_I_CB, "cbz x3" }, { 0x35000045, HX_I_CB, "cbnz w5" },
        { 0x36180040, HX_I_TB, "tbz w0,#3" }, { 0xb7400047, HX_I_TB, "tbnz x7,#40" },
        { 0x70ffffe2, HX_I_ADR, "adr" }, { 0xb0091a30, HX_I_ADRP, "adrp" },
        { 0x18ffffe0, HX_I_LDR_LIT, "ldr w lit" }, { 0x58000051, HX_I_LDR_LIT, "ldr x lit" },
        { 0x98000800, HX_I_LDR_LIT, "ldrsw lit" }, { 0x9c000080, HX_I_LDR_LIT, "ldr q lit" },
        { 0xd8000200, HX_I_LDR_LIT, "prfm lit" }, { 0xdc000000, HX_I_UNKNOWN_PCREL, "V=1 opc=11 lit" },
        // Loads/stores that the old HelixHook.c PRFM mask over-matched.
        { 0xf81f0c20, HX_I_OTHER, "str x0,[x1,#-16]!" }, { 0xf9400020, HX_I_OTHER, "ldr x0,[x1]" },
        { 0xf8626820, HX_I_OTHER, "ldr x0,[x1,x2]" }, { 0xf85f8020, HX_I_OTHER, "ldur" },
        { 0xa8c17bfd, HX_I_OTHER, "ldp post" }, { 0xa9bf7bfd, HX_I_OTHER, "stp pre" },
        { 0xf9800220, HX_I_OTHER, "prfm [x17]" }, { 0xb9400063, HX_I_OTHER, "ldr w3,[x3]" },
        { 0x3dc00221, HX_I_OTHER, "ldr q1,[x17]" }, { 0xd65f0fff, HX_I_OTHER, "retab" },
        { 0xd503237f, HX_I_OTHER, "pacibsp" }, { 0x91000000, HX_I_OTHER, "add" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++)
        CHECK(hx_classify(cases[i].w) == cases[i].c, "classify %s (%08x) = %d", cases[i].name,
              cases[i].w, hx_classify(cases[i].w));
    uint64_t t;
    CHECK(hx_insn_target(0x36180040, 0x1000, &t) && t == 0x1008, "tbz +8");
    CHECK(hx_insn_target(0x360c0001, 0x10000, &t) && t == 0x10000 - 32768, "tbz imm14 min");
    CHECK(hx_insn_target(0xb7400047, 0x1000, &t) && t == 0x1008, "tbnz bit 40 decodes imm14 only");
    CHECK(hx_insn_target(0x70ffffe2, 0x1000, &t) && t == 0xfff, "adr -1 (immlo)");
    CHECK(hx_insn_target(0x707fffe2, 0x0, &t) && t == 1048575, "adr max");
    CHECK(hx_insn_target(0xb0091a30, 0x0fff, &t) && t == 0x12345000, "adrp page");
    CHECK(hx_insn_target(0x54800001, 0x200000, &t) && t == 0x100000, "b.ne -1MiB");
    CHECK(hx_insn_target(0x18ffffe0, 0x1000, &t) && t == 0xffc, "ldr lit -4");
    CHECK(hx_literal_size(0x18ffffe0) == 4 && hx_literal_size(0x58000051) == 8 &&
          hx_literal_size(0x98000800) == 4 && hx_literal_size(0x9c000080) == 16 &&
          hx_literal_size(0xd8000200) == 0 && hx_literal_size(0x1c000000) == 4 &&
          hx_literal_size(0x5c000000) == 8, "literal sizes");
    CHECK(hx_is_terminator(0xd65f03c0) && hx_is_terminator(0xd61f0220) && hx_is_terminator(0xd65f0fff) &&
          hx_is_terminator(0xd61f087f) && hx_is_terminator(0xd69f03e0) && hx_is_terminator(0x14000003),
          "terminators: ret br retab braaz eret b");
    CHECK(!hx_is_terminator(0xd63f0200) && !hx_is_terminator(0xd63f087f) && !hx_is_terminator(0x94000001) &&
          !hx_is_terminator(0x54000040), "non-terminators: blr blraaz bl b.cond");
}

static void test_golden_relocation(void) {
    uint32_t out[HX_TRAMP_MAX_WORDS];
    size_t n = 0;
    uint16_t entry[4];
    // cbz x3, +0x100 at 0x1000 -> cbz x3,#8 ; b #20 ; ldr x17,#8 ; br x17 ; .quad 0x1100 ; tail
    uint32_t cbz[1] = { 0xb4000803 };
    CHECK(hx_relocate(cbz, 1, 1, 0x1000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK, "cbz reloc");
    uint32_t wantCbz[] = { 0xb4000043, 0x14000005, 0x58000051, 0xd61f0220, 0x1100, 0,
                           0x58000051, 0xd61f0220, 0x1004, 0 };
    expect_words("cbz golden", out, n, wantCbz, 10);
    // tbnz x7, #40, +0x20 keeps b5/b40/Rt
    uint32_t tb[1] = { 0xb7400107 };
    CHECK(hx_relocate(tb, 1, 1, 0x2000, 16, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK, "tbnz reloc");
    CHECK(out[0] == 0xb7400047 && out[1] == 0x14000005 && out[2] == 0x58000050 && out[4] == 0x2020,
          "tbnz golden %08x", out[0]);
    // b.ne -> b.ne #8
    uint32_t bc[1] = { 0x54000101 };
    CHECK(hx_relocate(bc, 1, 1, 0x3000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK &&
          out[0] == 0x54000041 && out[4] == 0x3020, "b.ne golden");
    // bl -> ldr x17,#12 ; blr x17 ; b #12 ; .quad
    uint32_t bl[1] = { 0x94000010 };
    CHECK(hx_relocate(bl, 1, 1, 0x4000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK, "bl reloc");
    uint32_t wantBl[] = { 0x58000071, 0xd63f0220, 0x14000003, 0x4040, 0, 0x58000051, 0xd61f0220, 0x4004, 0 };
    expect_words("bl golden", out, n, wantBl, 9);
    // adrp x16 -> ldr x16,#8 ; b #12 ; .quad page
    uint32_t ap[1] = { 0xb0091a30 };
    CHECK(hx_relocate(ap, 1, 1, 0x5000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK &&
          out[0] == 0x58000050 && out[1] == 0x14000003 && out[2] == 0x1234a000 && out[3] == 0, "adrp golden");
    // ldr q1 literal -> ldr x17,=addr ; ldr q1,[x17]
    uint32_t lq[1] = { 0x9c000081 };
    CHECK(hx_relocate(lq, 1, 1, 0x6000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK &&
          out[0] == 0x58000051 && out[2] == 0x6010 && out[4] == 0x3dc00221, "ldr q golden");
    // ldrsw x3 literal uses x3 as the address register
    uint32_t ls[1] = { 0x98000083 };
    CHECK(hx_relocate(ls, 1, 1, 0x7000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK &&
          out[0] == 0x58000043 && out[4] == 0xb9800063, "ldrsw golden");
    // prfm literal -> prfm [x17]
    uint32_t pf[1] = { 0xd8000200 };
    CHECK(hx_relocate(pf, 1, 1, 0x8000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK &&
          out[4] == 0xf9800220, "prfm golden");
    // adr xzr -> nop
    uint32_t az[1] = { 0x1000001f };
    CHECK(hx_relocate(az, 1, 1, 0x9000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK && out[0] == HX_INSN_NOP,
          "adr xzr");
    // entry offsets: stp ; bl ; mov
    uint32_t mix[3] = { 0xa9bf7bfd, 0x94000010, 0x910003fd };
    CHECK(hx_relocate(mix, 3, 3, 0xa000, 17, out, HX_TRAMP_MAX_WORDS, &n, entry) == HX_OK &&
          entry[0] == 0 && entry[1] == 1 && entry[2] == 6 && n == 11, "entry map %u %u %u n=%zu",
          entry[0], entry[1], entry[2], n);
}

static void test_negative(void) {
    uint32_t out[HX_TRAMP_MAX_WORDS];
    size_t n = 0;
    const uint32_t *loop = (const uint32_t *)(void *)fx_loop;
    CHECK(hx_relocate(loop, 3, 2, (uint64_t)loop, 17, out, HX_TRAMP_MAX_WORDS, &n, NULL) == HX_ERR_BAD_INSN,
          "branch back into the prologue is refused");
    uint32_t self[2] = { 0x14000000, 0xd503201f };  // b . (to the patch start)
    CHECK(hx_relocate(self, 2, 1, 0x1000, 17, out, HX_TRAMP_MAX_WORDS, &n, NULL) == HX_ERR_BAD_INSN, "b .");
    uint32_t bcc[1] = { 0x54000050 };
    CHECK(hx_relocate(bcc, 1, 1, 0x1000, 17, out, HX_TRAMP_MAX_WORDS, &n, NULL) == HX_ERR_BAD_INSN, "bc.cond");
    uint32_t badlit[1] = { 0xdc000000 };
    CHECK(hx_relocate(badlit, 1, 1, 0x1000, 17, out, HX_TRAMP_MAX_WORDS, &n, NULL) == HX_ERR_BAD_INSN,
          "reserved literal");
    uint32_t adrIn[3] = { 0x10000041, 0xd503201f, 0xd503201f };  // adr x1, .+8 (inside)
    CHECK(hx_relocate(adrIn, 3, 3, 0x1000, 17, out, HX_TRAMP_MAX_WORDS, &n, NULL) == HX_ERR_BAD_INSN,
          "adr into the patch");
    CHECK(hx_relocate(adrIn, 3, 3, 0x1000, 15, out, HX_TRAMP_MAX_WORDS, &n, NULL) == HX_ERR_ARG, "scratch x15");
    uint32_t blOnly[1] = { 0x94000010 };
    CHECK(hx_relocate(blOnly, 1, 1, 0x1000, 17, out, 3, &n, NULL) == HX_ERR_ARG, "output overflow");

    const uint32_t *in = (const uint32_t *)(void *)fx_inbound;
    CHECK(hx_patch_feasible(in, 6, (uint64_t)in, 1) == HX_OK, "inbound: 1 word ok");
    CHECK(hx_patch_feasible(in, 6, (uint64_t)in, 3) == HX_ERR_SHORT, "inbound: 3 words refused");
    hx_plan plan;
    CHECK(hx_plan_hook(in, 6, (uint64_t)in, (uint64_t)in + (8ULL << 30), 16, HX_BR_ABS, &plan) == HX_ERR_BAD_INSN,
          "inbound: 4 words (branch inside) refused");
    const uint32_t *re = (const uint32_t *)(void *)fx_ret_early;
    CHECK(hx_patch_feasible(re, 4, (uint64_t)re, 4) == HX_ERR_SHORT, "ret then next function: refused");
    CHECK(hx_patch_feasible(re, 4, (uint64_t)re, 1) == HX_OK, "ret alone: 1 word ok");
    CHECK(hx_patch_feasible(re, 2, (uint64_t)re, 3) == HX_ERR_SHORT, "window shorter than patch");
    uint32_t both[2] = { 0xaa1103f0, 0xd503201f };  // mov x16, x17
    CHECK(hx_pick_scratch(both, 1, 32) == -1, "x16+x17 both used");
    CHECK(hx_pick_scratch((const uint32_t *)(void *)fx_ldr_x17, 2, 32) == 16, "x17 used -> x16");
}

static void test_execution(void) {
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
    CHECK(fx_ldrsw(0) == (long)(int32_t)0x89abcdef && fx_ldrw(0) == 0x89abcdef, "fixture sanity");

    // Literal inside the overwritten words is embedded (the earlier-hook pattern).
    const uint32_t *ir = (const uint32_t *)(void *)fx_inregion;
    hx_plan plan;
    int err = hx_plan_hook(ir, 4, (uint64_t)ir, (uint64_t)ir + (8ULL << 30), 16, -1, &plan);
    CHECK(err == HX_OK && plan.patchWords == 4, "in-region literal plan %d", err);
    if (!err) CHECK(install_tramp(plan.tramp, plan.trampWords)(0) == 0x5555666677778888, "in-region literal value");

    // Chained hook: the target already holds `ldr x16,#8; br x16; .quad fx_helper`.
    uint32_t first[4];
    uint64_t helper = (uint64_t)(void *)fx_helper;
    uint64_t at = (uint64_t)(jit + 8192);
    hx_encode_branch(HX_BR_ABS, at, helper, 16, first);
    err = hx_plan_hook(first, 4, at, at + (8ULL << 30), 16, -1, &plan);
    CHECK(err == HX_OK && plan.scratch == 17, "chained plan %d", err);
    if (!err) CHECK(install_tramp(plan.tramp, plan.trampWords)(1) == 101, "chained orig reaches first replacement");
    // Chained over a 1-word `b`: relocates to an absolute jump.
    uint64_t near = helper + 0x1000;
    uint32_t bw[4] = { 0, 0xd503201f, 0xd503201f, 0xd65f03c0 };
    hx_encode_branch(HX_BR_B, near, helper, 16, bw);
    err = hx_plan_hook(bw, 4, near, near + 0x100, 16, -1, &plan);
    CHECK(err == HX_OK && plan.patchWords == 1, "rehook over b");
    if (!err) CHECK(install_tramp(plan.tramp, plan.trampWords)(2) == 102, "rehook over b reaches helper");
    // A 4-word patch over an earlier 1-word hook would clobber code its trampoline returns to.
    CHECK(hx_plan_hook(bw, 4, near, near + (8ULL << 30), 16, -1, &plan) == HX_ERR_SHORT, "abs over b refused");
}

int main(void) {
    jit = mmap(NULL, 1 << 16, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
    if (jit == MAP_FAILED) { perror("mmap MAP_JIT"); return 2; }
    test_encoder();
    test_classify();
    test_golden_relocation();
    test_negative();
    test_execution();
    printf("%d/%d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
