/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef _SETJMP_H_SHIM
#define _SETJMP_H_SHIM

/* FreeType jumps in earnest: a big letter with many edges overflows the pool of its smooth renderer, which then starts again with half the width, and a damaged
 * character table is refused that way.  Until 2026-12-29 these were empty functions ("never called"): the renderer went on behind the end of its pool and wrote over
 * the stack and over other memory (WhatsApp at 150 % on the Latitude; test: build/freetype_host).  The real ones: userland/setjmp.S, setjmp_arm64.S,
 * wine/ntdll_myos/arm64ec_setjmp.c. */
typedef unsigned long long jmp_buf[32];          /* 240 bytes on x86-64, 176 on ARM64, 192 on ARM64EC */

#ifdef __arm64ec__
int  myos_ec_setjmpex(void *buf, void *frame) __attribute__((returns_twice));
void myos_ec_longjmp(void *buf, int val) __attribute__((noreturn));
#define setjmp(env)       myos_ec_setjmpex((env), 0)
#define longjmp(env, val) myos_ec_longjmp((env), (val))
#else
int  setjmp(jmp_buf env) __attribute__((returns_twice));
void longjmp(jmp_buf env, int val) __attribute__((noreturn));
#endif

#endif
