/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* dll_debug.h — Comprehensive DLL function tracing for MyOS Win32 DLLs
 *
 * Enable at runtime:  set DLL_DEBUG=1   (in MyOS shell)
 * Output goes to serial COM1 via myos_print().
 *
 * Usage in DLL source files:
 *   #include "dll_debug.h"
 *   K32_API BOOL WriteFile(HANDLE h, ...) {
 *       DBG_ENTER("K32", "WriteFile"); DBG_ARG_HEX("h", h); DBG_END_ARGS();
 *       ...
 *       DBG_RETURN_BOOL(result);
 *       return result;
 *   }
 *
 * Alternatively, use the auto-generated macros from add_dll_debug.py.
 */
#ifndef DLL_DEBUG_H
#define DLL_DEBUG_H

#include "myos.h"
#include <stdint.h>

/* ---- Global debug flag ---- */
static int _dll_dbg = -1; /* -1 = uninitialized */

static inline int _dll_dbg_on(void) {
    if (__builtin_expect(_dll_dbg < 0, 0)) {
        const char *v = myos_getenv("DLL_DEBUG");
        _dll_dbg = (v && v[0] == '1') ? 1 : 0;
    }
    return _dll_dbg;
}

/* ---- Print helpers (inline, no dependencies beyond myos_print/myos_putchar) ---- */

static inline void _dbg_hex64(uint64_t v) {
    char buf[19]; const char *h = "0123456789ABCDEF";
    buf[0] = '0'; buf[1] = 'x';
    int pos = 2, started = 0;
    for (int i = 15; i >= 0; i--) {
        int d = (int)((v >> (i * 4)) & 0xF);
        if (d || started || i == 0) { buf[pos++] = h[d]; started = 1; }
    }
    buf[pos] = '\0'; myos_print(buf);
}

static inline void _dbg_dec(int64_t v) {
    char buf[24]; int pos = 0;
    uint64_t u;
    if (v < 0) { buf[pos++] = '-'; u = (uint64_t)(-v); } else { u = (uint64_t)v; }
    if (u == 0) buf[pos++] = '0';
    else { char t[20]; int ti = 0; while (u > 0) { t[ti++] = '0' + (u % 10); u /= 10; } while (ti > 0) buf[pos++] = t[--ti]; }
    buf[pos] = '\0'; myos_print(buf);
}

static inline void _dbg_uint(uint64_t v) {
    char buf[24]; int pos = 0;
    if (v == 0) buf[pos++] = '0';
    else { char t[20]; int ti = 0; while (v > 0) { t[ti++] = '0' + (v % 10); v /= 10; } while (ti > 0) buf[pos++] = t[--ti]; }
    buf[pos] = '\0'; myos_print(buf);
}

static inline void _dbg_time_prefix(void) {
    uint64_t us = myos_timer_get_monotonic_us();
    uint64_t sec = us / 1000000ULL;
    uint64_t ms = (us / 1000ULL) % 1000ULL;

    myos_print("[DBG t=");
    _dbg_uint(sec);
    myos_putchar('.');
    if (ms < 100) myos_putchar('0');
    if (ms < 10) myos_putchar('0');
    _dbg_uint(ms);
    myos_print("] ");
}

static inline void _dbg_str(const char *s) {
    if (!s) { myos_print("NULL"); return; }
    /* ATOM values (< 0x10000) are not valid string pointers */
    if ((uintptr_t)s < 0x10000) { myos_print("ATOM("); _dbg_hex64((uint64_t)(uintptr_t)s); myos_putchar(')'); return; }
    myos_putchar('"');
    for (int i = 0; i < 80 && s[i]; i++) {
        char c = s[i];
        if (c >= 32 && c < 127) myos_putchar(c);
        else myos_putchar('.');
    }
    myos_putchar('"');
}

static inline void _dbg_wstr(const void *s) {
    if (!s) { myos_print("NULL"); return; }
    /* ATOM values (< 0x10000) are not valid string pointers */
    if ((uintptr_t)s < 0x10000) { myos_print("ATOM("); _dbg_hex64((uint64_t)(uintptr_t)s); myos_putchar(')'); return; }
    const uint16_t *w = (const uint16_t *)s;
    myos_print("L\"");
    for (int i = 0; i < 80 && w[i]; i++) {
        if (w[i] >= 32 && w[i] < 127) myos_putchar((char)w[i]);
        else myos_putchar('?');
    }
    myos_putchar('"');
}

/* ---- Logging macros ---- */

/* Start logging a function call: prints "[DLL] FuncName(" */
#define DBG_ENTER(dll, func) \
    if (_dll_dbg_on()) { _dbg_time_prefix(); myos_print("[" dll "] " func "("); }

/* Log a named argument of various types */
#define DBG_ARG_HEX(name, val) \
    if (_dll_dbg > 0) { myos_print(name "="); _dbg_hex64((uint64_t)(uintptr_t)(val)); }

#define DBG_ARG_INT(name, val) \
    if (_dll_dbg > 0) { myos_print(name "="); _dbg_dec((int64_t)(val)); }

#define DBG_ARG_UINT(name, val) \
    if (_dll_dbg > 0) { myos_print(name "="); _dbg_uint((uint64_t)(val)); }

#define DBG_ARG_STR(name, val) \
    if (_dll_dbg > 0) { myos_print(name "="); _dbg_str((const char *)(val)); }

#define DBG_ARG_WSTR(name, val) \
    if (_dll_dbg > 0) { myos_print(name "="); _dbg_wstr((const void *)(val)); }

#define DBG_ARG_BOOL(name, val) \
    if (_dll_dbg > 0) { myos_print(name "="); myos_print((val) ? "TRUE" : "FALSE"); }

/* Separator between arguments */
#define DBG_SEP() \
    if (_dll_dbg > 0) { myos_print(", "); }

/* End argument list: prints ")\n" */
#define DBG_END_ARGS() \
    if (_dll_dbg > 0) { myos_print(")\n"); }

/* Log return value: prints "  -> VALUE\n" */
#define DBG_RETURN_HEX(val) \
    if (_dll_dbg > 0) { _dbg_time_prefix(); myos_print("  -> "); _dbg_hex64((uint64_t)(uintptr_t)(val)); myos_putchar('\n'); }

#define DBG_RETURN_INT(val) \
    if (_dll_dbg > 0) { _dbg_time_prefix(); myos_print("  -> "); _dbg_dec((int64_t)(val)); myos_putchar('\n'); }

#define DBG_RETURN_UINT(val) \
    if (_dll_dbg > 0) { _dbg_time_prefix(); myos_print("  -> "); _dbg_uint((uint64_t)(val)); myos_putchar('\n'); }

#define DBG_RETURN_BOOL(val) \
    if (_dll_dbg > 0) { _dbg_time_prefix(); myos_print("  -> "); myos_print((val) ? "TRUE" : "FALSE"); myos_putchar('\n'); }

#define DBG_RETURN_STR(val) \
    if (_dll_dbg > 0) { _dbg_time_prefix(); myos_print("  -> "); _dbg_str((const char *)(val)); myos_putchar('\n'); }

#define DBG_RETURN_VOID() \
    if (_dll_dbg > 0) { _dbg_time_prefix(); myos_print("  -> void\n"); }

#endif /* DLL_DEBUG_H */
