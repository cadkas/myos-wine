/*
 * Loader functions
 *
 * Copyright 1995, 2003 Alexandre Julliard
 * Copyright 2002 Dmitry Timoshkov for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "ntstatus.h"
#include "windef.h"
#include "winnt.h"
#include "winioctl.h"
#include "winternl.h"
#include "delayloadhandler.h"

#include "wine/exception.h"
#include "wine/debug.h"
#include "wine/list.h"
#include "ntdll_misc.h"
#include "ddk/ntddk.h"
#include "ddk/wdm.h"
extern const char *myos_dbgenv(const char *key);   /* environment, else C:\\MYOS\\DEBUG.ENV */
/* MyOS: unconditional serial print (DbgPrint is gated by the debug flags) */
extern int myos_print( const char *str );
static void ldr_diag( const char *fmt, ... )
{
    char buf[320];
    va_list ap;
    va_start( ap, fmt );
    _vsnprintf( buf, sizeof(buf), fmt, ap );
    va_end( ap );
    myos_print( buf );
}

extern int myos_dlopen( const char *filename );
extern void *myos_dlsym( int dll_handle, const char *symbol );
extern const char *myos_getenv( const char *key );
extern ULONGLONG myos_timer_get_monotonic_us(void);
extern int myos_print( const char *str );
extern void myos_wow64_thread_setup( ULONG_PTR entry, ULONG_PTR arg, ULONG stack_size );
extern void myos_wine_syscall_dispatcher(void);
extern NTSTATUS ntdll_debug_notify_load_dll( int pid, int tid, HANDLE file_handle, void *base_address,
                                             ULONG debug_info_offset, ULONG debug_info_size, void *name_pointer );
extern NTSTATUS ntdll_debug_notify_unload_dll( int pid, int tid, void *base_address );

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif
#ifndef MYOS_WINE_STARTUP_LOG
#define MYOS_WINE_STARTUP_LOG 0
#endif
#ifndef MYOS_WINE_STARTUP_LOG_ALL
#define MYOS_WINE_STARTUP_LOG_ALL 0
#endif
#ifndef MYOS_WINE_STARTUP_LOG_SLOW_MS
#define MYOS_WINE_STARTUP_LOG_SLOW_MS 1000
#endif

WINE_DEFAULT_DEBUG_CHANNEL(module);
WINE_DECLARE_DEBUG_CHANNEL(relay);

#include "../../../ntdll_myos/ntdll_myos_filecalls.h"   /* MyOS: file calls through the exported stubs */
WINE_DECLARE_DEBUG_CHANNEL(snoop);
WINE_DECLARE_DEBUG_CHANNEL(loaddll);
WINE_DECLARE_DEBUG_CHANNEL(imports);

#ifdef _WIN64
#define DEFAULT_SECURITY_COOKIE_64  (((ULONGLONG)0x00002b99 << 32) | 0x2ddfa232)
#endif
#define DEFAULT_SECURITY_COOKIE_32  0xbb40e64e
#define DEFAULT_SECURITY_COOKIE_16  (DEFAULT_SECURITY_COOKIE_32 >> 16)

#ifdef __i386__
static const WCHAR pe_dir[] = L"\\i386-windows";
#elif defined __x86_64__
static const WCHAR pe_dir[] = L"\\x86_64-windows";
#elif defined __arm__
static const WCHAR pe_dir[] = L"\\arm-windows";
#elif defined __aarch64__
static const WCHAR pe_dir[] = L"\\aarch64-windows";
#else
static const WCHAR pe_dir[] = L"";
#endif

/* we don't want to include winuser.h */
#define RT_MANIFEST                         ((ULONG_PTR)24)
#define ISOLATIONAWARE_MANIFEST_RESOURCE_ID ((ULONG_PTR)2)

typedef DWORD (CALLBACK *DLLENTRYPROC)(HMODULE,DWORD,LPVOID);
typedef void  (CALLBACK *LDRENUMPROC)(LDR_DATA_TABLE_ENTRY *, void *, BOOLEAN *);

static void __fastcall default_thread_init_func( DWORD unknown, LPTHREAD_START_ROUTINE entry, void *arg );
void (FASTCALL *pBaseThreadInitThunk)(DWORD,LPTHREAD_START_ROUTINE,void *) = default_thread_init_func;
NTSTATUS (WINAPI *__wine_unix_call_dispatcher)( unixlib_handle_t, unsigned int, void * ) = NULL;

static DWORD (WINAPI *pCtrlRoutine)(void *);

SYSTEM_DLL_INIT_BLOCK LdrSystemDllInitBlock = { 0xf0 };

/* Keep Wine-visible dispatcher state NULL until win32u/user32 initialize it
 * through their normal DllMain path. Export a separate MyOS-only pointer that
 * the kernel can use to seed [0x7FFE1000] during early bootstrap. */
void *__wine_syscall_dispatcher = NULL;
void *__myos_wine_syscall_dispatcher = myos_wine_syscall_dispatcher;
unixlib_handle_t __wine_unixlib_handle = 0;

/* windows directory */
#if defined(__arm64ec__)
/* MyOS ARM64EC: the system files of x86-64 processes on ARM live under C:\ARM64\X64 on the shared disk image */
const WCHAR windows_dir[] = L"C:\\ARM64\\X64\\WINDOWS";
static const WCHAR system_dir[] = L"C:\\ARM64\\X64\\WINDOWS\\SYSTEM32\\";
static const WCHAR system_path[] = L"C:\\ARM64\\X64\\WINDOWS\\SYSTEM32;C:\\ARM64\\X64\\WINDOWS;C:\\WINDOWS\\SYSTEM32;C:\\WINDOWS";
#elif defined(__aarch64__)
/* MyOS ARM64: the ARM64 Windows tree lives under C:\ARM64 on the shared disk image */
const WCHAR windows_dir[] = L"C:\\ARM64\\WINDOWS";
static const WCHAR system_dir[] = L"C:\\ARM64\\WINDOWS\\SYSTEM32\\";
static const WCHAR system_path[] = L"C:\\ARM64\\WINDOWS\\SYSTEM32;C:\\ARM64\\WINDOWS;C:\\WINDOWS\\SYSTEM32;C:\\WINDOWS";
#else
const WCHAR windows_dir[] = L"C:\\WINDOWS";
/* system directory with trailing backslash */
static const WCHAR system_dir[] = L"C:\\WINDOWS\\SYSTEM32\\";

/* system search path */
static const WCHAR system_path[] = L"C:\\WINDOWS\\SYSTEM32;C:\\WINDOWS\\SYSTEM;C:\\WINDOWS";
#endif

static BOOL is_prefix_bootstrap;  /* are we bootstrapping the prefix? */
static BOOL imports_fixup_done = FALSE;  /* set once the imports have been fixed up, before attaching them */
static BOOL process_detaching = FALSE;  /* set on process detach to avoid deadlocks with thread detach */
static int attach_done;  /* set once the initial process-attach path has started */
static int free_lib_count;   /* recursion depth of LdrUnloadDll calls */
static LONG path_safe_mode;  /* path mode set by RtlSetSearchPathMode */
static LONG dll_safe_mode = 1;  /* dll search mode */
static UNICODE_STRING dll_directory;  /* extra path for LdrSetDllDirectory */
static UNICODE_STRING system_dll_path; /* path to search for system dependency dlls */
static DWORD default_search_flags;  /* default flags set by LdrSetDefaultDllDirectories */
static WCHAR *default_load_path;    /* default dll search path */
static HANDLE known_dlls_ntdir;  /* NT directory containing known dlls sections */

static inline const API_SET_NAMESPACE *sanitize_apiset_map( const API_SET_NAMESPACE *map )
{
    ULONG_PTR ptr = (ULONG_PTR)map;
    if (!ptr) return NULL;
    if (ptr > 0xffffffffu) return NULL;
    return map;
}

struct dll_dir_entry
{
    struct list entry;
    WCHAR       dir[1];
};

static struct list dll_dir_list = LIST_INIT( dll_dir_list );  /* extra dirs from LdrAddDllDirectory */

static BOOL loader_trace_module_name( const WCHAR *name )
{
    static const WCHAR *targets[] = { L"gdi32.dll", L"user32.dll", L"win32u.dll", NULL };
    unsigned int i;
    if (!name) return FALSE;
    for (i = 0; targets[i]; i++)
    {
        const WCHAR *a = name, *b = targets[i];
        while (*a && *b)
        {
            WCHAR ca = *a, cb = *b;
            if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
            if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
            if (ca != cb) break;
            a++;
            b++;
        }
        if (!*a && !*b) return TRUE;
    }
    return FALSE;
}

static int loader_startup_log_state = -1;
static int loader_startup_log_all;
static ULONGLONG loader_startup_log_slow_us = (ULONGLONG)MYOS_WINE_STARTUP_LOG_SLOW_MS * 1000ULL;
static ULONGLONG loader_startup_log_start_us;
static ULONGLONG loader_startup_log_last_us;

static ULONGLONG loader_kuser_time_100ns(void)
{
    volatile unsigned char *page = (volatile unsigned char *)(ULONG_PTR)0x7ffe0000;
    LONG high1, high2;
    ULONG low;

    do {
        high1 = *(volatile LONG *)(page + 0x00c);
        low = *(volatile ULONG *)(page + 0x008);
        high2 = *(volatile LONG *)(page + 0x010);
    } while (high1 != high2);

    return ((ULONGLONG)(ULONG)high1 << 32) | low;
}

static ULONGLONG loader_now_us(void)
{
    ULONGLONG now_100ns = loader_kuser_time_100ns();

    if (!now_100ns) return myos_timer_get_monotonic_us();
    return now_100ns / 10;
}

static BOOL loader_startup_log_flag_enabled( const char *value )
{
    return value && value[0] && value[0] != '0' &&
           value[0] != 'n' && value[0] != 'N';
}

static unsigned int loader_startup_log_parse_uint( const char *value, unsigned int fallback )
{
    unsigned int out = 0;

    if (!value || !value[0]) return fallback;
    while (*value >= '0' && *value <= '9')
    {
        unsigned int digit = (unsigned int)(*value - '0');
        if (out > 429496729U) return fallback;
        out = out * 10U + digit;
        value++;
    }
    return out;
}

static BOOL loader_startup_log_enabled(void)
{
    const char *value;

    if (loader_startup_log_state < 0)
    {
        value = myos_getenv( "WINE_STARTUP_LOG" );
        loader_startup_log_state = (value && value[0]) ?
                                   loader_startup_log_flag_enabled( value ) :
                                   (MYOS_WINE_STARTUP_LOG != 0);
        if (loader_startup_log_state)
        {
            const char *all = myos_getenv( "WINE_STARTUP_LOG_ALL" );
            const char *slow = myos_getenv( "WINE_STARTUP_LOG_SLOW_MS" );
            loader_startup_log_all = (all && all[0]) ?
                                     loader_startup_log_flag_enabled( all ) :
                                     (MYOS_WINE_STARTUP_LOG_ALL != 0);
            loader_startup_log_slow_us =
                (ULONGLONG)loader_startup_log_parse_uint( slow, MYOS_WINE_STARTUP_LOG_SLOW_MS ) * 1000ULL;
            loader_startup_log_start_us = loader_now_us();
            loader_startup_log_last_us = loader_startup_log_start_us;
        }
    }
    return loader_startup_log_state > 0;
}

static void loader_startup_logf( const char *fmt, ... )
{
    ULONGLONG now, rel, delta;
    char body[384];
    char line[512];
    va_list args;

    if (!MYOS_WINE_DEBUG_OUTPUT || !loader_startup_log_enabled()) return;

    now = loader_now_us();
    rel = now - loader_startup_log_start_us;
    delta = now - loader_startup_log_last_us;
    loader_startup_log_last_us = now;

    if (!loader_startup_log_all && delta < loader_startup_log_slow_us) return;

    va_start( args, fmt );
    _vsnprintf( body, sizeof(body), fmt, args );
    va_end( args );
    body[sizeof(body) - 1] = 0;

    snprintf( line, sizeof(line), "[WINE-TIME:NTDLL] t=%llu.%03llu +%llu.%03llu %s\n",
              rel / 1000000ULL, (rel / 1000ULL) % 1000ULL,
              delta / 1000000ULL, (delta / 1000ULL) % 1000ULL, body );
    myos_print( line );
}

static void loader_wstr_to_ascii( const WCHAR *src, char *dst, SIZE_T dst_size )
{
    SIZE_T i;

    if (!dst || !dst_size) return;
    if (!src)
    {
        dst[0] = 0;
        return;
    }
    for (i = 0; i + 1 < dst_size && src[i]; i++)
        dst[i] = (src[i] >= 32 && src[i] < 127) ? (char)src[i] : '?';
    dst[i] = 0;
}

static void loader_startup_log_module( const char *event, const WCHAR *name )
{
    char name_a[96];

    loader_wstr_to_ascii( name, name_a, sizeof(name_a) );
    loader_startup_logf( "%s %s", event, name_a[0] ? name_a : "(null)" );
}

struct ldr_notification
{
    struct list                    entry;
    PLDR_DLL_NOTIFICATION_FUNCTION callback;
    void                           *context;
};

static struct list ldr_notifications = LIST_INIT( ldr_notifications );

static const char * const reason_names[] =
{
    "PROCESS_DETACH",
    "PROCESS_ATTACH",
    "THREAD_ATTACH",
    "THREAD_DETACH",
};

struct file_id
{
    BYTE ObjectId[16];
};

#define HASH_MAP_SIZE 32
static LIST_ENTRY hash_table[HASH_MAP_SIZE];

/* internal representation of loaded modules */
typedef struct _wine_modref
{
    LDR_DATA_TABLE_ENTRY  ldr;
    struct file_id        id;
    ULONG                 CheckSum;
    BOOL                  system;
} WINE_MODREF;

static void loader_debug_notify_load_dll( const WINE_MODREF *wm )
{
    TEB *teb = NtCurrentTeb();
    int pid, tid;

    if (!wm || !wm->ldr.DllBase || !teb) return;

    pid = (int)(ULONG_PTR)teb->ClientId.UniqueProcess;
    tid = (int)(ULONG_PTR)teb->ClientId.UniqueThread;
    if (pid <= 0) return;
    if (tid <= 0) tid = pid;

    ntdll_debug_notify_load_dll( pid, tid, NULL, wm->ldr.DllBase, 0, 0, NULL );
}

static void loader_debug_notify_unload_dll( const WINE_MODREF *wm )
{
    TEB *teb = NtCurrentTeb();
    int pid, tid;

    if (!wm || !wm->ldr.DllBase || !teb) return;

    pid = (int)(ULONG_PTR)teb->ClientId.UniqueProcess;
    tid = (int)(ULONG_PTR)teb->ClientId.UniqueThread;
    if (pid <= 0) return;
    if (tid <= 0) tid = pid;

    ntdll_debug_notify_unload_dll( pid, tid, wm->ldr.DllBase );
}

static UINT tls_module_count = 32;     /* number of modules with TLS directory */
static IMAGE_TLS_DIRECTORY *tls_dirs;  /* array of TLS directories */

static RTL_CRITICAL_SECTION loader_section;
static RTL_CRITICAL_SECTION_DEBUG critsect_debug =
{
    0, 0, &loader_section,
    { &critsect_debug.ProcessLocksList, &critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": loader_section") }
};
static RTL_CRITICAL_SECTION loader_section = { &critsect_debug, -1, 0, 0, 0, 0 };

/* MyOS: a second, short-held lock for the module address index (Windows'
 * "module datatable lock").  Wine took the loader lock for
 * GetModuleHandleEx(FROM_ADDRESS) (RtlPcToFileHeader + LdrAddRefDll, which
 * ucrt's _beginthreadex does while Firefox holds its thread-list mutex) and
 * also holds it across DLL_THREAD_DETACH callbacks (nss3 -> ~nsThread ->
 * that same mutex): a 25 % deadlock at Firefox startup.  Lookups and
 * refcounts now use modtree_section only; the tree is modified under both. */
static RTL_CRITICAL_SECTION modtree_section;
static RTL_CRITICAL_SECTION_DEBUG modtree_critsect_debug =
{
    0, 0, &modtree_section,
    { &modtree_critsect_debug.ProcessLocksList, &modtree_critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": modtree_section") }
};
static RTL_CRITICAL_SECTION modtree_section = { &modtree_critsect_debug, -1, 0, 0, 0, 0 };

static CRITICAL_SECTION dlldir_section;
static CRITICAL_SECTION_DEBUG dlldir_critsect_debug =
{
    0, 0, &dlldir_section,
    { &dlldir_critsect_debug.ProcessLocksList, &dlldir_critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": dlldir_section") }
};
static CRITICAL_SECTION dlldir_section = { &dlldir_critsect_debug, -1, 0, 0, 0, 0 };

RTL_CRITICAL_SECTION peb_lock;    /* global: path.c myos_curdir_get names it (Cygwin looks for that code) */
static RTL_CRITICAL_SECTION_DEBUG peb_critsect_debug =
{
    0, 0, &peb_lock,
    { &peb_critsect_debug.ProcessLocksList, &peb_critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": peb_lock") }
};
RTL_CRITICAL_SECTION peb_lock = { &peb_critsect_debug, -1, 0, 0, 0, 0 };

static PEB_LDR_DATA ldr =
{
    sizeof(ldr), TRUE, NULL,
    { &ldr.InLoadOrderModuleList, &ldr.InLoadOrderModuleList },
    { &ldr.InMemoryOrderModuleList, &ldr.InMemoryOrderModuleList },
    { &ldr.InInitializationOrderModuleList, &ldr.InInitializationOrderModuleList }
};

static RTL_RB_TREE base_address_index_tree;

static RTL_BITMAP tls_bitmap;
static RTL_BITMAP tls_expansion_bitmap;

static WINE_MODREF *cached_modref;
static NTSTATUS unload_dll( HMODULE hModule, BOOL own );

/* LoadCount is changed under the loader lock everywhere except LdrAddRefDll
 * (modtree_section only), so all updates are atomic; -1 = pinned. */
static inline void modref_addref_count( WINE_MODREF *wm )
{
    SHORT old, cur = wm->ldr.LoadCount;
    do { old = cur; if (old == -1) return; }
    while ((cur = __sync_val_compare_and_swap( &wm->ldr.LoadCount, old, (SHORT)(old + 1) )) != old);
}
static inline void modref_release_count( WINE_MODREF *wm )
{
    SHORT old, cur = wm->ldr.LoadCount;
    do { old = cur; if (old == -1 || old == 0) return; }
    while ((cur = __sync_val_compare_and_swap( &wm->ldr.LoadCount, old, (SHORT)(old - 1) )) != old);
}
static WINE_MODREF *last_failed_modref;

static LDR_DDAG_NODE *node_ntdll, *node_kernel32;

#define ACTCTX_DLL_REDIRECT_CACHE_SIZE 32

struct actctx_dll_redirect_cache_entry
{
    HANDLE actctx;
    WCHAR *libname;
    WCHAR *fullname;
};

static struct actctx_dll_redirect_cache_entry actctx_dll_redirect_cache[ACTCTX_DLL_REDIRECT_CACHE_SIZE];

static WCHAR *actctx_redirect_cache_strdupW( LPCWSTR str )
{
    WCHAR *ret;

    if (!(ret = RtlAllocateHeap( GetProcessHeap(), 0, (wcslen(str) + 1) * sizeof(WCHAR) ))) return NULL;
    return wcscpy( ret, str );
}

static BOOL actctx_dll_redirect_cache_get( HANDLE actctx, LPCWSTR libname, WCHAR **fullname,
                                           NTSTATUS *status )
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(actctx_dll_redirect_cache); i++)
    {
        struct actctx_dll_redirect_cache_entry *entry = &actctx_dll_redirect_cache[i];

        if (!entry->actctx || entry->actctx != actctx || wcsicmp( entry->libname, libname )) continue;
        if (!(*fullname = actctx_redirect_cache_strdupW( entry->fullname )))
        {
            *status = STATUS_NO_MEMORY;
            return TRUE;
        }
        *status = STATUS_SUCCESS;
        return TRUE;
    }
    return FALSE;
}

static void actctx_dll_redirect_cache_store( HANDLE actctx, LPCWSTR libname, LPCWSTR fullname )
{
    WCHAR *cached_libname = NULL, *cached_fullname = NULL;
    unsigned int i, slot = ARRAY_SIZE(actctx_dll_redirect_cache);

    if (!actctx || !libname || !fullname) return;
    if (!(cached_libname = actctx_redirect_cache_strdupW( libname ))) return;
    if (!(cached_fullname = actctx_redirect_cache_strdupW( fullname ))) goto done;

    for (i = 0; i < ARRAY_SIZE(actctx_dll_redirect_cache); i++)
    {
        struct actctx_dll_redirect_cache_entry *entry = &actctx_dll_redirect_cache[i];

        if (entry->actctx == actctx && entry->libname && !wcsicmp( entry->libname, libname )) goto done;
        if (!entry->actctx && slot == ARRAY_SIZE(actctx_dll_redirect_cache)) slot = i;
    }
    if (slot < ARRAY_SIZE(actctx_dll_redirect_cache))
    {
        actctx_dll_redirect_cache[slot].actctx = actctx;
        actctx_dll_redirect_cache[slot].libname = cached_libname;
        actctx_dll_redirect_cache[slot].fullname = cached_fullname;
        RtlAddRefActivationContext( actctx );
        cached_libname = NULL;
        cached_fullname = NULL;
    }

done:
    RtlFreeHeap( GetProcessHeap(), 0, cached_fullname );
    RtlFreeHeap( GetProcessHeap(), 0, cached_libname );
}

static NTSTATUS load_dll( const WCHAR *load_path, const WCHAR *libname, DWORD flags, WINE_MODREF** pwm, BOOL system );
static NTSTATUS process_attach( LDR_DDAG_NODE *node, LPVOID lpReserved );
static FARPROC find_ordinal_export( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports,
                                    DWORD exp_size, DWORD ordinal, LPCWSTR load_path,
                                    WINE_MODREF *importer, BOOL is_dynamic );
static FARPROC find_named_export( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports, DWORD exp_size,
                                  const char *name, int hint, LPCWSTR load_path,
                                  WINE_MODREF *importer, BOOL is_dynamic );

/* check whether the file name contains a path */
static inline BOOL contains_path( LPCWSTR name )
{
    return ((*name && (name[1] == ':')) || wcschr(name, '/') || wcschr(name, '\\'));
}

#define RTL_UNLOAD_EVENT_TRACE_NUMBER 64

typedef struct _RTL_UNLOAD_EVENT_TRACE
{
    void *BaseAddress;
    SIZE_T SizeOfImage;
    ULONG Sequence;
    ULONG TimeDateStamp;
    ULONG CheckSum;
    WCHAR ImageName[32];
} RTL_UNLOAD_EVENT_TRACE, *PRTL_UNLOAD_EVENT_TRACE;

static RTL_UNLOAD_EVENT_TRACE unload_traces[RTL_UNLOAD_EVENT_TRACE_NUMBER];
static RTL_UNLOAD_EVENT_TRACE *unload_trace_ptr;
static unsigned int unload_trace_seq;

static void __fastcall default_thread_init_func( DWORD unknown, LPTHREAD_START_ROUTINE entry, void *arg )
{
    RtlExitUserThread( entry( arg ) );
}

static void module_push_unload_trace( const WINE_MODREF *wm )
{
    RTL_UNLOAD_EVENT_TRACE *ptr = &unload_traces[unload_trace_seq];
    const LDR_DATA_TABLE_ENTRY *ldr = &wm->ldr;
    unsigned int len = min(sizeof(ptr->ImageName) - sizeof(WCHAR), ldr->BaseDllName.Length);

    ptr->BaseAddress = ldr->DllBase;
    ptr->SizeOfImage = ldr->SizeOfImage;
    ptr->Sequence = unload_trace_seq;
    ptr->TimeDateStamp = ldr->TimeDateStamp;
    ptr->CheckSum = wm->CheckSum;
    memcpy(ptr->ImageName, ldr->BaseDllName.Buffer, len);
    ptr->ImageName[len / sizeof(*ptr->ImageName)] = 0;

    unload_trace_seq = (unload_trace_seq + 1) % ARRAY_SIZE(unload_traces);
    unload_trace_ptr = unload_traces;
}

static int rtl_rb_tree_put( RTL_RB_TREE *tree, const void *key, RTL_BALANCED_NODE *entry,
                            int (*compare_func)( const void *key, const RTL_BALANCED_NODE *entry ))
{
    RTL_BALANCED_NODE *parent = tree->root;
    BOOLEAN right = 0;
    int c;

    while (parent)
    {
        if (!(c = compare_func( key, parent ))) return -1;
        right = c > 0;
        if (!parent->Children[right]) break;
        parent = parent->Children[right];
    }
    RtlRbInsertNodeEx( tree, parent, right, entry );
    return 0;
}

static RTL_BALANCED_NODE *rtl_rb_tree_get( RTL_RB_TREE *tree, const void *key,
                                           int (*compare_func)( const void *key, const RTL_BALANCED_NODE *entry ))
{
    RTL_BALANCED_NODE *parent = tree->root;
    int c;

    while (parent)
    {
        if (!(c = compare_func( key, parent ))) return parent;
        parent = parent->Children[c > 0];
    }
    return NULL;
}


/*********************************************************************
 *           RtlGetUnloadEventTrace [NTDLL.@]
 */
RTL_UNLOAD_EVENT_TRACE * WINAPI RtlGetUnloadEventTrace(void)
{
    return unload_traces;
}

/*********************************************************************
 *           RtlGetUnloadEventTraceEx [NTDLL.@]
 */
void WINAPI RtlGetUnloadEventTraceEx(ULONG **size, ULONG **count, void **trace)
{
    static ULONG element_size = sizeof(*unload_traces);
    static ULONG element_count = ARRAY_SIZE(unload_traces);

    *size = &element_size;
    *count = &element_count;
    *trace = &unload_trace_ptr;
}

/*************************************************************************
 *		call_dll_entry_point
 *
 * Some brain-damaged dlls (ir32_32.dll for instance) modify ebx in
 * their entry point, so we need a small asm wrapper. Testing indicates
 * that only modifying esi leads to a crash, so use this one to backup
 * ebp while running the dll entry proc.
 */
#if defined(__i386__)
extern BOOL call_dll_entry_point( DLLENTRYPROC proc, void *module, UINT reason, void *reserved );
__ASM_GLOBAL_FUNC(call_dll_entry_point,
                  "pushl %ebp\n\t"
                  __ASM_CFI(".cfi_adjust_cfa_offset 4\n\t")
                  __ASM_CFI(".cfi_rel_offset %ebp,0\n\t")
                  "movl %esp,%ebp\n\t"
                  __ASM_CFI(".cfi_def_cfa_register %ebp\n\t")
                  "pushl %ebx\n\t"
                  __ASM_CFI(".cfi_rel_offset %ebx,-4\n\t")
                  "pushl %esi\n\t"
                  __ASM_CFI(".cfi_rel_offset %esi,-8\n\t")
                  "pushl %edi\n\t"
                  __ASM_CFI(".cfi_rel_offset %edi,-12\n\t")
                  "movl %ebp,%esi\n\t"
                  __ASM_CFI(".cfi_def_cfa_register %esi\n\t")
                  "pushl 20(%ebp)\n\t"
                  "pushl 16(%ebp)\n\t"
                  "pushl 12(%ebp)\n\t"
                  "movl 8(%ebp),%eax\n\t"
                  "call *%eax\n\t"
                  "movl %esi,%ebp\n\t"
                  __ASM_CFI(".cfi_def_cfa_register %ebp\n\t")
                  "leal -12(%ebp),%esp\n\t"
                  "popl %edi\n\t"
                  __ASM_CFI(".cfi_same_value %edi\n\t")
                  "popl %esi\n\t"
                  __ASM_CFI(".cfi_same_value %esi\n\t")
                  "popl %ebx\n\t"
                  __ASM_CFI(".cfi_same_value %ebx\n\t")
                  "popl %ebp\n\t"
                  __ASM_CFI(".cfi_def_cfa %esp,4\n\t")
                  __ASM_CFI(".cfi_same_value %ebp\n\t")
                  "ret" )
#elif defined(__x86_64__) && !defined(__arm64ec__)
extern BOOL CDECL call_dll_entry_point( DLLENTRYPROC proc, void *module, UINT reason, void *reserved );
/* Some apps modify rbx in TLS entry point. */
__ASM_GLOBAL_FUNC(call_dll_entry_point,
                  "pushq %rbx\n\t"
                  __ASM_SEH(".seh_pushreg %rbx\n\t")
                  __ASM_CFI(".cfi_adjust_cfa_offset 8\n\t")
                  __ASM_CFI(".cfi_rel_offset %rbx,0\n\t")
                  "subq $48,%rsp\n\t"
                  __ASM_SEH(".seh_stackalloc 48\n\t")
                  __ASM_SEH(".seh_endprologue\n\t")
                  __ASM_CFI(".cfi_adjust_cfa_offset 48\n\t")
                  "mov %rcx,%r10\n\t"
                  "mov %rdx,%rcx\n\t"
                  "mov %r8d,%edx\n\t"
                  "mov %r9,%r8\n\t"
                  "call *%r10\n\t"
                  "addq $48,%rsp\n\t"
                  __ASM_CFI(".cfi_adjust_cfa_offset -48\n\t")
                  "popq %rbx\n\t"
                   __ASM_CFI(".cfi_adjust_cfa_offset -8\n\t")
                   __ASM_CFI(".cfi_same_value %rbx\n\t")
                  "ret" )
#else
static inline BOOL call_dll_entry_point( DLLENTRYPROC proc, void *module,
                                         UINT reason, void *reserved )
{
    return proc( module, reason, reserved );
}
#endif


#if defined(__i386__) || defined(__x86_64__) || defined(__arm__) || defined(__aarch64__)
/*************************************************************************
 *		stub_entry_point
 *
 * Entry point for stub functions.
 */
/* MyOS: only the first calls of each (stub, caller) pair are logged.  VS Code's Copilot runtime
 * called the missing kernel32.PssWalkSnapshot in a loop, ~200000 times a second, and the log flood
 * starved the whole Surface until it was power-cycled (2026-11-25).  The stub's name pointer stands
 * for the import (one stub per unresolved import of a module).  Lock-free: two threads inserting the
 * same pair at once may take two entries, which only doubles its lines. */
#define STUB_LOG_FIRST 3
#define STUB_LOG_SLOTS 64
static struct { const char *name; void *ret; LONG count; } stub_log[STUB_LOG_SLOTS];
static LONG stub_log_other;

LONG myos_stub_log_count( const char *name, void *ret_addr )
{
    unsigned int i, h = (unsigned int)((((ULONG_PTR)name >> 4) ^ ((ULONG_PTR)ret_addr >> 2)) % STUB_LOG_SLOTS);
    for (i = 0; i < STUB_LOG_SLOTS; i++)
    {
        unsigned int k = (h + i) % STUB_LOG_SLOTS;
        if (!stub_log[k].name &&
            !InterlockedCompareExchangePointer( (void **)&stub_log[k].name, (void *)name, NULL ))
            stub_log[k].ret = ret_addr;
        if (stub_log[k].name == name && stub_log[k].ret == ret_addr)
            return InterlockedIncrement( &stub_log[k].count );
    }
    return InterlockedIncrement( &stub_log_other );   /* table full: one budget for the rest */
}

#include "../../../ntdll_myos/ntdll_myos_unimpl.h"

static ULONG_PTR WINAPI stub_entry_point( const char *dll, const char *name, void *ret_addr )
{
    /* MyOS: log and return "not supported" instead of raising NONCONTINUABLE exception.
     * Lets Wine initialization proceed past unresolved imports. */
    ULONG last;
    ULONG_PTR answer = unimpl_answer( dll, name, &last );
    LONG n = myos_stub_log_count( name, ret_addr );

    if (last) RtlSetLastWin32Error( last );
    if (n > STUB_LOG_FIRST) return answer;
    if (name && ((ULONG_PTR)name >> 16))
        ERR( "Call from %p to unimplemented function %s.%s%s\n", ret_addr, dll, name,
             n == STUB_LOG_FIRST ? " (further calls from there are not logged)" : "" );
    else
        ERR( "Call from %p to unimplemented function %s.%u%s\n", ret_addr, dll, (USHORT)(ULONG_PTR)name,
             n == STUB_LOG_FIRST ? " (further calls from there are not logged)" : "" );
    return answer;
}


#pragma pack(push,1)
#ifdef __i386__
struct stub
{
    BYTE        pushl1;     /* pushl $name */
    const char *name;
    BYTE        pushl2;     /* pushl $dll */
    const char *dll;
    BYTE        call;       /* call stub_entry_point */
    DWORD       entry;
};
#elif defined(__arm__)
struct stub
{
    DWORD ldr_r0;        /* ldr r0, $dll */
    DWORD ldr_r1;        /* ldr r1, $name */
    DWORD mov_r2_lr;     /* mov r2, lr */
    DWORD ldr_pc_pc;     /* ldr pc, [pc, #4] */
    const char *dll;
    const char *name;
    const void* entry;
};
#elif defined(__aarch64__)
struct stub
{
    DWORD ldr_x0;        /* ldr x0, $dll */
    DWORD ldr_x1;        /* ldr x1, $name */
    DWORD mov_x2_lr;     /* mov x2, lr */
    DWORD ldr_x16;       /* ldr x16, $entry */
    DWORD br_x16;        /* br x16 */
    const char *dll;
    const char *name;
    const void *entry;
};
#else
struct stub
{
    BYTE movq_rdi[2];      /* movq $dll,%rdi */
    const char *dll;
    BYTE movq_rsi[2];      /* movq $name,%rsi */
    const char *name;
    BYTE movq_rsp_rdx[4];  /* movq (%rsp),%rdx */
    BYTE movq_rax[2];      /* movq $entry, %rax */
    const void* entry;
    BYTE jmpq_rax[2];      /* jmp %rax */
};
#endif
#pragma pack(pop)

/*************************************************************************
 *		allocate_stub
 *
 * Allocate a stub entry point.
 */
static ULONG_PTR allocate_stub( const char *dll, const char *name )
{
#define MAX_SIZE 65536
    static struct stub *stubs;
    static unsigned int nb_stubs;
    struct stub *stub;

    DbgPrint("[WINE-LDR] allocate_stub: missing %s.%s\n", dll ? dll : "(null)", name ? name : "(null)");

    if (nb_stubs >= MAX_SIZE / sizeof(*stub)) return 0xdeadbeef;

    if (!stubs)
    {
        SIZE_T size = MAX_SIZE;
        if (NtAllocateVirtualMemory( NtCurrentProcess(), (void **)&stubs, 0, &size,
                                     MEM_COMMIT, PAGE_EXECUTE_READWRITE ) != STATUS_SUCCESS)
            return 0xdeadbeef;
    }
    stub = &stubs[nb_stubs++];
#ifdef __i386__
    stub->pushl1    = 0x68;  /* pushl $name */
    stub->name      = name;
    stub->pushl2    = 0x68;  /* pushl $dll */
    stub->dll       = dll;
    stub->call      = 0xe8;  /* call stub_entry_point */
    stub->entry     = (BYTE *)stub_entry_point - (BYTE *)(&stub->entry + 1);
#elif defined(__arm__)
    stub->ldr_r0    = 0xe59f0008;   /* ldr r0, [pc, #8] ($dll) */
    stub->ldr_r1    = 0xe59f1008;   /* ldr r1, [pc, #8] ($name) */
    stub->mov_r2_lr = 0xe1a0200e;   /* mov r2, lr */
    stub->ldr_pc_pc = 0xe59ff004;   /* ldr pc, [pc, #4] */
    stub->dll       = dll;
    stub->name      = name;
    stub->entry     = stub_entry_point;
#elif defined(__aarch64__)
    stub->ldr_x0    = 0x580000a0; /* ldr x0, #20 ($dll) */
    stub->ldr_x1    = 0x580000c1; /* ldr x1, #24 ($name) */
    stub->mov_x2_lr = 0xaa1e03e2; /* mov x2, lr */
    stub->ldr_x16   = 0x580000d0; /* ldr x16, #24 ($entry) */
    stub->br_x16    = 0xd61f0200; /* br x16 */
    stub->dll       = dll;
    stub->name      = name;
    stub->entry     = stub_entry_point;
#else
    stub->movq_rdi[0]     = 0x48;  /* movq $dll,%rcx */
    stub->movq_rdi[1]     = 0xb9;
    stub->dll             = dll;
    stub->movq_rsi[0]     = 0x48;  /* movq $name,%rdx */
    stub->movq_rsi[1]     = 0xba;
    stub->name            = name;
    stub->movq_rsp_rdx[0] = 0x4c;  /* movq (%rsp),%r8 */
    stub->movq_rsp_rdx[1] = 0x8b;
    stub->movq_rsp_rdx[2] = 0x04;
    stub->movq_rsp_rdx[3] = 0x24;
    stub->movq_rax[0]     = 0x48;  /* movq $entry, %rax */
    stub->movq_rax[1]     = 0xb8;
    stub->entry           = stub_entry_point;
    stub->jmpq_rax[0]     = 0xff;  /* jmp %rax */
    stub->jmpq_rax[1]     = 0xe0;
#endif
    return (ULONG_PTR)stub;
}

#else  /* __i386__ */
static inline ULONG_PTR allocate_stub( const char *dll, const char *name ) { return 0xdeadbeef; }
#endif  /* __i386__ */

/* call ldr notifications */
static void call_ldr_notifications( ULONG reason, LDR_DATA_TABLE_ENTRY *module )
{
    struct ldr_notification *notify, *notify_next;
    LDR_DLL_NOTIFICATION_DATA data;

    if (process_detaching && reason == LDR_DLL_NOTIFICATION_REASON_UNLOADED) return;

    data.Loaded.Flags       = 0;
    data.Loaded.FullDllName = &module->FullDllName;
    data.Loaded.BaseDllName = &module->BaseDllName;
    data.Loaded.DllBase     = module->DllBase;
    data.Loaded.SizeOfImage = module->SizeOfImage;

    LIST_FOR_EACH_ENTRY_SAFE( notify, notify_next, &ldr_notifications, struct ldr_notification, entry )
    {
        TRACE_(relay)("\1Call LDR notification callback (proc=%p,reason=%lu,data=%p,context=%p)\n",
                notify->callback, reason, &data, notify->context );

        notify->callback(reason, &data, notify->context);

        TRACE_(relay)("\1Ret  LDR notification callback (proc=%p,reason=%lu,data=%p,context=%p)\n",
                notify->callback, reason, &data, notify->context );
    }
}

/* compare base address */
static int base_address_compare( const void *key, const RTL_BALANCED_NODE *entry )
{
    const LDR_DATA_TABLE_ENTRY *mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY, BaseAddressIndexNode);
    const char *base = key;

    if (base < (char *)mod->DllBase) return -1;
    if (base > (char *)mod->DllBase) return 1;
    return 0;
}

/* compute basename hash */
static ULONG hash_basename( const UNICODE_STRING *basename )
{
    ULONG hash = 0;

    RtlHashUnicodeString( basename, TRUE, HASH_STRING_ALGORITHM_DEFAULT, &hash );
    return hash % HASH_MAP_SIZE;
}

/* build NT name for dll in system directory */
static void build_sysdir_nt_name( const WCHAR *name, UNICODE_STRING *nt_name )
{
    nt_name->Length = (4 + wcslen(system_dir) + wcslen(name)) * sizeof(WCHAR);
    nt_name->Buffer = RtlAllocateHeap( GetProcessHeap(), 0, nt_name->Length + sizeof(WCHAR) );
    wcscpy( nt_name->Buffer, L"\\??\\" );
    wcscat( nt_name->Buffer, system_dir );
    wcscat( nt_name->Buffer, name );
}

/*************************************************************************
 *		get_modref
 *
 * Looks for the referenced HMODULE in the current process
 * The loader_section must be locked while calling this function.
 */
static WINE_MODREF *get_modref( HMODULE hmod )
{
    PLDR_DATA_TABLE_ENTRY mod;
    RTL_BALANCED_NODE *node;

    if (cached_modref && cached_modref->ldr.DllBase == hmod) return cached_modref;

    if (!(node = rtl_rb_tree_get( &base_address_index_tree, hmod, base_address_compare ))) return NULL;
    mod = CONTAINING_RECORD(node, LDR_DATA_TABLE_ENTRY, BaseAddressIndexNode);
    return cached_modref = CONTAINING_RECORD(mod, WINE_MODREF, ldr);
}


/**********************************************************************
 *	    find_basename_module
 *
 * Find a module from its base name.
 * The loader_section must be locked while calling this function
 */
static WINE_MODREF *find_basename_module( LPCWSTR name )
{
    PLIST_ENTRY mark, entry;
    UNICODE_STRING name_str;

    RtlInitUnicodeString( &name_str, name );

    if (cached_modref && !(cached_modref->ldr.Flags & LDR_REDIRECTED)
        && RtlEqualUnicodeString( &name_str, &cached_modref->ldr.BaseDllName, TRUE ))
        return cached_modref;

    mark = &hash_table[hash_basename( &name_str )];
    {
        /* MyOS: a chain that ends in a null link instead of the bucket head was seen twice in
         * Chromium processes (address 0 is mapped, so the walk ran on into garbage and faulted
         * in LoadLibrary).  Stop there, say which module the broken link belongs to, and treat
         * the name as not loaded yet. */
        PLIST_ENTRY prev = mark;
        for (entry = mark->Flink; entry != mark; prev = entry, entry = entry->Flink)
        {
            WINE_MODREF *mod;
            if (!entry)
            {
                char line[200];
                WINE_MODREF *pm = (prev == mark) ? NULL : CONTAINING_RECORD(prev, WINE_MODREF, ldr.HashLinks);
                snprintf( line, sizeof(line), "[WINE-LDR] hash chain %u broken: null link after %s (%p), looking for %s, tid %04lx\n",
                          (unsigned)(mark - hash_table), pm ? debugstr_w(pm->ldr.BaseDllName.Buffer) : "the bucket head",
                          prev, debugstr_w(name), (unsigned long)GetCurrentThreadId() );
                myos_print( line );
                return NULL;
            }
            mod = CONTAINING_RECORD(entry, WINE_MODREF, ldr.HashLinks);
            if (!mod->system && !(mod->ldr.Flags & LDR_REDIRECTED)
                && RtlEqualUnicodeString( &name_str, &mod->ldr.BaseDllName, TRUE ))
            {
                cached_modref = CONTAINING_RECORD(mod, WINE_MODREF, ldr);
                return cached_modref;
            }
        }
    }
    return NULL;
}


/**********************************************************************
 *	    find_fullname_module
 *
 * Find a module from its full path name.
 * The loader_section must be locked while calling this function
 */
static WINE_MODREF *find_fullname_module( const UNICODE_STRING *nt_name )
{
    PLIST_ENTRY mark, entry;
    UNICODE_STRING name = *nt_name;

    if (name.Length <= 4 * sizeof(WCHAR)) return NULL;
    name.Length -= 4 * sizeof(WCHAR);  /* for \??\ prefix */
    name.Buffer += 4;

    if (cached_modref && RtlEqualUnicodeString( &name, &cached_modref->ldr.FullDllName, TRUE ))
        return cached_modref;

    mark = &NtCurrentTeb()->Peb->LdrData->InLoadOrderModuleList;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        LDR_DATA_TABLE_ENTRY *mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        if (RtlEqualUnicodeString( &name, &mod->FullDllName, TRUE ))
        {
            cached_modref = CONTAINING_RECORD(mod, WINE_MODREF, ldr);
            return cached_modref;
        }
    }
    return NULL;
}


/**********************************************************************
 *	    find_fileid_module
 *
 * Find a module from its file id.
 * The loader_section must be locked while calling this function
 */
static WINE_MODREF *find_fileid_module( const struct file_id *id )
{
    LIST_ENTRY *mark, *entry;

    if (cached_modref && !memcmp( &cached_modref->id, id, sizeof(*id) )) return cached_modref;

    mark = &NtCurrentTeb()->Peb->LdrData->InLoadOrderModuleList;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        LDR_DATA_TABLE_ENTRY *mod = CONTAINING_RECORD( entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks );
        WINE_MODREF *wm = CONTAINING_RECORD( mod, WINE_MODREF, ldr );

        if (!memcmp( &wm->id, id, sizeof(*id) ))
        {
            cached_modref = wm;
            return wm;
        }
    }
    return NULL;
}


/******************************************************************************
 *	get_apiset_entry
 */
static NTSTATUS get_apiset_entry( const API_SET_NAMESPACE *map, const WCHAR *name, ULONG len,
                                  const API_SET_NAMESPACE_ENTRY **entry )
{
    const API_SET_HASH_ENTRY *hash_entry;
    ULONG hash, i, hash_len;
    int min, max;

    if (len <= 4) return STATUS_INVALID_PARAMETER;
    if (wcsnicmp( name, L"api-", 4 ) && wcsnicmp( name, L"ext-", 4 )) return STATUS_INVALID_PARAMETER;
    if (!map) return STATUS_APISET_NOT_PRESENT;

    for (i = hash_len = 0; i < len; i++)
    {
        if (name[i] == '.') break;
        if (name[i] == '-') hash_len = i;
    }
    for (i = hash = 0; i < hash_len; i++)
        hash = hash * map->HashFactor + ((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);

    hash_entry = (API_SET_HASH_ENTRY *)((char *)map + map->HashOffset);
    min = 0;
    max = map->Count - 1;
    while (min <= max)
    {
        int pos = (min + max) / 2;
        if (hash_entry[pos].Hash < hash) min = pos + 1;
        else if (hash_entry[pos].Hash > hash) max = pos - 1;
        else
        {
            *entry = (API_SET_NAMESPACE_ENTRY *)((char *)map + map->EntryOffset) + hash_entry[pos].Index;
            if ((*entry)->HashedLength != hash_len * sizeof(WCHAR)) break;
            if (wcsnicmp( (WCHAR *)((char *)map + (*entry)->NameOffset), name, hash_len )) break;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_APISET_NOT_PRESENT;
}


/******************************************************************************
 *	get_apiset_target
 */
static NTSTATUS get_apiset_target( const API_SET_NAMESPACE *map, const API_SET_NAMESPACE_ENTRY *entry,
                                   const WCHAR *host, UNICODE_STRING *ret )
{
    const API_SET_VALUE_ENTRY *value = (API_SET_VALUE_ENTRY *)((char *)map + entry->ValueOffset);
    ULONG i, len;

    if (!entry->ValueCount) return STATUS_DLL_NOT_FOUND;
    if (host)
    {
        /* look for specific host in entries 1..n, entry 0 is the default */
        for (i = 1; i < entry->ValueCount; i++)
        {
            len = value[i].NameLength / sizeof(WCHAR);
            if (!wcsnicmp( host, (WCHAR *)((char *)map + value[i].NameOffset), len ) && !host[len])
            {
                value += i;
                break;
            }
        }
    }
    if (!value->ValueOffset) return STATUS_DLL_NOT_FOUND;
    ret->Buffer = (WCHAR *)((char *)map + value->ValueOffset);
    ret->Length = value->ValueLength;
    return STATUS_SUCCESS;
}


/**********************************************************************
 *	    build_import_name
 */
static NTSTATUS build_import_name( WINE_MODREF *importer, WCHAR buffer[256], const char *import, int len )
{
    const API_SET_NAMESPACE *map = sanitize_apiset_map( NtCurrentTeb()->Peb->ApiSetMap );
    const API_SET_NAMESPACE_ENTRY *entry;
    const WCHAR *host = importer->ldr.BaseDllName.Buffer;
    UNICODE_STRING str;

    while (len && import[len-1] == ' ') len--;  /* remove trailing spaces */
    if (len + sizeof(".dll") > 256) return STATUS_DLL_NOT_FOUND;
    ascii_to_unicode( buffer, import, len );
    buffer[len] = 0;
    if (!wcschr( buffer, '.' )) wcscpy( buffer + len, L".dll" );

    if (get_apiset_entry( map, buffer, wcslen(buffer), &entry )) return STATUS_SUCCESS;

    if (get_apiset_target( map, entry, host, &str )) return STATUS_DLL_NOT_FOUND;
    if (str.Length >= 256 * sizeof(WCHAR)) return STATUS_DLL_NOT_FOUND;

    TRACE( "found %s for %s\n", debugstr_us(&str), debugstr_w(buffer));
    memcpy( buffer, str.Buffer, str.Length );
    buffer[str.Length / sizeof(WCHAR)] = 0;
    return STATUS_SUCCESS;
}


/**********************************************************************
 *	    append_dll_ext
 */
static WCHAR *append_dll_ext( const WCHAR *name )
{
    const WCHAR *ext = wcsrchr( name, '.' );

    if (!ext || wcschr( ext, '/' ) || wcschr( ext, '\\'))
    {
        WCHAR *ret = RtlAllocateHeap( GetProcessHeap(), 0,
                                      wcslen(name) * sizeof(WCHAR) + sizeof(L".dll") );
        if (!ret) return NULL;
        wcscpy( ret, name );
        wcscat( ret, L".dll" );
        return ret;
    }
    return NULL;
}


/***********************************************************************
 *           is_import_dll_system
 */
static BOOL is_import_dll_system( LDR_DATA_TABLE_ENTRY *mod, const IMAGE_IMPORT_DESCRIPTOR *import )
{
    const char *name = get_rva( mod->DllBase, import->Name );

    return !_stricmp( name, "ntdll.dll" ) || !_stricmp( name, "kernel32.dll" );
}

/**********************************************************************
 *	    insert_single_list_tail
 */
static void insert_single_list_after( LDRP_CSLIST *list, SINGLE_LIST_ENTRY *prev, SINGLE_LIST_ENTRY *entry )
{
    if (!list->Tail)
    {
        assert( !prev );
        entry->Next = entry;
        list->Tail = entry;
        return;
    }
    if (!prev)
    {
        /* Insert at head. */
        entry->Next = list->Tail->Next;
        list->Tail->Next = entry;
        return;
    }
    entry->Next = prev->Next;
    prev->Next = entry;
    if (prev == list->Tail) list->Tail = entry;
}

/**********************************************************************
 *	    remove_single_list_entry
 */
static void remove_single_list_entry( LDRP_CSLIST *list, SINGLE_LIST_ENTRY *entry )
{
    SINGLE_LIST_ENTRY *prev;

    assert( list->Tail );

    if (entry->Next == entry)
    {
        assert( list->Tail == entry );
        list->Tail = NULL;
        return;
    }

    prev = list->Tail->Next;
    while (prev->Next != entry && prev != list->Tail)
        prev = prev->Next;
    assert( prev->Next == entry );
    prev->Next = entry->Next;
    if (list->Tail == entry) list->Tail = prev;
    entry->Next = NULL;
}

static LDR_DEPENDENCY *find_module_dependency( LDR_DDAG_NODE *from, LDR_DDAG_NODE *to )
{
    SINGLE_LIST_ENTRY *entry, *mark = from->Dependencies.Tail;

    if (!mark) return NULL;

    for (entry = mark->Next; entry != mark; entry = entry->Next)
    {
        LDR_DEPENDENCY *dep = CONTAINING_RECORD( entry, LDR_DEPENDENCY, dependency_to_entry );
        if (dep->dependency_to == to && dep->dependency_from == from) return dep;
    }

    return NULL;
}

/**********************************************************************
 *	    add_module_dependency_after
 */
static BOOL add_module_dependency_after( LDR_DDAG_NODE *from, LDR_DDAG_NODE *to,
                                         SINGLE_LIST_ENTRY *dep_after )
{
    LDR_DEPENDENCY *dep;

    if ((dep = find_module_dependency( from, to )))
    {
        /* Dependency already exists; consume the module reference stolen from the caller */
        WINE_MODREF *wm = CONTAINING_RECORD( to->Modules.Flink, WINE_MODREF, ldr.NodeModuleLink );
        assert( wm->ldr.LoadCount != 1 );
        modref_release_count( wm );
        return TRUE;
    }

    if (!(dep = RtlAllocateHeap( GetProcessHeap(), 0, sizeof(*dep) ))) return FALSE;

    dep->dependency_from = from;
    insert_single_list_after( &from->Dependencies, dep_after, &dep->dependency_to_entry );
    dep->dependency_to = to;
    insert_single_list_after( &to->IncomingDependencies, NULL, &dep->dependency_from_entry );

    return TRUE;
}

/**********************************************************************
 *	    add_module_dependency
 */
static BOOL add_module_dependency( LDR_DDAG_NODE *from, LDR_DDAG_NODE *to )
{
    return add_module_dependency_after( from, to, from->Dependencies.Tail );
}

/**********************************************************************
 *	    remove_module_dependency
 */
static void remove_module_dependency( LDR_DEPENDENCY *dep )
{
    remove_single_list_entry( &dep->dependency_to->IncomingDependencies, &dep->dependency_from_entry );
    remove_single_list_entry( &dep->dependency_from->Dependencies, &dep->dependency_to_entry );
    RtlFreeHeap( GetProcessHeap(), 0, dep );
}

/**********************************************************************
 *	    walk_node_dependencies
 */
static NTSTATUS walk_node_dependencies( LDR_DDAG_NODE *node, void *context,
                                        NTSTATUS (*callback)( LDR_DDAG_NODE *, void * ))
{
    SINGLE_LIST_ENTRY *entry;
    LDR_DEPENDENCY *dep;
    NTSTATUS status;

    if (!(entry = node->Dependencies.Tail)) return STATUS_SUCCESS;

    do
    {
        entry = entry->Next;
        dep = CONTAINING_RECORD( entry, LDR_DEPENDENCY, dependency_to_entry );
        assert( dep->dependency_from == node );
        if ((status = callback( dep->dependency_to, context ))) break;
    } while (entry != node->Dependencies.Tail);

    return status;
}

/*************************************************************************
 *		find_forwarded_export
 *
 * Find the final function pointer for a forwarded function.
 * The loader_section must be locked while calling this function.
 */
static FARPROC find_forwarded_export( HMODULE module, const char *forward, LPCWSTR load_path, WINE_MODREF *importer, BOOL is_dynamic )
{
    const IMAGE_EXPORT_DIRECTORY *exports;
    DWORD exp_size;
    WINE_MODREF *wm;
    WCHAR mod_name[256];
    const char *end = strrchr(forward, '.');
    FARPROC proc = NULL;
    BOOL wm_loaded = FALSE;

    if (!end) return NULL;
    if (build_import_name( importer, mod_name, forward, end - forward )) return NULL;

    if (!(wm = find_basename_module( mod_name )))
    {
        WINE_MODREF *imp = get_modref( module );
        TRACE( "delay loading %s for '%s'\n", debugstr_w(mod_name), forward );
        if (load_dll( load_path, mod_name, 0, &wm, imp->system ) != STATUS_SUCCESS)
        {
            ERR( "module not found for forward '%s' used by %s\n",
                 forward, debugstr_w(imp->ldr.FullDllName.Buffer) );
            return NULL;
        }
        wm_loaded = TRUE;
    }

    if (wm->ldr.DdagNode != node_ntdll && wm->ldr.DdagNode != node_kernel32)
    {
        /* Prepare for the callee stealing the reference */
        if (!wm_loaded) modref_addref_count( wm );
        add_module_dependency( importer->ldr.DdagNode, wm->ldr.DdagNode );
        if (is_dynamic && wm_loaded && process_attach( wm->ldr.DdagNode, NULL ) != STATUS_SUCCESS)
        {
            ERR( "process_attach failed for forward '%s' used by %s\n",
                 forward, debugstr_w(get_modref( module )->ldr.FullDllName.Buffer) );
            unload_dll( wm->ldr.DllBase, FALSE );
            return NULL;
        }
    }

    if ((exports = RtlImageDirectoryEntryToData( wm->ldr.DllBase, TRUE,
                                                 IMAGE_DIRECTORY_ENTRY_EXPORT, &exp_size )))
    {
        const char *name = end + 1;

        if (*name == '#') { /* ordinal */
            proc = find_ordinal_export( wm->ldr.DllBase, exports, exp_size,
                                        atoi(name+1) - exports->Base, load_path,
                                        importer, is_dynamic );
        } else
            proc = find_named_export( wm->ldr.DllBase, exports, exp_size, name, -1, load_path,
                                      importer, is_dynamic );
    }

    if (!proc)
    {
        ERR("function not found for forward '%s' used by %s."
            " If you are using builtin %s, try using the native one instead.\n",
            forward, debugstr_w(get_modref(module)->ldr.FullDllName.Buffer),
            debugstr_w(get_modref(module)->ldr.BaseDllName.Buffer) );
    }
    return proc;
}


/*************************************************************************
 *		find_ordinal_export
 *
 * Find an exported function by ordinal.
 * The exports base must have been subtracted from the ordinal already.
 * The loader_section must be locked while calling this function.
 */
static FARPROC find_ordinal_export( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports,
                                    DWORD exp_size, DWORD ordinal, LPCWSTR load_path,
                                    WINE_MODREF *importer, BOOL is_dynamic )
{
    FARPROC proc;
    const DWORD *functions = get_rva( module, exports->AddressOfFunctions );

    if (ordinal >= exports->NumberOfFunctions)
    {
        TRACE("	ordinal %ld out of range!\n", ordinal + exports->Base );
        return NULL;
    }
    if (!functions[ordinal]) return NULL;

    proc = get_rva( module, functions[ordinal] );

    /* if the address falls into the export dir, it's a forward */
    if (((const char *)proc >= (const char *)exports) && 
        ((const char *)proc < (const char *)exports + exp_size))
        return find_forwarded_export( module, (const char *)proc, load_path, importer, is_dynamic );

    if (TRACE_ON(snoop))
    {
        const WCHAR *user = !is_dynamic ? importer->ldr.BaseDllName.Buffer : NULL;
        proc = SNOOP_GetProcAddress( module, exports, exp_size, proc, ordinal, user );
    }
    if (TRACE_ON(relay))
    {
        const WCHAR *user = !is_dynamic ? importer->ldr.BaseDllName.Buffer : NULL;
        proc = RELAY_GetProcAddress( module, exports, exp_size, proc, ordinal, user );
    }
    return proc;
}


/*************************************************************************
 *		find_name_in_exports
 *
 * Helper for find_named_export.
 */
static int find_name_in_exports( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports, const char *name )
{
    const WORD *ordinals = get_rva( module, exports->AddressOfNameOrdinals );
    const DWORD *names = get_rva( module, exports->AddressOfNames );
    int min = 0, max = exports->NumberOfNames - 1;
    WINE_MODREF *wm = get_modref( module );
    const WCHAR *base = wm ? wm->ldr.BaseDllName.Buffer : NULL;
    BOOL trace_target = FALSE;

    if (base)
    {
        if ((!wcsicmp( base, L"ntdll.dll" ) &&
             (!strcmp( name, "NtClose" ) || !strcmp( name, "DbgPrint" ) || !strcmp( name, "RtlAllocateHeap" ))) ||
            (!wcsicmp( base, L"kernel32.dll" ) && !strcmp( name, "HeapAlloc" )))
            trace_target = TRUE;
    }

    if (trace_target)
    {
        char *first = NULL;
        char *mid = NULL;
        char *last = NULL;
        if (exports->NumberOfNames > 0)
        {
            first = get_rva( module, names[0] );
            mid = get_rva( module, names[exports->NumberOfNames / 2] );
            last = get_rva( module, names[exports->NumberOfNames - 1] );
        }
    }

    while (min <= max)
    {
        int res, pos = (min + max) / 2;
        char *ename = get_rva( module, names[pos] );
        if (!(res = strcmp( ename, name ))) return ordinals[pos];
        if (res > 0) max = pos - 1;
        else min = pos + 1;
    }
    return -1;
}


/*************************************************************************
 *		find_named_export
 *
 * Find an exported function by name.
 * The loader_section must be locked while calling this function.
 */
static FARPROC find_named_export( HMODULE module, const IMAGE_EXPORT_DIRECTORY *exports, DWORD exp_size,
                                  const char *name, int hint, LPCWSTR load_path, WINE_MODREF *importer,
                                  BOOL is_dynamic )
{
    const WORD *ordinals = get_rva( module, exports->AddressOfNameOrdinals );
    const DWORD *names = get_rva( module, exports->AddressOfNames );
    int ordinal;
    FARPROC proc;

    /* first check the hint */
    if (hint >= 0 && hint < exports->NumberOfNames)
    {
        char *ename = get_rva( module, names[hint] );
        if (!strcmp( ename, name ))
            return find_ordinal_export( module, exports, exp_size, ordinals[hint], load_path, importer, is_dynamic );
    }

    /* then do a binary search */
    if ((ordinal = find_name_in_exports( module, exports, name )) != -1)
        return find_ordinal_export( module, exports, exp_size, ordinal, load_path, importer, is_dynamic );

    if (!strcmp( name, "NetStatisticsGet2" ) &&
        (ordinal = find_name_in_exports( module, exports, "NetStatisticsGet" )) != -1)
        return find_ordinal_export( module, exports, exp_size, ordinal, load_path, importer, is_dynamic );

    /* A GetProcAddress probe for a name that Windows' own kernel32/ntdll does not
     * export must say "not there": programs detect features that way (VLC's
     * libvlccore asks kernel32 for WaitOnAddress, which only kernelbase/the apiset
     * export on Windows, and takes the condition-variable path when it is missing -
     * the fallback below handed it ntdll's RtlWaitOnAddress and VLC then called a
     * pointer its fallback path never set, 2026-11-09).  Other dynamic lookups keep
     * the fallback: our Wine kernel32 lacks exports that Windows has, and Firefox's
     * child processes rely on finding them (refusing everything dynamic broke them). */
    if (is_dynamic)
    {
        static const char * const not_in_windows_kernel32[] =
        {
            "WaitOnAddress", "WakeByAddressSingle", "WakeByAddressAll", NULL
        };
        const char *mname = exports->Name ? get_rva( module, exports->Name ) : "";

        for (unsigned int k = 0; not_in_windows_kernel32[k]; k++)
            if (!strcmp( name, not_in_windows_kernel32[k] )) return NULL;
        /* MyOS: the fallback below hands out functions of a copy of kernel32 / kernelbase that the
         * kernel loader maps on the side - never initialised (no DllMain, no static state).  Only
         * a probe of kernel32 / kernelbase themselves may reach it (names our Wine kernel32 lacks,
         * see above); a GetProcAddress of any other module that does not export the name is "not
         * there", like on Windows.  Wine Mono resolves P/Invokes by GetProcAddress on every
         * loaded module in turn, ntdll second: it took the uninitialised copy's
         * GetDynamicTimeZoneInformation (time zone key handle NULL -> TIME_ZONE_ID_INVALID), and
         * 64-bit .NET programs ran on UTC (2026-11-25). */
        if (_stricmp( mname, "kernel32.dll" ) && _stricmp( mname, "kernelbase.dll" )) return NULL;
    }

    {
        static const char * const candidates[] =
        {
            "ntdll.dll", "kernel32.dll", "kernelbase.dll",
            "NTDLL.DLL", "KERNEL32.DLL", "KERNELBASE.DLL"
        };
        unsigned int i;

        /* MyOS/ARM: the kernel loader knows only its own DLL list; asked for
         * "kernel32.dll" in a Wine process it mapped a second, uninitialised
         * private copy of kernel32+kernelbase into EVERY process (and read the
         * files into the kernel heap) - and never found the name anyway: the
         * lookups are optional probes (GetEnabledXStateFeatures,
         * IsUserCetAvailableInEnvironment, DllCanUnloadNow).  Trace only. */
        for (i = 0; i < ARRAY_SIZE(candidates); i++)
        {
#if defined(__aarch64__) || defined(__arm64ec__)
            int handle = -1;
            (void)candidates[i];
#else
            int handle = myos_dlopen( candidates[i] );
            if (handle > 0) { extern void ntdll_myos_image_layout_changed(void); ntdll_myos_image_layout_changed(); }   /* VirtualQuery's image-free windows */
#endif
            if (handle >= 0 && (proc = myos_dlsym( handle, name )))
            {
                char l[220];
                snprintf( l, sizeof(l), "[WINE-LDR] myos export fallback%s: %s!%s -> %p (importer %s)\n",
                          is_dynamic ? " (GetProcAddress)" : "", candidates[i], name, proc,
                          (importer && importer->ldr.BaseDllName.Buffer) ? debugstr_w(importer->ldr.BaseDllName.Buffer) : "?" );
                myos_print( l );
                return proc;
            }
        }
        {
            char l[220];
            snprintf( l, sizeof(l), "[WINE-LDR] export %s not found in module %p nor the myos fallback (importer %s)\n", name, module,
                      (importer && importer->ldr.BaseDllName.Buffer) ? debugstr_w(importer->ldr.BaseDllName.Buffer) : "?" );
            myos_print( l );
        }
    }
    return NULL;

}


/*************************************************************************
 *		RtlFindExportedRoutineByName
 */
void * WINAPI RtlFindExportedRoutineByName( HMODULE module, const char *name )
{
    const IMAGE_EXPORT_DIRECTORY *exports;
    const DWORD *functions;
    DWORD exp_size;
    int ordinal;
    void *proc;

    exports = RtlImageDirectoryEntryToData( module, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &exp_size );
    if (!exports || exp_size < sizeof(*exports)) return NULL;

    if ((ordinal = find_name_in_exports( module, exports, name )) == -1) return NULL;
    if (ordinal >= exports->NumberOfFunctions) return NULL;
    functions = get_rva( module, exports->AddressOfFunctions );
    if (!functions[ordinal]) return NULL;
    proc = get_rva( module, functions[ordinal] );
    /* if the address falls into the export dir, it's a forward */
    if (((const char *)proc >= (const char *)exports) &&
        ((const char *)proc < (const char *)exports + exp_size))
        return NULL;
    return proc;
}


/*************************************************************************
 *		import_dll
 *
 * Import the dll specified by the given import descriptor.
 * The loader_section must be locked while calling this function.
 */
static BOOL import_dll( WINE_MODREF *wm, const IMAGE_IMPORT_DESCRIPTOR *descr, LPCWSTR load_path, WINE_MODREF **pwm )
{
    HMODULE module = wm->ldr.DllBase;
    BOOL system = wm->system || (wm->ldr.Flags & LDR_WINE_INTERNAL);
    NTSTATUS status;
    WINE_MODREF *wmImp;
    HMODULE imp_mod;
    const IMAGE_EXPORT_DIRECTORY *exports;
    DWORD exp_size;
    const IMAGE_THUNK_DATA *import_list;
    IMAGE_THUNK_DATA *thunk_list;
    WCHAR buffer[256];
    const char *name = get_rva( module, descr->Name );
    DWORD len = strlen(name);
    PVOID protect_base;
    SIZE_T protect_size = 0;
    DWORD protect_old;

    thunk_list = get_rva( module, (DWORD)descr->FirstThunk );
    if (descr->OriginalFirstThunk)
        import_list = get_rva( module, (DWORD)descr->OriginalFirstThunk );
    else
        import_list = thunk_list;

    if (!import_list->u1.Ordinal)
    {
        WARN( "Skipping unused import %s\n", name );
        *pwm = NULL;
        return TRUE;
    }

    /* ---- MyOS fast path: intercept imports from "myos.dll" -------------
     * Instead of loading a stub MYOS.DLL from SYSTEM32 and calling its
     * exported SYSCALL wrappers, ask the kernel directly for a syscall
     * thunk pointer for each imported function name.  This is the same
     * mechanism the kernel PE loader already uses for myos.dll imports
     * when it loads EXEs and DLLs; here we plumb it into Wine's runtime
     * loader so dynamically-loaded DLLs (e.g. win32u_myos.dll) get the
     * same treatment without needing a separate stub.
     *
     * ntdll.dll itself has myos_get_syscall_thunk resolved by the kernel
     * at boot (via the normal myos.dll import path), so by the time this
     * code runs the symbol is callable via its regular IAT entry. */
    {
        extern void *myos_get_syscall_thunk(const char *fname);
        if (len == 8 && (name[0]|0x20)=='m' && (name[1]|0x20)=='y' && (name[2]|0x20)=='o' &&
            (name[3]|0x20)=='s' && name[4]=='.' && (name[5]|0x20)=='d' &&
            (name[6]|0x20)=='l' && (name[7]|0x20)=='l')
        {
            DWORD prot_count = 0;
            void *prot_base_m;
            SIZE_T prot_bytes_m;
            DWORD prot_old_m;
            int resolved_m = 0;
            const IMAGE_THUNK_DATA *it = import_list;
            IMAGE_THUNK_DATA *tt = thunk_list;

            while (it[prot_count].u1.Ordinal) prot_count++;
            prot_base_m = tt;
            prot_bytes_m = prot_count * sizeof(*tt);
            NtProtectVirtualMemory( NtCurrentProcess(), &prot_base_m,
                                    &prot_bytes_m, PAGE_READWRITE, &prot_old_m );

            while (it->u1.Ordinal)
            {
                void *addr = 0;
                const char *fn_name = NULL;

                if (IMAGE_SNAP_BY_ORDINAL(it->u1.Ordinal))
                {
                    ERR( "myos.dll import by ordinal not supported\n" );
                }
                else
                {
                    IMAGE_IMPORT_BY_NAME *pn = get_rva( module, (DWORD)it->u1.AddressOfData );
                    fn_name = (const char *)pn->Name;
                    addr = myos_get_syscall_thunk( fn_name );
#ifdef __arm64ec__
                    {   /* an x86-64 module calls through the emulator: see signal_arm64ec.c */
                        extern void *myos_ec_x64_import( void *thunk );
                        extern int myos_ec_module_is_x64( void *module );
                        if (addr && myos_ec_module_is_x64( module )) addr = myos_ec_x64_import( addr );
                    }
#endif
                }
                if (!addr)
                {
                    WARN( "No kernel syscall for myos.dll.%s — stubbing out\n",
                          fn_name ? fn_name : "(ordinal)" );
                    addr = (void *)(ULONG_PTR)allocate_stub( name,
                        fn_name ? fn_name : (const char *)(uintptr_t)-1 );
                }
                else
                {
                    resolved_m++;
                }
                tt->u1.Function = (ULONG_PTR)addr;
                it++; tt++;
            }

            NtProtectVirtualMemory( NtCurrentProcess(), &prot_base_m,
                                    &prot_bytes_m, prot_old_m, &prot_old_m );

            if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT)
            {
                extern int myos_print(const char *s);
                char logbuf[96];
                const char *pre = "[WINE-LDR] myos.dll fastpath resolved=";
                int lp = 0;
                while (pre[lp] && lp < 80) { logbuf[lp] = pre[lp]; lp++; }
                int r = resolved_m;
                if (r == 0) { logbuf[lp++] = '0'; }
                else {
                    char d[8]; int di = 0;
                    while (r > 0) { d[di++] = '0' + (r % 10); r /= 10; }
                    while (di > 0 && lp < 90) logbuf[lp++] = d[--di];
                }
                logbuf[lp++] = '\n'; logbuf[lp] = 0;
                myos_print(logbuf);
            }
            *pwm = NULL;
            return TRUE;
        }
    }
    /* ---- end MyOS fast path --------------------------------------------- */

    status = build_import_name( wm, buffer, name, len );
    if (!status) status = load_dll( load_path, buffer, 0, &wmImp, system );

    if (status)
    {
        if (status == STATUS_DLL_NOT_FOUND)
            ERR("Library %s (which is needed by %s) not found\n",
                name, debugstr_w(wm->ldr.FullDllName.Buffer));
        else
            ERR("Loading library %s (which is needed by %s) failed (error %lx).\n",
                name, debugstr_w(wm->ldr.FullDllName.Buffer), status);
        return FALSE;
    }

    /* unprotect the import address table since it can be located in
     * readonly section */
    while (import_list[protect_size].u1.Ordinal) protect_size++;
    protect_base = thunk_list;
    protect_size *= sizeof(*thunk_list);
    NtProtectVirtualMemory( NtCurrentProcess(), &protect_base,
                            &protect_size, PAGE_READWRITE, &protect_old );

    imp_mod = wmImp->ldr.DllBase;
    exports = RtlImageDirectoryEntryToData( imp_mod, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &exp_size );

    if (!exports)
    {
        /* set all imported function to deadbeef */
        while (import_list->u1.Ordinal)
        {
            if (IMAGE_SNAP_BY_ORDINAL(import_list->u1.Ordinal))
            {
                int ordinal = IMAGE_ORDINAL(import_list->u1.Ordinal);
                WARN("No implementation for %s.%d", name, ordinal );
                thunk_list->u1.Function = allocate_stub( name, IntToPtr(ordinal) );
            }
            else
            {
                IMAGE_IMPORT_BY_NAME *pe_name = get_rva( module, (DWORD)import_list->u1.AddressOfData );
                WARN("No implementation for %s.%s", name, pe_name->Name );
                thunk_list->u1.Function = allocate_stub( name, (const char*)pe_name->Name );
            }
            WARN(" imported from %s, allocating stub %p\n",
                 debugstr_w(wm->ldr.FullDllName.Buffer),
                 (void *)thunk_list->u1.Function );
            import_list++;
            thunk_list++;
        }
        goto done;
    }

    while (import_list->u1.Ordinal)
    {
        if (IMAGE_SNAP_BY_ORDINAL(import_list->u1.Ordinal))
        {
            int ordinal = IMAGE_ORDINAL(import_list->u1.Ordinal);

            thunk_list->u1.Function = (ULONG_PTR)find_ordinal_export( imp_mod, exports, exp_size,
                                                                      ordinal - exports->Base, load_path, wm, FALSE );
            if (!thunk_list->u1.Function)
            {
                thunk_list->u1.Function = allocate_stub( name, IntToPtr(ordinal) );
                WARN("No implementation for %s.%d imported from %s, setting to %p\n",
                     name, ordinal, debugstr_w(wm->ldr.FullDllName.Buffer),
                     (void *)thunk_list->u1.Function );
            }
            TRACE_(imports)("--- Ordinal %s.%d = %p\n", name, ordinal, (void *)thunk_list->u1.Function );
        }
        else  /* import by name */
        {
            IMAGE_IMPORT_BY_NAME *pe_name;
            pe_name = get_rva( module, (DWORD)import_list->u1.AddressOfData );
            thunk_list->u1.Function = (ULONG_PTR)find_named_export( imp_mod, exports, exp_size,
                                                                    (const char*)pe_name->Name,
                                                                    pe_name->Hint, load_path, wm, FALSE );
            if (!thunk_list->u1.Function)
            {
                thunk_list->u1.Function = allocate_stub( name, (const char*)pe_name->Name );
                WARN("No implementation for %s.%s imported from %s, setting to %p\n",
                     name, pe_name->Name, debugstr_w(wm->ldr.FullDllName.Buffer),
                     (void *)thunk_list->u1.Function );
            }
#if defined(__x86_64__) && !defined(__arm64ec__)
            /* MyOS: how user32 hands back what a window procedure said, a hundred thousand times while a program builds its windows: the function
             * itself, not the stub that goes through the kernel to it (what programs look up stays the stub) */
            if (wmImp->ldr.DdagNode == node_ntdll && pe_name->Name[0] == 'N' && !strcmp( (const char *)pe_name->Name, "NtCallbackReturn" ))
                thunk_list->u1.Function = (ULONG_PTR)NtCallbackReturn;
#endif
            TRACE_(imports)("--- %s %s.%d = %p\n",
                            pe_name->Name, name, pe_name->Hint, (void *)thunk_list->u1.Function);
        }
        import_list++;
        thunk_list++;
    }

done:
    /* restore old protection of the import address table */
    NtProtectVirtualMemory( NtCurrentProcess(), &protect_base, &protect_size, protect_old, &protect_old );
    *pwm = wmImp;
    return TRUE;
}


/***********************************************************************
 *           create_module_activation_context
 */
static NTSTATUS create_module_activation_context( LDR_DATA_TABLE_ENTRY *module )
{
    NTSTATUS status;
    LDR_RESOURCE_INFO info;
    const IMAGE_RESOURCE_DATA_ENTRY *entry;

    info.Type = RT_MANIFEST;
    info.Name = ISOLATIONAWARE_MANIFEST_RESOURCE_ID;
    info.Language = 0;
    if (!(status = LdrFindResource_U( module->DllBase, &info, 3, &entry )))
    {
        ACTCTXW ctx;
        ctx.cbSize   = sizeof(ctx);
        ctx.lpSource = NULL;
        ctx.dwFlags  = ACTCTX_FLAG_RESOURCE_NAME_VALID | ACTCTX_FLAG_HMODULE_VALID;
        ctx.hModule  = module->DllBase;
        ctx.lpResourceName = (LPCWSTR)ISOLATIONAWARE_MANIFEST_RESOURCE_ID;
        status = RtlCreateActivationContext( &module->ActivationContext, &ctx );
    }
    return status;
}


/*************************************************************************
 *		is_dll_native_subsystem
 *
 * Check if dll is a proper native driver.
 * Some dlls (corpol.dll from IE6 for instance) are incorrectly marked as native
 * while being perfectly normal DLLs.  This heuristic should catch such breakages.
 */
static BOOL is_dll_native_subsystem( LDR_DATA_TABLE_ENTRY *mod, const IMAGE_NT_HEADERS *nt, LPCWSTR filename )
{
    const IMAGE_IMPORT_DESCRIPTOR *imports;
    DWORD i, size;

    if (nt->OptionalHeader.Subsystem != IMAGE_SUBSYSTEM_NATIVE) return FALSE;
    if (nt->OptionalHeader.SectionAlignment < page_size) return TRUE;
    if (mod->Flags & LDR_WINE_INTERNAL) return TRUE;

    if ((imports = RtlImageDirectoryEntryToData( mod->DllBase, TRUE,
                                                 IMAGE_DIRECTORY_ENTRY_IMPORT, &size )))
    {
        for (i = 0; imports[i].Name; i++)
            if (is_import_dll_system( mod, &imports[i] ))
            {
                TRACE( "%s imports system dll, assuming not native\n", debugstr_w(filename) );
                return FALSE;
            }
    }
    return TRUE;
}

/*************************************************************************
 *		alloc_tls_slot
 *
 * Allocate a TLS slot for a newly-loaded module.
 * The loader_section must be locked while calling this function.
 */
static BOOL alloc_tls_slot( LDR_DATA_TABLE_ENTRY *mod )
{
    const IMAGE_TLS_DIRECTORY *dir;
    ULONG i, size;
    void *new_ptr;
    UINT old_module_count = tls_module_count;
    HANDLE thread = NULL, next;

    if (!(dir = RtlImageDirectoryEntryToData( mod->DllBase, TRUE, IMAGE_DIRECTORY_ENTRY_TLS, &size )))
        return FALSE;

    size = dir->EndAddressOfRawData - dir->StartAddressOfRawData;
    if (!size && !dir->SizeOfZeroFill && !dir->AddressOfCallBacks) return FALSE;

    for (i = 0; i < tls_module_count; i++)
    {
        if (!tls_dirs[i].StartAddressOfRawData && !tls_dirs[i].EndAddressOfRawData &&
            !tls_dirs[i].SizeOfZeroFill && !tls_dirs[i].AddressOfCallBacks)
            break;
    }

    TRACE( "module %p data %p-%p zerofill %lu index %p callback %p flags %lx -> slot %lu\n", mod->DllBase,
           (void *)dir->StartAddressOfRawData, (void *)dir->EndAddressOfRawData, dir->SizeOfZeroFill,
           (void *)dir->AddressOfIndex, (void *)dir->AddressOfCallBacks, dir->Characteristics, i );

    if (i == tls_module_count)
    {
        UINT new_count = tls_module_count * 2;

        new_ptr = RtlReAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, tls_dirs,
                                     new_count * sizeof(*tls_dirs) );
        if (!new_ptr) return FALSE;
        tls_dirs = new_ptr;
        tls_module_count = new_count;
    }

    /* allocate the data block in all running threads */
    while (!NtGetNextThread( GetCurrentProcess(), thread, THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &next ))
    {
        THREAD_BASIC_INFORMATION tbi;
        TEB *teb;

        if (thread) NtClose( thread );
        thread = next;
        if (NtQueryInformationThread( thread, ThreadBasicInformation, &tbi, sizeof(tbi), NULL ) || !tbi.TebBaseAddress)
        {
            ERR( "NtQueryInformationThread failed.\n" );
            continue;
        }
        teb = tbi.TebBaseAddress;
        if (!teb->ThreadLocalStoragePointer)
        {
            /* Thread is not initialized by loader yet or already teared down. */
            TRACE( "thread %04lx NULL tls block.\n", HandleToULong(tbi.ClientId.UniqueThread) );
            continue;
        }

        if (old_module_count < tls_module_count)
        {
            void **old = teb->ThreadLocalStoragePointer;
            void **new = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, tls_module_count * sizeof(*new));

            if (!new) return FALSE;
            if (old) memcpy( new, old, old_module_count * sizeof(*new) );
            teb->ThreadLocalStoragePointer = new;
            TRACE( "thread %04lx tls block %p -> %p\n", HandleToULong(teb->ClientId.UniqueThread), old, new );
            /* FIXME: can't free old block here, should be freed at thread exit */
        }

        if (!(new_ptr = RtlAllocateHeap( GetProcessHeap(), 0, size + dir->SizeOfZeroFill ))) return -1;
        memcpy( new_ptr, (void *)dir->StartAddressOfRawData, size );
        memset( (char *)new_ptr + size, 0, dir->SizeOfZeroFill );

        TRACE( "thread %04lx slot %lu: %lu/%lu bytes at %p\n",
               HandleToULong(teb->ClientId.UniqueThread), i, size, dir->SizeOfZeroFill, new_ptr );

        RtlFreeHeap( GetProcessHeap(), 0,
                     InterlockedExchangePointer( (void **)teb->ThreadLocalStoragePointer + i, new_ptr ));
    }
    if (thread) NtClose( thread );

    *(DWORD *)dir->AddressOfIndex = i;
    tls_dirs[i] = *dir;
    return TRUE;
}


/*************************************************************************
 *		free_tls_slot
 *
 * Free the module TLS slot on unload.
 * The loader_section must be locked while calling this function.
 */
static void free_tls_slot( LDR_DATA_TABLE_ENTRY *mod )
{
    const IMAGE_TLS_DIRECTORY *dir;
    ULONG i, size;

    if (mod->TlsIndex != -1)
        return;
    if (!(dir = RtlImageDirectoryEntryToData( mod->DllBase, TRUE, IMAGE_DIRECTORY_ENTRY_TLS, &size )))
        return;

    i = *(ULONG*)dir->AddressOfIndex;
    assert( i < tls_module_count );
    memset( &tls_dirs[i], 0, sizeof(tls_dirs[i]) );
}


/****************************************************************
 *       fixup_imports_ilonly
 *
 * Fixup imports for an IL-only module. All we do is import mscoree.
 * The loader_section must be locked while calling this function.
 */
static NTSTATUS fixup_imports_ilonly( WINE_MODREF *wm, LPCWSTR load_path, void **entry )
{
    NTSTATUS status;
    void *proc;
    const char *name;
    WINE_MODREF *imp;

    if (!(wm->ldr.Flags & LDR_DONT_RESOLVE_REFS)) return STATUS_SUCCESS;  /* already done */
    wm->ldr.Flags &= ~LDR_DONT_RESOLVE_REFS;

    assert( !wm->ldr.DdagNode->Dependencies.Tail );
    if (!(status = load_dll( load_path, L"mscoree.dll", 0, &imp, FALSE ))
          && !add_module_dependency_after( wm->ldr.DdagNode, imp->ldr.DdagNode, NULL ))
        status = STATUS_NO_MEMORY;
    if (status)
    {
        ERR( "mscoree.dll not found, IL-only binary %s cannot be loaded\n",
             debugstr_w(wm->ldr.BaseDllName.Buffer) );
        return status;
    }

    TRACE( "loaded mscoree for %s\n", debugstr_w(wm->ldr.FullDllName.Buffer) );

    name = (wm->ldr.Flags & LDR_IMAGE_IS_DLL) ? "_CorDllMain" : "_CorExeMain";
    if (!(proc = RtlFindExportedRoutineByName( imp->ldr.DllBase, name ))) return STATUS_PROCEDURE_NOT_FOUND;
    *entry = proc;
    return STATUS_SUCCESS;
}


/****************************************************************
 *       fixup_imports
 *
 * Fixup all imports of a given module.
 * The loader_section must be locked while calling this function.
 */
static NTSTATUS fixup_imports( WINE_MODREF *wm, LPCWSTR load_path )
{
    const IMAGE_IMPORT_DESCRIPTOR *imports;
    SINGLE_LIST_ENTRY *dep_after;
    WINE_MODREF *imp;
    int i, nb_imports;
    DWORD size;
    NTSTATUS status;
    ULONG_PTR cookie;
    ULONGLONG start_us = 0;

    if (!(wm->ldr.Flags & LDR_DONT_RESOLVE_REFS)) return STATUS_SUCCESS;  /* already done */
    wm->ldr.Flags &= ~LDR_DONT_RESOLVE_REFS;
    if (loader_startup_log_enabled())
    {
        char name_a[96];
        loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
        start_us = loader_now_us();
        loader_startup_logf( "fixup_imports enter %s", name_a[0] ? name_a : "(null)" );
    }

    if (alloc_tls_slot( &wm->ldr )) wm->ldr.TlsIndex = -1;

    if (!(imports = RtlImageDirectoryEntryToData( wm->ldr.DllBase, TRUE,
                                                  IMAGE_DIRECTORY_ENTRY_IMPORT, &size )))
    {
        if (loader_startup_log_enabled())
            loader_startup_log_module( "fixup_imports no-directory", wm->ldr.BaseDllName.Buffer );
        return STATUS_SUCCESS;
    }

    nb_imports = 0;
    while (imports[nb_imports].Name && imports[nb_imports].FirstThunk) nb_imports++;

    if (!nb_imports)
    {
        if (loader_startup_log_enabled())
            loader_startup_log_module( "fixup_imports no-imports", wm->ldr.BaseDllName.Buffer );
        return STATUS_SUCCESS;  /* no imports */
    }
    loader_startup_logf( "fixup_imports descriptors=%d", nb_imports );

    if (!create_module_activation_context( &wm->ldr ))
        RtlActivateActivationContext( 0, wm->ldr.ActivationContext, &cookie );

    /* load the imported modules. They are automatically
     * added to the modref list of the process.
     */
    status = STATUS_SUCCESS;
    for (i = 0; i < nb_imports; i++)
    {
        dep_after = wm->ldr.DdagNode->Dependencies.Tail;
        if (!import_dll( wm, &imports[i], load_path, &imp ))
            status = STATUS_DLL_NOT_FOUND;
        else if (imp && imp->ldr.DdagNode != node_ntdll && imp->ldr.DdagNode != node_kernel32)
            add_module_dependency_after( wm->ldr.DdagNode, imp->ldr.DdagNode, dep_after );
    }
    if (wm->ldr.ActivationContext) RtlDeactivateActivationContext( 0, cookie );
    if (loader_startup_log_enabled())
    {
        char name_a[96];
        ULONGLONG dt = loader_now_us() - start_us;
        loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
        loader_startup_logf( "fixup_imports leave %s status=0x%lx imports=%d took=%llu.%03llu",
                             name_a[0] ? name_a : "(null)", status, nb_imports,
                             dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
    }
    return status;
}


/*************************************************************************
 *		alloc_module
 *
 * Allocate a WINE_MODREF structure and add it to the process list
 * The loader_section must be locked while calling this function.
 */
static WINE_MODREF *alloc_module( HMODULE hModule, const UNICODE_STRING *nt_name, BOOL builtin )
{
    WCHAR *buffer;
    WINE_MODREF *wm;
    const WCHAR *p;
    const IMAGE_NT_HEADERS *nt = RtlImageNtHeader(hModule);

    if (!(wm = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*wm) ))) return NULL;

    wm->ldr.DllBase       = hModule;
    wm->ldr.SizeOfImage   = nt->OptionalHeader.SizeOfImage;
    wm->ldr.Flags         = LDR_DONT_RESOLVE_REFS | (builtin ? LDR_WINE_INTERNAL : 0);
    wm->ldr.TlsIndex      = 0;
    wm->ldr.LoadCount     = 1;
    wm->CheckSum          = nt->OptionalHeader.CheckSum;
    wm->ldr.TimeDateStamp = nt->FileHeader.TimeDateStamp;

    if (!(buffer = RtlAllocateHeap( GetProcessHeap(), 0, nt_name->Length - 3 * sizeof(WCHAR) )))
    {
        RtlFreeHeap( GetProcessHeap(), 0, wm );
        return NULL;
    }

    if (!(wm->ldr.DdagNode = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*wm->ldr.DdagNode) )))
    {
        RtlFreeHeap( GetProcessHeap(), 0, buffer );
        RtlFreeHeap( GetProcessHeap(), 0, wm );
        return NULL;
    }
    InitializeListHead(&wm->ldr.DdagNode->Modules);
    InsertTailList(&wm->ldr.DdagNode->Modules, &wm->ldr.NodeModuleLink);

    if (nt_name->Length >= 8 * sizeof(WCHAR) && !wcsncmp(nt_name->Buffer + 4, L"UNC\\", 4))
    {
        buffer[0] = '\\';
        memcpy( buffer + 1, nt_name->Buffer + 7 /* \??\UNC prefix */, nt_name->Length - 7 * sizeof(WCHAR) );
        buffer[nt_name->Length/sizeof(WCHAR) - 6] = 0;
    }
    else
    {
        memcpy( buffer, nt_name->Buffer + 4 /* \??\ prefix */, nt_name->Length - 4 * sizeof(WCHAR) );
        buffer[nt_name->Length/sizeof(WCHAR) - 4] = 0;
    }
    if ((p = wcsrchr( buffer, '\\' ))) p++;
    else p = buffer;
    RtlInitUnicodeString( &wm->ldr.FullDllName, buffer );
    RtlInitUnicodeString( &wm->ldr.BaseDllName, p );

    if (!is_dll_native_subsystem( &wm->ldr, nt, p ))
    {
        if (nt->FileHeader.Characteristics & IMAGE_FILE_DLL)
            wm->ldr.Flags |= LDR_IMAGE_IS_DLL;
        if (nt->OptionalHeader.AddressOfEntryPoint)
            wm->ldr.EntryPoint = (char *)hModule + nt->OptionalHeader.AddressOfEntryPoint;
    }

    InsertTailList(&NtCurrentTeb()->Peb->LdrData->InLoadOrderModuleList,
                   &wm->ldr.InLoadOrderLinks);
    InsertTailList(&NtCurrentTeb()->Peb->LdrData->InMemoryOrderModuleList,
                   &wm->ldr.InMemoryOrderLinks);
    InsertTailList(&hash_table[hash_basename( &wm->ldr.BaseDllName )], &wm->ldr.HashLinks);
    RtlEnterCriticalSection( &modtree_section );
    if (rtl_rb_tree_put( &base_address_index_tree, wm->ldr.DllBase, &wm->ldr.BaseAddressIndexNode, base_address_compare ))
        ERR( "rtl_rb_tree_put failed.\n" );
    RtlLeaveCriticalSection( &modtree_section );
    /* wait until init is called for inserting into InInitializationOrderModuleList */

    if (!(nt->OptionalHeader.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_NX_COMPAT))
    {
        ULONG flags = MEM_EXECUTE_OPTION_ENABLE;
        WARN( "disabling no-exec because of %s\n", debugstr_w(wm->ldr.BaseDllName.Buffer) );
        NtSetInformationProcess( GetCurrentProcess(), ProcessExecuteFlags, &flags, sizeof(flags) );
    }
    return wm;
}


/*************************************************************************
 *              alloc_thread_tls
 *
 * Allocate the per-thread structure for module TLS storage.
 */
static NTSTATUS alloc_thread_tls(void)
{
    void **pointers;
    UINT i, size;

    if (!(pointers = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY,
                                      tls_module_count * sizeof(*pointers) )))
        return STATUS_NO_MEMORY;

    for (i = 0; i < tls_module_count; i++)
    {
        const IMAGE_TLS_DIRECTORY *dir = &tls_dirs[i];

        if (!dir) continue;
        size = dir->EndAddressOfRawData - dir->StartAddressOfRawData;
        if (!size && !dir->SizeOfZeroFill) continue;

        if (!(pointers[i] = RtlAllocateHeap( GetProcessHeap(), 0, size + dir->SizeOfZeroFill )))
        {
            while (i) RtlFreeHeap( GetProcessHeap(), 0, pointers[--i] );
            RtlFreeHeap( GetProcessHeap(), 0, pointers );
            return STATUS_NO_MEMORY;
        }
        memcpy( pointers[i], (void *)dir->StartAddressOfRawData, size );
        memset( (char *)pointers[i] + size, 0, dir->SizeOfZeroFill );

        TRACE( "slot %u: %u/%lu bytes at %p\n", i, size, dir->SizeOfZeroFill, pointers[i] );
    }
    NtCurrentTeb()->ThreadLocalStoragePointer = pointers;
    return STATUS_SUCCESS;
}


/*************************************************************************
 *              call_tls_callbacks
 */
static void call_tls_callbacks( HMODULE module, UINT reason )
{
    const IMAGE_TLS_DIRECTORY *dir;
    const PIMAGE_TLS_CALLBACK *callback;
    ULONG dirsize;

    dir = RtlImageDirectoryEntryToData( module, TRUE, IMAGE_DIRECTORY_ENTRY_TLS, &dirsize );
    if (!dir || !dir->AddressOfCallBacks) return;

    for (callback = (const PIMAGE_TLS_CALLBACK *)dir->AddressOfCallBacks; *callback; callback++)
    {
        TRACE_(relay)("\1Call TLS callback (proc=%p,module=%p,reason=%s,reserved=0)\n",
                      *callback, module, reason_names[reason] );
        __TRY
        {
            call_dll_entry_point( (DLLENTRYPROC)*callback, module, reason, NULL );
        }
        __EXCEPT_ALL
        {
            TRACE_(relay)("\1exception %08lx in TLS callback (proc=%p,module=%p,reason=%s,reserved=0)\n",
                          GetExceptionCode(), callback, module, reason_names[reason] );
            return;
        }
        __ENDTRY
        TRACE_(relay)("\1Ret  TLS callback (proc=%p,module=%p,reason=%s,reserved=0)\n",
                      *callback, module, reason_names[reason] );
    }
}

/*************************************************************************
 *              MODULE_InitDLL
 */
static NTSTATUS MODULE_InitDLL( WINE_MODREF *wm, UINT reason, LPVOID lpReserved )
{
    WCHAR mod_name[64];
    NTSTATUS status = STATUS_SUCCESS;
    DLLENTRYPROC entry = wm->ldr.EntryPoint;
    void *module = wm->ldr.DllBase;
    BOOL retv = FALSE;
    ULONG_PTR current_rsp = 0;
    ULONGLONG start_us = 0;

    /* Skip calls for modules loaded with special load flags */

    if (wm->ldr.Flags & LDR_DONT_RESOLVE_REFS) return STATUS_SUCCESS;
    if (loader_startup_log_enabled())
    {
        char name_a[96];
        loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
        start_us = loader_now_us();
        loader_startup_logf( "DllMain enter %s reason=%u entry=%p module=%p",
                             name_a[0] ? name_a : "(null)", reason, entry, module );
    }
    if (loader_trace_module_name( wm->ldr.BaseDllName.Buffer ))
        DbgPrint("[WINE-LDR] MODULE_InitDLL enter %s reason=%u entry=%p module=%p\n",
                 debugstr_w( wm->ldr.BaseDllName.Buffer ), reason, entry, module);
    if (wm->ldr.TlsIndex == -1) call_tls_callbacks( wm->ldr.DllBase, reason );
    if (!entry)
    {
        if (loader_startup_log_enabled())
        {
            char name_a[96];
            ULONGLONG dt = loader_now_us() - start_us;
            loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
            loader_startup_logf( "DllMain skip %s reason=%u no-entry took=%llu.%03llu",
                                 name_a[0] ? name_a : "(null)", reason,
                                 dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
        }
        return STATUS_SUCCESS;
    }

    if (TRACE_ON(relay))
    {
        size_t len = min( wm->ldr.BaseDllName.Length, sizeof(mod_name)-sizeof(WCHAR) );
        memcpy( mod_name, wm->ldr.BaseDllName.Buffer, len );
        mod_name[len / sizeof(WCHAR)] = 0;
        TRACE_(relay)("\1Call PE DLL (proc=%p,module=%p %s,reason=%s,res=%p)\n",
                      entry, module, debugstr_w(mod_name), reason_names[reason], lpReserved );
    }
    else TRACE("(%p %s,%s,%p) - CALL\n", module, debugstr_w(wm->ldr.BaseDllName.Buffer),
               reason_names[reason], lpReserved );

    #if defined(__aarch64__) || defined(__arm64ec__)
    __asm__ volatile( "mov %0, sp" : "=r"(current_rsp) );
#else
    __asm__ volatile( "movq %%rsp,%0" : "=r"(current_rsp) );
#endif
    if (loader_trace_module_name( wm->ldr.BaseDllName.Buffer ))
        DbgPrint("[WINE-LDR] MODULE_InitDLL stack %s rsp=%p stack_limit=%p stack_base=%p teb=%p\n",
                 debugstr_w( wm->ldr.BaseDllName.Buffer ), (void *)current_rsp,
                 NtCurrentTeb()->Tib.StackLimit, NtCurrentTeb()->Tib.StackBase, NtCurrentTeb());

    __TRY
    {
        retv = call_dll_entry_point( entry, module, reason, lpReserved );
        if (!retv)
            status = STATUS_DLL_INIT_FAILED;
    }
    __EXCEPT_ALL
    {
        status = GetExceptionCode();
        TRACE_(relay)("\1exception %08lx in PE entry point (proc=%p,module=%p,reason=%s,res=%p)\n",
                      status, entry, module, reason_names[reason], lpReserved );
    }
    __ENDTRY

    /* The state of the module list may have changed due to the call
       to the dll. We cannot assume that this module has not been
       deleted.  */
    if (TRACE_ON(relay))
        TRACE_(relay)("\1Ret  PE DLL (proc=%p,module=%p %s,reason=%s,res=%p) retval=%x\n",
                      entry, module, debugstr_w(mod_name), reason_names[reason], lpReserved, retv );
    else
        TRACE("(%p,%s,%p) - RETURN %d\n", module, reason_names[reason], lpReserved, retv );
    if (loader_trace_module_name( wm->ldr.BaseDllName.Buffer ))
        DbgPrint("[WINE-LDR] MODULE_InitDLL leave %s reason=%u status=0x%lx ret=%d flags=0x%lx\n",
                 debugstr_w( wm->ldr.BaseDllName.Buffer ), reason, status, retv, wm->ldr.Flags);
    if (loader_startup_log_enabled())
    {
        char name_a[96];
        ULONGLONG dt = loader_now_us() - start_us;
        loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
        loader_startup_logf( "DllMain leave %s reason=%u status=0x%lx ret=%d took=%llu.%03llu",
                             name_a[0] ? name_a : "(null)", reason, status, retv,
                             dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
    }

    return status;
}


/*************************************************************************
 *		process_attach
 *
 * Send the process attach notification to all DLLs the given module
 * depends on (recursively). This is somewhat complicated due to the fact that
 *
 * - we have to respect the module dependencies, i.e. modules implicitly
 *   referenced by another module have to be initialized before the module
 *   itself can be initialized
 *
 * - the initialization routine of a DLL can itself call LoadLibrary,
 *   thereby introducing a whole new set of dependencies (even involving
 *   the 'old' modules) at any time during the whole process
 *
 * (Note that this routine can be recursively entered not only directly
 *  from itself, but also via LoadLibrary from one of the called initialization
 *  routines.)
 *
 * Furthermore, we need to rearrange the main WINE_MODREF list to allow
 * the process *detach* notifications to be sent in the correct order.
 * This must not only take into account module dependencies, but also
 * 'hidden' dependencies created by modules calling LoadLibrary in their
 * attach notification routine.
 *
 * The strategy is rather simple: we move a WINE_MODREF to the head of the
 * list after the attach notification has returned.  This implies that the
 * detach notifications are called in the reverse of the sequence the attach
 * notifications *returned*.
 *
 * The loader_section must be locked while calling this function.
 */
static NTSTATUS process_attach( LDR_DDAG_NODE *node, LPVOID lpReserved )
{
    NTSTATUS status = STATUS_SUCCESS;
    LDR_DATA_TABLE_ENTRY *mod;
    ULONG_PTR cookie;
    WINE_MODREF *wm;
    ULONGLONG start_us = 0;
    ULONGLONG attach_start_us = 0, phase_start_us = 0;
    char attach_name[96];
    BOOL attach_debug = FALSE;

    if (process_detaching) return status;

    mod = CONTAINING_RECORD( node->Modules.Flink, LDR_DATA_TABLE_ENTRY, NodeModuleLink );
    wm = CONTAINING_RECORD( mod, WINE_MODREF, ldr );
    loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, attach_name, sizeof(attach_name) );
    attach_debug = MYOS_WINE_DEBUG && attach_name[0];
    if (attach_debug)
    {
        attach_start_us = loader_now_us();
        DbgPrint("[WINE-LDR] attach enter %s node=%p flags=0x%lx loadcount=%ld\n",
                 attach_name, node, wm->ldr.Flags, wm->ldr.LoadCount);
    }
    if (loader_startup_log_enabled())
    {
        char name_a[96];
        loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
        start_us = loader_now_us();
        loader_startup_logf( "process_attach enter %s flags=0x%lx loadcount=%ld",
                             name_a[0] ? name_a : "(null)", wm->ldr.Flags, wm->ldr.LoadCount );
    }

    /* Skip initialization entirely if requested */
    if (wm->ldr.Flags & LDR_DONT_RESOLVE_REFS)
    {
        if (attach_debug)
            DbgPrint("[WINE-LDR] attach skip %s dont-resolve flags=0x%lx\n",
                     attach_name, wm->ldr.Flags);
        if (loader_startup_log_enabled())
            loader_startup_log_module( "process_attach skip dont-resolve", wm->ldr.BaseDllName.Buffer );
        return status;
    }

    /* prevent infinite recursion in case of cyclical dependencies */
    if (    ( wm->ldr.Flags & LDR_LOAD_IN_PROGRESS )
         || ( wm->ldr.Flags & LDR_PROCESS_ATTACHED ) )
    {
        if (attach_debug)
            DbgPrint("[WINE-LDR] attach skip %s already-active flags=0x%lx took=%llu.%03llu\n",
                     attach_name, wm->ldr.Flags,
                     (loader_now_us() - attach_start_us) / 1000000ULL,
                     ((loader_now_us() - attach_start_us) / 1000ULL) % 1000ULL);
        if (loader_startup_log_enabled())
            loader_startup_log_module( "process_attach skip already-active", wm->ldr.BaseDllName.Buffer );
        return status;
    }

    TRACE("(%s,%p) - START\n", debugstr_w(wm->ldr.BaseDllName.Buffer), lpReserved );
    if (loader_trace_module_name( wm->ldr.BaseDllName.Buffer ))
        DbgPrint("[WINE-LDR] process_attach start %s node=%p flags=0x%lx loadcount=%ld\n",
                 debugstr_w( wm->ldr.BaseDllName.Buffer ), node, wm->ldr.Flags, wm->ldr.LoadCount);

    /* Tag current MODREF to prevent recursive loop */
    wm->ldr.Flags |= LDR_LOAD_IN_PROGRESS;
    if (lpReserved) wm->ldr.LoadCount = -1;  /* pin it if imported by the main exe */
    if (wm->ldr.ActivationContext)
    {
        if (attach_debug)
        {
            phase_start_us = loader_now_us();
            DbgPrint("[WINE-LDR] attach actctx begin %s\n", attach_name);
        }
        RtlActivateActivationContext( 0, wm->ldr.ActivationContext, &cookie );
        if (attach_debug)
            DbgPrint("[WINE-LDR] attach actctx done %s took=%llu.%03llu\n",
                     attach_name,
                     (loader_now_us() - phase_start_us) / 1000000ULL,
                     ((loader_now_us() - phase_start_us) / 1000ULL) % 1000ULL);
    }

    /* Recursively attach all DLLs this one depends on */
    if (attach_debug)
    {
        phase_start_us = loader_now_us();
        DbgPrint("[WINE-LDR] attach deps begin %s\n", attach_name);
    }
    status = walk_node_dependencies( node, lpReserved, process_attach );
    if (attach_debug)
        DbgPrint("[WINE-LDR] attach deps done %s status=0x%lx took=%llu.%03llu\n",
                 attach_name, status,
                 (loader_now_us() - phase_start_us) / 1000000ULL,
                 ((loader_now_us() - phase_start_us) / 1000ULL) % 1000ULL);

    if (!wm->ldr.InInitializationOrderLinks.Flink)
        InsertTailList(&NtCurrentTeb()->Peb->LdrData->InInitializationOrderModuleList,
                &wm->ldr.InInitializationOrderLinks);

    /* Call DLL entry point */
    if (status == STATUS_SUCCESS)
    {
        if (attach_debug)
        {
            phase_start_us = loader_now_us();
            DbgPrint("[WINE-LDR] attach notify begin %s\n", attach_name);
        }
        call_ldr_notifications( LDR_DLL_NOTIFICATION_REASON_LOADED, &wm->ldr );
        if (attach_debug)
            DbgPrint("[WINE-LDR] attach notify done %s took=%llu.%03llu\n",
                     attach_name,
                      (loader_now_us() - phase_start_us) / 1000000ULL,
                      ((loader_now_us() - phase_start_us) / 1000ULL) % 1000ULL);
        if (attach_debug)
        {
            phase_start_us = loader_now_us();
            DbgPrint("[WINE-LDR] attach dllmain begin %s entry=%p\n", attach_name, wm->ldr.EntryPoint);
        }
        status = MODULE_InitDLL( wm, DLL_PROCESS_ATTACH, lpReserved );
        if (attach_debug)
            DbgPrint("[WINE-LDR] attach dllmain done %s status=0x%lx took=%llu.%03llu\n",
                     attach_name, status,
                      (loader_now_us() - phase_start_us) / 1000000ULL,
                      ((loader_now_us() - phase_start_us) / 1000ULL) % 1000ULL);
        if (status == STATUS_SUCCESS)
        {
            wm->ldr.Flags |= LDR_PROCESS_ATTACHED;
        }
        else
        {
            MODULE_InitDLL( wm, DLL_PROCESS_DETACH, lpReserved );
            call_ldr_notifications( LDR_DLL_NOTIFICATION_REASON_UNLOADED, &wm->ldr );

            /* point to the name so LdrInitializeThunk can print it */
            last_failed_modref = wm;
            WARN("Initialization of %s failed\n", debugstr_w(wm->ldr.BaseDllName.Buffer));
        }
    }

    if (wm->ldr.ActivationContext)
    {
        if (attach_debug)
        {
            phase_start_us = loader_now_us();
            DbgPrint("[WINE-LDR] attach deactctx begin %s\n", attach_name);
        }
        RtlDeactivateActivationContext( 0, cookie );
        if (attach_debug)
            DbgPrint("[WINE-LDR] attach deactctx done %s took=%llu.%03llu\n",
                     attach_name,
                     (loader_now_us() - phase_start_us) / 1000000ULL,
                     ((loader_now_us() - phase_start_us) / 1000ULL) % 1000ULL);
    }
    /* Remove recursion flag */
    wm->ldr.Flags &= ~LDR_LOAD_IN_PROGRESS;

    TRACE("(%s,%p) - END\n", debugstr_w(wm->ldr.BaseDllName.Buffer), lpReserved );
    if (loader_trace_module_name( wm->ldr.BaseDllName.Buffer ))
        DbgPrint("[WINE-LDR] process_attach end %s status=0x%lx flags=0x%lx\n",
                 debugstr_w( wm->ldr.BaseDllName.Buffer ), status, wm->ldr.Flags);
    if (attach_debug)
        DbgPrint("[WINE-LDR] attach leave %s status=0x%lx flags=0x%lx took=%llu.%03llu\n",
                 attach_name, status, wm->ldr.Flags,
                (loader_now_us() - attach_start_us) / 1000000ULL,
                ((loader_now_us() - attach_start_us) / 1000ULL) % 1000ULL);
    if (loader_startup_log_enabled())
    {
        char name_a[96];
        ULONGLONG dt = loader_now_us() - start_us;
        loader_wstr_to_ascii( wm->ldr.BaseDllName.Buffer, name_a, sizeof(name_a) );
        loader_startup_logf( "process_attach leave %s status=0x%lx flags=0x%lx took=%llu.%03llu",
                             name_a[0] ? name_a : "(null)", status, wm->ldr.Flags,
                             dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
    }
    return status;
}


/*************************************************************************
 *		process_detach
 *
 * Send DLL process detach notifications.  See the comment about calling
 * sequence at process_attach.
 */
static void process_detach(void)
{
    PLIST_ENTRY mark, entry;
    PLDR_DATA_TABLE_ENTRY mod;

    mark = &NtCurrentTeb()->Peb->LdrData->InInitializationOrderModuleList;
    do
    {
        for (entry = mark->Blink; entry != mark; entry = entry->Blink)
        {
            mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY,
                                    InInitializationOrderLinks);
            /* Check whether to detach this DLL */
            if ( !(mod->Flags & LDR_PROCESS_ATTACHED) )
                continue;
            if ( mod->LoadCount && !process_detaching )
                continue;

            /* Call detach notification */
            mod->Flags &= ~LDR_PROCESS_ATTACHED;
            MODULE_InitDLL( CONTAINING_RECORD(mod, WINE_MODREF, ldr), 
                            DLL_PROCESS_DETACH, ULongToPtr(process_detaching) );
            call_ldr_notifications( LDR_DLL_NOTIFICATION_REASON_UNLOADED, mod );

            /* Restart at head of WINE_MODREF list, as entries might have
               been added and/or removed while performing the call ... */
            break;
        }
    } while (entry != mark);
}

/*************************************************************************
 *		thread_attach
 *
 * Send DLL thread attach notifications. These are sent in the
 * reverse sequence of process detach notification.
 * The loader_section must be locked while calling this function.
 */
static void thread_attach(void)
{
    PLIST_ENTRY mark, entry;
    PLDR_DATA_TABLE_ENTRY mod;

    mark = &NtCurrentTeb()->Peb->LdrData->InInitializationOrderModuleList;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY,
                                InInitializationOrderLinks);
        if ( !(mod->Flags & LDR_PROCESS_ATTACHED) )
            continue;
        if ( mod->Flags & LDR_NO_DLL_CALLS )
            continue;

        MODULE_InitDLL( CONTAINING_RECORD(mod, WINE_MODREF, ldr), DLL_THREAD_ATTACH, NULL );
    }
}

/******************************************************************
 *		LdrDisableThreadCalloutsForDll (NTDLL.@)
 *
 */
NTSTATUS WINAPI LdrDisableThreadCalloutsForDll(HMODULE hModule)
{
    WINE_MODREF *wm;
    NTSTATUS    ret = STATUS_SUCCESS;

    RtlEnterCriticalSection( &loader_section );

    wm = get_modref( hModule );
    if (!wm || wm->ldr.TlsIndex == -1)
        ret = STATUS_DLL_NOT_FOUND;
    else
        wm->ldr.Flags |= LDR_NO_DLL_CALLS;

    RtlLeaveCriticalSection( &loader_section );

    return ret;
}

/* compare base address */
static int module_address_search_compare( const void *key, const RTL_BALANCED_NODE *entry )
{
    const LDR_DATA_TABLE_ENTRY *mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY, BaseAddressIndexNode);
    const char *addr = key;

    if (addr < (char *)mod->DllBase) return -1;
    if (addr >= (char *)mod->DllBase + mod->SizeOfImage) return 1;
    return 0;
}

/******************************************************************
 *              LdrFindEntryForAddress (NTDLL.@)
 *
 * The loader_section must be locked while calling this function
 */
NTSTATUS WINAPI LdrFindEntryForAddress( const void *addr, PLDR_DATA_TABLE_ENTRY *pmod )
{
    RTL_BALANCED_NODE *node;

    if (!(node = rtl_rb_tree_get( &base_address_index_tree, addr, module_address_search_compare )))
        return STATUS_NO_MORE_ENTRIES;
    *pmod = CONTAINING_RECORD(node, LDR_DATA_TABLE_ENTRY, BaseAddressIndexNode);
    return STATUS_SUCCESS;
}

/******************************************************************
 *              LdrEnumerateLoadedModules (NTDLL.@)
 */
NTSTATUS WINAPI LdrEnumerateLoadedModules( void *unknown, LDRENUMPROC callback, void *context )
{
    LIST_ENTRY *mark, *entry;
    LDR_DATA_TABLE_ENTRY *mod;
    BOOLEAN stop = FALSE;

    TRACE( "(%p, %p, %p)\n", unknown, callback, context );

    if (unknown || !callback)
        return STATUS_INVALID_PARAMETER;

    RtlEnterCriticalSection( &loader_section );

    mark = &NtCurrentTeb()->Peb->LdrData->InMemoryOrderModuleList;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        mod = CONTAINING_RECORD( entry, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks );
        callback( mod, context, &stop );
        if (stop) break;
    }

    RtlLeaveCriticalSection( &loader_section );
    return STATUS_SUCCESS;
}

/******************************************************************
 *              LdrRegisterDllNotification (NTDLL.@)
 */
NTSTATUS WINAPI LdrRegisterDllNotification(ULONG flags, PLDR_DLL_NOTIFICATION_FUNCTION callback,
                                           void *context, void **cookie)
{
    struct ldr_notification *notify;

    TRACE( "(%lx, %p, %p, %p)\n", flags, callback, context, cookie );

    if (!callback || !cookie)
        return STATUS_INVALID_PARAMETER;

    if (flags)
        FIXME( "ignoring flags %lx\n", flags );

    notify = RtlAllocateHeap( GetProcessHeap(), 0, sizeof(*notify) );
    if (!notify) return STATUS_NO_MEMORY;
    notify->callback = callback;
    notify->context = context;

    RtlEnterCriticalSection( &loader_section );
    list_add_tail( &ldr_notifications, &notify->entry );
    RtlLeaveCriticalSection( &loader_section );

    *cookie = notify;
    return STATUS_SUCCESS;
}

/******************************************************************
 *              LdrUnregisterDllNotification (NTDLL.@)
 */
NTSTATUS WINAPI LdrUnregisterDllNotification( void *cookie )
{
    struct ldr_notification *notify = cookie;

    TRACE( "(%p)\n", cookie );

    if (!notify) return STATUS_INVALID_PARAMETER;

    RtlEnterCriticalSection( &loader_section );
    list_remove( &notify->entry );
    RtlLeaveCriticalSection( &loader_section );

    RtlFreeHeap( GetProcessHeap(), 0, notify );
    return STATUS_SUCCESS;
}

/******************************************************************
 *		LdrLockLoaderLock  (NTDLL.@)
 *
 * Note: some flags are not implemented.
 * Flag 0x01 is used to raise exceptions on errors.
 */
NTSTATUS WINAPI LdrLockLoaderLock( ULONG flags, ULONG *result, ULONG_PTR *magic )
{
    if (flags & ~0x2) FIXME( "flags %lx not supported\n", flags );

    if (result) *result = 0;
    if (magic) *magic = 0;
    if (flags & ~0x3) return STATUS_INVALID_PARAMETER_1;
    if (!result && (flags & 0x2)) return STATUS_INVALID_PARAMETER_2;
    if (!magic) return STATUS_INVALID_PARAMETER_3;

    if (flags & 0x2)
    {
        if (!RtlTryEnterCriticalSection( &loader_section ))
        {
            *result = 2;
            return STATUS_SUCCESS;
        }
        *result = 1;
    }
    else
    {
        RtlEnterCriticalSection( &loader_section );
        if (result) *result = 1;
    }
    *magic = GetCurrentThreadId();
    return STATUS_SUCCESS;
}


/******************************************************************
 *		LdrUnlockLoaderUnlock  (NTDLL.@)
 */
NTSTATUS WINAPI LdrUnlockLoaderLock( ULONG flags, ULONG_PTR magic )
{
    if (magic)
    {
        if (magic != GetCurrentThreadId()) return STATUS_INVALID_PARAMETER_2;
        RtlLeaveCriticalSection( &loader_section );
    }
    return STATUS_SUCCESS;
}


/******************************************************************
 *		LdrGetProcedureAddress  (NTDLL.@)
 */
NTSTATUS WINAPI LdrGetProcedureAddress(HMODULE module, const ANSI_STRING *name,
                                       ULONG ord, PVOID *address)
{
    IMAGE_EXPORT_DIRECTORY *exports;
    WINE_MODREF *wm;
    DWORD exp_size;
    NTSTATUS ret = STATUS_PROCEDURE_NOT_FOUND;

    RtlEnterCriticalSection( &loader_section );

    /* check if the module itself is invalid to return the proper error */
    if (!(wm = get_modref( module ))) ret = STATUS_DLL_NOT_FOUND;
    else if ((exports = RtlImageDirectoryEntryToData( module, TRUE,
                                                      IMAGE_DIRECTORY_ENTRY_EXPORT, &exp_size )))
    {
        void *proc = name ? find_named_export( module, exports, exp_size, name->Buffer, -1, NULL, wm, TRUE )
                          : find_ordinal_export( module, exports, exp_size, ord - exports->Base, NULL, wm, TRUE );
        if (proc)
        {
            *address = proc;
            ret = STATUS_SUCCESS;
        }
        else
        {
            WARN( "%s (ordinal %lu) not found in %s\n", debugstr_a(name ? name->Buffer : NULL),
                  ord, debugstr_us(&wm->ldr.FullDllName) );
        }
    }

    RtlLeaveCriticalSection( &loader_section );
    return ret;
}


/***********************************************************************
 *           set_security_cookie
 *
 * Create a random security cookie for buffer overflow protection. Make
 * sure it does not accidentally match the default cookie value.
 */
static void set_security_cookie( ULONG_PTR *cookie, BOOL writable )
{
    static ULONG seed;
    void *page = cookie;
    SIZE_T size = sizeof(*cookie);
    ULONG old = 0;

    TRACE( "initializing security cookie %p\n", cookie );

    if (*cookie != DEFAULT_SECURITY_COOKIE_16 && *cookie != DEFAULT_SECURITY_COOKIE_32
#ifdef DEFAULT_SECURITY_COOKIE_64
        && *cookie != DEFAULT_SECURITY_COOKIE_64
#endif
        ) return;
    /* MyOS: .NET Native has it in a read-only section; Windows gives it a value there, too (build/apptest/apps/rocookie.c) */
    if (!writable && NtProtectVirtualMemory( NtCurrentProcess(), &page, &size, PAGE_READWRITE, &old )) return;

    if (!seed) seed = NtGetTickCount() ^ GetCurrentProcessId();
    for (;;)
    {
        if (*cookie == DEFAULT_SECURITY_COOKIE_16)
            *cookie = RtlRandom( &seed ) >> 16; /* leave the high word clear */
        else if (*cookie == DEFAULT_SECURITY_COOKIE_32)
            *cookie = RtlRandom( &seed );
#ifdef DEFAULT_SECURITY_COOKIE_64
        else if (*cookie == DEFAULT_SECURITY_COOKIE_64)
        {
            *cookie = RtlRandom( &seed );
            /* fill up, but keep the highest word clear */
            *cookie ^= (ULONG_PTR)RtlRandom( &seed ) << 16;
        }
#endif
        else
            break;
    }
    if (!writable) NtProtectVirtualMemory( NtCurrentProcess(), &page, &size, old, &old );
}


/***********************************************************************
 *           update_load_config
 */
static void update_load_config( void *module )
{
    IMAGE_NT_HEADERS *nt = RtlImageNtHeader( module );
    IMAGE_LOAD_CONFIG_DIRECTORY *cfg;
    ULONG size;

    cfg = RtlImageDirectoryEntryToData( module, TRUE, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, &size );
    if (!cfg) return;
    size = min( size, cfg->Size );
    if (size > offsetof( IMAGE_LOAD_CONFIG_DIRECTORY, SecurityCookie ) &&
        cfg->SecurityCookie > (ULONG_PTR)module &&
        cfg->SecurityCookie < (ULONG_PTR)module + nt->OptionalHeader.SizeOfImage)
    {
        const IMAGE_SECTION_HEADER *sec = RtlImageRvaToSection( nt, module, cfg->SecurityCookie - (ULONG_PTR)module );
        set_security_cookie( (ULONG_PTR *)cfg->SecurityCookie, sec && (sec->Characteristics & IMAGE_SCN_MEM_WRITE) );
    }
#ifdef __arm64ec__
    if (size > offsetof( IMAGE_LOAD_CONFIG_DIRECTORY, CHPEMetadataPointer ) &&
        cfg->CHPEMetadataPointer > (ULONG_PTR)module &&
        cfg->CHPEMetadataPointer < (ULONG_PTR)module + nt->OptionalHeader.SizeOfImage)
    {
        arm64ec_update_hybrid_metadata( module, nt, (void *)cfg->CHPEMetadataPointer );
    }
#endif
}

static BOOL section_name_starts( const IMAGE_SECTION_HEADER *sec, const char *prefix )
{
    unsigned int i;

    for (i = 0; prefix[i]; i++)
    {
        if (i >= sizeof(sec->Name)) return FALSE;
        if (sec->Name[i] != (BYTE)prefix[i]) return FALSE;
    }
    return TRUE;
}

static BOOL is_debug_section( const IMAGE_SECTION_HEADER *sec )
{
    /* a name of more than 8 characters: debug data when it may be discarded, else the program's own (.qtmetadata: VLC) */
    if (sec->Name[0] == '/') return !!(sec->Characteristics & IMAGE_SCN_MEM_DISCARDABLE);
    return section_name_starts( sec, ".debug" ) || section_name_starts( sec, ".zdebug" );
}


static NTSTATUS perform_relocations( void *module, IMAGE_NT_HEADERS *nt, SIZE_T len )
{
    char *base;
    IMAGE_BASE_RELOCATION *rel, *end;
    const IMAGE_DATA_DIRECTORY *relocs;
    const IMAGE_SECTION_HEADER *sec;
    INT_PTR delta;
    ULONG *protect_old, i;
    NTSTATUS status = STATUS_SUCCESS;

    base = (char *)nt->OptionalHeader.ImageBase;
    if (module == base) return STATUS_SUCCESS;  /* nothing to do */

    /* no relocations are performed on non page-aligned binaries */
    if (nt->OptionalHeader.SectionAlignment < page_size)
        return STATUS_SUCCESS;

    if (!(nt->FileHeader.Characteristics & IMAGE_FILE_DLL) &&
        module != NtCurrentTeb()->Peb->ImageBaseAddress)
        return STATUS_SUCCESS;

    relocs = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

    if (nt->FileHeader.Characteristics & IMAGE_FILE_RELOCS_STRIPPED)
    {
        WARN( "Need to relocate module from %p to %p, but there are no relocation records\n",
              base, module );
        return STATUS_CONFLICTING_ADDRESSES;
    }

    if (!relocs->Size) return STATUS_SUCCESS;
    if (!relocs->VirtualAddress) return STATUS_CONFLICTING_ADDRESSES;

    if (!(protect_old = RtlAllocateHeap( GetProcessHeap(), 0,
                                         nt->FileHeader.NumberOfSections * sizeof(*protect_old ))))
        return STATUS_NO_MEMORY;

    sec = IMAGE_FIRST_SECTION( nt );
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        void *addr = get_rva( module, sec[i].VirtualAddress );
        SIZE_T size = sec[i].SizeOfRawData;
        protect_old[i] = PAGE_NOACCESS;
        if (!(sec[i].Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE)) ||
            is_debug_section( &sec[i] ) ||
            !sec[i].VirtualAddress || !size)
            continue;
        NtProtectVirtualMemory( NtCurrentProcess(), &addr,
                                &size, PAGE_READWRITE, &protect_old[i] );
    }

    TRACE( "relocating from %p-%p to %p-%p\n",
           base, base + len, module, (char *)module + len );

    rel = get_rva( module, relocs->VirtualAddress );
    end = get_rva( module, relocs->VirtualAddress + relocs->Size );
    delta = (char *)module - base;

    while (rel < end - 1 && rel->SizeOfBlock)
    {
        if (rel->VirtualAddress >= len)
        {
            DbgPrint("[WINE-LDR] perform_relocations: invalid address rel_va=0x%lx len=0x%Ix module=%p\n",
                     rel->VirtualAddress, len, module);
            WARN( "invalid address %p in relocation %p\n", get_rva( module, rel->VirtualAddress ), rel );
            status = STATUS_ACCESS_VIOLATION;
            goto done;
        }
        rel = LdrProcessRelocationBlock( get_rva( module, rel->VirtualAddress ),
                                         (rel->SizeOfBlock - sizeof(*rel)) / sizeof(USHORT),
                                         (USHORT *)(rel + 1), delta );
        if (!rel)
        {
            DbgPrint("[WINE-LDR] perform_relocations: LdrProcessRelocationBlock failed module=%p delta=%p\n",
                     module, (void *)delta);
            status = STATUS_INVALID_IMAGE_FORMAT;
            goto done;
        }
    }

    for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
    {
        void *addr = get_rva( module, sec[i].VirtualAddress );
        SIZE_T size = sec[i].SizeOfRawData;
        if (protect_old[i] == PAGE_NOACCESS ||
            !(sec[i].Characteristics & (IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE)) ||
            is_debug_section( &sec[i] ) ||
            !sec[i].VirtualAddress || !size)
            continue;
        NtProtectVirtualMemory( NtCurrentProcess(), &addr,
                                &size, protect_old[i], &protect_old[i] );
    }

done:
    RtlFreeHeap( GetProcessHeap(), 0, protect_old );
    return status;
}


/*************************************************************************
 *		build_module
 *
 * Build the module data for a mapped dll.
 */
static NTSTATUS build_module( LPCWSTR load_path, const UNICODE_STRING *nt_name, void **module,
                              const SECTION_IMAGE_INFORMATION *image_info, const struct file_id *id,
                              DWORD flags, BOOL system, BOOL redirected, WINE_MODREF **pwm )
{
    typedef NTSTATUS (WINAPI *wine_unix_lib_init_t)(void);
    static const char builtin_signature[] = "Wine builtin DLL";
    char *signature = (char *)((IMAGE_DOS_HEADER *)*module + 1);
    BOOL is_builtin;
    IMAGE_NT_HEADERS *nt;
    wine_unix_lib_init_t unix_init;
    WINE_MODREF *wm;
    NTSTATUS status;
    SIZE_T map_size;

    if (!(nt = RtlImageNtHeader( *module )))
    {
        DbgPrint("[WINE-LDR] build_module: RtlImageNtHeader failed module=%p name=%s\n",
                 *module, debugstr_us(nt_name));
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    map_size = (nt->OptionalHeader.SizeOfImage + page_size - 1) & ~(page_size - 1);
    DbgPrint("[WINE-LDR] build_module: nt=%p image_size=0x%lx entry=0x%lx sections=%u name=%s\n",
             nt, nt->OptionalHeader.SizeOfImage, nt->OptionalHeader.AddressOfEntryPoint,
             nt->FileHeader.NumberOfSections, debugstr_us(nt_name));
    if (loader_startup_log_enabled())
        loader_startup_log_module( "build_module relocations begin", nt_name->Buffer );
    if ((status = perform_relocations( *module, nt, map_size )))
    {
#ifdef __aarch64__
    NtFlushInstructionCache( GetCurrentProcess(), *module, map_size );   /* relocated code pages */
#endif
        DbgPrint("[WINE-LDR] build_module: perform_relocations failed status=0x%lx module=%p name=%s\n",
                 status, *module, debugstr_us(nt_name));
        return status;
    }
    if (loader_startup_log_enabled())
        loader_startup_log_module( "build_module relocations done", nt_name->Buffer );

    is_builtin = ((char *)nt - signature >= sizeof(builtin_signature) &&
                  !memcmp( signature, builtin_signature, sizeof(builtin_signature) ));

    /* create the MODREF */

    if (!(wm = alloc_module( *module, nt_name, is_builtin )))
    {
        DbgPrint("[WINE-LDR] build_module: alloc_module failed module=%p name=%s\n",
                 *module, debugstr_us(nt_name));
        return STATUS_NO_MEMORY;
    }

    if (id) wm->id = *id;
    if (image_info->LoaderFlags) wm->ldr.Flags |= LDR_COR_IMAGE;
    if (image_info->ComPlusILOnly) wm->ldr.Flags |= LDR_COR_ILONLY;
#ifdef MYOS_WINE
    /* Windows maps a library that holds nothing but .NET code and does nothing more: no mscoree.dll, no entry point (build/apptest/apps/ilload.c).  .NET loads its libraries this way, and with
     * mscoree.dll came dbghelp.dll, which WinDbg takes for a foreign one: it started itself again and again. */
    if (image_info->ComPlusILOnly && (nt->FileHeader.Characteristics & IMAGE_FILE_DLL))
    {
        wm->ldr.EntryPoint = NULL;
        if (!(flags & LDR_DONT_RESOLVE_REFS)) wm->ldr.Flags &= ~LDR_DONT_RESOLVE_REFS;
        flags |= LDR_DONT_RESOLVE_REFS;                                       /* nothing to do for the imports below */
    }
#endif
    if (redirected) wm->ldr.Flags |= LDR_REDIRECTED;
    wm->system = system;

    if (loader_startup_log_enabled())
        loader_startup_log_module( "build_module load_config begin", nt_name->Buffer );
    update_load_config( *module );
    if (loader_startup_log_enabled())
        loader_startup_log_module( "build_module load_config done", nt_name->Buffer );

    /* fixup imports */

    if (!(flags & LDR_DONT_RESOLVE_REFS) &&
        ((nt->FileHeader.Characteristics & IMAGE_FILE_DLL) ||
         nt->OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_NATIVE))
    {
        if (wm->ldr.Flags & LDR_COR_ILONLY)
            status = fixup_imports_ilonly( wm, load_path, &wm->ldr.EntryPoint );
        else
            status = fixup_imports( wm, load_path );
        if (status != STATUS_SUCCESS)
        {
            /* the module has only be inserted in the load & memory order lists */
            RemoveEntryList(&wm->ldr.InLoadOrderLinks);
            RemoveEntryList(&wm->ldr.InMemoryOrderLinks);
            RemoveEntryList(&wm->ldr.HashLinks);
            RtlEnterCriticalSection( &modtree_section );
    RtlRbRemoveNode( &base_address_index_tree, &wm->ldr.BaseAddressIndexNode );
    if (cached_modref == wm) cached_modref = NULL;
    RtlLeaveCriticalSection( &modtree_section );

            /* FIXME: there are several more dangling references
             * left. Including dlls loaded by this dll before the
             * failed one. Unrolling is rather difficult with the
             * current structure and we can leave them lying
             * around with no problems, so we don't care.
             * As these might reference our wm, we don't free it.
             */
            *module = NULL;
            return status;
        }
    }

    TRACE( "loaded %s %p %p\n", debugstr_us(nt_name), wm, *module );

    unix_init = (wine_unix_lib_init_t)RtlFindExportedRoutineByName( *module, "__wine_unix_lib_init" );
    if (unix_init)
    {
        NTSTATUS init_status = unix_init();
        DbgPrint("[WINE-LDR] unix_lib_init name=%s module=%p status=0x%lx\n",
                 debugstr_us(nt_name), *module, init_status);
        if (init_status)
        {
            *module = NULL;
            return init_status;
        }
    }

    if (is_builtin)
    {
        if (TRACE_ON(relay)) RELAY_SetupDLL( *module );
    }
    else
    {
        if ((wm->ldr.Flags & LDR_IMAGE_IS_DLL) && TRACE_ON(snoop)) SNOOP_SetupDLL( *module );
    }

    TRACE_(loaddll)( "Loaded %s at %p: %s\n", debugstr_w(wm->ldr.FullDllName.Buffer), *module,
                     is_builtin ? "builtin" : "native" );

    wm->ldr.LoadCount = 1;
    *pwm = wm;
    *module = NULL;
    return STATUS_SUCCESS;
}


/*************************************************************************
 *		build_ntdll_module
 *
 * Build the module data for the initially-loaded ntdll.
 */
static void build_ntdll_module(void)
{
#if defined(__arm64ec__)
    UNICODE_STRING nt_name = RTL_CONSTANT_STRING( L"\\??\\C:\\ARM64\\X64\\WINDOWS\\SYSTEM32\\ntdll.dll" );
#elif defined(__aarch64__)
    UNICODE_STRING nt_name = RTL_CONSTANT_STRING( L"\\??\\C:\\ARM64\\WINDOWS\\SYSTEM32\\ntdll.dll" );
#else
    UNICODE_STRING nt_name = RTL_CONSTANT_STRING( L"\\??\\C:\\windows\\system32\\ntdll.dll" );
#endif
    MEMORY_BASIC_INFORMATION meminfo;
    WINE_MODREF *wm;
    void *module;

    NtQueryVirtualMemory( GetCurrentProcess(), LdrInitializeThunk, MemoryBasicInformation,
                          &meminfo, sizeof(meminfo), NULL );
    module = meminfo.AllocationBase;
    wm = alloc_module( module, &nt_name, TRUE );
    assert( wm );
    wm->ldr.Flags &= ~LDR_DONT_RESOLVE_REFS;
    node_ntdll = wm->ldr.DdagNode;
    if (TRACE_ON(relay)) RELAY_SetupDLL( module );
    TRACE_(loaddll)( "Loaded %s at %p: builtin\n", debugstr_w(wm->ldr.FullDllName.Buffer), module);
}


#ifdef _WIN64
/* convert PE header to 64-bit when loading a 32-bit IL-only module into a 64-bit process */
static BOOL convert_to_pe64( HMODULE module, const SECTION_IMAGE_INFORMATION *info )
{
    static const ULONG copy_dirs[] = { IMAGE_DIRECTORY_ENTRY_RESOURCE,
                                       IMAGE_DIRECTORY_ENTRY_SECURITY,
                                       IMAGE_DIRECTORY_ENTRY_BASERELOC,
                                       IMAGE_DIRECTORY_ENTRY_DEBUG,
                                       IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR };
    IMAGE_OPTIONAL_HEADER32 hdr32 = { IMAGE_NT_OPTIONAL_HDR32_MAGIC };
    IMAGE_OPTIONAL_HEADER64 hdr64 = { IMAGE_NT_OPTIONAL_HDR64_MAGIC };
    IMAGE_NT_HEADERS *nt = RtlImageNtHeader( module );
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION( nt );
    SIZE_T hdr_size = min( sizeof(hdr32), nt->FileHeader.SizeOfOptionalHeader );
    SIZE_T size = min( nt->OptionalHeader.SizeOfHeaders, nt->OptionalHeader.SizeOfImage );
    void *addr = module;
    ULONG i, old_prot;

    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return TRUE;  /* already 64-bit */
    if (NtCurrentTeb()->WowTebOffset) return TRUE;  /* no need to convert */
    if (!info->ImageContainsCode) return TRUE;  /* no need to convert */

    TRACE( "%p\n", module );

    if (NtProtectVirtualMemory( NtCurrentProcess(), &addr, &size, PAGE_READWRITE, &old_prot ))
        return FALSE;

    if ((char *)module + size < (char *)(nt + 1) + nt->FileHeader.NumberOfSections * sizeof(*sec))
    {
        NtProtectVirtualMemory( NtCurrentProcess(), &addr, &size, old_prot, &old_prot );
        return FALSE;
    }

    memcpy( &hdr32, &nt->OptionalHeader, hdr_size );
    memcpy( &hdr64, &hdr32, offsetof( IMAGE_OPTIONAL_HEADER64, SizeOfStackReserve ));
    hdr64.Magic               = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    hdr64.AddressOfEntryPoint = 0;
    hdr64.ImageBase           = hdr32.ImageBase;
    hdr64.SizeOfStackReserve  = hdr32.SizeOfStackReserve;
    hdr64.SizeOfStackCommit   = hdr32.SizeOfStackCommit;
    hdr64.SizeOfHeapReserve   = hdr32.SizeOfHeapReserve;
    hdr64.SizeOfHeapCommit    = hdr32.SizeOfHeapCommit;
    hdr64.LoaderFlags         = hdr32.LoaderFlags;
    hdr64.NumberOfRvaAndSizes = hdr32.NumberOfRvaAndSizes;
    for (i = 0; i < ARRAY_SIZE( copy_dirs ); i++)
        hdr64.DataDirectory[copy_dirs[i]] = hdr32.DataDirectory[copy_dirs[i]];

    memmove( nt + 1, sec, nt->FileHeader.NumberOfSections * sizeof(*sec) );
    nt->FileHeader.SizeOfOptionalHeader = sizeof(hdr64);
    nt->OptionalHeader = hdr64;
    NtProtectVirtualMemory( NtCurrentProcess(), &addr, &size, old_prot, &old_prot );
    return TRUE;
}

/* read data out of a PE image directory */
static ULONG read_image_directory( HANDLE file, const SECTION_IMAGE_INFORMATION *info,
                                   ULONG dir, void *buffer, ULONG maxlen, USHORT *magic )
{
    IMAGE_DOS_HEADER mz;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER offset;
    IMAGE_SECTION_HEADER *sec;
    unsigned int i, count;
    DWORD va, size;
    union
    {
        IMAGE_NT_HEADERS32 nt32;
        IMAGE_NT_HEADERS64 nt64;
    } nt;

    offset.QuadPart = 0;
    if (NtReadFile( file, 0, NULL, NULL, &io, &mz, sizeof(mz), &offset, NULL )) return 0;
    if (io.Information != sizeof(mz)) return 0;
    if (mz.e_magic != IMAGE_DOS_SIGNATURE) return 0;
    offset.QuadPart = mz.e_lfanew;
    if (NtReadFile( file, 0, NULL, NULL, &io, &nt, sizeof(nt), &offset, NULL )) return 0;
    if (io.Information != sizeof(nt)) return 0;
    if (nt.nt32.Signature != IMAGE_NT_SIGNATURE) return 0;
    *magic = nt.nt32.OptionalHeader.Magic;
    switch (nt.nt32.OptionalHeader.Magic)
    {
    case IMAGE_NT_OPTIONAL_HDR32_MAGIC:
        va = nt.nt32.OptionalHeader.DataDirectory[dir].VirtualAddress;
        size = nt.nt32.OptionalHeader.DataDirectory[dir].Size;
        break;
    case IMAGE_NT_OPTIONAL_HDR64_MAGIC:
        va = nt.nt64.OptionalHeader.DataDirectory[dir].VirtualAddress;
        size = nt.nt64.OptionalHeader.DataDirectory[dir].Size;
        break;
    default:
        return 0;
    }
    if (!va) return 0;
    offset.QuadPart += offsetof( IMAGE_NT_HEADERS32, OptionalHeader ) + nt.nt32.FileHeader.SizeOfOptionalHeader;
    count = nt.nt32.FileHeader.NumberOfSections;
    if (!(sec = RtlAllocateHeap( GetProcessHeap(), 0, sizeof(*sec) * count ))) return 0;
    if (NtReadFile( file, 0, NULL, NULL, &io, sec, count * sizeof(*sec), &offset, NULL )) goto done;
    if (io.Information != count * sizeof(*sec)) goto done;
    for (i = 0; i < count; i++)
    {
        if (va < sec[i].VirtualAddress) continue;
        if (sec[i].Misc.VirtualSize && va - sec[i].VirtualAddress >= sec[i].Misc.VirtualSize) continue;
        offset.QuadPart = sec[i].PointerToRawData + va - sec[i].VirtualAddress;
        if (NtReadFile( file, 0, NULL, NULL, &io, buffer, min( maxlen, size ), &offset, NULL )) goto done;
        RtlFreeHeap( GetProcessHeap(), 0, sec );
        return io.Information;
    }
done:
    RtlFreeHeap( GetProcessHeap(), 0, sec );
    return 0;
}

/* check COM header for ILONLY flag, ignoring runtime version */
static BOOL is_com_ilonly( HANDLE file, const SECTION_IMAGE_INFORMATION *info )
{
    USHORT magic;
    IMAGE_COR20_HEADER cor_header;
    ULONG len = read_image_directory( file, info, IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR,
                                      &cor_header, sizeof(cor_header), &magic );

    if (len != sizeof(cor_header)) return FALSE;
    if (magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return FALSE;
    return !!(cor_header.Flags & COMIMAGE_FLAGS_ILONLY);
}

/* check LOAD_CONFIG header for CHPE metadata */
static BOOL has_chpe_metadata( HANDLE file, const SECTION_IMAGE_INFORMATION *info )
{
    USHORT magic;
    IMAGE_LOAD_CONFIG_DIRECTORY64 loadcfg;
    ULONG len = read_image_directory( file, info, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG,
                                      &loadcfg, sizeof(loadcfg), &magic );

    if (!len) return FALSE;
    if (magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return FALSE;
    len = min( len, loadcfg.Size );
    if (len <= offsetof( IMAGE_LOAD_CONFIG_DIRECTORY64, CHPEMetadataPointer )) return FALSE;
    return !!loadcfg.CHPEMetadataPointer;
}

/* On WoW64 setups, an image mapping can also be created for the other 32/64 CPU */
/* but it cannot necessarily be loaded as a dll, so we need some additional checks */
static BOOL is_valid_binary( HANDLE file, const SECTION_IMAGE_INFORMATION *info )
{
    if (info->Machine == current_machine) return TRUE;
    if (NtCurrentTeb()->WowTebOffset) return TRUE;
    /* support ARM64EC binaries on x86-64 */
    if (current_machine == IMAGE_FILE_MACHINE_AMD64 && has_chpe_metadata( file, info )) return TRUE;
    /* support 32-bit IL-only images on 64-bit */
    if (!info->ImageContainsCode) return TRUE;
    if (info->ComPlusNativeReady) return TRUE;
    return is_com_ilonly( file, info );
}

#else  /* _WIN64 */

static BOOL is_valid_binary( HANDLE file, const SECTION_IMAGE_INFORMATION *info )
{
    return (info->Machine == current_machine);
}

#endif  /* _WIN64 */


/******************************************************************
 *		get_module_path_end
 *
 * Returns the end of the directory component of the module path.
 */
static inline const WCHAR *get_module_path_end( const WCHAR *module )
{
    const WCHAR *p;
    const WCHAR *mod_end = module;

    if ((p = wcsrchr( mod_end, '\\' ))) mod_end = p;
    if ((p = wcsrchr( mod_end, '/' ))) mod_end = p;
    if (mod_end == module + 2 && module[1] == ':') mod_end++;
    if (mod_end == module && module[0] && module[1] == ':') mod_end += 2;
    return mod_end;
}


/******************************************************************
 *		append_path
 *
 * Append a counted string to the load path. Helper for get_dll_load_path.
 */
static inline WCHAR *append_path( WCHAR *p, const WCHAR *str, int len )
{
    if (len == -1) len = wcslen(str);
    if (!len) return p;
    memcpy( p, str, len * sizeof(WCHAR) );
    p[len] = ';';
    return p + len + 1;
}


/* MyOS: 1 = this PATH entry is a folder of MyOS-native programs and DLLs (C:\, C:\TESTS, C:\MYOS\...),
 * which must not take part in a Wine process's DLL search */
static int myos_native_path_dir( const WCHAR *s, SIZE_T n )
{
    static const WCHAR tests[] = L"C:\\TESTS", myos[] = L"C:\\MYOS";
    SIZE_T i;
    while (n && (s[n - 1] == '\\' || s[n - 1] == '/')) n--;
    if (n == 2 && (s[0] | 0x20) == 'c' && s[1] == ':') return 1;          /* the root C:\ */
    if (n == ARRAY_SIZE(tests) - 1)
    {
        for (i = 0; i < n; i++)
            if ((s[i] | 0x20) != (tests[i] | 0x20)) break;
        if (i == n) return 1;
    }
    if (n >= ARRAY_SIZE(myos) - 1)
    {
        for (i = 0; i < ARRAY_SIZE(myos) - 1; i++)
            if ((s[i] | 0x20) != (myos[i] | 0x20)) break;
        if (i == ARRAY_SIZE(myos) - 1 && (n == i || s[i] == '\\' || s[i] == '/')) return 1;
    }
    return 0;
}


/* MyOS: a program from a package (C:\Program Files\WindowsApps\<full name>\...) finds libraries in its package and in
 * the frameworks the package needs, before it looks anywhere else, as on Windows.  WINGET.EXE has written the folders
 * down with the package: "C:\...;C:\..."  (userland/winget/wg_msix.c). */
static WCHAR *package_path;         /* ends with a ';' */
static int package_path_len;        /* 0: not in a package */

static void init_package_path(void)
{
    static const WCHAR apps[][30] = { L":\\Program Files\\WindowsApps\\", L":\\WindowsApps\\" };     /* (0272) on any drive: the Windows beside MyOS */
    static const WCHAR repo[] = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages\\";
    const WCHAR *image = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer, *end;
    UNICODE_STRING name = RTL_CONSTANT_STRING( L"LibraryPath" ), str;
    KEY_VALUE_PARTIAL_INFORMATION *info;
    WCHAR key[ARRAY_SIZE(repo) + 130];
    HANDLE root, hkey;
    OBJECT_ATTRIBUTES attr;
    ULONG size = 0x3000, len, i;

    if (!image || !image[0]) return;
    for (i = 0; i < ARRAY_SIZE(apps); i++) if (!wcsnicmp( image + 1, apps[i], wcslen( apps[i] ) )) break;
    if (i == ARRAY_SIZE(apps)) return;
    image += 1 + wcslen( apps[i] );
    if (!(end = wcschr( image, '\\' )) || end - image > 127) return;
    wcscpy( key, repo );
    memcpy( key + ARRAY_SIZE(repo) - 1, image, (end - image) * sizeof(WCHAR) );
    key[ARRAY_SIZE(repo) - 1 + (end - image)] = 0;
    if (RtlOpenCurrentUser( KEY_READ, &root )) return;
    RtlInitUnicodeString( &str, key );
    InitializeObjectAttributes( &attr, &str, OBJ_CASE_INSENSITIVE, root, NULL );
    if (!NtOpenKey( &hkey, KEY_READ, &attr ))
    {
        if ((info = RtlAllocateHeap( GetProcessHeap(), 0, size + 2 * sizeof(WCHAR) )))
        {
            if (!NtQueryValueKey( hkey, &name, KeyValuePartialInformation, info, size, &size ) && info->Type == REG_SZ)
            {
                len = info->DataLength / sizeof(WCHAR);
                package_path = (WCHAR *)info;
                memmove( package_path, info->Data, len * sizeof(WCHAR) );
                while (len && (!package_path[len - 1] || package_path[len - 1] == ';')) len--;
                if (len) package_path[len++] = ';';
                package_path[len] = 0;
                package_path_len = len;
            }
            else RtlFreeHeap( GetProcessHeap(), 0, info );
        }
        NtClose( hkey );
    }
    NtClose( root );
}


/* MyOS: frameworks that the program has joined while it runs (kernelbase AddPackageDependency, patch 0256): their folders come before all others in every
 * kind of search, as on Windows 11 (measured: build/apptest/apps/dyndep.c); those with a rank below 0 come before the program's own package, too */
static WCHAR *joined_before, *joined_after;     /* "C:\\...;C:\\...;" or NULL; dlldir_section */

void WINAPI myos_set_package_path( const WCHAR *before, const WCHAR *after )
{
    static WCHAR *first;        /* the search path the program started with */
    SIZE_T bl = before ? wcslen( before ) : 0, al = after ? wcslen( after ) : 0, own = package_path_len, len;
    WCHAR *b = NULL, *a = NULL, *all, *p;

    if (bl && (b = RtlAllocateHeap( GetProcessHeap(), 0, (bl + 1) * sizeof(WCHAR) ))) wcscpy( b, before );
    if (al && (a = RtlAllocateHeap( GetProcessHeap(), 0, (al + 1) * sizeof(WCHAR) ))) wcscpy( a, after );
    if (!b) bl = 0;
    if (!a) al = 0;
    RtlEnterCriticalSection( &loader_section );
    RtlEnterCriticalSection( &dlldir_section );
    RtlFreeHeap( GetProcessHeap(), 0, joined_before );
    RtlFreeHeap( GetProcessHeap(), 0, joined_after );
    joined_before = b;
    joined_after = a;
    if (!first) first = default_load_path;
    len = first ? wcslen( first ) : 0;
    if (own > len) own = 0;
    if ((p = all = RtlAllocateHeap( GetProcessHeap(), 0, (bl + al + len + 1) * sizeof(WCHAR) )))
    {
        if (bl) memcpy( p, b, bl * sizeof(WCHAR) );
        p += bl;
        if (own) memcpy( p, first, own * sizeof(WCHAR) );
        p += own;
        if (al) memcpy( p, a, al * sizeof(WCHAR) );
        p += al;
        if (len > own) memcpy( p, first + own, (len - own) * sizeof(WCHAR) );
        p[len - own] = 0;
        if (default_load_path != first) RtlFreeHeap( GetProcessHeap(), 0, default_load_path );
        default_load_path = all;
    }
    RtlLeaveCriticalSection( &dlldir_section );
    RtlLeaveCriticalSection( &loader_section );
}


/******************************************************************
 *           get_dll_load_path
 */
static NTSTATUS get_dll_load_path( LPCWSTR module, LPCWSTR dll_dir, ULONG safe_mode, WCHAR **path )
{
    const WCHAR *mod_end = module;
    UNICODE_STRING name = RTL_CONSTANT_STRING( L"PATH" ), value;
    WCHAR *p, *ret;
    int len = ARRAY_SIZE(system_path) + 1 + package_path_len, path_len = 0;

    if (module)
    {
        mod_end = get_module_path_end( module );
        len += (mod_end - module) + 1;
    }

    value.Length = 0;
    value.MaximumLength = 0;
    value.Buffer = NULL;
    if (RtlQueryEnvironmentVariable_U( NULL, &name, &value ) == STATUS_BUFFER_TOO_SMALL)
        path_len = value.Length;

    if (dll_dir) len += wcslen( dll_dir ) + 1;
    else len += 2;  /* current directory */
    if (!(p = ret = RtlAllocateHeap( GetProcessHeap(), 0, path_len + len * sizeof(WCHAR) )))
        return STATUS_NO_MEMORY;

    if (package_path_len) p = append_path( p, package_path, package_path_len - 1 );
    p = append_path( p, module, mod_end - module );
    if (dll_dir && dll_dir[0]) p = append_path( p, dll_dir, -1 );       /* (an empty name leaves out the current folder and puts nothing in its place) */
    else if (!dll_dir && !safe_mode) p = append_path( p, L".", -1 );
    p = append_path( p, system_path, -1 );
    if (!dll_dir && safe_mode) p = append_path( p, L".", -1 );

    value.Buffer = p;
    value.MaximumLength = path_len;

    while (RtlQueryEnvironmentVariable_U( NULL, &name, &value ) == STATUS_BUFFER_TOO_SMALL)
    {
        WCHAR *new_ptr;

        /* grow the buffer and retry */
        path_len = value.Length;
        if (!(new_ptr = RtlReAllocateHeap( GetProcessHeap(), 0, ret, path_len + len * sizeof(WCHAR) )))
        {
            RtlFreeHeap( GetProcessHeap(), 0, ret );
            return STATUS_NO_MEMORY;
        }
        value.Buffer = new_ptr + (value.Buffer - ret);
        value.MaximumLength = path_len;
        ret = new_ptr;
    }
    value.Buffer[value.Length / sizeof(WCHAR)] = 0;
    *path = ret;
    return STATUS_SUCCESS;
}


/******************************************************************
 *		get_dll_load_path_search_flags
 */
static NTSTATUS get_dll_load_path_search_flags( LPCWSTR module, DWORD flags, WCHAR **path )
{
    const WCHAR *image = NULL, *mod_end, *image_end;
    struct dll_dir_entry *dir;
    WCHAR *p, *ret;
    int len = 1 + package_path_len + (joined_before ? wcslen( joined_before ) : 0) + (joined_after ? wcslen( joined_after ) : 0);

    if (flags & LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
        flags |= (LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                  LOAD_LIBRARY_SEARCH_USER_DIRS |
                  LOAD_LIBRARY_SEARCH_SYSTEM32);

    if (flags & LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR)
    {
        DWORD type = RtlDetermineDosPathNameType_U( module );
        if (type != RtlPathTypeDriveAbsolute && type != RtlPathTypeRooted && type != RtlPathTypeLocalDevice && type != RtlPathTypeUncAbsolute)
            return STATUS_INVALID_PARAMETER;
        mod_end = get_module_path_end( module );
        len += (mod_end - module) + 1;
    }
    else module = NULL;

    if (flags & LOAD_LIBRARY_SEARCH_APPLICATION_DIR)
    {
        image = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;
        image_end = get_module_path_end( image );
        len += (image_end - image) + 1;
    }

    if (flags & LOAD_LIBRARY_SEARCH_USER_DIRS)
    {
        LIST_FOR_EACH_ENTRY( dir, &dll_dir_list, struct dll_dir_entry, entry )
            len += wcslen( dir->dir + 4 /* \??\ */ ) + 1;
        if (dll_directory.Length) len += dll_directory.Length / sizeof(WCHAR) + 1;
    }

    if (flags & LOAD_LIBRARY_SEARCH_SYSTEM32) len += wcslen( system_dir );

    if ((p = ret = RtlAllocateHeap( GetProcessHeap(), 0, len * sizeof(WCHAR) )))
    {
        if (joined_before) p = append_path( p, joined_before, wcslen( joined_before ) - 1 );
        if (joined_after && !package_path_len) p = append_path( p, joined_after, wcslen( joined_after ) - 1 );
        if (module) p = append_path( p, module, mod_end - module );
        if (image && package_path_len) p = append_path( p, package_path, package_path_len - 1 );
        if (joined_after && package_path_len) p = append_path( p, joined_after, wcslen( joined_after ) - 1 );
        if (image) p = append_path( p, image, image_end - image );
        if (flags & LOAD_LIBRARY_SEARCH_USER_DIRS)
        {
            LIST_FOR_EACH_ENTRY( dir, &dll_dir_list, struct dll_dir_entry, entry )
                p = append_path( p, dir->dir + 4 /* \??\ */, -1 );
            p = append_path( p, dll_directory.Buffer, dll_directory.Length / sizeof(WCHAR) );
        }
        if (flags & LOAD_LIBRARY_SEARCH_SYSTEM32) wcscpy( p, system_dir );
        else
        {
            if (p > ret) p--;
            *p = 0;
        }
    }
    *path = ret;
    return STATUS_SUCCESS;
}


/***********************************************************************
 *	open_dll_file
 *
 * Open a file for a new dll. Helper for find_dll_file.
 */
static NTSTATUS open_dll_file( UNICODE_STRING *nt_name, WINE_MODREF **pwm, HANDLE *mapping,
                               SECTION_IMAGE_INFORMATION *image_info, struct file_id *id )
{
    FILE_BASIC_INFORMATION info;
    OBJECT_ATTRIBUTES attr;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER size;
    FILE_OBJECTID_BUFFER fid;
    NTSTATUS status;
    HANDLE handle;

    if ((*pwm = find_fullname_module( nt_name ))) return STATUS_SUCCESS;

    InitializeObjectAttributes( &attr, nt_name, OBJ_CASE_INSENSITIVE, 0, NULL );
    if ((status = NtOpenFile( &handle, GENERIC_READ | SYNCHRONIZE, &attr, &io,
                              FILE_SHARE_READ | FILE_SHARE_DELETE,
                              FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE )))
    {
        if (status != STATUS_OBJECT_PATH_NOT_FOUND &&
            status != STATUS_OBJECT_NAME_NOT_FOUND &&
            !NtQueryAttributesFile( &attr, &info ))
        {
            /* if the file exists but failed to open, report the error */
            return status;
        }
        /* otherwise continue searching */
        return STATUS_DLL_NOT_FOUND;
    }

    if (!NtFsControlFile( handle, 0, NULL, NULL, &io, FSCTL_GET_OBJECT_ID, NULL, 0, &fid, sizeof(fid) ))
    {
        memcpy( id, fid.ObjectId, sizeof(*id) );
        if ((*pwm = find_fileid_module( id )))
        {
            TRACE( "%s is the same file as existing module %p %s\n", debugstr_w( nt_name->Buffer ),
                   (*pwm)->ldr.DllBase, debugstr_w( (*pwm)->ldr.FullDllName.Buffer ));
            NtClose( handle );
            return STATUS_SUCCESS;
        }
    }

    size.QuadPart = 0;
    status = NtCreateSection( mapping, STANDARD_RIGHTS_REQUIRED | SECTION_QUERY |
                              SECTION_MAP_READ | SECTION_MAP_EXECUTE,
                              NULL, &size, PAGE_EXECUTE_READ, SEC_IMAGE, handle );
    if (!status)
    {
        NtQuerySection( *mapping, SectionImageInformation, image_info, sizeof(*image_info), NULL );
        if (!is_valid_binary( handle, image_info ))
        {
            TRACE( "%s is for arch %x, continuing search\n", debugstr_us(nt_name), image_info->Machine );
            status = STATUS_NOT_SUPPORTED;
            NtClose( *mapping );
            *mapping = NULL;
        }
    }
    NtClose( handle );
    return status;
}


/***********************************************************************
 *	open_known_dll
 *
 * Open a dll from the KnownDlls NT directory.
 */
static NTSTATUS open_known_dll( const WCHAR *libname, UNICODE_STRING *nt_name, WINE_MODREF **pwm,
                                HANDLE *mapping, SECTION_IMAGE_INFORMATION *image_info, struct file_id *id )
{
    NTSTATUS status;
    UNICODE_STRING str;
    OBJECT_ATTRIBUTES attr;

    if (!known_dlls_ntdir) return STATUS_DLL_NOT_FOUND;
    RtlInitUnicodeString( &str, libname );
    InitializeObjectAttributes( &attr, &str, OBJ_CASE_INSENSITIVE, known_dlls_ntdir, NULL );
    if ((status = NtOpenSection( mapping, MAXIMUM_ALLOWED, &attr ))) return status;
    build_sysdir_nt_name( libname, nt_name );
    if ((*pwm = find_fullname_module( nt_name )))
    {
        NtClose( *mapping );
        return STATUS_SUCCESS;
    }
    NtQuerySection( *mapping, SectionImageInformation, image_info, sizeof(*image_info), NULL );
    memset( id, 0, sizeof(*id) );
    TRACE( "loaded %s from known dlls\n", debugstr_us(nt_name) );
    return STATUS_SUCCESS;
}


/******************************************************************************
 *	find_existing_module
 *
 * Find an existing module that is the same mapping as the new module.
 */
static WINE_MODREF *find_existing_module( HMODULE module )
{
    WINE_MODREF *wm;
    LIST_ENTRY *mark, *entry;
    LDR_DATA_TABLE_ENTRY *mod;
    IMAGE_NT_HEADERS *nt = RtlImageNtHeader( module );

    if ((wm = get_modref( module ))) return wm;

    mark = &NtCurrentTeb()->Peb->LdrData->InMemoryOrderModuleList;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        mod = CONTAINING_RECORD( entry, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks );
        if (mod->TimeDateStamp != nt->FileHeader.TimeDateStamp) continue;
        wm = CONTAINING_RECORD( mod, WINE_MODREF, ldr );
        if (wm->CheckSum != nt->OptionalHeader.CheckSum) continue;
        if (NtAreMappedFilesTheSame( mod->DllBase, module ) != STATUS_SUCCESS) continue;
        return CONTAINING_RECORD( mod, WINE_MODREF, ldr );
    }
    return NULL;
}


/******************************************************************************
 *	load_native_dll  (internal)
 */
static NTSTATUS load_native_dll( LPCWSTR load_path, const UNICODE_STRING *nt_name, HANDLE mapping,
                                 const SECTION_IMAGE_INFORMATION *image_info, const struct file_id *id,
                                 DWORD flags, BOOL system, BOOL redirected, WINE_MODREF** pwm )
{
    void *module = NULL;
    SIZE_T len = 0;
    NTSTATUS status = NtMapViewOfSection( mapping, NtCurrentProcess(), &module, 0, 0, NULL, &len,
                                          ViewShare, 0, PAGE_EXECUTE_READ );

    loader_startup_logf( "load_native NtMapViewOfSection done status=0x%lx module=%p len=0x%llx",
                         status, module, (unsigned long long)len );
    if (!NT_SUCCESS(status)) return status;

    if ((*pwm = find_existing_module( module )))  /* already loaded */
    {
        DbgPrint("[WINE-LDR] load_native_dll: reused existing module %p for %s\n",
                 (*pwm)->ldr.DllBase, debugstr_us(nt_name));
        modref_addref_count( *pwm );
        TRACE( "found %s for %s at %p, count=%d\n",
               debugstr_us(&(*pwm)->ldr.FullDllName), debugstr_us(nt_name),
               (*pwm)->ldr.DllBase, (*pwm)->ldr.LoadCount);
        if (module != (*pwm)->ldr.DllBase) NtUnmapViewOfSection( NtCurrentProcess(), module );
        return STATUS_SUCCESS;
    }
#ifdef _WIN64
    if (status == STATUS_IMAGE_MACHINE_TYPE_MISMATCH && !convert_to_pe64( module, image_info ))
        status = STATUS_INVALID_IMAGE_FORMAT;
#endif
    if (NT_SUCCESS(status))
    {
        loader_startup_log_module( "load_native build_module begin", nt_name->Buffer );
        status = build_module( load_path, nt_name, &module, image_info, id,
                               flags, system, redirected, pwm );
        loader_startup_logf( "load_native build_module done status=0x%lx module=%p pwm=%p",
                             status, module, pwm ? *pwm : NULL );
    }
    if (status && module) NtUnmapViewOfSection( NtCurrentProcess(), module );
    return status;
}


/***********************************************************************
 *           load_so_dll
 */
static NTSTATUS load_so_dll( LPCWSTR load_path, const UNICODE_STRING *nt_name,
                             DWORD flags, WINE_MODREF **pwm )
{
    void *module;
    NTSTATUS status;
    WINE_MODREF *wm;
    struct load_so_dll_params params = { *nt_name, &module };

    TRACE( "trying %s as so lib\n", debugstr_us(nt_name) );
    if ((status = WINE_UNIX_CALL( unix_load_so_dll, &params )))
    {
        WARN( "failed to load .so lib %s\n", debugstr_us(nt_name) );
        if (status == STATUS_INVALID_IMAGE_FORMAT) status = STATUS_INVALID_IMAGE_NOT_MZ;
        return status;
    }

    if ((wm = get_modref( module )))  /* already loaded */
    {
        TRACE( "Found %s at %p for builtin %s\n",
               debugstr_w(wm->ldr.FullDllName.Buffer), wm->ldr.DllBase, debugstr_us(nt_name) );
        modref_addref_count( wm );
    }
    else
    {
        SECTION_IMAGE_INFORMATION image_info = { 0 };

        if ((status = build_module( load_path, &params.nt_name, &module, &image_info, NULL, flags,
                                    FALSE, FALSE, &wm )))
        {
            if (module) NtUnmapViewOfSection( NtCurrentProcess(), module );
            return status;
        }
    }
    *pwm = wm;
    return STATUS_SUCCESS;
}


/*************************************************************************
 *		build_main_module
 *
 * Build the module data for the main image.
 */
static WINE_MODREF *build_main_module(void)
{
    SECTION_IMAGE_INFORMATION info;
    UNICODE_STRING nt_name;
    WINE_MODREF *wm;
    NTSTATUS status;
    RTL_USER_PROCESS_PARAMETERS *params = NtCurrentTeb()->Peb->ProcessParameters;
    void *module = NtCurrentTeb()->Peb->ImageBaseAddress;

    DbgPrint("[WINE-LDR] build_main_module start module=%p image_path=%s\n",
             module, debugstr_us(&params->ImagePathName));
    NtQueryInformationProcess( GetCurrentProcess(), ProcessImageInformation, &info, sizeof(info), NULL );
    DbgPrint("[WINE-LDR] build_main_module image info chars=0x%x entry=%p stack=0x%Ix\n",
             info.ImageCharacteristics, info.TransferAddress,
             (SIZE_T)info.MaximumStackSize);
    if (info.ImageCharacteristics & IMAGE_FILE_DLL)
    {
        MESSAGE( "wine: %s is a dll, not an executable\n", debugstr_us(&params->ImagePathName) );
        NtTerminateProcess( GetCurrentProcess(), STATUS_INVALID_IMAGE_FORMAT );
    }
#ifdef _WIN64
    if (!convert_to_pe64( module, &info ))
    {
        status = STATUS_INVALID_IMAGE_FORMAT;
        goto failed;
    }
#endif
    DbgPrint("[WINE-LDR] build_main_module dos2nt begin\n");
    status = RtlDosPathNameToNtPathName_U_WithStatus( params->ImagePathName.Buffer, &nt_name, NULL, NULL );
    if (status) goto failed;
    DbgPrint("[WINE-LDR] build_main_module dos2nt done nt_name=%s\n", debugstr_us(&nt_name));
    DbgPrint("[WINE-LDR] build_main_module build_module call\n");
    status = build_module( NULL, &nt_name, &module, &info, NULL, LDR_DONT_RESOLVE_REFS, FALSE,
                           FALSE, &wm );
    if (status) goto failed;
    DbgPrint("[WINE-LDR] build_main_module build_module done wm=%p\n", wm);
    RtlFreeUnicodeString( &nt_name );
    wm->ldr.LoadCount = -1;
    return wm;
failed:
    MESSAGE( "wine: failed to create main module for %s, status %lx\n",
             debugstr_us(&params->ImagePathName), status );
    NtTerminateProcess( GetCurrentProcess(), status );
    return NULL;  /* unreached */
}


/***********************************************************************
 *	build_dlldata_path
 *
 * Helper for find_actctx_dll.
 */
static NTSTATUS build_dlldata_path( LPCWSTR libname, ACTCTX_SECTION_KEYED_DATA *data, LPWSTR *fullname )
{
    ACTIVATION_CONTEXT_DATA_DLL_REDIRECTION *dlldata = data->lpData;
    ACTIVATION_CONTEXT_DATA_DLL_REDIRECTION_PATH_SEGMENT *path;
    char *base = data->lpSectionBase;
    SIZE_T total = dlldata->TotalPathLength + (wcslen(libname) + 1) * sizeof(WCHAR);
    WCHAR *p, *buffer;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;

    if (!(p = buffer = RtlAllocateHeap( GetProcessHeap(), 0, total ))) return STATUS_NO_MEMORY;
    path = (ACTIVATION_CONTEXT_DATA_DLL_REDIRECTION_PATH_SEGMENT *)(dlldata + 1);
    for (i = 0; i < dlldata->PathSegmentCount; i++)
    {
        memcpy( p, base + path[i].Offset, path[i].Length );
        p += path[i].Length / sizeof(WCHAR);
    }
    if (p == buffer || p[-1] == '\\') wcscpy( p, libname );
    else *p = 0;

    if (dlldata->Flags & ACTIVATION_CONTEXT_DATA_DLL_REDIRECTION_PATH_EXPAND)
    {
        RtlExpandEnvironmentStrings( NULL, buffer, wcslen(buffer), NULL, 0, &total );
        if ((*fullname = RtlAllocateHeap( GetProcessHeap(), 0, total * sizeof(WCHAR) )))
            RtlExpandEnvironmentStrings( NULL, buffer, wcslen(buffer), *fullname, total, NULL );
        else
            status = STATUS_NO_MEMORY;

        RtlFreeHeap( GetProcessHeap(), 0, buffer );
    }
    else *fullname = buffer;

    return status;
}


/***********************************************************************
 *	find_actctx_dll
 *
 * Find the full path (if any) of the dll from the activation context.
 */
static NTSTATUS find_actctx_dll( LPCWSTR libname, LPWSTR *fullname )
{
    static const WCHAR winsxsW[] = {'\\','w','i','n','s','x','s','\\'};

    ACTIVATION_CONTEXT_ASSEMBLY_DETAILED_INFORMATION *info = NULL;
    ACTCTX_SECTION_KEYED_DATA data;
    ACTIVATION_CONTEXT_DATA_DLL_REDIRECTION *dlldata;
    UNICODE_STRING nameW;
    NTSTATUS status;
    SIZE_T needed, size = 1024;
    WCHAR *p;
    BOOL cache_hit = FALSE;

    *fullname = NULL;
    RtlInitUnicodeString( &nameW, libname );
    data.cbSize = sizeof(data);
    status = RtlFindActivationContextSectionString( FIND_ACTCTX_SECTION_KEY_RETURN_HACTCTX, NULL,
                                                    ACTIVATION_CONTEXT_SECTION_DLL_REDIRECTION,
                                                    &nameW, &data );
    if (status != STATUS_SUCCESS) return status;

    if (data.ulLength < sizeof(*dlldata))
    {
        status = STATUS_SXS_KEY_NOT_FOUND;
        goto done;
    }
    dlldata = data.lpData;
    if ((cache_hit = actctx_dll_redirect_cache_get( data.hActCtx, libname, fullname, &status )))
        goto done;

    if (!(dlldata->Flags & ACTIVATION_CONTEXT_DATA_DLL_REDIRECTION_PATH_OMITS_ASSEMBLY_ROOT))
    {
        status = build_dlldata_path( libname, &data, fullname );
        goto done;
    }

    for (;;)
    {
        if (!(info = RtlAllocateHeap( GetProcessHeap(), 0, size )))
        {
            status = STATUS_NO_MEMORY;
            goto done;
        }
        status = RtlQueryInformationActivationContext( 0, data.hActCtx, &data.ulAssemblyRosterIndex,
                                                       AssemblyDetailedInformationInActivationContext,
                                                       info, size, &needed );
        if (status == STATUS_SUCCESS) break;
        if (status != STATUS_BUFFER_TOO_SMALL) goto done;
        RtlFreeHeap( GetProcessHeap(), 0, info );
        size = needed;
        /* restart with larger buffer */
    }

    if (!info->lpAssemblyManifestPath)
    {
        status = STATUS_SXS_KEY_NOT_FOUND;
        goto done;
    }

    if ((p = wcsrchr( info->lpAssemblyManifestPath, '\\' )))
    {
        DWORD len, dirlen = info->ulAssemblyDirectoryNameLength / sizeof(WCHAR);
        p++;
        len = wcslen( p );
        if (!dirlen || len <= dirlen ||
            RtlCompareUnicodeStrings( p, dirlen, info->lpAssemblyDirectoryName, dirlen, TRUE ) ||
            wcsicmp( p + dirlen, L".manifest" ))
        {
            /* manifest name does not match directory name, so it's not a global
             * windows/winsxs manifest; use the manifest directory name instead */
            dirlen = p - info->lpAssemblyManifestPath;
            needed = (dirlen + 1) * sizeof(WCHAR) + nameW.Length;
            if (!(*fullname = p = RtlAllocateHeap( GetProcessHeap(), 0, needed )))
            {
                status = STATUS_NO_MEMORY;
                goto done;
            }
            memcpy( p, info->lpAssemblyManifestPath, dirlen * sizeof(WCHAR) );
            p += dirlen;
            wcscpy( p, libname );
            goto done;
        }
    }

    if (!info->lpAssemblyDirectoryName)
    {
        status = STATUS_SXS_KEY_NOT_FOUND;
        goto done;
    }

#ifdef __arm64ec__
/* MyOS: the side-by-side store of an x86-64 process on ARM is the x86-64 system's (see actctx.c) */
#define MYOS_SXS_WINDOWS_DIR L"C:\\WINDOWS"
#else
#define MYOS_SXS_WINDOWS_DIR windows_dir
#endif
    needed = (wcslen(MYOS_SXS_WINDOWS_DIR) * sizeof(WCHAR) +
              sizeof(winsxsW) + info->ulAssemblyDirectoryNameLength + nameW.Length + 2*sizeof(WCHAR));

    if (!(*fullname = p = RtlAllocateHeap( GetProcessHeap(), 0, needed )))
    {
        status = STATUS_NO_MEMORY;
        goto done;
    }
    wcscpy( p, MYOS_SXS_WINDOWS_DIR );
    p += wcslen(p);
    memcpy( p, winsxsW, sizeof(winsxsW) );
    p += ARRAY_SIZE( winsxsW );
    memcpy( p, info->lpAssemblyDirectoryName, info->ulAssemblyDirectoryNameLength );
    p += info->ulAssemblyDirectoryNameLength / sizeof(WCHAR);
    *p++ = '\\';
    wcscpy( p, libname );
done:
    if (!cache_hit && status == STATUS_SUCCESS && *fullname)
        actctx_dll_redirect_cache_store( data.hActCtx, libname, *fullname );
    RtlFreeHeap( GetProcessHeap(), 0, info );
    RtlReleaseActivationContext( data.hActCtx );
    return status;
}



/******************************************************************************
 *	find_apiset_dll
 */
static NTSTATUS find_apiset_dll( const WCHAR *name, WCHAR **fullname )
{
    const API_SET_NAMESPACE *map = sanitize_apiset_map( NtCurrentTeb()->Peb->ApiSetMap );
    const API_SET_NAMESPACE_ENTRY *entry;
    UNICODE_STRING str;
    ULONG len;

    if (get_apiset_entry( map, name, wcslen(name), &entry )) return STATUS_APISET_NOT_PRESENT;
    if (get_apiset_target( map, entry, NULL, &str )) return STATUS_DLL_NOT_FOUND;

    len = wcslen( system_dir ) + str.Length / sizeof(WCHAR);
    if (!(*fullname = RtlAllocateHeap( GetProcessHeap(), 0, (len + 1) * sizeof(WCHAR) )))
        return STATUS_NO_MEMORY;
    wcscpy( *fullname, system_dir );
    memcpy( *fullname + wcslen( system_dir ), str.Buffer, str.Length );
    (*fullname)[len] = 0;
    return STATUS_SUCCESS;
}


/***********************************************************************
 *	get_env_var
 */
static NTSTATUS get_env_var( const WCHAR *name, SIZE_T extra, UNICODE_STRING *ret )
{
    NTSTATUS status;
    SIZE_T len, size = 1024 + extra;

    for (;;)
    {
        ret->Buffer = RtlAllocateHeap( GetProcessHeap(), 0, size * sizeof(WCHAR) );
        status = RtlQueryEnvironmentVariable( NULL, name, wcslen(name),
                                              ret->Buffer, size - extra - 1, &len );
        if (!status)
        {
            ret->Buffer[len] = 0;
            ret->Length = len * sizeof(WCHAR);
            ret->MaximumLength = size * sizeof(WCHAR);
            return status;
        }
        RtlFreeHeap( GetProcessHeap(), 0, ret->Buffer );
        if (status != STATUS_BUFFER_TOO_SMALL)
        {
            ret->Buffer = NULL;
            return status;
        }
        size = len + 1 + extra;
    }
}


/***********************************************************************
 *	find_builtin_without_file
 *
 * Find a builtin dll when the corresponding file cannot be found in the prefix.
 * This is used during prefix bootstrap.
 */
static NTSTATUS find_builtin_without_file( const WCHAR *name, UNICODE_STRING *new_name,
                                           WINE_MODREF **pwm, HANDLE *mapping,
                                           SECTION_IMAGE_INFORMATION *image_info, struct file_id *id )
{
    const WCHAR *ext;
    WCHAR dllpath[32];
    DWORD i, len;
    NTSTATUS status = STATUS_DLL_NOT_FOUND;
    BOOL found_image = FALSE;

    if (contains_path( name )) return status;

    if (!is_prefix_bootstrap)
    {
        /* 16-bit files can't be loaded from the prefix */
        if (!name[1] || wcscmp( name + wcslen(name) - 2, L"16" )) return status;
    }

    if (!get_env_var( L"WINEBUILDDIR", 20 + 2 * wcslen(name) + wcslen(pe_dir), new_name ))
    {
        len = new_name->Length;
        RtlAppendUnicodeToString( new_name, L"\\dlls\\" );
        RtlAppendUnicodeToString( new_name, name );
        if ((ext = wcsrchr( name, '.' )) && !wcscmp( ext, L".dll" )) new_name->Length -= 4 * sizeof(WCHAR);
        RtlAppendUnicodeToString( new_name, pe_dir );
        RtlAppendUnicodeToString( new_name, L"\\" );
        RtlAppendUnicodeToString( new_name, name );
        status = open_dll_file( new_name, pwm, mapping, image_info, id );
        if (status != STATUS_DLL_NOT_FOUND) goto done;

        new_name->Length = len;
        RtlAppendUnicodeToString( new_name, L"\\programs\\" );
        RtlAppendUnicodeToString( new_name, name );
        RtlAppendUnicodeToString( new_name, pe_dir );
        RtlAppendUnicodeToString( new_name, L"\\" );
        RtlAppendUnicodeToString( new_name, name );
        status = open_dll_file( new_name, pwm, mapping, image_info, id );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        RtlFreeUnicodeString( new_name );
    }

    for (i = 0; ; i++)
    {
        swprintf( dllpath, ARRAY_SIZE(dllpath), L"WINEDLLDIR%u", i );
        if (get_env_var( dllpath, wcslen(pe_dir) + wcslen(name) + 1, new_name )) break;
        len = new_name->Length;
        RtlAppendUnicodeToString( new_name, pe_dir );
        RtlAppendUnicodeToString( new_name, L"\\" );
        RtlAppendUnicodeToString( new_name, name );
        status = open_dll_file( new_name, pwm, mapping, image_info, id );
        if (status != STATUS_DLL_NOT_FOUND) goto done;
        new_name->Length = len;
        RtlAppendUnicodeToString( new_name, L"\\" );
        RtlAppendUnicodeToString( new_name, name );
        status = open_dll_file( new_name, pwm, mapping, image_info, id );
        if (status == STATUS_NOT_SUPPORTED) found_image = TRUE;
        else if (status != STATUS_DLL_NOT_FOUND) goto done;
        RtlFreeUnicodeString( new_name );
    }
    if (found_image) status = STATUS_NOT_SUPPORTED;

done:
    RtlFreeUnicodeString( new_name );
    if (!status) build_sysdir_nt_name( name, new_name );
    return status;
}


/***********************************************************************
 *	search_dll_file
 *
 * Search for dll in the specified paths.
 */
static NTSTATUS search_dll_file( LPCWSTR paths, LPCWSTR search, UNICODE_STRING *nt_name,
                                 WINE_MODREF **pwm, HANDLE *mapping, SECTION_IMAGE_INFORMATION *image_info,
                                 struct file_id *id )
{
    WCHAR *name;
    BOOL found_image = FALSE;
    NTSTATUS status = STATUS_DLL_NOT_FOUND;
    ULONG len;

    if (!paths) paths = default_load_path;
    if (!paths) return STATUS_DLL_NOT_FOUND;
    len = wcslen( paths );

    if (len < wcslen( system_dir )) len = wcslen( system_dir );
    len += wcslen( search ) + 2;

    if (!(name = RtlAllocateHeap( GetProcessHeap(), 0, len * sizeof(WCHAR) )))
        return STATUS_NO_MEMORY;

    while (*paths)
    {
        LPCWSTR ptr = paths;

        while (*ptr && *ptr != ';') ptr++;
        len = ptr - paths;
        if (*ptr == ';') ptr++;
        memcpy( name, paths, len * sizeof(WCHAR) );
        if (len && name[len - 1] != '\\') name[len++] = '\\';
        wcscpy( name + len, search );

        /* MyOS: OpenGL on the GPU for every program - at the system directory, opengl32.dll and
         * libgallium_wgl.dll come from SYSTEM32\IRIS\ (Mesa) when the Intel GPU's driver runs, the
         * second one also in a virtual machine whose display adapter does 3D (ntdll_myos
         * myos_iris_selected, myos_gpu_library; MYOS_GL=soft keeps llvmpipe).  A copy in the
         * application directory was tried before and wins. */
        if (len == wcslen( system_dir ) && !wcsnicmp( name, system_dir, len ) &&
            (!wcsicmp( search, L"opengl32.dll" ) || !wcsicmp( search, L"libgallium_wgl.dll" )))
        {
            extern int myos_iris_selected(void), myos_gpu_library(void);
            WCHAR iris[MAX_PATH];
            if (len + 5 + wcslen( search ) < MAX_PATH && ((search[0] | 32) == 'l' ? myos_gpu_library() : myos_iris_selected()))
            {
                memcpy( iris, name, len * sizeof(WCHAR) );
                wcscpy( iris + len, L"IRIS\\" );
                wcscat( iris, search );
                nt_name->Buffer = NULL;
                if (!RtlDosPathNameToNtPathName_U_WithStatus( iris, nt_name, NULL, NULL ))
                {
                    status = open_dll_file( nt_name, pwm, mapping, image_info, id );
                    if (status != STATUS_DLL_NOT_FOUND && status != STATUS_NOT_SUPPORTED) goto done;
                    RtlFreeUnicodeString( nt_name );
                }
            }
        }

        nt_name->Buffer = NULL;
        if ((status = RtlDosPathNameToNtPathName_U_WithStatus( name, nt_name, NULL, NULL ))) goto done;

        status = open_dll_file( nt_name, pwm, mapping, image_info, id );
        {   /* MyOS: MYOS_EXC_TRACE=2 - every place a library is looked for, with the result (first 300) */
            extern const char *myos_getenv( const char *key );
            static int search_trace = -1;
            static unsigned int search_logged;
            if (search_trace < 0) { const char *e = myos_dbgenv( "MYOS_EXC_TRACE" ); search_trace = (e && *e == '2'); }
            if (search_trace && search_logged++ < 300) ldr_diag( "[WINE-LDR] search %ls -> %08x\n", name, (unsigned int)status );
        }
        if (status == STATUS_NOT_SUPPORTED) found_image = TRUE;
        else if (status != STATUS_DLL_NOT_FOUND) goto done;
        RtlFreeUnicodeString( nt_name );
        paths = ptr;
    }

    if (found_image) status = STATUS_NOT_SUPPORTED;

done:
    RtlFreeHeap( GetProcessHeap(), 0, name );
    return status;
}

/***********************************************************************
 *	find_dll_file
 *
 * Find the file (or already loaded module) for a given dll name.
 */
static NTSTATUS find_dll_file( const WCHAR *load_path, const WCHAR *libname, UNICODE_STRING *nt_name,
                               WINE_MODREF **pwm, HANDLE *mapping, SECTION_IMAGE_INFORMATION *image_info,
                               struct file_id *id, BOOL *redirected, BOOL find_loaded )
{
    WCHAR *fullname = NULL;
    NTSTATUS status;
    ULONG wow64_old_value = 0;

    *pwm = NULL;
    *redirected = FALSE;
    nt_name->Buffer = NULL;

    if (!contains_path( libname ))
    {
        status = find_apiset_dll( libname, &fullname );
        if (status == STATUS_DLL_NOT_FOUND) return status;

        if (status)
        {
            status = find_actctx_dll( libname, &fullname );
            if (status == STATUS_SUCCESS) *redirected = TRUE;
        }

        if (status == STATUS_SUCCESS)
        {
            TRACE ("found %s for %s\n", debugstr_w(fullname), debugstr_w(libname) );
            libname = fullname;
        }
        else
        {
            if (status != STATUS_SXS_KEY_NOT_FOUND) return status;
            if ((*pwm = find_basename_module( libname ))) return STATUS_SUCCESS;
            if (find_loaded)
            {
                TRACE( "Skipping file search for %s.\n", debugstr_w(libname) );
                return STATUS_DLL_NOT_FOUND;
            }
            if (!open_known_dll( libname, nt_name, pwm, mapping, image_info, id )) return STATUS_SUCCESS;
        }
    }

    /* Win 7/2008R2 and up seem to re-enable WoW64 FS redirection when loading libraries */
    RtlWow64EnableFsRedirectionEx( 0, &wow64_old_value );

    if (RtlDetermineDosPathNameType_U( libname ) == RtlPathTypeRelative)
    {
        status = search_dll_file( load_path, libname, nt_name, pwm, mapping, image_info, id );
        if (status == STATUS_DLL_NOT_FOUND)
            status = find_builtin_without_file( libname, nt_name, pwm, mapping, image_info, id );
    }
    else if (!(status = RtlDosPathNameToNtPathName_U_WithStatus( libname, nt_name, NULL, NULL )))
        status = open_dll_file( nt_name, pwm, mapping, image_info, id );

    if (status == STATUS_NOT_SUPPORTED) status = STATUS_INVALID_IMAGE_FORMAT;

    RtlFreeHeap( GetProcessHeap(), 0, fullname );
    if (wow64_old_value) RtlWow64EnableFsRedirectionEx( 1, &wow64_old_value );
    return status;
}


/***********************************************************************
 *	load_dll  (internal)
 *
 * Load a PE style module according to the load order.
 * The loader_section must be locked while calling this function.
 */
static NTSTATUS load_dll( const WCHAR *load_path, const WCHAR *libname, DWORD flags, WINE_MODREF** pwm, BOOL system )
{
    UNICODE_STRING nt_name;
    struct file_id id;
    HANDLE mapping = 0;
    SECTION_IMAGE_INFORMATION image_info;
    NTSTATUS nts = STATUS_DLL_NOT_FOUND;
    BOOL redirected = FALSE;
    void *prev;
    ULONGLONG start_us = 0;
    char libname_a[96];

    TRACE( "looking for %s in %s\n", debugstr_w(libname), debugstr_w(load_path) );
    loader_wstr_to_ascii( libname, libname_a, sizeof(libname_a) );
    if (loader_startup_log_enabled())
    {
        start_us = loader_now_us();
        loader_startup_logf( "load_dll enter %s flags=0x%lx system=%u",
                             libname_a[0] ? libname_a : "(null)", flags, system );
    }

    if (system && system_dll_path.Buffer)
    {
        loader_startup_logf( "load_dll system search begin %s", libname_a[0] ? libname_a : "(null)" );
        nts = search_dll_file( system_dll_path.Buffer, libname, &nt_name, pwm, &mapping, &image_info, &id );
        loader_startup_logf( "load_dll system search done %s status=0x%lx pwm=%p mapping=%p",
                             libname_a[0] ? libname_a : "(null)", nts, pwm ? *pwm : NULL, mapping );
    }

    if (nts)
    {
        loader_startup_logf( "load_dll find_dll_file begin %s", libname_a[0] ? libname_a : "(null)" );
        nts = find_dll_file( load_path, libname, &nt_name, pwm, &mapping, &image_info, &id,
                             &redirected, FALSE );
        loader_startup_logf( "load_dll find_dll_file done %s status=0x%lx redirected=%u pwm=%p mapping=%p",
                             libname_a[0] ? libname_a : "(null)", nts, redirected,
                             pwm ? *pwm : NULL, mapping );
        system = FALSE;
    }

    if (*pwm)  /* found already loaded module */
    {
        modref_addref_count( *pwm );

        TRACE("Found %s for %s at %p, count=%d\n",
              debugstr_w((*pwm)->ldr.FullDllName.Buffer), debugstr_w(libname),
              (*pwm)->ldr.DllBase, (*pwm)->ldr.LoadCount);
        if (loader_startup_log_enabled())
        {
            ULONGLONG dt = loader_now_us() - start_us;
            loader_startup_logf( "load_dll reuse %s base=%p count=%d took=%llu.%03llu",
                                 libname_a[0] ? libname_a : "(null)",
                                 (*pwm)->ldr.DllBase, (*pwm)->ldr.LoadCount,
                                 dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
        }
        RtlFreeUnicodeString( &nt_name );
        return STATUS_SUCCESS;
    }

    if (nts && nts != STATUS_INVALID_IMAGE_NOT_MZ) goto done;

    prev = NtCurrentTeb()->Tib.ArbitraryUserPointer;
    NtCurrentTeb()->Tib.ArbitraryUserPointer = nt_name.Buffer + 4;

    switch (nts)
    {
    case STATUS_INVALID_IMAGE_NOT_MZ:  /* not in PE format, maybe it's a .so file */
        loader_startup_logf( "load_dll load_so begin %s", libname_a[0] ? libname_a : "(null)" );
        if (__wine_unixlib_handle) nts = load_so_dll( load_path, &nt_name, flags, pwm );
        loader_startup_logf( "load_dll load_so done %s status=0x%lx pwm=%p",
                             libname_a[0] ? libname_a : "(null)", nts, pwm ? *pwm : NULL );
        break;

    case STATUS_SUCCESS:  /* valid PE file */
        loader_startup_logf( "load_dll load_native begin %s mapping=%p system=%u redirected=%u",
                             libname_a[0] ? libname_a : "(null)", mapping, system, redirected );
        nts = load_native_dll( load_path, &nt_name, mapping, &image_info, &id, flags, system,
                               redirected, pwm );
        loader_startup_logf( "load_dll load_native done %s status=0x%lx pwm=%p base=%p",
                             libname_a[0] ? libname_a : "(null)", nts, pwm ? *pwm : NULL,
                             (pwm && *pwm) ? (*pwm)->ldr.DllBase : NULL );
        break;
    }

    NtCurrentTeb()->Tib.ArbitraryUserPointer = prev;

done:
    if (nts == STATUS_SUCCESS)
    {
        TRACE("Loaded module %s at %p\n", debugstr_us(&nt_name), (*pwm)->ldr.DllBase);
        loader_debug_notify_load_dll( *pwm );
        if (loader_startup_log_enabled())
        {
            ULONGLONG dt = loader_now_us() - start_us;
            loader_startup_logf( "load_dll loaded %s base=%p took=%llu.%03llu",
                                 libname_a[0] ? libname_a : "(null)",
                                 (*pwm)->ldr.DllBase,
                                 dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
        }
    }
    else
    {
        WARN("Failed to load module %s; status=%lx\n", debugstr_w(libname), nts);
        if (loader_startup_log_enabled())
        {
            ULONGLONG dt = loader_now_us() - start_us;
            loader_startup_logf( "load_dll failed %s status=0x%lx took=%llu.%03llu",
                                 libname_a[0] ? libname_a : "(null)", nts,
                                 dt / 1000000ULL, (dt / 1000ULL) % 1000ULL );
        }
    }

    if (mapping) NtClose( mapping );
    RtlFreeUnicodeString( &nt_name );
    return nts;
}


/***********************************************************************
 *              __wine_ctrl_routine
 */
NTSTATUS WINAPI __wine_ctrl_routine( void *arg )
{
    DWORD ret = pCtrlRoutine ? pCtrlRoutine( arg ) : 0;
    RtlExitUserThread( ret );
}


/***********************************************************************
 *           __wine_unix_spawnvp
 */
NTSTATUS WINAPI __wine_unix_spawnvp( char * const argv[], int wait )
{
    struct wine_spawnvp_params params = { (char **)argv, wait };

    return WINE_UNIX_CALL( unix_wine_spawnvp, &params );
}


/***********************************************************************
 *           wine_server_call
 */
unsigned int CDECL wine_server_call( void *req_ptr )
{
    return WINE_UNIX_CALL( unix_wine_server_call, req_ptr );
}


/***********************************************************************
 *           wine_server_fd_to_handle
 */
NTSTATUS CDECL wine_server_fd_to_handle( int fd, unsigned int access, unsigned int attributes,
                                         HANDLE *handle )
{
    struct wine_server_fd_to_handle_params params = { fd, access, attributes, handle };

    return WINE_UNIX_CALL( unix_wine_server_fd_to_handle, &params );
}


/***********************************************************************
 *           wine_server_handle_to_fd (NTDLL.@)
 */
NTSTATUS CDECL wine_server_handle_to_fd( HANDLE handle, unsigned int access, int *unix_fd,
                                         unsigned int *options )
{
    struct wine_server_handle_to_fd_params params = { handle, access, unix_fd, options };

    return WINE_UNIX_CALL( unix_wine_server_handle_to_fd, &params );
}

/******************************************************************
 *		LdrLoadDll (NTDLL.@)
 */
/* MyOS: on Windows 11 Firefox brings the Windows App SDK along and asks it for one small thing: that the title bar it draws itself
 * counts as a collapsed one.  Its message system runs here, but the library then asks for a DirectComposition device (dcomp.dll:
 * E_NOTIMPL so far) and uses the pointer it did not get: Firefox would end 100 seconds after its start.  It goes on without the library when
 * that cannot be loaded.  MYOS_APPSDK=1 loads it all the same; the rule can go when dcomp.dll makes devices. */
static BOOL not_for_firefox( const WCHAR *libname )
{
    static const WCHAR name[] = L"Microsoft.UI.Windowing.dll";
    const WCHAR *p, *base = libname;
    unsigned int i;

    for (p = libname; *p; p++) if (*p == '\\' || *p == '/') base = p + 1;
    for (i = 0; name[i]; i++) if ((base[i] | 0x20) != (name[i] | 0x20)) return FALSE;
    if (base[i] || !find_basename_module( L"xul.dll" )) return FALSE;
    {
        const char *on = myos_dbgenv( "MYOS_APPSDK" );
        return !(on && *on == '1');
    }
}

NTSTATUS WINAPI DECLSPEC_HOTPATCH LdrLoadDll(LPCWSTR search_path, DWORD *load_flags,
                                             const UNICODE_STRING *libname, HMODULE* hModule)
{
    const ULONG load_library_search_flags = LOAD_WITH_ALTERED_SEARCH_PATH | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
                | LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS
                | LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    WINE_MODREF *wm = NULL;
    NTSTATUS nts;
    ULONG flags = 0;
    WCHAR *dllname = append_dll_ext( libname->Buffer );
    WCHAR *path_name = NULL, *dummy;

    if (load_flags) flags = *load_flags;
    if (!search_path || ((ULONG_PTR)search_path & 1))
    {
        if ((nts = LdrGetDllPath( libname->Buffer, (ULONG_PTR)search_path & load_library_search_flags, &path_name, &dummy )))
            return nts;
    }
    else path_name = (WCHAR *)search_path;

    RtlEnterCriticalSection( &loader_section );

    if (not_for_firefox( dllname ? dllname : libname->Buffer )) nts = STATUS_DLL_NOT_FOUND;
    else nts = load_dll( path_name, dllname ? dllname : libname->Buffer, flags, &wm, FALSE );

    if (nts == STATUS_SUCCESS)
    {
        nts = process_attach( wm->ldr.DdagNode, NULL );
        if (nts != STATUS_SUCCESS)
        {
            LdrUnloadDll(wm->ldr.DllBase);
            wm = NULL;
        }
    }
    if (wm)
    {
        /* MyOS: MYOS_EXC_TRACE=1 - the libraries a program loads by itself (first 60) */
        extern const char *myos_getenv( const char *key );
        static int ld_trace = -1;
        static unsigned int ld_logged;
        *hModule = wm->ldr.DllBase;
        {
            extern void myos_bp_module_loaded( const WCHAR *name, void *base );
            myos_bp_module_loaded( libname->Buffer, wm->ldr.DllBase );   /* MYOS_BP logging breakpoints */
        }
        if (ld_trace < 0) { const char *e = myos_dbgenv( "MYOS_EXC_TRACE" ); ld_trace = (e && *e && *e != '0'); }
        if (ld_trace && ld_logged++ < 60)
            ldr_diag( "[WINE-LDR] LdrLoadDll %ls -> %p\n", libname->Buffer, wm->ldr.DllBase );
    }
    else
    {
        /* MyOS: MYOS_EXC_TRACE=1 - a library that was asked for and did not load, with the reason
         * (first 24 per process; programs probe several places, so most of these are harmless) */
        extern const char *myos_getenv( const char *key );
        static unsigned int fail_logs;
        const char *e = myos_dbgenv( "MYOS_EXC_TRACE" );
        if (e && *e && *e != '0' && fail_logs++ < 24)
            ldr_diag( "[WINE-LDR] LdrLoadDll %ls failed: status %08x\n", libname->Buffer, (unsigned int)nts );
    }

    RtlLeaveCriticalSection( &loader_section );
    RtlFreeHeap( GetProcessHeap(), 0, dllname );
    if (path_name != search_path) RtlReleasePath( path_name );
    return nts;
}


/******************************************************************
 *		LdrGetDllFullName (NTDLL.@)
 */
NTSTATUS WINAPI LdrGetDllFullName( HMODULE module, UNICODE_STRING *name )
{
    WINE_MODREF *wm;
    NTSTATUS status;

    TRACE( "module %p, name %p.\n", module, name );

    if (!module) module = NtCurrentTeb()->Peb->ImageBaseAddress;

    RtlEnterCriticalSection( &loader_section );
    wm = get_modref( module );
    if (wm)
    {
        RtlCopyUnicodeString( name, &wm->ldr.FullDllName );
        if (name->MaximumLength < wm->ldr.FullDllName.Length + sizeof(WCHAR)) status = STATUS_BUFFER_TOO_SMALL;
        else status = STATUS_SUCCESS;
    } else status = STATUS_DLL_NOT_FOUND;
    RtlLeaveCriticalSection( &loader_section );

    return status;
}


/******************************************************************
 *		LdrGetDllHandleEx (NTDLL.@)
 */
NTSTATUS WINAPI LdrGetDllHandleEx( ULONG flags, LPCWSTR load_path, ULONG *dll_characteristics,
                                           const UNICODE_STRING *name, HMODULE *base )
{
    static const ULONG supported_flags = LDR_GET_DLL_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT
                                         | LDR_GET_DLL_HANDLE_EX_FLAG_PIN;
    static const ULONG valid_flags = LDR_GET_DLL_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT
                                     | LDR_GET_DLL_HANDLE_EX_FLAG_PIN | 4;
    SECTION_IMAGE_INFORMATION image_info;
    UNICODE_STRING nt_name;
    struct file_id id;
    BOOL redirected;
    NTSTATUS status;
    WINE_MODREF *wm;
    WCHAR *dllname;
    HANDLE mapping;

    TRACE( "flags %#lx, load_path %p, dll_characteristics %p, name %p, base %p.\n",
            flags, load_path, dll_characteristics, name, base );

    if (flags & ~valid_flags) return STATUS_INVALID_PARAMETER;

    if ((flags & (LDR_GET_DLL_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT | LDR_GET_DLL_HANDLE_EX_FLAG_PIN))
                 == (LDR_GET_DLL_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT | LDR_GET_DLL_HANDLE_EX_FLAG_PIN))
        return STATUS_INVALID_PARAMETER;

    if (flags & ~supported_flags) FIXME( "Unsupported flags %#lx.\n", flags );
    if (dll_characteristics) FIXME( "dll_characteristics unsupported.\n" );

    dllname = append_dll_ext( name->Buffer );

    RtlEnterCriticalSection( &loader_section );

    status = find_dll_file( load_path, dllname ? dllname : name->Buffer,
                            &nt_name, &wm, &mapping, &image_info, &id, &redirected, TRUE );

    if (wm) *base = wm->ldr.DllBase;
    else
    {
        if (status == STATUS_SUCCESS) NtClose( mapping );
        status = STATUS_DLL_NOT_FOUND;
    }
    RtlFreeUnicodeString( &nt_name );

    if (!status)
    {
        if (flags & LDR_GET_DLL_HANDLE_EX_FLAG_PIN)
            LdrAddRefDll( LDR_ADDREF_DLL_PIN, *base );
        else if (!(flags & LDR_GET_DLL_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT))
            LdrAddRefDll( 0, *base );
    }

    RtlLeaveCriticalSection( &loader_section );
    RtlFreeHeap( GetProcessHeap(), 0, dllname );
    TRACE( "%s -> %p (load path %s)\n", debugstr_us(name), status ? NULL : *base, debugstr_w(load_path) );
    return status;
}


/******************************************************************
 *		LdrGetDllHandle (NTDLL.@)
 */
NTSTATUS WINAPI LdrGetDllHandle( LPCWSTR load_path, ULONG flags, const UNICODE_STRING *name, HMODULE *base )
{
    return LdrGetDllHandleEx( LDR_GET_DLL_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, load_path, NULL, name, base );
}


/******************************************************************
 *		LdrAddRefDll (NTDLL.@)
 */
NTSTATUS WINAPI LdrAddRefDll( ULONG flags, HMODULE module )
{
    NTSTATUS ret = STATUS_SUCCESS;
    WINE_MODREF *wm;

    if (flags & ~LDR_ADDREF_DLL_PIN) FIXME( "%p flags %lx not implemented\n", module, flags );

    RtlEnterCriticalSection( &modtree_section );   /* not the loader lock: see modtree_section */

    {
        RTL_BALANCED_NODE *node = rtl_rb_tree_get( &base_address_index_tree, module, base_address_compare );
        wm = node ? CONTAINING_RECORD( CONTAINING_RECORD( node, LDR_DATA_TABLE_ENTRY, BaseAddressIndexNode ),
                                       WINE_MODREF, ldr ) : NULL;
    }
    if (wm)
    {
        if (flags & LDR_ADDREF_DLL_PIN)
            wm->ldr.LoadCount = -1;
        else
            modref_addref_count( wm );
        TRACE( "(%s) ldr.LoadCount: %d\n", debugstr_w(wm->ldr.BaseDllName.Buffer), wm->ldr.LoadCount );
    }
    else ret = STATUS_INVALID_PARAMETER;

    RtlLeaveCriticalSection( &modtree_section );
    return ret;
}


/***********************************************************************
 *           LdrProcessRelocationBlock  (NTDLL.@)
 *
 * Apply relocations to a given page of a mapped PE image.
 */
IMAGE_BASE_RELOCATION * WINAPI LdrProcessRelocationBlock( void *page, UINT count,
                                                          USHORT *relocs, INT_PTR delta )
{
    while (count--)
    {
        USHORT offset = *relocs & 0xfff;
        int type = *relocs >> 12;
        switch(type)
        {
        case IMAGE_REL_BASED_ABSOLUTE:
            break;
        case IMAGE_REL_BASED_HIGH:
            *(short *)((char *)page + offset) += HIWORD(delta);
            break;
        case IMAGE_REL_BASED_LOW:
            *(short *)((char *)page + offset) += LOWORD(delta);
            break;
        case IMAGE_REL_BASED_HIGHLOW:
            *(int *)((char *)page + offset) += delta;
            break;
#ifdef _WIN64
        case IMAGE_REL_BASED_DIR64:
            *(INT_PTR *)((char *)page + offset) += delta;
            break;
#elif defined(__arm__)
        case IMAGE_REL_BASED_THUMB_MOV32:
        {
            UINT *inst = (UINT *)((char *)page + offset);
            WORD lo = ((inst[0] << 1) & 0x0800) + ((inst[0] << 12) & 0xf000) +
                      ((inst[0] >> 20) & 0x0700) + ((inst[0] >> 16) & 0x00ff);
            WORD hi = ((inst[1] << 1) & 0x0800) + ((inst[1] << 12) & 0xf000) +
                      ((inst[1] >> 20) & 0x0700) + ((inst[1] >> 16) & 0x00ff);
            DWORD imm = MAKELONG( lo, hi ) + delta;

            lo = LOWORD( imm );
            hi = HIWORD( imm );

            if ((inst[0] & 0x8000fbf0) != 0x0000f240 || (inst[1] & 0x8000fbf0) != 0x0000f2c0)
                ERR("wrong Thumb2 instruction @%p %08x:%08x, expected MOVW/MOVT\n",
                    inst, inst[0], inst[1] );

            inst[0] = (inst[0] & 0x8f00fbf0) + ((lo >> 1) & 0x0400) + ((lo >> 12) & 0x000f) +
                                               ((lo << 20) & 0x70000000) + ((lo << 16) & 0xff0000);
            inst[1] = (inst[1] & 0x8f00fbf0) + ((hi >> 1) & 0x0400) + ((hi >> 12) & 0x000f) +
                                               ((hi << 20) & 0x70000000) + ((hi << 16) & 0xff0000);
            break;
        }
#endif
        default:
            FIXME("Unknown/unsupported fixup type %x.\n", type);
            return NULL;
        }
        relocs++;
    }
    return (IMAGE_BASE_RELOCATION *)relocs;  /* return address of next block */
}


/******************************************************************
 *		LdrQueryProcessModuleInformation
 *
 */
NTSTATUS WINAPI LdrQueryProcessModuleInformation(RTL_PROCESS_MODULES *smi,
                                                 ULONG buf_size, ULONG* req_size)
{
    RTL_PROCESS_MODULE_INFORMATION *sm = &smi->Modules[0];
    ULONG               size = sizeof(ULONG);
    NTSTATUS            nts = STATUS_SUCCESS;
    ANSI_STRING         str;
    char*               ptr;
    PLIST_ENTRY         mark, entry;
    LDR_DATA_TABLE_ENTRY *mod;
    WORD id = 0;

    smi->ModulesCount = 0;

    RtlEnterCriticalSection( &loader_section );
    mark = &NtCurrentTeb()->Peb->LdrData->InLoadOrderModuleList;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        size += sizeof(*sm);
        if (size <= buf_size)
        {
            sm->Section = 0; /* FIXME */
            sm->MappedBaseAddress = mod->DllBase;
            sm->ImageBaseAddress = mod->DllBase;
            sm->ImageSize = mod->SizeOfImage;
            sm->Flags = mod->Flags;
            sm->LoadOrderIndex = id++;
            sm->InitOrderIndex = 0; /* FIXME */
            sm->LoadCount = mod->LoadCount;
            str.Length = 0;
            str.MaximumLength = MAXIMUM_FILENAME_LENGTH;
            str.Buffer = (char*)sm->Name;
            RtlUnicodeStringToAnsiString(&str, &mod->FullDllName, FALSE);
            ptr = strrchr(str.Buffer, '\\');
            sm->NameOffset = (ptr != NULL) ? (ptr - str.Buffer + 1) : 0;

            smi->ModulesCount++;
            sm++;
        }
        else nts = STATUS_INFO_LENGTH_MISMATCH;
    }
    RtlLeaveCriticalSection( &loader_section );

    if (req_size) *req_size = size;

    return nts;
}


static NTSTATUS query_dword_option( HANDLE hkey, LPCWSTR name, LONG *value )
{
    NTSTATUS status;
    UNICODE_STRING str;
    ULONG size;
    WCHAR buffer[64];
    KEY_VALUE_PARTIAL_INFORMATION *info = (KEY_VALUE_PARTIAL_INFORMATION *)buffer;

    RtlInitUnicodeString( &str, name );

    size = sizeof(buffer) - sizeof(WCHAR);
    if ((status = NtQueryValueKey( hkey, &str, KeyValuePartialInformation, buffer, size, &size )))
        return status;

    if (info->Type != REG_DWORD)
    {
        buffer[size / sizeof(WCHAR)] = 0;
        *value = wcstoul( (WCHAR *)info->Data, 0, 16 );
    }
    else memcpy( value, info->Data, sizeof(*value) );
    return status;
}

static NTSTATUS query_string_option( HANDLE hkey, LPCWSTR name, ULONG type,
                                     void *data, ULONG in_size, ULONG *out_size )
{
    NTSTATUS status;
    UNICODE_STRING str;
    ULONG size;
    char *buffer;
    KEY_VALUE_PARTIAL_INFORMATION *info;
    static const int info_size = FIELD_OFFSET( KEY_VALUE_PARTIAL_INFORMATION, Data );

    RtlInitUnicodeString( &str, name );

    size = info_size + in_size;
    if (!(buffer = RtlAllocateHeap( GetProcessHeap(), 0, size ))) return STATUS_NO_MEMORY;
    info = (KEY_VALUE_PARTIAL_INFORMATION *)buffer;
    status = NtQueryValueKey( hkey, &str, KeyValuePartialInformation, buffer, size, &size );
    if (!status || status == STATUS_BUFFER_OVERFLOW)
    {
        if (out_size) *out_size = info->DataLength;
        if (data && !status) memcpy( data, info->Data, info->DataLength );
    }
    RtlFreeHeap( GetProcessHeap(), 0, buffer );
    return status;
}


/******************************************************************
 *		LdrQueryImageFileExecutionOptions  (NTDLL.@)
 */
NTSTATUS WINAPI LdrQueryImageFileExecutionOptions( const UNICODE_STRING *key, LPCWSTR value, ULONG type,
                                                   void *data, ULONG in_size, ULONG *out_size )
{
    static const WCHAR optionsW[] = L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\";
    WCHAR path[MAX_PATH + ARRAY_SIZE( optionsW )];
    OBJECT_ATTRIBUTES attr;
    UNICODE_STRING name_str;
    HANDLE hkey;
    NTSTATUS status;
    ULONG len;
    WCHAR *p;

    InitializeObjectAttributes( &attr, &name_str, OBJ_CASE_INSENSITIVE, 0, NULL );
    p = key->Buffer + key->Length / sizeof(WCHAR);
    while (p > key->Buffer && p[-1] != '\\') p--;
    len = key->Length - (p - key->Buffer) * sizeof(WCHAR);
    name_str.Buffer = path;
    name_str.Length = sizeof(optionsW) - sizeof(WCHAR) + len;
    name_str.MaximumLength = name_str.Length;
    memcpy( path, optionsW, sizeof(optionsW) );
    memcpy( path + ARRAY_SIZE( optionsW ) - 1, p, len );
    if ((status = NtOpenKey( &hkey, KEY_QUERY_VALUE, &attr ))) return status;

    if (type == REG_DWORD)
    {
        if (out_size) *out_size = sizeof(ULONG);
        if (in_size >= sizeof(ULONG)) status = query_dword_option( hkey, value, data );
        else status = STATUS_BUFFER_OVERFLOW;
    }
    else status = query_string_option( hkey, value, type, data, in_size, out_size );

    NtClose( hkey );
    return status;
}


/******************************************************************
 *		RtlDllShutdownInProgress  (NTDLL.@)
 */
BOOLEAN WINAPI RtlDllShutdownInProgress(void)
{
    return process_detaching;
}

/****************************************************************************
 *              LdrResolveDelayLoadedAPI   (NTDLL.@)
 */
void* WINAPI LdrResolveDelayLoadedAPI( void* base, const IMAGE_DELAYLOAD_DESCRIPTOR* desc,
                                       PDELAYLOAD_FAILURE_DLL_CALLBACK dllhook,
                                       PDELAYLOAD_FAILURE_SYSTEM_ROUTINE syshook,
                                       IMAGE_THUNK_DATA* addr, ULONG flags )
{
    const IMAGE_NT_HEADERS *nt = RtlImageNtHeader( base );
    const IMAGE_IMPORT_BY_NAME *iibn = NULL;
    IMAGE_THUNK_DATA *pIAT, *pINT;
    DELAYLOAD_INFO delayinfo;
    UNICODE_STRING mod;
    const CHAR* name;
    HMODULE *phmod;
    NTSTATUS nts;
    FARPROC fp;
    INT_PTR id;
    WORD ordinal = 0;

    TRACE( "(%p, %p, %p, %p, %p, 0x%08lx)\n", base, desc, dllhook, syshook, addr, flags );

    /* MyOS (0307, measured: build/apptest/apps/delayapi.c): what is no longer a place in the library itself was found already */
    fp = (FARPROC)(ULONG_PTR)addr->u1.Function;
    if (fp && nt && (ULONG_PTR)fp - (ULONG_PTR)base >= nt->OptionalHeader.SizeOfImage) return fp;

    phmod = get_rva(base, desc->ModuleHandleRVA);
    pIAT = get_rva(base, desc->ImportAddressTableRVA);
    pINT = get_rva(base, desc->ImportNameTableRVA);
    name = get_rva(base, desc->DllNameRVA);
    id = addr - pIAT;
    if (IMAGE_SNAP_BY_ORDINAL(pINT[id].u1.Ordinal)) ordinal = LOWORD(pINT[id].u1.Ordinal);
    else iibn = get_rva(base, pINT[id].u1.AddressOfData);

    if (!*phmod)
    {
        if (!RtlCreateUnicodeStringFromAsciiz(&mod, name))
        {
            nts = STATUS_NO_MEMORY;
            goto fail;
        }
        nts = LdrLoadDll(NULL, 0, &mod, phmod);
        RtlFreeUnicodeString(&mod);
        if (nts) goto fail;
    }

    if (iibn)
    {
        ANSI_STRING fnc;

        RtlInitAnsiString(&fnc, (char*)iibn->Name);
        nts = LdrGetProcedureAddress(*phmod, &fnc, 0, (void**)&fp);
    }
    else if ((nts = LdrGetProcedureAddress(*phmod, NULL, ordinal, (void**)&fp))) nts = STATUS_ORDINAL_NOT_FOUND;
    if (!nts)
    {
        pIAT[id].u1.Function = (ULONG_PTR)fp;
        return fp;
    }

fail:
    delayinfo.Size = sizeof(delayinfo);
    delayinfo.DelayloadDescriptor = desc;
    delayinfo.ThunkAddress = addr;
    delayinfo.TargetDllName = name;
    delayinfo.TargetApiDescriptor.ImportDescribedByName = iibn != NULL;
    if (iibn) delayinfo.TargetApiDescriptor.Description.Name = (const char *)iibn->Name;
    else delayinfo.TargetApiDescriptor.Description.Ordinal = ordinal;
    delayinfo.TargetModuleBase = *phmod;
    delayinfo.Unused = NULL;
    delayinfo.LastError = RtlNtStatusToDosError( nts );

    /* the library's own hook first, then the system's (it raises ERROR_DELAY_LOAD_FAILED) */
    fp = dllhook ? dllhook(4, &delayinfo) : NULL;
    if (!fp && syshook) fp = syshook(name, iibn ? (const char *)iibn->Name : (const char *)(DWORD_PTR)ordinal);
    if (fp && !iibn && *phmod) pIAT[id].u1.Function = (ULONG_PTR)fp;
    return fp;
}

/******************************************************************
 *		LdrShutdownProcess (NTDLL.@)
 *
 */
void WINAPI LdrShutdownProcess(void)
{
    BOOL detaching = process_detaching;

    TRACE("()\n");

    process_detaching = TRUE;
    if (!detaching)
        RtlProcessFlsData( NtCurrentTeb()->FlsSlots, 1 );

    process_detach();
}

#ifdef MYOS_WINE
static void myos_release_owned_shutdown_crit( RTL_CRITICAL_SECTION *crit )
{
    unsigned int guard = 64;
    HANDLE tid = ULongToHandle( GetCurrentThreadId() );

    while (crit && crit->OwningThread == tid && crit->RecursionCount > 0 && guard--)
        RtlLeaveCriticalSection( crit );
}

void myos_loader_release_current_thread_locks(void)
{
    myos_release_owned_shutdown_crit( NtCurrentTeb()->Peb->FastPebLock );
    myos_release_owned_shutdown_crit( &loader_section );
}

static BOOL myos_is_teb_inline_thread_tls( const void *ptr )
{
    const char *teb = (const char *)NtCurrentTeb();
    const char *tls = ptr;

    return tls >= teb && tls < teb + 0x10000;
}

NTSTATUS myos_loader_init_current_thread(void)
{
    static unsigned int thread_init_log_count;
    TEB *teb = NtCurrentTeb();
    WINE_MODREF *wm = NULL;
    NTSTATUS status = STATUS_SUCCESS;
    BOOL already_initialized;

    /* like the first thread (loader_init): the user's locale, not the en-US the kernel writes into every TEB */
    if (teb) NtQueryDefaultLocale( TRUE, &teb->CurrentLocale );
    if (!teb || teb->SkipLoaderInit) return STATUS_SUCCESS;
    if (process_detaching) return STATUS_PROCESS_IS_TERMINATING;

    /* Threads created through the MyOS syscall backend enter directly through
     * myos_thread_start_trampoline(), bypassing Wine's LdrInitializeThunk path.
     * Before the process loader is ready there is nothing useful to attach yet.
     */
    if (!imports_fixup_done || !teb->Peb || !teb->Peb->LdrData || !teb->Peb->ProcessHeap)
        return STATUS_SUCCESS;

    RtlEnterCriticalSection( &loader_section );

    already_initialized = teb->FlsSlots && teb->ThreadLocalStoragePointer &&
                          !myos_is_teb_inline_thread_tls( teb->ThreadLocalStoragePointer );
    if (already_initialized || !attach_done) goto done;

    if (teb->ThreadLocalStoragePointer &&
        myos_is_teb_inline_thread_tls( teb->ThreadLocalStoragePointer ))
    {
        if (thread_init_log_count < 32)
        {
            DbgPrint("[WINE-LDR] replace inline TEB TLS teb=%p tls=%p\n",
                     teb, teb->ThreadLocalStoragePointer);
        }
        teb->ThreadLocalStoragePointer = NULL;
    }

    if (!teb->FlsSlots && !(teb->FlsSlots = fls_alloc_data()))
    {
        status = STATUS_NO_MEMORY;
        goto done;
    }

    if (!teb->ThreadLocalStoragePointer &&
        (status = alloc_thread_tls()) != STATUS_SUCCESS)
        goto done;

    if (!teb->SkipThreadAttach)
    {
        wm = get_modref( teb->Peb->ImageBaseAddress );
        thread_attach();
        if (wm && wm->ldr.TlsIndex == -1)
            call_tls_callbacks( wm->ldr.DllBase, DLL_THREAD_ATTACH );
    }

done:
    if (thread_init_log_count < 32)
    {
        DbgPrint("[WINE-LDR] myos thread init teb=%p fls=%p tls=%p status=0x%lx attach_done=%u already=%u\n",
                 teb, teb->FlsSlots, teb->ThreadLocalStoragePointer, status,
                 attach_done, already_initialized);
        thread_init_log_count++;
    }

    RtlLeaveCriticalSection( &loader_section );
    return status;
}
#endif


/******************************************************************
 *		RtlExitUserProcess (NTDLL.@)
 */
void WINAPI RtlExitUserProcess( DWORD status )
{
    DbgPrint( "[NTDLL-EXIT] RtlExitUserProcess(loader) pid=%lu tid=%lu status=0x%lx caller=%p\n",
              HandleToULong( NtCurrentTeb()->ClientId.UniqueProcess ),
              HandleToULong( NtCurrentTeb()->ClientId.UniqueThread ),
              status, __builtin_return_address(0) );
    RtlEnterCriticalSection( &loader_section );
    RtlAcquirePebLock();
    NtTerminateProcess( 0, status );
    LdrShutdownProcess();
    for (;;) NtTerminateProcess( GetCurrentProcess(), status );
}

/******************************************************************
 *		LdrShutdownThread (NTDLL.@)
 *
 */
void WINAPI LdrShutdownThread(void)
{
    PLIST_ENTRY mark, entry;
    LDR_DATA_TABLE_ENTRY *mod;
    WINE_MODREF *wm;
    UINT i;
    void **pointers;

    TRACE("()\n");

    /* don't do any detach calls if process is exiting */
    if (process_detaching) return;

    RtlProcessFlsData( NtCurrentTeb()->FlsSlots, 1 );
    if (NtCurrentTeb()->PreferredLanguages)      /* MyOS (0261) */
    {
        RtlFreeHeap( GetProcessHeap(), 0, NtCurrentTeb()->PreferredLanguages );
        NtCurrentTeb()->PreferredLanguages = NULL;
    }

    RtlEnterCriticalSection( &loader_section );

    if (!NtCurrentTeb()->SkipThreadAttach)
    {
        wm = get_modref( NtCurrentTeb()->Peb->ImageBaseAddress );
        mark = &NtCurrentTeb()->Peb->LdrData->InInitializationOrderModuleList;
        for (entry = mark->Blink; entry != mark; entry = entry->Blink)
        {
            mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY,
                                    InInitializationOrderLinks);
            if ( !(mod->Flags & LDR_PROCESS_ATTACHED) )
                continue;
            if ( mod->Flags & LDR_NO_DLL_CALLS )
                continue;

            MODULE_InitDLL( CONTAINING_RECORD(mod, WINE_MODREF, ldr),
                            DLL_THREAD_DETACH, NULL );
        }

        if (wm->ldr.TlsIndex == -1) call_tls_callbacks( wm->ldr.DllBase, DLL_THREAD_DETACH );
    }

    RtlAcquirePebLock();
    if ((pointers = NtCurrentTeb()->ThreadLocalStoragePointer))
    {
        NtCurrentTeb()->ThreadLocalStoragePointer = NULL;
#ifdef MYOS_WINE
        if (myos_is_teb_inline_thread_tls( pointers ))
        {
            static unsigned int inline_tls_log_count;

            if (inline_tls_log_count < 16)
            {
                DbgPrint("[WINE-LDR] skip free inline TEB TLS teb=%p tls=%p\n",
                         NtCurrentTeb(), pointers);
                inline_tls_log_count++;
            }
        }
        else
#endif
        {
            for (i = 0; i < tls_module_count; i++) RtlFreeHeap( GetProcessHeap(), 0, pointers[i] );
            RtlFreeHeap( GetProcessHeap(), 0, pointers );
        }
    }
    RtlProcessFlsData( NtCurrentTeb()->FlsSlots, 2 );
    NtCurrentTeb()->FlsSlots = NULL;
    RtlFreeHeap( GetProcessHeap(), 0, NtCurrentTeb()->TlsExpansionSlots );
    NtCurrentTeb()->TlsExpansionSlots = NULL;
    RtlReleasePebLock();

    RtlLeaveCriticalSection( &loader_section );
    /* don't call DbgUiGetThreadDebugObject as some apps hook it and terminate if called */
    if (NtCurrentTeb()->DbgSsReserved[1]) NtClose( NtCurrentTeb()->DbgSsReserved[1] );
    RtlFreeThreadActivationContextStack();

#ifdef MYOS_WINE
    myos_loader_release_current_thread_locks();
#endif

    heap_thread_detach();
}


extern BOOLEAN WINAPI LdrUnloadAlternateResourceModule( HMODULE hmod );

/***********************************************************************
 *           free_modref
 *
 */
static void free_modref( WINE_MODREF *wm )
{
    SINGLE_LIST_ENTRY *entry;
    LDR_DEPENDENCY *dep;

    RemoveEntryList(&wm->ldr.InLoadOrderLinks);
    RemoveEntryList(&wm->ldr.InMemoryOrderLinks);
    RemoveEntryList(&wm->ldr.HashLinks);
    RtlEnterCriticalSection( &modtree_section );
    RtlRbRemoveNode( &base_address_index_tree, &wm->ldr.BaseAddressIndexNode );
    if (cached_modref == wm) cached_modref = NULL;
    RtlLeaveCriticalSection( &modtree_section );
    if (wm->ldr.InInitializationOrderLinks.Flink)
        RemoveEntryList(&wm->ldr.InInitializationOrderLinks);

    while ((entry = wm->ldr.DdagNode->Dependencies.Tail))
    {
        dep = CONTAINING_RECORD( entry, LDR_DEPENDENCY, dependency_to_entry );
        assert( dep->dependency_from == wm->ldr.DdagNode );
        remove_module_dependency( dep );
    }

    while ((entry = wm->ldr.DdagNode->IncomingDependencies.Tail))
    {
        dep = CONTAINING_RECORD( entry, LDR_DEPENDENCY, dependency_from_entry );
        assert( dep->dependency_to == wm->ldr.DdagNode );
        remove_module_dependency( dep );
    }

    RemoveEntryList(&wm->ldr.NodeModuleLink);
    if (IsListEmpty(&wm->ldr.DdagNode->Modules))
        RtlFreeHeap( GetProcessHeap(), 0, wm->ldr.DdagNode );

    TRACE(" unloading %s\n", debugstr_w(wm->ldr.FullDllName.Buffer));
    if (!TRACE_ON(module))
        TRACE_(loaddll)("Unloaded module %s : %s\n",
                        debugstr_w(wm->ldr.FullDllName.Buffer),
                        (wm->ldr.Flags & LDR_WINE_INTERNAL) ? "builtin" : "native" );

    loader_debug_notify_unload_dll( wm );
    free_tls_slot( &wm->ldr );
    RtlReleaseActivationContext( wm->ldr.ActivationContext );
    LdrUnloadAlternateResourceModule( wm->ldr.DllBase );        /* MyOS (0261): its language files */
    NtUnmapViewOfSection( NtCurrentProcess(), wm->ldr.DllBase );
    if (cached_modref == wm) cached_modref = NULL;
    RtlFreeUnicodeString( &wm->ldr.FullDllName );
    RtlFreeHeap( GetProcessHeap(), 0, wm );
}

/***********************************************************************
 *           MODULE_FlushModrefs
 *
 * Remove all unused modrefs and call the internal unloading routines
 * for the library type.
 *
 * The loader_section must be locked while calling this function.
 */
static void MODULE_FlushModrefs(void)
{
    PLIST_ENTRY mark, entry, prev;
    LDR_DATA_TABLE_ENTRY *mod;
    WINE_MODREF*wm;

    mark = &NtCurrentTeb()->Peb->LdrData->InInitializationOrderModuleList;
    for (entry = mark->Blink; entry != mark; entry = prev)
    {
        mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY, InInitializationOrderLinks);
        wm = CONTAINING_RECORD(mod, WINE_MODREF, ldr);
        prev = entry->Blink;
        if (!mod->LoadCount) free_modref( wm );
    }

    /* check load order list too for modules that haven't been initialized yet */
    mark = &NtCurrentTeb()->Peb->LdrData->InLoadOrderModuleList;
    for (entry = mark->Blink; entry != mark; entry = prev)
    {
        mod = CONTAINING_RECORD(entry, LDR_DATA_TABLE_ENTRY, InLoadOrderLinks);
        wm = CONTAINING_RECORD(mod, WINE_MODREF, ldr);
        prev = entry->Blink;
        if (!mod->LoadCount) free_modref( wm );
    }
}

/***********************************************************************
 *           MODULE_DecRefCount
 *
 * The loader_section must be locked while calling this function.
 */
static NTSTATUS MODULE_DecRefCount( LDR_DDAG_NODE *node, void *context )
{
    LDR_DATA_TABLE_ENTRY *mod;
    WINE_MODREF *wm;

    mod = CONTAINING_RECORD( node->Modules.Flink, LDR_DATA_TABLE_ENTRY, NodeModuleLink );
    wm = CONTAINING_RECORD( mod, WINE_MODREF, ldr );

    if ( wm->ldr.Flags & LDR_UNLOAD_IN_PROGRESS )
        return STATUS_SUCCESS;

    if ( wm->ldr.LoadCount <= 0 )
        return STATUS_SUCCESS;

    modref_release_count( wm );
    TRACE("(%s) ldr.LoadCount: %d\n", debugstr_w(wm->ldr.BaseDllName.Buffer), wm->ldr.LoadCount );

    if ( wm->ldr.LoadCount == 0 )
    {
        wm->ldr.Flags |= LDR_UNLOAD_IN_PROGRESS;
        walk_node_dependencies( node, context, MODULE_DecRefCount );
        wm->ldr.Flags &= ~LDR_UNLOAD_IN_PROGRESS;
        module_push_unload_trace( wm );
    }
    return STATUS_SUCCESS;
}

/* MyOS: how many of the module's references are those of modules that import it */
static int count_importers( const WINE_MODREF *wm )
{
    const SINGLE_LIST_ENTRY *entry, *mark = wm->ldr.DdagNode->IncomingDependencies.Tail;
    int count = 0;

    if (!(entry = mark)) return 0;
    do
    {
        const LDR_DEPENDENCY *dep = CONTAINING_RECORD( entry, LDR_DEPENDENCY, dependency_from_entry );
        const LDR_DATA_TABLE_ENTRY *mod = CONTAINING_RECORD( dep->dependency_from->Modules.Flink, LDR_DATA_TABLE_ENTRY, NodeModuleLink );
        if (mod->LoadCount) count++;        /* one that goes away has let go already */
        entry = entry->Next;
    } while (entry != mark);
    return count;
}

/* own: somebody frees a library.  When all that is left are the references of those that import it, nothing happens, however
 * often it is freed (probe freelib.c; the Windows App SDK frees a library of its own after GetModuleHandle). */
static NTSTATUS unload_dll( HMODULE hModule, BOOL own )
{
    WINE_MODREF *wm;
    NTSTATUS retv = STATUS_SUCCESS;

    TRACE("(%p)\n", hModule);

    RtlEnterCriticalSection( &loader_section );

    free_lib_count++;
    if ((wm = get_modref( hModule )) != NULL)
    {
        TRACE("(%s) - START\n", debugstr_w(wm->ldr.BaseDllName.Buffer));

        /* Recursively decrement reference counts */
        if (!own || wm->ldr.LoadCount > count_importers( wm )) MODULE_DecRefCount( wm->ldr.DdagNode, NULL );

        /* Call process detach notifications */
        if ( free_lib_count <= 1 )
        {
            process_detach();
            MODULE_FlushModrefs();
        }

        TRACE("END\n");
    }
    else
        retv = STATUS_DLL_NOT_FOUND;

    free_lib_count--;

    RtlLeaveCriticalSection( &loader_section );

    return retv;
}

/******************************************************************
 *		LdrUnloadDll (NTDLL.@)
 *
 *
 */
NTSTATUS WINAPI LdrUnloadDll( HMODULE hModule )
{
    if (process_detaching) return STATUS_SUCCESS;

    {   /* MyOS: MYOS_EXC_TRACE=1 - who unloads a library (first 12): the stack names the cleanup path */
        extern const char *myos_getenv( const char *key );
        extern void myos_log_backtrace_here( void );
        static int unl_trace = -1;
        static unsigned int unl_logged;
        if (unl_trace < 0) { const char *e = myos_dbgenv( "MYOS_EXC_TRACE" ); unl_trace = (e && *e && *e != '0'); }
        if (unl_trace && unl_logged < 12)
        {
            unl_logged++;
            ldr_diag( "[WINE-LDR] LdrUnloadDll %p\n", hModule );
            myos_log_backtrace_here();
        }
    }
    return unload_dll( hModule, TRUE );
}

/***********************************************************************
 *           RtlImageNtHeader   (NTDLL.@)
 */
PIMAGE_NT_HEADERS WINAPI RtlImageNtHeader(HMODULE hModule)
{
    IMAGE_NT_HEADERS *ret;

    __TRY
    {
        IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)hModule;

        ret = NULL;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE)
        {
            ret = (IMAGE_NT_HEADERS *)((char *)dos + dos->e_lfanew);
            if (ret->Signature != IMAGE_NT_SIGNATURE) ret = NULL;
        }
    }
    __EXCEPT_PAGE_FAULT
    {
        return NULL;
    }
    __ENDTRY
    return ret;
}

/***********************************************************************
 *           load_global_options
 */
static void load_global_options(void)
{
    OBJECT_ATTRIBUTES attr;
    UNICODE_STRING bootstrap_mode_str = RTL_CONSTANT_STRING( L"WINEBOOTSTRAPMODE" );
    UNICODE_STRING session_manager_str =
        RTL_CONSTANT_STRING( L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Session Manager" );
    UNICODE_STRING val_str;
    HANDLE hkey;

    val_str.MaximumLength = 0;
    is_prefix_bootstrap =
        RtlQueryEnvironmentVariable_U( NULL, &bootstrap_mode_str, &val_str ) != STATUS_VARIABLE_NOT_FOUND;

#ifndef MYOS_WINE
    InitializeObjectAttributes( &attr, &session_manager_str, OBJ_CASE_INSENSITIVE, 0, NULL );
    if (!NtOpenKey( &hkey, KEY_QUERY_VALUE, &attr ))
    {
        query_dword_option( hkey, L"SafeProcessSearchMode", &path_safe_mode );
        query_dword_option( hkey, L"SafeDllSearchMode", &dll_safe_mode );
        NtClose( hkey );
    }
#endif
}

static BOOL needs_elevation(void)
{
    ACTIVATION_CONTEXT_RUN_LEVEL_INFORMATION run_level;

    if (!RtlQueryInformationActivationContext( 0, NULL, NULL, RunlevelInformationInActivationContext,
                                               &run_level, sizeof(run_level), NULL ))
    {
        TRACE( "image requested run level %#x\n", run_level.RunLevel );
        if (run_level.RunLevel == ACTCTX_RUN_LEVEL_HIGHEST_AVAILABLE
                || run_level.RunLevel == ACTCTX_RUN_LEVEL_REQUIRE_ADMIN)
            return TRUE;
    }
    return FALSE;
}

static void elevate_token(void)
{
    PROCESS_ACCESS_TOKEN token;
    TOKEN_ELEVATION_TYPE type;
    TOKEN_LINKED_TOKEN linked;

    NtQueryInformationToken( GetCurrentThreadEffectiveToken(),
                             TokenElevationType, &type, sizeof(type), NULL );

    if (type == TokenElevationTypeFull) return;

    NtQueryInformationToken( GetCurrentThreadEffectiveToken(),
                             TokenLinkedToken, &linked, sizeof(linked), NULL );
    NtDuplicateToken( linked.LinkedToken, 0, NULL, FALSE, TokenPrimary, &token.Token );

    token.Thread = NULL;
    NtSetInformationProcess( GetCurrentProcess(), ProcessAccessToken, &token, sizeof(token) );
    NtClose( token.Token );
    NtClose( linked.LinkedToken );
}

static void open_known_dll_ntdir(void)
{
    UNICODE_STRING dir = RTL_CONSTANT_STRING( L"\\KnownDlls" );
    OBJECT_ATTRIBUTES attr;

    switch (current_machine)
    {
    case IMAGE_FILE_MACHINE_I386:
        if (NtCurrentTeb()->WowTebOffset) RtlInitUnicodeString( &dir, L"\\KnownDlls32" );
        break;
    case IMAGE_FILE_MACHINE_ARMNT:
        if (NtCurrentTeb()->WowTebOffset) RtlInitUnicodeString( &dir, L"\\KnownDllsArm32" );
        break;
    default:
        break;
    }
    InitializeObjectAttributes( &attr, &dir, OBJ_CASE_INSENSITIVE, 0, NULL );
    NtOpenDirectoryObject( &known_dlls_ntdir, DIRECTORY_ALL_ACCESS, &attr );
}

#ifdef __arm64ec__

static void load_arm64ec_module(void)
{
    ULONG buffer[16];
    KEY_VALUE_PARTIAL_INFORMATION *info = (KEY_VALUE_PARTIAL_INFORMATION *)buffer;
    UNICODE_STRING nameW = RTL_CONSTANT_STRING( L"\\Registry\\Machine\\Software\\Microsoft\\Wow64\\amd64" );
    WCHAR module[64] = L"C:\\windows\\system32\\xtajit64.dll";
    OBJECT_ATTRIBUTES attr;
    WINE_MODREF *wm;
    NTSTATUS status;
    HANDLE key;

    InitializeObjectAttributes( &attr, &nameW, OBJ_CASE_INSENSITIVE, 0, NULL );
    if (!NtOpenKey( &key, KEY_READ | KEY_WOW64_64KEY, &attr ))
    {
        UNICODE_STRING valueW = RTL_CONSTANT_STRING( L"" );
        ULONG dirlen = wcslen( L"C:\\windows\\system32\\" );
        ULONG size = sizeof(buffer);

        if (!NtQueryValueKey( key, &valueW, KeyValuePartialInformation, buffer, size, &size ) && info->Type == REG_SZ)
        {
            size = sizeof(module) - (dirlen + 1) * sizeof(WCHAR);
            memcpy( module + dirlen, info->Data, min( info->DataLength, size ));
        }
        NtClose( key );
    }

    if ((status = load_dll( NULL, module, 0, &wm, FALSE )) ||
        (status = arm64ec_process_init( wm->ldr.DllBase )))
    {
        ERR( "could not load %s, status %lx\n", debugstr_w(module), status );
        NtTerminateProcess( GetCurrentProcess(), status );
    }
}

#endif

#ifdef _WIN64

static void build_wow64_main_module(void)
{
    UNICODE_STRING nt_name;
    WINE_MODREF *wm;
    RTL_USER_PROCESS_PARAMETERS *params = NtCurrentTeb()->Peb->ProcessParameters;
    void *module = NtCurrentTeb()->Peb->ImageBaseAddress;

    RtlDosPathNameToNtPathName_U_WithStatus( params->ImagePathName.Buffer, &nt_name, NULL, NULL );
    wm = alloc_module( module, &nt_name, FALSE );
    assert( wm );
    wm->ldr.LoadCount = -1;
    RtlFreeUnicodeString( &nt_name );
}

static void (WINAPI *pWow64LdrpInitialize)( CONTEXT *ctx );

void (WINAPI *pWow64PrepareForException)( EXCEPTION_RECORD *rec, CONTEXT *context ) = NULL;

static void init_wow64( CONTEXT *context )
{
    if (!imports_fixup_done)
    {
        HMODULE wow64;
        WINE_MODREF *wm;
        NTSTATUS status;
        static const WCHAR wow64_path[] = L"C:\\windows\\system32\\wow64.dll";

#if defined(MYOS_WINE) && defined(MYOS_HAS_WOW64)
        /* MyOS: 32-bit TEB / PEB / stack / CPU area and the 32-bit ntdll (myos_wow64.c) */
        { extern void myos_locale_init_wow64(void); myos_locale_init_wow64(); }   /* code pages of the 64-bit PEB */
#if defined(__x86_64__)
        /* the kernel's start context holds the EXE entry point in Rip (MyOS enters it directly) */
        myos_wow64_thread_setup( context->Rip, (ULONG_PTR)NtCurrentTeb()->Peb, 0 );
#else
        /* ARM64: the start context is RtlUserThreadStart( entry, arg ), the entry point is in x0 */
        myos_wow64_thread_setup( context->X0, (ULONG_PTR)NtCurrentTeb()->Peb, 0 );
#endif
#endif
        build_wow64_main_module();
        build_ntdll_module();

        if ((status = load_dll( NULL, wow64_path, 0, &wm, FALSE )))
        {
            ERR( "could not load %s, status %lx\n", debugstr_w(wow64_path), status );
            NtTerminateProcess( GetCurrentProcess(), status );
        }
        wow64 = wm->ldr.DllBase;
#define GET_PTR(name) \
        if (!(p ## name = RtlFindExportedRoutineByName( wow64, #name ))) ERR( "failed to load %s\n", #name )

        GET_PTR( Wow64LdrpInitialize );
        GET_PTR( Wow64PrepareForException );
#undef GET_PTR
        imports_fixup_done = TRUE;
    }

    RtlLeaveCriticalSection( &loader_section );
    pWow64LdrpInitialize( context );
}

#ifdef MYOS_WINE
/* MyOS: a later thread of a 32-bit process enters 32-bit code (its threads
 * start in myos_thread_start_trampoline, not in LdrInitializeThunk); the
 * caller has run myos_wow64_thread_setup. Does not return. */
void myos_loader_wow64_thread_enter(void)
{
    if (!pWow64LdrpInitialize) NtTerminateThread( GetCurrentThread(), STATUS_DLL_INIT_FAILED );
    pWow64LdrpInitialize( NULL );
}
#endif


#else

void *Wow64Transition = NULL;

static void map_wow64cpu(void)
{
    SIZE_T size = 0;
    OBJECT_ATTRIBUTES attr;
    UNICODE_STRING string = RTL_CONSTANT_STRING( L"\\??\\C:\\windows\\sysnative\\wow64cpu.dll" );
    HANDLE file, section;
    IO_STATUS_BLOCK io;
    NTSTATUS status;

    InitializeObjectAttributes( &attr, &string, 0, NULL, NULL );
    if ((status = NtOpenFile( &file, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ,
                              FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE )))
    {
        WARN("failed to open wow64cpu, status %#lx\n", status);
        return;
    }
    if (!NtCreateSection( &section, STANDARD_RIGHTS_REQUIRED | SECTION_QUERY |
                          SECTION_MAP_READ | SECTION_MAP_EXECUTE,
                          NULL, NULL, PAGE_EXECUTE_READ, SEC_COMMIT, file ))
    {
        NtMapViewOfSection( section, NtCurrentProcess(), &Wow64Transition, 0,
                            0, NULL, &size, ViewShare, 0, PAGE_EXECUTE_READ );
        NtClose( section );
    }
    NtClose( file );
}

static void init_wow64( CONTEXT *context )
{
    PEB *peb = NtCurrentTeb()->Peb;
    PEB64 *peb64 = UlongToPtr( NtCurrentTeb64()->Peb );

    if (Wow64Transition) return;  /* already initialized */

    peb64->OSMajorVersion   = peb->OSMajorVersion;
    peb64->OSMinorVersion   = peb->OSMinorVersion;
    peb64->OSBuildNumber    = peb->OSBuildNumber;
    peb64->OSPlatformId     = peb->OSPlatformId;

#define SET_INIT_BLOCK(func) LdrSystemDllInitBlock.p ## func = PtrToUlong( &func )
    SET_INIT_BLOCK( KiUserApcDispatcher );
    SET_INIT_BLOCK( KiUserExceptionDispatcher );
    SET_INIT_BLOCK( LdrInitializeThunk );
    SET_INIT_BLOCK( LdrSystemDllInitBlock );
    SET_INIT_BLOCK( RtlUserThreadStart );
    SET_INIT_BLOCK( KiUserCallbackDispatcher );
    /* SET_INIT_BLOCK( RtlpQueryProcessDebugInformationRemote ); */
    /* SET_INIT_BLOCK( RtlpFreezeTimeBias ); */
    /* LdrSystemDllInitBlock.ntdll_handle */
#undef SET_INIT_BLOCK

    map_wow64cpu();
}
#endif


/* release some address space once dlls are loaded*/
static void release_address_space(void)
{
#ifndef _WIN64
    void *addr = (void *)1;
    SIZE_T size = 0;

    NtFreeVirtualMemory( GetCurrentProcess(), &addr, &size, MEM_RELEASE );
#endif
}

/******************************************************************
 *		loader_init
 *
 * Attach to all the loaded dlls.
 * If this is the first time, perform the full process initialization.
 */

/* MyOS: Wine's unix loader maps apisetschema.dll and points PEB->ApiSetMap at
 * its .apiset section (load_apiset in unix/loader.c).  Without it every
 * api-ms-win-* / api-ms-win-crt-* import (UCRT programs such as Firefox)
 * fails with STATUS_DLL_NOT_FOUND.  Read the file from the system directory
 * into the process heap; the map is used in raw-file layout. */
static void myos_load_apiset( PEB *peb )
{
    /* writable copy: ntdll_myos' path translation temporarily NUL-terminates
     * the caller's buffer in place (a const string would fault) */
#if defined(__arm64ec__)
    WCHAR pathW[] = L"\\??\\C:\\ARM64\\X64\\WINDOWS\\SYSTEM32\\apisetschema.dll";
#elif defined(__aarch64__)
    WCHAR pathW[] = L"\\??\\C:\\ARM64\\WINDOWS\\SYSTEM32\\apisetschema.dll";
#else
    WCHAR pathW[] = L"\\??\\C:\\WINDOWS\\SYSTEM32\\apisetschema.dll";
#endif
    UNICODE_STRING str;
    OBJECT_ATTRIBUTES attr;
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION fsi;
    HANDLE h;
    NTSTATUS status;
    ULONG size, done = 0;
    char *buf;
    const IMAGE_NT_HEADERS *nt;
    const IMAGE_SECTION_HEADER *sec;
    unsigned int i;

    RtlInitUnicodeString( &str, pathW );
    InitializeObjectAttributes( &attr, &str, OBJ_CASE_INSENSITIVE, 0, NULL );
    status = NtCreateFile( &h, GENERIC_READ | SYNCHRONIZE, &attr, &io, NULL, 0, FILE_SHARE_READ,
                           FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0 );
    if (status)
    {
        ldr_diag( "[WINE-LDR] apisetschema.dll open failed %x\n", (unsigned)status );
        return;
    }
    status = NtQueryInformationFile( h, &io, &fsi, sizeof(fsi), FileStandardInformation );
    if (status || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > 0x1000000)
    {
        NtClose( h );
        return;
    }
    size = fsi.EndOfFile.LowPart;
    if (!(buf = RtlAllocateHeap( peb->ProcessHeap, 0, size )))
    {
        NtClose( h );
        return;
    }
    while (done < size)
    {
        LARGE_INTEGER off;
        off.QuadPart = done;
        status = NtReadFile( h, 0, NULL, NULL, &io, buf + done, size - done, &off, NULL );
        if (status || !io.Information) break;
        done += (ULONG)io.Information;
    }
    NtClose( h );
    if (done != size)
    {
        ldr_diag( "[WINE-LDR] apisetschema.dll read failed %x (%u/%u)\n", (unsigned)status, done, size );
        return;
    }
    nt = (const IMAGE_NT_HEADERS *)(buf + ((const IMAGE_DOS_HEADER *)buf)->e_lfanew);
    sec = IMAGE_FIRST_SECTION( nt );
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
    {
        if (memcmp( (const char *)sec->Name, ".apiset", 8 )) continue;
        if (sec->PointerToRawData < size && size - sec->PointerToRawData >= sec->Misc.VirtualSize)
        {
            const API_SET_NAMESPACE *map = (const API_SET_NAMESPACE *)(buf + sec->PointerToRawData);
            if (map->Version == 6 && map->Size <= sec->Misc.VirtualSize)
            {
                peb->ApiSetMap = (API_SET_NAMESPACE *)map;
                ldr_diag( "[WINE-LDR] apiset map loaded (%u entries)\n", (unsigned)map->Count );
                return;
            }
        }
        break;
    }
    ldr_diag( "[WINE-LDR] apisetschema.dll has no usable .apiset section\n" );
}

/* MyOS application compatibility list: C:\MYOS\APPCOMPAT.CFG, one program per line,
 *     chrome.exe|--type=|--no-sandbox --disable-gpu --disable-software-rasterizer
 * = program file name | not when the command line contains this text | arguments put in
 * front of the program's own.  It is applied here, in the starting process itself, so it
 * holds for every way a program gets started (shortcut, shell, another program).  Chrome
 * needs it: its sandbox and its Direct3D paths do not run on MyOS yet, and without the
 * switches a browser window stays white or the process stops at once.  A line may start
 * with "gpu:" or "nogpu:" (only with / without the Intel GPU driver) or with "nvidia:", "amd:",
 * "intel:" (only on a machine with a display adapter of that vendor); the first line that
 * applies to the program wins. */

/* is one of the machine's display adapters (PCI class 03) of this vendor? */
static int myos_display_vendor_is( unsigned int vendor )
{
    extern int myos_device_enum( unsigned int index, void *info );
    struct { unsigned int bus, vendor, device, subsys, class_code, location, irq, flags; char driver[24]; } d;
    unsigned int i;

    for (i = 0; i < 512; i++)
    {
        if (myos_device_enum( i, &d ) != 0) break;
        if (d.bus == 1 /* PCI */ && (d.class_code >> 16) == 0x03 && d.vendor == vendor) return 1;
    }
    return 0;
}

static void myos_appcompat_cmdline(void)
{
    extern int myos_read_file( const char *path, unsigned char *buf, unsigned int max );
    extern int myos_print( const char *s );
    extern int myos_iris_selected(void);
    RTL_USER_PROCESS_PARAMETERS *params = NtCurrentTeb()->Peb->ProcessParameters;
    static unsigned char cfg[16384];
    const WCHAR *img, *base, *cmd;
    unsigned int img_len, cmd_len, cap, i;
    int n;
    char *line, *end;

    if (!params || !params->ImagePathName.Buffer || !params->CommandLine.Buffer) return;
    n = myos_read_file( "C:\\MYOS\\APPCOMPAT.CFG", cfg, sizeof(cfg) - 1 );
    if (n <= 0) return;
    if (n == sizeof(cfg) - 1) myos_print( "[APPCOMPAT] the list is too long, its end is not read\n" );
    cfg[n] = 0;

    img = params->ImagePathName.Buffer;
    img_len = params->ImagePathName.Length / sizeof(WCHAR);
    base = img;
    for (i = 0; i < img_len; i++) if (img[i] == '\\' || img[i] == '/') base = img + i + 1;
    img_len -= (unsigned int)(base - img);
    cmd = params->CommandLine.Buffer;
    cmd_len = params->CommandLine.Length / sizeof(WCHAR);
    cap = params->CommandLine.MaximumLength / sizeof(WCHAR);

    for (line = (char *)cfg; *line; line = end)
    {
        char *name = line, *skip, *args, *q;
        unsigned int name_len, skip_len, args_len, pos, k, m;

        for (end = line; *end && *end != '\n'; end++) ;
        if (*end) *end++ = 0;
        for (q = line; *q; q++) if (*q == '\r') *q = 0;
        if (*name == '#' || !*name) continue;
        /* "gpu:" / "nogpu:" in front of the program name: the line only counts with / without the
         * Intel GPU driver (Mesa iris for this process - MYOS_GL=soft counts as without).  The first
         * line that applies wins, so a "gpu:" line goes in front of the general one. */
        if (!strncmp( name, "gpu:", 4 ))
        {
            if (!myos_iris_selected()) continue;
            name += 4;
        }
        else if (!strncmp( name, "nogpu:", 6 ))
        {
            if (myos_iris_selected()) continue;
            name += 6;
        }
        /* "nvidia:" / "amd:" / "intel:" in front: the line only counts on a machine whose display
         * adapter is that vendor's */
        else if (!strncmp( name, "nvidia:", 7 ))
        {
            if (!myos_display_vendor_is( 0x10de )) continue;
            name += 7;
        }
        else if (!strncmp( name, "amd:", 4 ))
        {
            if (!myos_display_vendor_is( 0x1002 )) continue;
            name += 4;
        }
        else if (!strncmp( name, "intel:", 6 ))
        {
            if (!myos_display_vendor_is( 0x8086 )) continue;
            name += 6;
        }
        if (!(skip = strchr( name, '|' ))) continue;
        *skip++ = 0;
        if (!(args = strchr( skip, '|' ))) continue;
        *args++ = 0;
        name_len = strlen( name ); skip_len = strlen( skip ); args_len = strlen( args );
        if (!name_len || !args_len || name_len != img_len) continue;
        for (k = 0; k < name_len; k++)
        {
            WCHAR a = base[k]; char b = name[k];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != (WCHAR)(unsigned char)b) break;
        }
        if (k < name_len) continue;

        /* not for the helper processes of the program, and not twice */
        for (m = 0; m < 2; m++)
        {
            const char *needle = m ? args : skip;
            unsigned int nl = m ? args_len : skip_len;
            if (!nl) continue;
            for (pos = 0; pos + nl <= cmd_len; pos++)
            {
                for (k = 0; k < nl && cmd[pos + k] == (WCHAR)(unsigned char)needle[k]; k++) ;
                if (k == nl) return;
            }
        }
        if (cmd_len + args_len + 2 >= cap)
        {
            /* the block holds the command line exactly: give it a buffer of its own */
            WCHAR *nb = RtlAllocateHeap( GetProcessHeap(), 0, (cmd_len + args_len + 4) * sizeof(WCHAR) );
            if (!nb) return;
            memcpy( nb, cmd, cmd_len * sizeof(WCHAR) );
            nb[cmd_len] = 0;
            params->CommandLine.Buffer = nb;
            params->CommandLine.MaximumLength = (USHORT)((cmd_len + args_len + 4) * sizeof(WCHAR));
            cmd = nb;
        }

        /* behind argv[0] (quoted or not): Chrome takes everything behind
         * "--single-argument" as one argument, so the end is no place for switches */
        pos = 0;
        if (cmd_len && cmd[0] == '"')
        {
            for (pos = 1; pos < cmd_len && cmd[pos] != '"'; pos++) ;
            if (pos < cmd_len) pos++;
        }
        else while (pos < cmd_len && cmd[pos] != ' ' && cmd[pos] != '\t') pos++;
        {
            WCHAR *w = params->CommandLine.Buffer;
            memmove( w + pos + 1 + args_len, w + pos, (cmd_len - pos + 1) * sizeof(WCHAR) );
            w[pos] = ' ';
            for (k = 0; k < args_len; k++) w[pos + 1 + k] = (WCHAR)(unsigned char)args[k];
            params->CommandLine.Length = (USHORT)((cmd_len + 1 + args_len) * sizeof(WCHAR));
            w[cmd_len + 1 + args_len] = 0;
        }
        myos_print( "[APPCOMPAT] " ); myos_print( name ); myos_print( ": " ); myos_print( args ); myos_print( "\n" );
        return;
    }
}


void loader_init( CONTEXT *context, void **entry )
{
    NTSTATUS status;
    ULONG_PTR cookie, port = 0;
    WINE_MODREF *wm;

    if (process_detaching) NtTerminateThread( GetCurrentThread(), 0 );

    if (NtCurrentTeb()->SkipLoaderInit) return;

    {   /* MyOS: a thread starts with the user's locale (the kernel writes en-US into every TEB) */
        extern ULONG ntdll_myos_configured_lcid(void);
        NtCurrentTeb()->CurrentLocale = ntdll_myos_configured_lcid();
    }

    loader_startup_logf( "Ldr loader_init enter teb=%p peb=%p context=%p entry_ptr=%p",
                         NtCurrentTeb(), NtCurrentTeb()->Peb, context, entry );
    DbgPrint("[WINE-LDR] loader_init enter teb=%p peb=%p ldr=%p apiset=%p heap=%p\n",
             NtCurrentTeb(), NtCurrentTeb()->Peb,
             NtCurrentTeb()->Peb ? NtCurrentTeb()->Peb->LdrData : 0,
             NtCurrentTeb()->Peb ? NtCurrentTeb()->Peb->ApiSetMap : 0,
             NtCurrentTeb()->Peb ? NtCurrentTeb()->Peb->ProcessHeap : 0);

    RtlEnterCriticalSection( &loader_section );
    loader_startup_logf( "loader_section entered imports_fixup_done=%u attach_done=%u",
                         imports_fixup_done, attach_done );

    if (!imports_fixup_done)
    {
        ANSI_STRING ctrl_routine = RTL_CONSTANT_STRING( "CtrlRoutine" );
        WINE_MODREF *kernel32;
        PEB *peb = NtCurrentTeb()->Peb;
        unsigned int i;

        peb->LdrData            = &ldr;
        peb->FastPebLock        = &peb_lock;
        peb->ApiSetMap          = NULL;
        peb->TlsBitmap          = &tls_bitmap;
        peb->TlsExpansionBitmap = &tls_expansion_bitmap;
        peb->LoaderLock         = &loader_section;
        peb->ProcessHeap        = RtlCreateHeap( HEAP_GROWABLE, NULL, 0, 0, NULL, NULL );
        myos_load_apiset( peb );

        loader_startup_logf( "peb initialized heap=%p params=%p dllpath=%p",
                             peb->ProcessHeap, peb->ProcessParameters,
                             peb->ProcessParameters ? peb->ProcessParameters->DllPath.Buffer : NULL );
        DbgPrint("[WINE-LDR] loader_init post-peb peb=%p ldr=%p apiset=%p heap=%p\n",
                 peb, peb->LdrData, peb->ApiSetMap, peb->ProcessHeap);

        RtlInitializeBitMap( &tls_bitmap, peb->TlsBitmapBits, sizeof(peb->TlsBitmapBits) * 8 );
        RtlInitializeBitMap( &tls_expansion_bitmap, peb->TlsExpansionBitmapBits,
                             sizeof(peb->TlsExpansionBitmapBits) * 8 );
        /* TLS index 0 is always reserved, and wow64 reserves extra TLS entries */
        RtlSetBits( peb->TlsBitmap, 0, NtCurrentTeb()->WowTebOffset ? WOW64_TLS_MAX_NUMBER : 1 );
        RtlSetBits( peb->TlsBitmap, NTDLL_TLS_ERRNO, 1 );
        DbgPrint("[WINE-LDR] loader_init tls bitmaps ready tls_module_count=%u\n", tls_module_count);

        DbgPrint("[WINE-LDR] loader_init tls_dirs alloc begin\n");
        if (!(tls_dirs = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, tls_module_count * sizeof(*tls_dirs) )))
            NtTerminateProcess( GetCurrentProcess(), STATUS_NO_MEMORY );
        DbgPrint("[WINE-LDR] loader_init tls_dirs alloc done ptr=%p\n", tls_dirs);

        for (i = 0; i < HASH_MAP_SIZE; i++)
            InitializeListHead( &hash_table[i] );

        { extern void myos_casemap_init(void); myos_casemap_init(); }
        loader_startup_logf( "init_user_process_params begin" );
        DbgPrint("[WINE-LDR] init_user_process_params begin\n");
        init_user_process_params();
        loader_startup_logf( "init_user_process_params done" );
        myos_appcompat_cmdline();
        {   /* MyOS: PEB->NumberOfProcessors like the system information (ntdll_myos_cpu_count: the
             * CPUs online, or MYOS_WINE_CPUS); init_wow64 copies it into the PEB32 */
            extern ULONG ntdll_myos_cpu_count(void);
            extern ULONG_PTR ntdll_myos_cpu_mask(void);
            NtCurrentTeb()->Peb->NumberOfProcessors = ntdll_myos_cpu_count();
            NtCurrentTeb()->Peb->ActiveProcessAffinityMask = ntdll_myos_cpu_mask();
            {   /* the session: 1 = the user at the machine, 0 = services */
                struct { ULONG SessionId; } si = { 0 };
                if (!NtQueryInformationProcess( GetCurrentProcess(), ProcessSessionInformation, &si, sizeof(si), NULL ))
                    NtCurrentTeb()->Peb->SessionId = si.SessionId;
            }
        }
        DbgPrint("[WINE-LDR] init_user_process_params done\n");
        loader_startup_logf( "load_global_options begin" );
        DbgPrint("[WINE-LDR] load_global_options begin\n");
        load_global_options();
        loader_startup_logf( "load_global_options done" );
        DbgPrint("[WINE-LDR] load_global_options done\n");
        loader_startup_logf( "version_init begin" );
        DbgPrint("[WINE-LDR] version_init begin\n");
        version_init();
        loader_startup_logf( "version_init done" );
        DbgPrint("[WINE-LDR] version_init done\n");
        loader_startup_logf( "open_known_dll_ntdir begin" );
        DbgPrint("[WINE-LDR] open_known_dll_ntdir begin\n");
        open_known_dll_ntdir();
        loader_startup_logf( "open_known_dll_ntdir done" );
        DbgPrint("[WINE-LDR] open_known_dll_ntdir done\n");

        init_package_path();
        default_load_path = peb->ProcessParameters->DllPath.Buffer;
#ifdef MYOS_WINE
        /* a folder alone is not the kernel's list but what the creator named with SetDllDirectory: it counts in the child, too (build/apptest/apps/dlldirkid.c) */
        if (default_load_path && default_load_path[0] && !wcschr( default_load_path, ';' ))
        {
            LdrSetDllDirectory( &peb->ProcessParameters->DllPath );
            get_dll_load_path( peb->ProcessParameters->ImagePathName.Buffer, dll_directory.Buffer, dll_safe_mode, &default_load_path );
        }
        else
#endif
        if (!default_load_path || !default_load_path[0] || package_path_len)
            get_dll_load_path( peb->ProcessParameters->ImagePathName.Buffer, NULL, dll_safe_mode, &default_load_path );
        else
        {
            /* MyOS: the kernel writes DllPath (program folder; system; current folder) and Wine then
             * never looked at PATH - Windows' search order ends with the PATH folders.  A program built
             * with GCC finds libstdc++-6.dll / libgcc_s_seh-1.dll in the toolchain's bin folder only
             * through PATH (0xC0000135 for hello.exe otherwise, 2026-11-22). */
            UNICODE_STRING name = RTL_CONSTANT_STRING( L"PATH" ), value;
            SIZE_T dl = wcslen( default_load_path );
            WCHAR *both;
            value.Length = value.MaximumLength = 0;
            value.Buffer = NULL;
            if (RtlQueryEnvironmentVariable_U( NULL, &name, &value ) == STATUS_BUFFER_TOO_SMALL && value.Length &&
                (both = RtlAllocateHeap( GetProcessHeap(), 0, (dl + 2) * sizeof(WCHAR) + value.Length + sizeof(WCHAR) )))
            {
                memcpy( both, default_load_path, dl * sizeof(WCHAR) );
                both[dl] = ';';
                value.Buffer = both + dl + 1;
                value.MaximumLength = value.Length + sizeof(WCHAR);
                if (!RtlQueryEnvironmentVariable_U( NULL, &name, &value ))
                {
                    /* MyOS-native folders on PATH (C:\, C:\TESTS, C:\MYOS\...) hold MyOS DLLs with
                     * Windows names (C:\TESTS\VERSION.DLL ...): never part of a Wine process's search */
                    WCHAR *src = value.Buffer, *dst = value.Buffer;
                    WCHAR *end = value.Buffer + value.Length / sizeof(WCHAR);
                    while (src < end)
                    {
                        WCHAR *e = src;
                        while (e < end && *e != ';') e++;
                        if (e > src && !myos_native_path_dir( src, e - src ))
                        {
                            if (dst != value.Buffer) *dst++ = ';';
                            memmove( dst, src, (e - src) * sizeof(WCHAR) );
                            dst += e - src;
                        }
                        src = e < end ? e + 1 : e;
                    }
                    *dst = 0;
                    if (dst == value.Buffer) both[dl] = 0;      /* nothing left: no ';' either */
                    default_load_path = both;
                }
                else RtlFreeHeap( GetProcessHeap(), 0, both );
            }
        }
        loader_startup_logf( "default_load_path=%p", default_load_path );
        DbgPrint("[WINE-LDR] default_load_path ready path=%p\n", default_load_path);

        if (NtCurrentTeb()->WowTebOffset) init_wow64( context );

        DbgPrint("[WINE-LDR] build_main_module begin\n");
        wm = build_main_module();
        DbgPrint("[WINE-LDR] build_main_module done wm=%p\n", wm);
        DbgPrint("[WINE-LDR] build_ntdll_module begin\n");
        build_ntdll_module();
        DbgPrint("[WINE-LDR] build_ntdll_module done node=%p\n", node_ntdll);
        loader_startup_logf( "main/ntdll modules built wm=%p node_ntdll=%p", wm, node_ntdll );
#ifdef __arm64ec__
        load_arm64ec_module();
        update_load_config( wm->ldr.DllBase );
#endif

        loader_startup_logf( "kernel32 load begin" );
        DbgPrint("[WINE-LDR] kernel32 load begin\n");
        if ((status = load_dll( NULL, L"kernel32.dll", 0, &kernel32, FALSE )) != STATUS_SUCCESS)
        {
            MESSAGE( "wine: could not load kernel32.dll, status %lx\n", status );
            NtTerminateProcess( GetCurrentProcess(), status );
        }
        loader_startup_logf( "kernel32 load done base=%p", kernel32 ? kernel32->ldr.DllBase : NULL );
        DbgPrint("[WINE-LDR] kernel32 load done base=%p\n", kernel32 ? kernel32->ldr.DllBase : NULL);
        node_kernel32 = kernel32->ldr.DdagNode;
        pBaseThreadInitThunk = RtlFindExportedRoutineByName( kernel32->ldr.DllBase, "BaseThreadInitThunk" );
        LdrGetProcedureAddress( kernel32->ldr.DllBase, &ctrl_routine, 0, (void **)&pCtrlRoutine );
        loader_startup_logf( "kernel32 exports thunk=%p ctrl=%p", pBaseThreadInitThunk, pCtrlRoutine );
        DbgPrint("[WINE-LDR] kernel32 exports ready thunk=%p ctrl=%p\n", pBaseThreadInitThunk, pCtrlRoutine);

        DbgPrint("[WINE-LDR] actctx_init begin\n");
        actctx_init();
        DbgPrint("[WINE-LDR] actctx_init done\n");
        DbgPrint("[WINE-LDR] locale_init begin\n");
        locale_init();
        DbgPrint("[WINE-LDR] locale_init done\n");
        DbgPrint("[WINE-LDR] needs_elevation begin\n");
        if (needs_elevation())
            elevate_token();
        DbgPrint("[WINE-LDR] needs_elevation done\n");
        DbgPrint("[WINE-LDR] WINESYSTEMDLLPATH begin\n");
        get_env_var( L"WINESYSTEMDLLPATH", 0, &system_dll_path );
        loader_startup_logf( "actctx/locale/env done system_dll_path=%p", system_dll_path.Buffer );
        DbgPrint("[WINE-LDR] WINESYSTEMDLLPATH done path=%p\n", system_dll_path.Buffer);
        DbgPrint("[WINE-LDR] main fixup_imports begin flags=0x%lx\n", wm->ldr.Flags);
        if (wm->ldr.Flags & LDR_COR_ILONLY)
            status = fixup_imports_ilonly( wm, NULL, entry );
        else
            status = fixup_imports( wm, NULL );
        DbgPrint("[WINE-LDR] main fixup_imports done status=0x%lx flags=0x%lx\n", status, wm->ldr.Flags);

        if (status)
        {
            ERR( "Importing dlls for %s failed, status %lx\n",
                 debugstr_w(NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer), status );
            NtTerminateProcess( GetCurrentProcess(), status );
        }
        imports_fixup_done = TRUE;
        loader_startup_logf( "main imports fixed" );
        DbgPrint("[WINE-LDR] imports_fixup_done set\n");
    }
    else
    {
#ifdef _WIN64
        if (NtCurrentTeb()->WowTebOffset) init_wow64( context );
#endif
#ifdef __arm64ec__
        arm64ec_thread_init();
#endif

        if (NtCurrentTeb()->SkipThreadAttach)
        {
            RtlLeaveCriticalSection( &loader_section );
            return;
        }

        wm = get_modref( NtCurrentTeb()->Peb->ImageBaseAddress );
    }

    DbgPrint("[WINE-LDR] fls_alloc_data begin\n");
    NtCurrentTeb()->FlsSlots = fls_alloc_data();
    DbgPrint("[WINE-LDR] fls_alloc_data done slots=%p\n", NtCurrentTeb()->FlsSlots);
    loader_startup_logf( "fls allocated slots=%p", NtCurrentTeb()->FlsSlots );

    if (!attach_done)  /* first time around */
    {
        attach_done = 1;
        loader_startup_logf( "first attach begin" );
        DbgPrint("[WINE-LDR] first attach begin\n");
        DbgPrint("[WINE-LDR] alloc_thread_tls begin\n");
        if ((status = alloc_thread_tls()) != STATUS_SUCCESS)
        {
            ERR( "TLS init  failed when loading %s, status %lx\n",
                 debugstr_w(NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer), status );
            NtTerminateProcess( GetCurrentProcess(), status );
        }
        loader_startup_logf( "thread tls allocated" );
        DbgPrint("[WINE-LDR] alloc_thread_tls done\n");
        wm->ldr.Flags |= LDR_PROCESS_ATTACHED;  /* don't try to attach again */
        DbgPrint("[WINE-LDR] main module marked process attached flags=0x%lx\n", wm->ldr.Flags);
        if (wm->ldr.ActivationContext)
        {
            DbgPrint("[WINE-LDR] activate main context begin\n");
            RtlActivateActivationContext( 0, wm->ldr.ActivationContext, &cookie );
            DbgPrint("[WINE-LDR] activate main context done\n");
        }

        loader_startup_logf( "system process_attach begin" );
        DbgPrint("[WINE-LDR] system process_attach begin ntdll=%p kernel32=%p\n", node_ntdll, node_kernel32);
        {
            ULONGLONG system_attach_us = loader_now_us();
            DbgPrint("[WINE-LDR] system ntdll attach begin\n");
            status = process_attach( node_ntdll, context );
            DbgPrint("[WINE-LDR] system ntdll attach done status=0x%lx took=%llu.%03llu\n",
                     status,
                     (loader_now_us() - system_attach_us) / 1000000ULL,
                     ((loader_now_us() - system_attach_us) / 1000ULL) % 1000ULL);
            if (!status)
            {
                system_attach_us = loader_now_us();
                DbgPrint("[WINE-LDR] system kernel32 attach begin\n");
                status = process_attach( node_kernel32, context );
                DbgPrint("[WINE-LDR] system kernel32 attach done status=0x%lx took=%llu.%03llu\n",
                         status,
                         (loader_now_us() - system_attach_us) / 1000000ULL,
                         ((loader_now_us() - system_attach_us) / 1000ULL) % 1000ULL);
            }
        }
        if (status)
        {
            ERR( "Initializing system dll for %s failed, status %lx\n",
                 debugstr_w(NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer), status );
            NtTerminateProcess( GetCurrentProcess(), status );
        }
        loader_startup_logf( "system process_attach done" );
        DbgPrint("[WINE-LDR] system process_attach done status=0x%lx\n", status);

        loader_startup_logf( "main dependency attach begin" );
        DbgPrint("[WINE-LDR] main dependency attach begin node=%p\n", wm->ldr.DdagNode);
        if ((status = walk_node_dependencies( wm->ldr.DdagNode, context, process_attach )))
        {
            if (last_failed_modref)
            {
                /* MyOS: name the DLL in the kernel log (debugstr_w prints no text in this build) */
                char line[200], name[100];
                const WCHAR *w = last_failed_modref->ldr.BaseDllName.Buffer;
                int i = 0;
                for (; w && w[i] && i < (int)sizeof(name) - 1; i++) name[i] = w[i] < 128 ? (char)w[i] : '?';
                name[i] = 0;
                _snprintf( line, sizeof(line) - 1, "[WINE-LDR] %s failed to initialize (its DllMain returned FALSE): the process ends with 0x%lx\n",
                           name, (unsigned long)status );
                line[sizeof(line) - 1] = 0;
                myos_print( line );
                ERR( "%s failed to initialize, aborting\n",
                     debugstr_w(last_failed_modref->ldr.BaseDllName.Buffer) + 1 );
            }
            ERR( "Initializing dlls for %s failed, status %lx\n",
                 debugstr_w(NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer), status );
            NtTerminateProcess( GetCurrentProcess(), status );
        }
        loader_startup_logf( "main dependency attach done" );
        DbgPrint("[WINE-LDR] main dependency attach done\n");
        release_address_space();
        loader_startup_logf( "address space released" );
        DbgPrint("[WINE-LDR] address space released\n");
        if (wm->ldr.TlsIndex == -1) call_tls_callbacks( wm->ldr.DllBase, DLL_PROCESS_ATTACH );
        DbgPrint("[WINE-LDR] main tls callbacks done tls_index=%lu\n", wm->ldr.TlsIndex);
        if (wm->ldr.ActivationContext) RtlDeactivateActivationContext( 0, cookie );
        loader_startup_logf( "main tls callbacks/activation done" );
        DbgPrint("[WINE-LDR] main activation/tls done\n");
        {   /* MyOS: the DLLs are attached - threads other processes create here enter through
             * ntdll's stub from now on (TLS array, DLL_THREAD_ATTACH), like LdrInitializeThunk */
            extern void myos_register_remote_thread_entry(void);   /* ntdll_myos_thread.c */
            myos_register_remote_thread_entry();
        }

        NtQueryInformationProcess( GetCurrentProcess(), ProcessDebugPort, &port, sizeof(port), NULL );
        if (port) process_breakpoint();
    }
    else
    {
        if ((status = alloc_thread_tls()) != STATUS_SUCCESS)
            NtTerminateThread( GetCurrentThread(), status );
        thread_attach();
        if (wm->ldr.TlsIndex == -1) call_tls_callbacks( wm->ldr.DllBase, DLL_THREAD_ATTACH );
    }

    loader_startup_logf( "loader_init done leave critical section" );
    DbgPrint("[WINE-LDR] loader_init done, leaving critical section\n");
    RtlLeaveCriticalSection( &loader_section );
}


/***********************************************************************
 *           RtlImageDirectoryEntryToData   (NTDLL.@)
 */
PVOID WINAPI RtlImageDirectoryEntryToData( HMODULE module, BOOL image, WORD dir, ULONG *size )
{
    const IMAGE_NT_HEADERS *nt;
    DWORD addr;

    if ((ULONG_PTR)module & 1) image = FALSE;  /* mapped as data file */
    module = (HMODULE)((ULONG_PTR)module & ~3);
    if (!(nt = RtlImageNtHeader( module ))) return NULL;
    if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        const IMAGE_NT_HEADERS64 *nt64 = (const IMAGE_NT_HEADERS64 *)nt;

        if (dir >= nt64->OptionalHeader.NumberOfRvaAndSizes) return NULL;
        if (!(addr = nt64->OptionalHeader.DataDirectory[dir].VirtualAddress)) return NULL;
        *size = nt64->OptionalHeader.DataDirectory[dir].Size;
        if (image || addr < nt64->OptionalHeader.SizeOfHeaders) return (char *)module + addr;
    }
    else if (nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        const IMAGE_NT_HEADERS32 *nt32 = (const IMAGE_NT_HEADERS32 *)nt;

        if (dir >= nt32->OptionalHeader.NumberOfRvaAndSizes) return NULL;
        if (!(addr = nt32->OptionalHeader.DataDirectory[dir].VirtualAddress)) return NULL;
        *size = nt32->OptionalHeader.DataDirectory[dir].Size;
        if (image || addr < nt32->OptionalHeader.SizeOfHeaders) return (char *)module + addr;
    }
    else return NULL;

    /* not mapped as image, need to find the section containing the virtual address */
    return RtlImageRvaToVa( nt, module, addr, NULL );
}


/***********************************************************************
 *           RtlImageRvaToSection   (NTDLL.@)
 */
PIMAGE_SECTION_HEADER WINAPI RtlImageRvaToSection( const IMAGE_NT_HEADERS *nt,
                                                   HMODULE module, DWORD rva )
{
    int i;
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION( nt );

    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
    {
        if ((sec->VirtualAddress <= rva) && (sec->VirtualAddress + sec->SizeOfRawData > rva))
            return (PIMAGE_SECTION_HEADER)sec;
    }
    return NULL;
}


/***********************************************************************
 *           RtlImageRvaToVa   (NTDLL.@)
 */
PVOID WINAPI RtlImageRvaToVa( const IMAGE_NT_HEADERS *nt, HMODULE module,
                              DWORD rva, IMAGE_SECTION_HEADER **section )
{
    IMAGE_SECTION_HEADER *sec;

    if (section && *section)  /* try this section first */
    {
        sec = *section;
        if ((sec->VirtualAddress <= rva) && (sec->VirtualAddress + sec->SizeOfRawData > rva))
            goto found;
    }
    if (!(sec = RtlImageRvaToSection( nt, module, rva ))) return NULL;
 found:
    if (section) *section = sec;
    return (char *)module + sec->PointerToRawData + (rva - sec->VirtualAddress);
}


/***********************************************************************
 *           RtlAddressInSectionTable   (NTDLL.@)
 */
PVOID WINAPI RtlAddressInSectionTable( const IMAGE_NT_HEADERS *nt, HMODULE module,
                                       DWORD rva )
{
    return RtlImageRvaToVa( nt, module, rva, NULL );
}

/***********************************************************************
 *           RtlPcToFileHeader   (NTDLL.@)
 */
PVOID WINAPI RtlPcToFileHeader( PVOID pc, PVOID *address )
{
    LDR_DATA_TABLE_ENTRY *module;
    PVOID ret = NULL;

    RtlEnterCriticalSection( &modtree_section );   /* not the loader lock: see modtree_section */
    if (!LdrFindEntryForAddress( pc, &module )) ret = module->DllBase;
    RtlLeaveCriticalSection( &modtree_section );
    *address = ret;
    return ret;
}


/****************************************************************************
 *		LdrGetDllDirectory  (NTDLL.@)
 */
NTSTATUS WINAPI LdrGetDllDirectory( UNICODE_STRING *dir )
{
    NTSTATUS status = STATUS_SUCCESS;

    RtlEnterCriticalSection( &dlldir_section );
    dir->Length = dll_directory.Length + sizeof(WCHAR);
    if (dir->MaximumLength >= dir->Length) RtlCopyUnicodeString( dir, &dll_directory );
    else
    {
        status = STATUS_BUFFER_TOO_SMALL;
        if (dir->MaximumLength) dir->Buffer[0] = 0;
    }
    RtlLeaveCriticalSection( &dlldir_section );
    return status;
}


/****************************************************************************
 *		LdrSetDllDirectory  (NTDLL.@)
 */
NTSTATUS WINAPI LdrSetDllDirectory( const UNICODE_STRING *dir )
{
    NTSTATUS status = STATUS_SUCCESS;
    UNICODE_STRING new;

    if (!dir->Buffer) RtlInitUnicodeString( &new, NULL );
    else if ((status = RtlDuplicateUnicodeString( 3, dir, &new ))) return status;        /* (3: an empty name stays one) */

    RtlEnterCriticalSection( &dlldir_section );
    RtlFreeUnicodeString( &dll_directory );
    dll_directory = new;
    RtlLeaveCriticalSection( &dlldir_section );
    return status;
}


/****************************************************************************
 *		LdrAddDllDirectory  (NTDLL.@)
 */
NTSTATUS WINAPI LdrAddDllDirectory( const UNICODE_STRING *dir, void **cookie )
{
    FILE_BASIC_INFORMATION info;
    UNICODE_STRING nt_name;
    NTSTATUS status;
    OBJECT_ATTRIBUTES attr;
    DWORD len;
    struct dll_dir_entry *ptr;
    RTL_PATH_TYPE type = RtlDetermineDosPathNameType_U( dir->Buffer );

    if (type != RtlPathTypeRooted && type != RtlPathTypeDriveAbsolute && type != RtlPathTypeUncAbsolute && type != RtlPathTypeLocalDevice)
        return STATUS_INVALID_PARAMETER;

    status = RtlDosPathNameToNtPathName_U_WithStatus( dir->Buffer, &nt_name, NULL, NULL );
    if (status) return status;
    len = nt_name.Length / sizeof(WCHAR);
    if (!(ptr = RtlAllocateHeap( GetProcessHeap(), 0, offsetof(struct dll_dir_entry, dir[++len] ))))
        return STATUS_NO_MEMORY;
    memcpy( ptr->dir, nt_name.Buffer, len * sizeof(WCHAR) );

    InitializeObjectAttributes( &attr, &nt_name, OBJ_CASE_INSENSITIVE, 0, NULL );
    status = NtQueryAttributesFile( &attr, &info );
    RtlFreeUnicodeString( &nt_name );

    if (!status)
    {
        TRACE( "%s\n", debugstr_w( ptr->dir ));
        RtlEnterCriticalSection( &dlldir_section );
        list_add_head( &dll_dir_list, &ptr->entry );
        RtlLeaveCriticalSection( &dlldir_section );
        *cookie = ptr;
    }
    else RtlFreeHeap( GetProcessHeap(), 0, ptr );
    return status;
}


/****************************************************************************
 *		LdrRemoveDllDirectory  (NTDLL.@)
 */
NTSTATUS WINAPI LdrRemoveDllDirectory( void *cookie )
{
    struct dll_dir_entry *ptr = cookie;

    TRACE( "%s\n", debugstr_w( ptr->dir ));

    RtlEnterCriticalSection( &dlldir_section );
    list_remove( &ptr->entry );
    RtlFreeHeap( GetProcessHeap(), 0, ptr );
    RtlLeaveCriticalSection( &dlldir_section );
    return STATUS_SUCCESS;
}


/*************************************************************************
 *		LdrSetDefaultDllDirectories  (NTDLL.@)
 */
NTSTATUS WINAPI LdrSetDefaultDllDirectories( ULONG flags )
{
    /* LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR doesn't make sense in default dirs */
    const ULONG load_library_search_flags = (LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                             LOAD_LIBRARY_SEARCH_USER_DIRS |
                                             LOAD_LIBRARY_SEARCH_SYSTEM32 |
                                             LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);

    if (!flags || (flags & ~load_library_search_flags)) return STATUS_INVALID_PARAMETER;
    default_search_flags = flags;
    return STATUS_SUCCESS;
}


/******************************************************************
 *		LdrGetDllPath  (NTDLL.@)
 */
NTSTATUS WINAPI LdrGetDllPath( PCWSTR module, ULONG flags, PWSTR *path, PWSTR *unknown )
{
    NTSTATUS status;
    const ULONG load_library_search_flags = (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                             LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                             LOAD_LIBRARY_SEARCH_USER_DIRS |
                                             LOAD_LIBRARY_SEARCH_SYSTEM32 |
                                             LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);

    if (flags & LOAD_WITH_ALTERED_SEARCH_PATH)
    {
        if (flags & load_library_search_flags) return STATUS_INVALID_PARAMETER;
        if (default_search_flags) flags |= default_search_flags | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR;
    }
    else if (!(flags & load_library_search_flags)) flags |= default_search_flags;

    RtlEnterCriticalSection( &dlldir_section );

    if (flags & load_library_search_flags)
    {
        status = get_dll_load_path_search_flags( module, flags, path );
    }
    else
    {
        const WCHAR *dlldir = dll_directory.Buffer;                     /* L"" after SetDllDirectory("") (build/apptest/apps/dlldirkid.c) */
        if (!(flags & LOAD_WITH_ALTERED_SEARCH_PATH) || !wcschr( module, L'\\' ))
            module = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;
        status = get_dll_load_path( module, dlldir, dll_safe_mode, path );
        if (!status && (joined_before || joined_after))     /* not in get_dll_load_path: SearchPath does not look there */
        {
            SIZE_T bl = joined_before ? wcslen( joined_before ) : 0, al = joined_after ? wcslen( joined_after ) : 0, own = package_path_len;
            SIZE_T len = wcslen( *path ) + 1;
            WCHAR *more = RtlAllocateHeap( GetProcessHeap(), 0, (bl + al + len) * sizeof(WCHAR) );

            if (more)
            {
                if (bl) memcpy( more, joined_before, bl * sizeof(WCHAR) );
                memcpy( more + bl, *path, own * sizeof(WCHAR) );
                if (al) memcpy( more + bl + own, joined_after, al * sizeof(WCHAR) );
                memcpy( more + bl + own + al, *path + own, (len - own) * sizeof(WCHAR) );
                RtlFreeHeap( GetProcessHeap(), 0, *path );
                *path = more;
            }
        }
    }

    RtlLeaveCriticalSection( &dlldir_section );
    *unknown = NULL;
    return status;
}


/*************************************************************************
 *		RtlSetSearchPathMode (NTDLL.@)
 */
NTSTATUS WINAPI RtlSetSearchPathMode( ULONG flags )
{
    int val;

    switch (flags)
    {
    case BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE:
        val = 1;
        break;
    case BASE_SEARCH_PATH_DISABLE_SAFE_SEARCHMODE:
        val = 0;
        break;
    case BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT:
        InterlockedExchange( &path_safe_mode, 2 );
        return STATUS_SUCCESS;
    default:
        return STATUS_INVALID_PARAMETER;
    }

    for (;;)
    {
        LONG prev = path_safe_mode;
        if (prev == 2) break;  /* permanently set */
        if (InterlockedCompareExchange( &path_safe_mode, val, prev ) == prev) return STATUS_SUCCESS;
    }
    return STATUS_ACCESS_DENIED;
}


/******************************************************************
 *           RtlGetExePath   (NTDLL.@)
 */
NTSTATUS WINAPI RtlGetExePath( PCWSTR name, PWSTR *path )
{
    const WCHAR *dlldir = L".";
    const WCHAR *module = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;

    /* same check as NeedCurrentDirectoryForExePathW */
    if (!wcschr( name, '\\' ))
    {
        UNICODE_STRING name = RTL_CONSTANT_STRING( L"NoDefaultCurrentDirectoryInExePath" ), value = { 0 };

        if (RtlQueryEnvironmentVariable_U( NULL, &name, &value ) != STATUS_VARIABLE_NOT_FOUND)
            dlldir = L"";
    }
    return get_dll_load_path( module, dlldir, FALSE, path );
}


/******************************************************************
 *           RtlGetSearchPath   (NTDLL.@)
 */
NTSTATUS WINAPI RtlGetSearchPath( PWSTR *path )
{
    const WCHAR *module = NtCurrentTeb()->Peb->ProcessParameters->ImagePathName.Buffer;
    return get_dll_load_path( module, NULL, path_safe_mode, path );
}


/******************************************************************
 *           RtlReleasePath   (NTDLL.@)
 */
void WINAPI RtlReleasePath( PWSTR path )
{
    RtlFreeHeap( GetProcessHeap(), 0, path );
}


/*********************************************************************
 *           ApiSetQueryApiSetPresence   (NTDLL.@)
 */
NTSTATUS WINAPI ApiSetQueryApiSetPresence( const UNICODE_STRING *name, BOOLEAN *present )
{
    const API_SET_NAMESPACE *map = sanitize_apiset_map( NtCurrentTeb()->Peb->ApiSetMap );
    const API_SET_NAMESPACE_ENTRY *entry;
    UNICODE_STRING str;

    *present = (!get_apiset_entry( map, name->Buffer, name->Length / sizeof(WCHAR), &entry ) &&
                !get_apiset_target( map, entry, NULL, &str ));
    return STATUS_SUCCESS;
}


/*********************************************************************
 *           ApiSetQueryApiSetPresenceEx   (NTDLL.@)
 */
NTSTATUS WINAPI ApiSetQueryApiSetPresenceEx( const UNICODE_STRING *name, BOOLEAN *in_schema, BOOLEAN *present )
{
    const API_SET_NAMESPACE *map = sanitize_apiset_map( NtCurrentTeb()->Peb->ApiSetMap );
    const API_SET_NAMESPACE_ENTRY *entry;
    NTSTATUS status;
    UNICODE_STRING str;
    ULONG i, len = name->Length / sizeof(WCHAR);

    /* extension not allowed */
    for (i = 0; i < len; i++) if (name->Buffer[i] == '.') return STATUS_INVALID_PARAMETER;

    status = get_apiset_entry( map, name->Buffer, len, &entry );
    if (status == STATUS_APISET_NOT_PRESENT)
    {
        *in_schema = *present = FALSE;
        return STATUS_SUCCESS;
    }
    if (status) return status;

    /* the name must match exactly */
    *in_schema = (entry->NameLength == name->Length &&
                  !wcsnicmp( (WCHAR *)((char *)map + entry->NameOffset), name->Buffer, len ));
    *present = *in_schema && !get_apiset_target( map, entry, NULL, &str );
    return STATUS_SUCCESS;
}


/******************************************************************
 *		DllMain   (NTDLL.@)
 */
BOOL WINAPI DllMain( HINSTANCE inst, DWORD reason, LPVOID reserved )
{
    if (reason == DLL_PROCESS_ATTACH) LdrDisableThreadCalloutsForDll( inst );
    return TRUE;
}
