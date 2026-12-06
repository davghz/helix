// pro: per-build prologue census for commonly hooked C functions. Classifies the 4 insns a 16-byte absolute
// patch (ldr x16,#8; br x16; .quad) would overwrite, and scans 256 insns for branches back into that window.
#include <dlfcn.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <mach-o/dyld.h>
extern int _dyld_get_shared_cache_uuid(unsigned char uuid[16]);
static const char *cls(uint32_t i) {
  if ((i & 0x9f000000) == 0x10000000) return "ADR"; if ((i & 0x9f000000) == 0x90000000) return "ADRP";
  if ((i & 0x7c000000) == 0x14000000) return (i >> 31) ? "BL" : "B"; if ((i & 0xff000010) == 0x54000000) return "B.cond";
  if ((i & 0x7e000000) == 0x34000000) return "CBZ"; if ((i & 0x7e000000) == 0x36000000) return "TBZ";
  if ((i & 0x3b000000) == 0x18000000) return "LDRlit"; if (i == 0xd65f03c0) return "RET"; return 0; }
static int64_t btarget(uint32_t i, int64_t pc) { int64_t o;
  if ((i & 0x7c000000) == 0x14000000) { o = (int64_t)((i & 0x3ffffff) << 6) >> 4; return pc + o; }
  if ((i & 0xff000010) == 0x54000000 || (i & 0x7e000000) == 0x34000000) { o = (int64_t)(((i >> 5) & 0x7ffff) << 13) >> 11; return pc + o; }
  if ((i & 0x7e000000) == 0x36000000) { o = (int64_t)(((i >> 5) & 0x3fff) << 18) >> 16; return pc + o; } return -1; }
int main(void) {
  unsigned char u[16]; _dyld_get_shared_cache_uuid(u); printf("cache uuid "); for (int i = 0; i < 16; i++) printf("%02X", u[i]); printf("\n");
  const char *libs[] = { "/usr/lib/libMobileGestalt.dylib", "/System/Library/Frameworks/Security.framework/Security", "/System/Library/Frameworks/IOKit.framework/IOKit", "/System/Library/PrivateFrameworks/GraphicsServices.framework/GraphicsServices", 0 };
  for (int i = 0; libs[i]; i++) dlopen(libs[i], RTLD_LAZY);
  const char *fns[] = { "MGCopyAnswer", "MGGetBoolAnswer", "CFPreferencesCopyAppValue", "CFPreferencesGetAppBooleanValue", "SecItemCopyMatching", "SecTrustEvaluateWithError",
    "SecTrustEvaluate", "sysctlbyname", "sysctl", "uname", "getenv", "dlopen", "dlsym", "fopen", "open", "stat", "access", "posix_spawn", "IOServiceGetMatchingService",
    "IORegistryEntryCreateCFProperty", "CFBundleGetMainBundle", "CFNotificationCenterPostNotification", "GSEventIsHardwareKeyboardAttached", "SecTaskCopyValueForEntitlement",
    "CFURLCreateWithString", "objc_msgSend", "class_getInstanceMethod", "_dyld_get_image_name", "ptrace", "exit", 0 };
  int total = 0, needreloc = 0, backbr = 0, tiny = 0;
  for (int f = 0; fns[f]; f++) {
    uint32_t *p = dlsym(RTLD_DEFAULT, fns[f]); if (!p) { printf("%-36s missing\n", fns[f]); continue; } total++;
    Dl_info di; dladdr(p, &di); const char *lib = strrchr(di.dli_fname, '/') + 1;
    char flags[64] = ""; int rel = 0, ret = 0;
    for (int k = 0; k < 4; k++) { const char *c = cls(p[k]); if (c && strcmp(c, "RET")) { rel = 1; strcat(flags, c); strcat(flags, " "); } if (c && !strcmp(c, "RET")) { ret = 1; strcat(flags, "RET@"); char b[4]; sprintf(b, "%d ", k); strcat(flags, b); break; } }
    int back = 0; for (int k = 4; k < 256; k++) { int64_t t = btarget(p[k], (int64_t)(p + k)); if (t > (int64_t)p && t < (int64_t)(p + 4)) { back = 1; break; } if (p[k] == 0xd65f03c0 && k > 64) break; }
    needreloc += rel; backbr += back; tiny += ret;
    printf("%-36s %-22s %08x %08x %08x %08x  %s%s\n", fns[f], lib, p[0], p[1], p[2], p[3], flags, back ? "BRANCH-INTO-WINDOW" : "");
  }
  printf("summary: %d fns, %d need relocation of PC-relative insns in first 16B, %d end within 16B (tiny), %d have branches back into the window\n", total, needreloc, tiny, backbr);
}
