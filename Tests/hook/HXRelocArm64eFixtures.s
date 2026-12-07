// arm64e (PAC) fixture functions for the host relocator test. Assembled ONLY
// with -arch arm64e (they use pacibsp/autibsp/retab/braa, which are illegal on
// a non-PAC core, so they are kept out of the shared arm64 device fixtures).
//
// Every fixture takes x0 and returns x0. Each has a real pointer-authentication
// prologue so the relocator is exercised against instructions a compiler emits
// for arm64e functions. The comment on each says how many leading instructions
// the host test relocates.
.text
.p2align 2

// Leaf signed with the B key, ending in RETAB (a terminator). Relocate 3.
.globl _ae_retab
_ae_retab:
    pacibsp
    add x0, x0, #9
    retab

// Sign on entry, authenticate before a plain RET. Relocate 4. Exercises both
// PACIBSP and AUTIBSP being copied verbatim into the trampoline.
.globl _ae_autibsp
_ae_autibsp:
    pacibsp
    add x0, x0, #13
    autibsp
    ret

// Realistic non-leaf: PACIBSP, frame save, call, epilogue, RETAB. Relocate the
// first 4 (pacibsp, stp, mov, bl) and tail-jump back into the body. Checks that
// a signed return address spilled to the stack by the relocated prologue is
// authenticated correctly by the original epilogue (same SP, same key).
.globl _ae_nonleaf
_ae_nonleaf:
    pacibsp
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    bl  _ae_helper
    add x0, x0, #7
    ldp x29, x30, [sp], #16
    retab

.globl _ae_helper
_ae_helper:
    add x0, x0, #100
    ret

// ADRP (relocated) materialises a code pointer, PACIA signs it, BRAA
// authenticates it and tail-branches. Relocate all 4 (BRAA is the terminator).
// Verifies ADRP relocation feeding a PAC sign/auth pair, and BRAA treated as a
// no-fall-through terminator and copied verbatim.
.globl _ae_braa
_ae_braa:
    adrp x16, _ae_braa_target@PAGE
    add  x16, x16, _ae_braa_target@PAGEOFF
    pacia x16, sp
    braa  x16, sp

.globl _ae_braa_target
_ae_braa_target:
    add x0, x0, #11
    ret
