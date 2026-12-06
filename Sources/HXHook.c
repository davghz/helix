// HXHook.c - inline function hooking engine: plan, trampoline pool, install.
#include "HXHook.h"
#include "HXHookPatch.h"

#include <mach/mach.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#define HX_STRIP(p) ((uint64_t)ptrauth_strip((void *)(p), ptrauth_key_asia))
#define HX_SIGN(p) ptrauth_sign_unauthenticated((void *)(p), ptrauth_key_asia, 0)
#else
#define HX_STRIP(p) ((uint64_t)(uintptr_t)(p))
#define HX_SIGN(p) ((void *)(p))
#endif

#define HX_WINDOW_WORDS 64          // scanned for branches back into the patch
#define HX_POOL_MAX_PAGES 256
#define HX_NEAR_RANGE (127ULL << 20)

#pragma mark - status and logging

static __thread int tLastError;
void hx_set_last_error(int err) { tLastError = err; }
int hx_get_last_error(void) { return tLastError; }

const char *hx_strerror(int err) {
    switch (err) {
        case HX_OK: return "No errors took place";
        case 1: return "Objective-C selector not found";
        case HX_ERR_SHORT: return "Function is too short to hook";
        case HX_ERR_BAD_INSN: return "Unsupported or self-referencing instruction at function entry";
        case HX_ERR_VM: return "Virtual memory operation failed";
        case HX_ERR_ARG: return "Missing or invalid symbol";
        default: return "Unknown error";
    }
}

void hx_hook_log(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    os_log_error(OS_LOG_DEFAULT, "Helix: %{public}s", line);
    if (getenv("HX_HOOK_LOG")) fprintf(stderr, "Helix: %s\n", line);
}

#pragma mark - executable pool

typedef struct {
    uint64_t base;
    size_t size, used;
    int live;  // has been made executable; writes need the suspended window
} hx_pool_page;

static hx_pool_page gPool[HX_POOL_MAX_PAGES];
static unsigned gPoolCount, gIslands;

unsigned hx_pool_pages(void) { return gPoolCount; }
unsigned hx_hook_islands(void) { return gIslands; }

// reach < 0: anywhere. HX_BR_B: every byte reachable by `b` from near.
// HX_BR_ADRP_PAGE: slot starts a 4 KiB page within adrp range of near.
static int slot_ok(int reach, uint64_t near, uint64_t slot, size_t len) {
    switch (reach) {
        case HX_BR_B:
            return hx_branch_reaches(HX_BR_B, near, slot) && hx_branch_reaches(HX_BR_B, near, slot + len - 4);
        case HX_BR_ADRP_PAGE:
            return hx_branch_reaches(HX_BR_ADRP_PAGE, near, slot);
        default:
            return 1;
    }
}

static uint64_t slot_in(const hx_pool_page *p, size_t bytes, int reach) {
    uint64_t slot = p->base + p->used;
    if (reach == HX_BR_ADRP_PAGE) slot = (slot + 0xFFF) & ~0xFFFULL;
    return slot + bytes <= p->base + p->size ? slot : 0;
}

static hx_pool_page *pool_new_page(uint64_t near, int reach) {
    if (gPoolCount >= HX_POOL_MAX_PAGES) return NULL;
    vm_address_t address = 0;
    vm_size_t size = vm_page_size;
    kern_return_t kr = vm_allocate(mach_task_self(), &address, size, VM_FLAGS_ANYWHERE);
    if (kr == KERN_SUCCESS && !slot_ok(reach, near, address, 16)) {
        vm_deallocate(mach_task_self(), address, size);
        kr = KERN_FAILURE;
    }
    if (kr != KERN_SUCCESS && reach >= 0) {
        // Probe fixed addresses around `near`: 1 MiB steps for `b` (+-126 MiB),
        // 32 MiB steps for adrp (+-4 GiB).
        uint64_t base = near & ~(uint64_t)(vm_page_size - 1), unit = reach == HX_BR_B ? 1ULL << 20 : 32ULL << 20;
        for (uint64_t step = 1; step <= 126 && kr != KERN_SUCCESS; step++) {
            for (int sign = 1; sign >= -1 && kr != KERN_SUCCESS; sign -= 2) {
                uint64_t delta = step * unit;
                if (sign < 0 && delta > base) continue;
                address = sign > 0 ? base + delta : base - delta;
                kr = vm_allocate(mach_task_self(), &address, size, VM_FLAGS_FIXED);
                if (kr == KERN_SUCCESS && !slot_ok(reach, near, address, 16)) {
                    vm_deallocate(mach_task_self(), address, size);
                    kr = KERN_FAILURE;
                }
            }
        }
    }
    if (kr != KERN_SUCCESS) return NULL;
    hx_pool_page *page = &gPool[gPoolCount++];
    page->base = address;
    page->size = size;
    page->used = 0;
    page->live = 0;
    return page;
}

static uint64_t pool_alloc(size_t bytes, uint64_t near, int reach, int *live) {
    bytes = (bytes + 15) & ~(size_t)15;
    int canWriteLive = hx_patch_thread_safety();
    hx_pool_page *page = NULL;
    uint64_t slot = 0;
    for (unsigned i = 0; i < gPoolCount && !page; i++) {
        hx_pool_page *p = &gPool[i];
        if (p->live && !canWriteLive) continue;  // never rewrite a live page unsuspended
        slot = slot_in(p, bytes, reach);
        if (slot && slot_ok(reach, near, slot, bytes)) page = p;
    }
    if (!page) {
        page = pool_new_page(near, reach);
        if (!page) return 0;
        slot = slot_in(page, bytes, reach);
    }
    page->used = (size_t)(slot + bytes - page->base);
    *live = page->live;
    page->live = 1;  // after this write it is R-X
    return slot;
}

void *hx_exec_copy(const void *data, size_t size) {
    if (!data || !size) return NULL;
    vm_address_t address = 0;
    vm_size_t rounded = (size + vm_page_size - 1) & ~(vm_size_t)(vm_page_size - 1);
    if (vm_allocate(mach_task_self(), &address, rounded, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
        return NULL;
    hx_write_op op = { (void *)(uintptr_t)address, data, size, VM_PROT_READ | VM_PROT_EXECUTE };
    if (hx_patch_write(&op, 1, NULL, HX_SUSPEND_NEVER) != HX_OK) {
        vm_deallocate(mach_task_self(), address, rounded);
        return NULL;
    }
    return (void *)(uintptr_t)address;
}

#pragma mark - hook install

int hx_hook_force_kind = -1;

static int read_window(uint64_t target, uint32_t *window, size_t *nwin) {
    vm_address_t address = (vm_address_t)target;
    vm_size_t size = 0;
    natural_t depth = 64;
    struct vm_region_submap_short_info_64 info;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_SHORT_INFO_COUNT_64;
    if (vm_region_recurse_64(mach_task_self(), &address, &size, &depth,
                             (vm_region_recurse_info_t)&info, &count) != KERN_SUCCESS ||
        address > target || address + size <= target)
        return HX_ERR_VM;
    if ((info.protection & (VM_PROT_READ | VM_PROT_EXECUTE)) != (VM_PROT_READ | VM_PROT_EXECUTE))
        return HX_ERR_VM;  // not code
    size_t words = (size_t)((address + size - target) / 4);
    if (words > HX_WINDOW_WORDS) words = HX_WINDOW_WORDS;
    memcpy(window, (const void *)(uintptr_t)target, words * 4);
    *nwin = words;
    return HX_OK;
}

static int install(uint64_t target, uint64_t replacement, unsigned jumpReg, void **orig) {
    uint32_t window[HX_WINDOW_WORDS];
    size_t nwin = 0;
    int err = read_window(target, window, &nwin);
    if (err) return err;

    hx_plan plan;
    uint32_t island[4];
    int useIsland = 0;
    hx_branch_kind natural = hx_branch_pick(target, replacement);
    int forced = hx_hook_force_kind;
    err = hx_plan_hook(window, nwin, target, replacement, jumpReg, forced, &plan);
    int liveTramp = 0, liveIsland = 0;
    uint64_t islandAt = 0;
    if (err && forced < 0 && natural != HX_BR_B && (err == HX_ERR_SHORT || err == HX_ERR_BAD_INSN)) {
        // Too short (or awkward, e.g. a `mov; b` tail-call thunk) for the
        // 3/4-word patch. Overwrite fewer words with a branch to an island
        // that jumps anywhere: `b island` (island within +-128 MiB), else
        // `adrp xR, island; br xR` (island at a page start within +-4 GiB;
        // the only option in the middle of the shared cache).
        static const hx_branch_kind kinds[2] = { HX_BR_B, HX_BR_ADRP_PAGE };
        for (int k = 0; k < 2 && !useIsland; k++) {
            uint64_t placeholder = kinds[k] == HX_BR_B ? target : (target & ~0xFFFULL);
            int planned = hx_plan_hook(window, nwin, target, placeholder, jumpReg, kinds[k], &plan);
            if (planned != HX_OK) continue;
            islandAt = pool_alloc(sizeof island, target, kinds[k], &liveIsland);
            if (!islandAt) { err = HX_ERR_VM; continue; }
            hx_encode_branch(HX_BR_ABS, islandAt, replacement, jumpReg, island);
            if (hx_encode_branch(kinds[k], target, islandAt, jumpReg, plan.patch) == HX_OK) useIsland = 1;
        }
    }
    if (err && !useIsland) return err;

    uint64_t tramp = pool_alloc(plan.trampWords * 4, 0, -1, &liveTramp);
    if (!tramp) return HX_ERR_VM;

    // 1. trampoline (and island) - not reachable by anyone yet.
    hx_write_op stubs[2] = {
        { (void *)(uintptr_t)tramp, plan.tramp, plan.trampWords * 4, VM_PROT_READ | VM_PROT_EXECUTE },
        { (void *)(uintptr_t)islandAt, island, sizeof island, VM_PROT_READ | VM_PROT_EXECUTE },
    };
    err = hx_patch_write(stubs, useIsland ? 2 : 1, NULL,
                         (liveTramp || liveIsland) ? HX_SUSPEND_DEFAULT : HX_SUSPEND_NEVER);
    if (err) return err;

    // 2. publish the original before the hook can run.
    if (orig) *orig = HX_SIGN(tramp);

    // 3. the target. Threads parked inside the overwritten instructions are
    // moved to the matching instruction of the trampoline.
    uint64_t to[HX_PATCH_MAX_WORDS] = { 0 };
    for (unsigned j = 1; j < plan.patchWords; j++)
        if (plan.entry[j] != HX_ENTRY_NONE) to[j] = tramp + 4ULL * plan.entry[j];
    hx_pc_map map = { target, plan.patchWords, to };
    hx_write_op patch = { (void *)(uintptr_t)target, plan.patch, plan.patchWords * 4, -1 };
    err = hx_patch_write(&patch, 1, &map, HX_SUSPEND_DEFAULT);
    if (err) return err;
    if (useIsland) gIslands++;
    return HX_OK;
}

int hx_hook_function(void *target, void *replacement, unsigned jumpReg, void **orig) {
    uint64_t t = HX_STRIP(target), r = HX_STRIP(replacement);
    int err;
    if (!t || !r || (t & 3) || (r & 3) || jumpReg < 9 || jumpReg > 17) {
        err = HX_ERR_ARG;
    } else {
        hx_patch_prepare();  // dyld work happens outside the lock
        hx_hook_lock();
        err = install(t, r, jumpReg, orig);
        hx_hook_unlock();
    }
    if (err) {
        if (orig) *orig = NULL;
        hx_hook_log("hook %p -> %p failed: %s (%d)", (void *)(uintptr_t)t, (void *)(uintptr_t)r,
                    hx_strerror(err), err);
    }
    hx_set_last_error(err);
    return err;
}
