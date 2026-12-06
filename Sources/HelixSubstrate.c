// Public Substrate ABI. Function hooks require a qualified external writer.
#include "HelixSubstrate.h"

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

void *MSFindSymbol(void *image, const char *name) {
    if (!name || !*name) return NULL;
    const char *exportName = name[0] == '_' ? name + 1 : name;
    if (!image) return dlsym(RTLD_DEFAULT, exportName);
    Dl_info owner;
    if (!dladdr(image, &owner) || owner.dli_fbase != image) return NULL;

    // Use dyld's relocated export and require that it belongs to this image.
    int isMain = image == (void *)_dyld_get_image_header(0);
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

// The legacy void ABI has no status return. Leave the original unavailable
// until a supported writer can perform the operation and supply it.
void MSHookFunction(void *symbol, void *replace, void **result) {
    (void)symbol;
    (void)replace;
    if (result) *result = NULL;
    errno = ENOTSUP;
}

#pragma mark - objc method hooking

void MSHookMessageEx(Class cls, SEL sel, IMP imp, IMP *result) {
    if (!cls || !sel || !imp) {
        if (result) *result = NULL;
        return;
    }
    Method m = class_getInstanceMethod(cls, sel);
    if (m) {
        IMP old = method_getImplementation(m);
        if (result) *result = old;
        class_replaceMethod(cls, sel, imp, method_getTypeEncoding(m));
        return;
    }
    // class method
    Method cm = class_getClassMethod(cls, sel);
    if (cm) {
        IMP old = method_getImplementation(cm);
        if (result) *result = old;
        class_replaceMethod(object_getClass((id)cls), sel, imp, method_getTypeEncoding(cm));
        return;
    }
    // not implemented yet: install it so the hook still takes effect if the
    // method appears later, and report NULL as the original
    if (result) *result = NULL;
    class_addMethod(cls, sel, imp, "v@:");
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
