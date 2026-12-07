// HelixSubstrate.h — substrate-compatible hook API.
#ifndef HELIX_SUBSTRATE_H
#define HELIX_SUBSTRATE_H

#include <stddef.h>
#include <stdint.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#include <mach/kern_return.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MSImage { void *image; } *MSImageRef;

// A basename must identify a single loaded image.
void *MSGetImageByName(const char *path);
void  MSCloseImage(void *image);
// Exported, private or (shared cache) local symbol of this image; with a NULL
// image, a global export or any loaded image's symtab entry.
void *MSFindSymbol(void *image, const char *name);
// Inline hook. On failure *result (if non-NULL) is set to NULL and the target
// is left untouched; HXHookLastError() gives the LIBHOOKER_ERR-style reason.
void  MSHookFunction(void *symbol, void *replace, void **result);
void  MSHookMemory(void *target, const void *data, size_t size);
void  MSHookMessageEx(Class cls, SEL sel, IMP imp, IMP *result);
// Legacy pre-Ex form. Returns the original IMP (NULL on failure or a freshly
// installed method). A non-NULL prefix also publishes the original as
// <prefix><selector> on the owning class.
IMP   MSHookMessage(Class cls, SEL sel, IMP imp, const char *prefix);
void  MSHookClassPair(Class target, Class hook, Class base);

// Internal: shared ObjC message-hook core (also used by HelixLibhooker.c's
// LBHookMessage). Not exported. Returns 0 on success, 1 when sel is not
// implemented (adds nothing in that case).
__attribute__((visibility("hidden")))
int   hx_hook_message(Class cls, SEL sel, IMP imp, IMP *result);

// Helix extensions.
// Returns 0 or a LIBHOOKER_ERR value; *original as for MSHookFunction.
int  HXHookFunction(void *target, void *replacement, void **original);
// Suspend other threads while writing code (default on).
void HXHookSetThreadSafety(int enabled);
// Status of this thread's last MSHookFunction/MSHookMemory/LH* call.
int  HXHookLastError(void);
// Text writer used for every patch. Defaults to the in-process VM_PROT_COPY
// writer; a jailbreak may install an out-of-process writer here, or in the
// fallback slot that is tried when the in-process write is refused.
extern kern_return_t (*HXHookMemoryRaw)(void *dst, const void *src, size_t len);
extern kern_return_t (*HXHookMemoryRawFallback)(void *dst, const void *src, size_t len);

#ifdef __cplusplus
}
#endif

#endif
