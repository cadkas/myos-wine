/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Forced include of the MyOS backend files in an ARM64EC build (wine/Makefile ARCH=arm64ec).
 *
 * ARM64EC code is ARM64 machine code with the x86-64 calling convention and x86-64 data
 * layouts; the compiler therefore defines __x86_64__ (and __arm64ec__), not __aarch64__.
 * The backend chooses its machine code - inline assembly, system call thunks, TEB register,
 * counters - by __x86_64__ / __aarch64__, so for these files the instruction set decides:
 * they see __aarch64__.  Code that depends on the *data* view of the process (CONTEXT is the
 * x86-64 one, the image machine is AMD64) must test MYOS_ARM64EC first. */
#ifndef MYOS_ARM64EC_PREFIX_H
#define MYOS_ARM64EC_PREFIX_H
#ifdef __arm64ec__
#ifndef MYOS_ARM64EC
#define MYOS_ARM64EC 1
#endif
#undef __x86_64__
#undef __x86_64
#undef __amd64__
#undef __amd64
#ifndef __aarch64__
#define __aarch64__ 1
#endif
/* the backend's own jump buffers (exception jump slots, callback frames): see arm64ec_setjmp.c */
#define NTDLL__setjmpex myos_ec_setjmpex
#define NTDLL_longjmp myos_ec_longjmp
/* A call without a declaration passes its arguments like a non-variadic call.  On x86-64 and
 * ARM64 that happens to work for the printf family; an ARM64EC variadic function takes the
 * stack arguments through x4 / x5 and stores its register arguments below x4 - a call like
 * that writes through a stray pointer.  Undeclared calls are errors in this build (wine/Makefile);
 * these are the functions the backend used without a prototype. */
#if !defined(__ASSEMBLER__) && !defined(MYOS_EC_NO_BACKEND_DECLS)
int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
int _snprintf(char *buf, unsigned long long size, const char *fmt, ...);
int _stricmp(const char *a, const char *b);
int memcmp(const void *a, const void *b, unsigned long long n);
unsigned long __stdcall NtGetTickCount(void);
#endif
#endif
#endif
