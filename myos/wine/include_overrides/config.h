/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* config.h — Wine configuration override for MyOS
 *
 * Wine's configure script generates this for Linux builds.
 * For MyOS, we define only the minimum needed to compile Wine PE DLLs.
 */
#ifndef __WINE_CONFIG_H
#define __WINE_CONFIG_H

/* We're building Wine DLLs as PE (not ELF) */
#define __WINE_PE_BUILD 1

/* Target architecture */
#ifndef __x86_64__
#if !defined(__aarch64__) && !defined(__x86_64__)
#define __x86_64__ 1
#endif
#endif

/* 64-bit Windows */
#ifndef _WIN64
#define _WIN64 1
#endif

/* No Unix library support on MyOS */
/* #undef HAVE_UNIXLIB */

/* No Wine server — MyOS kernel handles everything */
/* #undef HAVE_WINE_SERVER */

/* Standard sizes */
#define SIZEOF_LONG 4
#define SIZEOF_LONG_LONG 8

#endif /* __WINE_CONFIG_H */
