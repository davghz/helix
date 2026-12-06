// HelixSubstrate.h — substrate-compatible hook API.
#ifndef HELIX_SUBSTRATE_H
#define HELIX_SUBSTRATE_H

#include <stddef.h>
#include <stdint.h>
#include <dlfcn.h>
#include <objc/runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MSImage { void *image; } *MSImageRef;

// A basename must identify a single loaded image.
void *MSGetImageByName(const char *path);
void  MSCloseImage(void *image);
// Returns an export from this image, or a global export if image is NULL.
void *MSFindSymbol(void *image, const char *name);
void  MSHookFunction(void *symbol, void *replace, void **result);
void  MSHookMessageEx(Class cls, SEL sel, IMP imp, IMP *result);
void  MSHookClassPair(Class target, Class hook, Class base);

#ifdef __cplusplus
}
#endif

#endif
