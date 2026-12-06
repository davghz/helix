// HXHookRebind.h - fishhook-style symbol-pointer rebinding and __interpose.
//
// dyld4 ignores __DATA,__interpose in dlopen()ed images, so tweaks loaded by
// TweakLoader lose their interposes. hx_apply_interpose() re-applies an
// image's interpose tuples by rewriting every loaded image's bound symbol
// pointers (__got, __la_symbol_ptr, __nl_symbol_ptr, cache GOTs), and keeps
// applying them to images loaded later. Data writes only; no __TEXT change.
#ifndef HX_HOOK_REBIND_H
#define HX_HOOK_REBIND_H

#include <mach-o/loader.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct hx_rebinding {
    const char *name;     // C name without the leading underscore, e.g. "open"
    void *replacement;
    void **replaced;      // optional; receives the previous binding before any slot changes
};

// Rebinds in every loaded image and every image loaded later. Returns the
// number of slots rewritten now, or -1 on bad arguments.
__attribute__((visibility("default")))
int HXRebindSymbols(struct hx_rebinding *rebindings, size_t count);

// Applies mh's __DATA(_CONST),__interpose tuples process-wide, skipping mh's
// own pointers (dyld semantics: the interposer still reaches the original).
// Returns the number of slots rewritten, or -1 if mh is not a loaded image.
__attribute__((visibility("default")))
int hx_apply_interpose(const struct mach_header_64 *mh);

#ifdef __cplusplus
}
#endif

#endif
