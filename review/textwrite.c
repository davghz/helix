#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <libkern/OSCacheControl.h>
#include <dlfcn.h>
#include <unistd.h>
extern int csops(pid_t, unsigned int, void *, size_t);
__attribute__((noinline, section("__TEXT,__hxpage"), aligned(16384))) int target(void) { return 1; }
__attribute__((noinline, section("__TEXT,__hxpad"))) int pad(void) { return 3; }
static void attempt(const char *name, void *fn, int patch, int mode) {
    uintptr_t page = (uintptr_t)fn & ~(uintptr_t)(vm_page_size - 1);
    kern_return_t kr; int r;
    if (mode == 0) { r = mprotect((void *)page, vm_page_size, PROT_READ | PROT_WRITE); printf("[%s] mprotect RW = %d errno=%d\n", name, r, r ? errno : 0); if (r) return; }
    else { kr = vm_protect(mach_task_self(), page, vm_page_size, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY); printf("[%s] vm_protect RW|COPY kr=%d\n", name, kr); if (kr) return; }
    if (patch) { uint32_t ret2[2] = { 0x52800040, 0xd65f03c0 }; memcpy(fn, ret2, 8); printf("   wrote 8 bytes\n"); }
    kr = vm_protect(mach_task_self(), page, vm_page_size, 0, VM_PROT_READ | VM_PROT_EXECUTE);
    sys_icache_invalidate((void *)page, vm_page_size);
    printf("   back to RX kr=%d\n", kr);
}
int main(int argc, char **argv) { setvbuf(stdout, NULL, _IONBF, 0);
    uint32_t cs = 0; csops(getpid(), 0, &cs, sizeof cs);
    printf("csflags=0x%x\n", cs);
    int mode = argc > 1 ? argv[1][0] - '0' : 1;
    printf("target page=%p main page=%p\n", (void*)((uintptr_t)target & ~0x3fffUL), (void*)((uintptr_t)main & ~0x3fffUL));
    attempt("exe target", (void *)target, 1, mode);
    printf("calling patched target...\n");
    int (*volatile tp)(void) = target; printf("target() = %d (2 means the patch executed)\n", tp());
    csops(getpid(), 0, &cs, sizeof cs); printf("csflags after=0x%x\n", cs);
    void *cf = dlsym(dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW), "CFAbsoluteTimeGetCurrent");
    attempt("shared-cache CFAbsoluteTimeGetCurrent", cf, 1, mode);
    double (*volatile cp)(void) = (double(*)(void))cf; int (*volatile ip)(void) = (int(*)(void))cf; printf("patched CF fn returns int %d (2 = patch ran in shared cache)\n", ip()); (void)cp;
    return 0;
}
