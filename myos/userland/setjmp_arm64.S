/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * setjmp/longjmp for the ARM64 build of msvcrt/ucrtbase (Windows ARM64 ABI).
 * jmp_buf layout (needs >= 192 bytes; MSVC's _JBLEN is 24 * 16 bytes):
 *   [0]   x19 .. [9] x28   callee-saved GPRs
 *   [10]  x29 (fp)   [11] x30 (lr = return address)   [12] sp
 *   [13]  reserved
 *   [14..21] d8 .. d15    callee-saved FP registers
 */
    .text
    .globl setjmp
    .globl _setjmp
    .p2align 2
setjmp:
_setjmp:
    stp     x19, x20, [x0, #0]
    stp     x21, x22, [x0, #16]
    stp     x23, x24, [x0, #32]
    stp     x25, x26, [x0, #48]
    stp     x27, x28, [x0, #64]
    stp     x29, x30, [x0, #80]
    mov     x9, sp
    str     x9, [x0, #96]
    stp     d8, d9, [x0, #112]
    stp     d10, d11, [x0, #128]
    stp     d12, d13, [x0, #144]
    stp     d14, d15, [x0, #160]
    mov     w0, #0
    ret

    .globl longjmp
    .p2align 2
longjmp:
    ldp     x19, x20, [x0, #0]
    ldp     x21, x22, [x0, #16]
    ldp     x23, x24, [x0, #32]
    ldp     x25, x26, [x0, #48]
    ldp     x27, x28, [x0, #64]
    ldp     x29, x30, [x0, #80]
    ldr     x9, [x0, #96]
    mov     sp, x9
    ldp     d8, d9, [x0, #112]
    ldp     d10, d11, [x0, #128]
    ldp     d12, d13, [x0, #144]
    ldp     d14, d15, [x0, #160]
    cmp     w1, #0
    csinc   w0, w1, wzr, ne        /* return value, at least 1 */
    ret
