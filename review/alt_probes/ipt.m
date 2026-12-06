// ipt: measure which call paths an interposer/rebinder catches
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>
int hx_rebind_all(const char *name, void *repl, void **orig); // from fh.c (fishhook mode)
static int (*fh_orig_open)(const char *, int, ...); static pid_t (*fh_orig_getpid)(void);
static int fh_open_hits, fh_getpid_hits;
static int fh_open(const char *p, int fl, ...) { fh_open_hits++; return fh_orig_open(p, fl, 0644); }
static pid_t fh_getpid(void) { fh_getpid_hits++; return fh_orig_getpid(); }
int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "none";
  if (!strcmp(mode, "dlopen")) { void *h = dlopen("/var/jb/tmp/hxalt/ip.dylib", RTLD_NOW); printf("dlopen=%p %s\n", h, h ? "" : dlerror()); }
  if (!strcmp(mode, "fishhook")) {
    printf("rebind open: %d slots\n", hx_rebind_all("open", (void *)fh_open, (void **)&fh_orig_open));
    printf("rebind getpid: %d slots\n", hx_rebind_all("getpid", (void *)fh_getpid, (void **)&fh_orig_getpid)); }
  int *oh = dlsym(RTLD_DEFAULT, "hx_open_hits"), *gh = dlsym(RTLD_DEFAULT, "hx_getpid_hits");
  #define HITS() (oh ? *oh : fh_open_hits), (gh ? *gh : fh_getpid_hits)
  printf("[%s] start            open=%d getpid=%d\n", mode, HITS());
  getpid(); printf("[%s] exe->getpid       open=%d getpid=%d\n", mode, HITS());
  close(open("/etc/hosts", O_RDONLY)); printf("[%s] exe->open         open=%d getpid=%d\n", mode, HITS());
  FILE *f = fopen("/etc/hosts", "r"); if (f) fclose(f); printf("[%s] libc fopen->open  open=%d getpid=%d\n", mode, HITS());
  @autoreleasepool { NSString *s = [NSString stringWithContentsOfFile:@"/etc/hosts" encoding:NSUTF8StringEncoding error:nil]; (void)s;
    printf("[%s] Foundation read   open=%d getpid=%d\n", mode, HITS());
    int p = [[NSProcessInfo processInfo] processIdentifier]; (void)p;
    printf("[%s] NSProcessInfo pid open=%d getpid=%d\n", mode, HITS()); }
  return 0;
}
