#ifndef HX_DISCOVER_H
#define HX_DISCOVER_H

#include <limits.h>
#include <stddef.h>
#include <sys/stat.h>

#ifndef HX_TWEAK_DIR
#define HX_TWEAK_DIR "/var/jb/Library/MobileSubstrate/DynamicLibraries"
#endif
#ifndef HX_TWEAK_DIR_ALT
#define HX_TWEAK_DIR_ALT "/var/jb/usr/lib/TweakInject"
#endif

typedef struct {
    char stem[NAME_MAX + 1];
    char plist[PATH_MAX], partner[PATH_MAX];            /* canonical targets */
    char plistEntry[PATH_MAX], partnerEntry[PATH_MAX];  /* package spellings */
    struct stat plistIdentity, identity;
    const char *filterIssue, *partnerIssue;
    char *conflict;  /* owned by the discovery result */
} HXCandidate;

typedef struct {
    HXCandidate *items;
    size_t count;
} HXDiscovery;

/* An absent directory contributes no entries. An incomplete listing fails
 * the whole discovery with -1 and errno, returning an empty result. */
int hxDiscover(const char *first, const char *second, HXDiscovery *out);
void hxDiscoverFree(HXDiscovery *out);

#endif
