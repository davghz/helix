#include "HXFilter.h"
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <objc/runtime.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define HX_MAX_FILTER_BYTES (1024 * 1024)

static int readPlist(const char *path, CFPropertyListRef *plist, const char **reason,
                     struct stat *readIdentity) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) {
        *reason = "cannot open filter plist";
        return HX_FILTER_ERROR;
    }
    struct stat st, after;
    CFMutableDataRef data = NULL;
    int result = HX_FILTER_ERROR;
    int error;
    if (fstat(fd, &st)) {
        *reason = "cannot stat filter plist";
        goto done;
    }
    if (readIdentity) *readIdentity = st;
    if (!S_ISREG(st.st_mode) || st.st_size < 1 || st.st_size > HX_MAX_FILTER_BYTES) {
        result = HX_FILTER_INVALID;
        *reason = "filter must be a nonempty regular file within 1 MiB";
        goto done;
    }
    CFIndex size = (CFIndex)st.st_size;
    data = CFDataCreateMutable(NULL, size);
    if (!data) {
        errno = ENOMEM;
        *reason = "cannot allocate filter bytes";
        goto done;
    }
    CFDataSetLength(data, size);
    UInt8 *bytes = CFDataGetMutableBytePtr(data);
    for (CFIndex offset = 0; offset < size;) {
        ssize_t n = read(fd, bytes + offset, (size_t)(size - offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (!n) errno = ESTALE;
            *reason = "incomplete filter plist";
            goto done;
        }
        offset += n;
    }
    if (fstat(fd, &after)) {
        *reason = "cannot recheck filter plist";
        goto done;
    }
    // Both stat calls are on the same open inode. Detect edits to its bytes.
    if (after.st_size != st.st_size || after.st_mtimespec.tv_sec != st.st_mtimespec.tv_sec ||
        after.st_mtimespec.tv_nsec != st.st_mtimespec.tv_nsec ||
        after.st_ctimespec.tv_sec != st.st_ctimespec.tv_sec ||
        after.st_ctimespec.tv_nsec != st.st_ctimespec.tv_nsec) {
        errno = ESTALE;
        *reason = "filter plist changed while reading";
        goto done;
    }
    *plist = CFPropertyListCreateWithData(NULL, data, kCFPropertyListImmutable, NULL, NULL);
    result = *plist ? 0 : HX_FILTER_INVALID;
    if (!*plist) *reason = "unparseable filter plist";
done:
    error = errno;
    if (data) CFRelease(data);
    if (close(fd)) {
        error = errno;
        *reason = "cannot close filter plist";
        result = HX_FILTER_ERROR;
    }
    if (result == HX_FILTER_ERROR) errno = error;
    return result;
}

static bool loadedBundle(CFStringRef name) {
    // This lookup only considers bundles already known to the process.
    CFBundleRef bundle = CFBundleGetBundleWithIdentifier(name);
    if (!bundle || !CFBundleIsExecutableLoaded(bundle)) return false;
    CFStringRef identifier = CFBundleGetIdentifier(bundle);
    return identifier && CFEqual(name, identifier);
}

static int registeredClass(CFStringRef name) {
    // Use Foundation if it is mapped. In CF-only processes consult the
    // Objective-C registry directly, without requesting an image load.
    typedef Class (*ClassLookup)(CFStringRef);
    ClassLookup fromString = (ClassLookup)dlsym(RTLD_DEFAULT, "NSClassFromString");
    if (fromString) return fromString(name) != Nil;
    CFIndex capacity = CFStringGetMaximumSizeForEncoding(CFStringGetLength(name),
                                                          kCFStringEncodingUTF8) + 1;
    char *utf8 = malloc((size_t)capacity);
    if (!utf8) return HX_FILTER_ERROR;
    int result = HX_FILTER_INVALID;
    if (CFStringGetCString(name, utf8, capacity, kCFStringEncodingUTF8))
        result = objc_lookUpClass(utf8) != Nil;
    free(utf8);
    return result;
}

static int versionGate(CFTypeRef value) {
    if (!value) return HX_FILTER_MATCH;
    if (CFGetTypeID(value) != CFArrayGetTypeID()) return HX_FILTER_INVALID;
    CFIndex count = CFArrayGetCount(value);
    if (count < 1 || count > 2) return HX_FILTER_INVALID;
    double bounds[2] = {0, INFINITY};
    for (CFIndex i = 0; i < count; ++i) {
        CFTypeRef number = CFArrayGetValueAtIndex(value, i);
        if (CFGetTypeID(number) != CFNumberGetTypeID() ||
            !CFNumberGetValue(number, kCFNumberDoubleType, &bounds[i]) ||
            !isfinite(bounds[i])) return HX_FILTER_INVALID;
    }
    if (bounds[0] >= bounds[1]) return HX_FILTER_INVALID;
    return bounds[0] <= kCFCoreFoundationVersionNumber && kCFCoreFoundationVersionNumber < bounds[1];
}

enum TargetKind { BUNDLES, EXECUTABLES, CLASSES };

static int targetArray(CFTypeRef array, enum TargetKind kind, CFStringRef image,
                       CFStringRef mainID) {
    if (CFGetTypeID(array) != CFArrayGetTypeID() || !CFArrayGetCount(array))
        return HX_FILTER_INVALID;
    bool matched = false;
    for (CFIndex i = 0; i < CFArrayGetCount(array); ++i) {
        CFStringRef entry = CFArrayGetValueAtIndex(array, i);
        if (CFGetTypeID(entry) != CFStringGetTypeID() || !CFStringGetLength(entry) ||
            CFStringFind(entry, CFSTR("\0"), 0).location != kCFNotFound)
            return HX_FILTER_INVALID;
        if (matched) continue; // Still validate every remaining element.
        switch (kind) {
            case BUNDLES: matched = (mainID && CFEqual(entry, mainID)) || loadedBundle(entry); break;
            case EXECUTABLES: matched = CFEqual(entry, image); break;
            case CLASSES: {
                int found = registeredClass(entry);
                if (found < 0) return found;
                matched = found;
                break;
            }
        }
    }
    return matched;
}

static int evaluate(CFPropertyListRef plist, CFStringRef image, CFStringRef mainID,
                    const char **reason) {
    if (CFGetTypeID(plist) != CFDictionaryGetTypeID()) {
        *reason = "filter plist root must be a dictionary";
        return HX_FILTER_INVALID;
    }
    CFDictionaryRef filter = CFDictionaryGetValue(plist, CFSTR("Filter"));
    if (!filter || CFGetTypeID(filter) != CFDictionaryGetTypeID()) {
        *reason = filter ? "Filter must be a dictionary" : "missing Filter";
        return HX_FILTER_INVALID;
    }
    CFTypeRef mode = CFDictionaryGetValue(filter, CFSTR("Mode"));
    if (mode && !CFEqual(mode, CFSTR("Any"))) {
        *reason = "unsupported Filter.Mode";
        return HX_FILTER_INVALID;
    }
    CFTypeRef version = CFDictionaryGetValue(filter, CFSTR("CoreFoundationVersion"));
    int gate = versionGate(version);
    if (gate == HX_FILTER_INVALID) {
        *reason = "invalid Filter.CoreFoundationVersion bounds";
        return HX_FILTER_INVALID;
    }
    const CFStringRef keys[] = {CFSTR("Bundles"), CFSTR("Executables"), CFSTR("Classes")};
    const char *invalid[] = {"invalid Filter.Bundles array", "invalid Filter.Executables array",
                             "invalid Filter.Classes array"};
    const char *miss[] = {"no matching bundle identifier", "no matching executable basename",
                          "no matching registered class"};
    int supplied = 0;
    int hits = 0;
    for (enum TargetKind kind = BUNDLES; kind <= CLASSES; ++kind) {
        CFTypeRef array = CFDictionaryGetValue(filter, keys[kind]);
        if (!array) continue;
        ++supplied;
        int result = targetArray(array, kind, image, mainID);
        if (result == HX_FILTER_ERROR) {
            *reason = "cannot allocate class lookup";
            return HX_FILTER_ERROR;
        }
        if (result == HX_FILTER_INVALID) {
            *reason = invalid[kind];
            return HX_FILTER_INVALID;
        }
        if (result) ++hits;
        else *reason = miss[kind];
    }
    if (supplied + (mode != NULL) + (version != NULL) != CFDictionaryGetCount(filter)) {
        *reason = "unsupported Filter key";
        return HX_FILTER_INVALID;
    }
    if (!supplied) {
        *reason = "Filter has no targets";
        return HX_FILTER_INVALID;
    }
    if (!gate) {
        *reason = "CoreFoundation version outside filter bounds";
        return HX_FILTER_MISS;
    }
    if (mode ? hits > 0 : hits == supplied) {
        *reason = "matched Filter";
        return HX_FILTER_MATCH;
    }
    return HX_FILTER_MISS;
}

int hxFilterMatch(const char *plistPath, const char *image, const char *bundleID,
                  const char **reason, struct stat *readIdentity) {
    const char *detail = "invalid process identity or filter path";
    int result = HX_FILTER_INVALID;
    if (readIdentity) *readIdentity = (struct stat){0};
    if (plistPath && image && *image) {
        CFPropertyListRef plist = NULL;
        result = readPlist(plistPath, &plist, &detail, readIdentity);
        if (result == 0) {
            CFStringRef executable = CFStringCreateWithCString(NULL, image, kCFStringEncodingUTF8);
            CFStringRef mainID = bundleID ? CFStringCreateWithCString(NULL, bundleID, kCFStringEncodingUTF8) : NULL;
            if (executable && (!bundleID || mainID)) {
                result = evaluate(plist, executable, mainID, &detail);
            } else {
                detail = "cannot decode process identity";
                errno = EILSEQ;
                result = HX_FILTER_ERROR;
            }
            if (mainID) CFRelease(mainID);
            if (executable) CFRelease(executable);
        }
        if (plist) CFRelease(plist);
    }
    if (reason) *reason = detail;
    return result;
}
