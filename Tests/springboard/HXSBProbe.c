// Helix SpringBoard probe: proves Helix's in-process C hooking and __interpose
// application inside the sandboxed SpringBoard. Hooks only getppid()/getpgrp(),
// passthrough replacements, so SpringBoard behaviour is unchanged.
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <mach-o/dyld.h>
#include <dispatch/dispatch.h>
extern void MSHookFunction(void *symbol, void *replace, void **result);
extern int HXHookLastError(void);

static pid_t (*orig_getppid)(void);
static volatile int ppidHits;
static pid_t hx_getppid(void) { ppidHits++; return orig_getppid(); }

static volatile int pgrpHits;
static pid_t hx_getpgrp(void) { pgrpHits++; return getpid(); }
static volatile int pidHits;
static pid_t hx_getpid(void) { pidHits++; return getpid(); }
__attribute__((used, section("__DATA,__interpose")))
static const struct { const void *replacement, *original; } interposers[] = {
    { (const void *)hx_getpid, (const void *)getpid },
};

static void logline(const char *msg) {
    int fd = open("/var/mobile/Library/Helix/sbprobe.log", O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) { write(fd, msg, strlen(msg)); close(fd); }
}

__attribute__((constructor)) static void probe(void) {
    char buf[512], exe[256] = {0}; uint32_t n = sizeof exe;
    _NSGetExecutablePath(exe, &n);
    pid_t (*volatile realPpid)(void) = getppid;
    pid_t before = realPpid();
    errno = 0;
    MSHookFunction((void *)getppid, (void *)hx_getppid, (void **)&orig_getppid);
    int err = HXHookLastError();
    pid_t after = realPpid();
    // getpgrp called through this image's own stub is excluded from interposition,
    // so call it via dlsym from libsystem's perspective (another image's GOT).
    pid_t (*volatile viaDlsym)(void) = (pid_t (*)(void))dlsym(RTLD_DEFAULT, "getpgrp");
    pid_t g = viaDlsym();
    snprintf(buf, sizeof buf,
             "pid=%d exe=%s MSHookFunction orig=%p hookErr=%d ppid_before=%d ppid_after=%d ppidHits=%d "
             "verdict_inline=%s pgrp=%d pgrpHits=%d\n",
             getpid(), exe, (void *)orig_getppid, err, before, after, ppidHits,
             (orig_getppid && ppidHits == 1 && before == after) ? "OK" : "FAIL", g, pgrpHits);
    logline(buf);
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        char b2[160];
        snprintf(b2, sizeof b2, "pid=%d +10s interposed getpid hits from other images=%d verdict_interpose=%s\n",
                 getpid(), pidHits, pidHits > 0 ? "OK" : "NONE");
        logline(b2);
        for (uint32_t j = 0; j < _dyld_image_count(); j++) {
            const char *n = _dyld_get_image_name(j);
            if (n && (strcasestr(n, "ellekit") || strcasestr(n, "helix") || strcasestr(n, "substrate") ||
                      strcasestr(n, "libhooker") || strcasestr(n, "TweakLoader") || strcasestr(n, "rootlesshooks"))) {
                char b3[400]; snprintf(b3, sizeof b3, "pid=%d image[%u]=%s\n", getpid(), j, n); logline(b3);
            }
        }
        Dl_info info;
        void *ms = dlsym(RTLD_DEFAULT, "MSHookMessageEx");
        if (ms && dladdr(ms, &info)) { char b4[400]; snprintf(b4, sizeof b4, "pid=%d MSHookMessageEx provider=%s\n", getpid(), info.dli_fname); logline(b4); }
    });
}
