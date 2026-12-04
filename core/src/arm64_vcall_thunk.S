#if defined(__aarch64__)
#if defined(__APPLE__)
#define ARK_SYM(name) _##name
#else
#define ARK_SYM(name) name
#endif

.text
.p2align 2
.globl ARK_SYM(ark_vcall_thunks_begin)
#if !defined(__APPLE__)
.hidden ARK_SYM(ark_vcall_thunks_begin)
.hidden ARK_SYM(ark_vcall_route)
#endif
ARK_SYM(ark_vcall_thunks_begin):
.set slot, 0
.rept 256
    hint #34 // BTI c
    mov x17, #slot
    b .Lroute
    .set slot, slot + 1
.endr

.Lroute:
.cfi_startproc
    sub sp, sp, #208
.cfi_def_cfa_offset 208
    str x30, [sp, #192]
.cfi_offset 30, -16
    stp x0, x1, [sp, #0]
    stp x2, x3, [sp, #16]
    stp x4, x5, [sp, #32]
    stp x6, x7, [sp, #48]
    stp d0, d1, [sp, #64]
    stp d2, d3, [sp, #80]
    stp d4, d5, [sp, #96]
    stp d6, d7, [sp, #112]
    str x8, [sp, #128]
    stp xzr, xzr, [sp, #136]
    stp xzr, xzr, [sp, #152]
    stp xzr, xzr, [sp, #168]
    mov x1, x17
    mov x2, sp
    bl ARK_SYM(ark_vcall_route)
    mov x16, x0
    cbz x16, .Lcancel

    ldr x30, [sp, #192]
    ldp x0, x1, [sp, #0]
    ldp x2, x3, [sp, #16]
    ldp x4, x5, [sp, #32]
    ldp x6, x7, [sp, #48]
    ldp d0, d1, [sp, #64]
    ldp d2, d3, [sp, #80]
    ldp d4, d5, [sp, #96]
    ldp d6, d7, [sp, #112]
    ldr x8, [sp, #128]
    add sp, sp, #208
    br x16

.Lcancel:
    ldr x30, [sp, #192]
    ldp x0, x1, [sp, #136]
    ldp d0, d1, [sp, #152]
    ldp d2, d3, [sp, #168]
    add sp, sp, #208
    ret
.cfi_endproc

#if !defined(__APPLE__)
.section .note.GNU-stack,"",%progbits
#endif
#endif
