// Behavioural gate for the replace package: the staged framework's
// MSHookFunction must patch a real function and return a callable original.
// Usage: ReplaceGateProbe /path/to/staged/Helix
#include <dlfcn.h>
#include <stdio.h>

__attribute__((noinline)) static int target(int x) {
    volatile int scratch = x;
    scratch = scratch * 3;
    return scratch + 1;
}

static int (*original)(int);

static int replacement(int x) {
    return original ? original(x) + 1000 : -1;
}

int main(int argc, char **argv) {
    if (argc != 2) { fputs("usage: ReplaceGateProbe FRAMEWORK\n", stderr); return 2; }
    void *framework = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!framework) { printf("hook=unloadable %s\n", dlerror()); return 1; }
    void (*hook)(void *, void *, void **) = (void (*)(void *, void *, void **))dlsym(framework, "MSHookFunction");
    if (!hook) { puts("hook=missing"); return 1; }
    hook((void *)target, (void *)replacement, (void **)&original);
    if (!original) { puts("hook=stub (NULL original)"); return 1; }
    int (*volatile call)(int) = target;
    int hooked = call(2), direct = original(2);
    printf("hook=%s hooked=%d original=%d\n", hooked == 1007 && direct == 7 ? "ok" : "bad", hooked, direct);
    return hooked == 1007 && direct == 7 ? 0 : 1;
}
