// A tweak-style dylib with a dyld __interpose tuple. dyld ignores it when the
// dylib is dlopen()ed; hx_apply_interpose() must apply it. The replacement
// calls getpid() itself: that call must reach the real getpid (the
// interposing image's own pointers are left alone), or it would recurse.
#include <unistd.h>

static pid_t hx_interposed_getpid(void) { return getpid() + 1000000; }

__attribute__((used, section("__DATA,__interpose")))
static const struct { const void *replacement; const void *replacee; } interposers[] = {
    { (const void *)hx_interposed_getpid, (const void *)getpid },
};
