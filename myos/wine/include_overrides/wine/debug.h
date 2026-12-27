/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* wine/debug.h — Wine debug infrastructure for MyOS
 *
 * Provides the complete Wine debug channel structures and macros.
 * Debug output is suppressed by default for performance.
 * The actual __wine_dbg_* functions are provided by Wine's thread.c.
 */
#ifndef __WINE_WINE_DEBUG_H
#define __WINE_WINE_DEBUG_H

#include <stdarg.h>
#include <stdint.h>

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 1
#endif

/* Debug class enum — must match Wine exactly */
enum __wine_debug_class
{
    __WINE_DBCL_FIXME,
    __WINE_DBCL_ERR,
    __WINE_DBCL_WARN,
    __WINE_DBCL_TRACE,
    __WINE_DBCL_INIT = 7  /* channel has been initialized */
};

/* Debug channel — must have flags field for thread.c */
struct __wine_debug_channel
{
    unsigned char flags;
    char name[15];
};

/* Declare a debug channel */
#define WINE_DEFAULT_DEBUG_CHANNEL(ch) \
    static struct __wine_debug_channel __wine_dbch_##ch \
        __attribute__((used)) = { (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_ERR), #ch }

#define WINE_DECLARE_DEBUG_CHANNEL(ch) \
    static struct __wine_debug_channel __wine_dbch_##ch \
        __attribute__((used)) = { (1 << __WINE_DBCL_FIXME) | (1 << __WINE_DBCL_ERR), #ch }

/* Debug functions — provided by Wine's thread.c */
extern unsigned char __cdecl __wine_dbg_get_channel_flags( struct __wine_debug_channel *channel );
extern const char * __cdecl __wine_dbg_strdup( const char *str );
extern int __cdecl __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel,
                                       const char *function );
extern int __cdecl __wine_dbg_output( const char *str );

/* Forward: _myos_dbgprint avoids type conflicts with winternl.h's DbgPrint
 * (NTSTATUS is 'long' in ntdll builds but 'int' in win32u builds). */
extern int __cdecl _myos_dbgprint( const char *fmt, ... );
extern int __cdecl _myos_errprint( const char *fmt, ... );

/* TRACE — most verbose, disabled by default */
#define TRACE(fmt, ...)         do { (void)(fmt); } while(0)
#define TRACE_(ch)              TRACE

/* WARN — warnings, enabled for debugging */
#if MYOS_WINE_DEBUG
#define WARN(fmt, ...)          do { _myos_dbgprint("warn: "); _myos_dbgprint(fmt, ##__VA_ARGS__); } while(0)
#else
#define WARN(fmt, ...)          do { (void)(fmt); } while(0)
#endif
#define WARN_(ch)               WARN

/* FIXME — known missing functionality */
#if MYOS_WINE_DEBUG
#define FIXME(fmt, ...)         do { _myos_dbgprint("fixme: "); _myos_dbgprint(fmt, ##__VA_ARGS__); } while(0)
#else
#define FIXME(fmt, ...)         do { (void)(fmt); } while(0)
#endif
#define FIXME_(ch)              FIXME

/* ERR — Wine debug errors; explicit fatal MyOS prints stay outside this macro. */
#if MYOS_WINE_DEBUG
#define ERR(fmt, ...)           do { _myos_errprint("err: "); _myos_errprint(fmt, ##__VA_ARGS__); } while(0)
#else
#define ERR(fmt, ...)           do { (void)(fmt); } while(0)
#endif
#define ERR_(ch)                ERR

/* MESSAGE — user-visible messages (errors, warnings) */
#if MYOS_WINE_DEBUG
#define MESSAGE(fmt, ...)       do { _myos_dbgprint(fmt, ##__VA_ARGS__); } while(0)
#else
#define MESSAGE(fmt, ...)       do { (void)(fmt); } while(0)
#endif
#define WINE_MESSAGE            MESSAGE

/* Debug string helpers */
static inline const char *wine_dbgstr_a(const char *s) { return s ? s : "(null)"; }
static inline const char *wine_dbgstr_w(const uint16_t *s) {
    (void)s;
    return "(wstr)";
}
static inline const char *wine_dbgstr_guid(const void *guid) {
    (void)guid;
    return "(guid)";
}
static inline const char *wine_dbgstr_longlong(unsigned long long val) {
    (void)val;
    return "(ll)";
}
static inline const char *wine_dbgstr_rect(const void *rect) {
    (void)rect;
    return "(rect)";
}
static inline const char *wine_dbgstr_point(const void *point) {
    (void)point;
    return "(point)";
}
static inline const char *debugstr_a(const char *s) { return wine_dbgstr_a(s); }
static inline const char *debugstr_w(const uint16_t *s) { return wine_dbgstr_w(s); }
static inline const char *debugstr_guid(const void *g) { return wine_dbgstr_guid(g); }

/* Wine-internal debug helpers */
#define WINE_TRACE_ON(ch)   0
#define WINE_WARN_ON(ch)    (MYOS_WINE_DEBUG ? 1 : 0)
#define WINE_FIXME_ON(ch)   (MYOS_WINE_DEBUG ? 1 : 0)
#define WINE_ERR_ON(ch)     (MYOS_WINE_DEBUG ? 1 : 0)
#define TRACE_ON(ch)        0
#define WARN_ON(ch)         (MYOS_WINE_DEBUG ? 1 : 0)
#define FIXME_ON(ch)        (MYOS_WINE_DEBUG ? 1 : 0)
#define ERR_ON(ch)          (MYOS_WINE_DEBUG ? 1 : 0)

/* wine_dbg_sprintf — returns static buffer with formatted string */
static inline const char *wine_dbg_sprintf(const char *fmt, ...) {
    (void)fmt;
    return "(dbg)";
}

static inline const char *debugstr_an(const char *s, int n) {
    (void)s; (void)n;
    return "(str)";
}

static inline const char *debugstr_wn(const uint16_t *s, int n) {
    (void)s; (void)n;
    return "(wstr)";
}

#endif /* __WINE_WINE_DEBUG_H */
