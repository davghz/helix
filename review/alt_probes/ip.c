// ip.dylib: dyld __interpose of open() and getpid()
#include <fcntl.h>
#include <stdarg.h>
#include <unistd.h>
#include <stdio.h>
int hx_open_hits, hx_getpid_hits;
static int my_open(const char *p, int fl, ...) { va_list a; va_start(a, fl); int m = va_arg(a, int); va_end(a); hx_open_hits++; return open(p, fl, m); }
static pid_t my_getpid(void) { hx_getpid_hits++; return getpid(); }
__attribute__((used, section("__DATA,__interpose"))) static struct { const void *r, *o; } ips[] = {
  { (void *)my_open, (void *)open }, { (void *)my_getpid, (void *)getpid } };
__attribute__((constructor)) static void c(void) { fprintf(stderr, "ip.dylib loaded\n"); }
