// Loaded after an interpose was applied: its own getpid binding must be
// rewritten by the add-image callback.
#include <unistd.h>

pid_t hx_late_getpid(void) { return getpid(); }
