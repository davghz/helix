// HXHookPatch.c - in-process writer for code-signed pages. See HXHookPatch.h.
//
// Rules this file keeps:
//  * Between the "make writable" and "restore" traps the current thread runs
//    only code from the __TEXT,__hx_patch section (trap stub + copy loop). A
//    write whose pages overlap that section is refused.
//  * The protect calls are the raw mach_vm_protect trap, never the
//    libsystem_kernel wrapper (it may live on the page being patched, or be
//    hooked by someone else).
//  * While other threads are suspended, nothing that can take a userland lock
//    (malloc, dyld, os_log) runs on this thread.
//  * Protection failures are reported, never fatal: each op makes all of its
//    pages writable first and rolls back if any page refuses, so a refused
//    write leaves the target untouched.
#include "HXHookPatch.h"
#include "HelixSubstrate.h"

#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <pthread.h>
#include <string.h>

#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif

#define HX_PATCH_SECTION "__TEXT,__hx_patch"
#define HX_MAX_CHUNKS 128
#define HX_MAX_ROUNDS 8

#pragma mark - lock and settings

static pthread_mutex_t gLock;
static pthread_once_t gLockOnce = PTHREAD_ONCE_INIT;
static int gThreadSafety = 1;
static unsigned gLastFixups;

static void lock_init(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&gLock, &attr);
    pthread_mutexattr_destroy(&attr);
}

void hx_hook_lock(void) {
    pthread_once(&gLockOnce, lock_init);
    pthread_mutex_lock(&gLock);
}

void hx_hook_unlock(void) { pthread_mutex_unlock(&gLock); }
void hx_patch_set_thread_safety(int on) { __atomic_store_n(&gThreadSafety, on != 0, __ATOMIC_RELAXED); }
int hx_patch_thread_safety(void) { return __atomic_load_n(&gThreadSafety, __ATOMIC_RELAXED); }
unsigned hx_patch_last_fixups(void) { return gLastFixups; }

#pragma mark - the window (runs while target pages are not executable)

// mach_vm_protect_trap: x16 = -14. Lives in Helix's own page.
__attribute__((naked, noinline, used, section(HX_PATCH_SECTION)))
static kern_return_t hx_trap_protect(mach_port_name_t task, uint64_t address, uint64_t size,
                                     int setMaximum, int protection) {
    __asm__ volatile("mov x16, #-14\n"
                     "svc #0x80\n"
                     "ret\n");
}

typedef struct {
    uint8_t *dst;
    const uint8_t *src;
    size_t len;
    uintptr_t page;
    int protect;      // make writable before copying
    int restore;      // apply restoreProt afterwards
    int setProt, restoreProt, origProt;
} hx_chunk;

typedef struct {
    size_t first, count;  // chunk range of this op
    kern_return_t kr;
    int written;
} hx_op_state;

__attribute__((noinline, section(HX_PATCH_SECTION)))
static kern_return_t hx_window(hx_chunk *chunks, hx_op_state *ops, size_t nops,
                               mach_port_name_t task, uint64_t pageSize) {
    kern_return_t result = KERN_SUCCESS;
    for (size_t o = 0; o < nops; o++) {
        hx_chunk *c = chunks + ops[o].first;
        size_t n = ops[o].count, made = 0;
        kern_return_t kr = KERN_SUCCESS;
        for (; made < n; made++) {
            if (!c[made].protect) continue;
            kr = hx_trap_protect(task, c[made].page, pageSize, 0, c[made].setProt);
            if (kr != KERN_SUCCESS) break;
        }
        if (kr != KERN_SUCCESS) {
            for (size_t k = 0; k < made; k++)
                if (c[k].protect) hx_trap_protect(task, c[k].page, pageSize, 0, c[k].origProt);
            ops[o].kr = kr;
            result = kr;
            continue;
        }
        for (size_t k = 0; k < n; k++) {
            uint8_t *d = c[k].dst;
            const uint8_t *s = c[k].src;
            size_t len = c[k].len;
            if (!(((uintptr_t)d | (uintptr_t)s | len) & 7)) {
                for (size_t i = 0; i < len; i += 8)
                    *(volatile uint64_t *)(d + i) = *(const volatile uint64_t *)(s + i);
            } else if (!(((uintptr_t)d | (uintptr_t)s | len) & 3)) {
                for (size_t i = 0; i < len; i += 4)  // whole instructions, never torn
                    *(volatile uint32_t *)(d + i) = *(const volatile uint32_t *)(s + i);
            } else {
                for (size_t i = 0; i < len; i++)
                    *(volatile uint8_t *)(d + i) = *(const volatile uint8_t *)(s + i);
            }
        }
        for (size_t k = 0; k < n; k++) {
            if (!c[k].restore) continue;
            kern_return_t rk = hx_trap_protect(task, c[k].page, pageSize, 0, c[k].restoreProt);
            if (rk != KERN_SUCCESS && kr == KERN_SUCCESS) kr = rk;
        }
        ops[o].written = 1;
        ops[o].kr = kr;
        if (kr != KERN_SUCCESS) result = kr;
    }
    return result;
}

static uintptr_t gWindowStart, gWindowEnd;
static pthread_once_t gWindowOnce = PTHREAD_ONCE_INIT;

static void window_init(void) {
    Dl_info info;
    uintptr_t fn = (uintptr_t)&hx_window;
#if __has_feature(ptrauth_calls)
    fn = (uintptr_t)ptrauth_strip((void *)fn, ptrauth_key_asia);
#endif
    unsigned long size = 0;
    uint8_t *start = NULL;
    if (dladdr((void *)fn, &info) && info.dli_fbase)
        start = getsectiondata((const struct mach_header_64 *)info.dli_fbase, "__TEXT", "__hx_patch", &size);
    if (start && size) {
        gWindowStart = (uintptr_t)start & ~(uintptr_t)(vm_page_size - 1);
        gWindowEnd = ((uintptr_t)start + size + vm_page_size - 1) & ~(uintptr_t)(vm_page_size - 1);
    } else {  // be conservative: the page around the window function itself
        gWindowStart = fn & ~(uintptr_t)(vm_page_size - 1);
        gWindowEnd = gWindowStart + 2 * vm_page_size;
    }
}

void hx_patch_prepare(void) { pthread_once(&gWindowOnce, window_init); }

#pragma mark - pluggable raw writer

// Default in-process writer for one span (restores the original protection,
// flushes the icache). Used through HXHookMemoryRaw.
static kern_return_t hx_raw_in_process(void *dst, const void *src, size_t len) {
    hx_write_op op = { dst, src, len, -1 };
    return hx_patch_write(&op, 1, NULL, HX_SUSPEND_DEFAULT) == HX_OK ? KERN_SUCCESS : KERN_FAILURE;
}

__attribute__((visibility("default")))
kern_return_t (*HXHookMemoryRaw)(void *dst, const void *src, size_t len) = hx_raw_in_process;
__attribute__((visibility("default")))
kern_return_t (*HXHookMemoryRawFallback)(void *dst, const void *src, size_t len) = NULL;

static kern_return_t gLastKr;
kern_return_t hx_patch_last_kr(void) { return gLastKr; }

#pragma mark - thread suspension and PC fixup

typedef struct {
    thread_act_array_t lists[HX_MAX_ROUNDS];
    mach_msg_type_number_t counts[HX_MAX_ROUNDS];
    int rounds;
    thread_t self;
} hx_suspended;

static int seen_before(const hx_suspended *s, int round, thread_t t) {
    for (int r = 0; r < round; r++)
        for (mach_msg_type_number_t i = 0; i < s->counts[r]; i++)
            if (s->lists[r][i] == t) return 1;
    return 0;
}

static void suspend_others(hx_suspended *s) {
    memset(s, 0, sizeof *s);
    s->self = mach_thread_self();
    for (int round = 0; round < HX_MAX_ROUNDS; round++) {
        thread_act_array_t list = NULL;
        mach_msg_type_number_t count = 0;
        if (task_threads(mach_task_self(), &list, &count) != KERN_SUCCESS) break;
        int fresh = 0;
        for (mach_msg_type_number_t i = 0; i < count; i++) {
            thread_t t = list[i];
            if (t == s->self || seen_before(s, round, t) || thread_suspend(t) != KERN_SUCCESS) {
                mach_port_deallocate(mach_task_self(), t);
                list[i] = MACH_PORT_NULL;
                continue;
            }
            fresh++;
        }
        s->lists[round] = list;
        s->counts[round] = count;
        s->rounds = round + 1;
        // Threads spawned (e.g. by the workqueue) while we were suspending show
        // up in the next listing; stop once a listing adds nobody.
        if (!fresh) break;
    }
}

static void resume_others(hx_suspended *s) {
    for (int r = 0; r < s->rounds; r++) {
        for (mach_msg_type_number_t i = 0; i < s->counts[r]; i++) {
            thread_t t = s->lists[r][i];
            if (t == MACH_PORT_NULL) continue;
            thread_resume(t);
            mach_port_deallocate(mach_task_self(), t);
        }
        vm_deallocate(mach_task_self(), (vm_address_t)s->lists[r],
                      s->counts[r] * sizeof(thread_act_t));
    }
    mach_port_deallocate(mach_task_self(), s->self);
}

static uint64_t map_address(const hx_pc_map *map, uint64_t a) {
    if (!map || a <= map->from || a >= map->from + 4ULL * map->words || ((a - map->from) & 3))
        return 0;
    return map->to[(a - map->from) / 4];
}

#if !__has_feature(ptrauth_calls)
// Saved return addresses on a frame-pointer chain. Reads go through
// vm_read_overwrite so a corrupt chain cannot fault us.
static unsigned fix_frames(uint64_t fp, const hx_pc_map *map) {
    unsigned fixed = 0;
    for (int depth = 0; depth < 128 && fp && !(fp & 15); depth++) {
        uint64_t frame[2];
        vm_size_t got = 0;
        if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, sizeof frame,
                              (vm_address_t)frame, &got) != KERN_SUCCESS || got != sizeof frame)
            break;
        uint64_t to = map_address(map, frame[1]);
        if (to && vm_write(mach_task_self(), (vm_address_t)(fp + 8), (vm_offset_t)&to, sizeof to) == KERN_SUCCESS)
            fixed++;
        if (frame[0] <= fp || frame[0] - fp > (64u << 20)) break;
        fp = frame[0];
    }
    return fixed;
}
#endif

static unsigned fix_threads(const hx_suspended *s, const hx_pc_map *map) {
    unsigned fixed = 0;
    for (int r = 0; r < s->rounds; r++) {
        for (mach_msg_type_number_t i = 0; i < s->counts[r]; i++) {
            thread_t t = s->lists[r][i];
            if (t == MACH_PORT_NULL) continue;
            arm_thread_state64_t st;
            mach_msg_type_number_t count = ARM_THREAD_STATE64_COUNT;
            if (thread_get_state(t, ARM_THREAD_STATE64, (thread_state_t)&st, &count) != KERN_SUCCESS)
                continue;
            int changed = 0;
            uint64_t to = map_address(map, (uint64_t)arm_thread_state64_get_pc(st));
            if (to) {
#if __has_feature(ptrauth_calls)
                arm_thread_state64_set_pc_fptr(st, ptrauth_sign_unauthenticated((void *)to, ptrauth_key_function_pointer, 0));
#else
                arm_thread_state64_set_pc_fptr(st, (void *)to);
#endif
                changed = 1;
            }
            to = map_address(map, (uint64_t)arm_thread_state64_get_lr(st));
            if (to) {
#if __has_feature(ptrauth_calls)
                arm_thread_state64_set_lr_fptr(st, ptrauth_sign_unauthenticated((void *)to, ptrauth_key_function_pointer, 0));
#else
                arm_thread_state64_set_lr_fptr(st, (void *)to);
#endif
                changed = 1;
            }
            if (changed && thread_set_state(t, ARM_THREAD_STATE64, (thread_state_t)&st, count) == KERN_SUCCESS)
                fixed++;
#if !__has_feature(ptrauth_calls)
            fixed += fix_frames((uint64_t)arm_thread_state64_get_fp(st), map);
#endif
        }
    }
#if !__has_feature(ptrauth_calls)
    fixed += fix_frames((uint64_t)__builtin_frame_address(0), map);  // our own callers
#endif
    return fixed;
}

#pragma mark - planning the chunks

typedef struct {
    uintptr_t page;
    int cur, max;
} hx_page_state;

static int query_page(uintptr_t page, int *cur, int *max) {
    vm_address_t address = page;
    vm_size_t size = 0;
    natural_t depth = 64;
    struct vm_region_submap_short_info_64 info;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_SHORT_INFO_COUNT_64;
    if (vm_region_recurse_64(mach_task_self(), &address, &size, &depth,
                             (vm_region_recurse_info_t)&info, &count) != KERN_SUCCESS)
        return -1;
    if (address > page || address + size <= page) return -1;  // unmapped
    *cur = info.protection;
    *max = info.max_protection;
    return 0;
}

static int plan_chunks(const hx_write_op *ops, size_t nops, hx_chunk *chunks, size_t *nchunks,
                       hx_op_state *state, int *anyExec) {
    hx_page_state pages[HX_MAX_CHUNKS];
    size_t npages = 0, n = 0;
    const uintptr_t pageMask = vm_page_size - 1;
    *anyExec = 0;
    for (size_t o = 0; o < nops; o++) {
        uintptr_t dst = (uintptr_t)ops[o].dst;
        const uint8_t *src = ops[o].src;
        size_t left = ops[o].len;
        state[o].first = n;
        state[o].kr = KERN_SUCCESS;
        state[o].written = 0;
        while (left) {
            uintptr_t page = dst & ~pageMask;
            size_t span = page + vm_page_size - dst;
            if (span > left) span = left;
            if (n >= HX_MAX_CHUNKS) return HX_ERR_ARG;
            if (page < gWindowEnd && page + vm_page_size > gWindowStart) return HX_ERR_VM;
            hx_page_state *ps = NULL;
            for (size_t i = 0; i < npages; i++)
                if (pages[i].page == page) ps = &pages[i];
            if (!ps) {
                ps = &pages[npages++];
                ps->page = page;
                if (query_page(page, &ps->cur, &ps->max)) return HX_ERR_VM;
            }
            hx_chunk *c = &chunks[n++];
            c->dst = (uint8_t *)dst;
            c->src = src;
            c->len = span;
            c->page = page;
            c->origProt = ps->cur;
            int final = ops[o].finalProt >= 0 ? ops[o].finalProt : ps->cur;
            if (ps->cur & VM_PROT_WRITE) {
                c->protect = 0;
                c->restore = final != ps->cur;
            } else {
                c->protect = 1;
                c->setProt = VM_PROT_READ | VM_PROT_WRITE | ((ps->max & VM_PROT_WRITE) ? 0 : VM_PROT_COPY);
                c->restore = 1;
            }
            c->restoreProt = final;
            if ((final | ps->cur) & VM_PROT_EXECUTE) *anyExec = 1;
            ps->cur = final;
            dst += span;
            src += span;
            left -= span;
        }
        state[o].count = n - state[o].first;
    }
    *nchunks = n;
    return HX_OK;
}

#pragma mark - public entry points

static int write_in_process(const hx_write_op *ops, size_t nops, const hx_pc_map *map, int suspend,
                            hx_op_state *state) {
    static hx_chunk chunks[HX_MAX_CHUNKS];  // guarded by gLock
    size_t nchunks = 0;
    int anyExec = 0;
    int err = plan_chunks(ops, nops, chunks, &nchunks, state, &anyExec);
    if (err) {
        for (size_t o = 0; o < nops; o++) {
            state[o].kr = KERN_INVALID_ADDRESS;
            state[o].written = 0;
        }
        return err;
    }
    if (suspend == HX_SUSPEND_DEFAULT) suspend = hx_patch_thread_safety();
    hx_suspended threads;
    gLastFixups = 0;
    if (suspend) {
        suspend_others(&threads);
        if (map) gLastFixups = fix_threads(&threads, map);
    }
    kern_return_t kr = hx_window(chunks, state, nops, mach_task_self(), vm_page_size);
    // Flush before anyone resumes so no core runs a mix of old and new lines.
    if (anyExec)
        for (size_t o = 0; o < nops; o++)
            if (state[o].written && ops[o].len) sys_icache_invalidate(ops[o].dst, ops[o].len);
    if (suspend) resume_others(&threads);
    gLastKr = kr;
    return kr == KERN_SUCCESS ? HX_OK : HX_ERR_VM;
}

int hx_patch_write(const hx_write_op *ops, size_t nops, const hx_pc_map *map, int suspend) {
    if (!ops || !nops || nops > HX_MAX_CHUNKS) return HX_ERR_ARG;
    for (size_t o = 0; o < nops; o++)
        if (!ops[o].dst || (!ops[o].src && ops[o].len)) return HX_ERR_ARG;
    pthread_once(&gWindowOnce, window_init);
    hx_hook_lock();
    hx_op_state state[HX_MAX_CHUNKS];
    int err = HX_OK;
    kern_return_t (*primary)(void *, const void *, size_t) = HXHookMemoryRaw;
    kern_return_t (*fallback)(void *, const void *, size_t) = HXHookMemoryRawFallback;
    if (!primary || primary == hx_raw_in_process) {
        err = write_in_process(ops, nops, map, suspend, state);
        if (err == HX_ERR_VM && fallback) {
            // Ops the kernel refused (e.g. a sandboxed process): hand those to
            // the out-of-process writer. Our own pages (finalProt set) never go there.
            err = HX_OK;
            for (size_t o = 0; o < nops; o++) {
                if (state[o].kr == KERN_SUCCESS) continue;
                if (ops[o].finalProt >= 0 || fallback(ops[o].dst, ops[o].src, ops[o].len) != KERN_SUCCESS)
                    err = HX_ERR_VM;
                else
                    sys_icache_invalidate(ops[o].dst, ops[o].len);
            }
        }
    } else {
        // A replaced writer (e.g. Dopamine's hookd client) may allocate or
        // message other processes, so it never runs with threads suspended.
        // Helix's own pages still use the in-process path.
        for (size_t o = 0; o < nops && !err; o++) {
            if (ops[o].finalProt >= 0) {
                err = write_in_process(&ops[o], 1, NULL, HX_SUSPEND_DEFAULT, state);
                continue;
            }
            kern_return_t kr = primary(ops[o].dst, ops[o].src, ops[o].len);
            if (kr != KERN_SUCCESS && fallback) kr = fallback(ops[o].dst, ops[o].src, ops[o].len);
            if (kr != KERN_SUCCESS) err = HX_ERR_VM;
            else sys_icache_invalidate(ops[o].dst, ops[o].len);
        }
    }
    hx_hook_unlock();
    return err;
}

int hx_patch_memory(void *dst, const void *src, size_t len) {
    if (!len) return HX_OK;
    hx_write_op op = { dst, src, len, -1 };
    return hx_patch_write(&op, 1, NULL, HX_SUSPEND_DEFAULT);
}
