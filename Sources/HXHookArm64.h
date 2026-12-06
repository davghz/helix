// HXHookArm64.h - pure ARM64 branch encoder, prologue relocator and hook planner.
//
// Nothing in here touches memory protections or the Mach API, so the same
// file builds and is unit-tested on a macOS arm64 host (Tests/hook/).
//
// Trampoline code produced here is position independent: every relocated
// PC-relative instruction is rewritten to an absolute form using an inline
// literal, so the bytes can be copied to any address.
#ifndef HX_HOOK_ARM64_H
#define HX_HOOK_ARM64_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HX_HIDDEN
#define HX_HIDDEN __attribute__((visibility("hidden")))
#endif

// Error codes deliberately share values with libhooker's enum LIBHOOKER_ERR.
enum {
    HX_OK = 0,
    HX_ERR_SHORT = 2,     // function too short for any patch that reaches the target
    HX_ERR_BAD_INSN = 3,  // unrelocatable instruction / branch into the patched range
    HX_ERR_VM = 4,        // protection change, allocation or write failed
    HX_ERR_ARG = 5,       // NULL / misaligned argument
};

typedef enum {
    HX_BR_B = 0,     // b <dest>                                   1 word, +-128 MiB
    HX_BR_ADRP = 1,  // adrp xR, dest@page ; add xR, xR, lo12 ; br xR   3 words, +-4 GiB
    HX_BR_ABS = 2,   // ldr xR, #8 ; br xR ; .quad dest                 4 words, anywhere
    HX_BR_ADRP_PAGE = 3, // adrp xR, dest ; br xR  (dest 4 KiB aligned) 2 words, +-4 GiB;
                         // used only to reach an island at the start of a page
} hx_branch_kind;

#define HX_PATCH_MAX_WORDS 4
// Worst case relocation is 6 words per instruction plus a 4-word tail jump.
#define HX_TRAMP_MAX_WORDS (HX_PATCH_MAX_WORDS * 6 + 4)
#define HX_ENTRY_NONE 0xFFFF

#define HX_INSN_NOP 0xD503201Fu

// ---- branch encoder -------------------------------------------------------
HX_HIDDEN unsigned hx_branch_words(hx_branch_kind kind);
// 1 if `kind` can reach dest from an instruction at pc.
HX_HIDDEN int hx_branch_reaches(hx_branch_kind kind, uint64_t pc, uint64_t dest);
// Writes hx_branch_words(kind) words. reg is the scratch register for ADRP/ABS
// (normally 16). Returns HX_OK or HX_ERR_ARG when out of range / bad reg.
HX_HIDDEN int hx_encode_branch(hx_branch_kind kind, uint64_t pc, uint64_t dest,
                               unsigned reg, uint32_t *out);
// Smallest kind that reaches dest from pc.
HX_HIDDEN hx_branch_kind hx_branch_pick(uint64_t pc, uint64_t dest);

// ---- instruction classification -------------------------------------------
typedef enum {
    HX_I_OTHER = 0,   // not PC-relative; copied verbatim
    HX_I_B, HX_I_BL, HX_I_BCOND, HX_I_CB, HX_I_TB,
    HX_I_ADR, HX_I_ADRP,
    HX_I_LDR_LIT,     // LDR Wt/Xt, LDRSW, PRFM, LDR St/Dt/Qt (literal)
    HX_I_UNKNOWN_PCREL, // PC-relative form we refuse (BC.cond, reserved literal)
} hx_insn_class;

HX_HIDDEN hx_insn_class hx_classify(uint32_t insn);
// For branches / ADR / ADRP / literal loads: the absolute address the
// instruction refers to when executed at pc. Returns 0 if not applicable.
HX_HIDDEN int hx_insn_target(uint32_t insn, uint64_t pc, uint64_t *target);
// Bytes read by a literal load (4, 8, 16) or 0 for PRFM / non-literal.
HX_HIDDEN unsigned hx_literal_size(uint32_t insn);
// Unconditional control transfer with no fall-through (B, BR, RET, BRAA.., ERET).
HX_HIDDEN int hx_is_terminator(uint32_t insn);

// ---- relocator -------------------------------------------------------------
// Relocates the n instructions at window[0..n) (originally at pc) into out.
// window[0..nwin) are the original bytes starting at pc; nwin >= n. A literal
// load whose data lies in [pc, pc+4n) is embedded from the window (those
// bytes are about to be overwritten). Relocation stops after a terminator;
// any words after it must be literal data (the planner checks this).
// Appends the tail jump back to pc+4n unless the last relocated instruction
// was a terminator. entry[i] = word offset of instruction i in out, or
// HX_ENTRY_NONE. scratch is 16 or 17.
HX_HIDDEN int hx_relocate(const uint32_t *window, size_t nwin, size_t n, uint64_t pc,
                          unsigned scratch, uint32_t *out, size_t cap, size_t *outCount,
                          uint16_t *entry);

// ---- planner ---------------------------------------------------------------
typedef struct {
    hx_branch_kind kind;
    unsigned patchWords;                    // instructions overwritten at pc
    uint32_t patch[HX_PATCH_MAX_WORDS];     // bytes to write at pc
    unsigned scratch;                       // register used by the trampoline
    size_t trampWords;
    uint32_t tramp[HX_TRAMP_MAX_WORDS];     // position-independent original stub
    uint16_t entry[HX_PATCH_MAX_WORDS];     // trampoline word offset per patched insn
} hx_plan;

// window = readable original words at pc (nwin of them; the planner scans
// beyond the patch for branches back into it). jumpReg = register used by the
// ADRP/ABS patch (16 unless the caller asks otherwise). If forceKind >= 0 only
// that kind is considered. Returns HX_OK or the most specific failure.
HX_HIDDEN int hx_plan_hook(const uint32_t *window, size_t nwin, uint64_t pc, uint64_t dest,
                           unsigned jumpReg, int forceKind, hx_plan *plan);
// Feasibility of overwriting the first `words` instructions (exposed for tests).
HX_HIDDEN int hx_patch_feasible(const uint32_t *window, size_t nwin, uint64_t pc, unsigned words);
// Scratch register for a relocation of n words: 17, else 16, else -1.
HX_HIDDEN int hx_pick_scratch(const uint32_t *window, size_t n, unsigned avoid);

#ifdef __cplusplus
}
#endif

#endif
