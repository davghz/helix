// Public libhooker ABI. These routines operate in the calling process.
#ifndef HELIX_LIBHOOKER_H
#define HELIX_LIBHOOKER_H

#include <stdbool.h>
#include <stddef.h>
#include <objc/runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

enum LIBHOOKER_ERR {
    LIBHOOKER_OK = 0,
    LIBHOOKER_ERR_SELECTOR_NOT_FOUND = 1,
    LIBHOOKER_ERR_SHORT_FUNC = 2,
    LIBHOOKER_ERR_BAD_INSN_AT_START = 3,
    LIBHOOKER_ERR_VM = 4,
    LIBHOOKER_ERR_NO_SYMBOL = 5
};

enum LHOptions {
    LHOptionsNone = 0,
    LHOptionsSetJumpReg = 1
};

struct LHFunctionHookOptions {
    enum LHOptions options;
    int jmp_reg;  // x9..x17 accepted; register clobbered by a multi-word entry patch
};

struct LHFunctionHook {
    void *function;
    void *replacement;
    void *oldptr;  // void ** in practice: receives the original, NULL on failure
    struct LHFunctionHookOptions *options;
};

struct LHMemoryPatch {
    void *destination;
    const void *data;
    size_t size;
    void *options;
};

struct libhooker_image;
const char *LHStrError(enum LIBHOOKER_ERR err);
// The caller keeps its dylib loaded for the lifetime of this borrowed image.
struct libhooker_image *LHOpenImage(const char *path);
void LHCloseImage(struct libhooker_image *image);
// Look up symbols (exported or private) in image. Each miss writes NULL; success requires every match.
bool LHFindSymbols(struct libhooker_image *image, const char **names, void **results, size_t count);
// Returns the number of hooks installed. Every entry is attempted; a failing
// entry gets *oldptr = NULL and its reason is logged (HXHookLastError() holds
// the last failure on this thread).
int LHHookFunctions(const struct LHFunctionHook *hooks, int count);
// Returns the number of patches written.
int LHPatchMemory(const struct LHMemoryPatch *patches, int count);
// Copies data into fresh executable memory; *page receives it.
bool LHExecMemory(void **page, void *data, size_t size);
// libblackjack ObjC message hook. Replaces an existing instance (else class)
// method; *oldptr receives the original (NULL on failure). Returns LIBHOOKER_OK,
// or LIBHOOKER_ERR_SELECTOR_NOT_FOUND when the selector is not implemented.
enum LIBHOOKER_ERR LBHookMessage(Class cls, SEL sel, IMP replacement, IMP *oldptr);

#ifdef __cplusplus
}
#endif

#endif
