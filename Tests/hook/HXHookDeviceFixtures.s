// Device-only fixtures: 32 tiny functions hammered by threads while they are
// hooked, a table of them, and a patch target for MSHookMemory.
.text
.p2align 2

.macro SPIN n
.globl _fx_spin_\n
_fx_spin_\n:
    add x0, x0, #1
    add x0, x0, #1
    add x0, x0, #1
    add x0, x0, #1
    ret
.endm

.irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
SPIN \i
.endr

// read(fd, buf, n) as a raw syscall: a thread blocked here has its saved PC
// at word 2, inside the 16 bytes a 4-word hook overwrites.
.globl _fx_sleep
_fx_sleep:
    mov x16, #3
    svc #0x80
    nop
    nop
    ret

// Not hooked: the leaf the frame-chain case blocks in.
.globl _fx_sleep_leaf
_fx_sleep_leaf:
    mov x16, #3
    svc #0x80
    ret

.globl _fx_park_frame
_fx_park_frame:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _fx_sleep_leaf
    ldp x29, x30, [sp], #16
    ret

// A thread blocked below this has return address _fx_callpark+12 saved in
// _fx_park_frame's frame record: inside the patched bytes.
.globl _fx_callpark
_fx_callpark:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _fx_park_frame
    ldp x29, x30, [sp], #16
    ret

.globl _fx_seven
_fx_seven:
    mov x0, #7
    ret

.section __DATA,__const
.p2align 3
.globl _fx_spin_table
_fx_spin_table:
.irp i, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    .quad _fx_spin_\i
.endr
