/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal stdarg.h using compiler builtins */
#ifndef _WINE_CRT_STDARG_H
#define _WINE_CRT_STDARG_H

typedef __builtin_va_list va_list;
#define va_start(ap, param) __builtin_va_start(ap, param)
#define va_end(ap)          __builtin_va_end(ap)
#define va_arg(ap, type)    __builtin_va_arg(ap, type)
#define va_copy(dst, src)   __builtin_va_copy(dst, src)

/* Wine compatibility */
typedef va_list __ms_va_list;
#define __ms_va_start(ap, param) va_start(ap, param)
#define __ms_va_end(ap)          va_end(ap)
#define __ms_va_arg(ap, type)    va_arg(ap, type)
#define __ms_va_copy(dst, src)   va_copy(dst, src)

#endif /* _WINE_CRT_STDARG_H */
