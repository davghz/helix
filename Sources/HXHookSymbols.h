// HXHookSymbols.h - symbol lookup including non-exported symbols.
#ifndef HX_HOOK_SYMBOLS_H
#define HX_HOOK_SYMBOLS_H

#include <mach-o/loader.h>
#include <stdint.h>

#include "HXHookArm64.h"

#ifdef __cplusplus
extern "C" {
#endif

// Index of a loaded image whose header is exactly `header`, or -1.
HX_HIDDEN int hx_image_index(const void *header);
// Defined symbol `name` in image `index`: its LC_SYMTAB (exported and
// private/static symbols), then, for shared-cache images, the cache's local
// symbol table (.symbols file). A leading '_' is optional on either side; an
// exact spelling wins. Code addresses are returned callable (signed on arm64e).
HX_HIDDEN void *hx_find_symbol_in_image(uint32_t index, const char *name, int useCacheLocals);

#ifdef __cplusplus
}
#endif

#endif
