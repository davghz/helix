#include "HelixLibhooker.h"
#include "HelixSubstrate.h"
#include "HXHook.h"
#include "HXHookPatch.h"

#if __has_feature(ptrauth_calls)
#include <ptrauth.h>
#endif

const char *LHStrError(enum LIBHOOKER_ERR err) {
    switch (err) {
        case LIBHOOKER_OK: return "No errors took place";
        case LIBHOOKER_ERR_SELECTOR_NOT_FOUND: return "Objective-C selector not found";
        case LIBHOOKER_ERR_SHORT_FUNC: return "Function is too short";
        case LIBHOOKER_ERR_BAD_INSN_AT_START: return "Unsupported instruction at function entry";
        case LIBHOOKER_ERR_VM: return "Virtual memory operation failed";
        case LIBHOOKER_ERR_NO_SYMBOL: return "Missing symbol";
        default: return "Unknown error";
    }
}

struct libhooker_image *LHOpenImage(const char *path) {
    return MSGetImageByName(path);
}

void LHCloseImage(struct libhooker_image *image) {
    MSCloseImage(image);
}

bool LHFindSymbols(struct libhooker_image *image, const char **names, void **results, size_t count) {
    if (count && !results) return false;
    bool foundAll = image != NULL;
    for (size_t i = 0; i < count; ++i) {
        results[i] = image && names ? MSFindSymbol(image, names[i]) : NULL;
        if (!results[i]) foundAll = false;
    }
    return foundAll;
}

// `count` is read as int (libhooker's prototype); callers passing a long with
// a small value are unaffected.
int LHHookFunctions(const struct LHFunctionHook *hooks, int count) {
    if (!hooks || count <= 0) return 0;
    int installed = 0, lastError = LIBHOOKER_OK;
    for (int i = 0; i < count; i++) {
        const struct LHFunctionHook *h = &hooks[i];
        void **oldptr = (void **)h->oldptr;
        unsigned reg = 16;
        if (h->options && h->options->options == LHOptionsSetJumpReg) reg = (unsigned)h->options->jmp_reg;
        int err;
        if (!h->function || !h->replacement) {
            err = LIBHOOKER_ERR_NO_SYMBOL;
            if (oldptr) *oldptr = NULL;
            hx_hook_log("LHHookFunctions[%d]: %s", i, LHStrError(LIBHOOKER_ERR_NO_SYMBOL));
        } else if (reg < 9 || reg > 17) {
            err = LIBHOOKER_ERR_BAD_INSN_AT_START;
            if (oldptr) *oldptr = NULL;
            hx_hook_log("LHHookFunctions[%d]: jmp_reg x%d is not a scratch register", i, (int)reg);
        } else {
            err = hx_hook_function(h->function, h->replacement, reg, oldptr);
        }
        if (err == LIBHOOKER_OK) installed++;
        else lastError = err;
    }
    hx_set_last_error(lastError);
    return installed;
}

int LHPatchMemory(const struct LHMemoryPatch *patches, int count) {
    if (!patches || count <= 0) return 0;
    int written = 0, lastError = LIBHOOKER_OK;
    for (int i = 0; i < count; i++) {
        const struct LHMemoryPatch *p = &patches[i];
        int err = (p->destination && p->data) ? hx_patch_memory(p->destination, p->data, p->size)
                                              : LIBHOOKER_ERR_NO_SYMBOL;
        if (err == LIBHOOKER_OK) written++;
        else {
            lastError = err;
            hx_hook_log("LHPatchMemory[%d] %p: %s", i, p->destination, LHStrError((enum LIBHOOKER_ERR)err));
        }
    }
    hx_set_last_error(lastError);
    return written;
}

bool LHExecMemory(void **page, void *data, size_t size) {
    if (!page) return false;
    void *code = hx_exec_copy(data, size);
#if __has_feature(ptrauth_calls)
    if (code) code = ptrauth_sign_unauthenticated(code, ptrauth_key_asia, 0);
#endif
    *page = code;
    hx_set_last_error(code ? LIBHOOKER_OK : LIBHOOKER_ERR_VM);
    return code != NULL;
}

// libblackjack's ObjC message hook. ElleKit ships this returning void - a bug,
// since libblackjack's prototype returns enum LIBHOOKER_ERR and a caller that
// checks the result then reads a stale register. Helix returns the real status,
// which is correct for both void-typed and enum-typed callers. Like ElleKit's
// messageHook (and unlike MSHookMessageEx) it does not install a placeholder
// when the selector is absent; it reports LIBHOOKER_ERR_SELECTOR_NOT_FOUND.
enum LIBHOOKER_ERR LBHookMessage(Class cls, SEL sel, IMP replacement, IMP *oldptr) {
    int err;
    if (!cls || !sel || !replacement) {
        if (oldptr) *oldptr = NULL;
        err = LIBHOOKER_ERR_NO_SYMBOL;
    } else {
        err = hx_hook_message(cls, sel, replacement, oldptr);  // 0 or SELECTOR_NOT_FOUND
    }
    if (err) hx_hook_log("LBHookMessage(%s): %s", sel ? sel_getName(sel) : "(null)",
                         LHStrError((enum LIBHOOKER_ERR)err));
    hx_set_last_error(err);
    return (enum LIBHOOKER_ERR)err;
}
