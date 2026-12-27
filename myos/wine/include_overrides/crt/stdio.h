/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal stdio.h for compiling Wine ntdll PE sources.
 * Declarations only — no inline definitions that conflict with Wine's CRT. */
#ifndef _WINE_CRT_STDIO_H
#define _WINE_CRT_STDIO_H

#include <stdarg.h>
#include <stddef.h>

#ifndef _FILE_DEFINED
#define _FILE_DEFINED
typedef struct _iobuf { char *_ptr; } FILE;
#endif

#ifndef EOF
#define EOF (-1)
#endif

#ifndef BUFSIZ
#define BUFSIZ 512
#endif

#ifndef NULL
#define NULL ((void*)0)
#endif

/* Only declare — implementations in win32u_stubs.c */
int sprintf(char *, const char *, ...);
int vsprintf(char *, const char *, va_list);
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
int _vsnprintf(char *, size_t, const char *, va_list);
int _snprintf(char *, size_t, const char *, ...);
int _vsnwprintf(wchar_t *, size_t, const wchar_t *, va_list);
int _snwprintf(wchar_t *, size_t, const wchar_t *, ...);
int swprintf(wchar_t *, size_t, const wchar_t *, ...);
int sscanf(const char *, const char *, ...);

#endif /* _WINE_CRT_STDIO_H */
