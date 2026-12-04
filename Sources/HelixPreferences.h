#ifndef HELIX_PREFERENCES_H
#define HELIX_PREFERENCES_H
#include "HelixDNA.h"
#include <CoreFoundation/CoreFoundation.h>
#define HX_PREF_DOMAIN CFSTR("com.davghz.helix")
#define HX_THRESHOLD_KEY CFSTR("CrashThreshold")
int hxParseThreshold(CFTypeRef value, unsigned *out);
int hxSavedThreshold(unsigned *out);
int hxWriteThreshold(CFTypeRef value);
#endif
