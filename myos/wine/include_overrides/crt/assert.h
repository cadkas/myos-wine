/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal assert.h for Wine ntdll PE sources. */
#ifndef _WINE_CRT_ASSERT_H
#define _WINE_CRT_ASSERT_H

extern void __cdecl myos_assert_fail(const char *expr, const char *file, int line);

#ifdef NDEBUG
#define assert(expr) ((void)0)
#else
#define assert(expr) ((expr) ? (void)0 : myos_assert_fail(#expr, __FILE__, __LINE__))
#endif

#endif /* _WINE_CRT_ASSERT_H */
