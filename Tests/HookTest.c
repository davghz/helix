// HookTest.c — prove Helix's MSHookFunction actually intercepts arm64 code.
// This is the part most likely to be wrong: it copies a 16-byte prologue and
// jumps back. If the trampoline or the return jump is off by anything, this
// crashes or returns garbage instead of a clean result.
#include <stdio.h>
#include <dlfcn.h>
#include <string.h>
#include <stdlib.h>

typedef void (*hookfn_t)(void *symbol, void *replace, void **result);

__attribute__((noinline)) static int add(int a, int b) { return a + b; }
__attribute__((noinline)) static int mul(int a, int b) { return a * b; }
__attribute__((noinline)) static int big(int a, int b, int c, int d) {
    // more args + a stack frame, so the prologue is longer than one instruction
    volatile int t[8];
    for (int i = 0; i < 8; i++) t[i] = a + b + c + d + i;
    int s = 0;
    for (int i = 0; i < 8; i++) s += t[i];
    return s;
}

static int (*orig_add)(int, int);
static int (*orig_mul)(int, int);
static int (*orig_big)(int, int, int, int);

static int hooked_calls = 0;

__attribute__((noinline)) static int repl_add(int a, int b) {
    hooked_calls++;
    return orig_add(a, b) * 100;
}
__attribute__((noinline)) static int repl_mul(int a, int b) {
    hooked_calls++;
    return orig_mul(a, b) + 7;
}
__attribute__((noinline)) static int repl_big(int a, int b, int c, int d) {
    hooked_calls++;
    return orig_big(a, b, c, d) + 1000;
}

int main(void) {
    printf("== Helix MSHookFunction test\n");

    void *h = dlopen("/var/jb/Library/Frameworks/Helix.framework/Helix", RTLD_NOW);
    if (!h) { printf("FAIL dlopen: %s\n", dlerror()); return 1; }
    hookfn_t hook = (hookfn_t)dlsym(h, "MSHookFunction");
    if (!hook) { printf("FAIL no MSHookFunction\n"); return 1; }
    printf("  ok   library loaded\n");

    int before_add = add(2, 3);
    int before_mul = mul(6, 7);
    int before_big = big(1, 2, 3, 4);
    printf("  before: add(2,3)=%d mul(6,7)=%d big(1,2,3,4)=%d\n",
           before_add, before_mul, before_big);

    hook((void *)add, (void *)repl_add, (void **)&orig_add);
    hook((void *)mul, (void *)repl_mul, (void **)&orig_mul);
    hook((void *)big, (void *)repl_big, (void **)&orig_big);
    printf("  ok   three hooks installed\n");

    int a = add(2, 3);
    int m = mul(6, 7);
    int b = big(1, 2, 3, 4);

    printf("  after:  add(2,3)=%d mul(6,7)=%d big(1,2,3,4)=%d\n", a, m, b);

    int fail = 0;
    if (a != 500) { printf("  FAIL add hook: got %d want 500\n", a); fail++; }
    else printf("  ok   add hook fired and called through trampoline\n");

    if (m != 49) { printf("  FAIL mul hook: got %d want 49\n", m); fail++; }
    else printf("  ok   mul hook fired\n");

    // big() = 8 values of 10..17 = 108; +1000 = 1108
    if (b != 1108) { printf("  FAIL big hook: got %d want 1108\n", b); fail++; }
    else printf("  ok   stack-frame function hook fired (real prologue)\n");

    if (hooked_calls != 3) { printf("  FAIL call count %d want 3\n", hooked_calls); fail++; }
    else printf("  ok   all three replacements ran\n");

    printf("\n%s (%d failure%s)\n", fail ? "FAILED" : "PASSED", fail, fail == 1 ? "" : "s");
    return fail ? 1 : 0;
}
