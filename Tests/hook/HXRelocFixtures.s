// Fixture functions with PC-relative instructions in their first words.
// Used by the host relocator tests (relocate + execute) and the device hook
// tests (hook in place). Every fixture takes x0 and returns x0.
.text
.p2align 2

.globl _fx_helper
_fx_helper:
    add x0, x0, #100
    ret

.globl _fx_bl                       // relocate 3: stp, mov, bl
_fx_bl:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl _fx_helper
    add x0, x0, #3
    ldp x29, x30, [sp], #16
    ret

.globl _fx_b                        // relocate 1: b
_fx_b:
    b 1f
    brk #1
1:  add x0, x0, #5
    ret

.globl _fx_bcond                    // relocate 4
_fx_bcond:
    cmp x0, #5
    b.eq 1f
    mov x0, #7
    ret
1:  mov x0, #9
    ret

.globl _fx_cbz
_fx_cbz:
    cbz x0, 1f
    mov x0, #7
    ret
1:  mov x0, #9
    ret

.globl _fx_cbnzw
_fx_cbnzw:
    cbnz w0, 1f
    mov x0, #7
    ret
1:  mov x0, #9
    ret

.globl _fx_tbz
_fx_tbz:
    tbz x0, #3, 1f
    mov x0, #7
    ret
1:  mov x0, #9
    ret

.globl _fx_tbnz40
_fx_tbnz40:
    tbnz x0, #40, 1f
    mov x0, #7
    ret
1:  mov x0, #9
    ret

.globl _fx_adr                      // relocate 3
_fx_adr:
    adr x1, Lfx_adr_data
    ldr x0, [x1]
    ret
    nop
Lfx_adr_data:
    .quad 0x1122334455667788

.globl _fx_adrp                     // relocate 4
_fx_adrp:
    adrp x1, _fx_global@PAGE
    add x1, x1, _fx_global@PAGEOFF
    ldr x0, [x1]
    ret

.globl _fx_ldrx                     // relocate 2
_fx_ldrx:
    ldr x0, Lfx_q
    ret
    nop
    nop
Lfx_q:
    .quad 0x0123456789abcdef

.globl _fx_ldrw
_fx_ldrw:
    ldr w0, Lfx_w
    ret
    nop
    nop
Lfx_w:
    .long 0x89abcdef
    .long 0

.globl _fx_ldrsw
_fx_ldrsw:
    ldrsw x0, Lfx_w2
    ret
    nop
    nop
Lfx_w2:
    .long 0x89abcdef
    .long 0

.globl _fx_ldrq
_fx_ldrq:
    ldr q0, Lfx_q16
    mov x0, v0.d[1]
    ret
    nop
.p2align 4
Lfx_q16:
    .quad 0x1111111111111111
    .quad 0x2222222222222222

.globl _fx_ldrs
_fx_ldrs:
    ldr s0, Lfx_s
    fmov w0, s0
    ret
    nop
Lfx_s:
    .long 0x40490fdb
    .long 0

.globl _fx_ldrd
_fx_ldrd:
    ldr d0, Lfx_d
    fmov x0, d0
    ret
    nop
Lfx_d:
    .quad 0x400921fb54442d18

.globl _fx_prfm
_fx_prfm:
    prfm pldl1keep, Lfx_p
    add x0, x0, #42
    ret
    nop
Lfx_p:
    .quad 0

.globl _fx_ldr_x17                  // uses x17: scratch must be x16
_fx_ldr_x17:
    ldr x17, Lfx_q17
    mov x0, x17
    ret
    nop
Lfx_q17:
    .quad 0x7777777777777777

.globl _fx_inregion                 // literal inside the patched 16 bytes
_fx_inregion:
    ldr x0, 1f
    ret
1:  .quad 0x5555666677778888

.globl _fx_loop                     // branch back into the prologue
_fx_loop:
1:  subs x0, x0, #1
    b.ne 1b
    ret

.globl _fx_inbound                  // later code branches into word 1
_fx_inbound:
    mov x1, #0
1:  add x1, x1, #1
    cmp x1, x0
    b.lt 1b
    mov x0, x1
    ret

.globl _fx_ret_early
_fx_ret_early:
    ret
    nop
    nop
    nop

// Device hook target: TBZ, ADRP and CBZ inside the first 16 bytes.
// Returns (bit2 of x0 ? 1000 : 0) + (x0 == 0 ? 0 : 1) + _fx_global.
.globl _fx_mixed
_fx_mixed:
    mov x9, #0
    tbz x0, #2, 1f
    adrp x10, _fx_global@PAGE
    cbz x0, 2f
    mov x9, #1000
1:  cbz x0, 2f
    add x9, x9, #1
2:  adrp x10, _fx_global@PAGE
    ldr x11, [x10, _fx_global@PAGEOFF]
    add x0, x9, x11
    ret

.data
.p2align 3
.globl _fx_global
_fx_global:
    .quad 0x0abcdef012345678
