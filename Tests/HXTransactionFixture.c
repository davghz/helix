// Signals from inside the owned dlopen fixture let its parent inspect evidence.
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

__attribute__((constructor)) static void fixtureBoot(void) {
    const char *marker = getenv("HX_TEST_MARKER");
    FILE *f = marker ? fopen(marker, "a") : NULL;
    if (!f) _exit(70);
    int (*reenter)(void) = dlsym(RTLD_MAIN_ONLY, "HXFixtureReenter");
    fprintf(f, "entered reentry_refused=%d\n", reenter ? reenter() : 0);
    if (fclose(f)) _exit(70);
    if (getenv("HX_TEST_EXIT")) _exit(23);
    if (getenv("HX_TEST_CRASH")) __builtin_trap();
    if (getenv("HX_TEST_STOP")) raise(SIGSTOP);
    if (getenv("HX_TEST_DISABLE_NEXT")) setenv("HX_DISABLE", "", 1);
}
