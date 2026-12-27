/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Forced include of the Wine-side ntdll / win32u sources in an ARM64EC build (wine/Makefile).
 *
 * Functions these sources call without a declaration in the MyOS build.  A call without a
 * prototype is a non-variadic call; an ARM64EC variadic function takes its stack arguments
 * through x4 / x5 and stores the register arguments below x4, so such a call writes through
 * a stray pointer.  Undeclared calls are errors in this build; the prototypes follow the
 * definitions (printf.c, ntdll_myos_wine_shim.c). */
#ifndef MYOS_ARM64EC_WINE_DECLS_H
#define MYOS_ARM64EC_WINE_DECLS_H
#if defined(__arm64ec__) && !defined(__ASSEMBLER__)
int sprintf(char *str, const char *format, ...);
int snprintf(char *str, unsigned long long len, const char *format, ...);
int swprintf(unsigned short *str, unsigned long long size, const unsigned short *format, ...);
int _snwprintf_s(unsigned short *str, unsigned long long size, unsigned long long len, const unsigned short *format, ...);
int wcsnicmp(const unsigned short *s1, const unsigned short *s2, unsigned long long n);
int __stdcall __wine_dbg_write(const char *str, unsigned int len);
unsigned int __popcnt(unsigned int value);
char *strdup(const char *s);
int open(const char *path, int flags, ...);
int sscanf(const char *str, const char *format, ...);
int _snprintf(char *str, unsigned long long len, const char *format, ...);
int _stricmp(const char *a, const char *b);
#endif
#endif
