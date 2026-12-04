#include "HelixPreferences.h"
#include <errno.h>

int hxParseThreshold(CFTypeRef value, unsigned *out) {
    int n;
    if (!value || CFGetTypeID(value) != CFNumberGetTypeID() ||
        CFNumberIsFloatType(value) || !CFNumberGetValue(value, kCFNumberIntType, &n) ||
        n < 1 || n > HX_MAX_THRESHOLD) {
        errno = EINVAL;
        return -1;
    }
    *out = (unsigned)n;
    return 0;
}

int hxSavedThreshold(unsigned *out) {
    if (!CFPreferencesAppSynchronize(HX_PREF_DOMAIN)) { errno = EIO; return -1; }
    CFPropertyListRef value = CFPreferencesCopyAppValue(HX_THRESHOLD_KEY, HX_PREF_DOMAIN);
    if (!value) { *out = HX_DEFAULT_THRESHOLD; return 0; }
    int rc = hxParseThreshold(value, out);
    CFRelease(value);
    return rc;
}

int hxWriteThreshold(CFTypeRef value) {
    unsigned threshold;
    if (value && hxParseThreshold(value, &threshold)) return -1;
    CFPreferencesSetAppValue(HX_THRESHOLD_KEY, value, HX_PREF_DOMAIN);
    if (!CFPreferencesAppSynchronize(HX_PREF_DOMAIN)) { errno = EIO; return -1; }
    return 0;
}
