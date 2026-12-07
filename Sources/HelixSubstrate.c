// Public Substrate ABI: image/symbol lookup, inline function hooks, memory
// patches and Objective-C message hooks.
#include "HelixSubstrate.h"
#include "HXHook.h"
#include "HXHookPatch.h"
#include "HXHookSymbols.h"

#include <crt_externs.h>
#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <string.h>

#pragma mark - image + symbol lookup

// The caller keeps the image loaded while using the returned header and symbols.
void *MSGetImageByName(const char *path) {
    if (!path || !*path) return NULL;

    int hasDirectory = strchr(path, '/') != NULL;
    char resolved[PATH_MAX];
    const char *canonical = hasDirectory ? realpath(path, resolved) : NULL;
    const char *leaf = strrchr(canonical ? canonical : path, '/');
    leaf = leaf ? leaf + 1 : path;
    const struct mach_header *found = NULL;
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; ++i) {
        const struct mach_header *candidate = _dyld_get_image_header(i);
        Dl_info loadedImage;
        if (!candidate || !dladdr(candidate, &loadedImage) ||
            loadedImage.dli_fbase != candidate || !loadedImage.dli_fname)
            continue;
        const char *name = loadedImage.dli_fname;
        if (hasDirectory && strcmp(name, path) == 0)
            return (void *)candidate;
        const char *last = strrchr(name, '/');
        if (strcmp(last ? last + 1 : name, leaf) != 0) continue;
        if (hasDirectory) {
            char loaded[PATH_MAX];
            if (!canonical || !realpath(name, loaded) || strcmp(canonical, loaded) != 0)
                continue;
        }
        if (found && found != candidate) return NULL;
        found = candidate;
    }
    return (void *)found;
}

void MSCloseImage(void *image) {
    // MSGetImageByName returns a borrowed header and acquires no loader reference.
    (void)image;
}

static void *exported_symbol(void *image, const char *exportName) {
    Dl_info owner;
    if (!dladdr(image, &owner) || owner.dli_fbase != image) return NULL;
    // Use dyld's relocated export and require that it belongs to this image.
    // (Image 0 is not always the executable: Dopamine inserts systemhook first.)
    int isMain = image == (void *)_NSGetMachExecuteHeader();
    void *handle = isMain ? RTLD_MAIN_ONLY :
        dlopen(owner.dli_fname, RTLD_NOLOAD | RTLD_FIRST | RTLD_LAZY);
    if (!handle) return NULL;
    void *address = dlsym(handle, exportName);
    Dl_info symbol;
    if (!address || !dladdr(address, &symbol) || symbol.dli_fbase != image)
        address = NULL;
    if (!isMain) dlclose(handle);
    return address;
}

// Exports first (dyld's answer), then the image's own symbol table, which
// also holds private and static symbols, then - for shared-cache images - the
// cache's local symbols (.symbols file). image == NULL: a global export, then
// every loaded image's symtab (cache local symbols are not scanned then).
void *MSFindSymbol(void *image, const char *name) {
    if (!name || !*name) return NULL;
    const char *exportName = name[0] == '_' ? name + 1 : name;
    if (!image) {
        void *global = dlsym(RTLD_DEFAULT, exportName);
        if (global) return global;
        uint32_t count = _dyld_image_count();
        for (uint32_t i = 0; i < count; i++) {
            void *found = hx_find_symbol_in_image(i, name, 0);
            if (found) return found;
        }
        return NULL;
    }
    int index = hx_image_index(image);
    if (index < 0) return NULL;
    void *address = exported_symbol(image, exportName);
    if (!address) address = hx_find_symbol_in_image((uint32_t)index, name, 1);
    return address;
}

// Substrate's ABI has no status. On success *result is the callable original,
// stored before the hook goes live. On failure the target is left untouched,
// *result is set to NULL (when result is non-NULL), the reason is logged and
// HXHookLastError() reports it.
void MSHookFunction(void *symbol, void *replace, void **result) {
    hx_hook_function(symbol, replace, 16, result);
}

void MSHookMemory(void *target, const void *data, size_t size) {
    int err = (target && data) ? hx_patch_memory(target, data, size) : HX_ERR_ARG;
    if (err) hx_hook_log("MSHookMemory(%p, %zu) failed: %s", target, size, hx_strerror(err));
    hx_set_last_error(err);
}

int HXHookFunction(void *target, void *replacement, void **original) {
    return hx_hook_function(target, replacement, 16, original);
}

void HXHookSetThreadSafety(int enabled) { hx_patch_set_thread_safety(enabled); }
int HXHookLastError(void) { return hx_get_last_error(); }

#pragma mark - objc method hooking

// Core message hook shared by MSHookMessageEx, MSHookMessage and LBHookMessage.
// Replaces an existing instance method with imp, else an existing class method
// (on the metaclass). On success *result (if non-NULL) receives the previous
// IMP and 0 is returned. If sel is implemented by neither, returns
// LIBHOOKER_ERR_SELECTOR_NOT_FOUND (1), sets *result to NULL and adds nothing -
// the caller decides whether to install a placeholder.
int hx_hook_message(Class cls, SEL sel, IMP imp, IMP *result) {
    Method m = class_getInstanceMethod(cls, sel);
    if (m) {
        if (result) *result = method_getImplementation(m);
        class_replaceMethod(cls, sel, imp, method_getTypeEncoding(m));
        return 0;
    }
    Method cm = class_getClassMethod(cls, sel);
    if (cm) {
        if (result) *result = method_getImplementation(cm);
        class_replaceMethod(object_getClass((id)cls), sel, imp, method_getTypeEncoding(cm));
        return 0;
    }
    if (result) *result = NULL;
    return 1;  // LIBHOOKER_ERR_SELECTOR_NOT_FOUND
}

void MSHookMessageEx(Class cls, SEL sel, IMP imp, IMP *result) {
    if (!cls || !sel || !imp) {
        if (result) *result = NULL;
        return;
    }
    if (hx_hook_message(cls, sel, imp, result) != 0) {
        // not implemented yet: install it so the hook still takes effect if the
        // method appears later, and report NULL as the original
        if (result) *result = NULL;
        class_addMethod(cls, sel, imp, "v@:");
    }
}

// Legacy pre-Ex Substrate form: returns the original IMP (NULL on failure or on
// a freshly installed method). When prefix is non-NULL and an existing method
// was replaced, the original is also published as <prefix><selector> on the
// owning class, so an old-style tweak can call through to it (saurik's
// MSHookMessage contract).
IMP MSHookMessage(Class cls, SEL sel, IMP imp, const char *prefix) {
    if (!cls || !sel || !imp) return NULL;
    // Resolve which class owns the selector and capture its type encoding
    // before the replacement, so the renamed trampoline carries it.
    Class home = NULL;
    const char *types = NULL;
    Method im = class_getInstanceMethod(cls, sel);
    if (im) {
        home = cls;
        types = method_getTypeEncoding(im);
    } else {
        Method cm = class_getClassMethod(cls, sel);
        if (cm) {
            home = object_getClass((id)cls);
            types = method_getTypeEncoding(cm);
        }
    }
    IMP old = NULL;
    if (hx_hook_message(cls, sel, imp, &old) != 0) {
        // mirror MSHookMessageEx: install so a later appearance still hooks
        class_addMethod(cls, sel, imp, "v@:");
        hx_set_last_error(HX_OK);
        return NULL;
    }
    if (prefix && old && home) {
        size_t plen = strlen(prefix);
        const char *name = sel_getName(sel);
        size_t n = plen + strlen(name) + 1;
        char *buf = malloc(n);
        if (buf) {
            memcpy(buf, prefix, plen);
            memcpy(buf + plen, name, strlen(name) + 1);
            SEL renamed = sel_registerName(buf);
            free(buf);
            class_addMethod(home, renamed, old, types ? types : "v@:");
        }
    }
    hx_set_last_error(HX_OK);
    return old;
}

void MSHookClassPair(Class target, Class hook, Class base) {
    (void)base;
    if (!target || !hook) return;
    unsigned int n = 0;
    Method *methods = class_copyMethodList(hook, &n);
    for (unsigned int i = 0; i < n; i++) {
        SEL sel = method_getName(methods[i]);
        IMP imp = method_getImplementation(methods[i]);
        MSHookMessageEx(target, sel, imp, NULL);
    }
    free(methods);
}
