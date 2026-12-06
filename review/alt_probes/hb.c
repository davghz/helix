// hb: task-wide EXC_BREAKPOINT handler; (a) hardware breakpoint on own fn, (b) HW bp on shared-cache getppid with
// precompiled orig stub (no runtime relocator, no __TEXT write), (c) inheritance to a new thread, (d) software brk via COPY write
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>
#pragma pack(4)
typedef struct { mach_msg_header_t h; mach_msg_body_t b; mach_msg_port_descriptor_t thread, task; NDR_record_t ndr;
  exception_type_t exc; mach_msg_type_number_t ncode; int64_t code[2]; int flavor; mach_msg_type_number_t nstate; natural_t state[614]; mach_msg_trailer_t t; } exc_req;
typedef struct { mach_msg_header_t h; NDR_record_t ndr; kern_return_t ret; int flavor; mach_msg_type_number_t nstate; natural_t state[614]; } exc_rep;
#pragma pack()
struct hk { uint64_t at, to; } hooks[8]; int nhooks, exc_seen, exc_unknown;
static mach_port_t port;
static void *handler(void *u) {
  for (;;) { exc_req rq; exc_rep rp; memset(&rq, 0, sizeof rq);
    if (mach_msg(&rq.h, MACH_RCV_MSG | MACH_RCV_LARGE, 0, sizeof rq, port, 0, 0)) continue;
    exc_seen++; arm_thread_state64_t *s = (void *)rq.state; uint64_t pc = s->__pc; int hit = 0;
    for (int i = 0; i < nhooks; i++) if (hooks[i].at == pc) { s->__pc = hooks[i].to; hit = 1; }
    if (!hit) exc_unknown++;
    memset(&rp, 0, sizeof rp); rp.h.msgh_bits = MACH_MSGH_BITS(MACH_MSGH_BITS_REMOTE(rq.h.msgh_bits), 0); rp.h.msgh_remote_port = rq.h.msgh_remote_port;
    rp.h.msgh_size = sizeof rp - sizeof(rp.state) + rq.nstate * 4; rp.h.msgh_id = rq.h.msgh_id + 100; rp.ndr = NDR_record;
    rp.ret = hit ? KERN_SUCCESS : KERN_FAILURE; rp.flavor = rq.flavor; rp.nstate = rq.nstate; memcpy(rp.state, rq.state, rq.nstate * 4);
    mach_port_deallocate(mach_task_self(), rq.thread.name); mach_port_deallocate(mach_task_self(), rq.task.name);
    mach_msg(&rp.h, MACH_SEND_MSG, rp.h.msgh_size, 0, 0, 0, 0); }
}
// victim with known prologue; orig stub precompiled = copy of insn0 + branch to victim+4
__asm__(".text\n.globl _victim\n.p2align 2\n_victim:\n mov w1, #1\n add w0, w0, w1\n ret\n"
        ".globl _victim_orig\n.p2align 2\n_victim_orig:\n mov w1, #1\n b _victim+4\n");
int victim(int), victim_orig(int);
int victim_repl(int x) { return 1000 + victim_orig(x); }
// precompiled orig for libsystem_kernel getppid (agent-verified first insn = mov x16,#39 / 0xd28004f0)
uint64_t getppid_cont __attribute__((used));
__asm__(".globl _getppid_orig\n.p2align 2\n_getppid_orig:\n mov x16, #39\n adrp x17, _getppid_cont@PAGE\n ldr x17, [x17, _getppid_cont@PAGEOFF]\n br x17\n");
pid_t getppid_orig(void); static int getppid_hits;
pid_t getppid_repl(void) { getppid_hits++; return getppid_orig(); }
static int set_bp(thread_t th, int slot, uint64_t addr) {
  arm_debug_state64_t d; mach_msg_type_number_t n = ARM_DEBUG_STATE64_COUNT; thread_get_state(th, ARM_DEBUG_STATE64, (thread_state_t)&d, &n);
  d.__bvr[slot] = addr; d.__bcr[slot] = 0x1e5; return thread_set_state(th, ARM_DEBUG_STATE64, (thread_state_t)&d, ARM_DEBUG_STATE64_COUNT); }
static void *child(void *u) { printf("(c) new thread: victim(1)=%d getppid=%d hits=%d\n", victim(1), getppid(), getppid_hits); return 0; }
int vict2(int x) __attribute__((noinline, aligned(16384), section("__TEXT,__hxvict"))); int vict2(int x) { return x * 3; }
int vict2_repl(int x) { return -7; }
int main(void) { setvbuf(stdout, 0, _IONBF, 0);
  mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port); mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND);
  printf("task_set_exception_ports kr=%d\n", task_set_exception_ports(mach_task_self(), EXC_MASK_BREAKPOINT, port, EXCEPTION_STATE_IDENTITY | MACH_EXCEPTION_CODES, ARM_THREAD_STATE64));
  pthread_t t; pthread_create(&t, 0, handler, 0);
  uint32_t *gp = (uint32_t *)(uintptr_t)getppid; printf("getppid@%p insns %08x %08x %08x %08x\n", gp, gp[0], gp[1], gp[2], gp[3]);
  printf("before: victim(1)=%d getppid=%d\n", victim(1), getppid());
  hooks[nhooks++] = (struct hk){ (uint64_t)victim, (uint64_t)victim_repl };
  int sig_ok = gp[0] == 0xd28004f0; getppid_cont = (uint64_t)gp + 4;
  if (sig_ok) hooks[nhooks++] = (struct hk){ (uint64_t)gp, (uint64_t)getppid_repl }; else printf("getppid signature mismatch -> skip\n");
  // task-level debug state (inherited by new threads?) + current thread
  arm_debug_state64_t d; memset(&d, 0, sizeof d); d.__bvr[0] = (uint64_t)victim; d.__bcr[0] = 0x1e5; if (sig_ok) { d.__bvr[1] = (uint64_t)gp; d.__bcr[1] = 0x1e5; }
  printf("task_set_state(DEBUG) kr=%d\n", task_set_state(mach_task_self(), ARM_DEBUG_STATE64, (thread_state_t)&d, ARM_DEBUG_STATE64_COUNT));
  thread_t me = mach_thread_self(); printf("thread_set_state slot0 kr=%d slot1 kr=%d\n", set_bp(me, 0, (uint64_t)victim), sig_ok ? set_bp(me, 1, (uint64_t)gp) : -1);
  printf("(a) HW bp own fn: victim(1)=%d (expect 1002)\n", victim(1));
  int p = getppid(); printf("(b) HW bp cache getppid: getppid=%d hits=%d\n", p, getppid_hits);
  pthread_t c; pthread_create(&c, 0, child, 0); pthread_join(c, 0);
  // (d) software brk written into own __TEXT via VM_PROT_COPY
  vm_address_t pg = (vm_address_t)vict2 & ~(vm_page_size - 1);
  kern_return_t kr = vm_protect(mach_task_self(), pg, vm_page_size, 0, VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
  if (!kr) { *(uint32_t *)vict2 = 0xd4200020; /* brk #1 */ kr = vm_protect(mach_task_self(), pg, vm_page_size, 0, VM_PROT_READ | VM_PROT_EXECUTE); sys_icache_invalidate((void *)vict2, 4); }
  hooks[nhooks++] = (struct hk){ (uint64_t)vict2, (uint64_t)vict2_repl };
  printf("(d) brk via COPY write kr=%d: vict2(2)=%d (expect -7)\n", kr, vict2(2));
  printf("exceptions seen=%d unknown=%d\n", exc_seen, exc_unknown);
  return 0;
}
