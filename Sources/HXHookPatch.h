// HXHookPatch.h - in-process code/data writer for code-signed pages.
//
// mprotect(RW) on __TEXT fails (EACCES) under Dopamine, but
// mach_vm_protect(R|W|VM_PROT_COPY) succeeds: the page becomes a private
// copy, we write, then restore R|X. The protect calls use the raw Mach trap
// from a page Helix owns, so we never strip execute from the page that is
// running the write (or from libsystem_kernel's vm_protect stub).
#ifndef HX_HOOK_PATCH_H
#define HX_HOOK_PATCH_H

#include <stddef.h>
#include <stdint.h>
#include <mach/kern_return.h>
#include <mach/vm_prot.h>

#include "HXHookArm64.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *dst;
    const void *src;
    size_t len;
    int finalProt;  // protection to leave the pages in; -1 restores the original
} hx_write_op;

// Suspended threads whose PC (or return address) is from + 4*j, 0 < j < words,
// are moved to to[j] (0 = leave alone).
typedef struct {
    uint64_t from;
    unsigned words;
    const uint64_t *to;
} hx_pc_map;

enum { HX_SUSPEND_DEFAULT = -1, HX_SUSPEND_NEVER = 0, HX_SUSPEND_ALWAYS = 1 };

// Writes every op inside one window. With suspension (the default) all other
// threads are stopped for the duration, threads parked inside a map's range
// are moved, and the icache is flushed before anyone resumes.
HX_HIDDEN int hx_patch_write(const hx_write_op *ops, size_t nops, const hx_pc_map *map, int suspend);
// Single write that restores the original protection.
HX_HIDDEN int hx_patch_memory(void *dst, const void *src, size_t len);

HX_HIDDEN void hx_patch_set_thread_safety(int on);
HX_HIDDEN int hx_patch_thread_safety(void);

// One-time setup that calls dyld (dladdr); call before taking hx_hook_lock.
HX_HIDDEN void hx_patch_prepare(void);

// Recursive lock serialising every Helix text write and hook install.
HX_HIDDEN void hx_hook_lock(void);
HX_HIDDEN void hx_hook_unlock(void);

// Number of threads whose PC/LR the last window relocated (for tests).
HX_HIDDEN unsigned hx_patch_last_fixups(void);
// kern_return_t of the last in-process window (diagnostics).
HX_HIDDEN kern_return_t hx_patch_last_kr(void);

#ifdef __cplusplus
}
#endif

#endif
