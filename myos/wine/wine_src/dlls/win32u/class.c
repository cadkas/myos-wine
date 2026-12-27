/*
 * Window classes functions
 *
 * Copyright 1993, 1996, 2003 Alexandre Julliard
 * Copyright 1995 Martin von Loewis
 * Copyright 1998 Juergen Schmied (jsch)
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

#if 0
#pragma makedep unix
#endif

#include <pthread.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#include "win32u_private.h"
#include "ntuser_private.h"
#include "wine/server.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(class);

/* MyOS: direct serial output for debugging */
extern int myos_print(const char *str);
extern int __cdecl myos_win32u_server_uses_wineserver(void);
extern int myos_win32u_class_defaults_fast( atom_t atom, unsigned __int64 hbr_background,
                                            unsigned __int64 hcursor, unsigned __int64 hicon,
                                            unsigned __int64 hicon_sm );
extern int myos_win32u_mirror_class_fast( int local, atom_t atom, unsigned int style,
                                          mod_handle_t instance, client_ptr_t client_ptr,
                                          short int cls_extra, short int win_extra,
                                          data_size_t name_offset,
                                          const void *name, data_size_t name_len );
#ifndef MYOS_WINE_HOTPATH_DEBUG
#define MYOS_WINE_HOTPATH_DEBUG 0
#endif
#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif
static void class_dbg(const char *msg)
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT) myos_print(msg);
}
static void class_hotpath_dbg(const char *msg)
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && MYOS_WINE_HOTPATH_DEBUG) myos_print(msg);
}
#define WINE_STARTUP_LOG_COMPONENT "WIN32U"
#include "startup_log.h"
WINE_DECLARE_DEBUG_CHANNEL(win);

SYSTEM_BASIC_INFORMATION system_info;

#define MAX_ATOM_LEN  255
#define IS_INTATOM(x) (((ULONG_PTR)(x) >> 16) == 0)

#define INITIAL_WINPROCS 4096
#define MAX_DYNAMIC_WINPROCS 0x10000
#define WINPROC_PROC16  ((void *)1)  /* placeholder for 16-bit window procs */

typedef struct tagCLASS
{
    struct list  entry;         /* Entry in class list */
    BOOL         local;         /* Local class? */
    WNDPROC      winproc;       /* Window procedure */
    struct dce  *dce;           /* Opaque pointer to class DCE */
    HICON        hIcon;         /* Default icon */
    HICON        hIconSm;       /* Default small icon */
    HICON        hIconSmIntern; /* Internal small icon, derived from hIcon */
    HCURSOR      hCursor;       /* Default cursor */
    HBRUSH       hbrBackground; /* Default background */
    struct client_menu_name menu_name; /* Default menu name */
    const shared_object_t *shared; /* class object in session shared memory */
} CLASS;

/* Built-in class descriptor */
struct builtin_class_descr
{
    const char *name;    /* class name */
    UINT       style;    /* class style */
    INT        extra;     /* window extra bytes */
    ULONG_PTR  cursor;    /* cursor id */
    HBRUSH     brush;     /* brush or system color */
    enum ntuser_client_procs proc;
};

typedef struct tagWINDOWPROC
{
    WNDPROC  procA;    /* ANSI window proc */
    WNDPROC  procW;    /* Unicode window proc */
} WINDOWPROC;

static WINDOWPROC *winproc_array;
static UINT winproc_capacity;
static UINT winproc_used = NTUSER_NB_PROCS;
static pthread_mutex_t winproc_lock = PTHREAD_MUTEX_INITIALIZER;

static struct list class_list = LIST_INIT( class_list );

HINSTANCE user32_module = 0;

static BOOL ensure_winproc_capacity( UINT needed )
{
    UINT new_capacity;
    WINDOWPROC *new_array;

    if (winproc_capacity >= needed) return TRUE;
    if (needed > MAX_DYNAMIC_WINPROCS) return FALSE;
    new_capacity = winproc_capacity ? winproc_capacity : INITIAL_WINPROCS;
    while (new_capacity < needed)
    {
        if (new_capacity >= MAX_DYNAMIC_WINPROCS) return FALSE;
        new_capacity *= 2;
        if (new_capacity > MAX_DYNAMIC_WINPROCS) new_capacity = MAX_DYNAMIC_WINPROCS;
    }
    new_array = realloc( winproc_array, (size_t)new_capacity * sizeof(*new_array) );
    if (!new_array) return FALSE;
    memset( new_array + winproc_capacity, 0,
            (size_t)(new_capacity - winproc_capacity) * sizeof(*new_array) );
    winproc_array = new_array;
    winproc_capacity = new_capacity;
    return TRUE;
}

/* find an existing winproc for a given function and type */
/* FIXME: probably should do something more clever than a linear search */
static WINDOWPROC *find_winproc( WNDPROC func, BOOL ansi )
{
    unsigned int i;

    if (!ensure_winproc_capacity( winproc_used )) return NULL;
    for (i = 0; i < NTUSER_NB_PROCS; i++)
    {
        /* match either proc, some apps confuse A and W */
        if (winproc_array[i].procA != func && winproc_array[i].procW != func) continue;
        return &winproc_array[i];
    }
    for ( ; i < winproc_used; i++)
    {
        if (ansi && winproc_array[i].procA != func) continue;
        if (!ansi && winproc_array[i].procW != func) continue;
        return &winproc_array[i];
    }
    return NULL;
}

/* return the window proc for a given handle, or NULL for an invalid handle,
 * or WINPROC_PROC16 for a handle to a 16-bit proc. */
static WINDOWPROC *get_winproc_ptr( WNDPROC handle )
{
    UINT index = LOWORD(handle);
    if ((ULONG_PTR)handle >> 16 != WINPROC_HANDLE) return NULL;
    if (index >= MAX_DYNAMIC_WINPROCS) return WINPROC_PROC16;
    if (index >= winproc_used) return NULL;
    if (!ensure_winproc_capacity( winproc_used )) return NULL;
    return &winproc_array[index];
}

/* create a handle for a given window proc */
static inline WNDPROC proc_to_handle( WINDOWPROC *proc )
{
    return (WNDPROC)(ULONG_PTR)((proc - winproc_array) | (WINPROC_HANDLE << 16));
}

/* allocate and initialize a new winproc */
static inline WINDOWPROC *alloc_winproc_ptr( WNDPROC func, BOOL ansi )
{
    WINDOWPROC *proc;

    /* check if the function is already a win proc */
    if (!func) return NULL;
    if ((proc = get_winproc_ptr( func ))) return proc;

    pthread_mutex_lock( &winproc_lock );

    /* check if we already have a winproc for that function */
    if (!(proc = find_winproc( func, ansi )))
    {
        if (ensure_winproc_capacity( winproc_used + 1 ))
        {
            proc = &winproc_array[winproc_used++];
            if (ansi) proc->procA = func;
            else proc->procW = func;
            TRACE_(win)( "allocated %p for %c %p (%d/%d used)\n",
                         proc_to_handle(proc), ansi ? 'A' : 'W', func,
                         winproc_used, winproc_capacity );
        }
        else WARN_(win)( "too many winprocs, cannot allocate one for %p\n", func );
    }
    else TRACE_(win)( "reusing %p for %p\n", proc_to_handle(proc), func );

    pthread_mutex_unlock( &winproc_lock );
    return proc;
}

/**********************************************************************
 *	     alloc_winproc
 *
 * Allocate a window procedure for a window or class.
 *
 * Note that allocated winprocs are never freed; the idea is that even if an app creates a
 * lot of windows, it will usually only have a limited number of window procedures, so the
 * array won't grow too large, and this way we avoid the need to track allocations per window.
 */
WNDPROC alloc_winproc( WNDPROC func, BOOL ansi )
{
    WINDOWPROC *proc;

    if (!(proc = alloc_winproc_ptr( func, ansi ))) return func;
    if (proc == WINPROC_PROC16) return func;
    return proc_to_handle( proc );
}

/* Get a window procedure pointer that can be passed to the Windows program. */
WNDPROC get_winproc( WNDPROC proc, BOOL ansi )
{
    WINDOWPROC *ptr = get_winproc_ptr( proc );

    if (!ptr || ptr == WINPROC_PROC16) return proc;
    if (ansi)
    {
        if (ptr->procA) return ptr->procA;
        return proc;
    }
    else
    {
        if (ptr->procW) return ptr->procW;
        return proc;
    }
}

/* Return the window procedure type, or the default value if not a winproc handle. */
BOOL is_winproc_unicode( WNDPROC proc, BOOL def_val )
{
    WINDOWPROC *ptr = get_winproc_ptr( proc );

    if (!ptr) return def_val;
    if (ptr == WINPROC_PROC16) return FALSE;  /* 16-bit is always A */
    if (ptr->procA && ptr->procW) return def_val;  /* can be both */
    return ptr->procW != NULL;
}

void get_winproc_params( struct win_proc_params *params, BOOL fixup_ansi_dst )
{
    WINDOWPROC *proc = get_winproc_ptr( params->func );

    if (!proc)
    {
        params->procW = params->procA = NULL;
    }
    else if (proc == WINPROC_PROC16)
    {
        params->procW = params->procA = WINPROC_PROC16;
    }
    else
    {
        params->procA = proc->procA;
        params->procW = proc->procW;

        if (fixup_ansi_dst)
        {
            if (params->ansi)
            {
                if (params->procA) params->ansi_dst = TRUE;
                else if (params->procW) params->ansi_dst = FALSE;
            }
            else
            {
                if (params->procW) params->ansi_dst = FALSE;
                else if (params->procA) params->ansi_dst = TRUE;
            }
        }
    }

    if (!params->procA) params->procA = params->func;
    if (!params->procW) params->procW = params->func;
}

DLGPROC get_dialog_proc( DLGPROC ret, BOOL ansi )
{
    WINDOWPROC *proc;

    if (!(proc = get_winproc_ptr( (WNDPROC)ret ))) return ret;
    if (proc == WINPROC_PROC16) return WINPROC_PROC16;
    return (DLGPROC)(ansi ? proc->procA : proc->procW);
}

static void init_user(void)
{
    DbgPrint("[WIN32U] init_user enter\n");
    wine_startup_log_event("init_user enter");
    NtQuerySystemInformation( SystemBasicInformation, &system_info, sizeof(system_info), NULL );
    wine_startup_log_event("init_user NtQuerySystemInformation done");

    init_startup_info();
    wine_startup_log_event("init_user startup_info done");
    shared_session_init();
    wine_startup_log_event("init_user shared_session_init done");
    DbgPrint("[WIN32U] init_user gdi_init begin\n");
    gdi_init();
    wine_startup_log_event("init_user gdi_init done");
    DbgPrint("[WIN32U] init_user gdi_init done\n");
    DbgPrint("[WIN32U] init_user sysparams_init begin\n");
    sysparams_init();
    wine_startup_log_event("init_user sysparams_init done");
    DbgPrint("[WIN32U] init_user sysparams_init done\n");
    DbgPrint("[WIN32U] init_user winstation_init begin\n");
    winstation_init();
    wine_startup_log_event("init_user winstation_init done");
    DbgPrint("[WIN32U] init_user winstation_init done\n");
    DbgPrint("[WIN32U] init_user register_desktop_class begin\n");
    register_desktop_class();
    wine_startup_log_event("init_user register_desktop_class done");
    DbgPrint("[WIN32U] init_user register_desktop_class done\n");
    DbgPrint("[WIN32U] init_user done gdi_shared=%p gran=%u\n",
             NtCurrentTeb()->Peb->GdiSharedHandleTable, system_info.AllocationGranularity );
    wine_startup_log_event("init_user leave");
}

/***********************************************************************
 *	     NtUserInitializeClientPfnArrays   (win32u.@)
 */
NTSTATUS WINAPI NtUserInitializeClientPfnArrays( const ntuser_client_func_ptr *client_procsA,
                                                 const ntuser_client_func_ptr *client_procsW,
                                                 const ntuser_client_func_ptr *client_workers,
                                                 HINSTANCE user_module )
{
    static pthread_once_t init_once = PTHREAD_ONCE_INIT;
    UINT i;

    if (!ensure_winproc_capacity( NTUSER_NB_PROCS )) return STATUS_NO_MEMORY;
    for (i = 0; i < NTUSER_NB_PROCS; i++)
    {
        winproc_array[i].procA = client_procsA[i][0];
        winproc_array[i].procW = client_procsW[i][0];
    }
    user32_module = user_module;

    pthread_once( &init_once, init_user );
    return STATUS_SUCCESS;
}

/***********************************************************************
 *           get_int_atom_value
 */
static ATOM get_int_atom_value( UNICODE_STRING *name )
{
    const WCHAR *ptr = name->Buffer;
    const WCHAR *end = ptr + name->Length / sizeof(WCHAR);
    UINT ret = 0;

    if (IS_INTRESOURCE(ptr)) return LOWORD(ptr);

    if (*ptr++ != '#') return 0;
    while (ptr < end)
    {
        if (*ptr < '0' || *ptr > '9') return 0;
        ret = ret * 10 + *ptr++ - '0';
        if (ret >= MAXINTATOM) return 0;
    }
    return ret;
}

atom_t wine_server_add_atom( void *req, UNICODE_STRING *str )
{
    atom_t atom;
    if (!(atom = get_int_atom_value( str ))) wine_server_add_data( req, str->Buffer, str->Length );
    return atom;
}

BOOL is_desktop_class( UNICODE_STRING *name )
{
    static const WCHAR desktopW[] = {'#','3','2','7','6','9'};
    return name->Length == sizeof(desktopW) && !wcsnicmp( name->Buffer, desktopW, ARRAY_SIZE(desktopW) );
}

BOOL is_message_class( UNICODE_STRING *name )
{
    static const WCHAR messageW[] = {'M','e','s','s','a','g','e'};
    return name->Length == sizeof(messageW) && !wcsnicmp( name->Buffer, messageW, ARRAY_SIZE(messageW) );
}

static unsigned int is_integral_atom( const WCHAR *atomstr, ULONG len, RTL_ATOM *ret_atom )
{
    RTL_ATOM atom;

    if ((ULONG_PTR)atomstr >> 16)
    {
        const WCHAR* ptr = atomstr;
        if (!len) return STATUS_OBJECT_NAME_INVALID;

        if (*ptr++ == '#')
        {
            atom = 0;
            while (ptr < atomstr + len && *ptr >= '0' && *ptr <= '9')
            {
                atom = atom * 10 + *ptr++ - '0';
            }
            if (ptr > atomstr + 1 && ptr == atomstr + len) goto done;
        }
        if (len > MAX_ATOM_LEN) return STATUS_INVALID_PARAMETER;
        return STATUS_MORE_ENTRIES;
    }
    else if ((atom = LOWORD( atomstr )) >= MAXINTATOM) return STATUS_INVALID_PARAMETER;
done:
    if (atom >= MAXINTATOM) atom = 0;
    if (!(*ret_atom = atom)) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static ULONG integral_atom_name( WCHAR *buffer, ULONG len, RTL_ATOM atom )
{
    char tmp[16];
    int ret = snprintf( tmp, sizeof(tmp), "#%u", atom );

    len /= sizeof(WCHAR);
    if (len)
    {
        if (len <= ret) ret = len - 1;
        ascii_to_unicode( buffer, tmp, ret );
        buffer[ret] = 0;
    }
    return ret * sizeof(WCHAR);
}

/***********************************************************************
 *           get_class_ptr
 */
static CLASS *get_class_ptr( HWND hwnd, BOOL write_access )
{
    WND *ptr = get_win_ptr( hwnd );

    if (ptr)
    {
        if (ptr != WND_OTHER_PROCESS && ptr != WND_DESKTOP) return ptr->class;
        if (!write_access) return OBJ_OTHER_PROCESS;

        /* modifying classes in other processes is not allowed */
        if (ptr == WND_DESKTOP || is_window( hwnd ))
        {
            RtlSetLastWin32Error( ERROR_ACCESS_DENIED );
            return NULL;
        }
    }
    RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
    return NULL;
}

static NTSTATUS get_shared_class( CLASS *class, struct object_lock *lock, const class_shm_t **class_shm )
{
    const shared_object_t *object;

    TRACE( "class %p, lock %p, class_shm %p\n", class, lock, class_shm );

    if (!(object = class->shared)) return STATUS_INVALID_HANDLE;

    if (!lock->id || !shared_object_release_seqlock( object, lock->seq ))
    {
        shared_object_acquire_seqlock( object, &lock->seq );
        *class_shm = &object->shm.class;
        lock->id = object->id;
        return STATUS_PENDING;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS get_shared_window_class( HWND hwnd, struct object_lock *lock, const class_shm_t **class_shm )
{
    const shared_object_t *object;

    TRACE( "hwnd %p, lock %p, class_shm %p\n", hwnd, lock, class_shm );

    if (lock->id) object = CONTAINING_RECORD( *class_shm, shared_object_t, shm.class );
    else
    {
        struct obj_locator locator = get_window_class_locator( hwnd );
        object = find_shared_session_object( locator.id, locator.offset );
        if (!object) return STATUS_INVALID_HANDLE;
    }

    if (!lock->id || !shared_object_release_seqlock( object, lock->seq ))
    {
        shared_object_acquire_seqlock( object, &lock->seq );
        *class_shm = &object->shm.class;
        lock->id = object->id;
        return STATUS_PENDING;
    }

    return STATUS_SUCCESS;
}

/***********************************************************************
 *           release_class_ptr
 */
static void release_class_ptr( CLASS *ptr )
{
    user_unlock();
}

static BOOL class_name_matches( CLASS *class, UNICODE_STRING *name )
{
    /* class name is safe to read without shared object locking as it is constant */
    const WCHAR *class_name = (WCHAR *)class->shared->shm.class.name;
    UINT len = class->shared->shm.class.name_len;
    return name->Length == len && !wcsnicmp( class_name, name->Buffer, len / sizeof(WCHAR) );
}

static UINT_PTR get_class_instance( CLASS *class )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const class_shm_t *class_shm;
    UINT_PTR instance = 0;
    NTSTATUS status;
    int spins = 0;

    while ((status = get_shared_class( class, &lock, &class_shm )) == STATUS_PENDING)
    {
        instance = class_shm->instance;
        /* The shared-object seqlock should stabilize within a couple of reads.
         * If it never does (a bad/stale class object whose seqlock keeps
         * reporting a change), bail with the last value instead of spinning
         * forever — otherwise looking up one wedged class in the list hangs the
         * whole app (find_class iterates every class).  Mirrors the bounded
         * spin already present in shared_object_acquire_seqlock(). */
        if (++spins > 100000) { status = STATUS_SUCCESS; break; }
    }
    if (status) return 0;
    return instance;
}

static CLASS *find_class( HINSTANCE module, UNICODE_STRING *name )
{
    ULONG_PTR instance = (UINT_PTR)module;
    CLASS *class;
    int is_win16;

    user_lock();
    LIST_FOR_EACH_ENTRY( class, &class_list, CLASS, entry )
    {
        UINT_PTR class_instance = get_class_instance( class );
        if (!class_name_matches( class, name )) continue;
        is_win16 = !(class_instance >> 16);
        if (!instance || !class->local || class_instance == instance ||
            (!is_win16 && ((class_instance & ~0xffff) == (instance & ~0xffff))))
        {
            TRACE( "%s %lx -> %p\n", debugstr_us(name), instance, class );
            return class;
        }
    }
    user_unlock();
    return NULL;
}

CLASS *find_registered_class( HINSTANCE module, UNICODE_STRING *name )
{
    return find_class( module, name );
}

/***********************************************************************
 *           get_class_winproc
 */
WNDPROC get_class_winproc( CLASS *class )
{
    return class->winproc;
}

/***********************************************************************
 *           get_class_dce
 */
struct dce *get_class_dce( CLASS *class )
{
    return class->dce;
}

/***********************************************************************
 *           set_class_dce
 */
struct dce *set_class_dce( CLASS *class, struct dce *dce )
{
    if (class->dce) return class->dce;  /* already set, don't change it */
    class->dce = dce;
    return dce;
}

/***********************************************************************
 *	     NtUserRegisterClassExWOW   (win32u.@)
 */
ATOM WINAPI NtUserRegisterClassExWOW( const WNDCLASSEXW *wc, UNICODE_STRING *name, UNICODE_STRING *version,
                                      struct client_menu_name *client_menu_name, DWORD fnid,
                                      DWORD flags, DWORD *wow )
{
    const BOOL is_builtin = fnid, ansi = flags;
    const shared_object_t *shared;
    struct obj_locator locator;
    HINSTANCE instance;
    WNDCLASSEXW wc_copy;
    HICON sm_icon = 0;
    CLASS *class;
    ATOM atom;
    BOOL ret;

    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW enter");

    /* create the desktop window to trigger builtin class registration */
    if (!is_builtin) get_desktop_window();
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW desktop ready");

    __TRY
    {
        wc_copy = *wc;
    }
    __EXCEPT_PAGE_FAULT
    {
        class_dbg("[CLASS] FAIL: invalid WNDCLASSEXW pointer\n");
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return 0;
    }
    __ENDTRY
    wc = &wc_copy;

    if (wc->cbSize != sizeof(*wc) || wc->cbClsExtra < 0 || wc->cbWndExtra < 0 ||
        (!is_builtin && user32_module && wc->hInstance == user32_module))  /* we can't register a class for user32 */
    {
         {
             char _buf[180];
             snprintf(_buf, sizeof(_buf), "[CLASS] FAIL: cbSize=%u exp=%u clsX=%d wndX=%d hI=%p u32=%p bi=%d\n",
                      (unsigned)wc->cbSize, (unsigned)sizeof(*wc), wc->cbClsExtra, wc->cbWndExtra,
                      wc->hInstance, user32_module, (int)is_builtin);
             class_dbg(_buf);
         }
         RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
         return 0;
    }
    if (!(instance = wc->hInstance)) instance = NtCurrentTeb()->Peb->ImageBaseAddress;

    TRACE( "name=%s hinst=%p style=0x%x clExtr=0x%x winExtr=0x%x\n",
           debugstr_us(name), instance, wc->style, wc->cbClsExtra, wc->cbWndExtra );

    /* Fix the extra bytes value */

    if (wc->cbClsExtra > 40)  /* Extra bytes are limited to 40 in Win32 */
        WARN( "Class extra bytes %d is > 40\n", wc->cbClsExtra);
    if (wc->cbWndExtra > 40)  /* Extra bytes are limited to 40 in Win32 */
        WARN("Win extra bytes %d is > 40\n", wc->cbWndExtra );

    if (!(class = calloc( 1, sizeof(*class) ))) return 0;
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW class allocated");

    class->local      = !is_builtin && !(wc->style & CS_GLOBALCLASS);

    /* Other non-null values must be set by caller */
    if (wc->hIcon && !wc->hIconSm)
        sm_icon = CopyImage( wc->hIcon, IMAGE_ICON,
                             get_system_metrics( SM_CXSMICON ),
                             get_system_metrics( SM_CYSMICON ),
                             LR_COPYFROMRESOURCE );
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW icon copied");

    user_lock();
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW user_lock acquired");
    SERVER_START_REQ( create_class )
    {
        req->local      = class->local;
        req->style      = wc->style;
        req->instance   = wine_server_client_ptr( instance );
        req->cls_extra  = wc->cbClsExtra;
        req->win_extra  = wc->cbWndExtra;
        req->client_ptr = wine_server_client_ptr( class );
        req->atom       = wine_server_add_atom( req, name );
        req->name_offset = version ? version->Length / sizeof(WCHAR) : 0;
        ret = !wine_server_call_err( req );
        locator = reply->locator;
        atom = reply->atom;
    }
    SERVER_END_REQ;
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW create_class returned");
    if (!ret) {
        class_dbg("[CLASS] server call FAILED\n");
        goto failed;
    }

    {
        char _buf[120];
        snprintf(_buf, sizeof(_buf), "[CLASS] server OK atom=%d loc.id=%d loc.off=%u\n",
                 (int)atom, (int)locator.id, (unsigned)locator.offset);
        class_hotpath_dbg(_buf);
    }

    if (!(shared = find_shared_session_object( locator.id, locator.offset )))
    {
        class_dbg("[CLASS] find_shared_session_object FAILED\n");
        ERR( "Failed to get shared session object for window class\n" );
        SERVER_START_REQ( destroy_class )
        {
            req->instance = wine_server_client_ptr( instance );
            wine_server_add_data( req, name->Buffer, name->Length );
            wine_server_call( req );
        }
        SERVER_END_REQ;

        goto failed;
    }
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW shared object found");

    if (myos_win32u_server_uses_wineserver())
    {
        NTSTATUS mirror_status;

        mirror_status = myos_win32u_mirror_class_fast( class->local, atom, wc->style,
                                                       wine_server_client_ptr( instance ),
                                                       wine_server_client_ptr( class ),
                                                       wc->cbClsExtra, wc->cbWndExtra,
                                                       version ? version->Length / sizeof(WCHAR) : 0,
                                                       name->Buffer, name->Length );
        if (mirror_status)
        {
            char _buf[144];
            snprintf(_buf, sizeof(_buf), "[CLASS] native mirror FAILED status=0x%x atom=%u\n",
                     (unsigned int)mirror_status, (unsigned int)atom);
            class_dbg(_buf);
        }
    }

    if (class->local) list_add_head( &class_list, &class->entry );
    else list_add_tail( &class_list, &class->entry );

    TRACE( "name=%s->%s atom=%04x wndproc=%p hinst=%p bg=%p style=%08x clsExt=%d winExt=%d class=%p\n",
           debugstr_w(wc->lpszClassName), debugstr_us(name), atom,
           wc->lpfnWndProc ? wc->lpfnWndProc : BUILTIN_WINPROC( NTUSER_WNDPROC_DEFWND ), instance,
           wc->hbrBackground, wc->style, wc->cbClsExtra, wc->cbWndExtra, class );

    class->hIcon         = wc->hIcon;
    class->hIconSm       = wc->hIconSm;
    class->hIconSmIntern = sm_icon;
    class->hCursor       = wc->hCursor;
    class->hbrBackground = wc->hbrBackground;
    /* MyOS: Wine's create_class request has no icon/cursor/brush fields, and
     * win32srv only learns them through set_class_info (which needs a window).
     * Publish the defaults now so other processes can read them via
     * GetClassLongPtr (CrossProcessWindow_Class* in WWTEST). */
    if (!myos_win32u_server_uses_wineserver() &&
        (wc->hIcon || wc->hIconSm || sm_icon || wc->hCursor || wc->hbrBackground))
        myos_win32u_class_defaults_fast( atom, (ULONG_PTR)wc->hbrBackground, (ULONG_PTR)wc->hCursor,
                                         (ULONG_PTR)wc->hIcon,
                                         (ULONG_PTR)(wc->hIconSm ? wc->hIconSm : sm_icon) );
    class->winproc       = alloc_winproc( wc->lpfnWndProc ? wc->lpfnWndProc :
                                          BUILTIN_WINPROC( NTUSER_WNDPROC_DEFWND ), ansi );
    if (atom == 32768 || wc->lpfnWndProc == BUILTIN_WINPROC( NTUSER_WNDPROC_MENU ))
    {
        char _buf[160];
        snprintf(_buf, sizeof(_buf),
                 "[CLASS-MENU] atom=%u class=%p lpfn=%p stored_winproc=%p ansi=%d\n",
                 (unsigned)atom, class, wc->lpfnWndProc, class->winproc, ansi);
        class_hotpath_dbg(_buf);
    }
    if (client_menu_name) class->menu_name = *client_menu_name;
    class->shared        = shared;
    release_class_ptr( class );
    if (!is_builtin) wine_startup_log_event("NtUserRegisterClassExWOW leave");
    return atom;

failed:
    user_unlock();
    if (sm_icon) NtUserDestroyCursor( sm_icon, 0 );
    free( class );
    return 0;

}

/***********************************************************************
 *	     NtUserUnregisterClass   (win32u.@)
 */
BOOL WINAPI NtUserUnregisterClass( UNICODE_STRING *name, HINSTANCE instance,
                                   struct client_menu_name *client_menu_name )
{
    struct list drawables = LIST_INIT( drawables );
    CLASS *class = NULL;

    /* create the desktop window to trigger builtin class registration */
    get_desktop_window();

    user_lock();

    SERVER_START_REQ( destroy_class )
    {
        req->instance = wine_server_client_ptr( instance );
        req->atom     = wine_server_add_atom( req, name );
        if (!wine_server_call_err( req )) class = wine_server_get_ptr( reply->client_ptr );
    }
    SERVER_END_REQ;
    if (!class)
    {
        user_unlock();
        return FALSE;
    }

    TRACE( "%p\n", class );

    if (class->dce) free_dce( class->dce, 0, &drawables );
    list_remove( &class->entry );
    if (class->hbrBackground > (HBRUSH)(COLOR_GRADIENTINACTIVECAPTION + 1))
        NtGdiDeleteObjectApp( class->hbrBackground );
    *client_menu_name = class->menu_name;
    if (class->hIconSmIntern) NtUserDestroyCursor( class->hIconSmIntern, 0 );
    free( class );
    user_unlock();

    release_opengl_drawables( &drawables );
    return TRUE;
}

/***********************************************************************
 *	     NtUserGetClassInfo   (win32u.@)
 */
ATOM WINAPI NtUserGetClassInfoEx( HINSTANCE instance, UNICODE_STRING *name, WNDCLASSEXW *wc,
                                  struct client_menu_name *menu_name, BOOL ansi )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const class_shm_t *class_shm;
    NTSTATUS status;
    CLASS *class;
    ATOM atom = 0;

    /* create the desktop window to trigger builtin class registration */
    if (!is_desktop_class( name ) && !is_message_class( name )) get_desktop_window();

    if (!(class = find_class( instance, name ))) return 0;

    while ((status = get_shared_class( class, &lock, &class_shm )) == STATUS_PENDING)
    {
        if (wc)
        {
            wc->style         = class_shm->style;
            wc->lpfnWndProc   = get_winproc( class->winproc, ansi );
            wc->cbClsExtra    = class_shm->cls_extra;
            wc->cbWndExtra    = class_shm->win_extra;
            wc->hInstance     = (instance == user32_module) ? 0 : instance;
            wc->hIcon         = class->hIcon;
            wc->hIconSm       = class->hIconSm ? class->hIconSm : class->hIconSmIntern;
            wc->hCursor       = class->hCursor;
            wc->hbrBackground = class->hbrBackground;
            wc->lpszMenuName  = ansi ? (const WCHAR *)class->menu_name.nameA : class->menu_name.nameW;
            wc->lpszClassName = name->Buffer;
        }
        atom = class_shm->atom;
    }
    if (status) return 0;

    if (menu_name) *menu_name = class->menu_name;
    release_class_ptr( class );
    return atom;
}

/***********************************************************************
 *	     NtUserGetAtomName   (win32u.@)
 */
ULONG WINAPI NtUserGetAtomName( ATOM atom, UNICODE_STRING *name )
{
    WCHAR buffer[MAX_ATOM_LEN];
    UINT size = 0;

    if (atom < MAXINTATOM)
    {
        if (!atom)
        {
            set_ntstatus( STATUS_INVALID_PARAMETER );
            return 0;
        }

        size = integral_atom_name( buffer, sizeof(buffer), atom );
    }
    else
    {
        SERVER_START_REQ( get_user_atom_name )
        {
            req->atom = atom;
            wine_server_set_reply( req, buffer, sizeof(buffer) );
            if (!wine_server_call_err( req ))
            {
                size = wine_server_reply_size( reply );
                buffer[size / sizeof(WCHAR)] = 0;
            }
        }
        SERVER_END_REQ;
        if (!size) return 0;
    }

    if (name->MaximumLength < sizeof(WCHAR))
    {
        RtlSetLastWin32Error( ERROR_INSUFFICIENT_BUFFER );
        return 0;
    }

    size = min( size, name->MaximumLength - sizeof(WCHAR) );
    if (size) memcpy( name->Buffer, buffer, size );
    name->Buffer[size / sizeof(WCHAR)] = 0;
    return size / sizeof(WCHAR);
}

/***********************************************************************
 *       NtUserRegisterWindowMessage   (win32u.@)
 */
ATOM WINAPI NtUserRegisterWindowMessage( UNICODE_STRING *name )
{
    unsigned int status;
    RTL_ATOM atom = 0;

    TRACE( "%s\n", debugstr_us(name) );

    if (!name)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return 0;
    }

    status = is_integral_atom( name->Buffer, name->Length / sizeof(WCHAR), &atom );
    if (status == STATUS_MORE_ENTRIES)
    {
        SERVER_START_REQ( add_user_atom )
        {
            wine_server_add_data( req, name->Buffer, name->Length );
            status = wine_server_call( req );
            atom = reply->atom;
        }
        SERVER_END_REQ;
    }

    TRACE( "%s -> %x\n", debugstr_us(name), status == STATUS_SUCCESS ? atom : 0 );
    set_ntstatus( status );
    return atom;
}

/***********************************************************************
 *	     NtUserGetClassName   (win32u.@)
 */
INT WINAPI NtUserGetClassName( HWND hwnd, BOOL real, UNICODE_STRING *name )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const class_shm_t *class_shm;
    WCHAR buffer[MAX_ATOM_LEN];
    NTSTATUS status;
    UINT len = 0;
    int ret;

    TRACE( "%p %x %p\n", hwnd, real, name );

    if (!check_window( hwnd )) return 0;
    if (name->MaximumLength <= sizeof(WCHAR))
    {
        RtlSetLastWin32Error( ERROR_INSUFFICIENT_BUFFER );
        return 0;
    }

    while ((status = get_shared_window_class( hwnd, &lock, &class_shm )) == STATUS_PENDING)
    {
        len = class_shm->name_len - class_shm->name_offset * sizeof(WCHAR);
        if (len) memcpy( buffer, (WCHAR *)class_shm->name + class_shm->name_offset, len );
    }

    ret = min( name->MaximumLength - sizeof(WCHAR), len );
    if (ret) memcpy( name->Buffer, buffer, ret );
    name->Buffer[ret / sizeof(WCHAR)] = 0;
    return ret / sizeof(WCHAR);
}

/* Set class info with the wine server. */
static BOOL set_server_info( HWND hwnd, INT offset, LONG_PTR newval, UINT size, ULONG_PTR *oldval )
{
    BOOL ret;

    SERVER_START_REQ( set_class_info )
    {
        req->window = wine_server_user_handle( hwnd );
        req->offset = offset;
        req->size = size;
        req->new_info = newval;
        ret = !wine_server_call_err( req );
        *oldval = reply->old_info;
    }
    SERVER_END_REQ;
    return ret;
}

static void sync_server_info( HWND hwnd, INT offset, ULONG_PTR value )
{
    ULONG_PTR oldval;

    set_server_info( hwnd, offset, value, sizeof(ULONG_PTR), &oldval );
}

static BOOL set_server_only_class_info( HWND hwnd, INT offset, LONG_PTR newval,
                                        UINT size, ULONG_PTR *oldval )
{
    switch (offset)
    {
    case GCL_STYLE:
    case GCL_CBWNDEXTRA:
    case GCLP_HMODULE:
        return set_server_info( hwnd, offset, newval, size, oldval );
    case GCL_CBCLSEXTRA:
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return FALSE;
    default:
        if (offset >= 0) return set_server_info( hwnd, offset, newval, size, oldval );
        RtlSetLastWin32Error( ERROR_INVALID_INDEX );
        return FALSE;
    }
}

static ULONG_PTR server_class_small_icon( const CLASS *class )
{
    return (ULONG_PTR)(class->hIconSm ? class->hIconSm : class->hIconSmIntern);
}

static ULONG_PTR set_class_long_size( HWND hwnd, INT offset, LONG_PTR newval, UINT size, BOOL ansi )
{
    ULONG_PTR retval = 0;
    HICON small_icon = 0;
    CLASS *class;

    if (!(class = get_class_ptr( hwnd, TRUE )))
    {
        if (!is_current_process_window( hwnd )) return 0;
        set_server_only_class_info( hwnd, offset, newval, size, &retval );
        return retval;
    }

    switch(offset)
    {
    case GCLP_MENUNAME:
        {
            struct client_menu_name *menu_name = (void *)newval;
            struct client_menu_name prev = class->menu_name;
            class->menu_name = *menu_name;
            *menu_name = prev;
            retval = 0;  /* Old value is now meaningless anyway */
            break;
        }
    case GCLP_WNDPROC:
        retval = (ULONG_PTR)get_winproc( class->winproc, ansi );
        class->winproc = alloc_winproc( (WNDPROC)newval, ansi );
        break;
    case GCLP_HBRBACKGROUND:
        retval = (ULONG_PTR)class->hbrBackground;
        class->hbrBackground = (HBRUSH)newval;
        sync_server_info( hwnd, offset, (ULONG_PTR)class->hbrBackground );
        break;
    case GCLP_HCURSOR:
        retval = (ULONG_PTR)class->hCursor;
        class->hCursor = (HCURSOR)newval;
        sync_server_info( hwnd, offset, (ULONG_PTR)class->hCursor );
        break;
    case GCLP_HICON:
        retval = (ULONG_PTR)class->hIcon;
        if (retval == newval)
        {
            sync_server_info( hwnd, GCLP_HICON, (ULONG_PTR)class->hIcon );
            sync_server_info( hwnd, GCLP_HICONSM, server_class_small_icon( class ) );
            break;
        }
        if (newval && !class->hIconSm)
        {
            release_class_ptr( class );

            small_icon = CopyImage( (HICON)newval, IMAGE_ICON,
                                    get_system_metrics( SM_CXSMICON ),
                                    get_system_metrics( SM_CYSMICON ),
                                    LR_COPYFROMRESOURCE );

            if (!(class = get_class_ptr( hwnd, TRUE )))
            {
                NtUserDestroyCursor( small_icon, 0 );
                return 0;
            }
            if (retval != HandleToUlong( class->hIcon ) || class->hIconSm)
            {
                /* someone beat us, restart */
                release_class_ptr( class );
                NtUserDestroyCursor( small_icon, 0 );
                return set_class_long_size( hwnd, offset, newval, size, ansi );
            }
        }
        if (class->hIconSmIntern) NtUserDestroyCursor( class->hIconSmIntern, 0 );
        class->hIcon = (HICON)newval;
        class->hIconSmIntern = small_icon;
        sync_server_info( hwnd, GCLP_HICON, (ULONG_PTR)class->hIcon );
        sync_server_info( hwnd, GCLP_HICONSM, server_class_small_icon( class ) );
        break;
    case GCLP_HICONSM:
        retval = (ULONG_PTR)class->hIconSm;
        if (retval == newval)
        {
            sync_server_info( hwnd, GCLP_HICONSM, server_class_small_icon( class ) );
            break;
        }
        if (retval && !newval && class->hIcon)
        {
            HICON icon = class->hIcon;
            release_class_ptr( class );

            small_icon = CopyImage( icon, IMAGE_ICON,
                                    get_system_metrics( SM_CXSMICON ),
                                    get_system_metrics( SM_CYSMICON ),
                                    LR_COPYFROMRESOURCE );

            if (!(class = get_class_ptr( hwnd, TRUE )))
            {
                NtUserDestroyCursor( small_icon, 0 );
                return 0;
            }
            if (class->hIcon != icon || !class->hIconSm)
            {
                /* someone beat us, restart */
                release_class_ptr( class );
                NtUserDestroyCursor( small_icon, 0 );
                return set_class_long_size( hwnd, offset, newval, size, ansi );
            }
        }
        if (class->hIconSmIntern) NtUserDestroyCursor( class->hIconSmIntern, 0 );
        class->hIconSm = (HICON)newval;
        class->hIconSmIntern = small_icon;
        sync_server_info( hwnd, GCLP_HICONSM, server_class_small_icon( class ) );
        break;
    case GCL_STYLE:
        if (!set_server_info( hwnd, offset, newval, size, &retval )) break;
        break;
    case GCL_CBWNDEXTRA:
        if (!set_server_info( hwnd, offset, newval, size, &retval )) break;
        break;
    case GCLP_HMODULE:
        if (!set_server_info( hwnd, offset, newval, size, &retval )) break;
        break;
    case GCL_CBCLSEXTRA:  /* cannot change this one */
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        break;
    default:
        if (offset >= 0) set_server_info( hwnd, offset, newval, size, &retval );
        else RtlSetLastWin32Error( ERROR_INVALID_INDEX );
        break;
    }
    release_class_ptr( class );
    return retval;
}

/***********************************************************************
 *	     NtUserSetClassLong   (win32u.@)
 */
DWORD WINAPI NtUserSetClassLong( HWND hwnd, INT offset, LONG newval, BOOL ansi )
{
    return set_class_long_size( hwnd, offset, newval, sizeof(LONG), ansi );
}

/***********************************************************************
 *	     NtUserSetClassLongPtr   (win32u.@)
 */
ULONG_PTR WINAPI NtUserSetClassLongPtr( HWND hwnd, INT offset, LONG_PTR newval, BOOL ansi )
{
    return set_class_long_size( hwnd, offset, newval, sizeof(LONG_PTR), ansi );
}

/***********************************************************************
 *	     NtUserSetClassWord   (win32u.@)
 */
WORD WINAPI NtUserSetClassWord( HWND hwnd, INT offset, WORD newval )
{
    return set_class_long_size( hwnd, offset, newval, sizeof(WORD), TRUE );
}

static ULONG_PTR get_class_long_shm( HWND hwnd, INT offset, UINT size, BOOL ansi )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const class_shm_t *class_shm;
    ULONG_PTR ret = 0;
    BOOL valid = TRUE;
    NTSTATUS status;

    while ((status = get_shared_window_class( hwnd, &lock, &class_shm )) == STATUS_PENDING)
    {
        switch (offset)
        {
        case GCW_ATOM:           ret = class_shm->atom; break;
        case GCL_STYLE:          ret = class_shm->style; break;
        case GCL_CBCLSEXTRA:     ret = class_shm->cls_extra; break;
        case GCL_CBWNDEXTRA:     ret = class_shm->win_extra; break;
        case GCLP_HMODULE:       ret = class_shm->instance; break;
        default:
            valid = offset >= 0 && offset <= (INT)(class_shm->cls_extra - size);
            if (valid) memcpy( &ret, (char *)class_shm->extra + offset, size );
            break;
        }
    }
    if (status)
    {
        RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
        return 0;
    }
    if (!valid)
    {
        WARN( "Invalid window %p offset %d size %u\n", hwnd, offset, size );
        RtlSetLastWin32Error( ERROR_INVALID_INDEX );
        return 0;
    }

    return ret;
}

static ULONG_PTR get_class_long_size( HWND hwnd, INT offset, UINT size, BOOL ansi )
{
    CLASS *class;
    ULONG_PTR retvalue = 0;

    switch (offset)
    {
    case GCLP_HICONSM:
    case GCLP_WNDPROC:
    case GCLP_HICON:
    case GCLP_HCURSOR:
    case GCLP_HBRBACKGROUND:
    case GCLP_MENUNAME:
        break;
    case GCW_ATOM:
        /* MyOS: a class has another number in each program; the server answers with the one our own class of that name has */
        if (!is_current_process_window( hwnd )) break;
        /* fall through */
    default:
        return get_class_long_shm( hwnd, offset, size, ansi );
    }

    if (!(class = get_class_ptr( hwnd, FALSE ))) return 0;

    if (class == OBJ_OTHER_PROCESS)
    {
        SERVER_START_REQ( get_class_info )
        {
            req->window = wine_server_user_handle( hwnd );
            req->offset = offset;
            req->size = size;
            if (!wine_server_call_err( req ))
            {
                switch (offset)
                {
                case GCLP_HBRBACKGROUND:
                case GCLP_HCURSOR:
                case GCLP_HICON:
                case GCLP_HICONSM:
                    retvalue = reply->info;
                    break;
                case GCLP_WNDPROC:
                case GCLP_MENUNAME:
                    FIXME( "offset %d not supported on other process window %p\n", offset, hwnd );
                    break;
                default:
                    retvalue = reply->info;
                    break;
                }
            }
        }
        SERVER_END_REQ;
        return retvalue;
    }

    switch(offset)
    {
    case GCLP_HBRBACKGROUND:
        retvalue = (ULONG_PTR)class->hbrBackground;
        break;
    case GCLP_HCURSOR:
        retvalue = (ULONG_PTR)class->hCursor;
        break;
    case GCLP_HICON:
        retvalue = (ULONG_PTR)class->hIcon;
        break;
    case GCLP_HICONSM:
        retvalue = (ULONG_PTR)(class->hIconSm ? class->hIconSm : class->hIconSmIntern);
        break;
    case GCLP_WNDPROC:
        retvalue = (ULONG_PTR)get_winproc( class->winproc, ansi );
        break;
    case GCLP_MENUNAME:
        retvalue = ansi ? (ULONG_PTR)class->menu_name.nameA : (ULONG_PTR)class->menu_name.nameW;
        break;
    default:
        RtlSetLastWin32Error( ERROR_INVALID_INDEX );
        break;
    }
    release_class_ptr( class );
    return retvalue;
}

DWORD get_class_long( HWND hwnd, INT offset, BOOL ansi )
{
    return get_class_long_size( hwnd, offset, sizeof(DWORD), ansi );
}

ULONG_PTR get_class_long_ptr( HWND hwnd, INT offset, BOOL ansi )
{
    return get_class_long_size( hwnd, offset, sizeof(ULONG_PTR), ansi );
}

WORD get_class_word( HWND hwnd, INT offset )
{
    return get_class_long_size( hwnd, offset, sizeof(WORD), TRUE );
}

static const struct builtin_class_descr desktop_builtin_class =
{
    .name = "#32769", /* DESKTOP_CLASS_ATOM */
    .style = CS_DBLCLKS,
    .proc = NTUSER_WNDPROC_DESKTOP,
    .brush = (HBRUSH)(COLOR_BACKGROUND + 1),
};

static const struct builtin_class_descr message_builtin_class =
{
    .name = "Message",
    .proc = NTUSER_WNDPROC_MESSAGE,
};

static const struct builtin_class_descr builtin_classes[] =
{
    /* button */
    {
        .name = "Button",
        .style = CS_DBLCLKS | CS_VREDRAW | CS_HREDRAW | CS_PARENTDC,
        .proc = NTUSER_WNDPROC_BUTTON,
        .extra = sizeof(UINT) + 2 * sizeof(HANDLE),
        .cursor = IDC_ARROW,
    },
    /* combo  */
    {
        .name = "ComboBox",
        .style = CS_PARENTDC | CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW,
        .proc = NTUSER_WNDPROC_COMBO,
        .extra = sizeof(void *),
        .cursor = IDC_ARROW,
    },
    /* combolbox */
    {
        .name = "ComboLBox",
        .style = CS_DBLCLKS | CS_SAVEBITS,
        .proc = NTUSER_WNDPROC_COMBOLBOX,
        .extra = sizeof(void *),
        .cursor = IDC_ARROW,
    },
    /* dialog */
    {
        .name = "#32770", /* DIALOG_CLASS_ATOM */
        .style = CS_SAVEBITS | CS_DBLCLKS,
        .proc = NTUSER_WNDPROC_DIALOG,
        .extra = DLGWINDOWEXTRA,
        .cursor = IDC_ARROW,
    },
    /* icon title */
    {
        .name = "#32772", /* ICONTITLE_CLASS_ATOM */
        .proc = NTUSER_WNDPROC_ICONTITLE,
        .cursor = IDC_ARROW,
    },
    /* IME */
    {
        .name = "IME",
        .proc = NTUSER_WNDPROC_IME,
        .extra = 2 * sizeof(LONG_PTR),
        .cursor = IDC_ARROW,
    },
    /* listbox  */
    {
        .name = "ListBox",
        .style = CS_DBLCLKS,
        .proc = NTUSER_WNDPROC_LISTBOX,
        .extra = sizeof(void *),
        .cursor = IDC_ARROW,
    },
    /* menu */
    {
        .name = "#32768", /* POPUPMENU_CLASS_ATOM */
        .style = CS_DROPSHADOW | CS_SAVEBITS | CS_DBLCLKS,
        .proc = NTUSER_WNDPROC_MENU,
        .extra = sizeof(HMENU),
        .cursor = IDC_ARROW,
        .brush = (HBRUSH)(COLOR_MENU + 1),
    },
    /* MDIClient */
    {
        .name = "MDIClient",
        .proc = NTUSER_WNDPROC_MDICLIENT,
        .extra = 2 * sizeof(void *),
        .cursor = IDC_ARROW,
        .brush = (HBRUSH)(COLOR_APPWORKSPACE + 1),
    },
    /* scrollbar */
    {
        .name = "ScrollBar",
        .style = CS_DBLCLKS | CS_VREDRAW | CS_HREDRAW | CS_PARENTDC,
        .proc = NTUSER_WNDPROC_SCROLLBAR,
        .extra = sizeof(struct scroll_bar_win_data),
        .cursor = IDC_ARROW,
    },
    /* static */
    {
        .name = "Static",
        .style = CS_DBLCLKS | CS_PARENTDC,
        .proc = NTUSER_WNDPROC_STATIC,
        .extra = 2 * sizeof(HANDLE),
        .cursor = IDC_ARROW,
    },
};

/***********************************************************************
 *           register_builtin
 *
 * Register a builtin control class.
 * This allows having both ANSI and Unicode winprocs for the same class.
 */
static void register_builtin( const struct builtin_class_descr *descr )
{
    UNICODE_STRING name, version = { .Length = 0 };
    struct client_menu_name menu_name = { 0 };
    WCHAR nameW[64];
    WNDCLASSEXW class = {
        .cbSize = sizeof(class),
        .hInstance = user32_module,
        .style = descr->style,
        .cbWndExtra = descr->extra,
        .hbrBackground = descr->brush,
        .lpfnWndProc = BUILTIN_WINPROC( descr->proc ),
    };

    if (descr->cursor)
        class.hCursor = LoadImageW( 0, (const WCHAR *)descr->cursor, IMAGE_CURSOR,
                                    0, 0, LR_SHARED | LR_DEFAULTSIZE );

    asciiz_to_unicode( nameW, descr->name );
    RtlInitUnicodeString( &name, nameW );

    if (!NtUserRegisterClassExWOW( &class, &name, &version, &menu_name, 1, 0, NULL ) && class.hCursor)
        NtUserDestroyCursor( class.hCursor, 0 );
}

static void register_builtins(void)
{
    ULONG ret_len, i;
    void *ret_ptr;

    /* 64-bit Windows use sizeof(UINT64) for all processes, while 32-bit Windows use 6 for extra
     * bytes size. Civilization II depends on the size being 6, so we use that even in wow64. */
    const struct builtin_class_descr edit_class =
    {
        .name = "Edit",
        .style = CS_DBLCLKS | CS_PARENTDC,
        .proc = NTUSER_WNDPROC_EDIT,
        .extra = sizeof(void *) == 4 || NtCurrentTeb()->WowTebOffset ? 6 : sizeof(UINT64),
        .cursor = IDC_IBEAM,
    };

    for (i = 0; i < ARRAYSIZE(builtin_classes); i++) register_builtin( &builtin_classes[i] );
    register_builtin( &edit_class );
    KeUserModeCallback( NtUserInitBuiltinClasses, NULL, 0, &ret_ptr, &ret_len );
}

/***********************************************************************
 *           register_builtin_classes
 */
void register_builtin_classes(void)
{
    static pthread_once_t init_once = PTHREAD_ONCE_INIT;
    pthread_once( &init_once, register_builtins );
}

/***********************************************************************
 *           register_desktop_class
 */
void register_desktop_class(void)
{
    register_builtin( &desktop_builtin_class );
    register_builtin( &message_builtin_class );
}
