/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include <stdint.h>
#include <string.h>
#include "myos.h"
#include "../wine_src/dlls/ntdll/unixlib.h"
#include "ntdll_myos_wineserver.h"

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

#ifndef MYOS_WINE_DEBUG_PULSE
#define MYOS_WINE_DEBUG_PULSE 0
#endif

#ifndef MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL
#define MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL 32
#endif

#ifndef MYOS_WINE_TRACE_OUTPUT
#define MYOS_WINE_TRACE_OUTPUT 0
#endif

#ifndef MYOS_WINE_TRACE_ALL_OUTPUT
#define MYOS_WINE_TRACE_ALL_OUTPUT 0
#endif

#ifndef MYOS_WINE_GAP_LOG_MS
#define MYOS_WINE_GAP_LOG_MS 1000
#endif

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#endif
#ifndef STATUS_UNSUCCESSFUL
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#endif
#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)
#endif
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#endif
#ifndef STATUS_DLL_NOT_FOUND
#define STATUS_DLL_NOT_FOUND ((NTSTATUS)0xC0000135L)
#endif

#ifndef MYOS_WINE_SERVER_BACKEND_WINESERVER
#define MYOS_WINE_SERVER_BACKEND_WINESERVER 0
#endif

extern NTSTATUS __stdcall NtQuerySystemTime(LARGE_INTEGER *SystemTime);
extern const char *ntdll_consume_createfile_debug_failure_message(void);
extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);

static int backend_name_is(const char *value, const char *name)
{
    while (*value && *name && *value == *name)
    {
        value++;
        name++;
    }
    return !*value && !*name;
}

static int use_wineserver_backend(void)
{
    /* cached: this selector runs on every request and getenv is a syscall (222k calls per Firefox load) */
    static const char *override_cached;
    static int override_known;
    if (!override_known) { override_cached = myos_getenv("MYOS_WINE_SERVER_BACKEND"); override_known = 1; }
    const char *override = override_cached;

    if (override && override[0])
    {
        if (backend_name_is(override, "wineserver")) return 1;
        if (backend_name_is(override, "shim")) return 0;
    }

#if MYOS_WINE_SERVER_BACKEND_WINESERVER
    return 1;
#else
    return 0;
#endif
}

static void unixlib_debug_pulse(void)
{
#if MYOS_WINE_DEBUG_PULSE
    static volatile unsigned long pulse_count;
    unsigned long count;

    if (MYOS_WINE_DEBUG_OUTPUT) return;
    count = __sync_add_and_fetch(&pulse_count, 1);
    if (MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL > 0 &&
        (count % MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL) == 0)
        myos_task_sleep(1);
    else
        myos_task_yield();
#endif
}

static uint64_t unixlib_last_visible_us;
static unsigned long unixlib_dropped_since_visible;

static void unixlib_note_dropped_debug(void)
{
#if MYOS_WINE_GAP_LOG_MS > 0
    unixlib_dropped_since_visible++;
#endif
}

static void unixlib_preview(char *dst, unsigned int dst_len, const char *src)
{
    unsigned int i = 0;

    if (!dst || !dst_len) return;
    if (!src) src = "";
    while (src[i] && i + 1 < dst_len)
    {
        char c = src[i];
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        dst[i++] = c;
    }
    dst[i] = '\0';
}

static void unixlib_visible_debug_write(const char *text)
{
    if (!MYOS_WINE_DEBUG || !text) return;
    if (!MYOS_WINE_DEBUG_OUTPUT)
    {
        unixlib_debug_pulse();
        return;
    }

#if MYOS_WINE_GAP_LOG_MS > 0
    {
        uint64_t now = myos_timer_get_monotonic_us();
        uint64_t threshold_us = (uint64_t)MYOS_WINE_GAP_LOG_MS * 1000ULL;

        if (unixlib_last_visible_us && now - unixlib_last_visible_us >= threshold_us)
        {
            char preview[96];
            char line[256];
            uint64_t delta = now - unixlib_last_visible_us;

            unixlib_preview(preview, sizeof(preview), text);
            snprintf(line, sizeof(line),
                     "[WINE-GAP] +%llu.%03llu dropped=%lu next=\"%s\"\n",
                     delta / 1000000ULL, (delta / 1000ULL) % 1000ULL,
                     unixlib_dropped_since_visible, preview);
            myos_print(line);
        }
        unixlib_last_visible_us = now;
        unixlib_dropped_since_visible = 0;
    }
#endif

    myos_print(text);
}

static int myos_wine_print_translated_createfile_warning(const char *chunk)
{
    const char needle[] = "Unable to create file";
    const char *replacement;
    const char *pos;
    char out[384];
    unsigned int prefix_len, replacement_len, suffix_len, total;

    if (!chunk || !strstr(chunk, "warn:file:CreateFileW") ||
        !strstr(chunk, "(status c0000034)"))
        return 0;

    pos = strstr(chunk, needle);
    if (!pos) return 0;

    replacement = ntdll_consume_createfile_debug_failure_message();
    if (!replacement) return 0;

    prefix_len = (unsigned int)(pos - chunk);
    replacement_len = (unsigned int)strlen(replacement);
    suffix_len = (unsigned int)strlen(pos + sizeof(needle) - 1);

    if (prefix_len >= sizeof(out)) prefix_len = sizeof(out) - 1;
    memcpy(out, chunk, prefix_len);
    total = prefix_len;

    if (replacement_len > sizeof(out) - 1 - total)
        replacement_len = sizeof(out) - 1 - total;
    memcpy(out + total, replacement, replacement_len);
    total += replacement_len;

    if (suffix_len > sizeof(out) - 1 - total)
        suffix_len = sizeof(out) - 1 - total;
    memcpy(out + total, pos + sizeof(needle) - 1, suffix_len);
    total += suffix_len;
    out[total] = '\0';

    unixlib_visible_debug_write(out);
    return 1;
}

static int myos_wine_drop_noisy_fragment(const char *chunk)
{
    if (MYOS_WINE_TRACE_ALL_OUTPUT || !chunk) return 0;
    if (!strncmp(chunk, "-------- pidl=", 14)) return 1;
    if (!strncmp(chunk, "empty pidl (Desktop)", 20)) return 1;
    if (chunk[0] == '[' && strstr(chunk, "] size=")) return 1;
    if (strstr(chunk, "warn:file:CreateFileW") &&
        strstr(chunk, "MountPointManager")) return 1;
    if (strstr(chunk, "warn:shell:SHELL32_GetItemAttributes attributes")) return 1;
    if (strstr(chunk, "warn:combo:ComboWndProc_common unknown msg")) return 1;
    if (strstr(chunk, "Bitmap already selected in another DC")) return 1;
    if (strstr(chunk, "desktop.ini") &&
        (strstr(chunk, "warn:file:CreateFileW") ||
         strstr(chunk, "warn:profile:PROFILE_Open"))) return 1;
    return 0;
}

static void unixlib_wchar_to_char(char *dst, const WCHAR *src, unsigned int max_chars)
{
    unsigned int i = 0;

    if (!dst || !max_chars) return;
    if (!src)
    {
        dst[0] = '\0';
        return;
    }

    while (src[i] && i + 1 < max_chars)
    {
        WCHAR ch = src[i];
        dst[i] = (ch < 0x80) ? (char)ch : '?';
        i++;
    }
    dst[i] = '\0';
}

static const char *unixlib_basename(const char *path)
{
    const char *last = path;

    if (!path) return "";
    for (const char *p = path; *p; ++p)
        if (*p == '\\' || *p == '/') last = p + 1;
    return last;
}

static NTSTATUS unixcall_load_so_dll_myos(void *args)
{
    struct load_so_dll_params *params = args;
    char name[260];
    const char *module_name;
    int handle;
    uint64_t base;

    if (!params || !params->module) return STATUS_INVALID_PARAMETER;
    *params->module = NULL;
    if (!params->nt_name.Buffer || !params->nt_name.Length) return STATUS_DLL_NOT_FOUND;

    unixlib_wchar_to_char(name, params->nt_name.Buffer, sizeof(name));
    module_name = name;
    if (!strncmp(module_name, "\\??\\", 4)) module_name += 4;

    { char l[300]; snprintf(l, sizeof(l), "[UNIXLIB] load_so_dll(%s) via kernel loader\n", module_name); myos_print(l); }
    handle = myos_dlopen(module_name);
    if (handle <= 0 && unixlib_basename(module_name) != module_name)
    {
        module_name = unixlib_basename(module_name);
        handle = myos_dlopen(module_name);
    }
    if (handle <= 0) return STATUS_DLL_NOT_FOUND;
    { extern void ntdll_myos_image_layout_changed(void); ntdll_myos_image_layout_changed(); }   /* VirtualQuery's image-free windows */

    base = myos_get_module_handle(module_name);
    if (!base && unixlib_basename(module_name) != module_name)
        base = myos_get_module_handle(unixlib_basename(module_name));
    if (!base) return STATUS_DLL_NOT_FOUND;

    *params->module = (void *)(uintptr_t)base;
    return STATUS_SUCCESS;
}

static NTSTATUS unixcall_unwind_builtin_dll_myos(void *args)
{
    (void)args;
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS unixcall_wine_dbg_write_myos(void *args)
{
    struct wine_dbg_write_params *params = args;
    unsigned int remaining;
    const char *src;
    char chunk[256];

    if (!params || !params->str) return STATUS_INVALID_PARAMETER;

    remaining = params->len;
    src = params->str;
    while (remaining)
    {
        unsigned int count = remaining;
        if (count > sizeof(chunk) - 1) count = sizeof(chunk) - 1;
        memcpy(chunk, src, count);
        chunk[count] = '\0';
        if (MYOS_WINE_DEBUG)
        {
            if (myos_wine_drop_noisy_fragment(chunk))
            {
                unixlib_note_dropped_debug();
            }
            else if (!myos_wine_print_translated_createfile_warning(chunk))
            {
                unixlib_visible_debug_write(chunk);
            }
        }
        src += count;
        remaining -= count;
    }
    return (NTSTATUS)params->len;
}

static NTSTATUS unixcall_wine_server_call_myos(void *args)
{
    if (use_wineserver_backend())
        return (NTSTATUS)myos_wineserver_transport_call(args);
    {   /* no wineserver: the device manager requests of a driver host (ntdll_myos_device.c) */
        extern NTSTATUS ntdll_device_server_call(void *req_ptr);
        return ntdll_device_server_call(args);
    }
}

static NTSTATUS unixcall_wine_server_fd_to_handle_myos(void *args)
{
    struct wine_server_fd_to_handle_params *params = args;

    if (!params) return STATUS_INVALID_PARAMETER;
    if (use_wineserver_backend())
        return (NTSTATUS)myos_wineserver_transport_fd_to_handle(params->fd, params->access,
                                                                params->attributes,
                                                                (void **)params->handle);
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS unixcall_wine_server_handle_to_fd_myos(void *args)
{
    struct wine_server_handle_to_fd_params *params = args;

    if (!params) return STATUS_INVALID_PARAMETER;
    if (use_wineserver_backend())
        return (NTSTATUS)myos_wineserver_transport_handle_to_fd(params->handle, params->access,
                                                                params->unix_fd,
                                                                params->options);
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS unixcall_wine_spawnvp_myos(void *args)
{
    (void)args;
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS unixcall_system_time_precise_myos(void *args)
{
    if (!args) return STATUS_INVALID_PARAMETER;
    return NtQuerySystemTime((LARGE_INTEGER *)args);
}

const unixlib_entry_t __wine_unix_call_funcs[] =
{
    unixcall_load_so_dll_myos,
    unixcall_unwind_builtin_dll_myos,
    unixcall_wine_dbg_write_myos,
    unixcall_wine_server_call_myos,
    unixcall_wine_server_fd_to_handle_myos,
    unixcall_wine_server_handle_to_fd_myos,
    unixcall_wine_spawnvp_myos,
    unixcall_system_time_precise_myos,
};

const unixlib_entry_t __wine_unix_call_wow64_funcs[] =
{
    unixcall_load_so_dll_myos,
    unixcall_unwind_builtin_dll_myos,
    unixcall_wine_dbg_write_myos,
    unixcall_wine_server_call_myos,
    unixcall_wine_server_fd_to_handle_myos,
    unixcall_wine_server_handle_to_fd_myos,
    unixcall_wine_spawnvp_myos,
    unixcall_system_time_precise_myos,
};
