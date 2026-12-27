/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal setjmp.h for compiling Wine ntdll PE sources (signal_x86_64.c / signal_arm64.c). */
#ifndef _WINE_CRT_SETJMP_H
#define _WINE_CRT_SETJMP_H

#include <stddef.h>

/* ARM64EC code uses the x86-64 jump buffer (ntdll's setjmp functions fill that layout), also
 * in the files that are compiled as if for ARM64 (ntdll_myos/arm64ec_prefix.h) */
#if defined(__aarch64__) && !defined(__arm64ec__)
/* _JUMP_BUFFER � Windows ARM64 structure (must match Wine's usage in signal_arm64.c) */
typedef struct __attribute__((aligned(16))) _JUMP_BUFFER {
    unsigned long long Frame;
    unsigned long long Reserved;
#if defined(X19)   /* kbd.h (win32u) defines X19..X28 as scancode macros */
    unsigned long long Xs[10];
#else
    unsigned long long X19, X20, X21, X22, X23, X24, X25, X26, X27, X28;
#endif
    unsigned long long Fp;
    unsigned long long Lr;
    unsigned long long Sp;
    unsigned long      Fpcr;
    unsigned long      Fpsr;
    double             D[8];
} _JUMP_BUFFER;
#else
/* _JUMP_BUFFER — Windows x86_64 structure (must match Wine's usage in signal_x86_64.c) */
typedef struct __attribute__((aligned(16))) _JUMP_BUFFER {
    unsigned long long Frame;
    unsigned long long Rbx;
    unsigned long long Rsp;
    unsigned long long Rbp;
    unsigned long long Rsi;
    unsigned long long Rdi;
    unsigned long long R12;
    unsigned long long R13;
    unsigned long long R14;
    unsigned long long R15;
    unsigned long long Rip;
    unsigned long      MxCsr;
    unsigned short     FpCsr;
    unsigned short     Spare;
    /* XMM6 through XMM15 (10 × 128 bits = 160 bytes) */
    struct { unsigned long long Low; long long High; } Xmm6;
    struct { unsigned long long Low; long long High; } Xmm7;
    struct { unsigned long long Low; long long High; } Xmm8;
    struct { unsigned long long Low; long long High; } Xmm9;
    struct { unsigned long long Low; long long High; } Xmm10;
    struct { unsigned long long Low; long long High; } Xmm11;
    struct { unsigned long long Low; long long High; } Xmm12;
    struct { unsigned long long Low; long long High; } Xmm13;
    struct { unsigned long long Low; long long High; } Xmm14;
    struct { unsigned long long Low; long long High; } Xmm15;
} _JUMP_BUFFER;
#endif

typedef _JUMP_BUFFER jmp_buf[1];

int  _setjmp(jmp_buf) __attribute__((returns_twice));
int  setjmp(jmp_buf) __attribute__((returns_twice));
void longjmp(jmp_buf, int) __attribute__((noreturn));

/* _setjmpex — used by Wine's NTDLL__setjmpex */
int  _setjmpex(jmp_buf, void *) __attribute__((returns_twice));

#endif /* _WINE_CRT_SETJMP_H */
