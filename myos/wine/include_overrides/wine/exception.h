/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* wine/exception.h - MyOS Wine exception bridge.
 *
 * MyOS dispatches CPU faults to ntdll's KiUserExceptionDispatcher.  The local
 * ntdll backend exposes a per-thread setjmp target so Wine's defensive
 * __TRY/__EXCEPT blocks can catch faults just like they do on upstream Wine.
 */
#ifndef __WINE_WINE_EXCEPTION_H
#define __WINE_WINE_EXCEPTION_H

#include <windef.h>
#include <winternl.h>
#include <setjmp.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NTSYSAPI
#define NTSYSAPI
#endif

NTSYSAPI void ntdll_set_exception_jmp_buf( jmp_buf jmp );
NTSYSAPI DWORD ntdll_get_exception_jmp_code(void);
NTSYSAPI PEXCEPTION_POINTERS ntdll_get_exception_jmp_pointers(void);

/* ARM64EC: ntdll's _setjmp unwinds a frame, and the unwinder has try blocks of its own;
 * a self-contained setjmp is used there (ntdll_myos/arm64ec_setjmp.c) */
#ifndef MYOS_TRY_SETJMP
#ifdef __arm64ec__
extern int myos_ec_setjmpex( void *buf, void *frame ) __attribute__((returns_twice));
#define MYOS_TRY_SETJMP(b) myos_ec_setjmpex( (b), 0 )
#else
#define MYOS_TRY_SETJMP(b) _setjmp( b )
#endif
#endif

#ifdef __TRY
#undef __TRY
#endif
#ifdef __EXCEPT
#undef __EXCEPT
#endif
#ifdef __EXCEPT_CTX
#undef __EXCEPT_CTX
#endif
#ifdef __EXCEPT_PAGE_FAULT
#undef __EXCEPT_PAGE_FAULT
#endif
#ifdef __EXCEPT_ALL
#undef __EXCEPT_ALL
#endif
#ifdef __FINALLY
#undef __FINALLY
#endif
#ifdef __FINALLY_CTX
#undef __FINALLY_CTX
#endif
#ifdef __ENDTRY
#undef __ENDTRY
#endif

#define __TRY \
    do { jmp_buf __jmp; int __first = 1; for (;;) if (!__first) { do {

#define __EXCEPT(func) \
    } while (0); ntdll_set_exception_jmp_buf( NULL ); break; } else { \
        if (MYOS_TRY_SETJMP( __jmp )) { do {

#define __EXCEPT_CTX(func, ctx) __EXCEPT(func)
#define __EXCEPT_PAGE_FAULT __EXCEPT(NULL)
#define __EXCEPT_ALL __EXCEPT(NULL)

#define __ENDTRY \
    } while (0); break; } ntdll_set_exception_jmp_buf( __jmp ); __first = 0; } } while (0);

#define __FINALLY(func) \
    } while (0); ntdll_set_exception_jmp_buf( NULL ); (func)(1); break; } else { \
        if (MYOS_TRY_SETJMP( __jmp )) { ntdll_set_exception_jmp_buf( NULL ); (func)(0); break; } \
        ntdll_set_exception_jmp_buf( __jmp ); __first = 0; } } while (0); if (0) {

#define __FINALLY_CTX(func, ctx) \
    } while (0); ntdll_set_exception_jmp_buf( NULL ); (func)(1, ctx); break; } else { \
        if (MYOS_TRY_SETJMP( __jmp )) { ntdll_set_exception_jmp_buf( NULL ); (func)(0, ctx); break; } \
        ntdll_set_exception_jmp_buf( __jmp ); __first = 0; } } while (0); if (0) {

#define GetExceptionInformation() ntdll_get_exception_jmp_pointers()
#define GetExceptionCode()        ntdll_get_exception_jmp_code()
#define AbnormalTermination()     (0)

static inline EXCEPTION_REGISTRATION_RECORD *__wine_push_frame(EXCEPTION_REGISTRATION_RECORD *frame)
{
    (void)frame;
    return (EXCEPTION_REGISTRATION_RECORD *)0;
}

static inline EXCEPTION_REGISTRATION_RECORD *__wine_pop_frame(EXCEPTION_REGISTRATION_RECORD *frame)
{
    (void)frame;
    return (EXCEPTION_REGISTRATION_RECORD *)0;
}

static inline EXCEPTION_REGISTRATION_RECORD *__wine_get_frame(void)
{
    return (EXCEPTION_REGISTRATION_RECORD *)0;
}

#ifdef __cplusplus
}
#endif

#endif /* __WINE_WINE_EXCEPTION_H */
