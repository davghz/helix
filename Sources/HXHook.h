// HXHook.h - inline function hooking engine (internal API).
#ifndef HX_HOOK_H
#define HX_HOOK_H

#include <stddef.h>
#include <stdint.h>

#include "HXHookArm64.h"

#ifdef __cplusplus
extern "C" {
#endif

// Hooks target so calls go to replacement. On success *orig (if non-NULL)
// receives a callable pointer to the original implementation; it is stored
// before the hook goes live. jumpReg is the register clobbered by a 3/4-word
// patch at function entry (9..17; 16 by default). Returns HX_OK or an
// HX_ERR_* code (libhooker-compatible values). Never crashes on refusal.
HX_HIDDEN int hx_hook_function(void *target, void *replacement, unsigned jumpReg, void **orig);

// Executable copy of size bytes (own pages, R-X). NULL on failure.
HX_HIDDEN void *hx_exec_copy(const void *data, size_t size);

// Thread-local status of the last Helix hook/patch call on this thread.
HX_HIDDEN void hx_set_last_error(int err);
HX_HIDDEN int hx_get_last_error(void);
HX_HIDDEN const char *hx_strerror(int err);
HX_HIDDEN void hx_hook_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Test knob: when >= 0, every hook uses this hx_branch_kind (no island fallback).
HX_HIDDEN extern int hx_hook_force_kind;

// Pool statistics (tests).
HX_HIDDEN unsigned hx_pool_pages(void);
HX_HIDDEN unsigned hx_hook_islands(void);

#ifdef __cplusplus
}
#endif

#endif
