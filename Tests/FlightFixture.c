#include <signal.h>
#include <stdlib.h>

// The parent controls the lifetime of this owned fixture host.
__attribute__((constructor))
static void started(void) {
#ifndef HX_FIXTURE_PASSIVE
    if (getenv("HX_FIXTURE_STOP")) raise(SIGSTOP);
#endif
}
