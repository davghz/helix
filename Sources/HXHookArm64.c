// HXHookArm64.c - pure ARM64 branch encoder, prologue relocator and planner.
// See HXHookArm64.h. No system calls; unit-tested on the host.
#include "HXHookArm64.h"

#include <string.h>

#define LDR_X_LIT(rt, words) (0x58000000u | ((uint32_t)(words) << 5) | (rt))  // ldr xT, #(4*words)
#define BR_X(rn)  (0xD61F0000u | ((uint32_t)(rn) << 5))
#define BLR_X(rn) (0xD63F0000u | ((uint32_t)(rn) << 5))
#define B_WORDS(words) (0x14000000u | ((uint32_t)(words) & 0x03FFFFFFu))       // b #(4*words)

static int64_t sext(uint64_t value, unsigned bits) {
    uint64_t sign = 1ULL << (bits - 1);
    value &= (sign << 1) - 1;
    return (int64_t)((value ^ sign) - sign);
}

#pragma mark - branch encoder

unsigned hx_branch_words(hx_branch_kind kind) {
    switch (kind) {
        case HX_BR_B: return 1;
        case HX_BR_ADRP: return 3;
        case HX_BR_ADRP_PAGE: return 2;
        default: return 4;
    }
}

int hx_branch_reaches(hx_branch_kind kind, uint64_t pc, uint64_t dest) {
    if ((pc | dest) & 3) return 0;
    int64_t delta = (int64_t)(dest - pc);
    switch (kind) {
        case HX_BR_B:
            return delta >= -(1LL << 27) && delta < (1LL << 27);
        case HX_BR_ADRP_PAGE:
            if (dest & 0xFFF) return 0;
            // fall through
        case HX_BR_ADRP: {
            int64_t pages = (int64_t)(dest >> 12) - (int64_t)(pc >> 12);
            return pages >= -(1LL << 20) && pages < (1LL << 20);
        }
        default:
            return 1;
    }
}

hx_branch_kind hx_branch_pick(uint64_t pc, uint64_t dest) {
    if (hx_branch_reaches(HX_BR_B, pc, dest)) return HX_BR_B;
    if (hx_branch_reaches(HX_BR_ADRP, pc, dest)) return HX_BR_ADRP;
    return HX_BR_ABS;
}

int hx_encode_branch(hx_branch_kind kind, uint64_t pc, uint64_t dest, unsigned reg, uint32_t *out) {
    if (!out || reg > 30 || !hx_branch_reaches(kind, pc, dest)) return HX_ERR_ARG;
    switch (kind) {
        case HX_BR_B:
            out[0] = B_WORDS((int64_t)(dest - pc) >> 2);
            return HX_OK;
        case HX_BR_ADRP:
        case HX_BR_ADRP_PAGE: {
            int64_t pages = (int64_t)(dest >> 12) - (int64_t)(pc >> 12);
            uint32_t imm = (uint32_t)pages & 0x1FFFFF;
            out[0] = 0x90000000u | ((imm & 3) << 29) | ((imm >> 2) << 5) | reg;  // adrp
            if (kind == HX_BR_ADRP_PAGE) {
                out[1] = BR_X(reg);
                return HX_OK;
            }
            out[1] = 0x91000000u | ((uint32_t)(dest & 0xFFF) << 10) | (reg << 5) | reg;  // add
            out[2] = BR_X(reg);
            return HX_OK;
        }
        default:
            out[0] = LDR_X_LIT(reg, 2);
            out[1] = BR_X(reg);
            out[2] = (uint32_t)dest;
            out[3] = (uint32_t)(dest >> 32);
            return HX_OK;
    }
}

#pragma mark - classification

hx_insn_class hx_classify(uint32_t w) {
    if ((w & 0x7C000000u) == 0x14000000u) return (w & 0x80000000u) ? HX_I_BL : HX_I_B;
    if ((w & 0xFF000010u) == 0x54000000u) return HX_I_BCOND;
    if ((w & 0xFF000010u) == 0x54000010u) return HX_I_UNKNOWN_PCREL;  // BC.cond (FEAT_HBC)
    if ((w & 0x7E000000u) == 0x34000000u) return HX_I_CB;
    if ((w & 0x7E000000u) == 0x36000000u) return HX_I_TB;
    if ((w & 0x9F000000u) == 0x10000000u) return HX_I_ADR;
    if ((w & 0x9F000000u) == 0x90000000u) return HX_I_ADRP;
    // Load register (literal): opc:2 011 V 00 imm19 Rt. Exact class mask; this
    // does not match LDR/STR (immediate/register) which have bit 29 or bit 24 set.
    if ((w & 0x3B000000u) == 0x18000000u) {
        if ((w & 0xC4000000u) == 0xC4000000u) return HX_I_UNKNOWN_PCREL;  // V=1, opc=11: unallocated
        return HX_I_LDR_LIT;
    }
    return HX_I_OTHER;
}

int hx_insn_target(uint32_t w, uint64_t pc, uint64_t *target) {
    int64_t off;
    switch (hx_classify(w)) {
        case HX_I_B: case HX_I_BL:
            off = sext(w, 26) * 4; break;
        case HX_I_BCOND: case HX_I_CB: case HX_I_LDR_LIT:
            off = sext(w >> 5, 19) * 4; break;
        case HX_I_TB:
            off = sext(w >> 5, 14) * 4; break;
        case HX_I_ADR:
            off = sext((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3), 21); break;
        case HX_I_ADRP:
            *target = (pc & ~0xFFFULL) +
                      (uint64_t)(sext((((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3), 21) * 4096);
            return 1;
        default:
            return 0;
    }
    *target = pc + (uint64_t)off;
    return 1;
}

unsigned hx_literal_size(uint32_t w) {
    if (hx_classify(w) != HX_I_LDR_LIT) return 0;
    unsigned opc = w >> 30, simd = (w >> 26) & 1;
    if (!simd) return opc == 0 ? 4 : opc == 1 ? 8 : opc == 2 ? 4 : 0;  // opc 3 = PRFM
    return opc == 0 ? 4 : opc == 1 ? 8 : 16;
}

int hx_is_terminator(uint32_t w) {
    if (hx_classify(w) == HX_I_B) return 1;
    // Unconditional branch (register): BR, RET, ERET, BRAA/BRAB, RETAA/RETAB.
    // The BLR family is the same class with bit 21 set.
    return (w & 0xFE000000u) == 0xD6000000u && !(w & (1u << 21));
}

static int is_branch_class(hx_insn_class c) {
    return c == HX_I_B || c == HX_I_BL || c == HX_I_BCOND || c == HX_I_CB || c == HX_I_TB;
}

#pragma mark - relocator

typedef struct {
    uint32_t *out;
    size_t cap, count;
    int overflow;
} emitter;

static void put(emitter *e, uint32_t w) {
    if (e->count < e->cap) e->out[e->count] = w;
    else e->overflow = 1;
    e->count++;
}

static void put_quad(emitter *e, uint64_t v) {
    put(e, (uint32_t)v);
    put(e, (uint32_t)(v >> 32));
}

static void put_abs_jump(emitter *e, unsigned reg, uint64_t dest) {
    put(e, LDR_X_LIT(reg, 2));
    put(e, BR_X(reg));
    put_quad(e, dest);
}

static int overlaps(uint64_t a, uint64_t alen, uint64_t b, uint64_t blen) {
    return a < b + blen && b < a + alen;
}

int hx_relocate(const uint32_t *window, size_t nwin, size_t n, uint64_t pc, unsigned scratch,
                uint32_t *out, size_t cap, size_t *outCount, uint16_t *entry) {
    if (!window || !n || n > nwin || (pc & 3) || (scratch != 16 && scratch != 17) ||
        n > HX_PATCH_MAX_WORDS)
        return HX_ERR_ARG;
    emitter e = { out, cap, 0, 0 };
    const uint64_t regionLen = 4 * (uint64_t)n;
    int ended = 0;
    for (size_t i = 0; i < n; i++) {
        if (entry) entry[i] = HX_ENTRY_NONE;
    }
    for (size_t i = 0; i < n && !ended; i++) {
        uint32_t w = window[i];
        uint64_t at = pc + 4 * i, target = 0;
        hx_insn_class cls = hx_classify(w);
        if (entry) entry[i] = (uint16_t)e.count;
        if (cls == HX_I_UNKNOWN_PCREL) return HX_ERR_BAD_INSN;
        hx_insn_target(w, at, &target);
        if (is_branch_class(cls) && overlaps(target, 1, pc, regionLen))
            return HX_ERR_BAD_INSN;  // branch into the bytes we are replacing
        switch (cls) {
            case HX_I_OTHER:
                put(&e, w);
                ended = hx_is_terminator(w);
                break;
            case HX_I_B:
                put_abs_jump(&e, scratch, target);
                ended = 1;
                break;
            case HX_I_BL:
                put(&e, LDR_X_LIT(scratch, 3));
                put(&e, BLR_X(scratch));
                put(&e, B_WORDS(3));  // the return lands here and skips the literal
                put_quad(&e, target);
                break;
            case HX_I_BCOND: case HX_I_CB: case HX_I_TB: {
                uint32_t keep = cls == HX_I_TB ? 0xFFF8001Fu : 0xFF00001Fu;
                put(&e, (w & keep) | (2u << 5));  // taken: +8 -> absolute jump
                put(&e, B_WORDS(5));             // not taken: skip the jump
                put_abs_jump(&e, scratch, target);
                break;
            }
            case HX_I_ADR: case HX_I_ADRP: {
                unsigned rd = w & 31;
                if (cls == HX_I_ADR && target != pc && overlaps(target, 1, pc, regionLen))
                    return HX_ERR_BAD_INSN;  // address of code we overwrite
                if (rd == 31) { put(&e, HX_INSN_NOP); break; }  // xzr destination
                put(&e, LDR_X_LIT(rd, 2));
                put(&e, B_WORDS(3));
                put_quad(&e, target);
                break;
            }
            case HX_I_LDR_LIT: {
                unsigned size = hx_literal_size(w);
                unsigned opc = w >> 30, simd = (w >> 26) & 1, rt = w & 31;
                if (overlaps(target, size ? size : 1, pc, regionLen)) {
                    if (!size) { put(&e, HX_INSN_NOP); break; }  // prefetch of patched bytes
                    if (target < pc || target + size > pc + 4 * (uint64_t)nwin) return HX_ERR_BAD_INSN;
                    // The data is about to be overwritten: embed the original value.
                    unsigned words = size / 4;
                    put(&e, (w & ~(0x7FFFFu << 5)) | (2u << 5));
                    put(&e, B_WORDS(1 + words));
                    const uint32_t *src = window + (target - pc) / 4;
                    for (unsigned k = 0; k < words; k++) put(&e, src[k]);
                    break;
                }
                unsigned base = (!simd && opc != 3 && rt != 31) ? rt : scratch;
                uint32_t load;
                if (!simd) {
                    static const uint32_t gpr[4] = { 0xB9400000u, 0xF9400000u, 0xB9800000u, 0xF9800000u };
                    load = gpr[opc];
                } else {
                    static const uint32_t fpr[3] = { 0xBD400000u, 0xFD400000u, 0x3DC00000u };
                    load = fpr[opc];
                }
                put(&e, LDR_X_LIT(base, 2));
                put(&e, B_WORDS(3));
                put_quad(&e, target);
                put(&e, load | (base << 5) | rt);
                break;
            }
            default:
                return HX_ERR_BAD_INSN;
        }
    }
    if (!ended) put_abs_jump(&e, scratch, pc + regionLen);
    if (e.overflow) return HX_ERR_ARG;
    if (outCount) *outCount = e.count;
    return HX_OK;
}

#pragma mark - planner

static size_t first_terminator(const uint32_t *window, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (hx_is_terminator(window[i])) return i;
    return n;
}

static int reg_fields_use(uint32_t w, unsigned reg) {
    return (w & 31) == reg || ((w >> 5) & 31) == reg || ((w >> 10) & 31) == reg ||
           ((w >> 16) & 31) == reg;
}

int hx_pick_scratch(const uint32_t *window, size_t n, unsigned avoid) {
    // Over-approximate: any register-sized field equal to 17 (or 16) counts as a use.
    int use16 = avoid == 16, use17 = avoid == 17;
    for (size_t i = 0; i < n; i++) {
        use16 |= reg_fields_use(window[i], 16);
        use17 |= reg_fields_use(window[i], 17);
    }
    return !use17 ? 17 : !use16 ? 16 : -1;
}

int hx_patch_feasible(const uint32_t *window, size_t nwin, uint64_t pc, unsigned words) {
    if (!window || !words || words > HX_PATCH_MAX_WORDS || (pc & 3)) return HX_ERR_ARG;
    if (nwin < words) return HX_ERR_SHORT;
    const uint64_t regionLen = 4ULL * words;
    size_t t = first_terminator(window, words);
    // Words after an early terminator belong to someone else (the next
    // function, or code an earlier hook's trampoline returns to) unless they
    // are literal data loaded by the patched code itself - the
    // `ldr xN, #8; br xN; .quad` form an earlier hook leaves behind.
    for (size_t k = t + 1; k < words; k++) {
        int covered = 0;
        for (size_t i = 0; i <= t && !covered; i++) {
            uint64_t a;
            unsigned size = hx_literal_size(window[i]);
            if (size && hx_insn_target(window[i], pc + 4 * i, &a) &&
                a <= pc + 4 * k && pc + 4 * k + 4 <= a + size)
                covered = 1;
        }
        if (!covered) return HX_ERR_SHORT;
    }
    // Code after the patch that branches (or points) into its interior would
    // land in the middle of the new branch sequence.
    for (size_t i = words; i < nwin; i++) {
        hx_insn_class cls = hx_classify(window[i]);
        uint64_t a;
        if (cls == HX_I_ADRP || !hx_insn_target(window[i], pc + 4 * i, &a)) continue;
        unsigned size = cls == HX_I_LDR_LIT ? (hx_literal_size(window[i]) ?: 1) : 1;
        if (overlaps(a, size, pc + 4, regionLen - 4)) return HX_ERR_SHORT;
    }
    return HX_OK;
}

int hx_plan_hook(const uint32_t *window, size_t nwin, uint64_t pc, uint64_t dest, unsigned jumpReg,
                 int forceKind, hx_plan *plan) {
    if (!window || !plan || (pc & 3) || (dest & 3) || jumpReg > 30) return HX_ERR_ARG;
    hx_branch_kind kind = forceKind >= 0 ? (hx_branch_kind)forceKind : hx_branch_pick(pc, dest);
    if (!hx_branch_reaches(kind, pc, dest)) return HX_ERR_ARG;
    unsigned words = hx_branch_words(kind);
    int err = hx_patch_feasible(window, nwin, pc, words);
    if (err) return err;
    size_t live = first_terminator(window, words);
    live = live < words ? live + 1 : words;
    int scratch = hx_pick_scratch(window, live, 32);
    if (scratch < 0) return HX_ERR_BAD_INSN;
    memset(plan, 0, sizeof *plan);
    plan->kind = kind;
    plan->patchWords = words;
    plan->scratch = (unsigned)scratch;
    err = hx_encode_branch(kind, pc, dest, jumpReg, plan->patch);
    if (err) return err;
    return hx_relocate(window, nwin, words, pc, (unsigned)scratch, plan->tramp, HX_TRAMP_MAX_WORDS,
                       &plan->trampWords, plan->entry);
}
