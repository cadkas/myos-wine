/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* wine/unixlib.h - MyOS PE-side unixlib shim
 *
 * Wine PE DLLs normally dispatch into a sibling Unix .so through the
 * unixlib trampoline. On MyOS we keep both sides in the same PE image and
 * dispatch directly into the generated __wine_unix_call_funcs[] table.
 */
#ifndef __WINE_WINE_UNIXLIB_H
#define __WINE_WINE_UNIXLIB_H

#include "winternl.h"

/* MyOS: provided by win32u_myos/win32u_stubs.c (Wine declares them in wine/unixlib.h);
 * without a prototype ARM64 truncates the returned pointer to 32 bits */
const WCHAR *ntdll_get_build_dir(void);
const WCHAR *ntdll_get_data_dir(void);

typedef UINT64 unixlib_handle_t;
typedef UINT64 unixlib_module_t;
typedef NTSTATUS (*unixlib_entry_t)( void *args );

extern const unixlib_entry_t __wine_unix_call_funcs[];
extern const unixlib_entry_t __wine_unix_call_wow64_funcs[];

/* The setjmp of the try blocks below.  ARM64EC: ntdll's _setjmp is the one x86-64 programs call
 * (it unwinds a frame); modules built by wine/Makefile use the self-contained one of
 * ntdll_myos/arm64ec_setjmp.c, like include_overrides/wine/exception.h does. */
#ifndef MYOS_TRY_SETJMP
#ifdef __arm64ec__
extern int myos_ec_setjmpex( void *buf, void *frame ) __attribute__((returns_twice));
#define MYOS_TRY_SETJMP(b) myos_ec_setjmpex( (b), 0 )
#else
#define MYOS_TRY_SETJMP(b) _setjmp( b )
#endif
#endif

#ifdef WINE_UNIX_LIB

#ifndef W32KAPI
#define W32KAPI
#endif

#ifndef NTSYSAPI
#define NTSYSAPI
#endif

#ifdef __WINESRC__
#include <setjmp.h>

NTSYSAPI void ntdll_set_exception_jmp_buf( jmp_buf jmp );

#define __TRY \
    do { jmp_buf __jmp; int __first = 1; for (;;) if (!__first) { do {
#define __EXCEPT \
    } while (0); ntdll_set_exception_jmp_buf( NULL ); break; } else { \
        if (MYOS_TRY_SETJMP( __jmp )) { do {
#define __EXCEPT_PAGE_FAULT __EXCEPT
#define __EXCEPT_ALL __EXCEPT
#define __FINALLY(func) } (func)(1); if (0) {
#define __FINALLY_CTX(func, ctx) } (func)(1, ctx); if (0) {
#define __ENDTRY \
    } while (0); break; } ntdll_set_exception_jmp_buf( __jmp ); __first = 0; } } while (0);
#endif

#else  /* WINE_UNIX_LIB */

static inline NTSTATUS __wine_init_unix_call(void)
{
    return 0;
}

static inline NTSTATUS __wine_unix_call( unixlib_handle_t handle, unsigned int code, void *args )
{
    (void)handle;
    return __wine_unix_call_funcs[code]( args );
}

#define WINE_UNIX_CALL(code,args) __wine_unix_call( 0, (code), (args) )

/* Exception handling for PE-side code that uses the unixlib helpers. */
#ifndef __TRY
#include <setjmp.h>
#ifndef NTSYSAPI
#define NTSYSAPI
#endif
NTSYSAPI void ntdll_set_exception_jmp_buf( jmp_buf jmp );

#define __TRY \
    do { jmp_buf __jmp; int __first = 1; for (;;) if (!__first) { do {
#define __EXCEPT \
    } while (0); ntdll_set_exception_jmp_buf( NULL ); break; } else { \
        if (MYOS_TRY_SETJMP( __jmp )) { do {
#define __EXCEPT_PAGE_FAULT __EXCEPT
#define __EXCEPT_ALL __EXCEPT
#define __FINALLY(func) } (func)(1); if (0) {
#define __FINALLY_CTX(func, ctx) } (func)(1, ctx); if (0) {
#define __ENDTRY \
    } while (0); break; } ntdll_set_exception_jmp_buf( __jmp ); __first = 0; } } while (0);
#endif

#ifndef W32KAPI
#define W32KAPI
#endif

#ifndef NTSYSAPI
#define NTSYSAPI
#endif

#endif /* WINE_UNIX_LIB */

#endif /* __WINE_WINE_UNIXLIB_H */
