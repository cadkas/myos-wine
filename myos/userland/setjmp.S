/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * setjmp.S - setjmp/longjmp for x86_64 Windows ABI (MinGW PE64)
 *
 * jmp_buf layout (240 bytes):
 *   [  0] RBX
 *   [  8] RBP
 *   [ 16] RDI
 *   [ 24] RSI
 *   [ 32] RSP
 *   [ 40] R12
 *   [ 48] R13
 *   [ 56] R14
 *   [ 64] R15
 *   [ 72] RIP (return address)
 *   [ 80] XMM6  (16 bytes)
 *   [ 96] XMM7  (16 bytes)
 *   [112] XMM8  (16 bytes)
 *   [128] XMM9  (16 bytes)
 *   [144] XMM10 (16 bytes)
 *   [160] XMM11 (16 bytes)
 *   [176] XMM12 (16 bytes)
 *   [192] XMM13 (16 bytes)
 *   [208] XMM14 (16 bytes)
 *   [224] XMM15 (16 bytes)
 *
 * Windows x64 ABI: RCX = first argument (jmp_buf pointer)
 *                  RDX = second argument (val for longjmp)
 */

    .text

    .globl setjmp
    .def   setjmp; .scl 2; .type 32; .endef
setjmp:
    /* RCX = jmp_buf pointer */
    movq    %rbx,    0(%rcx)
    movq    %rbp,    8(%rcx)
    movq    %rdi,   16(%rcx)
    movq    %rsi,   24(%rcx)
    /* Save RSP as it will be after we return (pop return address) */
    leaq    8(%rsp), %rax
    movq    %rax,   32(%rcx)
    movq    %r12,   40(%rcx)
    movq    %r13,   48(%rcx)
    movq    %r14,   56(%rcx)
    movq    %r15,   64(%rcx)
    /* Save return address */
    movq    (%rsp),  %rax
    movq    %rax,   72(%rcx)
    /* Save XMM6-XMM15 (callee-saved on Windows x64) */
    movdqu  %xmm6,   80(%rcx)
    movdqu  %xmm7,   96(%rcx)
    movdqu  %xmm8,  112(%rcx)
    movdqu  %xmm9,  128(%rcx)
    movdqu  %xmm10, 144(%rcx)
    movdqu  %xmm11, 160(%rcx)
    movdqu  %xmm12, 176(%rcx)
    movdqu  %xmm13, 192(%rcx)
    movdqu  %xmm14, 208(%rcx)
    movdqu  %xmm15, 224(%rcx)
    /* Return 0 */
    xorl    %eax, %eax
    ret

    .globl longjmp
    .def   longjmp; .scl 2; .type 32; .endef
longjmp:
    /* RCX = jmp_buf pointer, EDX = return value */
    /* Ensure return value is at least 1 */
    movl    %edx, %eax
    testl   %eax, %eax
    jnz     1f
    movl    $1, %eax
1:
    /* Restore registers */
    movq     0(%rcx), %rbx
    movq     8(%rcx), %rbp
    movq    16(%rcx), %rdi
    movq    24(%rcx), %rsi
    movq    32(%rcx), %rsp
    movq    40(%rcx), %r12
    movq    48(%rcx), %r13
    movq    56(%rcx), %r14
    movq    64(%rcx), %r15
    /* Restore XMM6-XMM15 */
    movdqu   80(%rcx), %xmm6
    movdqu   96(%rcx), %xmm7
    movdqu  112(%rcx), %xmm8
    movdqu  128(%rcx), %xmm9
    movdqu  144(%rcx), %xmm10
    movdqu  160(%rcx), %xmm11
    movdqu  176(%rcx), %xmm12
    movdqu  192(%rcx), %xmm13
    movdqu  208(%rcx), %xmm14
    movdqu  224(%rcx), %xmm15
    /* Jump to saved return address */
    jmpq    *72(%rcx)
