// Host stubs for the hooking-engine internals that HelixSubstrate.c and
// HelixLibhooker.c reference. The ObjC message-hook paths under test
// (MSHookMessageEx, MSHookMessage, LBHookMessage, MSHookClassPair) go through
// the real Apple ObjC runtime and never touch these; they exist only so the
// real Sources link in a host process. The last-error slot is real so the
// driver can assert it.
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "HXHook.h"
#include "HXHookPatch.h"
#include "HXHookSymbols.h"

static _Thread_local int g_last_error;

void hx_set_last_error(int err) { g_last_error = err; }
int hx_get_last_error(void) { return g_last_error; }

const char *hx_strerror(int err) {
    switch (err) {
        case HX_OK: return "No errors took place";
        case HX_ERR_SHORT: return "Function is too short";
        case HX_ERR_BAD_INSN: return "Unsupported instruction at function entry";
        case HX_ERR_VM: return "Virtual memory operation failed";
        case HX_ERR_ARG: return "Missing or invalid symbol";
        default: return "Unknown error";
    }
}

void hx_hook_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

int hx_hook_function(void *target, void *replacement, unsigned jumpReg, void **orig) {
    (void)target; (void)replacement; (void)jumpReg;
    if (orig) *orig = NULL;
    return HX_ERR_VM;  // no inline engine on the host
}

void *hx_exec_copy(const void *data, size_t size) { (void)data; (void)size; return NULL; }
int hx_patch_memory(void *dst, const void *src, size_t len) {
    (void)dst; (void)src; (void)len; return HX_ERR_VM;
}
void hx_patch_set_thread_safety(int on) { (void)on; }

int hx_image_index(const void *header) { (void)header; return -1; }
void *hx_find_symbol_in_image(uint32_t index, const char *name, int useCacheLocals) {
    (void)index; (void)name; (void)useCacheLocals; return NULL;
}
