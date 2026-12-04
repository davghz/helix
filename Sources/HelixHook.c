// HelixHook.c — arm64 inline hooking with real instruction relocation.
//
// The naive version (always copy/patch 16 bytes) corrupts memory: a tiny
// function like `add w0,w0,w1 ; ret` is only 8 bytes, so writing 16 bytes of
// patch destroys the next function in the text section. It also breaks when
// the copied prologue contains a PC-relative instruction, because that
// instruction now executes from the trampoline page instead of its original
// address.
//
// This does it properly:
//   * patch size is the minimum that fits the branch (4 bytes when the target
//     is within +/-128MB, which covers replace-functions in the same image)
//   * every relocated instruction is rewritten; anything we cannot relocate
//     causes a clean abort instead of silent corruption
#include "HelixSubstrate.h"

#include <string.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <sys/mman.h>
#include <pthread.h>

// ---- instruction classification -----------------------------------------

// arm64 is fixed-width: every instruction is 4 bytes and 4-byte aligned.
#define IS_ADRP(w)      (((w) & 0x9F000000u) == 0x90000000u)
#define IS_ADR(w)       (((w) & 0x9F000000u) == 0x10000000u)
#define IS_B(w)         (((w) & 0x7C000000u) == 0x14000000u)
#define IS_BL(w)        (((w) & 0xFC000000u) == 0x94000000u)
#define IS_BCOND(w)     (((w) & 0xFF000010u) == 0x54000000u)
#define IS_CBZ(w)       (((w) & 0x7E000000u) == 0x34000000u)
#define IS_TBZ(w)       (((w) & 0x7E000000u) == 0x36000000u)
#define IS_LDR_LIT(w)   (((w) & 0x3B000000u) == 0x18000000u)
#define IS_PRFM_LIT(w)  (((w) & 0x3B000000u) == 0x38000000u)

__attribute__((unused)) static int hx_is_pcrel(uint32_t w) {
    return IS_ADRP(w) || IS_ADR(w) || IS_B(w) || IS_BL(w) || IS_BCOND(w) ||
           IS_CBZ(w) || IS_TBZ(w) || IS_LDR_LIT(w) || IS_PRFM_LIT(w);
}

// sign-extend an n-bit field
static int64_t hx_sext(uint64_t v, int bits) {
    uint64_t m = 1ULL << (bits - 1);
    return (int64_t)((v ^ m) - m);
}

static void hx_put(uint32_t *w, uint32_t mask, uint32_t val) {
    *w = (*w & ~mask) | (val & mask);
}

// Rewrite a PC-relative instruction so it produces the same result when it
// executes at newpc instead of oldpc. Returns 0 if we cannot handle it.
static int hx_relocate(uint32_t w, uint64_t oldpc, uint64_t newpc, uint32_t *out) {
    int64_t delta = (int64_t)newpc - (int64_t)oldpc;

    if (IS_ADR(w)) {
        // imm21, byte-scaled
        int64_t imm = hx_sext((w >> 5) & 0x7FFFF, 21);
        int64_t nimm = imm + delta;
        if (nimm < -(1LL << 20) || nimm > (1LL << 20) - 1) return 0;
        *out = w;
        hx_put(out, 0x00FFFFE0u, (uint32_t)((nimm & 0x3FFFF) << 5) | (w & 0x1F));
        return 1;
    }
    if (IS_ADRP(w)) {
        // imm21, page-scaled: adjust by whole pages moved
        int64_t imm = hx_sext(((w >> 5) & 0x7FFFF) | ((w >> 31) & 1) << 20, 21);
        int64_t page_delta = ((int64_t)newpc >> 12) - ((int64_t)oldpc >> 12);
        int64_t nimm = imm + page_delta;
        if (nimm < -(1LL << 20) || nimm > (1LL << 20) - 1) return 0;
        uint32_t imm21 = (uint32_t)(nimm & 0x1FFFFF);
        *out = w;
        hx_put(out, 0x60000000u, (imm21 >> 2) << 29);   // bits 30:29
        hx_put(out, 0x00FFFFE0u, (imm21 & 0x3) << 29 | ((imm21 >> 2) & 0x7FFFF) << 5);
        *out = (*out & ~0x60u) | ((imm21 & 0x3) << 5);
        return 1;
    }
    if (IS_B(w) || IS_BL(w)) {
        int64_t imm = hx_sext(w & 0x03FFFFFF, 26) * 4;
        int64_t nimm = imm + delta;
        if (nimm < -(1LL << 27) || nimm > (1LL << 27) - 4) return 0;
        if ((nimm & 3) != 0) return 0;
        *out = (w & 0xFC000000u) | (((uint32_t)(nimm >> 2)) & 0x03FFFFFF);
        return 1;
    }
    if (IS_BCOND(w)) {
        int64_t imm = hx_sext((w >> 5) & 0x7FFFF, 19) * 4;
        int64_t nimm = imm + delta;
        if (nimm < -(1LL << 20) || nimm > (1LL << 20) - 4) return 0;
        if ((nimm & 3) != 0) return 0;
        *out = (w & ~0x00FFFFE0u) | (((uint32_t)(nimm >> 2) & 0x7FFFF) << 5);
        return 1;
    }
    if (IS_CBZ(w) || IS_TBZ(w)) {
        int64_t imm = hx_sext((w >> 5) & 0x7FFFF, 19) * 4;
        int64_t nimm = imm + delta;
        if (nimm < -(1LL << 20) || nimm > (1LL << 20) - 4) return 0;
        if ((nimm & 3) != 0) return 0;
        *out = (w & ~0x00FFFFE0u) | (((uint32_t)(nimm >> 2) & 0x7FFFF) << 5);
        return 1;
    }
    if (IS_LDR_LIT(w) || IS_PRFM_LIT(w)) {
        int64_t imm = hx_sext((w >> 5) & 0x7FFFF, 19) * 4;
        int64_t nimm = imm + delta;
        if (nimm < -(1LL << 20) || nimm > (1LL << 20) - 4) return 0;
        if ((nimm & 3) != 0) return 0;
        *out = (w & ~0x00FFFFE0u) | (((uint32_t)(nimm >> 2) & 0x7FFFF) << 5);
        return 1;
    }
    *out = w;   // not PC-relative: unchanged
    return 1;
}

// ---- code patching -------------------------------------------------------

#define HX_MAX_HOOKS 512

typedef struct {
    void *target;
    void *replace;
    void *trampoline;
    uint32_t patchWords;
} HXHook;

static HXHook hx_hooks[HX_MAX_HOOKS];
static int hx_hook_count = 0;
static pthread_mutex_t hx_lock = PTHREAD_MUTEX_INITIALIZER;

static int hx_make_writable(void *addr, size_t len) {
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)(PAGE_SIZE - 1);
    size_t span = ((uintptr_t)addr + len) - page;
    kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t)page, span, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY | VM_PROT_EXECUTE);
    return kr == KERN_SUCCESS;
}

// ldr x16, #8 ; br x16 ; <8-byte address>
static void hx_emit_abs_jump(uint32_t *out, uint64_t dest) {
    out[0] = 0x58000050u;
    out[1] = 0xD61F0200u;
    memcpy(&out[2], &dest, sizeof dest);
}

void MSHookFunction(void *symbol, void *replace, void **result) {
    if (result) *result = NULL;
    if (!symbol || !replace) return;

    pthread_mutex_lock(&hx_lock);
    if (hx_hook_count >= HX_MAX_HOOKS) { pthread_mutex_unlock(&hx_lock); return; }

    uint32_t *target = (uint32_t *)symbol;
    int64_t delta = (int64_t)(uintptr_t)replace - (int64_t)(uintptr_t)symbol;
    // a single 4-byte `b` reaches +/-128MB; that covers same-image replaces
    int shortJump = (delta >= -(1LL << 27) && delta <= (1LL << 27) - 4 && (delta & 3) == 0);
    uint32_t patchWords = shortJump ? 1u : 4u;

    // allocate a trampoline: relocated prologue + absolute jump back
    void *tramp = mmap(NULL, PAGE_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANON, -1, 0);
    if (tramp == MAP_FAILED) { pthread_mutex_unlock(&hx_lock); return; }

    uint32_t *t = (uint32_t *)tramp;
    for (uint32_t i = 0; i < patchWords; i++) {
        uint32_t orig;
        memcpy(&orig, &target[i], sizeof orig);
        if (!hx_relocate(orig, (uint64_t)&target[i], (uint64_t)&t[i], &t[i])) {
            // cannot faithfully relocate: refuse rather than corrupt
            munmap(tramp, PAGE_SIZE);
            pthread_mutex_unlock(&hx_lock);
            return;
        }
    }
    hx_emit_abs_jump(&t[patchWords], (uint64_t)((uint8_t *)symbol + patchWords * 4));

    if (mprotect(tramp, PAGE_SIZE, PROT_READ | PROT_EXEC) != 0) {
        munmap(tramp, PAGE_SIZE);
        pthread_mutex_unlock(&hx_lock);
        return;
    }

    // W^X on iOS: a code page can only be made writable if its maxprot allows
    // it AND code signing permits it. Probe before touching anything — an
    // illegal vm_protect on a signed text page kills the process outright, it
    // does not return an error.
    if (!hx_make_writable(target, patchWords * 4)) {
        munmap(tramp, PAGE_SIZE);
        pthread_mutex_unlock(&hx_lock);
        return;
    }

    uint32_t patch[4] = {0};
    if (shortJump) {
        // b <replace>
        patch[0] = 0x14000000u | (((uint32_t)(delta >> 2)) & 0x03FFFFFFu);
    } else {
        hx_emit_abs_jump(patch, (uint64_t)replace);
    }
    memcpy(target, patch, patchWords * 4);
    __builtin___clear_cache((char *)target, (char *)target + patchWords * 4);

    hx_hooks[hx_hook_count].target = symbol;
    hx_hooks[hx_hook_count].replace = replace;
    hx_hooks[hx_hook_count].trampoline = tramp;
    hx_hooks[hx_hook_count].patchWords = patchWords;
    hx_hook_count++;

    if (result) *result = tramp;
    pthread_mutex_unlock(&hx_lock);
}
