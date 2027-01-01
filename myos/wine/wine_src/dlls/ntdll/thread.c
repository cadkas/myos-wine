/*
 * NT threads support
 *
 * Copyright 1996, 2003 Alexandre Julliard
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
#include <limits.h>
#include <sys/types.h>

#include "ntstatus.h"
#include "winternl.h"
#include "wine/debug.h"
#include "ntdll_misc.h"
#include "ddk/wdm.h"
#include "wine/exception.h"

WINE_DEFAULT_DEBUG_CHANNEL(thread);
WINE_DECLARE_DEBUG_CHANNEL(relay);
WINE_DECLARE_DEBUG_CHANNEL(pid);
WINE_DECLARE_DEBUG_CHANNEL(timestamp);

struct _KUSER_SHARED_DATA *user_shared_data = (void *)0x7ffe0000;

struct debug_info
{
    unsigned int str_pos;       /* current position in strings buffer */
    unsigned int out_pos;       /* current position in output buffer */
    char         strings[1020]; /* buffer for temporary strings */
    char         output[1020];  /* current output line */
};

C_ASSERT( sizeof(struct debug_info) == 0x800 );

static int nb_debug_options;
static struct __wine_debug_channel *debug_options;

#ifndef MYOS_WINE_DEBUG_TIMESTAMPS
#define MYOS_WINE_DEBUG_TIMESTAMPS 1
#endif

#ifndef MYOS_WINE_TRACE_OUTPUT
#define MYOS_WINE_TRACE_OUTPUT 0
#endif

#ifndef MYOS_WINE_TRACE_ALL_OUTPUT
#define MYOS_WINE_TRACE_ALL_OUTPUT 0
#endif

#ifndef MYOS_WINE_TRACE_NOISY_FILTER
#define MYOS_WINE_TRACE_NOISY_FILTER 1
#endif

#ifndef MYOS_WINE_TRACE_LINE_LIMIT
#define MYOS_WINE_TRACE_LINE_LIMIT 512
#endif

static inline struct debug_info *get_info(void)
{
#ifdef _WIN64
    return (struct debug_info *)((TEB32 *)((char *)NtCurrentTeb() + 0x2000) + 1);
#else
    return (struct debug_info *)(NtCurrentTeb() + 1);
#endif
}

/* MyOS: WINEDEBUG in the environment selects channels like on Linux
 * ("+icon,warn+module,-heap", "+all" / "-all" change the default).  Without
 * the variable the table the kernel left behind the PEB stays in use. */
static int myos_debug_env;   /* channels chosen by WINEDEBUG: no noise filter */
/* The WINEDEBUG channels of this process: from its environment, else the one line of
 * C:\\MYOS\\WINEDEBUG.CFG - for processes that do not inherit an environment (services get
 * theirs from CreateEnvironmentBlock() in services.exe).  Also used for the 32-bit side
 * (myos_wow64.c). */
const WCHAR *myos_winedebug_string( const WCHAR *env )
{
    extern int myos_read_file( const char *path, unsigned char *buf, unsigned int max );
    static WCHAR file_opts[160];
    unsigned char raw[160];
    const WCHAR *p = NULL;
    int n, k;

    for (; env && *env; env += wcslen( env ) + 1)
        if (!wcsncmp( env, L"WINEDEBUG=", 10 )) p = env + 10;
    if (p && *p) return p;
    if (file_opts[0]) return file_opts;
    n = myos_read_file( "C:\\MYOS\\WINEDEBUG.CFG", raw, sizeof(raw) - 1 );
    if (n <= 0) return NULL;
    for (k = 0; k < n && raw[k] != 13 && raw[k] != 10; k++) file_opts[k] = raw[k];
    file_opts[k] = 0;
    return file_opts[0] ? file_opts : NULL;
}

static void myos_debug_options_from_env(void)
{
    static struct __wine_debug_channel table[256];
    RTL_USER_PROCESS_PARAMETERS *params = NtCurrentTeb()->Peb->ProcessParameters;
    const WCHAR *env = params ? params->Environment : NULL, *p = NULL;
    unsigned char default_flags = debug_options[nb_debug_options].flags;
    unsigned int count = 0, i, j;

    p = myos_winedebug_string( env );
    if (!p || !*p) return;
    default_flags = (default_flags & 7) | 3;    /* traces only for the channels asked for (or +all) */
    while (*p)
    {
        unsigned char set = 0xf, clear = 0;
        char name[sizeof(table[0].name)];
        unsigned int n = 0;

        if (!wcsncmp( p, L"trace", 5 )) { p += 5; }
        else if (!wcsncmp( p, L"warn", 4 )) { set = 7; p += 4; }
        else if (!wcsncmp( p, L"fixme", 5 )) { set = 1; p += 5; }
        else if (!wcsncmp( p, L"err", 3 )) { set = 2; p += 3; }
        if (*p == '-') { clear = set; set = 0; p++; }
        else if (*p == '+') p++;
        while (*p && *p != ',' && n < sizeof(name) - 1) name[n++] = (char)*p++;
        name[n] = 0;
        while (*p && *p != ',') p++;
        if (*p == ',') p++;
        if (!n) continue;
        if (!strcmp( name, "all" )) { default_flags = (default_flags | set) & ~clear; continue; }
        for (i = 0; i < count && strcmp( table[i].name, name ) < 0; i++) ;
        if (i == count || strcmp( table[i].name, name ))
        {
            if (count >= ARRAY_SIZE( table ) - 1) break;
            for (j = count; j > i; j--) table[j] = table[j - 1];
            memset( &table[i], 0, sizeof(table[i]) );
            strcpy( table[i].name, name );
            table[i].flags = default_flags;
            count++;
        }
        table[i].flags = (table[i].flags | set) & ~clear;
    }
    memset( &table[count], 0, sizeof(table[count]) );
    table[count].flags = default_flags;
    debug_options = table;
    myos_debug_env = 1;
    __wine_dbg_write( "[WINEDEBUG] channels set from the environment\n", 46 );
    nb_debug_options = count;
}

static void init_options(void)
{
    /* MyOS: Wine's loader puts the channel table two pages behind the PEB; the MyOS kernel builds the
     * PEB itself (VA 0x2000) and keeps the process parameters there (0x4000).  Their bytes gave every
     * channel arbitrary flags - trace for all: no trace was printed (MYOS_WINE_TRACE_OUTPUT 0), but
     * TRACE_ON() decided behaviour: wined3d serialized all its command streams (TRACE_ON(d3d_sync)) and
     * vkd3d traced every shader Firefox's WebRender compiled (2026-11-19).  Without WINEDEBUG (or
     * C:\MYOS\WINEDEBUG.CFG) only err is on now (2026-11-20).  The first fixed default err + warn + trace
     * printed every warning: Firefox on the GPU wrote "d3d11_device_GetDeviceRemovedReason stub!" twice per
     * frame, the kernel log grew to 45 MB in a night and its writer (klog -> the Surface's USB stick)
     * stalled the machine for seconds.  Trace had been kept for TRACE_ON() because WWTEST's cross-process
     * window tests failed without it - that was their 15 s / 5 s child lifetimes, not the flags. */
    static struct __wine_debug_channel defaults[1] =
        { { (1 << __WINE_DBCL_ERR), "" } };

    debug_options = defaults;
    nb_debug_options = 0;
    myos_debug_options_from_env();
}

static unsigned char myos_wine_filter_channel_flags( const char *name, unsigned char flags )
{
#if MYOS_WINE_TRACE_NOISY_FILTER
    static const char * const quiet[] =
    {
        "pidl", "shell", "profile", "imagelist", "combo",
        /* wined3d turns the channel's level into VKD3D_SHADER_DEBUG / VKD3D_DEBUG (putenv in its
         * DllMain), and vkd3d prints through its own callback: with trace on, every shader Firefox's
         * WebRender compiled added dozens of lines - a third of the kernel log on the Surface
         * (2026-11-19).  WINEDEBUG=+vkd3d still turns it on. */
        "vkd3d",
        /* TRACE_ON(d3d_sync) makes wined3d serialize all its command streams (cs.c: "Forcing
         * serialization of all command streams"): every Direct3D call waited for the CS thread */
        "d3d_sync"
    };
    static const char * const noisy_trace[] =
    {
        "nls", "uniscribe", "gdi", "globalmem", "edit", "olemalloc",
        "bidi", "module", "dpa", "path", "cursor", "win", "tab",
        "resource", "uxtheme", "datetime", "reg", "imm", "file",
        "richedit", "monthcal", "ole", "listbox", "class", "text",
        "msvcrt"
    };
    unsigned int i;

    if (!name || MYOS_WINE_TRACE_ALL_OUTPUT || myos_debug_env) return flags;
    for (i = 0; i < ARRAY_SIZE( quiet ); i++)
        if (!strcmp( name, quiet[i] ))
            return flags & ~((1 << __WINE_DBCL_TRACE) |
                             (1 << __WINE_DBCL_WARN) |
                             (1 << __WINE_DBCL_FIXME));

    for (i = 0; i < ARRAY_SIZE( noisy_trace ); i++)
        if (!strcmp( name, noisy_trace[i] ))
            return flags & ~(1 << __WINE_DBCL_TRACE);
#else
    (void)name;
#endif
    return flags;
}

/* add a string to the output buffer */
static int append_output( struct debug_info *info, const char *str, size_t len )
{
    if (len >= sizeof(info->output) - info->out_pos)
    {
        __wine_dbg_write( info->output, info->out_pos );
        info->out_pos = 0;
        ERR_(thread)( "debug buffer overflow:\n" );
        __wine_dbg_write( str, len );
        RtlRaiseStatus( STATUS_BUFFER_OVERFLOW );
    }
    memcpy( info->output + info->out_pos, str, len );
    info->out_pos += len;
    return len;
}

/***********************************************************************
 *		__wine_dbg_get_channel_flags  (NTDLL.@)
 *
 * Get the flags to use for a given channel, possibly setting them too in case of lazy init
 */
unsigned char __cdecl __wine_dbg_get_channel_flags( struct __wine_debug_channel *channel )
{
    int min, max, pos, res;
    unsigned char flags;

    if (!(channel->flags & (1 << __WINE_DBCL_INIT))) return channel->flags;

    if (!debug_options) init_options();

    flags = debug_options[nb_debug_options].flags;
    min = 0;
    max = nb_debug_options - 1;
    while (min <= max)
    {
        pos = (min + max) / 2;
        res = strcmp( channel->name, debug_options[pos].name );
        if (!res)
        {
            flags = debug_options[pos].flags;
            break;
        }
        if (res < 0) max = pos - 1;
        else min = pos + 1;
    }

    flags = myos_wine_filter_channel_flags( channel->name, flags );
    if (!(flags & (1 << __WINE_DBCL_INIT))) channel->flags = flags; /* not dynamically changeable */
    return flags;
}

/***********************************************************************
 *		__wine_dbg_strdup  (NTDLL.@)
 */
const char * __cdecl __wine_dbg_strdup( const char *str )
{
    struct debug_info *info = get_info();
    unsigned int pos = info->str_pos;
    size_t n = strlen( str ) + 1;

    assert( n <= sizeof(info->strings) );
    if (pos + n > sizeof(info->strings)) pos = 0;
    info->str_pos = pos + n;
    return memcpy( info->strings + pos, str, n );
}

static int myos_wine_trace_noisy_channel( const char *name )
{
#if MYOS_WINE_TRACE_NOISY_FILTER
    static const char * const noisy[] =
    {
        "nls", "pidl", "uniscribe", "shell", "gdi", "globalmem",
        "edit", "olemalloc", "bidi", "module", "dpa", "path",
        "cursor", "win", "tab", "resource", "uxtheme", "datetime",
        "reg", "profile", "imm", "file", "richedit", "imagelist",
        "monthcal", "ole", "listbox", "class", "combo", "text",
        "msvcrt"
    };
    unsigned int i;

    if (!name) return 0;
    for (i = 0; i < ARRAY_SIZE( noisy ); i++)
        if (!strcmp( name, noisy[i] )) return 1;
#else
    (void)name;
#endif
    return 0;
}

static int myos_wine_trace_enabled( struct __wine_debug_channel *channel )
{
    if (myos_debug_env) return 1;
#if !MYOS_WINE_TRACE_OUTPUT
    (void)channel;
    return 0;
#elif MYOS_WINE_TRACE_ALL_OUTPUT
    (void)channel;
    return 1;
#else
    static volatile unsigned int trace_count;
    unsigned int count;

    if (myos_wine_trace_noisy_channel( channel ? channel->name : NULL )) return 0;

#if MYOS_WINE_TRACE_LINE_LIMIT > 0
    count = __sync_add_and_fetch( &trace_count, 1 );
    if (count > MYOS_WINE_TRACE_LINE_LIMIT) return 0;
#else
    (void)trace_count;
#endif
    return 1;
#endif
}

/***********************************************************************
 *		__wine_dbg_header  (NTDLL.@)
 */
int __cdecl __wine_dbg_header( enum __wine_debug_class cls, struct __wine_debug_channel *channel,
                               const char *function )
{
    static const char * const classes[] = { "fixme", "err", "warn", "trace" };
    struct debug_info *info = get_info();
    char *pos = info->output;

    /* MyOS: the channel's flags are looked up first.  A channel starts with every class on, and the
     * lookup is what turns the unwanted ones off; the message macros test the channel's own flags
     * before they format their arguments.  With the trace check in front, a channel that only ever
     * traced kept all classes on for ever: every TRACE of the process formatted its arguments for
     * nothing, and wintrust's dump of a WINTRUST_DATA followed a pointer of Office's Click-to-Run
     * client that is no GUID (access violation in WinVerifyTrust, 2026-11-28). */
    if (!(__wine_dbg_get_channel_flags( channel ) & (1 << cls))) return -1;
    if (cls == __WINE_DBCL_TRACE && !myos_wine_trace_enabled( channel )) return -1;

    /* only print header if we are at the beginning of the line */
    if (info->out_pos) return 0;

    if (MYOS_WINE_DEBUG_TIMESTAMPS || TRACE_ON(timestamp))
    {
        ULONG ticks = NtGetTickCount();
        pos += sprintf( pos, "t=%lu.%03lu:", ticks / 1000, ticks % 1000 );
    }
    if (TRACE_ON(pid)) pos += sprintf( pos, "%04lx:", GetCurrentProcessId() );
    pos += sprintf( pos, "%04lx:", GetCurrentThreadId() );
    if (function && cls < ARRAY_SIZE( classes ))
        pos += snprintf( pos, sizeof(info->output) - (pos - info->output), "%s:%s:%s ",
                         classes[cls], channel->name, function );
    info->out_pos = pos - info->output;
    return info->out_pos;
}

/***********************************************************************
 *		__wine_dbg_write  (NTDLL.@)
 */
/* MyOS: a second line "file=PATH" in C:\MYOS\WINEDEBUG.CFG sends the debug output of every process
 * that takes its channels from that file to PATH.<pid>.log instead of the kernel log.  The kernel
 * log takes 64 KB/s per process and drops the rest; a trace of a graphics library is far more. */
static int myos_dbg_file_fd = -2;   /* -2 not looked at, -1 none */
static int myos_dbg_file_open(void)
{
    extern int myos_read_file( const char *path, unsigned char *buf, unsigned int max );
    extern int myos_fcreate( const char *path );
    extern int myos_get_pid(void);
    unsigned char raw[400];
    char path[300];
    int n, k = 0, i = 0, fd;
    unsigned int pid;

    myos_dbg_file_fd = -1;
    n = myos_read_file( "C:\\MYOS\\WINEDEBUG.CFG", raw, sizeof(raw) - 1 );
    if (n <= 0) return -1;
    raw[n] = 0;
    while (i < n && raw[i] != 10) i++;
    if (i < n) i++;
    if (i + 5 >= n || memcmp( raw + i, "file=", 5 )) return -1;
    for (i += 5; i < n && raw[i] != 13 && raw[i] != 10 && k < 260; i++) path[k++] = raw[i];
    if (!k) return -1;
    path[k++] = '.';
    pid = (unsigned int)myos_get_pid();
    { char d[12]; int c = 0; do { d[c++] = '0' + pid % 10; pid /= 10; } while (pid); while (c) path[k++] = d[--c]; }
    memcpy( path + k, ".log", 5 );
    fd = myos_fcreate( path );
    if (fd >= 0) myos_dbg_file_fd = fd;
    return myos_dbg_file_fd;
}

int WINAPI __wine_dbg_write( const char *str, unsigned int len )
{
    struct wine_dbg_write_params params = { str, len };

    if (myos_debug_env && myos_dbg_file_fd != -1)
    {
        extern int myos_fwrite( int fd, const unsigned char *buf, unsigned int len );
        int fd = myos_dbg_file_fd == -2 ? myos_dbg_file_open() : myos_dbg_file_fd;
        if (fd >= 0) { myos_fwrite( fd, (const unsigned char *)str, len ); return len; }
    }

    return WINE_UNIX_CALL( unix_wine_dbg_write, &params );
}

/***********************************************************************
 *		__wine_dbg_output  (NTDLL.@)
 */
int __cdecl __wine_dbg_output( const char *str )
{
    struct debug_info *info = get_info();
    const char *end = strrchr( str, '\n' );
    int ret = 0;

    if (end)
    {
        ret += append_output( info, str, end + 1 - str );
        __wine_dbg_write( info->output, info->out_pos );
        info->out_pos = 0;
        str = end + 1;
    }
    if (*str) ret += append_output( info, str, strlen( str ));
    return ret;
}


/***********************************************************************
 *           set_native_thread_name
 */
void set_native_thread_name( DWORD tid, const char *name )
{
    THREAD_NAME_INFORMATION info;
    HANDLE h = GetCurrentThread();
    WCHAR nameW[64];

    if (tid != -1)
    {
        OBJECT_ATTRIBUTES attr = { .Length = sizeof(attr) };
        CLIENT_ID cid;

        cid.UniqueProcess = 0;
        cid.UniqueThread = ULongToHandle( tid );

        if (NtOpenThread( &h, THREAD_QUERY_LIMITED_INFORMATION, &attr, &cid )) return;
    }

    if (name)
    {
        mbstowcs( nameW, name, ARRAY_SIZE(nameW) );
        nameW[ARRAY_SIZE(nameW) - 1] = '\0';
    }
    else
    {
        nameW[0] = '\0';
    }

    RtlInitUnicodeString( &info.ThreadName, nameW );
    NtSetInformationThread( h, ThreadWineNativeThreadName, &info, sizeof(info) );

    if (h != GetCurrentThread())
        NtClose(h);
}


/***********************************************************************
 *           RtlExitUserThread  (NTDLL.@)
 */
void WINAPI RtlExitUserThread( ULONG status )
{
    ULONG last;

    NtQueryInformationThread( GetCurrentThread(), ThreadAmILastThread, &last, sizeof(last), NULL );
    if (last) RtlExitUserProcess( status );
    LdrShutdownThread();
    for (;;) NtTerminateThread( GetCurrentThread(), status );
}


/***********************************************************************
 *              RtlCreateUserThread   (NTDLL.@)
 */
NTSTATUS WINAPI RtlCreateUserThread( HANDLE process, SECURITY_DESCRIPTOR *descr,
                                     BOOLEAN suspended, ULONG zero_bits,
                                     SIZE_T stack_reserve, SIZE_T stack_commit,
                                     PRTL_THREAD_START_ROUTINE start, void *param,
                                     HANDLE *handle_ptr, CLIENT_ID *id )
{
    ULONG flags = suspended ? THREAD_CREATE_FLAGS_CREATE_SUSPENDED : 0;
    ULONG_PTR buffer[offsetof( PS_ATTRIBUTE_LIST, Attributes[2] ) / sizeof(ULONG_PTR)];
    PS_ATTRIBUTE_LIST *attr_list = (PS_ATTRIBUTE_LIST *)buffer;
    struct _ACTIVATION_CONTEXT *actctx;
    HANDLE handle;
    TEB *teb;
    ULONG ret;
    NTSTATUS status;
    CLIENT_ID client_id;
    OBJECT_ATTRIBUTES attr;

    attr_list->TotalLength = sizeof(buffer);
    attr_list->Attributes[0].Attribute    = PS_ATTRIBUTE_CLIENT_ID;
    attr_list->Attributes[0].Size         = sizeof(client_id);
    attr_list->Attributes[0].ValuePtr     = &client_id;
    attr_list->Attributes[0].ReturnLength = NULL;
    attr_list->Attributes[1].Attribute    = PS_ATTRIBUTE_TEB_ADDRESS;
    attr_list->Attributes[1].Size         = sizeof(teb);
    attr_list->Attributes[1].ValuePtr     = &teb;
    attr_list->Attributes[1].ReturnLength = NULL;

    InitializeObjectAttributes( &attr, NULL, 0, NULL, descr );

    RtlGetActiveActivationContext( &actctx );
    if (actctx) flags |= THREAD_CREATE_FLAGS_CREATE_SUSPENDED;

    status = NtCreateThreadEx( &handle, THREAD_ALL_ACCESS, &attr, process, start, param,
                               flags, zero_bits, stack_commit, stack_reserve, attr_list );
    if (!status)
    {
        if (actctx)
        {
            ULONG_PTR cookie;
            RtlActivateActivationContextEx( 0, teb, actctx, &cookie );
            if (!suspended) NtResumeThread( handle, &ret );
        }
        if (id) *id = client_id;
        if (handle_ptr) *handle_ptr = handle;
        else NtClose( handle );
    }
    if (actctx) RtlReleaseActivationContext( actctx );
    return status;
}


/**********************************************************************
 *           RtlCreateUserStack (NTDLL.@)
 */
NTSTATUS WINAPI RtlCreateUserStack( SIZE_T commit, SIZE_T reserve, ULONG zero_bits,
                                    SIZE_T commit_align, SIZE_T reserve_align, INITIAL_TEB *stack )
{
    PROCESS_STACK_ALLOCATION_INFORMATION alloc;
    NTSTATUS status;

    TRACE("commit %#Ix, reserve %#Ix, zero_bits %lu, commit_align %#Ix, reserve_align %#Ix, stack %p\n",
            commit, reserve, zero_bits, commit_align, reserve_align, stack);

    if (!commit_align || !reserve_align)
        return STATUS_INVALID_PARAMETER;

    if (!commit || !reserve)
    {
        IMAGE_NT_HEADERS *nt = RtlImageNtHeader( NtCurrentTeb()->Peb->ImageBaseAddress );
        if (!reserve) reserve = nt->OptionalHeader.SizeOfStackReserve;
        if (!commit) commit = nt->OptionalHeader.SizeOfStackCommit;
    }

    reserve = (reserve + reserve_align - 1) & ~(reserve_align - 1);
    commit = (commit + commit_align - 1) & ~(commit_align - 1);

    if (reserve < commit) reserve = commit;
    if (reserve < 0x100000) reserve = 0x100000;
    reserve = (reserve + 0xffff) & ~0xffff;  /* round to 64K boundary */

    alloc.ReserveSize = reserve;
    alloc.ZeroBits = zero_bits;
    status = NtSetInformationProcess( GetCurrentProcess(), ProcessThreadStackAllocation,
                                      &alloc, sizeof(alloc) );
    if (!status)
    {
        void *addr;
        SIZE_T size = page_size;

        addr = (char *)alloc.StackBase + page_size;
        NtAllocateVirtualMemory( GetCurrentProcess(), &addr, 0, &size, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD );
        addr = (char *)alloc.StackBase + 2 * page_size;
        size = reserve - 2 * page_size;
        NtAllocateVirtualMemory( GetCurrentProcess(), &addr, 0, &size, MEM_COMMIT, PAGE_READWRITE );

        /* note: limit is lower than base since the stack grows down */
        stack->OldStackBase = 0;
        stack->OldStackLimit = 0;
        stack->DeallocationStack = alloc.StackBase;
        stack->StackBase = (char *)alloc.StackBase + reserve;
        stack->StackLimit = (char *)alloc.StackBase + 2 * page_size;
    }
    return status;
}


/**********************************************************************
 *           RtlFreeUserStack (NTDLL.@)
 */
void WINAPI RtlFreeUserStack( void *stack )
{
    SIZE_T size = 0;

    TRACE("stack %p\n", stack);

    NtFreeVirtualMemory( NtCurrentProcess(), &stack, &size, MEM_RELEASE );
}


/******************************************************************************
 *              RtlGetNtGlobalFlags   (NTDLL.@)
 */
ULONG WINAPI RtlGetNtGlobalFlags(void)
{
    return NtCurrentTeb()->Peb->NtGlobalFlag;
}


/******************************************************************************
 *              RtlPushFrame  (NTDLL.@)
 */
void WINAPI RtlPushFrame( TEB_ACTIVE_FRAME *frame )
{
    frame->Previous = NtCurrentTeb()->ActiveFrame;
    NtCurrentTeb()->ActiveFrame = frame;
}


/******************************************************************************
 *              RtlPopFrame  (NTDLL.@)
 */
void WINAPI RtlPopFrame( TEB_ACTIVE_FRAME *frame )
{
    NtCurrentTeb()->ActiveFrame = frame->Previous;
}


/******************************************************************************
 *              RtlGetFrame  (NTDLL.@)
 */
TEB_ACTIVE_FRAME * WINAPI RtlGetFrame(void)
{
    return NtCurrentTeb()->ActiveFrame;
}


/******************************************************************************
 *              RtlIsCurrentThread  (NTDLL.@)
 */
BOOLEAN WINAPI RtlIsCurrentThread( HANDLE handle )
{
    return handle == NtCurrentThread() || !NtCompareObjects( handle, NtCurrentThread() );
}


/***********************************************************************
 *              RtlSetThreadErrorMode  (NTDLL.@)
 */
NTSTATUS WINAPI RtlSetThreadErrorMode( DWORD mode, LPDWORD oldmode )
{
    if (mode & ~0x70)
        return STATUS_INVALID_PARAMETER_1;

    if (oldmode)
        *oldmode = NtCurrentTeb()->HardErrorMode;

    NtCurrentTeb()->HardErrorMode = mode;
    return STATUS_SUCCESS;
}


/***********************************************************************
 *              RtlGetThreadErrorMode  (NTDLL.@)
 */
DWORD WINAPI RtlGetThreadErrorMode( void )
{
    return NtCurrentTeb()->HardErrorMode;
}


/***********************************************************************
 *           _errno  (NTDLL.@)
 */
int * CDECL _errno(void)
{
    return (int *)&NtCurrentTeb()->TlsSlots[NTDLL_TLS_ERRNO];
}


/***********************************************************************
 * Fibers
 ***********************************************************************/


static GLOBAL_FLS_DATA fls_data = { { NULL }, { &fls_data.fls_list_head, &fls_data.fls_list_head } };

static RTL_CRITICAL_SECTION fls_section;
static RTL_CRITICAL_SECTION_DEBUG fls_critsect_debug =
{
    0, 0, &fls_section,
    { &fls_critsect_debug.ProcessLocksList, &fls_critsect_debug.ProcessLocksList },
            0, 0, { (DWORD_PTR)(__FILE__ ": fls_section") }
};
static RTL_CRITICAL_SECTION fls_section = { &fls_critsect_debug, -1, 0, 0, 0, 0 };

#define MAX_FLS_DATA_COUNT 0xff0

static void lock_fls_data(void)
{
    RtlEnterCriticalSection( &fls_section );
}

static void unlock_fls_data(void)
{
    RtlLeaveCriticalSection( &fls_section );
}

/* MyOS (0320): the section above guards the lists only.  While a callback runs, only the lock of its index is held, as on Windows (measured with
 * build/apptest/apps/flslock.c): .NET's callback at the end of a thread waits for other threads, and those could neither begin nor load a library meanwhile. */
static BOOL lock_fls_index( FLS_INFO_CHUNK *chunk, unsigned int idx, BOOL exclusive )
{
    RTL_SRWLOCK *lock = (RTL_SRWLOCK *)&chunk->callbacks[idx].unknown;

    if (exclusive ? RtlTryAcquireSRWLockExclusive( lock ) : RtlTryAcquireSRWLockShared( lock )) return TRUE;
    if (RtlDllShutdownInProgress()) return FALSE;       /* the thread that has it is gone */
    if (exclusive) RtlAcquireSRWLockExclusive( lock );
    else RtlAcquireSRWLockShared( lock );
    return TRUE;
}

static void unlock_fls_index( FLS_INFO_CHUNK *chunk, unsigned int idx, BOOL exclusive, BOOL locked )
{
    RTL_SRWLOCK *lock = (RTL_SRWLOCK *)&chunk->callbacks[idx].unknown;

    if (!locked) return;
    if (exclusive) RtlReleaseSRWLockExclusive( lock );
    else RtlReleaseSRWLockShared( lock );
}

/* what a thread has: RtlFlsFree in another one may be busy with it, then it stays in the list */
struct fls_entry
{
    TEB_FLS_DATA data;
    LONG         busy;
};

static unsigned int fls_chunk_size( unsigned int chunk_index )
{
    return 0x10 << chunk_index;
}

static unsigned int fls_index_from_chunk_index( unsigned int chunk_index, unsigned int index )
{
    return 0x10 * ((1 << chunk_index) - 1) + index;
}

static unsigned int fls_chunk_index_from_index( unsigned int index, unsigned int *index_in_chunk )
{
    unsigned int chunk_index = 0;

    while (index >= fls_chunk_size( chunk_index ))
        index -= fls_chunk_size( chunk_index++ );

    *index_in_chunk = index;
    return chunk_index;
}

TEB_FLS_DATA *fls_alloc_data(void)
{
    TEB_FLS_DATA *fls;

    if (!(fls = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct fls_entry) )))
        return NULL;

    lock_fls_data();
    InsertTailList( &fls_data.fls_list_head, &fls->fls_list_entry );
    unlock_fls_data();

    return fls;
}


/***********************************************************************
 *              RtlFlsAlloc  (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH RtlFlsAlloc( PFLS_CALLBACK_FUNCTION callback, ULONG *ret_index )
{
    unsigned int chunk_index, index, i;
    FLS_INFO_CHUNK *chunk;

    if (!NtCurrentTeb()->FlsSlots && !(NtCurrentTeb()->FlsSlots = fls_alloc_data()))
        return STATUS_NO_MEMORY;

    lock_fls_data();
    for (i = 0; i < ARRAY_SIZE(fls_data.fls_callback_chunks); ++i)
    {
        if (!fls_data.fls_callback_chunks[i] || fls_data.fls_callback_chunks[i]->count < fls_chunk_size( i ))
            break;
    }

    if ((chunk_index = i) == ARRAY_SIZE(fls_data.fls_callback_chunks))
    {
        unlock_fls_data();
        return STATUS_NO_MEMORY;
    }

    if ((chunk = fls_data.fls_callback_chunks[chunk_index]))
    {
        for (index = 0; index < fls_chunk_size( chunk_index ); ++index)
            if (!chunk->callbacks[index].callback)
                break;
        assert( index < fls_chunk_size( chunk_index ));
    }
    else
    {
        fls_data.fls_callback_chunks[chunk_index] = chunk = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY,
                offsetof(FLS_INFO_CHUNK, callbacks) + sizeof(*chunk->callbacks) * fls_chunk_size( chunk_index ));
        if (!chunk)
        {
            unlock_fls_data();
            return STATUS_NO_MEMORY;
        }

        if (chunk_index)
        {
            index = 0;
        }
        else
        {
            chunk->count = 1; /* FLS index 0 is prohibited. */
            chunk->callbacks[0].callback = (void *)~(ULONG_PTR)0;
            index = 1;
        }
    }

    ++chunk->count;
    chunk->callbacks[index].callback = callback ? callback : (PFLS_CALLBACK_FUNCTION)~(ULONG_PTR)0;

    if ((*ret_index = fls_index_from_chunk_index( chunk_index, index )) > fls_data.fls_high_index)
        fls_data.fls_high_index = *ret_index;

    unlock_fls_data();

    return STATUS_SUCCESS;
}


/***********************************************************************
 *              RtlFlsFree   (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH RtlFlsFree( ULONG index )
{
    PFLS_CALLBACK_FUNCTION callback;
    unsigned int chunk_index, idx;
    FLS_INFO_CHUNK *chunk;
    LIST_ENTRY *entry;
    BOOL locked;

    lock_fls_data();

    if (!index || index > fls_data.fls_high_index)
    {
        unlock_fls_data();
        return STATUS_INVALID_PARAMETER;
    }

    chunk_index = fls_chunk_index_from_index( index, &idx );
    if (!(chunk = fls_data.fls_callback_chunks[chunk_index])
            || !(callback = chunk->callbacks[idx].callback))
    {
        unlock_fls_data();
        return STATUS_INVALID_PARAMETER;
    }

    unlock_fls_data();
    locked = lock_fls_index( chunk, idx, TRUE );        /* waits for callbacks that are running */
    lock_fls_data();
    if (chunk->callbacks[idx].callback != callback)     /* somebody else was faster */
    {
        unlock_fls_data();
        unlock_fls_index( chunk, idx, TRUE, locked );
        return STATUS_INVALID_PARAMETER;
    }

    for (entry = fls_data.fls_list_head.Flink; entry != &fls_data.fls_list_head; entry = entry->Flink)
    {
        TEB_FLS_DATA *fls = CONTAINING_RECORD(entry, TEB_FLS_DATA, fls_list_entry);

        if (fls->fls_data_chunks[chunk_index] && fls->fls_data_chunks[chunk_index][idx + 1])
        {
            if (callback != (void *)~(ULONG_PTR)0)
            {
                struct fls_entry *whole = CONTAINING_RECORD( fls, struct fls_entry, data );
                void *data = fls->fls_data_chunks[chunk_index][idx + 1];

                TRACE_(relay)("Calling FLS callback %p, arg %p.\n", callback, data);

                whole->busy++;
                unlock_fls_data();
                callback( data );
                lock_fls_data();
                if (!--whole->busy) RtlWakeAddressAll( &whole->busy );
            }
            fls->fls_data_chunks[chunk_index][idx + 1] = NULL;
        }
    }

    --chunk->count;
    chunk->callbacks[idx].callback = NULL;

    unlock_fls_data();
    unlock_fls_index( chunk, idx, TRUE, locked );
    return STATUS_SUCCESS;
}


/***********************************************************************
 *              RtlFlsSetValue (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH RtlFlsSetValue( ULONG index, void *data )
{
    unsigned int chunk_index, idx;
    TEB_FLS_DATA *fls;

    if (!index || index >= MAX_FLS_DATA_COUNT)
        return STATUS_INVALID_PARAMETER;

    if (!(fls = NtCurrentTeb()->FlsSlots)
            && !(NtCurrentTeb()->FlsSlots = fls = fls_alloc_data()))
        return STATUS_NO_MEMORY;

    chunk_index = fls_chunk_index_from_index( index, &idx );

    if (!fls->fls_data_chunks[chunk_index] &&
            !(fls->fls_data_chunks[chunk_index] = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY,
            (fls_chunk_size( chunk_index ) + 1) * sizeof(*fls->fls_data_chunks[chunk_index]) )))
        return STATUS_NO_MEMORY;

    fls->fls_data_chunks[chunk_index][idx + 1] = data;

    return STATUS_SUCCESS;
}


/***********************************************************************
 *              RtlFlsGetValue (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH RtlFlsGetValue( ULONG index, void **data )
{
    unsigned int chunk_index, idx;
    TEB_FLS_DATA *fls;

    if (!index || index >= MAX_FLS_DATA_COUNT || !(fls = NtCurrentTeb()->FlsSlots))
        return STATUS_INVALID_PARAMETER;

    chunk_index = fls_chunk_index_from_index( index, &idx );

    *data = fls->fls_data_chunks[chunk_index] ? fls->fls_data_chunks[chunk_index][idx + 1] : NULL;
    return STATUS_SUCCESS;
}


/***********************************************************************
 *              RtlProcessFlsData (NTDLL.@)
 */
void WINAPI DECLSPEC_HOTPATCH RtlProcessFlsData( void *teb_fls_data, ULONG flags )
{
    TEB_FLS_DATA *fls = teb_fls_data;
    unsigned int i, index;

    TRACE_(thread)( "teb_fls_data %p, flags %#lx.\n", teb_fls_data, flags );

    if (flags & ~3)
        FIXME_(thread)( "Unknown flags %#lx.\n", flags );

    if (!fls)
        return;

    if (flags & 1)
    {
        struct fls_entry *whole = CONTAINING_RECORD( fls, struct fls_entry, data );
        LONG busy;

        for (i = 0; i < ARRAY_SIZE(fls->fls_data_chunks); ++i)
        {
            FLS_INFO_CHUNK *chunk = fls_data.fls_callback_chunks[i];

            if (!fls->fls_data_chunks[i] || !chunk || !chunk->count)
                continue;

            for (index = 0; index < fls_chunk_size( i ); ++index)
            {
                PFLS_CALLBACK_FUNCTION callback;
                BOOL locked;
                void *data;

                if (!fls->fls_data_chunks[i][index + 1])
                    continue;

                locked = lock_fls_index( chunk, index, FALSE );
                callback = chunk->callbacks[index].callback;
                data = fls->fls_data_chunks[i][index + 1];      /* nothing any more when RtlFlsFree was faster */
                if (data && callback && callback != (void *)~(ULONG_PTR)0)
                {
                    TRACE_(relay)("Calling FLS callback %p, arg %p.\n", callback, data);

                    callback( data );
                }
                fls->fls_data_chunks[i][index + 1] = NULL;
                unlock_fls_index( chunk, index, FALSE, locked );
            }
        }
        lock_fls_data();
        while ((busy = whole->busy) && !RtlDllShutdownInProgress())
        {
            unlock_fls_data();
            RtlWaitOnAddress( &whole->busy, &busy, sizeof(busy), NULL );
            lock_fls_data();
        }
        /* Not using RemoveEntryList() as Windows does not zero list entry here. */
        fls->fls_list_entry.Flink->Blink = fls->fls_list_entry.Blink;
        fls->fls_list_entry.Blink->Flink = fls->fls_list_entry.Flink;
        unlock_fls_data();
    }

    if (flags & 2)
    {
        for (i = 0; i < ARRAY_SIZE(fls->fls_data_chunks); ++i)
            RtlFreeHeap( GetProcessHeap(), 0, fls->fls_data_chunks[i] );

        RtlFreeHeap( GetProcessHeap(), 0, fls );
    }
}
