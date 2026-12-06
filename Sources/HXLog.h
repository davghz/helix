#ifndef HX_LOG_H
#define HX_LOG_H

#include <stdbool.h>

#ifndef HX_LOG_PATH
#define HX_LOG_PATH "/var/mobile/Library/Helix/loader.log"
#endif
// Directory holding the log. A GUI process that cannot append to an
// owner-created log falls back to loader-mobile.log beside it.
#ifndef HX_LOG_DIR
#define HX_LOG_DIR "/var/mobile/Library/Helix"
#endif

// Owner given to a log or state directory that a root process creates.
#ifndef HX_LOG_OWNER_UID
#define HX_LOG_OWNER_UID 501
#endif

typedef struct {
    const char *image;
    const char *bundleID;
    const char *executablePath;
    const char *loaderPath;
} HXLogIdentity;

enum { HX_LOG_FILE = 1, HX_LOG_SYSTEM = 2 };
bool hxLogIsGUI(const HXLogIdentity *identity);
// NULL selects the production path. Return the sinks used for this event.
int hxLogWrite(const char *logPath, const HXLogIdentity *identity, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#endif
