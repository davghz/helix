#ifndef HX_FILTER_H
#define HX_FILTER_H

#include <sys/stat.h>

enum {
    HX_FILTER_ERROR = -2,  // Incomplete read or resource failure. Abort preparation.
    HX_FILTER_INVALID = -1,
    HX_FILTER_MISS = 0,
    HX_FILTER_MATCH = 1
};

// image is the exact executable basename. bundleID may be NULL for daemons.
// If supplied, reason receives a static string for every outcome. readIdentity
// describes the descriptor read and can be compared to the discovery snapshot.
int hxFilterMatch(const char *plistPath, const char *image, const char *bundleID,
                  const char **reason, struct stat *readIdentity);

#endif
