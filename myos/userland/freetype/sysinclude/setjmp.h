/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef _SETJMP_H_SHIM
#define _SETJMP_H_SHIM

/* Minimal jmp_buf for freestanding environment.
 * FreeType only references jmp_buf type in ftstdlib.h but never
 * actually calls setjmp/longjmp in release mode (no PNG, no debug). */
typedef long jmp_buf[16];

static inline int  setjmp(jmp_buf env)           { (void)env; return 0; }
static inline void longjmp(jmp_buf env, int val)  { (void)env; (void)val; }

#endif
