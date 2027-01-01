/*
 * Window messaging support
 *
 * Copyright 2001 Alexandre Julliard
 * Copyright 2008 Maarten Lankhorst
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

#include <assert.h>
#include <stdarg.h>
#include "ntstatus.h"
#include "winternl.h"
#include "ddk/wdm.h"
#include "win32u_private.h"
#include "ntuser_private.h"
#include "winnls.h"
#include "hidusage.h"
#include "dbt.h"
#include "dde.h"
#include "immdev.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(msg);
#ifdef MYOS_ARM64EC  /* defined in win32u_myos/win32u_stubs.c; undeclared calls are errors in this build */
extern int vsnprintf( char *buf, size_t n, const char *fmt, va_list ap );
#endif
extern int myos_print(const char *str);
extern void myos_win32u_queue_woken(void);
extern int myos_win32u_sent_message_left(void);
extern DWORD myos_win32u_queue_wait_timeout_ms( UINT wake_mask, UINT changed_mask,
                                                DWORD requested_timeout_ms,
                                                UINT has_external_handles );
extern unsigned int myos_driver_input_wait_handles( HANDLE *out, unsigned int max );
extern void myos_driver_input_woken( HANDLE handle );
extern void myos_driver_input_stuck( HANDLE handle );
extern int myos_win32u_queue_news(void);

#define MYOS_MWMO_GETMESSAGE 0x00010000     /* wait_message: the caller looks for a message itself when something has come */
#define MYOS_PM_AGAIN 0x8000                /* get_message: not the first look of this PeekMessage */
extern int myos_win32u_is_current_queue_handle( HANDLE handle );
extern int myos_win32u_mouse_dblclk_classify_fast( user_handle_t handle, unsigned int msg,
                                                   unsigned long long wparam, unsigned int time,
                                                   int x, int y, unsigned int allow,
                                                   unsigned int commit, unsigned int clear,
                                                   unsigned int *out_msg );
extern int myos_win32u_mouse_message_transform_fast( user_handle_t handle, unsigned int msg,
                                                     unsigned long long wparam, int hittest,
                                                     int x, int y, unsigned int menu_mode,
                                                     unsigned int *out_msg,
                                                     unsigned long long *out_wparam,
                                                     unsigned long long *out_lparam );
extern int myos_win32u_mouse_activate_prepare_fast( user_handle_t handle, unsigned int msg,
                                                    int hittest, user_handle_t *out_top,
                                                    unsigned int *out_send,
                                                    unsigned long long *out_lparam );
extern int myos_win32u_mouse_setcursor_prepare_fast( user_handle_t handle, unsigned int msg,
                                                     int hittest, unsigned int *out_drop,
                                                     unsigned long long *out_lparam );
#define WM_WINE_MYOS_TITLE_CHANGED 0x80000ff0       /* another program gave the window a title (defwnd.c myos_take_server_text) */
extern void myos_take_server_text( HWND hwnd );
#define WM_WINE_MYOS_TOPMOST_CHANGED 0x80000ff1     /* the window is topmost, or not any more, together with its owner (window.c swp_family_topmost) */
extern void myos_take_server_topmost( HWND hwnd );
#define WM_WINE_MYOS_PLACEMENT 0x80000ff2           /* another program calls SetWindowPlacement (window.c send_window_placement) */
#define WM_WINE_MYOS_KEYBOARD 0x80000ff3            /* the window manager gave the window the keyboard or took it (input.c) */
extern void myos_keyboard_changed( HWND hwnd );
#define WM_WINE_MYOS_DISPATCH 0x80000ff4            /* another thread asks for a dispatch (win32u_myos/coreport.h) */
static BOOL core_port_ask( HWND hwnd );
static BOOL core_port_sent( const MSG *msg );
extern LRESULT myos_take_placement( HWND hwnd, WPARAM wparam, LPARAM lparam );
extern int myos_win32u_set_window_text_fast( user_handle_t handle,
                                             const void *text, unsigned int text_len );
extern int myos_win32u_validate_timer_window_fast( user_handle_t handle );
extern int __cdecl myos_win32u_server_uses_wineserver(void);
extern int myos_win32u_get_window_internal_flags_fast( user_handle_t handle, unsigned int *flags );
WINE_DECLARE_DEBUG_CHANNEL(key);
WINE_DECLARE_DEBUG_CHANNEL(relay);

#ifndef MYOS_WINE_HOTPATH_DEBUG
#define MYOS_WINE_HOTPATH_DEBUG 0
#endif
#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

#ifndef MYOS_WINE_INPUT_HANG_DEBUG
#define MYOS_WINE_INPUT_HANG_DEBUG 1
#endif

#if MYOS_WINE_HOTPATH_DEBUG
#define MYOS_HOTPATH_DBG(...) DbgPrint(__VA_ARGS__)
#else
#define MYOS_HOTPATH_DBG(...) do { } while (0)
#endif

#define QS_DRIVER       0x80000000
#define QS_HARDWARE     0x40000000
#define QS_INTERNAL     (QS_DRIVER | QS_HARDWARE)

static const struct _KUSER_SHARED_DATA *user_shared_data = (struct _KUSER_SHARED_DATA *)0x7ffe0000;

#if MYOS_WINE_INPUT_HANG_DEBUG
static void myos_input_diag_printf( const char *fmt, ... )
{
    char line[512];
    va_list args;

    if (!MYOS_WINE_DEBUG_OUTPUT) return;
    va_start( args, fmt );
    vsnprintf( line, sizeof(line), fmt, args );
    va_end( args );
    myos_print( line );
}
#endif

static LONG atomic_load_long( const volatile LONG *ptr )
{
#if defined(__i386__) || defined(__x86_64__)
    return *ptr;
#else
    return __atomic_load_n( ptr, __ATOMIC_SEQ_CST );
#endif
}

static ULONG atomic_load_ulong( const volatile ULONG *ptr )
{
#if defined(__i386__) || defined(__x86_64__)
    return *ptr;
#else
    return __atomic_load_n( ptr, __ATOMIC_SEQ_CST );
#endif
}

static UINT64 get_tick_count(void)
{
    ULONG high, low;

    do
    {
        high = atomic_load_long( &user_shared_data->TickCount.High1Time );
        low = atomic_load_ulong( &user_shared_data->TickCount.LowPart );
    }
    while (high != atomic_load_long( &user_shared_data->TickCount.High2Time ));
    /* note: we ignore TickCountMultiplier */
    return (UINT64)high << 32 | low;
}

#define MAX_WINPROC_RECURSION  64

#define WM_NCMOUSEFIRST WM_NCMOUSEMOVE
#define WM_NCMOUSELAST  (WM_NCMOUSEFIRST+(WM_MOUSELAST-WM_MOUSEFIRST))

#define MAX_PACK_COUNT 4

struct peek_message_filter
{
    HWND hwnd;
    UINT first;
    UINT last;
    UINT mask;
    UINT flags;
    BOOL internal;
};

/* info about the message currently being received by the current thread */
struct received_message_info
{
    UINT  type;
    MSG   msg;
    UINT  flags;  /* InSendMessageEx return flags */
    struct received_message_info *prev;
};

struct packed_hook_extra_info
{
    user_handle_t handle;
    DWORD         __pad;
    ULONGLONG     lparam;
};

/* the various structures that can be sent in messages, in platform-independent layout */
struct packed_CREATESTRUCTW
{
    ULONGLONG     lpCreateParams;
    ULONGLONG     hInstance;
    user_handle_t hMenu;
    DWORD         __pad1;
    user_handle_t hwndParent;
    DWORD         __pad2;
    INT           cy;
    INT           cx;
    INT           y;
    INT           x;
    LONG          style;
    ULONGLONG     lpszName;
    ULONGLONG     lpszClass;
    DWORD         dwExStyle;
    DWORD         __pad3;
};

struct packed_DRAWITEMSTRUCT
{
    UINT          CtlType;
    UINT          CtlID;
    UINT          itemID;
    UINT          itemAction;
    UINT          itemState;
    user_handle_t hwndItem;
    DWORD         __pad1;
    user_handle_t hDC;
    DWORD         __pad2;
    RECT          rcItem;
    ULONGLONG     itemData;
};

struct packed_MEASUREITEMSTRUCT
{
    UINT          CtlType;
    UINT          CtlID;
    UINT          itemID;
    UINT          itemWidth;
    UINT          itemHeight;
    ULONGLONG     itemData;
};

struct packed_DELETEITEMSTRUCT
{
    UINT          CtlType;
    UINT          CtlID;
    UINT          itemID;
    user_handle_t hwndItem;
    DWORD         __pad;
    ULONGLONG     itemData;
};

struct packed_COMPAREITEMSTRUCT
{
    UINT          CtlType;
    UINT          CtlID;
    user_handle_t hwndItem;
    DWORD         __pad1;
    UINT          itemID1;
    ULONGLONG     itemData1;
    UINT          itemID2;
    ULONGLONG     itemData2;
    DWORD         dwLocaleId;
    DWORD         __pad2;
};

struct packed_WINDOWPOS
{
    UINT          hwnd;
    DWORD         __pad1;
    user_handle_t hwndInsertAfter;
    DWORD         __pad2;
    INT           x;
    INT           y;
    INT           cx;
    INT           cy;
    UINT          flags;
    DWORD         __pad3;
};

struct packed_COPYDATASTRUCT
{
    ULONGLONG     dwData;
    DWORD         cbData;
    ULONGLONG     lpData;
};

struct packed_HELPINFO
{
    UINT          cbSize;
    INT           iContextType;
    INT           iCtrlId;
    user_handle_t hItemHandle;
    DWORD         __pad;
    ULONGLONG     dwContextId;
    POINT         MousePos;
};

struct packed_NCCALCSIZE_PARAMS
{
    RECT          rgrc[3];
    ULONGLONG     __pad1;
    user_handle_t hwnd;
    DWORD         __pad2;
    user_handle_t hwndInsertAfter;
    DWORD         __pad3;
    INT           x;
    INT           y;
    INT           cx;
    INT           cy;
    UINT          flags;
    DWORD         __pad4;
};

struct packed_MSG
{
    user_handle_t hwnd;
    DWORD         __pad1;
    UINT          message;
    ULONGLONG     wParam;
    ULONGLONG     lParam;
    DWORD         time;
    POINT         pt;
    DWORD         __pad2;
};

struct packed_MDINEXTMENU
{
    user_handle_t hmenuIn;
    DWORD         __pad1;
    user_handle_t hmenuNext;
    DWORD         __pad2;
    user_handle_t hwndNext;
    DWORD         __pad3;
};

struct packed_MDICREATESTRUCTW
{
    ULONGLONG     szClass;
    ULONGLONG     szTitle;
    ULONGLONG     hOwner;
    INT           x;
    INT           y;
    INT           cx;
    INT           cy;
    DWORD         style;
    ULONGLONG     lParam;
};

struct packed_COMBOBOXINFO
{
    DWORD cbSize;
    RECT rcItem;
    RECT rcButton;
    DWORD stateButton;
    ULONGLONG hwndCombo;
    ULONGLONG hwndItem;
    ULONGLONG hwndList;
};

/* the structures are unpacked on top of the packed ones, so make sure they fit */
C_ASSERT( sizeof(struct packed_CREATESTRUCTW) >= sizeof(CREATESTRUCTW) );
C_ASSERT( sizeof(struct packed_DRAWITEMSTRUCT) >= sizeof(DRAWITEMSTRUCT) );
C_ASSERT( sizeof(struct packed_MEASUREITEMSTRUCT) >= sizeof(MEASUREITEMSTRUCT) );
C_ASSERT( sizeof(struct packed_DELETEITEMSTRUCT) >= sizeof(DELETEITEMSTRUCT) );
C_ASSERT( sizeof(struct packed_COMPAREITEMSTRUCT) >= sizeof(COMPAREITEMSTRUCT) );
C_ASSERT( sizeof(struct packed_WINDOWPOS) >= sizeof(WINDOWPOS) );
C_ASSERT( sizeof(struct packed_COPYDATASTRUCT) >= sizeof(COPYDATASTRUCT) );
C_ASSERT( sizeof(struct packed_HELPINFO) >= sizeof(HELPINFO) );
C_ASSERT( sizeof(struct packed_NCCALCSIZE_PARAMS) >= sizeof(NCCALCSIZE_PARAMS) + sizeof(WINDOWPOS) );
C_ASSERT( sizeof(struct packed_MSG) >= sizeof(MSG) );
C_ASSERT( sizeof(struct packed_MDINEXTMENU) >= sizeof(MDINEXTMENU) );
C_ASSERT( sizeof(struct packed_MDICREATESTRUCTW) >= sizeof(MDICREATESTRUCTW) );
C_ASSERT( sizeof(struct packed_COMBOBOXINFO) >= sizeof(COMBOBOXINFO) );
C_ASSERT( sizeof(struct packed_hook_extra_info) >= sizeof(struct hook_extra_info) );

union packed_structs
{
    struct packed_CREATESTRUCTW cs;
    struct packed_DRAWITEMSTRUCT dis;
    struct packed_MEASUREITEMSTRUCT mis;
    struct packed_DELETEITEMSTRUCT dls;
    struct packed_COMPAREITEMSTRUCT cis;
    struct packed_WINDOWPOS wp;
    struct packed_COPYDATASTRUCT cds;
    struct packed_HELPINFO hi;
    struct packed_NCCALCSIZE_PARAMS ncp;
    struct packed_MSG msg;
    struct packed_MDINEXTMENU mnm;
    struct packed_MDICREATESTRUCTW mcs;
    struct packed_COMBOBOXINFO cbi;
    struct packed_hook_extra_info hook;
};

/* description of the data fields that need to be packed along with a sent message */
struct packed_message
{
    union packed_structs ps;
    int                  count;
    const void          *data[MAX_PACK_COUNT];
    size_t               size[MAX_PACK_COUNT];
};

/* structure to group all parameters for sent messages of the various kinds */
struct send_message_info
{
    enum message_type type;
    DWORD             dest_tid;
    HWND              hwnd;
    UINT              msg;
    WPARAM            wparam;
    LPARAM            lparam;
    UINT              flags;      /* flags for SendMessageTimeout */
    UINT              timeout;    /* timeout for SendMessageTimeout */
    SENDASYNCPROC     callback;   /* callback function for SendMessageCallback */
    ULONG_PTR         data;       /* callback data */
    enum wm_char_mapping wm_char;
    struct win_proc_params *params;
};

static const INPUT_MESSAGE_SOURCE msg_source_unavailable = { IMDT_UNAVAILABLE, IMO_UNAVAILABLE };

/* flag for messages that contain pointers */
/* 32 messages per entry, messages 0..31 map to bits 0..31 */

#define SET(msg) (1 << ((msg) & 31))

static const unsigned int message_pointer_flags[] =
{
    /* 0x00 - 0x1f */
    SET(WM_CREATE) | SET(WM_SETTEXT) | SET(WM_GETTEXT) |
    SET(WM_WININICHANGE) | SET(WM_DEVMODECHANGE),
    /* 0x20 - 0x3f */
    SET(WM_GETMINMAXINFO) | SET(WM_DRAWITEM) | SET(WM_MEASUREITEM) | SET(WM_DELETEITEM) |
    SET(WM_COMPAREITEM),
    /* 0x40 - 0x5f */
    SET(WM_WINDOWPOSCHANGING) | SET(WM_WINDOWPOSCHANGED) | SET(WM_COPYDATA) | SET(WM_HELP),
    /* 0x60 - 0x7f */
    SET(WM_STYLECHANGING) | SET(WM_STYLECHANGED),
    /* 0x80 - 0x9f */
    SET(WM_NCCREATE) | SET(WM_NCCALCSIZE) | SET(WM_GETDLGCODE),
    /* 0xa0 - 0xbf */
    SET(EM_GETSEL) | SET(EM_GETRECT) | SET(EM_SETRECT) | SET(EM_SETRECTNP),
    /* 0xc0 - 0xdf */
    SET(EM_REPLACESEL) | SET(EM_GETLINE) | SET(EM_SETTABSTOPS),
    /* 0xe0 - 0xff */
    SET(SBM_GETRANGE) | SET(SBM_SETSCROLLINFO) | SET(SBM_GETSCROLLINFO) | SET(SBM_GETSCROLLBARINFO),
    /* 0x100 - 0x11f */
    0,
    /* 0x120 - 0x13f */
    0,
    /* 0x140 - 0x15f */
    SET(CB_GETEDITSEL) | SET(CB_ADDSTRING) | SET(CB_DIR) | SET(CB_GETLBTEXT) |
    SET(CB_INSERTSTRING) | SET(CB_FINDSTRING) | SET(CB_SELECTSTRING) |
    SET(CB_GETDROPPEDCONTROLRECT) | SET(CB_FINDSTRINGEXACT),
    /* 0x160 - 0x17f */
    SET(CB_GETCOMBOBOXINFO),
    /* 0x180 - 0x19f */
    SET(LB_ADDSTRING) | SET(LB_INSERTSTRING) | SET(LB_GETTEXT) | SET(LB_SELECTSTRING) |
    SET(LB_DIR) | SET(LB_FINDSTRING) |
    SET(LB_GETSELITEMS) | SET(LB_SETTABSTOPS) | SET(LB_ADDFILE) | SET(LB_GETITEMRECT),
    /* 0x1a0 - 0x1bf */
    SET(LB_FINDSTRINGEXACT),
    /* 0x1c0 - 0x1df */
    0,
    /* 0x1e0 - 0x1ff */
    0,
    /* 0x200 - 0x21f */
    SET(WM_NEXTMENU) | SET(WM_SIZING) | SET(WM_MOVING) | SET(WM_DEVICECHANGE),
    /* 0x220 - 0x23f */
    SET(WM_MDICREATE) | SET(WM_MDIGETACTIVE) | SET(WM_DROPOBJECT) |
    SET(WM_QUERYDROPOBJECT) | SET(WM_DRAGLOOP) | SET(WM_DRAGSELECT) | SET(WM_DRAGMOVE),
    /* 0x240 - 0x25f */
    0,
    /* 0x260 - 0x27f */
    0,
    /* 0x280 - 0x29f */
    0,
    /* 0x2a0 - 0x2bf */
    0,
    /* 0x2c0 - 0x2df */
    0,
    /* 0x2e0 - 0x2ff */
    0,
    /* 0x300 - 0x31f */
    SET(WM_ASKCBFORMATNAME)
};

/* check whether a given message type includes pointers */
static inline BOOL is_pointer_message( UINT message, WPARAM wparam )
{
    if (message >= 8*sizeof(message_pointer_flags)) return FALSE;
    if (message == WM_DEVICECHANGE && !(wparam & 0x8000)) return FALSE;
    return (message_pointer_flags[message / 32] & SET(message)) != 0;
}

#undef SET

static BOOL init_win_proc_params( struct win_proc_params *params, HWND hwnd, UINT msg,
                                  WPARAM wparam, LPARAM lparam, BOOL ansi )
{
    if (!params->func) return FALSE;

    user_check_not_lock();

    params->hwnd = get_full_window_handle( hwnd );
    params->msg = msg;
    params->wparam = wparam;
    params->lparam = lparam;
    params->ansi = params->ansi_dst = ansi;
    params->mapping = WMCHAR_MAP_CALLWINDOWPROC;
    params->dpi_context = get_window_dpi_awareness_context( params->hwnd );
    get_winproc_params( params, TRUE );
    return TRUE;
}

/* MYOS_MSG_TRACE=N: the first N messages the window procedures of a program get ("[MSG] ..." in the kernel log), without the
 * ones that only fill it (WM_NULL, texts, timers of the system) - what a program that does not react has really heard.
 * MYOS_MSG_TRACE=N,FIRST,LAST (hex): only these. */
static void trace_window_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    extern const char *myos_getenv( const char *name );
    extern int myos_print( const char *s );
    static int left = -1;
    static UINT first, last = ~0u;
    char line[200];

    if (!left) return;
    if (left < 0)
    {
        const char *v = myos_getenv( "MYOS_MSG_TRACE" );
        UINT n = 0, k = 0, x[2] = { 0, ~0u };
        for (; v && *v >= '0' && *v <= '9'; v++) n = n * 10 + *v - '0';
        for (; v && *v == ',' && k < 2; k++)
            for (x[k] = 0, v++; (*v >= '0' && *v <= '9') || ((*v | 32) >= 'a' && (*v | 32) <= 'f'); v++)
                x[k] = x[k] * 16 + (*v <= '9' ? *v - '0' : (*v | 32) - 'a' + 10);
        first = x[0]; last = x[1];
        left = n;
        if (!left) return;
    }
    if (msg < first || msg > last || !msg || msg == WM_GETTEXT || msg == WM_GETTEXTLENGTH || msg == WM_SYSTIMER) return;
    left--;
    snprintf( line, sizeof(line), "[MSG] tid %u hwnd %x msg %x w %lx l %lx capture %x\n", (unsigned)GetCurrentThreadId(), (unsigned)(ULONG_PTR)hwnd, msg,
              (unsigned long)wparam, (unsigned long)lparam, (unsigned)(ULONG_PTR)get_capture() );
    myos_print( line );
}

static BOOL init_window_call_params( struct win_proc_params *params, HWND hwnd, UINT msg, WPARAM wParam,
                                     LPARAM lParam, BOOL ansi, enum wm_char_mapping mapping )
{
    BOOL is_dialog;
    WND *win;

    user_check_not_lock();

    if (!is_current_thread_window( hwnd )) return FALSE;
    if (!(win = get_win_ptr( hwnd ))) return FALSE;
    if (win == WND_OTHER_PROCESS || win == WND_DESKTOP) return FALSE;
    params->func = win->winproc;
    params->ansi_dst = !(win->flags & WIN_ISUNICODE);
    if (!params->func)
    {
#if MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[MSG-WINPROC] hwnd=%p had null winproc class=%p unicode=%d msg=0x%x, using DefWindowProc\n",
                 hwnd, win->class, !!(win->flags & WIN_ISUNICODE), msg);
        myos_print(buf);
#endif
        params->func = BUILTIN_WINPROC( NTUSER_WNDPROC_DEFWND );
    }
#if MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT
    if (!params->func)
    {
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[MSG-WINPROC] hwnd=%p has null winproc class=%p unicode=%d msg=0x%x\n",
                 hwnd, win->class, !!(win->flags & WIN_ISUNICODE), msg);
        myos_print(buf);
    }
#endif
    is_dialog = win->dlgInfo != NULL;
    release_win_ptr( win );

    params->hwnd = get_full_window_handle( hwnd );
    params->msg = msg;
    params->wparam = wParam;
    params->lparam = lParam;
    params->ansi = ansi;
    params->mapping = mapping;
    params->dpi_context = get_window_dpi_awareness_context( params->hwnd );
    get_winproc_params( params, !is_dialog );
    trace_window_message( hwnd, msg, wParam, lParam );
    return TRUE;
}

static LRESULT dispatch_win_proc_params( struct win_proc_params *params, size_t size,
                                         void **client_ret, size_t *client_ret_size )
{
    struct ntuser_thread_info *thread_info = NtUserGetThreadInfo();
    LRESULT result = 0;
    void *ret_ptr;
    ULONG ret_len;
    NTSTATUS status;

    if (thread_info->recursion_count > MAX_WINPROC_RECURSION) return 0;
    thread_info->recursion_count++;
    if (params->msg == WM_KEYDOWN || params->msg == WM_KEYUP ||
        params->msg == WM_SYSKEYDOWN || params->msg == WM_SYSKEYUP ||
        params->msg == WM_CHAR || params->msg == WM_SYSCHAR ||
        params->msg == WM_NOTIFY)
    {
        MYOS_HOTPATH_DBG("[DWPP-MSG] enter hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx func=%p ansi=%d ansi_dst=%d map=%u depth=%u\n",
                         params->hwnd, params->msg, (long)params->wparam, params->lparam,
                         params->func, params->ansi, params->ansi_dst, params->mapping,
                         thread_info->recursion_count);
    }
    if (params->msg == WM_GETMINMAXINFO)
        MYOS_HOTPATH_DBG("[DWPP-CB] pre msg=0x%x out_ret_ptr=%p out_ret_len=%p local_ptr=%p local_len=%u size=%Iu\n",
                         params->msg, &ret_ptr, &ret_len, ret_ptr, (unsigned)ret_len, size);
    status = KeUserModeCallback( NtUserCallWinProc, params, size, &ret_ptr, &ret_len );
    thread_info->recursion_count--;
    if (params->msg == WM_GETMINMAXINFO)
        MYOS_HOTPATH_DBG("[DWPP-CB] post msg=0x%x status=0x%x local_ptr=%p local_len=%u client_ret=%p client_ret_size=%p\n",
                         params->msg, (unsigned)status, ret_ptr, (unsigned)ret_len, client_ret, client_ret_size);

    if (status) {
        if (params->msg == WM_KEYDOWN || params->msg == WM_KEYUP ||
            params->msg == WM_SYSKEYDOWN || params->msg == WM_SYSKEYUP ||
            params->msg == WM_CHAR || params->msg == WM_SYSCHAR ||
            params->msg == WM_NOTIFY)
        {
            MYOS_HOTPATH_DBG("[DWPP-MSG] leave hwnd=%p msg=0x%x status=0x%x ret=0\n",
                             params->hwnd, params->msg, (unsigned)status);
        }
        if (params->msg == 0x81 || params->msg == 0x01)
            MYOS_HOTPATH_DBG("[DWPP] msg=0x%x status=0x%x -> result=0\n", params->msg, (unsigned)status);
        return result;
    }

    if (ret_len >= sizeof(result))
    {
        if (params->msg == WM_GETMINMAXINFO)
            MYOS_HOTPATH_DBG("[DWPP-CB] deref msg=0x%x ret_ptr=%p ret_len=%u\n",
                             params->msg, ret_ptr, (unsigned)ret_len);
        result = *(LRESULT *)ret_ptr;
        if (params->msg == 0x81 || params->msg == 0x01)
            MYOS_HOTPATH_DBG("[DWPP] msg=0x%x ret_len=%u result=%Id\n", params->msg, (unsigned)ret_len, (long long)result);
        if (client_ret)
        {
            *client_ret = (LRESULT *)ret_ptr + 1;
            *client_ret_size = ret_len - sizeof(result);
        }
    }
    else if (params->msg == 0x81 || params->msg == 0x01)
        MYOS_HOTPATH_DBG("[DWPP] msg=0x%x ret_len=%u < sizeof(result)=%u\n", params->msg, (unsigned)ret_len, (unsigned)sizeof(result));

    if (params->msg == WM_KEYDOWN || params->msg == WM_KEYUP ||
        params->msg == WM_SYSKEYDOWN || params->msg == WM_SYSKEYUP ||
        params->msg == WM_CHAR || params->msg == WM_SYSCHAR ||
        params->msg == WM_NOTIFY)
    {
        MYOS_HOTPATH_DBG("[DWPP-MSG] leave hwnd=%p msg=0x%x status=0x%x ret=%Id ret_len=%u\n",
                         params->hwnd, params->msg, (unsigned)status, (long long)result, (unsigned)ret_len);
    }

    return result;
}

/* add a data field to a packed message */
static inline void push_data( struct packed_message *data, const void *ptr, size_t size )
{
    data->data[data->count] = ptr;
    data->size[data->count] = size;
    data->count++;
}

/* pack a pointer into a 32/64 portable format */
static inline ULONGLONG pack_ptr( const void *ptr )
{
    return (ULONG_PTR)ptr;
}

/* unpack a potentially 64-bit pointer, returning 0 when truncated */
static inline void *unpack_ptr( ULONGLONG ptr64 )
{
    if ((ULONG_PTR)ptr64 != ptr64) return 0;
    return (void *)(ULONG_PTR)ptr64;
}

/* add a string to a packed message */
static inline void push_string( struct packed_message *data, LPCWSTR str )
{
    push_data( data, str, (lstrlenW(str) + 1) * sizeof(WCHAR) );
}

/* make sure that there is space for 'size' bytes in buffer, growing it if needed */
static inline void *get_buffer_space( void **buffer, size_t size, size_t *buffer_size )
{
    if (*buffer_size < size)
    {
        void *new;

        if (!(new = realloc( *buffer, size ))) return NULL;
        *buffer = new;
        *buffer_size = size;
    }
    return *buffer;
}

/* check whether a combobox expects strings or ids in CB_ADDSTRING/CB_INSERTSTRING */
static inline BOOL combobox_has_strings( HWND hwnd )
{
    DWORD style = get_window_long( hwnd, GWL_STYLE );
    return (!(style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) || (style & CBS_HASSTRINGS));
}

/* check whether a listbox expects strings or ids in LB_ADDSTRING/LB_INSERTSTRING */
static inline BOOL listbox_has_strings( HWND hwnd )
{
    DWORD style = get_window_long( hwnd, GWL_STYLE );
    return (!(style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) || (style & LBS_HASSTRINGS));
}

/* check whether message is in the range of keyboard messages */
static inline BOOL is_keyboard_message( UINT message )
{
    return (message >= WM_KEYFIRST && message <= WM_KEYLAST);
}

/* check whether message is in the range of mouse messages */
static inline BOOL is_mouse_message( UINT message )
{
    return ((message >= WM_NCMOUSEFIRST && message <= WM_NCMOUSELAST) ||
            (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST));
}

/* check whether message matches the specified hwnd filter */
static inline BOOL check_hwnd_filter( const MSG *msg, HWND hwnd_filter )
{
    if (!hwnd_filter || hwnd_filter == get_desktop_window()) return TRUE;
    return (msg->hwnd == hwnd_filter || is_child( hwnd_filter, msg->hwnd ));
}

/***********************************************************************
 *           unpack_message
 *
 * Unpack a message received from another process.
 */
static BOOL unpack_message( HWND hwnd, UINT message, WPARAM *wparam, LPARAM *lparam,
                            void **buffer, size_t size, size_t *buffer_size )
{
    size_t minsize = 0;
    union packed_structs *ps = *buffer;

    switch(message)
    {
     case WM_NCCREATE:
     case WM_CREATE:
     {
         CREATESTRUCTW cs;
         WCHAR *str = (WCHAR *)(&ps->cs + 1);
         if (size < sizeof(ps->cs)) return FALSE;
         size -= sizeof(ps->cs);
         cs.lpCreateParams = unpack_ptr( ps->cs.lpCreateParams );
         cs.hInstance      = unpack_ptr( ps->cs.hInstance );
         cs.hMenu          = wine_server_ptr_handle( ps->cs.hMenu );
         cs.hwndParent     = wine_server_ptr_handle( ps->cs.hwndParent );
         cs.cy             = ps->cs.cy;
         cs.cx             = ps->cs.cx;
         cs.y              = ps->cs.y;
         cs.x              = ps->cs.x;
         cs.style          = ps->cs.style;
         cs.dwExStyle      = ps->cs.dwExStyle;
         cs.lpszName       = unpack_ptr( ps->cs.lpszName );
         cs.lpszClass      = unpack_ptr( ps->cs.lpszClass );
         if (ps->cs.lpszName >> 16)
         {
             cs.lpszName = str;
             size -= (lstrlenW(str) + 1) * sizeof(WCHAR);
             str += lstrlenW(str) + 1;
         }
         if (ps->cs.lpszClass >> 16)
         {
             cs.lpszClass = str;
         }
         memcpy( *buffer, &cs, sizeof(cs) );
         break;
    }
    case WM_NCCALCSIZE:
        if (!*wparam) minsize = sizeof(RECT);
        else
        {
            NCCALCSIZE_PARAMS ncp;
            WINDOWPOS wp;
            if (size < sizeof(ps->ncp)) return FALSE;
            ncp.rgrc[0]        = ps->ncp.rgrc[0];
            ncp.rgrc[1]        = ps->ncp.rgrc[1];
            ncp.rgrc[2]        = ps->ncp.rgrc[2];
            wp.hwnd            = wine_server_ptr_handle( ps->ncp.hwnd );
            wp.hwndInsertAfter = wine_server_ptr_handle( ps->ncp.hwndInsertAfter );
            wp.x               = ps->ncp.x;
            wp.y               = ps->ncp.y;
            wp.cx              = ps->ncp.cx;
            wp.cy              = ps->ncp.cy;
            wp.flags           = ps->ncp.flags;
            ncp.lppos = (WINDOWPOS *)((NCCALCSIZE_PARAMS *)&ps->ncp + 1);
            memcpy( &ps->ncp, &ncp, sizeof(ncp) );
            *ncp.lppos = wp;
        }
        break;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        if (!get_buffer_space( buffer, (*wparam * sizeof(WCHAR)), buffer_size )) return FALSE;
        break;
    case WM_WININICHANGE:
        if (!*lparam) return TRUE;
        /* fall through */
    case WM_SETTEXT:
    case WM_DEVMODECHANGE:
    case CB_DIR:
    case LB_DIR:
    case LB_ADDFILE:
    case EM_REPLACESEL:
        break;
    case WM_GETMINMAXINFO:
        minsize = sizeof(MINMAXINFO);
        break;
    case WM_DRAWITEM:
    {
        DRAWITEMSTRUCT dis;
        if (size < sizeof(ps->dis)) return FALSE;
        dis.CtlType    = ps->dis.CtlType;
        dis.CtlID      = ps->dis.CtlID;
        dis.itemID     = ps->dis.itemID;
        dis.itemAction = ps->dis.itemAction;
        dis.itemState  = ps->dis.itemState;
        dis.hwndItem   = wine_server_ptr_handle( ps->dis.hwndItem );
        dis.hDC        = wine_server_ptr_handle( ps->dis.hDC );
        dis.rcItem     = ps->dis.rcItem;
        dis.itemData   = (ULONG_PTR)unpack_ptr( ps->dis.itemData );
        memcpy( *buffer, &dis, sizeof(dis) );
        break;
    }
    case WM_MEASUREITEM:
    {
        MEASUREITEMSTRUCT mis;
        if (size < sizeof(ps->mis)) return FALSE;
        mis.CtlType    = ps->mis.CtlType;
        mis.CtlID      = ps->mis.CtlID;
        mis.itemID     = ps->mis.itemID;
        mis.itemWidth  = ps->mis.itemWidth;
        mis.itemHeight = ps->mis.itemHeight;
        mis.itemData   = (ULONG_PTR)unpack_ptr( ps->mis.itemData );
        memcpy( *buffer, &mis, sizeof(mis) );
        break;
    }
    case WM_DELETEITEM:
    {
        DELETEITEMSTRUCT dls;
        if (size < sizeof(ps->dls)) return FALSE;
        dls.CtlType    = ps->dls.CtlType;
        dls.CtlID      = ps->dls.CtlID;
        dls.itemID     = ps->dls.itemID;
        dls.hwndItem   = wine_server_ptr_handle( ps->dls.hwndItem );
        dls.itemData   = (ULONG_PTR)unpack_ptr( ps->dls.itemData );
        memcpy( *buffer, &dls, sizeof(dls) );
        break;
    }
    case WM_COMPAREITEM:
    {
        COMPAREITEMSTRUCT cis;
        if (size < sizeof(ps->cis)) return FALSE;
        cis.CtlType    = ps->cis.CtlType;
        cis.CtlID      = ps->cis.CtlID;
        cis.hwndItem   = wine_server_ptr_handle( ps->cis.hwndItem );
        cis.itemID1    = ps->cis.itemID1;
        cis.itemData1  = (ULONG_PTR)unpack_ptr( ps->cis.itemData1 );
        cis.itemID2    = ps->cis.itemID2;
        cis.itemData2  = (ULONG_PTR)unpack_ptr( ps->cis.itemData2 );
        cis.dwLocaleId = ps->cis.dwLocaleId;
        memcpy( *buffer, &cis, sizeof(cis) );
        break;
    }
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
    {
        WINDOWPOS wp;
        if (size < sizeof(ps->wp)) return FALSE;
        wp.hwnd            = wine_server_ptr_handle( ps->wp.hwnd );
        wp.hwndInsertAfter = wine_server_ptr_handle( ps->wp.hwndInsertAfter );
        wp.x               = ps->wp.x;
        wp.y               = ps->wp.y;
        wp.cx              = ps->wp.cx;
        wp.cy              = ps->wp.cy;
        wp.flags           = ps->wp.flags;
        memcpy( *buffer, &wp, sizeof(wp) );
        break;
    }
    case WM_COPYDATA:
    {
        COPYDATASTRUCT cds;
        if (size < sizeof(ps->cds)) return FALSE;
        cds.dwData = (ULONG_PTR)unpack_ptr( ps->cds.dwData );
        if (ps->cds.lpData)
        {
            cds.cbData = ps->cds.cbData;
            cds.lpData = &ps->cds + 1;
            minsize = sizeof(ps->cds) + cds.cbData;
        }
        else
        {
            cds.cbData = 0;
            cds.lpData = 0;
        }
        memcpy( &ps->cds, &cds, sizeof(cds) );
        break;
    }
    case WM_HELP:
    {
        HELPINFO hi;
        if (size < sizeof(ps->hi)) return FALSE;
        hi.cbSize       = sizeof(hi);
        hi.iContextType = ps->hi.iContextType;
        hi.iCtrlId      = ps->hi.iCtrlId;
        hi.hItemHandle  = wine_server_ptr_handle( ps->hi.hItemHandle );
        hi.dwContextId  = (ULONG_PTR)unpack_ptr( ps->hi.dwContextId );
        hi.MousePos     = ps->hi.MousePos;
        memcpy( &ps->hi, &hi, sizeof(hi) );
        break;
    }
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
        minsize = sizeof(STYLESTRUCT);
        break;
    case WM_GETDLGCODE:
        if (*lparam)
        {
            MSG msg;
            if (size < sizeof(ps->msg)) return FALSE;
            msg.hwnd    = wine_server_ptr_handle( ps->msg.hwnd );
            msg.message = ps->msg.message;
            msg.wParam  = (ULONG_PTR)unpack_ptr( ps->msg.wParam );
            msg.lParam  = (ULONG_PTR)unpack_ptr( ps->msg.lParam );
            msg.time    = ps->msg.time;
            msg.pt      = ps->msg.pt;
            memcpy( &ps->msg, &msg, sizeof(msg) );
            break;
        }
        return TRUE;
    case SBM_SETSCROLLINFO:
        minsize = sizeof(SCROLLINFO);
        break;
    case SBM_GETSCROLLINFO:
        if (!get_buffer_space( buffer, sizeof(SCROLLINFO), buffer_size )) return FALSE;
        break;
    case SBM_GETSCROLLBARINFO:
        if (!get_buffer_space( buffer, sizeof(SCROLLBARINFO), buffer_size )) return FALSE;
        break;
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
        if (*wparam || *lparam)
        {
            if (!get_buffer_space( buffer, 2 * sizeof(DWORD), buffer_size )) return FALSE;
            if (*wparam) *wparam = (WPARAM)*buffer;
            if (*lparam) *lparam = (LPARAM)((DWORD *)*buffer + 1);
        }
        return TRUE;
    case EM_GETRECT:
    case LB_GETITEMRECT:
    case CB_GETDROPPEDCONTROLRECT:
        if (!get_buffer_space( buffer, sizeof(RECT), buffer_size )) return FALSE;
        break;
    case EM_SETRECT:
    case EM_SETRECTNP:
        minsize = sizeof(RECT);
        break;
    case EM_GETLINE:
    {
        WORD *len_ptr, len;
        if (size < sizeof(WORD)) return FALSE;
        len = *(WORD *)*buffer;
        if (!get_buffer_space( buffer, (len + 1) * sizeof(WCHAR), buffer_size )) return FALSE;
        len_ptr = *buffer;
        len_ptr[0] = len_ptr[1] = len;
        *lparam = (LPARAM)(len_ptr + 1);
        return TRUE;
    }
    case EM_SETTABSTOPS:
    case LB_SETTABSTOPS:
        if (!*wparam) return TRUE;
        minsize = *wparam * sizeof(UINT);
        break;
    case CB_ADDSTRING:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING:
    case LB_ADDSTRING:
    case LB_INSERTSTRING:
    case LB_FINDSTRING:
    case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING:
        if (!*buffer) return TRUE;
        break;
    case CB_GETLBTEXT:
    {
        if (combobox_has_strings( hwnd ))
            size = (send_message( hwnd, CB_GETLBTEXTLEN, *wparam, 0 ) + 1) * sizeof(WCHAR);
        else
            size = sizeof(ULONG_PTR);
        if (!get_buffer_space( buffer, size, buffer_size )) return FALSE;
        break;
    }
    case LB_GETTEXT:
    {
        if (listbox_has_strings( hwnd ))
            size = (send_message( hwnd, LB_GETTEXTLEN, *wparam, 0 ) + 1) * sizeof(WCHAR);
        else
            size = sizeof(ULONG_PTR);
        if (!get_buffer_space( buffer, size, buffer_size )) return FALSE;
        break;
    }
    case LB_GETSELITEMS:
        if (!get_buffer_space( buffer, *wparam * sizeof(UINT), buffer_size )) return FALSE;
        break;
    case WM_NEXTMENU:
    {
        MDINEXTMENU mnm;
        if (size < sizeof(ps->mnm)) return FALSE;
        mnm.hmenuIn   = wine_server_ptr_handle( ps->mnm.hmenuIn );
        mnm.hmenuNext = wine_server_ptr_handle( ps->mnm.hmenuNext );
        mnm.hwndNext  = wine_server_ptr_handle( ps->mnm.hwndNext );
        memcpy( *buffer, &mnm, sizeof(mnm) );
        break;
    }
    case WM_SIZING:
    case WM_MOVING:
        minsize = sizeof(RECT);
        if (!get_buffer_space( buffer, sizeof(RECT), buffer_size )) return FALSE;
        break;
    case WM_MDICREATE:
    {
        MDICREATESTRUCTW mcs;
        WCHAR *str = (WCHAR *)(&ps->mcs + 1);
        if (size < sizeof(ps->mcs)) return FALSE;
        size -= sizeof(ps->mcs);

        mcs.szClass = unpack_ptr( ps->mcs.szClass );
        mcs.szTitle = unpack_ptr( ps->mcs.szTitle );
        mcs.hOwner  = unpack_ptr( ps->mcs.hOwner );
        mcs.x       = ps->mcs.x;
        mcs.y       = ps->mcs.y;
        mcs.cx      = ps->mcs.cx;
        mcs.cy      = ps->mcs.cy;
        mcs.style   = ps->mcs.style;
        mcs.lParam  = (LPARAM)unpack_ptr( ps->mcs.lParam );
        if (ps->mcs.szClass >> 16)
        {
            mcs.szClass = str;
            size -= (lstrlenW(str) + 1) * sizeof(WCHAR);
            str += lstrlenW(str) + 1;
        }
        if (ps->mcs.szTitle >> 16)
        {
            mcs.szTitle = str;
        }
        memcpy( *buffer, &mcs, sizeof(mcs) );
        break;
    }
    case WM_WINE_SETWINDOWPOS:
    {
        WINDOWPOS wp;
        if (size < sizeof(ps->wp)) return FALSE;
        wp.hwnd            = wine_server_ptr_handle( ps->wp.hwnd );
        wp.hwndInsertAfter = wine_server_ptr_handle( ps->wp.hwndInsertAfter );
        wp.x               = ps->wp.x;
        wp.y               = ps->wp.y;
        wp.cx              = ps->wp.cx;
        wp.cy              = ps->wp.cy;
        wp.flags           = ps->wp.flags;
        memcpy( ps, &wp, sizeof(wp) );
        break;
    }
    case WM_WINE_KEYBOARD_LL_HOOK:
    case WM_WINE_MOUSE_LL_HOOK:
    {
        struct hook_extra_info h_extra;
        minsize = sizeof(ps->hook) +
                  (message == WM_WINE_KEYBOARD_LL_HOOK ? sizeof(KBDLLHOOKSTRUCT)
                                                       : sizeof(MSLLHOOKSTRUCT));
        if (size < minsize) return FALSE;
        h_extra.handle = wine_server_ptr_handle( ps->hook.handle );
        h_extra.lparam = (LPARAM)(&ps->hook + 1);
        memcpy( &ps->hook, &h_extra, sizeof(h_extra) );
        break;
    }
    case CB_GETCOMBOBOXINFO:
    {
        COMBOBOXINFO cbi = { sizeof(COMBOBOXINFO) };
        memcpy( ps, &cbi, sizeof(cbi) );
        break;
    }
    case WM_MDIGETACTIVE:
        if (!*lparam) return TRUE;
        if (!get_buffer_space( buffer, sizeof(BOOL), buffer_size )) return FALSE;
        break;
    case WM_DEVICECHANGE:
        if (!(*wparam & 0x8000)) return TRUE;
        minsize = sizeof(DEV_BROADCAST_HDR);
        break;
    case WM_NOTIFY:
        /* WM_NOTIFY cannot be sent across processes (MSDN) */
        return FALSE;
    case WM_NCPAINT:
        if (*wparam <= 1) return TRUE;
        FIXME( "WM_NCPAINT hdc unpacking not supported\n" );
        return FALSE;
    case WM_PAINT:
        if (!*wparam) return TRUE;
        /* fall through */

    /* these contain an HFONT */
    case WM_SETFONT:
    case WM_GETFONT:
    /* these contain an HDC */
    case WM_ERASEBKGND:
    case WM_ICONERASEBKGND:
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR:
    case WM_CTLCOLORSTATIC:
    case WM_PRINT:
    case WM_PRINTCLIENT:
    /* these contain an HGLOBAL */
    case WM_PAINTCLIPBOARD:
    case WM_SIZECLIPBOARD:
    /* these contain HICON */
    case WM_GETICON:
    case WM_SETICON:
    case WM_QUERYDRAGICON:
    case WM_QUERYPARKICON:
    /* these contain pointers */
    case WM_DROPOBJECT:
    case WM_QUERYDROPOBJECT:
    case WM_DRAGLOOP:
    case WM_DRAGSELECT:
    case WM_DRAGMOVE:
        FIXME( "msg %x (%s) not supported yet\n", message, debugstr_msg_name( message, hwnd ));
        return FALSE;

    default:
        return TRUE;  /* message doesn't need any unpacking */
    }

    /* default exit for most messages: check minsize and store buffer in lparam */
    if (size < minsize) return FALSE;
    *lparam = (LPARAM)*buffer;
    return TRUE;
}

/***********************************************************************
 *           pack_message
 *
 * Pack a message for sending to another process.
 * Return the size of the data we expect in the message reply.
 * Set data->count to -1 if there is an error.
 */
static size_t pack_message( HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                            struct packed_message *data )
{
    data->count = 0;
    switch(message)
    {
    case WM_NCCREATE:
    case WM_CREATE:
    {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        data->ps.cs.lpCreateParams = pack_ptr( cs->lpCreateParams );
        data->ps.cs.hInstance      = pack_ptr( cs->hInstance );
        data->ps.cs.hMenu          = wine_server_user_handle( cs->hMenu );
        data->ps.cs.hwndParent     = wine_server_user_handle( cs->hwndParent );
        data->ps.cs.cy             = cs->cy;
        data->ps.cs.cx             = cs->cx;
        data->ps.cs.y              = cs->y;
        data->ps.cs.x              = cs->x;
        data->ps.cs.style          = cs->style;
        data->ps.cs.dwExStyle      = cs->dwExStyle;
        data->ps.cs.lpszName       = pack_ptr( cs->lpszName );
        data->ps.cs.lpszClass      = pack_ptr( cs->lpszClass );
        push_data( data, &data->ps.cs, sizeof(data->ps.cs) );
        if (!IS_INTRESOURCE(cs->lpszName)) push_string( data, cs->lpszName );
        if (!IS_INTRESOURCE(cs->lpszClass)) push_string( data, cs->lpszClass );
        return sizeof(data->ps.cs);
    }
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        return wparam * sizeof(WCHAR);
    case WM_WININICHANGE:
        if (lparam) push_string(data, (LPWSTR)lparam );
        return 0;
    case WM_SETTEXT:
    case WM_DEVMODECHANGE:
    case CB_DIR:
    case LB_DIR:
    case LB_ADDFILE:
    case EM_REPLACESEL:
        push_string( data, (LPWSTR)lparam );
        return 0;
    case WM_GETMINMAXINFO:
        push_data( data, (MINMAXINFO *)lparam, sizeof(MINMAXINFO) );
        return sizeof(MINMAXINFO);
    case WM_DRAWITEM:
    {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lparam;
        data->ps.dis.CtlType    = dis->CtlType;
        data->ps.dis.CtlID      = dis->CtlID;
        data->ps.dis.itemID     = dis->itemID;
        data->ps.dis.itemAction = dis->itemAction;
        data->ps.dis.itemState  = dis->itemState;
        data->ps.dis.hwndItem   = wine_server_user_handle( dis->hwndItem );
        data->ps.dis.hDC        = wine_server_user_handle( dis->hDC );  /* FIXME */
        data->ps.dis.rcItem     = dis->rcItem;
        data->ps.dis.itemData   = dis->itemData;
        push_data( data, &data->ps.dis, sizeof(data->ps.dis) );
        return 0;
    }
    case WM_MEASUREITEM:
    {
        MEASUREITEMSTRUCT *mis = (MEASUREITEMSTRUCT *)lparam;
        data->ps.mis.CtlType    = mis->CtlType;
        data->ps.mis.CtlID      = mis->CtlID;
        data->ps.mis.itemID     = mis->itemID;
        data->ps.mis.itemWidth  = mis->itemWidth;
        data->ps.mis.itemHeight = mis->itemHeight;
        data->ps.mis.itemData   = mis->itemData;
        push_data( data, &data->ps.mis, sizeof(data->ps.mis) );
        return sizeof(data->ps.mis);
    }
    case WM_DELETEITEM:
    {
        DELETEITEMSTRUCT *dls = (DELETEITEMSTRUCT *)lparam;
        data->ps.dls.CtlType    = dls->CtlType;
        data->ps.dls.CtlID      = dls->CtlID;
        data->ps.dls.itemID     = dls->itemID;
        data->ps.dls.hwndItem   = wine_server_user_handle( dls->hwndItem );
        data->ps.dls.itemData   = dls->itemData;
        push_data( data, &data->ps.dls, sizeof(data->ps.dls) );
        return 0;
    }
    case WM_COMPAREITEM:
    {
        COMPAREITEMSTRUCT *cis = (COMPAREITEMSTRUCT *)lparam;
        data->ps.cis.CtlType    = cis->CtlType;
        data->ps.cis.CtlID      = cis->CtlID;
        data->ps.cis.hwndItem   = wine_server_user_handle( cis->hwndItem );
        data->ps.cis.itemID1    = cis->itemID1;
        data->ps.cis.itemData1  = cis->itemData1;
        data->ps.cis.itemID2    = cis->itemID2;
        data->ps.cis.itemData2  = cis->itemData2;
        data->ps.cis.dwLocaleId = cis->dwLocaleId;
        push_data( data, &data->ps.cis, sizeof(data->ps.cis) );
        return 0;
    }
    case WM_WINE_SETWINDOWPOS:
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
    {
        WINDOWPOS *wp = (WINDOWPOS *)lparam;
        data->ps.wp.hwnd            = wine_server_user_handle( wp->hwnd );
        data->ps.wp.hwndInsertAfter = wine_server_user_handle( wp->hwndInsertAfter );
        data->ps.wp.x               = wp->x;
        data->ps.wp.y               = wp->y;
        data->ps.wp.cx              = wp->cx;
        data->ps.wp.cy              = wp->cy;
        data->ps.wp.flags           = wp->flags;
        push_data( data, &data->ps.wp, sizeof(data->ps.wp) );
        return sizeof(data->ps.wp);
    }
    case WM_COPYDATA:
    {
        COPYDATASTRUCT *cds = (COPYDATASTRUCT *)lparam;
        data->ps.cds.cbData = cds->cbData;
        data->ps.cds.dwData = cds->dwData;
        data->ps.cds.lpData = pack_ptr( cds->lpData );
        push_data( data, &data->ps.cds, sizeof(data->ps.cds) );
        if (cds->lpData) push_data( data, cds->lpData, cds->cbData );
        return 0;
    }
    case WM_NOTIFY:
        /* WM_NOTIFY cannot be sent across processes (MSDN) */
        data->count = -1;
        return 0;
    case WM_HELP:
    {
        HELPINFO *hi = (HELPINFO *)lparam;
        data->ps.hi.iContextType = hi->iContextType;
        data->ps.hi.iCtrlId      = hi->iCtrlId;
        data->ps.hi.hItemHandle  = wine_server_user_handle( hi->hItemHandle );
        data->ps.hi.dwContextId  = hi->dwContextId;
        data->ps.hi.MousePos     = hi->MousePos;
        push_data( data, &data->ps.hi, sizeof(data->ps.hi) );
        return 0;
    }
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
        push_data( data, (STYLESTRUCT *)lparam, sizeof(STYLESTRUCT) );
        return 0;
    case WM_NCCALCSIZE:
        if (!wparam)
        {
            push_data( data, (RECT *)lparam, sizeof(RECT) );
            return sizeof(RECT);
        }
        else
        {
            NCCALCSIZE_PARAMS *ncp = (NCCALCSIZE_PARAMS *)lparam;
            data->ps.ncp.rgrc[0]         = ncp->rgrc[0];
            data->ps.ncp.rgrc[1]         = ncp->rgrc[1];
            data->ps.ncp.rgrc[2]         = ncp->rgrc[2];
            data->ps.ncp.hwnd            = wine_server_user_handle( ncp->lppos->hwnd );
            data->ps.ncp.hwndInsertAfter = wine_server_user_handle( ncp->lppos->hwndInsertAfter );
            data->ps.ncp.x               = ncp->lppos->x;
            data->ps.ncp.y               = ncp->lppos->y;
            data->ps.ncp.cx              = ncp->lppos->cx;
            data->ps.ncp.cy              = ncp->lppos->cy;
            data->ps.ncp.flags           = ncp->lppos->flags;
            push_data( data, &data->ps.ncp, sizeof(data->ps.ncp) );
            return sizeof(data->ps.ncp);
        }
    case WM_GETDLGCODE:
        if (lparam)
        {
            MSG *msg = (MSG *)lparam;
            data->ps.msg.hwnd    = wine_server_user_handle( msg->hwnd );
            data->ps.msg.message = msg->message;
            data->ps.msg.wParam  = msg->wParam;
            data->ps.msg.lParam  = msg->lParam;
            data->ps.msg.time    = msg->time;
            data->ps.msg.pt      = msg->pt;
            push_data( data, &data->ps.msg, sizeof(data->ps.msg) );
            return sizeof(data->ps.msg);
        }
        return 0;
    case SBM_SETSCROLLINFO:
        push_data( data, (SCROLLINFO *)lparam, sizeof(SCROLLINFO) );
        return 0;
    case SBM_GETSCROLLINFO:
        push_data( data, (SCROLLINFO *)lparam, sizeof(SCROLLINFO) );
        return sizeof(SCROLLINFO);
    case SBM_GETSCROLLBARINFO:
    {
        const SCROLLBARINFO *info = (const SCROLLBARINFO *)lparam;
        size_t size = min( info->cbSize, sizeof(SCROLLBARINFO) );
        push_data( data, info, size );
        return size;
    }
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
    {
        size_t size = 0;
        if (wparam) size += sizeof(DWORD);
        if (lparam) size += sizeof(DWORD);
        return size;
    }
    case EM_GETRECT:
    case LB_GETITEMRECT:
    case CB_GETDROPPEDCONTROLRECT:
        return sizeof(RECT);
    case EM_SETRECT:
    case EM_SETRECTNP:
        push_data( data, (RECT *)lparam, sizeof(RECT) );
        return 0;
    case EM_GETLINE:
    {
        WORD *pw = (WORD *)lparam;
        push_data( data, pw, sizeof(*pw) );
        return *pw * sizeof(WCHAR);
    }
    case EM_SETTABSTOPS:
    case LB_SETTABSTOPS:
        if (wparam) push_data( data, (UINT *)lparam, sizeof(UINT) * wparam );
        return 0;
    case CB_ADDSTRING:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING:
        if (combobox_has_strings( hwnd )) push_string( data, (LPWSTR)lparam );
        return 0;
    case CB_GETLBTEXT:
        if (!combobox_has_strings( hwnd )) return sizeof(ULONG_PTR);
        return (send_message( hwnd, CB_GETLBTEXTLEN, wparam, 0 ) + 1) * sizeof(WCHAR);
    case CB_GETCOMBOBOXINFO:
        return sizeof(data->ps.cbi);
    case LB_ADDSTRING:
    case LB_INSERTSTRING:
    case LB_FINDSTRING:
    case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING:
        if (listbox_has_strings( hwnd )) push_string( data, (LPWSTR)lparam );
        return 0;
    case LB_GETTEXT:
        if (!listbox_has_strings( hwnd )) return sizeof(ULONG_PTR);
        return (send_message( hwnd, LB_GETTEXTLEN, wparam, 0 ) + 1) * sizeof(WCHAR);
    case LB_GETSELITEMS:
        return wparam * sizeof(UINT);
    case WM_NEXTMENU:
    {
        MDINEXTMENU *mnm = (MDINEXTMENU *)lparam;
        data->ps.mnm.hmenuIn   = wine_server_user_handle( mnm->hmenuIn );
        data->ps.mnm.hmenuNext = wine_server_user_handle( mnm->hmenuNext );
        data->ps.mnm.hwndNext  = wine_server_user_handle( mnm->hwndNext );
        push_data( data, &data->ps.mnm, sizeof(data->ps.mnm) );
        return sizeof(data->ps.mnm);
    }
    case WM_SIZING:
    case WM_MOVING:
        push_data( data, (RECT *)lparam, sizeof(RECT) );
        return sizeof(RECT);
    case WM_MDICREATE:
    {
        MDICREATESTRUCTW *mcs = (MDICREATESTRUCTW *)lparam;
        data->ps.mcs.szClass = pack_ptr( mcs->szClass );
        data->ps.mcs.szTitle = pack_ptr( mcs->szTitle );
        data->ps.mcs.hOwner  = pack_ptr( mcs->hOwner );
        data->ps.mcs.x       = mcs->x;
        data->ps.mcs.y       = mcs->y;
        data->ps.mcs.cx      = mcs->cx;
        data->ps.mcs.cy      = mcs->cy;
        data->ps.mcs.style   = mcs->style;
        data->ps.mcs.lParam  = mcs->lParam;
        push_data( data, &data->ps.mcs, sizeof(data->ps.mcs) );
        if (!IS_INTRESOURCE(mcs->szClass)) push_string( data, mcs->szClass );
        if (!IS_INTRESOURCE(mcs->szTitle)) push_string( data, mcs->szTitle );
        return sizeof(data->ps.mcs);
    }
    case WM_MDIGETACTIVE:
        if (lparam) return sizeof(BOOL);
        return 0;
    case WM_DEVICECHANGE:
    {
        DEV_BROADCAST_HDR *header = (DEV_BROADCAST_HDR *)lparam;
        if ((wparam & 0x8000) && header) push_data( data, header, header->dbch_size );
        return 0;
    }
    case WM_WINE_KEYBOARD_LL_HOOK:
    {
        struct hook_extra_info *h_extra = (struct hook_extra_info *)lparam;
        data->ps.hook.handle = wine_server_user_handle( h_extra->handle );
        push_data( data, &data->ps.hook, sizeof(data->ps.hook) );
        push_data( data, (LPVOID)h_extra->lparam, sizeof(KBDLLHOOKSTRUCT) );
        return 0;
    }
    case WM_WINE_MOUSE_LL_HOOK:
    {
        struct hook_extra_info *h_extra = (struct hook_extra_info *)lparam;
        data->ps.hook.handle = wine_server_user_handle( h_extra->handle );
        push_data( data, &data->ps.hook, sizeof(data->ps.hook) );
        push_data( data, (LPVOID)h_extra->lparam, sizeof(MSLLHOOKSTRUCT) );
        return 0;
    }
    case WM_NCPAINT:
        if (wparam <= 1) return 0;
        FIXME( "WM_NCPAINT hdc packing not supported yet\n" );
        data->count = -1;
        return 0;
    case WM_PAINT:
        if (!wparam) return 0;
        /* fall through */

    /* these contain an HFONT */
    case WM_SETFONT:
    case WM_GETFONT:
    /* these contain an HDC */
    case WM_ERASEBKGND:
    case WM_ICONERASEBKGND:
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSCROLLBAR:
    case WM_CTLCOLORSTATIC:
    case WM_PRINT:
    case WM_PRINTCLIENT:
    /* these contain an HGLOBAL */
    case WM_PAINTCLIPBOARD:
    case WM_SIZECLIPBOARD:
    /* these contain HICON */
    case WM_GETICON:
    case WM_SETICON:
    case WM_QUERYDRAGICON:
    case WM_QUERYPARKICON:
    /* these contain pointers */
    case WM_DROPOBJECT:
    case WM_QUERYDROPOBJECT:
    case WM_DRAGLOOP:
    case WM_DRAGSELECT:
    case WM_DRAGMOVE:
        FIXME( "msg %x (%s) not supported yet\n", message, debugstr_msg_name(message, hwnd) );
        data->count = -1;
        return 0;
    }
    return 0;
}

/***********************************************************************
 *           pack_reply
 *
 * Pack a reply to a message for sending to another process.
 */
static void pack_reply( HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                        LRESULT res, struct packed_message *data )
{
    data->count = 0;
    switch(message)
    {
    case WM_NCCREATE:
    case WM_CREATE:
    {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        data->ps.cs.lpCreateParams = (ULONG_PTR)cs->lpCreateParams;
        data->ps.cs.hInstance      = (ULONG_PTR)cs->hInstance;
        data->ps.cs.hMenu          = wine_server_user_handle( cs->hMenu );
        data->ps.cs.hwndParent     = wine_server_user_handle( cs->hwndParent );
        data->ps.cs.cy             = cs->cy;
        data->ps.cs.cx             = cs->cx;
        data->ps.cs.y              = cs->y;
        data->ps.cs.x              = cs->x;
        data->ps.cs.style          = cs->style;
        data->ps.cs.dwExStyle      = cs->dwExStyle;
        data->ps.cs.lpszName       = (ULONG_PTR)cs->lpszName;
        data->ps.cs.lpszClass      = (ULONG_PTR)cs->lpszClass;
        push_data( data, &data->ps.cs, sizeof(data->ps.cs) );
        break;
    }
    case WM_GETTEXT:
    case CB_GETLBTEXT:
    case LB_GETTEXT:
        push_data( data, (WCHAR *)lparam, (res + 1) * sizeof(WCHAR) );
        break;
    case CB_GETCOMBOBOXINFO:
    {
        COMBOBOXINFO *cbi = (COMBOBOXINFO *)lparam;
        data->ps.cbi.rcItem         = cbi->rcItem;
        data->ps.cbi.rcButton       = cbi->rcButton;
        data->ps.cbi.stateButton    = cbi->stateButton;
        data->ps.cbi.hwndCombo      = wine_server_user_handle( cbi->hwndCombo );
        data->ps.cbi.hwndItem       = wine_server_user_handle( cbi->hwndItem );
        data->ps.cbi.hwndList       = wine_server_user_handle( cbi->hwndList );
        push_data( data, &data->ps.cbi, sizeof(data->ps.cbi) );
        break;
    }
    case WM_GETMINMAXINFO:
        push_data( data, (MINMAXINFO *)lparam, sizeof(MINMAXINFO) );
        break;
    case WM_MEASUREITEM:
    {
        MEASUREITEMSTRUCT *mis = (MEASUREITEMSTRUCT *)lparam;
        data->ps.mis.CtlType    = mis->CtlType;
        data->ps.mis.CtlID      = mis->CtlID;
        data->ps.mis.itemID     = mis->itemID;
        data->ps.mis.itemWidth  = mis->itemWidth;
        data->ps.mis.itemHeight = mis->itemHeight;
        data->ps.mis.itemData   = mis->itemData;
        push_data( data, &data->ps.mis, sizeof(data->ps.mis) );
        break;
    }
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
    {
        WINDOWPOS *wp = (WINDOWPOS *)lparam;
        data->ps.wp.hwnd            = wine_server_user_handle( wp->hwnd );
        data->ps.wp.hwndInsertAfter = wine_server_user_handle( wp->hwndInsertAfter );
        data->ps.wp.x               = wp->x;
        data->ps.wp.y               = wp->y;
        data->ps.wp.cx              = wp->cx;
        data->ps.wp.cy              = wp->cy;
        data->ps.wp.flags           = wp->flags;
        push_data( data, &data->ps.wp, sizeof(data->ps.wp) );
        break;
    }
    case SBM_GETSCROLLINFO:
        push_data( data, (SCROLLINFO *)lparam, sizeof(SCROLLINFO) );
        break;
    case EM_GETRECT:
    case LB_GETITEMRECT:
    case CB_GETDROPPEDCONTROLRECT:
    case WM_SIZING:
    case WM_MOVING:
        push_data( data, (RECT *)lparam, sizeof(RECT) );
        break;
    case EM_GETLINE:
    {
        WORD *ptr = (WORD *)lparam;
        push_data( data, ptr, ptr[-1] * sizeof(WCHAR) );
        break;
    }
    case LB_GETSELITEMS:
        push_data( data, (UINT *)lparam, wparam * sizeof(UINT) );
        break;
    case WM_MDIGETACTIVE:
        if (lparam) push_data( data, (BOOL *)lparam, sizeof(BOOL) );
        break;
    case WM_NCCALCSIZE:
        if (!wparam)
            push_data( data, (RECT *)lparam, sizeof(RECT) );
        else
        {
            NCCALCSIZE_PARAMS *ncp = (NCCALCSIZE_PARAMS *)lparam;
            data->ps.ncp.rgrc[0]         = ncp->rgrc[0];
            data->ps.ncp.rgrc[1]         = ncp->rgrc[1];
            data->ps.ncp.rgrc[2]         = ncp->rgrc[2];
            data->ps.ncp.hwnd            = wine_server_user_handle( ncp->lppos->hwnd );
            data->ps.ncp.hwndInsertAfter = wine_server_user_handle( ncp->lppos->hwndInsertAfter );
            data->ps.ncp.x               = ncp->lppos->x;
            data->ps.ncp.y               = ncp->lppos->y;
            data->ps.ncp.cx              = ncp->lppos->cx;
            data->ps.ncp.cy              = ncp->lppos->cy;
            data->ps.ncp.flags           = ncp->lppos->flags;
            push_data( data, &data->ps.ncp, sizeof(data->ps.ncp) );
        }
        break;
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
        if (wparam) push_data( data, (DWORD *)wparam, sizeof(DWORD) );
        if (lparam) push_data( data, (DWORD *)lparam, sizeof(DWORD) );
        break;
    case WM_NEXTMENU:
    {
        MDINEXTMENU *mnm = (MDINEXTMENU *)lparam;
        data->ps.mnm.hmenuIn   = wine_server_user_handle( mnm->hmenuIn );
        data->ps.mnm.hmenuNext = wine_server_user_handle( mnm->hmenuNext );
        data->ps.mnm.hwndNext  = wine_server_user_handle( mnm->hwndNext );
        push_data( data, &data->ps.mnm, sizeof(data->ps.mnm) );
        break;
    }
    case WM_MDICREATE:
    {
        MDICREATESTRUCTW *mcs = (MDICREATESTRUCTW *)lparam;
        data->ps.mcs.szClass = pack_ptr( mcs->szClass );
        data->ps.mcs.szTitle = pack_ptr( mcs->szTitle );
        data->ps.mcs.hOwner  = pack_ptr( mcs->hOwner );
        data->ps.mcs.x       = mcs->x;
        data->ps.mcs.y       = mcs->y;
        data->ps.mcs.cx      = mcs->cx;
        data->ps.mcs.cy      = mcs->cy;
        data->ps.mcs.style   = mcs->style;
        data->ps.mcs.lParam  = mcs->lParam;
        push_data( data, &data->ps.mcs, sizeof(data->ps.mcs) );
        break;
    }
    case WM_ASKCBFORMATNAME:
        push_data( data, (WCHAR *)lparam, (lstrlenW((WCHAR *)lparam) + 1) * sizeof(WCHAR) );
        break;
    }
}

/***********************************************************************
 *           unpack_reply
 *
 * Unpack a message reply received from another process.
 */
static void unpack_reply( HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                          void *buffer, size_t size )
{
    union packed_structs *ps = buffer;

    switch(message)
    {
    case WM_NCCREATE:
    case WM_CREATE:
        if (size >= sizeof(ps->cs))
        {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
            cs->lpCreateParams = unpack_ptr( ps->cs.lpCreateParams );
            cs->hInstance      = unpack_ptr( ps->cs.hInstance );
            cs->hMenu          = wine_server_ptr_handle( ps->cs.hMenu );
            cs->hwndParent     = wine_server_ptr_handle( ps->cs.hwndParent );
            cs->cy             = ps->cs.cy;
            cs->cx             = ps->cs.cx;
            cs->y              = ps->cs.y;
            cs->x              = ps->cs.x;
            cs->style          = ps->cs.style;
            cs->dwExStyle      = ps->cs.dwExStyle;
            /* don't allow changing name and class pointers */
        }
        break;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        memcpy( (WCHAR *)lparam, buffer, min( wparam*sizeof(WCHAR), size ));
        break;
    case WM_GETMINMAXINFO:
        memcpy( (MINMAXINFO *)lparam, buffer, min( sizeof(MINMAXINFO), size ));
        break;
    case WM_MEASUREITEM:
        if (size >= sizeof(ps->mis))
        {
            MEASUREITEMSTRUCT *mis = (MEASUREITEMSTRUCT *)lparam;
            mis->CtlType    = ps->mis.CtlType;
            mis->CtlID      = ps->mis.CtlID;
            mis->itemID     = ps->mis.itemID;
            mis->itemWidth  = ps->mis.itemWidth;
            mis->itemHeight = ps->mis.itemHeight;
            mis->itemData   = (ULONG_PTR)unpack_ptr( ps->mis.itemData );
        }
        break;
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
        if (size >= sizeof(ps->wp))
        {
            WINDOWPOS *wp = (WINDOWPOS *)lparam;
            wp->hwnd            = wine_server_ptr_handle( ps->wp.hwnd );
            wp->hwndInsertAfter = wine_server_ptr_handle( ps->wp.hwndInsertAfter );
            wp->x               = ps->wp.x;
            wp->y               = ps->wp.y;
            wp->cx              = ps->wp.cx;
            wp->cy              = ps->wp.cy;
            wp->flags           = ps->wp.flags;
        }
        break;
    case SBM_GETSCROLLINFO:
        memcpy( (SCROLLINFO *)lparam, buffer, min( sizeof(SCROLLINFO), size ));
        break;
    case SBM_GETSCROLLBARINFO:
        memcpy( (SCROLLBARINFO *)lparam, buffer, min( sizeof(SCROLLBARINFO), size ));
        break;
    case EM_GETRECT:
    case CB_GETDROPPEDCONTROLRECT:
    case LB_GETITEMRECT:
    case WM_SIZING:
    case WM_MOVING:
        memcpy( (RECT *)lparam, buffer, min( sizeof(RECT), size ));
        break;
    case EM_GETLINE:
        size = min( size, (size_t)*(WORD *)lparam );
        memcpy( (WCHAR *)lparam, buffer, size );
        break;
    case LB_GETSELITEMS:
        memcpy( (UINT *)lparam, buffer, min( wparam*sizeof(UINT), size ));
        break;
    case LB_GETTEXT:
    case CB_GETLBTEXT:
        memcpy( (WCHAR *)lparam, buffer, size );
        break;
    case CB_GETCOMBOBOXINFO:
        if (lparam && size >= sizeof(ps->cbi) &&
            ((COMBOBOXINFO*)lparam)->cbSize == sizeof(COMBOBOXINFO))
        {
            COMBOBOXINFO *cbi = (COMBOBOXINFO *)lparam;
            cbi->rcItem         = ps->cbi.rcItem;
            cbi->rcButton       = ps->cbi.rcButton;
            cbi->stateButton    = ps->cbi.stateButton;
            cbi->hwndCombo      = wine_server_ptr_handle( ps->cbi.hwndCombo );
            cbi->hwndItem       = wine_server_ptr_handle( ps->cbi.hwndItem );
            cbi->hwndList       = wine_server_ptr_handle( ps->cbi.hwndList );
        }
        break;
    case WM_NEXTMENU:
        if (size >= sizeof(ps->mnm))
        {
            MDINEXTMENU *mnm = (MDINEXTMENU *)lparam;
            mnm->hmenuIn   = wine_server_ptr_handle( ps->mnm.hmenuIn );
            mnm->hmenuNext = wine_server_ptr_handle( ps->mnm.hmenuNext );
            mnm->hwndNext  = wine_server_ptr_handle( ps->mnm.hwndNext );
        }
        break;
    case WM_MDIGETACTIVE:
        if (lparam) memcpy( (BOOL *)lparam, buffer, min( sizeof(BOOL), size ));
        break;
    case WM_NCCALCSIZE:
        if (!wparam)
            memcpy( (RECT *)lparam, buffer, min( sizeof(RECT), size ));
        else if (size >= sizeof(ps->ncp))
        {
            NCCALCSIZE_PARAMS *ncp = (NCCALCSIZE_PARAMS *)lparam;
            ncp->rgrc[0]                = ps->ncp.rgrc[0];
            ncp->rgrc[1]                = ps->ncp.rgrc[1];
            ncp->rgrc[2]                = ps->ncp.rgrc[2];
            ncp->lppos->hwnd            = wine_server_ptr_handle( ps->ncp.hwnd );
            ncp->lppos->hwndInsertAfter = wine_server_ptr_handle( ps->ncp.hwndInsertAfter );
            ncp->lppos->x               = ps->ncp.x;
            ncp->lppos->y               = ps->ncp.y;
            ncp->lppos->cx              = ps->ncp.cx;
            ncp->lppos->cy              = ps->ncp.cy;
            ncp->lppos->flags           = ps->ncp.flags;
        }
        break;
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
        if (wparam)
        {
            memcpy( (DWORD *)wparam, buffer, min( sizeof(DWORD), size ));
            if (size <= sizeof(DWORD)) break;
            size -= sizeof(DWORD);
            buffer = (DWORD *)buffer + 1;
        }
        if (lparam) memcpy( (DWORD *)lparam, buffer, min( sizeof(DWORD), size ));
        break;
    case WM_MDICREATE:
        if (size >= sizeof(ps->mcs))
        {
            MDICREATESTRUCTW *mcs = (MDICREATESTRUCTW *)lparam;
            mcs->hOwner  = unpack_ptr( ps->mcs.hOwner );
            mcs->x       = ps->mcs.x;
            mcs->y       = ps->mcs.y;
            mcs->cx      = ps->mcs.cx;
            mcs->cy      = ps->mcs.cy;
            mcs->style   = ps->mcs.style;
            mcs->lParam  = (LPARAM)unpack_ptr( ps->mcs.lParam );
            /* don't allow changing class and title pointers */
        }
        break;
    default:
        ERR( "should not happen: unexpected message %x\n", message );
        break;
    }
}

static size_t char_size( BOOL ansi )
{
    return ansi ? sizeof(char) : sizeof(WCHAR);
}

static size_t string_size( const void *str, BOOL ansi )
{
    return ansi ? strlen( str ) + 1 : (wcslen( str ) + 1) * sizeof(WCHAR);
}

static size_t copy_string( void *ptr, const void *str, BOOL ansi )
{
    size_t size = string_size( str, ansi );
    memcpy( ptr, str, size );
    return size;
}

/***********************************************************************
 *           user_message_size
 *
 * Calculate size of packed message buffer.
 */
size_t user_message_size( HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam,
                          BOOL other_process, BOOL ansi, size_t *reply_size )
{
    const void *lparam_ptr = (const void *)lparam;
    size_t size = 0;

    /* Windows provices space for at least 2048 bytes for string getters, which
     * mitigates problems with buffer overflows. */
    static const size_t min_string_buffer_size = 2048;

    switch (message)
    {
    case WM_NCCREATE:
    case WM_CREATE:
    {
        const CREATESTRUCTW *cs = lparam_ptr;
        size = sizeof(*cs);
        if (!IS_INTRESOURCE(cs->lpszName))  size += string_size( cs->lpszName, ansi );
        if (!IS_INTRESOURCE(cs->lpszClass)) size += string_size( cs->lpszClass, ansi );
        break;
    }
    case WM_NCCALCSIZE:
        size = wparam ? sizeof(NCCALCSIZE_PARAMS) + sizeof(WINDOWPOS) : sizeof(RECT);
        break;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        *reply_size = wparam * char_size( ansi );
        return max( *reply_size, min_string_buffer_size );
    case WM_WININICHANGE:
    case WM_SETTEXT:
    case WM_DEVMODECHANGE:
    case CB_DIR:
    case LB_DIR:
    case LB_ADDFILE:
    case EM_REPLACESEL:
    case CB_ADDSTRING:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING:
    case LB_ADDSTRING:
    case LB_INSERTSTRING:
    case LB_FINDSTRING:
    case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING:
        if (other_process && lparam) size = string_size( lparam_ptr, ansi );
        break;
    case WM_GETMINMAXINFO:
        size = sizeof(MINMAXINFO);
        break;
    case WM_DRAWITEM:
        size = sizeof(DRAWITEMSTRUCT);
        break;
    case WM_MEASUREITEM:
        size = sizeof(MEASUREITEMSTRUCT);
        break;
    case WM_DELETEITEM:
        size = sizeof(DELETEITEMSTRUCT);
        break;
    case WM_COMPAREITEM:
        size = sizeof(COMPAREITEMSTRUCT);
        break;
    case WM_WINDOWPOSCHANGING:
    case WM_WINDOWPOSCHANGED:
        size = sizeof(WINDOWPOS);
        break;
    case WM_COPYDATA:
    {
        const COPYDATASTRUCT *cds = lparam_ptr;
        /* If cbData <= 2048 bytes, pack the data at the end of the message. Otherwise, pack the data
         * in an extra user buffer to avoid potential stack overflows when calling KeUserModeCallback()
         * because cbData can be very large. Manual tests of KiUserCallbackDispatcher() when receiving
         * WM_COPYDATA messages show that Windows does similar things */
        size = cds->cbData <= 2048 ? sizeof(*cds) + cds->cbData : sizeof(*cds);
        break;
    }
    case WM_HELP:
        size = sizeof(HELPINFO);
        break;
    case WM_STYLECHANGING:
    case WM_STYLECHANGED:
        size = sizeof(STYLESTRUCT);
        break;
    case WM_GETDLGCODE:
        if (lparam) size = sizeof(MSG);
        break;
    case SBM_SETSCROLLINFO:
    case SBM_GETSCROLLINFO:
        size = sizeof(SCROLLINFO);
        break;
    case SBM_GETSCROLLBARINFO:
        size = sizeof(SCROLLBARINFO);
        break;
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
        size = 2 * sizeof(DWORD);
        break;
    case WM_SIZING:
    case WM_MOVING:
    case EM_GETRECT:
    case LB_GETITEMRECT:
    case CB_GETDROPPEDCONTROLRECT:
    case EM_SETRECT:
    case EM_SETRECTNP:
        size = sizeof(RECT);
        break;
    case EM_GETLINE:
        size = max( *(WORD *)lparam * char_size( ansi ), sizeof(WORD) );
        break;
    case EM_SETTABSTOPS:
    case LB_SETTABSTOPS:
        size = wparam * sizeof(UINT);
        break;
    case CB_GETLBTEXT:
    {
        size_t len = send_message_timeout( hwnd, CB_GETLBTEXTLEN, wparam, 0, SMTO_NORMAL, 0, ansi );
        *reply_size = (len + 1) * char_size( ansi );
        return max( *reply_size, min_string_buffer_size );
    }
    case LB_GETTEXT:
    {
        size_t len = send_message_timeout( hwnd, LB_GETTEXTLEN, wparam, 0, SMTO_NORMAL, 0, ansi );
        *reply_size = (len + 1) * char_size( ansi );
        return max( *reply_size, min_string_buffer_size );
    }
    case LB_GETSELITEMS:
        size = wparam * sizeof(UINT);
        break;
    case WM_NEXTMENU:
        size = sizeof(MDINEXTMENU);
        break;
    case WM_MDICREATE:
    {
        const MDICREATESTRUCTW *mcs = lparam_ptr;
        size = sizeof(*mcs);
        if (!IS_INTRESOURCE(mcs->szClass)) size += string_size( mcs->szClass, ansi );
        if (!IS_INTRESOURCE(mcs->szTitle)) size += string_size( mcs->szTitle, ansi );
        break;
    }
    case CB_GETCOMBOBOXINFO:
        size = sizeof(COMBOBOXINFO);
        break;
    case WM_MDIGETACTIVE:
        if (lparam) size = sizeof(BOOL);
        break;
    case WM_DEVICECHANGE:
        if ((wparam & 0x8000) && lparam)
        {
            const DEV_BROADCAST_HDR *header = lparam_ptr;
            size = header->dbch_size;
        }
        break;
    }

    return *reply_size = size;
}

/***********************************************************************
 *           pack_user_message
 *
 * Copy message to a buffer for passing to client.
 *
 * ret_extra_buffer returns an extra user buffer allocated to store large message data, for example,
 * for WM_COPYDATA. Call NtFreeVirtualMemory() for *ret_extra_buffer when done using it if it's not NULL.
 */
void pack_user_message( void *buffer, size_t size, UINT message,
                        WPARAM wparam, LPARAM lparam, BOOL ansi, void **ret_extra_buffer )
{
    const void *lparam_ptr = (const void *)lparam;
    void const *inline_ptr = (void *)0xffffffff;

    if (!size) return;

    *ret_extra_buffer = NULL;

    switch (message)
    {
    case WM_NCCREATE:
    case WM_CREATE:
    {
        CREATESTRUCTW *cs = buffer;
        char *ptr = (char *)(cs + 1);

        memcpy( cs, lparam_ptr, sizeof(*cs) );
        if (!IS_INTRESOURCE(cs->lpszName))
        {
            ptr += copy_string( ptr, cs->lpszName, ansi );
            cs->lpszName  = inline_ptr;
        }
        if (!IS_INTRESOURCE(cs->lpszClass))
        {
            copy_string( ptr, cs->lpszClass, ansi );
            cs->lpszClass = inline_ptr;
        }
        return;
    }
    case WM_NCCALCSIZE:
        if (wparam)
        {
            const NCCALCSIZE_PARAMS *ncp = lparam_ptr;
            memcpy( (char *)buffer + sizeof(*ncp), ncp->lppos, sizeof(*ncp->lppos) );
            size = sizeof(*ncp);
        }
        break;
    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        if (wparam) memset( buffer, 0, char_size( ansi ));
        return;
    case WM_COPYDATA:
    {
        const COPYDATASTRUCT *cds = lparam_ptr;

        if (!cds->lpData)
        {
            size = sizeof(*cds);
        }
        else
        {
            /* If cbData <= 2048 bytes, pack the data at the end of the message. Otherwise, pack the data
             * in an extra user buffer to avoid potential stack overflow when calling KeUserModeCallback()
             * because cbData can be very large. Manual tests of KiUserCallbackDispatcher() when receiving
             * WM_COPYDATA messages show that Windows does similar things */
            if (cds->cbData <= 2048)
            {
                memcpy( (char *)buffer + sizeof(*cds), cds->lpData, cds->cbData );
                size = sizeof(*cds);
            }
            else
            {
                COPYDATASTRUCT *tmp_cds = buffer;
                SIZE_T extra_buffer_size;
                unsigned int status;

                memcpy( tmp_cds, cds, sizeof(*cds) );

                extra_buffer_size = cds->cbData;
                status = NtAllocateVirtualMemory( GetCurrentProcess(), ret_extra_buffer, zero_bits,
                                                  &extra_buffer_size, MEM_RESERVE | MEM_COMMIT,
                                                  PAGE_READWRITE );
                if (!status)
                {
                    memcpy( *ret_extra_buffer, cds->lpData, cds->cbData );
                    tmp_cds->lpData = *ret_extra_buffer;
                }
                else
                {
                    tmp_cds->lpData = NULL;
                    tmp_cds->cbData = 0;
                }
                return;
            }
        }
        break;
    }
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
    case EM_GETRECT:
    case CB_GETDROPPEDCONTROLRECT:
        return;
    case EM_GETLINE:
        size = sizeof(WORD);
        break;
    case WM_MDICREATE:
    {
        MDICREATESTRUCTW *mcs = buffer;
        char *ptr = (char *)(mcs + 1);

        memcpy( buffer, lparam_ptr, sizeof(*mcs) );
        if (!IS_INTRESOURCE(mcs->szClass))
        {
            ptr += copy_string( ptr, mcs->szClass, ansi );
            mcs->szClass = inline_ptr;
        }
        if (!IS_INTRESOURCE(mcs->szTitle))
        {
            copy_string( ptr, mcs->szTitle, ansi );
            mcs->szTitle = inline_ptr;
        }
        return;
    }
    case CB_GETCOMBOBOXINFO:
        if (sizeof(void *) == 4)
        {
            COMBOBOXINFO *cbi = buffer;
            memcpy( cbi, lparam_ptr, sizeof(*cbi) );
            cbi->cbSize = sizeof(*cbi);
            return;
        }
        break;
    case CB_GETLBTEXT:
    case LB_GETTEXT:
        if (size) memset( buffer, 0, size );
        return;
    }

    if (size) memcpy( buffer, lparam_ptr, size );
}

/***********************************************************************
 *           copy_user_result
 *
 * Copy a message result received from client.
 */
static void copy_user_result( void *buffer, size_t size, LRESULT result, UINT message,
                              WPARAM wparam, LPARAM lparam, BOOL ansi )
{
    void *lparam_ptr = (void *)lparam;
    size_t copy_size = 0;

    if (!size) return;

    switch (message)
    {
    case WM_NCCREATE:
    case WM_CREATE:
        if (size >= sizeof(CREATESTRUCTW))
        {
            CREATESTRUCTW *dst = lparam_ptr;
            const CREATESTRUCTW *src = buffer;
            dst->lpCreateParams = src->lpCreateParams;
            dst->hInstance      = src->hInstance;
            dst->hMenu          = src->hMenu;
            dst->hwndParent     = src->hwndParent;
            dst->cy             = src->cy;
            dst->cx             = src->cx;
            dst->y              = src->y;
            dst->x              = src->x;
            dst->style          = src->style;
            dst->dwExStyle      = src->dwExStyle;
            /* don't allow changing name and class pointers */
        }
        return;
    case WM_NCCALCSIZE:
        if (wparam)
        {
            NCCALCSIZE_PARAMS *dst = lparam_ptr;
            const NCCALCSIZE_PARAMS *src = buffer;
            const WINDOWPOS *winpos = (const WINDOWPOS *)(src + 1);
            dst->rgrc[0] = src->rgrc[0];
            dst->rgrc[1] = src->rgrc[1];
            dst->rgrc[2] = src->rgrc[2];
            *dst->lppos = *winpos;
            return;
        }
        copy_size = sizeof(RECT);
        break;
    case WM_GETTEXT:
        if (!result) memset( buffer, 0, char_size( ansi ));
        copy_size = string_size( buffer, ansi );
        break;
    case CB_GETLBTEXT:
    case LB_GETTEXT:
        copy_size = size;
        break;
    case WM_ASKCBFORMATNAME:
        copy_size = string_size( buffer, ansi );
        break;
    case WM_GETMINMAXINFO:
        copy_size = sizeof(MINMAXINFO);
        break;
    case WM_MEASUREITEM:
        copy_size = sizeof(MEASUREITEMSTRUCT);
        break;
    case WM_WINDOWPOSCHANGING:
        copy_size = sizeof(WINDOWPOS);
        break;
    case WM_STYLECHANGING:
        copy_size = sizeof(STYLESTRUCT);
        break;
    case SBM_SETSCROLLINFO:
    case SBM_GETSCROLLINFO:
        copy_size = sizeof(SCROLLINFO);
        break;
    case SBM_GETSCROLLBARINFO:
        copy_size = sizeof(SCROLLBARINFO);
        break;
    case EM_GETSEL:
    case SBM_GETRANGE:
    case CB_GETEDITSEL:
        {
            DWORD *ptr = buffer;
            if (wparam) *(DWORD *)wparam = ptr[0];
            if (lparam) *(DWORD *)lparam = ptr[1];
            break;
        }
    case WM_SIZING:
    case WM_MOVING:
    case EM_GETRECT:
    case EM_SETRECT:
    case EM_SETRECTNP:
    case LB_GETITEMRECT:
    case CB_GETDROPPEDCONTROLRECT:
        copy_size = sizeof(RECT);
        break;
    case EM_GETLINE:
        copy_size = string_size( buffer, ansi );
        break;
    case LB_GETSELITEMS:
        copy_size = wparam * sizeof(UINT);
        break;
    case WM_NEXTMENU:
        copy_size = sizeof(MDINEXTMENU);
        break;
    case CB_GETCOMBOBOXINFO:
        if (sizeof(void *) == 4)
        {
            COMBOBOXINFO *cbi = lparam_ptr;
            memcpy( cbi, buffer, size );
            cbi->cbSize = sizeof(*cbi);
            return;
        }
        copy_size = sizeof(COMBOBOXINFO);
        break;
    case WM_MDIGETACTIVE:
        if (lparam) copy_size = sizeof(BOOL);
        break;
    default:
        return;
    }

    if (copy_size > size) copy_size = size;
    if (copy_size) memcpy( lparam_ptr, buffer, copy_size );
}

/***********************************************************************
 *           reply_message
 *
 * Send a reply to a sent message.
 */
static void reply_message( struct received_message_info *info, LRESULT result, MSG *msg )
{
    struct packed_message data;
    int i, replied = info->flags & ISMEX_REPLIED;
    BOOL remove = msg != NULL;

    if (info->flags & ISMEX_NOTIFY) return;  /* notify messages don't get replies */
    if (!remove && replied) return;  /* replied already */

    memset( &data, 0, sizeof(data) );
    info->flags |= ISMEX_REPLIED;
    if (info == get_user_thread_info()->receive_info)
        NtUserGetThreadInfo()->receive_flags = info->flags;

    if (info->type == MSG_OTHER_PROCESS && !replied)
    {
        if (!msg) msg = &info->msg;
        pack_reply( msg->hwnd, msg->message, msg->wParam, msg->lParam, result, &data );
    }

    SERVER_START_REQ( reply_message )
    {
        req->result = result;
        /* (2: sure that it is there when this returns - the sender of a SendMessageCallback does not wait, and may be told by other means) */
        req->remove = remove | (info->type == MSG_CALLBACK && !replied ? 2 : 0);
        for (i = 0; i < data.count; i++) wine_server_add_data( req, data.data[i], data.size[i] );
        wine_server_call( req );
    }
    SERVER_END_REQ;
}

/***********************************************************************
 *           NtUserReplyMessage  (win32u.@)
 *
 * Send a reply to a sent message and update thread receive info.
 */
BOOL WINAPI NtUserReplyMessage( LRESULT result )
{
    struct user_thread_info *thread_info = get_user_thread_info();
    struct received_message_info *info = thread_info->receive_info;

    if (!info) return FALSE;
    reply_message( info, result, NULL );
    return TRUE;
}

/***********************************************************************
 *           reply_winproc_result
 *
 * Send a reply to a sent message and update thread receive info.
 */
static BOOL reply_winproc_result( LRESULT result, HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam )
{
    struct user_thread_info *thread_info = get_user_thread_info();
    struct received_message_info *info = thread_info->receive_info;
    MSG msg;

    if (!info) return FALSE;

    msg.hwnd = hwnd;
    msg.message = message;
    msg.wParam = wparam;
    msg.lParam = lparam;
    reply_message( info, result, &msg );

    thread_info->receive_info = info->prev;
    thread_info->client_info.receive_flags = info->prev ? info->prev->flags : ISMEX_NOSEND;
    return TRUE;
}

/***********************************************************************
 *           handle_internal_message
 *
 * Handle an internal Wine message instead of calling the window proc.
 */
static LRESULT handle_internal_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch(msg)
    {
    case WM_WINE_DESTROYWINDOW:
        return destroy_window( hwnd );
    case WM_WINE_SETWINDOWPOS:
        if (is_desktop_window( hwnd )) return 0;
        return set_window_pos( (WINDOWPOS *)lparam, 0, 0 );
    case WM_WINE_SHOWWINDOW:
        if (is_desktop_window( hwnd )) return 0;
        return NtUserShowWindow( hwnd, wparam );
    case WM_WINE_MYOS_TITLE_CHANGED:
        myos_take_server_text( hwnd );
        return 0;
    case WM_WINE_MYOS_KEYBOARD:
        myos_keyboard_changed( hwnd );
        return 0;
    case WM_WINE_MYOS_DISPATCH:
        core_port_ask( hwnd );
        return 0;
    case WM_WINE_MYOS_PLACEMENT:
        return myos_take_placement( hwnd, wparam, lparam );
    case WM_WINE_MYOS_TOPMOST_CHANGED:
        myos_take_server_topmost( hwnd );
        return 0;
    case WM_WINE_SETPARENT:
        if (is_desktop_window( hwnd )) return 0;
        return HandleToUlong( NtUserSetParent( hwnd, UlongToHandle(wparam) ));
    case WM_WINE_SETWINDOWLONG:
        return set_window_long( hwnd, (short)LOWORD(wparam), HIWORD(wparam), lparam, FALSE );
    case WM_WINE_SETSTYLE:
        if (is_desktop_window( hwnd )) return 0;
        return set_window_style_bits( hwnd, wparam, lparam );
    case WM_WINE_SETACTIVEWINDOW:
    {
        HWND prev;

        if (!wparam && NtUserGetForegroundWindow() == hwnd) return 0;
        if (!wparam) myos_cancel_mode();
        else myos_caption_on( (HWND)wparam );
        if (!set_active_window( (HWND)wparam, &prev, FALSE, TRUE, lparam )) return 0;
        return (LRESULT)prev;
    }
    case WM_WINE_KEYBOARD_LL_HOOK:
    case WM_WINE_MOUSE_LL_HOOK:
    {
        struct hook_extra_info *h_extra = (struct hook_extra_info *)lparam;

        return call_current_hook( h_extra->handle, HC_ACTION, wparam, h_extra->lparam );
    }
    case WM_WINE_CLIPCURSOR:
        /* non-hardware message, posted on display mode change to trigger fullscreen
           clipping or to the desktop window to forcefully release the cursor grabs */
        if (wparam & SET_CURSOR_FSCLIP) return clip_fullscreen_window( hwnd, FALSE );
        return process_wine_clipcursor( hwnd, wparam, lparam );
    case WM_WINE_SETCURSOR:
        FIXME( "Unexpected non-hardware WM_WINE_SETCURSOR message\n" );
        return FALSE;
    case WM_WINE_IME_NOTIFY:
    {
        HWND ime_hwnd = get_default_ime_window( hwnd );
        if (!ime_hwnd || ime_hwnd == NtUserGetParent( hwnd )) return 0;
        return send_message( ime_hwnd, WM_IME_NOTIFY, wparam, lparam );
    }
    case WM_WINE_WINDOW_STATE_CHANGED:
    {
        UINT state_cmd, swp_flags;
        RECT window_rect;
        HWND foreground;

        if (!user_driver->pGetWindowStateUpdates( hwnd, &state_cmd, &swp_flags, &window_rect, &foreground )) return 0;
        window_rect = map_rect_raw_to_virt( window_rect, get_thread_dpi() );

        if (foreground) set_foreground_window( foreground, FALSE, TRUE );
        switch (state_cmd)
        {
        case SC_RESTORE:
            NtUserSetInternalWindowPos( hwnd, SW_SHOW, &window_rect, NULL );
            /* fallthrough */
        default:
            send_message( hwnd, WM_SYSCOMMAND, state_cmd, 0 );
            break;
        case 0:
            if (!swp_flags) break;
            NtUserSetWindowPos( hwnd, 0, window_rect.left, window_rect.top, window_rect.right - window_rect.left,
                                window_rect.bottom - window_rect.top, swp_flags );
            break;
        }

        return 0;
    }
    case WM_WINE_UPDATEWINDOWSTATE:
        update_window_state( hwnd );
        return 0;
    case WM_WINE_SETPIXELFORMAT:
        set_window_pixel_format( hwnd, wparam, lparam );
        return 0;
    case WM_WINE_TRACKMOUSEEVENT:
    {
        TRACKMOUSEEVENT info;

        info.cbSize = sizeof(info);
        info.hwndTrack = hwnd;
        info.dwFlags = wparam;
        info.dwHoverTime = lparam;
        return NtUserTrackMouseEvent( &info );
    }
    default:
        if (msg >= WM_WINE_FIRST_DRIVER_MSG && msg <= WM_WINE_LAST_DRIVER_MSG)
            return user_driver->pWindowMessage( hwnd, msg, wparam, lparam );
        FIXME( "unknown internal message %x\n", msg );
        return 0;
    }
}

/**********************************************************************
 *           NtUserGetGUIThreadInfo  (win32u.@)
 */
BOOL WINAPI NtUserGetGUIThreadInfo( DWORD id, GUITHREADINFO *info )
{
    /* MyOS: each thread's own, or the one of the thread in front (server_shim.c) */
    extern int myos_win32u_thread_input( unsigned int tid, user_handle_t *active, user_handle_t *focus, user_handle_t *capture, user_handle_t *menu_owner,
                                         user_handle_t *move_size, user_handle_t *caret, struct rectangle *caret_rect );
    user_handle_t active = 0, focus = 0, capture = 0, menu_owner = 0, move_size = 0, caret = 0;
    struct rectangle caret_rect = {0};

    if (info->cbSize != sizeof(*info))
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return FALSE;
    }

    if (!myos_win32u_thread_input( id, &active, &focus, &capture, &menu_owner, &move_size, &caret, &caret_rect ) && id)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );        /* no such thread */
        return FALSE;
    }
    info->flags          = 0;
    info->hwndActive     = wine_server_ptr_handle( active );
    info->hwndFocus      = wine_server_ptr_handle( focus );
    info->hwndCapture    = wine_server_ptr_handle( capture );
    info->hwndMenuOwner  = wine_server_ptr_handle( menu_owner );
    info->hwndMoveSize   = wine_server_ptr_handle( move_size );
    info->hwndCaret      = wine_server_ptr_handle( caret );
    info->rcCaret        = wine_server_get_rect( caret_rect );
    if (menu_owner) info->flags |= GUI_INMENUMODE;
    if (move_size) info->flags |= GUI_INMOVESIZE;
    if (caret) info->flags |= GUI_CARETBLINKING;
    return TRUE;
}

/***********************************************************************
 *           call_window_proc
 *
 * Call a window procedure and the corresponding hooks.
 */
/* Deep-recursion diagnostics: detect a runaway WndProc/message reentrancy (a
 * window proc that keeps re-dispatching messages to itself) and name the
 * looping (hwnd,msg) before the thread blows its stack and freezes the UI. */
/* Both are per thread (2026-12-23): one counter for the whole process, counted up and down by every thread without
 * a lock, drifts - and at 110 every message of the program is answered with 0.  An exception that leaves window
 * procedures behind does not count them down: a call from a place further up the stack starts at 0 again. */
struct myos_cwp_level { UINT depth; ULONG_PTR frame; };
static void myos_cwp_leave( struct myos_cwp_level *saved )
{
    get_user_thread_info()->window_proc_depth = saved->depth;
    get_user_thread_info()->window_proc_frame = saved->frame;
}
/* Window currently inside its own WM_NCACTIVATE dispatch on this call stack;
 * used to break re-entrant NCACTIVATE self-send storms (see call_window_proc). */
static void myos_restore_ncact_window( HWND *saved ) { get_user_thread_info()->ncactivate_window = *saved; }

static LRESULT call_window_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                 enum message_type type, BOOL same_thread,
                                 enum wm_char_mapping mapping, BOOL ansi_dst )
{
    struct win_proc_params p, *params = &p;
    BOOL ansi = ansi_dst && type == MSG_ASCII;
    size_t packed_size = 0, offset = sizeof(*params), reply_size;
    void *ret_ptr, *extra_buffer = NULL;
    SIZE_T extra_buffer_size = 0;
    LRESULT result = 0;
    CWPSTRUCT cwp;
    CWPRETSTRUCT cwpret;
    size_t ret_len = 0;

    if (msg & 0x80000000)
        return handle_internal_message( hwnd, msg, wparam, lparam );

    if (!is_current_thread_window( hwnd )) return 0;

    /* Break a re-entrant WM_NCACTIVATE storm at its true source.  Some apps
     * (salamand.exe under MyOS) re-send WM_NCACTIVATE to a window while that
     * same window is still inside its WM_NCACTIVATE handler (the documented
     * "app draws its own caption and re-sends NCACTIVATE to itself" pattern).
     * On real Windows that settles in one pass; under MyOS the caption/active
     * state it keys off never converges, so it recurses until the stack blows
     * and the dialog thread dies (observed: hwnd stays constant across a 64-deep
     * call_window_proc storm).  set_active_window is NOT involved (verified: a
     * single set_active_window call for the whole session).  If we are already
     * dispatching WM_NCACTIVATE to THIS window on THIS thread, return the
     * default result instead of re-dispatching — that breaks exactly the cycle
     * and leaves every other (legitimate, non-reentrant) NCACTIVATE untouched. */
    HWND myos_ncact_saved __attribute__((cleanup(myos_restore_ncact_window))) = get_user_thread_info()->ncactivate_window;
    (void)myos_ncact_saved;
    if (msg == WM_NCACTIVATE)
    {
        if (hwnd == myos_ncact_saved) return TRUE;
        get_user_thread_info()->ncactivate_window = hwnd;
    }

    if ((ULONG_PTR)&cwp >= get_user_thread_info()->window_proc_frame) get_user_thread_info()->window_proc_depth = 0;
    struct myos_cwp_level myos_cwp_guard __attribute__((cleanup(myos_cwp_leave))) =
        { get_user_thread_info()->window_proc_depth, get_user_thread_info()->window_proc_frame };
    UINT myos_cwp_depth = ++get_user_thread_info()->window_proc_depth;
    get_user_thread_info()->window_proc_frame = (ULONG_PTR)&cwp;
    if (myos_cwp_depth >= 40 && myos_cwp_depth < 220 && (myos_cwp_depth & 7) == 0)
    {
        char _cwpb[224];
        snprintf( _cwpb, sizeof(_cwpb),
                  "[CWP-DEPTH] depth=%d tid=%lu hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx type=%u\n",
                  myos_cwp_depth, GetCurrentThreadId(), hwnd, msg,
                  (long)wparam, (long)lparam, type );
        myos_print( _cwpb );
    }
    /* Circuit breaker: a window proc that keeps re-dispatching the same message
     * (self-referential parent/owner chains: WM_SETCURSOR, WM_NCACTIVATE, ...)
     * would recurse until the thread stack overflows and the whole UI freezes.
     * Past a sane nesting depth, stop dispatching and return a default result so
     * the recursion unwinds and the system stays alive. */
    if (myos_cwp_depth > 110)
    {
        static int cwp_brk_log;
        if (cwp_brk_log++ < 16)
        {
            char _bb[200];
            snprintf( _bb, sizeof(_bb),
                      "[CWP-BREAK] runaway message recursion broken depth=%d tid=%lu hwnd=%p msg=0x%x\n",
                      myos_cwp_depth, GetCurrentThreadId(), hwnd, msg );
            myos_print( _bb );
        }
        return 0;
    }

    if (msg == WM_KEYDOWN || msg == WM_KEYUP ||
        msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP ||
        msg == WM_CHAR || msg == WM_SYSCHAR ||
        msg == WM_NOTIFY)
    {
        MYOS_HOTPATH_DBG("[CALL-WINPROC] enter cur_tid=%lu wnd_tid=%lu hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx type=%u same=%d ansi_dst=%d map=%u\n",
                         GetCurrentThreadId(), get_window_thread( hwnd, NULL ), hwnd, msg,
                         (long)wparam, lparam, type, same_thread, ansi_dst, mapping);
    }

    packed_size = user_message_size( hwnd, msg, wparam, lparam, type == MSG_OTHER_PROCESS, ansi, &reply_size );

    /* first the WH_CALLWNDPROC hook */
    cwp.lParam  = lparam;
    cwp.wParam  = wparam;
    cwp.message = msg;
    cwp.hwnd    = hwnd = get_full_window_handle( hwnd );
    call_message_hooks( WH_CALLWNDPROC, HC_ACTION, same_thread, (LPARAM)&cwp, sizeof(cwp),
                        packed_size, ansi );

    if (packed_size)
    {
        offset = (offset + 15) & ~15;
        if (!(params = malloc( offset + packed_size ))) return 0;
    }

    if (!init_window_call_params( params, hwnd, msg, wparam, lparam, ansi_dst, mapping ))
    {
        if (params != &p) free( params );
        return 0;
    }

    if (type == MSG_OTHER_PROCESS) params->ansi = FALSE;
    if (packed_size)
        pack_user_message( (char *)params + offset, packed_size, msg, wparam, lparam, ansi, &extra_buffer );

    if (msg == WM_NCPAINT || msg == WM_NCACTIVATE) win_set_flags( hwnd, 0, WIN_MYOS_NC_PAINTED );
    result = dispatch_win_proc_params( params, offset + packed_size, &ret_ptr, &ret_len );
    if (params != &p) free( params );
    if (extra_buffer)
        NtFreeVirtualMemory( GetCurrentProcess(), &extra_buffer, &extra_buffer_size, MEM_RELEASE );
    if (msg == WM_NCPAINT || msg == WM_NCACTIVATE) myos_compositor_frame( hwnd, msg, wparam, result );

    copy_user_result( ret_ptr, min( ret_len, reply_size ), result, msg, wparam, lparam, ansi );

    /* and finally the WH_CALLWNDPROCRET hook */
    cwpret.lResult = result;
    cwpret.lParam  = lparam;
    cwpret.wParam  = wparam;
    cwpret.message = msg;
    cwpret.hwnd    = hwnd;
    call_message_hooks( WH_CALLWNDPROCRET, HC_ACTION, same_thread, (LPARAM)&cwpret, sizeof(cwpret),
                        packed_size, ansi );
    if (msg == WM_KEYDOWN || msg == WM_KEYUP ||
        msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP ||
        msg == WM_CHAR || msg == WM_SYSCHAR ||
        msg == WM_NOTIFY)
    {
        MYOS_HOTPATH_DBG("[CALL-WINPROC] leave cur_tid=%lu hwnd=%p msg=0x%x ret=%Id\n",
                         GetCurrentThreadId(), hwnd, msg, result);
    }
    return result;
}

/***********************************************************************
 *           call_sendmsg_callback
 *
 * Call the callback function of SendMessageCallback.
 */
static inline void call_sendmsg_callback( SENDASYNCPROC callback, HWND hwnd, UINT msg,
                                          ULONG_PTR data, LRESULT result )
{
    struct send_async_params params;
    void *ret_ptr;
    ULONG ret_len;

    if (!callback) return;

    params.callback = callback;
    params.hwnd     = hwnd;
    params.msg      = msg;
    params.data     = data;
    params.result   = result;

    TRACE_(relay)( "\1Call message callback %p (hwnd=%p,msg=%s,data=%08lx,result=%08lx)\n",
                   callback, hwnd, debugstr_msg_name( msg, hwnd ), data, result );

    KeUserModeCallback( NtUserCallSendAsyncCallback, &params, sizeof(params), &ret_ptr, &ret_len );

    TRACE_(relay)( "\1Ret  message callback %p (hwnd=%p,msg=%s,data=%08lx,result=%08lx)\n",
                   callback, hwnd, debugstr_msg_name( msg, hwnd ), data, result );
}

/***********************************************************************
 *          accept_hardware_message
 *
 * Tell the server we have passed the message to the app
 * (even though we may end up dropping it later on)
 */
static void accept_hardware_message( UINT hw_id )
{
    SERVER_START_REQ( accept_hardware_message )
    {
        req->hw_id = hw_id;
        if (wine_server_call( req ))
            FIXME("Failed to reply to MSG_HARDWARE message. Message may not be removed from queue.\n");
    }
    SERVER_END_REQ;
}

/***********************************************************************
 *           send_parent_notify
 *
 * Send a WM_PARENTNOTIFY to all ancestors of the given window, unless
 * the window has the WS_EX_NOPARENTNOTIFY style.
 */
static void send_parent_notify( HWND hwnd, WORD event, WORD idChild, POINT pt )
{
    /* pt has to be in the client coordinates of the parent window */
    map_window_points( 0, hwnd, &pt, 1, get_thread_dpi() );
    for (;;)
    {
        HWND parent;

        if (!(get_window_long( hwnd, GWL_STYLE ) & WS_CHILD)) break;
        if (get_window_long( hwnd, GWL_EXSTYLE ) & WS_EX_NOPARENTNOTIFY) break;
        if (!(parent = get_parent( hwnd ))) break;
        if (parent == get_desktop_window()) break;
        map_window_points( hwnd, parent, &pt, 1, get_thread_dpi() );
        hwnd = parent;
        send_message( hwnd, WM_PARENTNOTIFY,
                      MAKEWPARAM( event, idChild ), MAKELPARAM( pt.x, pt.y ) );
    }
}

/***********************************************************************
 *          process_pointer_message
 *
 * returns TRUE if the contents of 'msg' should be passed to the application
 */
static BOOL process_pointer_message( MSG *msg, UINT hw_id, const struct hardware_msg_data *msg_data )
{
    msg->pt = point_phys_to_win_dpi( msg->hwnd, msg->pt );
    return TRUE;
}

/***********************************************************************
 *          process_keyboard_message
 *
 * returns TRUE if the contents of 'msg' should be passed to the application
 */
static BOOL process_keyboard_message( MSG *msg, UINT hw_id, HWND hwnd_filter,
                                      UINT first, UINT last, BOOL remove )
{
    EVENTMSG event;
    static unsigned int key_filter_drop_log_count;

    /* 2026-11-09 diagnostic (first 6 key presses taken from the queue): where Wine
     * dispatches a key - Firefox did not type while the mouse worked.  Never which key:
     * the kernel log goes into problem reports. */
    if (remove && (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN))
    {
        static int key_log;
        WriteNoFence( &myos_last_input_by_key, 1 );                     /* focus frames, underlined letters: uistate.h */
        if (key_log < 6)
        {
            extern int myos_print( const char *s );
            GUITHREADINFO ti;
            char line[200];
            key_log++;
            ti.cbSize = sizeof(ti);
            NtUserGetGUIThreadInfo( GetCurrentThreadId(), &ti );
            snprintf( line, sizeof(line), "[KEYDIAG] msg=0x%x hwnd=%p filter=%p focus=%p active=%p capture=%p\n",
                      msg->message, msg->hwnd, hwnd_filter, ti.hwndFocus, ti.hwndActive, ti.hwndCapture );
            myos_print( line );
        }
    }

    /* MyOS: a key pressed while Alt is held makes the Alt release no "Alt tapped" (Windows keeps that
     * state in the input system, not in DefWindowProc).  Open Salamander handles Alt+1 itself and never
     * passes it on, so DefWindowProc saw only Alt down / Alt up and opened the window menu at the next
     * Enter (2026-12-20). */
    if (remove && (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN) &&
        msg->wParam != VK_MENU && msg->wParam != VK_LMENU && msg->wParam != VK_RMENU)
    {
        extern void myos_defwnd_other_key_down(void);
        myos_defwnd_other_key_down();
    }

    if (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN ||
        msg->message == WM_KEYUP || msg->message == WM_SYSKEYUP)
        switch (msg->wParam)
        {
            case VK_LSHIFT: case VK_RSHIFT:
                msg->wParam = VK_SHIFT;
                break;
            case VK_LCONTROL: case VK_RCONTROL:
                msg->wParam = VK_CONTROL;
                break;
            case VK_LMENU: case VK_RMENU:
                msg->wParam = VK_MENU;
                break;
        }

    /* FIXME: is this really the right place for this hook? */
    event.message = msg->message;
    event.hwnd    = msg->hwnd;
    event.time    = msg->time;
    event.paramL  = (msg->wParam & 0xFF) | (HIWORD(msg->lParam) << 8);
    event.paramH  = msg->lParam & 0x7FFF;
    if (HIWORD(msg->lParam) & 0x0100) event.paramH |= 0x8000; /* special_key - bit */
    call_hooks( WH_JOURNALRECORD, HC_ACTION, 0, (LPARAM)&event, sizeof(event) );

    /* check message filters */
    if (msg->message < first || msg->message > last)
    {
        if (key_filter_drop_log_count++ < 80)
            DbgPrint("[KEY-HW-DROP] range hwnd=%p filter=%p msg=0x%x first=0x%x last=0x%x hw_id=%u remove=%u\n",
                     msg->hwnd, hwnd_filter, msg->message, first, last, hw_id,
                     remove);
        return FALSE;
    }
    if (!check_hwnd_filter( msg, hwnd_filter ))
    {
        if (key_filter_drop_log_count++ < 80)
            DbgPrint("[KEY-HW-DROP] hwnd hwnd=%p filter=%p msg=0x%x first=0x%x last=0x%x hw_id=%u remove=%u\n",
                     msg->hwnd, hwnd_filter, msg->message, first, last, hw_id,
                     remove);
        return FALSE;
    }

    if (remove)
    {
        if((msg->message == WM_KEYDOWN) &&
           (msg->hwnd != get_desktop_window()))
        {
            /* Handle F1 key by sending out WM_HELP message */
            if (msg->wParam == VK_F1)
            {
                NtUserPostMessage( msg->hwnd, WM_KEYF1, 0, 0 );
            }
            else if(msg->wParam >= VK_BROWSER_BACK &&
                    msg->wParam <= VK_LAUNCH_APP2)
            {
                /* FIXME: Process keystate */
                send_message( msg->hwnd, WM_APPCOMMAND, (WPARAM)msg->hwnd,
                              MAKELPARAM(0, (FAPPCOMMAND_KEY | (msg->wParam - VK_BROWSER_BACK + 1))) );
            }
        }
        else if (msg->message == WM_KEYUP)
        {
            /* Handle VK_APPS key by posting a WM_CONTEXTMENU message */
            if (msg->wParam == VK_APPS && !is_menu_active())
                NtUserPostMessage( msg->hwnd, WM_CONTEXTMENU, (WPARAM)msg->hwnd, -1 );
        }
    }

    /* if remove is TRUE, remove message first before calling hooks to avoid recursive hook calls */
    if (remove) accept_hardware_message( hw_id );
    if (call_hooks( WH_KEYBOARD, remove ? HC_ACTION : HC_NOREMOVE,
                    LOWORD(msg->wParam), msg->lParam, 0 ))
    {
        /* if the message has not been removed, remove it */
        if (!remove) accept_hardware_message( hw_id );
        /* skip this message */
        call_hooks( WH_CBT, HCBT_KEYSKIPPED, LOWORD(msg->wParam), msg->lParam, 0 );
        return FALSE;
    }
    msg->pt = point_phys_to_win_dpi( msg->hwnd, msg->pt );

    if (remove && (msg->message == WM_KEYDOWN || msg->message == WM_KEYUP))
    {
        DbgPrint("[KEY-HW] pre hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx hw_id=%u remove=%d\n",
                 msg->hwnd, msg->message, (long)msg->wParam, msg->lParam, hw_id, remove);
        if (ImmProcessKey( msg->hwnd, NtUserGetKeyboardLayout(0), msg->wParam, msg->lParam, 0 ))
            msg->wParam = VK_PROCESSKEY;
        DbgPrint("[KEY-HW] post hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx hw_id=%u\n",
                 msg->hwnd, msg->message, (long)msg->wParam, msg->lParam, hw_id);
    }

    return TRUE;
}

static WORD pointer_buttons_from_mouse_buttons( WORD mouse_flags )
{
    static const struct
    {
        WORD mouse_flag;
        WORD pointer_flag;
    }
    flags[] =
    {
        { MK_LBUTTON, POINTER_MESSAGE_FLAG_FIRSTBUTTON },
        { MK_RBUTTON, POINTER_MESSAGE_FLAG_SECONDBUTTON },
        { MK_MBUTTON, POINTER_MESSAGE_FLAG_THIRDBUTTON },
        { MK_XBUTTON1, POINTER_MESSAGE_FLAG_FOURTHBUTTON },
        { MK_XBUTTON2, POINTER_MESSAGE_FLAG_FIFTHBUTTON },
    };

    WORD pointer_flags = 0;
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(flags); ++i)
    {
        if (mouse_flags & flags[i].mouse_flag) pointer_flags |= flags[i].pointer_flag;
    }
    return pointer_flags;
}

#include "../../../win32u_myos/inputsink.h"

/***********************************************************************
 *          process_mouse_message
 *
 * returns TRUE if the contents of 'msg' should be passed to the application
 */
static BOOL process_mouse_message( MSG *msg, UINT hw_id, ULONG_PTR extra_info, HWND hwnd_filter,
                                   UINT first, UINT last, BOOL remove )
{
    static int mouse_log_count = 0;
    static int filtered_mousemove_drop_log_count = 0;

    POINT pt;
    UINT message;
    INT hittest;
    EVENTMSG event;
    GUITHREADINFO info;
    MOUSEHOOKSTRUCTEX hook;
    BOOL eat_msg;
    WPARAM wparam;
    LPARAM setcursor_lparam;
    BOOL setcursor_drop;
    HWND sink = 0, sink_target = 0;

    /* find the window to dispatch this mouse message to */

    info.cbSize = sizeof(info);
    NtUserGetGUIThreadInfo( GetCurrentThreadId(), &info );
    if (remove && (msg->message == WM_LBUTTONDOWN || msg->message == WM_RBUTTONDOWN || msg->message == WM_MBUTTONDOWN))
        WriteNoFence( &myos_last_input_by_key, 0 );                     /* uistate.h */
    if (msg->message == WM_LBUTTONDOWN)
    {
        static int down_log;
        if (down_log < 12)
        {
            extern int myos_print( const char *s );
            char line[200];
            down_log++;
            snprintf( line, sizeof(line), "[HITDIAG] down entry hwnd=%p pt=(%d,%d) remove=%d capture=%p filter=%p first=%x last=%x",
                      msg->hwnd, (int)msg->pt.x, (int)msg->pt.y, remove, info.hwndCapture, hwnd_filter, first, last );
            myos_print( line ); myos_print( " |" );
        }
    }
    if (info.hwndCapture)
    {
        hittest = HTCLIENT;
        msg->hwnd = info.hwndCapture;
    }
    else
    {
        HWND orig = msg->hwnd;

        msg->hwnd = window_from_point( msg->hwnd, msg->pt, &hittest, TRUE );
        /* MyOS routes hardware input to a candidate child's thread before
         * WM_NCHITTEST runs. A transparent child can cover a sibling in the
         * same top-level window, outside that candidate's subtree. */
        if (!msg->hwnd && orig && (get_window_long( orig, GWL_STYLE ) & WS_CHILD))
        {
            HWND root = NtUserGetAncestor( orig, GA_ROOT );

            if (root && root != orig)
                msg->hwnd = window_from_point( root, msg->pt, &hittest, TRUE );
        }
        if (!msg->hwnd) /* As a heuristic, try the next window if it's the owner of orig */
        {
            HWND next = get_window_relative( orig, GW_HWNDNEXT );

            if (next && get_window_relative( orig, GW_OWNER ) == next &&
                is_current_thread_window( next ))
                msg->hwnd = window_from_point( next, msg->pt, &hittest, TRUE );
        }
    }

    if (msg->message == WM_LBUTTONDOWN)
    {
        static int down_log2;
        if (down_log2 < 12)
        {
            extern int myos_print( const char *s );
            char line[120];
            down_log2++;
            snprintf( line, sizeof(line), " -> hwnd=%p hittest=%d mine=%d", msg->hwnd, hittest,
                      msg->hwnd ? (int)is_current_thread_window( msg->hwnd ) : -1 );
            myos_print( line ); myos_print( " |" );
        }
    }
    if (!msg->hwnd || !is_current_thread_window( msg->hwnd ))
    {
        accept_hardware_message( hw_id );
        return FALSE;
    }
    if (mouse_log_count < 160)
    {
        mouse_log_count++;
        MYOS_HOTPATH_DBG("[HIT] process_mouse_message rawmsg=0x%x hwnd=%p pt=(%d,%d) hittest=%d remove=%d capture=%p\n",
                         msg->message, msg->hwnd, msg->pt.x, msg->pt.y, hittest, remove, info.hwndCapture);
    }
    /* 2026-11-09 diagnostic (always on, first 40 button presses): which hit-test code the
     * window returned for a press and where its window/client rects are - Firefox's tab
     * strip answered HTCAPTION for every point, so tabs and the "+" button could not be
     * clicked while the hamburger menu worked. */
    if ((msg->message == WM_LBUTTONDOWN || msg->message == WM_RBUTTONDOWN) && remove)
    {
        static int press_log;
        if (press_log < 6)
        {
            extern int myos_print( const char *s );
            struct window_rects wr;
            char line[260];
            press_log++;
            get_window_rects( msg->hwnd, COORDS_SCREEN, &wr, get_thread_dpi() );
            snprintf( line, sizeof(line), "[HITDIAG] press msg=0x%x hwnd=%p pt=(%d,%d) hittest=%d window=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) capture=%p\n",
                      msg->message, msg->hwnd, (int)msg->pt.x, (int)msg->pt.y, hittest,
                      (int)wr.window.left, (int)wr.window.top, (int)wr.window.right, (int)wr.window.bottom,
                      (int)wr.client.left, (int)wr.client.top, (int)wr.client.right, (int)wr.client.bottom, info.hwndCapture );
            myos_print( line );
        }
    }
    update_current_mouse_window( msg->hwnd, hittest, msg->pt );
    if (msg->message == WM_MOUSEMOVE && remove)
    {
        extern void myos_driver_max_hover( HWND hwnd, BOOL on, const POINT *point );
        myos_driver_max_hover( msg->hwnd, hittest == HTMAXBUTTON && !info.hwndCapture, &msg->pt );
    }

    msg->pt = point_phys_to_win_dpi( msg->hwnd, msg->pt );
    set_thread_dpi_awareness_context( get_window_dpi_awareness_context( msg->hwnd ));

    if ((extra_info & 0xffffff00) != 0xff515700 && is_mouse_in_pointer_enabled( msg->hwnd ))
    {
        WORD flags = POINTER_MESSAGE_FLAG_INRANGE, pointer_button_flags;
        DWORD message = 0;

        pointer_button_flags = pointer_buttons_from_mouse_buttons( LOWORD( msg->wParam ));
        if (pointer_button_flags) flags |= pointer_button_flags | POINTER_MESSAGE_FLAG_INCONTACT;

        switch (msg->message)
        {
        case WM_MOUSEMOVE:
            message = WM_POINTERUPDATE;
            if (!pointer_button_flags) flags |= POINTER_MESSAGE_FLAG_PRIMARY;
            break;
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
            if (pointer_button_flags & (pointer_button_flags - 1))
            {
                /* More than one flag in pointer_button_flags, some buttons were already pressed.
                 * WM_POINTERDOWN is only sent on the first button press. */
                message = WM_POINTERUPDATE;
            }
            else
            {
                message = WM_POINTERDOWN;
                flags |= POINTER_MESSAGE_FLAG_PRIMARY;
            }
            break;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
        case WM_XBUTTONUP:
            /* WM_POINTERUP is only sent once all the buttons are up. */
            message = pointer_button_flags ? WM_POINTERUPDATE : WM_POINTERUP;
            break;
        case WM_MOUSEWHEEL:
            message = WM_POINTERWHEEL;
            flags = HIWORD( msg->wParam );
            break;
        case WM_MOUSEHWHEEL:
            message = WM_POINTERHWHEEL;
            flags = HIWORD( msg->wParam );
            break;
        }

        if (message)
        {
            struct pointer_state *pointer = pointer_state_of( TRUE ), state;
            WORD all_flags;

            if (pointer && pointer_from_mouse( msg, msg->hwnd, &state, &all_flags ))    /* MyOS: for GetPointerInfo */
            {
                state.captured = pointer->captured;
                state.inside = pointer->inside;
                *pointer = state;
            }
            send_message( msg->hwnd, message, MAKELONG( 1, flags ), MAKELONG( msg->pt.x, msg->pt.y ) );
        }
    }

    /* FIXME: is this really the right place for this hook? */
    event.message = msg->message;
    event.time    = msg->time;
    event.hwnd    = msg->hwnd;
    event.paramL  = msg->pt.x;
    event.paramH  = msg->pt.y;
    call_hooks( WH_JOURNALRECORD, HC_ACTION, 0, (LPARAM)&event, sizeof(event) );

    if (!check_hwnd_filter( msg, hwnd_filter ))
    {
        if (msg->message == WM_MOUSEMOVE || msg->message == WM_NCMOUSEMOVE)
        {
            if (filtered_mousemove_drop_log_count++ < 40)
                DbgPrint("[HIT] drop filtered mousemove hwnd=%p filter=%p msg=0x%x hw_id=%u\n",
                         msg->hwnd, hwnd_filter, msg->message, hw_id);
            accept_hardware_message( hw_id );
        }
        return FALSE;
    }

    pt = msg->pt;
    message = msg->message;
    wparam = msg->wParam;
    {
        unsigned long long server_wparam = msg->wParam, server_lparam = 0;

        if (!myos_win32u_mouse_message_transform_fast( wine_server_user_handle( msg->hwnd ),
                                                       msg->message, msg->wParam,
                                                       hittest, pt.x, pt.y,
                                                       !!(info.flags & GUI_INMENUMODE),
                                                       &message, &server_wparam,
                                                       &server_lparam ))
        {
            wparam = server_wparam;
            msg->lParam = server_lparam;
        }
        else
        {
            DbgPrint("[HIT] mouse transform server-unavailable hwnd=%p msg=0x%x hittest=%d hw_id=%u\n",
                     msg->hwnd, msg->message, hittest, hw_id);
            return FALSE;
        }
    }

    /* translate double clicks */

    if (msg->message == WM_LBUTTONDOWN ||
        msg->message == WM_RBUTTONDOWN ||
        msg->message == WM_MBUTTONDOWN ||
        msg->message == WM_XBUTTONDOWN)
    {
        BOOL update = remove;
        BOOL allow_dblclk = (info.flags & (GUI_INMENUMODE|GUI_INMOVESIZE)) ||
                            hittest != HTCLIENT ||
                            (get_class_long( msg->hwnd, GCL_STYLE, FALSE ) & CS_DBLCLKS);
        UINT dblclk_message = message;
        WPARAM dblclk_wparam = wparam;
        UINT server_message = message;

        /* translate double clicks -
	 * note that ...MOUSEMOVEs can slip in between
	 * ...BUTTONDOWN and ...BUTTONDBLCLK messages */

        if (!myos_win32u_mouse_dblclk_classify_fast( wine_server_user_handle( msg->hwnd ),
                                                     dblclk_message, dblclk_wparam,
                                                     msg->time, msg->pt.x, msg->pt.y,
                                                     allow_dblclk, FALSE, FALSE,
                                                     &server_message ))
        {
            message = server_message;
            if (message < first || message > last)
            {
                if (update && message != dblclk_message)
                    myos_win32u_mouse_dblclk_classify_fast( wine_server_user_handle( msg->hwnd ),
                                                            dblclk_message, dblclk_wparam,
                                                            msg->time, msg->pt.x, msg->pt.y,
                                                            allow_dblclk, FALSE, TRUE,
                                                            &server_message );
                return FALSE;
            }
            if (update)
                myos_win32u_mouse_dblclk_classify_fast( wine_server_user_handle( msg->hwnd ),
                                                        dblclk_message, dblclk_wparam,
                                                        msg->time, msg->pt.x, msg->pt.y,
                                                        allow_dblclk, TRUE, FALSE,
                                                        &message );
        }
        else
        {
            DbgPrint("[HIT] mouse dblclk classify server-unavailable hwnd=%p msg=0x%x hw_id=%u\n",
                     msg->hwnd, msg->message, hw_id);
            return FALSE;
        }
    }
    else
    {
        if (message < first || message > last)
        {
            if (msg->message == WM_MOUSEMOVE || msg->message == WM_NCMOUSEMOVE ||
                message == WM_MOUSEMOVE || message == WM_NCMOUSEMOVE)
            {
                if (filtered_mousemove_drop_log_count++ < 40)
                    DbgPrint("[HIT] drop ranged mousemove hwnd=%p msg=0x%x out=0x%x first=0x%x last=0x%x hw_id=%u\n",
                             msg->hwnd, msg->message, message, first, last, hw_id);
                accept_hardware_message( hw_id );
            }
            return FALSE;
        }
    }
    msg->wParam = wparam;
    if (mouse_log_count < 200)
    {
        mouse_log_count++;
        MYOS_HOTPATH_DBG("[HIT] process_mouse_message final raw=0x%x out=0x%x hwnd=%p hittest=%d wparam=0x%lx lparam=0x%lx\n",
                         msg->message, message, msg->hwnd, hittest, (long)msg->wParam, (long)msg->lParam);
    }

    /* message is accepted now (but may still get dropped) */

    hook.pt           = msg->pt;
    hook.hwnd         = msg->hwnd;
    hook.wHitTestCode = hittest;
    hook.dwExtraInfo  = extra_info;
    hook.mouseData    = msg->wParam;
    if (call_hooks( WH_MOUSE, remove ? HC_ACTION : HC_NOREMOVE, message, (LPARAM)&hook, sizeof(hook) ))
    {
        hook.pt           = msg->pt;
        hook.hwnd         = msg->hwnd;
        hook.wHitTestCode = hittest;
        hook.dwExtraInfo  = extra_info;
        hook.mouseData    = msg->wParam;
        accept_hardware_message( hw_id );
        call_hooks( WH_CBT, HCBT_CLICKSKIPPED, message, (LPARAM)&hook, sizeof(hook) );
        return FALSE;
    }

    {
        unsigned int server_drop = 0;
        unsigned long long server_lparam = 0;

        if (!myos_win32u_mouse_setcursor_prepare_fast( wine_server_user_handle( msg->hwnd ),
                                                       msg->message, hittest,
                                                       &server_drop,
                                                       &server_lparam ))
        {
            setcursor_drop = server_drop;
            setcursor_lparam = server_lparam;
        }
        else
        {
            DbgPrint("[HIT] mouse setcursor prepare server-unavailable hwnd=%p msg=0x%x hittest=%d hw_id=%u\n",
                     msg->hwnd, msg->message, hittest, hw_id);
            return FALSE;
        }
    }

    if (setcursor_drop)
    {
        send_message( msg->hwnd, WM_SETCURSOR, (WPARAM)msg->hwnd, setcursor_lparam );
        accept_hardware_message( hw_id );
        return FALSE;
    }

    if (remove) accept_hardware_message( hw_id );

    /* MyOS: what the mouse does here may be for another window (inputsink.h) */
    if (remove && hittest == HTCLIENT) sink = input_sink_of( msg->hwnd, &sink_target );

    if (!remove || (info.hwndCapture && !sink))
    {
        msg->message = message;
        return TRUE;
    }

    eat_msg = FALSE;

    if (!info.hwndCapture &&
        (msg->message == WM_LBUTTONDOWN ||
         msg->message == WM_RBUTTONDOWN ||
         msg->message == WM_MBUTTONDOWN ||
         msg->message == WM_XBUTTONDOWN))
    {
        /* Send the WM_PARENTNOTIFY,
         * note that even for double/nonclient clicks
         * notification message is still WM_L/M/RBUTTONDOWN.
         */
        send_parent_notify( msg->hwnd, msg->message, 0, msg->pt );

        /* Activate the window if needed */

        if (msg->hwnd != info.hwndActive)
        {
            user_handle_t server_top = 0;
            unsigned int server_send = 0;
            unsigned long long server_lparam = 0;

            if (!myos_win32u_mouse_activate_prepare_fast( wine_server_user_handle( msg->hwnd ),
                                                          msg->message, hittest,
                                                          &server_top,
                                                          &server_send,
                                                          &server_lparam ))
            {
                HWND hwndTop = wine_server_ptr_handle( server_top );

                if (server_send)
                {
                    UINT ret = send_message( msg->hwnd, WM_MOUSEACTIVATE,
                                             (WPARAM)hwndTop,
                                             (LPARAM)server_lparam );
                    switch(ret)
                    {
                    case MA_NOACTIVATEANDEAT:
                        eat_msg = TRUE;
                        /* fall through */
                    case MA_NOACTIVATE:
                        break;
                    case MA_ACTIVATEANDEAT:
                        eat_msg = TRUE;
                        /* fall through */
                    case MA_ACTIVATE:
                    case 0:
                        if (!set_foreground_window( hwndTop, TRUE, FALSE )) eat_msg = TRUE;
                        break;
                    default:
                        WARN( "unknown WM_MOUSEACTIVATE code %d\n", ret );
                        break;
                    }
                }
            }
            else
            {
                DbgPrint("[HIT] mouse activate prepare server-unavailable hwnd=%p msg=0x%x hittest=%d hw_id=%u\n",
                         msg->hwnd, msg->message, hittest, hw_id);
                return FALSE;
            }
        }
    }

    if (sink)
    {
        if (!eat_msg) mouse_to_sink( msg, sink_target, sink, info.hwndCapture );
        return FALSE;
    }

    /* send the WM_SETCURSOR message */

    /* Windows sends the normal mouse message as the message parameter
       in the WM_SETCURSOR message even if it's non-client mouse message */
    send_message( msg->hwnd, WM_SETCURSOR, (WPARAM)msg->hwnd, setcursor_lparam );

    if (remove && !eat_msg && message == WM_NCLBUTTONDOWN && hittest == HTCAPTION &&
        (get_window_long( msg->hwnd, GWL_STYLE ) & (WS_CHILD | WS_CAPTION)) == WS_CHILD)
    {
        HWND root = NtUserGetAncestor( msg->hwnd, GA_ROOT );
        if (root && root != msg->hwnd && is_current_thread_window( root ) &&
            (get_window_long( root, GWL_STYLE ) & WS_CAPTION) == WS_CAPTION &&
            send_message( root, WM_NCHITTEST, 0, msg->lParam ) == HTCAPTION)
        {
            extern void myos_begin_client_caption_drag( HWND root, const POINT *point );
            myos_begin_client_caption_drag( root, &msg->pt );
        }
    }
    msg->message = message;
    return !eat_msg;
}

/***********************************************************************
 *           process_hardware_message
 *
 * Process a hardware message; return TRUE if message should be passed on to the app
 */
static BOOL process_hardware_message( MSG *msg, UINT hw_id, const struct hardware_msg_data *msg_data,
                                      HWND hwnd_filter, UINT first, UINT last, BOOL remove )
{
    struct ntuser_thread_info *thread_info = NtUserGetThreadInfo();
    RECT rect = {msg->pt.x, msg->pt.y, msg->pt.x, msg->pt.y};
    UINT context;
    BOOL ret = FALSE;

    thread_info->msg_source.deviceType = msg_data->source.device;
    thread_info->msg_source.originId   = msg_data->source.origin;

    /* hardware messages are always in raw physical coords */
    context = set_thread_dpi_awareness_context( NTUSER_DPI_PER_MONITOR_AWARE );
    rect = map_rect_raw_to_virt( rect, get_thread_dpi() );
    msg->pt.x = rect.left;
    msg->pt.y = rect.top;

    if (msg->message == WM_INPUT || msg->message == WM_INPUT_DEVICE_CHANGE)
    {
        ret = process_rawinput_message( msg, hw_id, msg_data );
        if (ret && remove) accept_hardware_message( hw_id );
    }
    else if (is_keyboard_message( msg->message ))
        ret = process_keyboard_message( msg, hw_id, hwnd_filter, first, last, remove );
    else if (is_mouse_message( msg->message ))
        ret = process_mouse_message( msg, hw_id, msg_data->info, hwnd_filter, first, last, remove );
    else if (msg->message >= WM_POINTERUPDATE && msg->message <= WM_POINTERLEAVE)
        ret = process_pointer_message( msg, hw_id, msg_data );
    else if (msg->message == WM_WINE_CLIPCURSOR)
        process_wine_clipcursor( msg->hwnd, msg->wParam, msg->lParam );
    else if (msg->message == WM_WINE_SETCURSOR)
        process_wine_setcursor( msg->hwnd, (HWND)msg->wParam, (HCURSOR)msg->lParam );
    else
        ERR( "unknown message type %x\n", msg->message );
    set_thread_dpi_awareness_context( context );
    return ret;
}

/* MyOS: the process's idle event (WaitForInputIdle) is never reset, so one signal is enough: each one was a request to WIN32SRV, one per wait. */
static void signal_idle_event( HANDLE event )
{
    static HANDLE signaled;

    if (!event || event == signaled) return;
    if (!NtSetEvent( event, NULL )) signaled = event;
}

/***********************************************************************
 *           check_queue_bits
 *
 * returns TRUE and the queue wake bits and changed bits if we can skip a server request
 * returns FALSE if we need to make a server request to update the queue masks or bits
 */
static BOOL check_queue_bits( UINT wake_mask, UINT changed_mask, UINT signal_bits, UINT clear_bits,
                              UINT *wake_bits, UINT *changed_bits, BOOL internal )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const queue_shm_t *queue_shm;
    BOOL skip = FALSE;
    UINT status;
    static int cqb_log = 0;
    BOOL news = !internal && myos_win32u_queue_news();

    while ((status = get_shared_queue( &lock, &queue_shm )) == STATUS_PENDING)
    {
        if (cqb_log < 5 && !internal) {
            cqb_log++;
            MYOS_HOTPATH_DBG("[CQB] wmask=%x cmask=%x sig=%x clr=%x shm_wake=%x shm_chg=%x shm_wmask=%x shm_cmask=%x atime=%llu\n",
                             wake_mask, changed_mask, signal_bits, clear_bits,
                             queue_shm->wake_bits, queue_shm->changed_bits,
                             queue_shm->wake_mask, queue_shm->changed_mask,
                             (unsigned long long)queue_shm->access_time);
        }
        if (internal) skip = !(queue_shm->internal_bits & QS_HARDWARE);
        else if (news) skip = FALSE;            /* something has come, or gone, since the server told how the queue looks (server_shim.c look_is_true) */
        /* if the masks need an update (PeekMessage has none: it does not wait) */
        else if (changed_mask && (queue_shm->wake_mask != wake_mask || queue_shm->changed_mask != changed_mask)) skip = FALSE;
        /* or if some bits need to be cleared, or queue is signaled */
        else if (queue_shm->wake_bits & signal_bits) skip = FALSE;
        else if (queue_shm->changed_bits & clear_bits) skip = FALSE;
        else
        {
            *wake_bits = queue_shm->wake_bits;
            *changed_bits = queue_shm->changed_bits;
            skip = TRUE;
        }
    }

    if (status) return FALSE;
    if (cqb_log <= 6 && !internal) {
        cqb_log++;
        MYOS_HOTPATH_DBG("[CQB] result: skip=%d status=%x\n", skip, status);
    }
    return skip;
}

static BOOL myos_timer_filter_needs_window_validation( HWND hwnd, UINT signal_bits,
                                                       UINT first, UINT last )
{
    if (!(signal_bits & QS_TIMER)) return FALSE;
    if (!hwnd || (INT_PTR)hwnd < 0 || hwnd == HWND_BOTTOM) return FALSE;
    return ((first <= WM_TIMER && last >= WM_TIMER) ||
            (first <= WM_SYSTIMER && last >= WM_SYSTIMER));
}

#include "../../../win32u_myos/coreport.h"

/***********************************************************************
 *           peek_message
 *
 * Peek for a message matching the given parameters. Return 0 if none are
 * available; -1 on error.
 * All pending sent messages are processed before returning.
 */
static int peek_message( MSG *msg, const struct peek_message_filter *filter )
{
    LRESULT result;
    HWND hwnd = filter->hwnd;
    UINT first = filter->first, last = filter->last, flags = filter->flags;
    struct user_thread_info *thread_info = get_user_thread_info();
    INPUT_MESSAGE_SOURCE prev_source = thread_info->client_info.msg_source;
    HANDLE idle_event = thread_info->idle_event;
    struct received_message_info info;
    unsigned int hw_id = 0;  /* id of previous hardware message */
    unsigned char buffer_init[1024];
    size_t buffer_size = sizeof(buffer_init);
    void *buffer = buffer_init;
    BOOL again = FALSE;

    if (!first && !last) last = ~0;
    if (hwnd == HWND_BROADCAST) hwnd = HWND_TOPMOST;
    else if ((ULONG_PTR)hwnd == 0xffffffff ||       /* -1 without its upper half is no window at all */
             (hwnd && hwnd != HWND_TOPMOST && hwnd != HWND_BOTTOM && !is_window( hwnd )))
    {
        RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
        return -1;
    }

    for (;;)
    {
        NTSTATUS res;
        size_t size = 0;
        const union message_data *msg_data = buffer;
        UINT wake_mask, signal_bits, wake_bits, changed_bits, clear_bits = 0;
        UINT ask = flags;       /* what the server is asked for in this round */
        UINT core = filter->internal ? 0 : core_port_due( hwnd, first, last, flags, filter->mask );

        /* MyOS: what has arrived at the thread's completion port comes behind the posted messages, a dispatch somebody has asked for behind the
         * input, too, and timers and painting come after both. */
        if (core) ask = LOWORD(flags) | (((flags >> 16 ? flags >> 16 : QS_ALLINPUT) &
                                          ((core & CORE_NEWS) ? QS_SENDMESSAGE | QS_POSTMESSAGE | QS_HOTKEY : ~(QS_TIMER | QS_PAINT))) << 16);

        /* use the same logic as in server/queue.c get_message */
        if (!(signal_bits = ask >> 16)) signal_bits = QS_ALLINPUT;

        if (signal_bits & QS_POSTMESSAGE)
        {
            clear_bits |= QS_POSTMESSAGE | QS_HOTKEY | QS_TIMER;
            if (first == 0 && last == ~0U) clear_bits |= QS_ALLPOSTMESSAGE;
        }
        if (signal_bits & QS_INPUT) clear_bits |= QS_INPUT;
        if (signal_bits & QS_PAINT) clear_bits |= QS_PAINT;

        /* if filter includes QS_RAWINPUT we have to translate hardware messages */
        if (signal_bits & QS_RAWINPUT) signal_bits |= QS_KEY | QS_MOUSEMOVE | QS_MOUSEBUTTON;

        thread_info->client_info.msg_source = prev_source;
        wake_mask = filter->mask & (QS_SENDMESSAGE | QS_SMRESULT);

        if (check_queue_bits( wake_mask, filter->mask, wake_mask | signal_bits, filter->mask | clear_bits,
                              &wake_bits, &changed_bits, filter->internal ))
        {
            if (myos_timer_filter_needs_window_validation( hwnd, signal_bits, first, last ))
            {
                res = myos_win32u_validate_timer_window_fast( wine_server_user_handle( hwnd ) );
            }
            else
                res = STATUS_SUCCESS;
            if (!res) res = STATUS_PENDING;
        }
        else SERVER_START_REQ( get_message )
        {
            req->internal  = filter->internal;
            /* What is there is not new any more once a PeekMessage begins; what comes while it handles sent messages is (as on Windows, qstat.c). */
            req->flags     = ask | (again ? MYOS_PM_AGAIN : 0);
            req->get_win   = wine_server_user_handle( hwnd );
            req->get_first = first;
            req->get_last  = last;
            req->hw_id     = hw_id;
            req->wake_mask = wake_mask;
            req->changed_mask = filter->mask;
            wine_server_set_reply( req, buffer, buffer_size );
            if (!(res = wine_server_call( req )))
            {
                size = wine_server_reply_size( reply );
                info.type        = reply->type;
                info.msg.hwnd    = wine_server_ptr_handle( reply->win );
                info.msg.message = reply->msg;
                info.msg.wParam  = reply->wparam;
                info.msg.lParam  = reply->lparam;
                info.msg.time    = reply->time;
                info.msg.pt.x    = reply->x;
                info.msg.pt.y    = reply->y;
                hw_id            = 0;
            }
            else buffer_size = reply->total;
        }
        SERVER_END_REQ;
        again = TRUE;

        if (res)
        {
            if (buffer != buffer_init) free( buffer );
            if (res == STATUS_PENDING && core)
            {
                buffer = buffer_init;
                buffer_size = sizeof(buffer_init);
                if (!(core & CORE_NEWS)) core_port_dispatch();
                else if (core_port_tell( hwnd, flags, msg ))
                {
                    thread_info->client_info.message_pos   = MAKELONG( msg->pt.x, msg->pt.y );
                    thread_info->client_info.message_time  = msg->time;
                    thread_info->client_info.message_extra = 0;
                    thread_info->client_info.msg_source = msg_source_unavailable;
                    call_hooks( WH_GETMESSAGE, HC_ACTION, flags & PM_REMOVE, (LPARAM)msg, sizeof(*msg) );
                    return 1;
                }
                continue;
            }
            if (res == STATUS_PENDING)
            {
                if (hwnd == (HWND)-1) signal_idle_event( idle_event );
                return 0;
            }
            if (res != STATUS_BUFFER_OVERFLOW)
            {
                DbgPrint("[PEEK-ERR] wine_server_call res=0x%x hwnd=%p first=0x%x last=0x%x flags=0x%x mask=0x%x hw_id=%u\n",
                         (unsigned)res, hwnd, first, last, flags, filter->mask, hw_id);
                RtlSetLastWin32Error( window_error(res) );
                return -1;
            }
            if (!(buffer = malloc( buffer_size )))
            {
                DbgPrint("[PEEK-ERR] malloc failed buffer_size=%zu\n", buffer_size);
                return -1;
            }
            continue;
        }

        TRACE( "got type %d msg %x (%s) hwnd %p wp %lx lp %lx\n",
               info.type, info.msg.message,
               (info.type == MSG_WINEVENT) ? "MSG_WINEVENT" : debugstr_msg_name(info.msg.message, info.msg.hwnd),
               info.msg.hwnd, (long)info.msg.wParam, info.msg.lParam );

        switch(info.type)
        {
        case MSG_ASCII:
        case MSG_UNICODE:
            info.flags = ISMEX_SEND;
            break;
        case MSG_NOTIFY:
            info.flags = ISMEX_NOTIFY;
            /* unpack_message may have to reallocate */
            if (buffer == buffer_init)
            {
                buffer = malloc( buffer_size );
                memcpy( buffer, buffer_init, buffer_size );
            }
            if (!unpack_message( info.msg.hwnd, info.msg.message, &info.msg.wParam,
                                 &info.msg.lParam, &buffer, size, &buffer_size ))
                continue;
            break;
        case MSG_CALLBACK:
            info.flags = ISMEX_CALLBACK;
            break;
        case MSG_CALLBACK_RESULT:
            if (size >= sizeof(msg_data->callback))
                call_sendmsg_callback( wine_server_get_ptr(msg_data->callback.callback),
                                       info.msg.hwnd, info.msg.message,
                                       msg_data->callback.data, msg_data->callback.result );
            continue;
        case MSG_WINEVENT:
            if (size >= sizeof(msg_data->winevent))
            {
                struct win_event_hook_params params;
                void *ret_ptr;
                ULONG ret_len;

                params.proc = wine_server_get_ptr( msg_data->winevent.hook_proc );
                size -= sizeof(msg_data->winevent);
                if (size)
                {
                    size = min( size, sizeof(params.module) - sizeof(WCHAR) );
                    memcpy( params.module, &msg_data->winevent + 1, size );
                }
                params.module[size / sizeof(WCHAR)] = 0;
                size = FIELD_OFFSET( struct win_event_hook_params, module[size / sizeof(WCHAR) + 1] );

                params.handle    = wine_server_ptr_handle( msg_data->winevent.hook );
                params.event     = info.msg.message;
                params.hwnd      = info.msg.hwnd;
                params.object_id = info.msg.wParam;
                params.child_id  = info.msg.lParam;
                params.tid       = msg_data->winevent.tid;
                params.time      = info.msg.time;

                KeUserModeCallback( NtUserCallWinEventHook, &params, size, &ret_ptr, &ret_len );
            }
            continue;
        case MSG_HOOK_LL:
            info.flags = ISMEX_SEND;
            result = 0;
            if (info.msg.message == WH_KEYBOARD_LL && size >= sizeof(msg_data->hardware))
            {
                KBDLLHOOKSTRUCT hook;

                hook.vkCode      = LOWORD( info.msg.lParam );
                hook.scanCode    = HIWORD( info.msg.lParam );
                hook.flags       = msg_data->hardware.flags;
                hook.time        = info.msg.time;
                hook.dwExtraInfo = msg_data->hardware.info;
                TRACE( "calling keyboard LL hook vk %x scan %x flags %x time %u info %lx\n",
                       hook.vkCode, hook.scanCode, hook.flags,
                       hook.time, hook.dwExtraInfo );
                result = call_hooks( WH_KEYBOARD_LL, HC_ACTION, info.msg.wParam,
                                     (LPARAM)&hook, sizeof(hook) );
            }
            else if (info.msg.message == WH_MOUSE_LL && size >= sizeof(msg_data->hardware))
            {
                RECT rect = {info.msg.pt.x, info.msg.pt.y, info.msg.pt.x, info.msg.pt.y};
                MSLLHOOKSTRUCT hook;

                rect = map_rect_raw_to_virt( rect, 0 );
                info.msg.pt.x = rect.left;
                info.msg.pt.y = rect.top;

                hook.pt          = info.msg.pt;
                hook.mouseData   = info.msg.lParam;
                hook.flags       = msg_data->hardware.flags;
                hook.time        = info.msg.time;
                hook.dwExtraInfo = msg_data->hardware.info;
                TRACE( "calling mouse LL hook pos %d,%d data %x flags %x time %u info %lx\n",
                       hook.pt.x, hook.pt.y, hook.mouseData, hook.flags,
                       hook.time, hook.dwExtraInfo );
                result = call_hooks( WH_MOUSE_LL, HC_ACTION, info.msg.wParam,
                                     (LPARAM)&hook, sizeof(hook) );
            }
            reply_message( &info, result, &info.msg );
            continue;
        case MSG_OTHER_PROCESS:
            info.flags = ISMEX_SEND;
            /* unpack_message may have to reallocate */
            if (buffer == buffer_init)
            {
                buffer = malloc( buffer_size );
                memcpy( buffer, buffer_init, buffer_size );
            }
            if (!unpack_message( info.msg.hwnd, info.msg.message, &info.msg.wParam,
                                 &info.msg.lParam, &buffer, size, &buffer_size ))
            {
                /* ignore it */
                reply_message( &info, 0, &info.msg );
                continue;
            }
            break;
        case MSG_HARDWARE:
            if (size >= sizeof(msg_data->hardware))
            {
                hw_id = msg_data->hardware.hw_id;
                if (!process_hardware_message( &info.msg, hw_id, &msg_data->hardware,
                                               hwnd, first, last, flags & PM_REMOVE ))
                {
                    TRACE("dropping msg %x\n", info.msg.message );
                    continue;  /* ignore it */
                }
                *msg = info.msg;
                thread_info->client_info.message_pos   = MAKELONG( info.msg.pt.x, info.msg.pt.y );
                thread_info->client_info.message_time  = info.msg.time;
                thread_info->client_info.message_extra = msg_data->hardware.info;
                if (info.msg.message == WM_KEYDOWN || info.msg.message == WM_KEYUP ||
                    info.msg.message == WM_SYSKEYDOWN || info.msg.message == WM_SYSKEYUP ||
                    info.msg.message == WM_CHAR || info.msg.message == WM_SYSCHAR)
                {
                    DbgPrint("[PEEK-KEY] return type=hardware hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx hw_id=%u remove=%u\n",
                             info.msg.hwnd, info.msg.message, (long)info.msg.wParam,
                             info.msg.lParam, hw_id, !!(flags & PM_REMOVE));
                }
                if (buffer != buffer_init) free( buffer );
                call_hooks( WH_GETMESSAGE, HC_ACTION, flags & PM_REMOVE, (LPARAM)msg, sizeof(*msg) );
                return 1;
            }
            continue;
        case MSG_POSTED:
            if (info.msg.message == WM_WINE_MYOS_POINTER) take_pointer_note( &info.msg, !!(flags & PM_REMOVE) );
            else if (info.msg.message == WM_MOUSELEAVE && sinks_in_use && (flags & PM_REMOVE)) pointer_leaves( info.msg.hwnd );
            if (info.msg.message & 0x80000000)  /* internal message */
            {
                if (flags & PM_REMOVE)
                {
                    handle_internal_message( info.msg.hwnd, info.msg.message,
                                             info.msg.wParam, info.msg.lParam );
                    /* if this is a nested call return right away */
                    if (first == info.msg.message && last == info.msg.message)
                    {
                        if (buffer != buffer_init) free( buffer );
                        return 0;
                    }
                }
                else
                {
                    struct peek_message_filter new_filter =
                    {
                        .hwnd = info.msg.hwnd,
                        .flags = flags | PM_REMOVE,
                        .first = info.msg.message,
                        .last = info.msg.message,
                        .mask = filter->mask,
                        .internal = filter->internal,
                    };
                    peek_message( msg, &new_filter );
                }
                continue;
            }
            if (info.msg.message >= WM_DDE_FIRST && info.msg.message <= WM_DDE_LAST)
            {
                struct unpack_dde_message_result *result;
                struct unpack_dde_message_params *params;
                NTSTATUS status;
                ULONG len;

                len = FIELD_OFFSET( struct unpack_dde_message_params, data[size] );
                if (!(params = malloc( len )))
                    continue;
                params->hwnd    = info.msg.hwnd;
                params->message = info.msg.message;
                params->wparam  = info.msg.wParam;
                params->lparam  = info.msg.lParam;
                if (size) memcpy( params->data, buffer, size );
                status = KeUserModeCallback( NtUserUnpackDDEMessage, params, len, (void **)&result, &len );
                free( params );
                if (status) continue; /* ignore it */
                if (len == sizeof(*result))
                {
                    info.msg.wParam = result->wparam;
                    info.msg.lParam = result->lparam;
                }
            }
            if (info.msg.message == WM_TIMER || info.msg.message == WM_SYSTIMER)
            {
                if (!(flags & PM_NOYIELD)) signal_idle_event( idle_event );
            }
            *msg = info.msg;
            msg->pt = point_phys_to_win_dpi( info.msg.hwnd, info.msg.pt );
            thread_info->client_info.message_pos   = MAKELONG( msg->pt.x, msg->pt.y );
            thread_info->client_info.message_time  = info.msg.time;
            thread_info->client_info.message_extra = 0;
            thread_info->client_info.msg_source = msg_source_unavailable;
            if (info.msg.message == WM_KEYDOWN || info.msg.message == WM_KEYUP ||
                info.msg.message == WM_SYSKEYDOWN || info.msg.message == WM_SYSKEYUP ||
                info.msg.message == WM_CHAR || info.msg.message == WM_SYSCHAR)
            {
                DbgPrint("[PEEK-KEY] return type=posted hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx remove=%u\n",
                         info.msg.hwnd, info.msg.message, (long)info.msg.wParam,
                         info.msg.lParam, !!(flags & PM_REMOVE));
            }
            if (buffer != buffer_init) free( buffer );
            call_hooks( WH_GETMESSAGE, HC_ACTION, flags & PM_REMOVE, (LPARAM)msg, sizeof(*msg) );
            return 1;
        }

        /* if we get here, we have a sent message; call the window procedure */
        info.prev = thread_info->receive_info;
        thread_info->receive_info = &info;
        thread_info->client_info.msg_source = msg_source_unavailable;
        thread_info->client_info.receive_flags = info.flags;
        if (info.msg.message == WM_KEYDOWN || info.msg.message == WM_KEYUP ||
            info.msg.message == WM_SYSKEYDOWN || info.msg.message == WM_SYSKEYUP ||
            info.msg.message == WM_CHAR || info.msg.message == WM_SYSCHAR)
        {
            DbgPrint("[PEEK-KEY] send hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx type=%u\n",
                     info.msg.hwnd, info.msg.message, (long)info.msg.wParam,
                     info.msg.lParam, info.type);
        }
        if (core_port_sent( &info.msg )) result = 0;
        else result = call_window_proc( info.msg.hwnd, info.msg.message, info.msg.wParam,
                                        info.msg.lParam, info.type, FALSE, WMCHAR_MAP_RECVMESSAGE,
                                        info.type == MSG_ASCII );
        if (thread_info->receive_info == &info)
            reply_winproc_result( result, info.msg.hwnd, info.msg.message,
                                  info.msg.wParam, info.msg.lParam );

        /* if some PM_QS* flags were specified, only handle sent messages from now on */
        if (HIWORD(flags) && !filter->mask) flags = PM_QS_SENDMESSAGE | LOWORD(flags);
    }
}

/***********************************************************************
 *           process_sent_messages
 *
 * Process all pending sent messages.
 */
/* MyOS: whether the shared queue state shows a sent message waiting (no server request) */
static BOOL myos_queue_has_sent_message(void)
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const queue_shm_t *queue_shm;
    BOOL ret = FALSE;
    UINT status;

    while ((status = get_shared_queue( &lock, &queue_shm )) == STATUS_PENDING)
        ret = (queue_shm->wake_bits & QS_SENDMESSAGE) != 0;
    return !status && ret;
}

static void process_sent_messages(void)
{
    struct peek_message_filter filter = {.flags = PM_REMOVE | PM_QS_SENDMESSAGE};
    MSG msg;
    peek_message( &msg, &filter );
}

/***********************************************************************
 *           get_server_queue_handle
 *
 * Get a handle to the server message queue for the current thread.
 */
static HANDLE get_server_queue_handle(void)
{
    struct user_thread_info *thread_info = get_user_thread_info();
    HANDLE ret;

    ret = thread_info->server_queue;
    if (ret && !myos_win32u_is_current_queue_handle( ret ))
    {
        static int stale_queue_handle_log_count;
        if (stale_queue_handle_log_count++ < 64)
            DbgPrint("[QUEUE-HANDLE] discard stale server_queue=%p tid=%lu\n",
                     ret, GetCurrentThreadId());
        thread_info->server_queue = 0;
        thread_info->idle_event = 0;
        ret = 0;
    }

    if (!ret)
    {
        SERVER_START_REQ( get_msg_queue_handle )
        {
            wine_server_call( req );
            thread_info->server_queue = wine_server_ptr_handle( reply->handle );
            thread_info->idle_event = wine_server_ptr_handle( reply->idle_event );
        }
        SERVER_END_REQ;
        if (!(ret = thread_info->server_queue)) ERR( "Cannot get server thread queue\n" );
    }
    return ret;
}

static BOOL is_queue_signaled(void)
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const queue_shm_t *queue_shm;
    BOOL signaled = FALSE;
    UINT status;

    while ((status = get_shared_queue( &lock, &queue_shm )) == STATUS_PENDING)
        signaled = (queue_shm->wake_bits & queue_shm->wake_mask) || (queue_shm->changed_bits & queue_shm->changed_mask);
    return !status && signaled;
}

/* [MSGWAIT-SPIN]: a thread whose MsgWaitForMultipleObjects returns "input" at once from the first
 * check 400 times within 5 s names the queue's bits (an idle Excel looped in CoWaitForMultipleHandles
 * like that, 2026-12-03) */
static void msgwait_spin_note( UINT wake_mask, UINT changed_mask, DWORD flags )
{
    static unsigned int n;
    static ULONGLONG t0;
    static DWORD last_tid;
    static int logged;
    ULONGLONG now = get_tick_count();
    DWORD tid = GetCurrentThreadId();
    struct object_lock lock = OBJECT_LOCK_INIT;
    const queue_shm_t *queue_shm;
    UINT wb = 0, cb = 0, wm = 0, cm = 0;
    char line[200];

    if (tid != last_tid || !t0 || now - t0 > 5000) { last_tid = tid; t0 = now; n = 0; }
    if (++n != 400 || logged >= 16) return;
    while (get_shared_queue( &lock, &queue_shm ) == STATUS_PENDING)
    {
        wb = queue_shm->wake_bits; cb = queue_shm->changed_bits;
        wm = queue_shm->wake_mask; cm = queue_shm->changed_mask;
    }
    logged++;
    snprintf( line, sizeof(line), "[MSGWAIT-SPIN] tid %04x: 400 immediate returns in <5 s: wake_bits 0x%x changed_bits 0x%x "
              "(queue masks 0x%x/0x%x, asked 0x%x/0x%x flags 0x%x)\n", (UINT)GetCurrentThreadId(), wb, cb, wm, cm,
              wake_mask, changed_mask, (UINT)flags );
    myos_print( line );
}

static BOOL check_queue_masks( UINT wake_mask, UINT changed_mask )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const queue_shm_t *queue_shm;
    BOOL skip = FALSE;
    UINT status;

    if (myos_win32u_queue_news()) return FALSE;         /* what is known about the queue is not true any more */
    while ((status = get_shared_queue( &lock, &queue_shm )) == STATUS_PENDING)
        skip = queue_shm->wake_mask == wake_mask && queue_shm->changed_mask == changed_mask;
    return !status && skip;
}

static BOOL check_internal_bits( UINT mask )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const queue_shm_t *queue_shm;
    BOOL signaled = FALSE;
    UINT status;

    while ((status = get_shared_queue( &lock, &queue_shm )) == STATUS_PENDING)
        signaled = queue_shm->internal_bits & mask;
    if (status) return FALSE;

    return signaled;
}

/* waiting: a wait with these masks is under way; returns whether it ends.  Without one the masks stay those of the last wait (a message loop told
 * the server two sets of them in turns for every message). */
static BOOL process_driver_events( UINT events_mask, UINT wake_mask, UINT changed_mask, BOOL waiting )
{
    BOOL drained = FALSE;

    if (myos_win32u_server_uses_wineserver() || check_internal_bits( QS_DRIVER ))
        drained = user_driver->pProcessEvents( events_mask );

    if (waiting && (drained || !check_queue_masks( wake_mask, changed_mask )))
    {
        SERVER_START_REQ( set_queue_mask )
        {
            req->poll_events = drained;
            req->wake_mask = wake_mask;
            req->changed_mask = changed_mask;
            wine_server_call( req );
        }
        SERVER_END_REQ;
    }

    /* process every pending internal hardware messages */
    if (check_internal_bits( QS_HARDWARE ))
    {
        struct peek_message_filter filter = {.internal = TRUE};
        MSG msg;
        peek_message( &msg, &filter );
    }

    return waiting && is_queue_signaled();
}

void check_for_events( UINT flags )
{
    if (!process_driver_events( flags, 0, 0, FALSE ) && !(flags & QS_PAINT)) flush_window_surfaces( TRUE );
}

/* monotonic timer tick for throttling driver event checks */
static inline LONGLONG get_driver_check_time(void)
{
    /* MyOS updates KUSER_SHARED_DATA at the PIT tick rate (10ms).  Using it
     * here keeps the fallback driver poll out of the QPC syscall hot path. */
    return (LONGLONG)get_tick_count();
}

/* check for driver events if we detect that the app is not properly consuming messages */
static inline void check_for_driver_events(void)
{
    if (get_user_thread_info()->last_driver_time != get_driver_check_time())
    {
        flush_window_surfaces( FALSE );
        process_driver_events( QS_ALLINPUT, 0, 0, FALSE );
        get_user_thread_info()->last_driver_time = get_driver_check_time();
    }
}

/* helper for kernel32->ntdll timeout format conversion */
static inline LARGE_INTEGER *get_nt_timeout( LARGE_INTEGER *time, DWORD timeout )
{
    if (timeout == INFINITE) return NULL;
    time->QuadPart = (ULONGLONG)timeout * -10000;
    return time;
}

/* wait for message or signaled handle */
#include <stdarg.h>
extern void myos_win32u_trace_print(const char *str);
static void myos_probe_print(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    myos_win32u_trace_print(buf);
}

static DWORD wait_message( DWORD count, const HANDLE *handles, DWORD timeout, DWORD wake_mask, DWORD changed_mask, DWORD flags )
{
    struct thunk_lock_params params = {.dispatch.callback = thunk_lock_callback};
    WAIT_TYPE type = flags & MWMO_WAITALL ? WaitAll : WaitAny;
    LARGE_INTEGER time, now, *abs;
    void *ret_ptr;
    ULONG ret_len;
    DWORD ret;
    DWORD wait_start = timeout == INFINITE ? 0 : get_tick_count();
    BOOL probe_wait = FALSE;
    BOOL probe_begin_logged = FALSE;
    BOOL input_handles_off = FALSE;
    BOOL driver_seen = TRUE;            /* the window manager's events have been fetched just now */
    BOOL waited = FALSE, there;
    unsigned int input_wakes_in_a_row = 0, queue_wakes_in_a_row = 0;
#if MYOS_WINE_INPUT_HANG_DEBUG
    DWORD diag_start = get_tick_count();
    DWORD diag_last = diag_start;
    unsigned int diag_synthetic_loops = 0;
#endif

    if (probe_wait)
    {
        static volatile unsigned long msgwait_begin_count;
        unsigned long n = __sync_add_and_fetch( &msgwait_begin_count, 1 );
        if (n <= 96)
        {
            myos_probe_print("[MSGWAIT-PROBE] begin count=%lu timeout=%lu wake=%08x changed=%08x flags=%08x h0=%p h1=%p\n",
                     (unsigned long)count, (unsigned long)timeout, wake_mask, changed_mask,
                     flags, count ? handles[0] : 0, count > 1 ? handles[1] : 0);
            probe_begin_logged = TRUE;
        }
    }

    if (!KeUserDispatchCallback( &params.dispatch, sizeof(params), &ret_ptr, &ret_len ) &&
        ret_len == sizeof(params.locks))
    {
        params.locks = *(DWORD *)ret_ptr;
        params.restore = TRUE;
    }

    /* MyOS: with MWMO_WAITALL a message that is already waiting does not end the wait - the
     * call returns when every object is signalled AND input is there (the queue's event is one
     * of the objects waited for below; when the input is there already the others are).  The
     * shortcut returned "input" at once whenever the message had arrived before the wait began. */
    there = process_driver_events( QS_ALLINPUT, wake_mask, changed_mask, TRUE );
    if (!there && type != WaitAll && get_user_thread_info()->core_port)
        there = core_port_ready( get_user_thread_info()->core_port, wake_mask | changed_mask );
    if (there && type != WaitAll)
    {
        ret = count - 1;
        msgwait_spin_note( wake_mask, changed_mask, flags );
    }
    else if (there)
        ret = count > 1 ? NtWaitForMultipleObjects( count - 1, handles, type, !!(flags & MWMO_ALERTABLE), get_nt_timeout( &time, timeout ) ) : 0;
    else
    {
        if (!(changed_mask & QS_SMRESULT)) signal_idle_event( get_user_thread_info()->idle_event );

        for (;;)
        {
            DWORD wait_timeout = timeout;
            DWORD remaining_timeout = timeout;
            BOOL synthetic_timeout = FALSE;

            /* MyOS: the queue's event is what every wait looks at first.  When it stays set although there is
             * nothing for this wait (WIN32SRV refused the requests of a whole process once), neither the window
             * manager's events nor the poll rounds came to their turn - the clicks piled up and the window looked
             * dead.  After a few such rounds they are fetched here, and the loop leaves the CPU to others. */
            if (queue_wakes_in_a_row > 4)
            {
                user_driver->pProcessEvents( QS_ALLINPUT );
                if (queue_wakes_in_a_row > 64)
                {
                    time.QuadPart = -10000;
                    NtDelayExecution( FALSE, &time );
                }
            }

            if (timeout != INFINITE)
            {
                DWORD elapsed = get_tick_count() - wait_start;
                if (elapsed >= timeout && waited)
                {
                    ret = WAIT_TIMEOUT;
                    break;
                }
                /* A time limit of 0 asks how the handles are now.  (Until 2026-12-26 it was over before they were looked at: MsgWaitForMultipleObjects
                 * with 0 never told that one of them was signalled.) */
                remaining_timeout = elapsed < timeout ? timeout - elapsed : 0;
                wait_timeout = remaining_timeout;
            }
            waited = TRUE;

            {
                DWORD poll_timeout = myos_win32u_queue_wait_timeout_ms( wake_mask, changed_mask,
                                                                        remaining_timeout, count > 1 );
                if (poll_timeout < wait_timeout)
                {
                    wait_timeout = poll_timeout;
                    synthetic_timeout = TRUE;
                }
            }

            if (timeout == INFINITE && wait_timeout != timeout)
            {
                synthetic_timeout = TRUE;
            }

            abs = get_nt_timeout( &time, wait_timeout );
            if (abs && !synthetic_timeout)
            {
                NtQuerySystemTime( &now );
                abs->QuadPart = now.QuadPart - abs->QuadPart;
            }

            /* MyOS: the event queues of this thread's own windows are waited for as well, so
             * input from the window manager ends the wait at once (it was only seen at the
             * next poll, and never by a wait with a handle of the program's own and no time
             * limit: Open Salamander's menu loop).  Not for a wait-all. */
            {
                HANDLE all_handles[MAXIMUM_WAIT_OBJECTS];
                struct core_port *core = get_user_thread_info()->core_port;
                DWORD extra = 0, core_at = MAXIMUM_WAIT_OBJECTS;

                if (type == WaitAny && !input_handles_off && count && count < MAXIMUM_WAIT_OBJECTS)
                {
                    DWORD room = MAXIMUM_WAIT_OBJECTS - count;
                    extra = myos_driver_input_wait_handles( all_handles + count, room > 8 ? 8 : room );
                }
                /* the completion port of the thread's messages (coreport.h) */
                if (core && core->port && type == WaitAny && count && count + extra < MAXIMUM_WAIT_OBJECTS)
                {
                    core_at = count + extra++;
                    all_handles[core_at] = core->port;
                }
                if (extra)
                {
                    memcpy( all_handles, handles, count * sizeof(HANDLE) );
                    ret = NtWaitForMultipleObjects( count + extra, all_handles, type, !!(flags & MWMO_ALERTABLE), abs );
                    if (ret == core_at)
                    {
                        queue_wakes_in_a_row = 0;
                        if (!core_port_ready( core, wake_mask | changed_mask )) continue;
                        ret = count - 1;
                        break;
                    }
                    if (ret >= count && ret < count + extra)
                    {
                        /* handled like a poll round below: the driver takes its events, and
                         * the wait ends when they are something this wait asked for.  A queue
                         * this thread never empties must not turn the wait into a loop: after
                         * 64 such rounds in a row this call goes back to polling. */
                        myos_driver_input_woken( all_handles[ret] );
                        if (++input_wakes_in_a_row >= 64)
                        {
                            input_handles_off = TRUE;
                            myos_driver_input_stuck( all_handles[ret] );
                        }
                        ret = WAIT_TIMEOUT;
                        synthetic_timeout = TRUE;
                    }
                    else input_wakes_in_a_row = 0;
                }
                else
                    ret = NtWaitForMultipleObjects( count, handles, type, !!(flags & MWMO_ALERTABLE), abs );
            }
#if MYOS_WINE_INPUT_HANG_DEBUG
            if (synthetic_timeout && ret == WAIT_TIMEOUT)
            {
                DWORD diag_now = get_tick_count();

                diag_synthetic_loops++;
                if (diag_now - diag_last >= 5000)
                {
                    myos_input_diag_printf(
                        "[WINE-HANG:msgwait t=%lu.%03lu] tid=%lu count=%lu timeout=%lu "
                        "remaining=%lu wait=%lu wake=0x%x changed=0x%x flags=0x%x "
                        "loops=%u h0=%p h1=%p\n",
                        (unsigned long)(diag_now / 1000), (unsigned long)(diag_now % 1000),
                        (unsigned long)(ULONG_PTR)NtCurrentTeb()->ClientId.UniqueThread,
                        (unsigned long)count, (unsigned long)timeout,
                        (unsigned long)remaining_timeout, (unsigned long)wait_timeout,
                        wake_mask, changed_mask, flags, diag_synthetic_loops,
                        count ? handles[0] : 0, count > 1 ? handles[1] : 0 );
                    diag_last = diag_now;
                }
            }
#endif
            if (ret != count - 1) queue_wakes_in_a_row = 0;
            else queue_wakes_in_a_row++;
            if (probe_wait)
            {
                static volatile unsigned long msgwait_ret_count;
                unsigned long n = __sync_add_and_fetch( &msgwait_ret_count, 1 );
                if (n <= 160 && (ret != WAIT_TIMEOUT || n <= 80))
                    myos_probe_print("[MSGWAIT-PROBE] ntwait ret=%lu count=%lu wait=%lu synth=%d wake=%08x changed=%08x\n",
                             (unsigned long)ret, (unsigned long)count, (unsigned long)wait_timeout,
                             synthetic_timeout, wake_mask, changed_mask);
            }
            if (ret == WAIT_TIMEOUT && synthetic_timeout)
            {
                if (process_driver_events( QS_ALLINPUT, wake_mask, changed_mask, TRUE ) && type != WaitAll)
                {
                    ret = count - 1;
                    break;
                }
                if (timeout != INFINITE && get_tick_count() - wait_start >= timeout)
                    break;
                continue;
            }
            if (ret != count - 1) break;
            /* GetMessage looks for the message itself, and learns with it how the queue looks then: no question before */
            if ((flags & MYOS_MWMO_GETMESSAGE) && myos_win32u_queue_news())
            {
                driver_seen = FALSE;
                break;
            }
            myos_win32u_queue_woken();
            if (process_driver_events( QS_ALLINPUT, wake_mask, changed_mask, TRUE )) break;
        }
    }

    if (HIWORD(ret)) /* is it an error code? */
    {
        RtlSetLastWin32Error( window_error(ret) );
        ret = WAIT_FAILED;
    }

    if (ret == WAIT_TIMEOUT && !count && !timeout) NtYieldExecution();
    if (ret == count - 1 && driver_seen) get_user_thread_info()->last_driver_time = get_driver_check_time();

    KeUserDispatchCallback( &params.dispatch, sizeof(params), &ret_ptr, &ret_len );

    if (probe_begin_logged)
        myos_probe_print("[MSGWAIT-PROBE] return ret=%lu count=%lu wake=%08x changed=%08x\n",
                 (unsigned long)ret, (unsigned long)count, wake_mask, changed_mask);

#if MYOS_WINE_INPUT_HANG_DEBUG
    if (diag_synthetic_loops && get_tick_count() - diag_start >= 5000)
    {
        DWORD diag_now = get_tick_count();

        myos_input_diag_printf(
            "[WINE-HANG:msgwait-exit t=%lu.%03lu] tid=%lu ret=%lu count=%lu "
            "elapsed=%lu wake=0x%x changed=0x%x flags=0x%x loops=%u\n",
            (unsigned long)(diag_now / 1000), (unsigned long)(diag_now % 1000),
            (unsigned long)(ULONG_PTR)NtCurrentTeb()->ClientId.UniqueThread,
            (unsigned long)ret, (unsigned long)count,
            (unsigned long)(diag_now - diag_start), wake_mask, changed_mask,
            flags, diag_synthetic_loops );
    }
#endif

    return ret;
}

/***********************************************************************
 *           wait_objects
 *
 * Wait for multiple objects including the server queue, with specific queue masks.
 */
static DWORD wait_objects( DWORD count, const HANDLE *handles, DWORD timeout,
                           DWORD wake_mask, DWORD changed_mask, DWORD flags )
{
    assert( count );  /* we must have at least the server queue */

    flush_window_surfaces( TRUE );

    return wait_message( count, handles, timeout, wake_mask, changed_mask, flags );
}

static HANDLE normalize_std_handle( HANDLE handle )
{
    if (handle == (HANDLE)STD_INPUT_HANDLE)
        return NtCurrentTeb()->Peb->ProcessParameters->hStdInput;
    if (handle == (HANDLE)STD_OUTPUT_HANDLE)
        return NtCurrentTeb()->Peb->ProcessParameters->hStdOutput;
    if (handle == (HANDLE)STD_ERROR_HANDLE)
        return NtCurrentTeb()->Peb->ProcessParameters->hStdError;

    return handle;
}

/***********************************************************************
 *           NtUserMsgWaitForMultipleObjectsEx   (win32u.@)
 */
DWORD WINAPI NtUserMsgWaitForMultipleObjectsEx( DWORD count, const HANDLE *handles,
                                                DWORD timeout, DWORD mask, DWORD flags )
{
    HANDLE wait_handles[MAXIMUM_WAIT_OBJECTS];
    const BOOL com = !!(mask & CORE_COM_WAIT);          /* MyOS: coreport.h */
    DWORD i;

    mask &= ~CORE_COM_WAIT;
    if (count > MAXIMUM_WAIT_OBJECTS-1)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return WAIT_FAILED;
    }

    /* add the queue to the handle list */
    for (i = 0; i < count; i++) wait_handles[i] = normalize_std_handle( handles[i] );
    wait_handles[count] = get_server_queue_handle();

    {
        DWORD ret;

        if (com) core_port_com( 1 );
        ret = wait_objects( count+1, wait_handles, timeout,
                            (flags & MWMO_INPUTAVAILABLE) ? mask : 0, mask, flags );
        if (com) core_port_com( -1 );
        /* MyOS: a wait does not handle messages that other threads have sent, it only ends for them; PeekMessage and GetMessage handle them
         * (measured on Windows 11, qstat.c).  Only a program that waits once more without having looked gets it done here: Office's shutdown loop
         * waits with MsgWaitForMultipleObjects(QS_ALLINPUT) and does not peek, a pending WM_USER notification from its own worker thread kept
         * the wait returning at once, the process never ended and took a core (2026-12-03). */
        if (ret == count && (mask & QS_SENDMESSAGE) && myos_queue_has_sent_message() && myos_win32u_sent_message_left()) process_sent_messages();
        return ret;
    }
}

/***********************************************************************
 *           NtUserWaitForInputIdle (win32u.@)
 */
DWORD WINAPI NtUserWaitForInputIdle( HANDLE process, DWORD timeout, BOOL wow )
{
    DWORD start_time, elapsed, ret;
    HANDLE handles[2];
    LARGE_INTEGER time;

    handles[0] = process;
    SERVER_START_REQ( get_process_idle_event )
    {
        req->handle = wine_server_obj_handle( process );
        wine_server_call_err( req );
        handles[1] = wine_server_ptr_handle( reply->event );
    }
    SERVER_END_REQ;
    if (!handles[1]) return WAIT_FAILED;  /* no event to wait on */

    start_time = NtGetTickCount();
    elapsed = 0;

    TRACE("waiting for %p\n", handles[1] );

    for (;;)
    {
        ret = NtUserMsgWaitForMultipleObjectsEx( 2, handles, timeout - elapsed, QS_SENDMESSAGE, 0 );
        switch (ret)
        {
        case WAIT_OBJECT_0:
            return 0;
        case WAIT_OBJECT_0+2:
            process_sent_messages();
            break;
        case WAIT_TIMEOUT:
            TRACE("timeout or error\n");
            return ret;
        case WAIT_FAILED:
        {
            DWORD remaining = timeout;
            NTSTATUS status;

            if (timeout != INFINITE)
            {
                if (elapsed >= timeout) return WAIT_TIMEOUT;
                remaining = timeout - elapsed;
            }

            status = NtWaitForSingleObject( handles[1], FALSE, get_nt_timeout( &time, remaining ) );
            if (status == STATUS_SUCCESS) return 0;
            if (status == STATUS_TIMEOUT) return WAIT_TIMEOUT;
            TRACE("fallback wait failed status %#lx\n", status );
            return WAIT_FAILED;
        }
        default:
            TRACE("finished\n");
            return 0;
        }
        if (timeout != INFINITE)
        {
            elapsed = NtGetTickCount() - start_time;
            if (elapsed > timeout)
                break;
        }
    }

    return WAIT_TIMEOUT;
}

/***********************************************************************
 *           NtUserWaitMessage (win32u.@)
 */
BOOL WINAPI NtUserWaitMessage(void)
{
    return NtUserMsgWaitForMultipleObjectsEx( 0, NULL, INFINITE, QS_ALLINPUT, 0 ) != WAIT_FAILED;
}

/***********************************************************************
 *           NtUserPeekMessage  (win32u.@)
 */
/* MyOS: who ends a message loop.  Every WM_QUIT that is posted (PostQuitMessage, PostMessage,
 * PostThreadMessage) and every one a thread takes out of its queue, and a GetMessage that fails,
 * as "[WM-QUIT] ..." lines (the first 24 of a process) - a modal loop that ends at once and a
 * program that leaves without a word are both this. */
static void myos_quit_trace( const char *what, UINT_PTR a, UINT_PTR b, void *caller )
{
    static LONG logged;
    char line[200];
    if (InterlockedIncrement( &logged ) > 24) return;
    snprintf( line, sizeof(line), "[WM-QUIT] pid %u tid %u %s %lx %lx (caller %p)\n",
              (unsigned)GetCurrentProcessId(), (unsigned)GetCurrentThreadId(), what,
              (unsigned long)a, (unsigned long)b, caller );
    myos_print( line );
}

BOOL WINAPI NtUserPeekMessage( MSG *msg_out, HWND hwnd, UINT first, UINT last, UINT flags )
{
    struct peek_message_filter filter = {.hwnd = hwnd, .first = first, .last = last, .flags = flags & ~CORE_COM_PEEK};
    MSG msg;
    int ret;

    user_check_not_lock();
    check_for_driver_events();

    if (flags & CORE_COM_PEEK) core_port_com( 1 );      /* MyOS: coreport.h */
    ret = peek_message( &msg, &filter );
    if (flags & CORE_COM_PEEK) core_port_com( -1 );
    if (ret <= 0)
    {
        if (!ret)
        {
            struct thunk_lock_params params = {.dispatch.callback = thunk_lock_callback};
            void *ret_ptr;
            ULONG ret_len;

            flush_window_surfaces( TRUE );

            if (!KeUserDispatchCallback( &params.dispatch, sizeof(params), &ret_ptr, &ret_len ) &&
                ret_len == sizeof(params.locks))
            {
                params.locks = *(DWORD *)ret_ptr;
                params.restore = TRUE;
            }
            NtYieldExecution();
            KeUserDispatchCallback( &params.dispatch, sizeof(params), &ret_ptr, &ret_len );
        }
        return FALSE;
    }

    check_for_driver_events();

    /* copy back our internal safe copy of message data to msg_out.
     * msg_out is a variable from the *program*, so it can't be used
     * internally as it can get "corrupted" by our use of SendMessage()
     * (back to the program) inside the message handling itself. */
    if (!msg_out)
    {
        RtlSetLastWin32Error( ERROR_NOACCESS );
        return FALSE;
    }
    *msg_out = msg;
    RtlSetLastWin32Error( 0 );          /* (measured) */
    if (msg.message == WM_QUIT && (flags & PM_REMOVE))
        myos_quit_trace( "PeekMessage took WM_QUIT, exit code / hwnd", msg.wParam, (UINT_PTR)msg.hwnd, __builtin_return_address( 0 ) );
    return TRUE;
}

/***********************************************************************
 *           NtUserGetMessage  (win32u.@)
 */
BOOL WINAPI NtUserGetMessage( MSG *msg, HWND hwnd, UINT first, UINT last )
{
    struct peek_message_filter filter = {.hwnd = hwnd, .first = first, .last = last};
    MSG safe_msg;
    HANDLE server_queue = get_server_queue_handle();
    unsigned int mask = QS_POSTMESSAGE | QS_SENDMESSAGE;  /* Always selected */
    int ret;
    void *caller = __builtin_return_address( 0 );

    MYOS_HOTPATH_DBG("[GETMSG-ENTRY] caller=%p msg_ptr=%p hwnd=%p first=0x%x last=0x%x msg_in=0x%x wp_in=0x%lx lp_in=0x%lx\n",
                     caller, msg, hwnd, first, last,
                     msg ? msg->message : 0,
                     msg ? (long)msg->wParam : 0,
                     msg ? (long)msg->lParam : 0);

    user_check_not_lock();
    check_for_driver_events();

    if (!msg)
    {
        DbgPrint("[GETMSG-RET] NULL-MSG caller=%p\n", caller);
        RtlSetLastWin32Error( ERROR_NOACCESS );
        return -1;
    }

    if (first || last)
    {
        if ((first <= WM_KEYLAST) && (last >= WM_KEYFIRST)) mask |= QS_KEY;
        if ( ((first <= WM_MOUSELAST) && (last >= WM_MOUSEFIRST)) ||
             ((first <= WM_NCMOUSELAST) && (last >= WM_NCMOUSEFIRST)) ) mask |= QS_MOUSE;
        if ((first <= WM_TIMER) && (last >= WM_TIMER)) mask |= QS_TIMER;
        if ((first <= WM_SYSTIMER) && (last >= WM_SYSTIMER)) mask |= QS_TIMER;
        if ((first <= WM_PAINT) && (last >= WM_PAINT)) mask |= QS_PAINT;
    }
    else mask = QS_ALLINPUT;

    filter.mask = mask;
    filter.flags = PM_REMOVE | (mask << 16);
    while (!(ret = peek_message( &safe_msg, &filter )))
    {
        struct core_port *core = get_user_thread_info()->core_port;

        if (core) core->filter = &filter;
        wait_objects( 1, &server_queue, INFINITE, mask & (QS_SENDMESSAGE | QS_SMRESULT), mask, MYOS_MWMO_GETMESSAGE );
        if (core) core->filter = NULL;
    }
    if (ret < 0)
    {
        DbgPrint("[GETMSG-RET] NEG caller=%p msg_ptr=%p ret=%d msg_stale=0x%x wp_stale=0x%lx lp_stale=0x%lx\n",
                 caller, msg, ret, msg->message, (long)msg->wParam, (long)msg->lParam);
        myos_quit_trace( "GetMessage FAILED (-1), hwnd / last error", (UINT_PTR)hwnd, RtlGetLastWin32Error(), caller );
        return -1;
    }

    check_for_driver_events();

    /* Use an internal MSG while peeking; sent messages can re-enter app code
     * and corrupt the caller's stack MSG before GetMessage returns. */
    *msg = safe_msg;

    if (msg->message == WM_KEYDOWN || msg->message == WM_KEYUP ||
        msg->message == WM_SYSKEYDOWN || msg->message == WM_SYSKEYUP ||
        msg->message == WM_CHAR || msg->message == WM_SYSCHAR)
    {
        DbgPrint("[GETMSG-KEY] caller=%p msg_ptr=%p hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx first=0x%x last=0x%x\n",
                 caller, msg, msg->hwnd, msg->message, (long)msg->wParam, msg->lParam, first, last);
    }
    else if (msg->message != WM_MOUSEMOVE && msg->message != WM_NCMOUSEMOVE)
    {
        MYOS_HOTPATH_DBG("[GETMSG-OK] caller=%p msg_ptr=%p hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx\n",
                         caller, msg, msg->hwnd, msg->message, (long)msg->wParam, msg->lParam);
    }

    if (msg->message == WM_QUIT)
        myos_quit_trace( "GetMessage took WM_QUIT, exit code / hwnd", msg->wParam, (UINT_PTR)msg->hwnd, caller );
    return msg->message != WM_QUIT;
}

/***********************************************************************
 *           put_message_in_queue
 *
 * Put a sent message into the destination queue.
 * For inter-process message, reply_size is set to expected size of reply data.
 */
static BOOL put_message_in_queue( const struct send_message_info *info, size_t *reply_size )
{
    struct packed_message data;
    union message_data msg_data;
    unsigned int res;
    int i;
    timeout_t timeout = TIMEOUT_INFINITE;

    /* Check for INFINITE timeout for compatibility with Win9x,
     * although Windows >= NT does not do so
     */
    if (info->type != MSG_NOTIFY &&
        info->type != MSG_CALLBACK &&
        info->type != MSG_POSTED &&
        info->timeout &&
        info->timeout != INFINITE)
    {
        /* timeout is signed despite the prototype */
        timeout = (timeout_t)max( 0, (int)info->timeout ) * -10000;
    }

    memset( &data, 0, sizeof(data) );
    if (info->type == MSG_OTHER_PROCESS || info->type == MSG_NOTIFY)
    {
        *reply_size = pack_message( info->hwnd, info->msg, info->wparam, info->lparam, &data );
        if (data.count == -1)
        {
            WARN( "cannot pack message %x\n", info->msg );
            return FALSE;
        }
    }
    else if (info->type == MSG_CALLBACK)
    {
        msg_data.callback.callback = wine_server_client_ptr( info->callback );
        msg_data.callback.data     = info->data;
        msg_data.callback.result   = 0;
        data.data[0] = &msg_data;
        data.size[0] = sizeof(msg_data.callback);
        data.count = 1;
    }
    else if (info->type == MSG_POSTED && info->msg >= WM_DDE_FIRST && info->msg <= WM_DDE_LAST)
    {
        struct post_dde_message_params params;
        void *ret_ptr;
        ULONG ret_len;

        params.hwnd     = info->hwnd;
        params.msg      = info->msg;
        params.wparam   = info->wparam;
        params.lparam   = info->lparam;
        params.dest_tid = info->dest_tid;
        res = KeUserModeCallback( NtUserPostDDEMessage, &params, sizeof(params), &ret_ptr, &ret_len );
        goto done;
    }

    SERVER_START_REQ( send_message )
    {
        req->id      = info->dest_tid;
        req->type    = info->type;
        req->flags   = 0;
        req->win     = wine_server_user_handle( info->hwnd );
        req->msg     = info->msg;
        req->wparam  = info->wparam;
        req->lparam  = info->lparam;
        req->timeout = timeout;

        if (info->flags & SMTO_ABORTIFHUNG) req->flags |= SEND_MSG_ABORT_IF_HUNG;
        for (i = 0; i < data.count; i++) wine_server_add_data( req, data.data[i], data.size[i] );
        res = wine_server_call( req );
    }
    SERVER_END_REQ;

done:
    if (res == STATUS_INVALID_PARAMETER) res = STATUS_NO_LDT;
    if (res) RtlSetLastWin32Error( window_error(res) );
    return !res;
}

/***********************************************************************
 *           post_dde_message_call
 */
static NTSTATUS post_dde_message_call( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                       const struct post_dde_message_call_params *params )
{
    NTSTATUS status;

    SERVER_START_REQ( send_message )
    {
        req->id      = params->dest_tid;
        req->type    = MSG_POSTED;
        req->flags   = 0;
        req->win     = wine_server_user_handle( hwnd );
        req->msg     = msg;
        req->wparam  = wparam;
        req->lparam  = lparam;
        req->timeout = TIMEOUT_INFINITE;
        wine_server_add_data( req, params->ptr, params->size );
        status = wine_server_call( req );
    }
    SERVER_END_REQ;
    return status;
}


/***********************************************************************
 *           wait_message_reply
 *
 * Wait until a sent message gets replied to.
 */
/* MyOS: the cross-thread send a thread is waiting in, for the "[SENDWAIT]" line below */
static struct { DWORD tid, dest_tid; HWND hwnd; UINT msg; WPARAM wp; LPARAM lp; } myos_pending_send[16];

static BOOL wait_message_reply( UINT flags, UINT timeout )
{
    HANDLE server_queue = get_server_queue_handle();
    DWORD myos_wait_start = get_tick_count();
    BOOL myos_wait_said = FALSE;
    unsigned int wake_mask = QS_SMRESULT | ((flags & SMTO_BLOCK) ? 0 : QS_SENDMESSAGE);
    BOOL use_timeout = timeout && timeout != INFINITE;
    DWORD timeout_start = use_timeout ? get_tick_count() : 0;
#if MYOS_WINE_INPUT_HANG_DEBUG
    DWORD diag_start = get_tick_count();
    DWORD diag_last = diag_start;
    unsigned int diag_loops = 0;
#endif

    for (;;)
    {
        UINT wake_bits, changed_bits;

        if (check_queue_bits( wake_mask, wake_mask, wake_mask, wake_mask,
                              &wake_bits, &changed_bits, FALSE ))
            wake_bits = wake_bits & wake_mask;
        else SERVER_START_REQ( set_queue_mask )
        {
            req->wake_mask    = wake_mask;
            req->changed_mask = wake_mask;
            wine_server_call( req );
            wake_bits = reply->wake_bits & wake_mask;
        }
        SERVER_END_REQ;

        if (wake_bits & QS_SMRESULT) return TRUE;  /* got a result */
        if (wake_bits & QS_SENDMESSAGE)
        {
            /* Process the sent message immediately */
            process_sent_messages();
            continue;
        }

        if (use_timeout)
        {
            DWORD elapsed = get_tick_count() - timeout_start;
            if (elapsed >= timeout)
            {
                RtlSetLastWin32Error( ERROR_TIMEOUT );
                return FALSE;
            }
        }

#if MYOS_WINE_INPUT_HANG_DEBUG
        diag_loops++;
        if (get_tick_count() - diag_last >= 3000)
        {
            DWORD diag_now = get_tick_count();

            myos_input_diag_printf(
                "[WINE-HANG:send-reply t=%lu.%03lu] tid=%lu flags=0x%x "
                "wake_mask=0x%x wake_bits=0x%x changed=0x%x elapsed=%lu loops=%u queue=%p\n",
                (unsigned long)(diag_now / 1000), (unsigned long)(diag_now % 1000),
                (unsigned long)(ULONG_PTR)NtCurrentTeb()->ClientId.UniqueThread,
                flags, wake_mask, wake_bits, changed_bits,
                (unsigned long)(diag_now - diag_start), diag_loops, server_queue );
            diag_last = diag_now;
        }
#endif
        /* MyOS: a send that has waited 5 s for its reply is named once - the receiving thread is
         * not taking messages (a SendMessage deadlock looks like an idle program otherwise) */
        if (!myos_wait_said && get_tick_count() - myos_wait_start >= 5000)
        {
            DWORD tid = GetCurrentThreadId();
            char line[240];
            myos_wait_said = TRUE;
            for (unsigned int i = 0; i < ARRAY_SIZE(myos_pending_send); i++)
            {
                if (myos_pending_send[i].tid != tid) continue;
                snprintf( line, sizeof(line), "[SENDWAIT] pid %u tid %u has waited 5 s for thread %u to answer message 0x%x (hwnd %p wp 0x%llx lp 0x%llx, flags 0x%x)\n",
                          (unsigned int)GetCurrentProcessId(), (unsigned int)tid, (unsigned int)myos_pending_send[i].dest_tid,
                          myos_pending_send[i].msg, myos_pending_send[i].hwnd, (unsigned long long)myos_pending_send[i].wp,
                          (unsigned long long)myos_pending_send[i].lp, flags );
                myos_print( line );
                {   /* who sent it: return addresses (module + RVA with build/_modat.sh) */
                    void *frames[20];
                    int n = RtlCaptureStackBackTrace( 0, ARRAY_SIZE(frames), frames, NULL ), k;
                    k = snprintf( line, sizeof(line), "[SENDWAIT-BT]" );
                    for (int f = 0; f < n && k < (int)sizeof(line) - 20; f++)
                        k += snprintf( line + k, sizeof(line) - k, " %llx", (unsigned long long)(ULONG_PTR)frames[f] );
                    snprintf( line + k, sizeof(line) - k, "\n" );
                    myos_print( line );
                }
                break;
            }
        }
        {
            DWORD wait_timeout = INFINITE;
            if (use_timeout)
            {
                DWORD elapsed = get_tick_count() - timeout_start;
                wait_timeout = elapsed >= timeout ? 0 : timeout - elapsed;
            }
            else if (!myos_wait_said) wait_timeout = 5000;      /* come back once for the line above */
            if (wait_message( 1, &server_queue, wait_timeout, wake_mask, wake_mask, 0 ) == WAIT_TIMEOUT &&
                use_timeout)
            {
                RtlSetLastWin32Error( ERROR_TIMEOUT );
                return FALSE;
            }
        }
    }
}

/***********************************************************************
 *           retrieve_reply
 *
 * Retrieve a message reply from the server.
 */
static LRESULT retrieve_reply( const struct send_message_info *info,
                               size_t reply_size, LRESULT *result )
{
    unsigned int status;
    void *reply_data = NULL;

    if (reply_size)
    {
        if (!(reply_data = malloc( reply_size )))
        {
            WARN( "no memory for reply, will be truncated\n" );
            reply_size = 0;
        }
    }
    SERVER_START_REQ( get_message_reply )
    {
        req->cancel = 1;
        if (reply_size) wine_server_set_reply( req, reply_data, reply_size );
        if (!(status = wine_server_call( req ))) *result = reply->result;
        reply_size = wine_server_reply_size( reply );
    }
    SERVER_END_REQ;
    if (!status && reply_size)
        unpack_reply( info->hwnd, info->msg, info->wparam, info->lparam, reply_data, reply_size );

    free( reply_data );

    TRACE( "hwnd %p msg %x (%s) wp %lx lp %lx got reply %lx (err=%d)\n",
           info->hwnd, info->msg, debugstr_msg_name(info->msg, info->hwnd), (long)info->wparam,
           info->lparam, *result, status );

    /* MSDN states that last error is 0 on timeout, but at least NT4 returns ERROR_TIMEOUT */
    if (status) RtlSetLastWin32Error( window_error(status) );
    return !status;
}

/***********************************************************************
 *           send_inter_thread_message
 */
static LRESULT send_inter_thread_message( const struct send_message_info *info, LRESULT *res_ptr )
{
    size_t reply_size = 0;

    TRACE( "hwnd %p msg %x (%s) wp %lx lp %lx\n",
           info->hwnd, info->msg, debugstr_msg_name(info->msg, info->hwnd),
           (long)info->wparam, info->lparam );

    user_check_not_lock();

    if (info->msg == WM_NOTIFY)
        DbgPrint("[MSG-XTHREAD] queue cur_tid=%lu dest_tid=%lu hwnd=%p msg=0x%x type=%u flags=0x%x wp=0x%llx lp=%p\n",
                 GetCurrentThreadId(), info->dest_tid, info->hwnd, info->msg, info->type,
                 info->flags, (unsigned long long)info->wparam, (void *)info->lparam);

    if (!put_message_in_queue( info, &reply_size )) return 0;

    /* there's no reply to wait for on notify/callback messages */
    if (info->type == MSG_NOTIFY || info->type == MSG_CALLBACK ||
        info->type == MSG_WINEVENT)
    {
        if (info->msg == WM_NOTIFY)
            DbgPrint("[MSG-XTHREAD] nowait cur_tid=%lu dest_tid=%lu hwnd=%p msg=0x%x type=%u\n",
                     GetCurrentThreadId(), info->dest_tid, info->hwnd, info->msg, info->type);
        return 1;
    }

    {
        DWORD tid = GetCurrentThreadId();
        unsigned int slot = tid % ARRAY_SIZE(myos_pending_send);
        BOOL ok;
        myos_pending_send[slot].dest_tid = info->dest_tid; myos_pending_send[slot].hwnd = info->hwnd;
        myos_pending_send[slot].msg = info->msg; myos_pending_send[slot].wp = info->wparam;
        myos_pending_send[slot].lp = info->lparam; myos_pending_send[slot].tid = tid;
        ok = wait_message_reply( info->flags, info->timeout );
        if (myos_pending_send[slot].tid == tid) myos_pending_send[slot].tid = 0;
        if (!ok)
        {   /* Nobody waits for the answer any more: a late one is not taken for the answer to another message, and a message that has not been
             * taken yet is not delivered (sendmsg.c). */
            DWORD error = RtlGetLastWin32Error();
            SERVER_START_REQ( get_message_reply )
            {
                req->cancel = 1;
                wine_server_call( req );
            }
            SERVER_END_REQ;
            RtlSetLastWin32Error( error );
            return 0;
        }
    }
    return retrieve_reply( info, reply_size, res_ptr );
}

static LRESULT send_inter_thread_callback( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                           LRESULT *result, void *arg )
{
    struct send_message_info *info = arg;
    info->hwnd   = hwnd;
    info->msg    = msg;
    info->wparam = wp;
    info->lparam = lp;
    return send_inter_thread_message( info, result );
}

/***********************************************************************
 *           send_internal_message_timeout
 *
 * Same as SendMessageTimeoutW but sends the message to a specific thread
 * without requiring a window handle. Only works for internal Wine messages.
 */
LRESULT send_internal_message_timeout( DWORD dest_pid, DWORD dest_tid,
                                       UINT msg, WPARAM wparam, LPARAM lparam,
                                       UINT flags, UINT timeout, PDWORD_PTR res_ptr )
{
    LRESULT ret, result = 0;

    assert( msg & 0x80000000 );  /* must be an internal Wine message */

    if (is_exiting_thread( dest_tid )) return 0;

    if (dest_tid == GetCurrentThreadId())
    {
        result = handle_internal_message( 0, msg, wparam, lparam );
        ret = 1;
    }
    else
    {
        struct send_message_info info;

        info.type     = dest_pid == GetCurrentProcessId() ? MSG_UNICODE : MSG_OTHER_PROCESS;
        info.dest_tid = dest_tid;
        info.hwnd     = 0;
        info.msg      = msg;
        info.wparam   = wparam;
        info.lparam   = lparam;
        info.flags    = flags;
        info.timeout  = timeout;
        info.params   = NULL;

        ret = send_inter_thread_message( &info, &result );
    }
    if (ret && res_ptr) *res_ptr = result;
    return ret;
}

/***********************************************************************
 *		send_hardware_message
 */
NTSTATUS send_hardware_message( HWND hwnd, UINT flags, const INPUT *input, LPARAM lparam )
{
    struct send_message_info info;
    int prev_x, prev_y, new_x, new_y;
    NTSTATUS ret;
    BOOL wait;

    info.type     = MSG_HARDWARE;
    info.dest_tid = 0;
    info.hwnd     = hwnd;
    info.flags    = 0;
    info.timeout  = 0;
    info.params   = NULL;

    if (input->type == INPUT_MOUSE && (input->mi.dwFlags & (MOUSEEVENTF_LEFTDOWN | MOUSEEVENTF_RIGHTDOWN)))
        clip_fullscreen_window( hwnd, FALSE );

    SERVER_START_REQ( send_hardware_message )
    {
        req->win        = wine_server_user_handle( hwnd );
        req->flags      = flags;
        req->input.type = input->type;
        switch (input->type)
        {
        case INPUT_MOUSE:
            req->input.mouse.x     = input->mi.dx;
            req->input.mouse.y     = input->mi.dy;
            req->input.mouse.data  = input->mi.mouseData;
            req->input.mouse.flags = input->mi.dwFlags;
            req->input.mouse.time  = input->mi.time;
            req->input.mouse.info  = input->mi.dwExtraInfo;
            break;
        case INPUT_KEYBOARD:
            if (input->ki.dwFlags & KEYEVENTF_SCANCODE)
            {
                UINT scan = input->ki.wScan;
                /* TODO: Use the keyboard layout of the target hwnd, once
                 * NtUserGetKeyboardLayout supports non-current threads. */
                HKL layout = NtUserGetKeyboardLayout( 0 );
                if (flags & SEND_HWMSG_INJECTED)
                {
                    scan = scan & 0xff;
                    if (input->ki.dwFlags & KEYEVENTF_EXTENDEDKEY) scan |= 0xe000;
                }
                req->input.kbd.vkey = map_scan_to_kbd_vkey( scan, layout );
                req->input.kbd.scan = input->ki.wScan & 0xff;
            }
            else
            {
                req->input.kbd.vkey = input->ki.wVk;
                req->input.kbd.scan = input->ki.wScan;
            }
            req->input.kbd.flags = input->ki.dwFlags & ~KEYEVENTF_SCANCODE;
            req->input.kbd.time  = input->ki.time;
            req->input.kbd.info  = input->ki.dwExtraInfo;
            break;
        case INPUT_HARDWARE:
            req->input.hw.msg    = input->hi.uMsg;
            req->input.hw.wparam = MAKELONG( input->hi.wParamL, input->hi.wParamH );
            switch (input->hi.uMsg)
            {
            case WM_INPUT:
            case WM_INPUT_DEVICE_CHANGE:
            {
                struct hid_packet *hid = (struct hid_packet *)lparam;
                req->input.hw.hid = hid->head;
                wine_server_add_data( req, hid->data, hid->head.count * hid->head.length );
                break;
            }
            default:
                req->input.hw.lparam = lparam;
                break;
            }
            break;
        }
        ret = wine_server_call( req );
        wait = reply->wait;
        prev_x = reply->prev_x;
        prev_y = reply->prev_y;
        new_x  = reply->new_x;
        new_y  = reply->new_y;
    }
    SERVER_END_REQ;

    if (!ret && (flags & SEND_HWMSG_INJECTED) && (prev_x != new_x || prev_y != new_y))
    {
        extern void myos_driver_pointer_injected( int x, int y );       /* MyOS: moves the pointer of the screen; the message is out already */
        myos_driver_pointer_injected( new_x, new_y );
    }

    if (wait)
    {
        LRESULT ignored;
        wait_message_reply( 0, 0 );
        retrieve_reply( &info, 0, &ignored );
    }
    return ret;
}

/***********************************************************************
 *		NtUserPostQuitMessage  (win32u.@)
 */
BOOL WINAPI NtUserPostQuitMessage( INT exit_code )
{
    DbgPrint("[POSTQUIT] exit_code=%d\n", exit_code);
    myos_quit_trace( "PostQuitMessage, exit code", (UINT_PTR)exit_code, 0, __builtin_return_address( 0 ) );
    SERVER_START_REQ( post_quit_message )
    {
        req->exit_code = exit_code;
        wine_server_call( req );
    }
    SERVER_END_REQ;
    return TRUE;
}

static BOOL myos_copy_dispatch_message( MSG *dst, const MSG *src, void *caller )
{
    MEMORY_BASIC_INFORMATION info;
    SIZE_T ret_size = 0;
    ULONG_PTR start = (ULONG_PTR)src;
    ULONG_PTR end = start + sizeof(*src);
    ULONG_PTR region_start, region_end;
    NTSTATUS status;
    static unsigned int bad_msg_log_count;

    if (!src) goto invalid_no_status;
    if (end < start) goto invalid_no_status;

    status = NtQueryVirtualMemory( GetCurrentProcess(), src, MemoryBasicInformation,
                                   &info, sizeof(info), &ret_size );
    if (status) goto invalid;

    region_start = (ULONG_PTR)info.BaseAddress;
    region_end = region_start + info.RegionSize;
    if (info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
        start < region_start || region_end < region_start || end > region_end)
        goto invalid;

    *dst = *src;
    return TRUE;

invalid_no_status:
    status = STATUS_ACCESS_VIOLATION;
    memset( &info, 0, sizeof(info) );
invalid:
    if (bad_msg_log_count++ < 32)
        DbgPrint("[DISPATCH-BADMSG] caller=%p msg=%p status=0x%x base=%p size=0x%Ix state=0x%lx protect=0x%lx\n",
                 caller, src, (unsigned int)status, info.BaseAddress,
                 (SIZE_T)info.RegionSize, info.State, info.Protect);
    RtlSetLastWin32Error( ERROR_NOACCESS );
    return FALSE;
}

/**********************************************************************
 *           NtUserDispatchMessage  (win32u.@)
 */
LRESULT WINAPI NtUserDispatchMessage( const MSG *msg )
{
    struct win_proc_params params;
    MSG safe_msg;
    LRESULT retval = 0;
    void *caller = __builtin_return_address( 0 );

    if (!myos_copy_dispatch_message( &safe_msg, msg, caller )) return 0;
    msg = &safe_msg;

    /* Process timer messages */
    if (msg->lParam && msg->message == WM_TIMER)
    {
        params.func = (WNDPROC)msg->lParam;
        if (!init_win_proc_params( &params, msg->hwnd, msg->message,
                                   msg->wParam, NtGetTickCount(), FALSE ))
            return 0;
        return dispatch_win_proc_params( &params, sizeof(params), NULL, NULL );
    }
    if (msg->message == WM_SYSTIMER)
    {
        switch (msg->wParam)
        {
            case SYSTEM_TIMER_CARET:
                toggle_caret( msg->hwnd );
                return 0;

            case SYSTEM_TIMER_TRACK_MOUSE:
                update_mouse_tracking_info( msg->hwnd );
                return 0;
        }
    }

    if (!msg->hwnd) return 0;

    spy_enter_message( SPY_DISPATCHMESSAGE, msg->hwnd, msg->message, msg->wParam, msg->lParam );

    if (msg->message == WM_KEYDOWN || msg->message == WM_KEYUP ||
        msg->message == WM_SYSKEYDOWN || msg->message == WM_SYSKEYUP ||
        msg->message == WM_CHAR || msg->message == WM_SYSCHAR)
    {
        DbgPrint("[KEY-DISPATCH] enter caller=%p hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx\n",
                 caller, msg->hwnd, msg->message, (long)msg->wParam, msg->lParam);
    }

    if (init_window_call_params( &params, msg->hwnd, msg->message, msg->wParam, msg->lParam,
                                 FALSE, WMCHAR_MAP_DISPATCHMESSAGE ))
        retval = dispatch_win_proc_params( &params, sizeof(params), NULL, NULL );
    else if (!is_window( msg->hwnd )) RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
    else RtlSetLastWin32Error( ERROR_MESSAGE_SYNC_ONLY );

    spy_exit_message( SPY_RESULT_OK, msg->hwnd, msg->message, retval, msg->wParam, msg->lParam );

    if (msg->message == WM_KEYDOWN || msg->message == WM_KEYUP ||
        msg->message == WM_SYSKEYDOWN || msg->message == WM_SYSKEYUP ||
        msg->message == WM_CHAR || msg->message == WM_SYSCHAR)
    {
        DbgPrint("[KEY-DISPATCH] leave caller=%p hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx ret=%Id\n",
                 caller, msg->hwnd, msg->message, (long)msg->wParam, msg->lParam, retval);
    }

    if (msg->message == WM_PAINT)
    {
        /* send a WM_NCPAINT and WM_ERASEBKGND if the non-client area is still invalid */
        HRGN hrgn = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        NtUserGetUpdateRgn( msg->hwnd, hrgn, TRUE );
        NtGdiDeleteObjectApp( hrgn );
    }
    return retval;
}

static BOOL is_message_broadcastable( UINT msg )
{
    return msg < WM_USER || msg >= 0xc000;
}

/***********************************************************************
 *           broadcast_message
 */
static LRESULT send_client_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                    UINT flags, UINT timeout, DWORD_PTR *res_ptr, BOOL ansi );
static BOOL broadcast_message( struct send_message_info *info, DWORD_PTR *res_ptr )
{
    extern HWND *list_everybodys_windows(void);
    HWND *list;

    /* MyOS: the windows of all programs.  Another program must not hold this one up: it has half a second for its answer, a thread that
     * let one go by is not asked again, and once somebody did, the rest of them is left out after three seconds (the answers are thrown
     * away anyway).  While all answer, all are told, however many windows there are.
     * A posted message goes to windows without an owner only, as on Windows. */
    if (is_message_broadcastable( info->msg ) &&
        (list = list_everybodys_windows()))
    {
        DWORD start = NtGetTickCount(), late[16], late_count = 0;
        int i;

        for (i = 0; list[i]; i++)
        {
            UINT flags = info->flags, timeout = info->timeout;
            DWORD tid, pid = 0;
            BOOL waits = info->type == MSG_UNICODE || info->type == MSG_OTHER_PROCESS || info->type == MSG_ASCII;
            BOOL foreign;

            if (!is_window(list[i])) continue;
            if ((get_window_long( list[i], GWL_STYLE ) & (WS_POPUP|WS_CHILD)) == WS_CHILD)
                continue;
            if (info->type == MSG_POSTED && get_window_relative( list[i], GW_OWNER )) continue;
            if (!(tid = get_window_thread( list[i], &pid ))) continue;
            foreign = pid && pid != GetCurrentProcessId();
            if (foreign && waits)
            {
                DWORD k;

                for (k = 0; k < late_count && late[k] != tid; k++) ;
                if (k < late_count || NtGetTickCount() - start > (late_count ? 3000 : 20000)) continue;
                flags |= SMTO_ABORTIFHUNG;
                if (!timeout || timeout > 500) timeout = 500;
                RtlSetLastWin32Error( 0 );
            }

            switch(info->type)
            {
            case MSG_UNICODE:
            case MSG_ASCII:             /* (send_message_timeout takes a text for Unicode: windows of the caller's own thread got it garbled) */
                send_client_message( list[i], info->msg, info->wparam, info->lparam,
                                     flags, timeout, NULL, info->type == MSG_ASCII );
                break;
            case MSG_OTHER_PROCESS:
                send_message_timeout( list[i], info->msg, info->wparam, info->lparam,
                                      flags, timeout, FALSE );
                break;
            case MSG_NOTIFY:
                NtUserMessageCall( list[i], info->msg, info->wparam, info->lparam,
                                   0, NtUserSendNotifyMessage, FALSE );
                break;
            case MSG_CALLBACK:
                {
                    struct send_message_callback_params params =
                        { .callback = info->callback, .data = info->data };
                    NtUserMessageCall( list[i], info->msg, info->wparam, info->lparam,
                                       &params, NtUserSendMessageCallback, FALSE );
                    break;
                }
            case MSG_POSTED:
                NtUserPostMessage( list[i], info->msg, info->wparam, info->lparam );
                break;
            default:
                ERR( "bad type %d\n", info->type );
                break;
            }
            if (foreign && waits && late_count < ARRAY_SIZE( late ) && RtlGetLastWin32Error() == ERROR_TIMEOUT)
                late[late_count++] = tid;
        }

        free( list );
    }

    if (res_ptr) *res_ptr = 1;
    return TRUE;
}

static inline void *get_buffer( void *static_buffer, size_t size, size_t need )
{
    if (size >= need) return static_buffer;
    return malloc( need );
}

static inline void free_buffer( void *static_buffer, void *buffer )
{
    if (buffer != static_buffer) free( buffer );
}

static LRESULT get_server_window_text_message( HWND hwnd, WPARAM wparam,
                                               LPARAM lparam, BOOL ansi,
                                               BOOL length_only )
{
    WCHAR static_buffer[256], *text = static_buffer;
    UINT count, len;
    LRESULT ret;

    len = get_server_window_text( hwnd, NULL, 0 ) / sizeof(WCHAR);
    if (length_only)
    {
        if (!ansi) return len;
        if (!len) return 0;
        if (!(text = get_buffer( static_buffer, sizeof(static_buffer),
                                 (len + 1) * sizeof(WCHAR) )))
            return 0;
        get_server_window_text( hwnd, text, len + 1 );
        ret = win32u_wctomb_size( &ansi_cp, text, lstrlenW( text ) );
        free_buffer( static_buffer, text );
        return ret;
    }

    if (!wparam) return 0;
    if (!lparam) return 0;

    count = min( (UINT)wparam, len + 1 );
    if (!count) count = 1;
    if (!(text = get_buffer( static_buffer, sizeof(static_buffer),
                             count * sizeof(WCHAR) )))
        return 0;

    get_server_window_text( hwnd, text, count );
    len = lstrlenW( text );
    if (ansi)
    {
        char *dest = (char *)lparam;
        ret = len ? win32u_wctomb( &ansi_cp, dest, wparam - 1, text, len ) : 0;
        dest[ret] = 0;
    }
    else
    {
        lstrcpynW( (WCHAR *)lparam, text, wparam );
        ret = lstrlenW( (WCHAR *)lparam );
    }

    free_buffer( static_buffer, text );
    return ret;
}

typedef LRESULT (*winproc_callback_t)( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                       LRESULT *result, void *arg );

/**********************************************************************
 *           test_lb_for_string
 *
 * Return TRUE if the lparam is a string
 */
static inline BOOL test_lb_for_string( HWND hwnd, UINT msg )
{
    DWORD style = get_window_long( hwnd, GWL_STYLE );
    if (msg <= CB_MSGMAX)
        return (!(style & (CBS_OWNERDRAWFIXED | CBS_OWNERDRAWVARIABLE)) || (style & CBS_HASSTRINGS));
    else
        return (!(style & (LBS_OWNERDRAWFIXED | LBS_OWNERDRAWVARIABLE)) || (style & LBS_HASSTRINGS));

}

static CPTABLEINFO *get_input_codepage( void )
{
    const NLS_LOCALE_DATA *locale;
    HKL hkl = NtUserGetKeyboardLayout( 0 );
    CPTABLEINFO *ret = NULL;

    locale = get_locale_data( LOWORD(hkl) );
    if (locale && locale->idefaultansicodepage != CP_UTF8)
        ret = get_cptable( locale->idefaultansicodepage );
    return ret ? ret : &ansi_cp;
}

/***********************************************************************
 *           map_wparam_AtoW
 *
 * Convert the wparam of an ASCII message to Unicode.
 */
static BOOL map_wparam_AtoW( UINT message, WPARAM *wparam, enum wm_char_mapping mapping )
{
    char ch[2];
    WCHAR wch[2];

    wch[0] = wch[1] = 0;
    switch(message)
    {
    case WM_CHARTOITEM:
    case EM_SETPASSWORDCHAR:
    case WM_DEADCHAR:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
    case WM_MENUCHAR:
        ch[0] = LOBYTE(*wparam);
        ch[1] = HIBYTE(*wparam);
        win32u_mbtowc( get_input_codepage(), wch, 2, ch, 2 );
        *wparam = MAKEWPARAM(wch[0], wch[1]);
        break;

    case WM_IME_CHAR:
        ch[0] = HIBYTE(*wparam);
        ch[1] = LOBYTE(*wparam);
        if (ch[0]) win32u_mbtowc( get_input_codepage(), wch, 2, ch, 2 );
        else win32u_mbtowc( get_input_codepage(), wch, 1, ch + 1, 1 );
        *wparam = MAKEWPARAM(wch[0], HIWORD(*wparam));
        break;
    }
    return TRUE;
}

/**********************************************************************
 *           call_messageAtoW
 *
 * Call a window procedure, translating args from Ansi to Unicode.
 */
static LRESULT call_messageAtoW( winproc_callback_t callback, HWND hwnd, UINT msg, WPARAM wparam,
                                 LPARAM lparam, LRESULT *result, void *arg, enum wm_char_mapping mapping )
{
    LRESULT ret = 0;

    TRACE( "(hwnd=%p,msg=%s,wp=%#lx,lp=%#lx)\n", hwnd, debugstr_msg_name( msg, hwnd ), (long)wparam, lparam );

    switch(msg)
    {
    case WM_MDICREATE:
        {
            WCHAR *ptr, buffer[512];
            DWORD title_lenA = 0, title_lenW = 0, class_lenA = 0, class_lenW = 0;
            MDICREATESTRUCTA *csA = (MDICREATESTRUCTA *)lparam;
            MDICREATESTRUCTW csW;

            memcpy( &csW, csA, sizeof(csW) );

            if (!IS_INTRESOURCE(csA->szTitle))
            {
                title_lenA = strlen(csA->szTitle) + 1;
                title_lenW = win32u_mbtowc_size( &ansi_cp, csA->szTitle, title_lenA );
            }
            if (!IS_INTRESOURCE(csA->szClass))
            {
                class_lenA = strlen(csA->szClass) + 1;
                class_lenW = win32u_mbtowc_size( &ansi_cp, csA->szClass, class_lenA );
            }

            if (!(ptr = get_buffer( buffer, sizeof(buffer), (title_lenW + class_lenW) * sizeof(WCHAR) )))
                break;

            if (title_lenW)
            {
                csW.szTitle = ptr;
                win32u_mbtowc( &ansi_cp, ptr, title_lenW, csA->szTitle, title_lenA );
            }
            if (class_lenW)
            {
                csW.szClass = ptr + title_lenW;
                win32u_mbtowc( &ansi_cp, ptr + title_lenW, class_lenW, csA->szClass, class_lenA );
            }
            ret = callback( hwnd, msg, wparam, (LPARAM)&csW, result, arg );
            free_buffer( buffer, ptr );
        }
        break;

    case WM_GETTEXT:
    case WM_ASKCBFORMATNAME:
        {
            WCHAR *ptr, buffer[512];
            LPSTR str = (LPSTR)lparam;
            DWORD len = wparam * sizeof(WCHAR);

            if (!(ptr = get_buffer( buffer, sizeof(buffer), len ))) break;
            ret = callback( hwnd, msg, wparam, (LPARAM)ptr, result, arg );
            if (wparam)
            {
                len = 0;
                len = *result ? win32u_wctomb( &ansi_cp, str, wparam - 1, ptr, *result ) : 0;
                str[len] = 0;
                *result = len;
            }
            free_buffer( buffer, ptr );
        }
        break;

    case LB_ADDSTRING:
    case LB_INSERTSTRING:
    case LB_FINDSTRING:
    case LB_FINDSTRINGEXACT:
    case LB_SELECTSTRING:
    case CB_ADDSTRING:
    case CB_INSERTSTRING:
    case CB_FINDSTRING:
    case CB_FINDSTRINGEXACT:
    case CB_SELECTSTRING:
        if (!lparam || !test_lb_for_string( hwnd, msg ))
        {
            ret = callback( hwnd, msg, wparam, lparam, result, arg );
            break;
        }
        /* fall through */
    case WM_SETTEXT:
    case WM_WININICHANGE:
    case WM_DEVMODECHANGE:
    case CB_DIR:
    case LB_DIR:
    case LB_ADDFILE:
    case EM_REPLACESEL:
        if (!lparam)
        {
            ret = callback( hwnd, msg, wparam, lparam, result, arg );
        }
        else
        {
            WCHAR *ptr, buffer[512];
            LPCSTR strA = (LPCSTR)lparam;
            DWORD lenW, lenA = strlen(strA) + 1;

            lenW = win32u_mbtowc_size( &ansi_cp, strA, lenA );
            if ((ptr = get_buffer( buffer, sizeof(buffer), lenW * sizeof(WCHAR) )))
            {
                win32u_mbtowc( &ansi_cp, ptr, lenW, strA, lenA );
                ret = callback( hwnd, msg, wparam, (LPARAM)ptr, result, arg );
                free_buffer( buffer, ptr );
            }
        }
        break;

    case EM_GETLINE:
        {
            WCHAR *ptr, buffer[512];
            WORD len = *(WORD *)lparam;

            if (!(ptr = get_buffer( buffer, sizeof(buffer), len * sizeof(WCHAR) ))) break;
            *((WORD *)ptr) = len;   /* store the length */
            ret = callback( hwnd, msg, wparam, (LPARAM)ptr, result, arg );
            if (*result)
            {
                DWORD reslen;
                reslen = win32u_wctomb( &ansi_cp, (char *)lparam, len, ptr, *result );
                if (reslen < len) ((LPSTR)lparam)[reslen] = 0;
                *result = reslen;
            }
            free_buffer( buffer, ptr );
        }
        break;

    case WM_GETDLGCODE:
        if (lparam)
        {
            MSG newmsg = *(MSG *)lparam;
            if (map_wparam_AtoW( newmsg.message, &newmsg.wParam, WMCHAR_MAP_NOMAPPING ))
                ret = callback( hwnd, msg, wparam, (LPARAM)&newmsg, result, arg );
        }
        else ret = callback( hwnd, msg, wparam, lparam, result, arg );
        break;

    case WM_CHARTOITEM:
    case WM_MENUCHAR:
    case WM_DEADCHAR:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
    case EM_SETPASSWORDCHAR:
    case WM_IME_CHAR:
        if (map_wparam_AtoW( msg, &wparam, mapping ))
            ret = callback( hwnd, msg, wparam, lparam, result, arg );
        break;

    case WM_GETTEXTLENGTH:
    case CB_GETLBTEXTLEN:
    case LB_GETTEXTLEN:
        ret = callback( hwnd, msg, wparam, lparam, result, arg );
        if (*result >= 0)
        {
            WCHAR *ptr, buffer[512];
            LRESULT res;
            DWORD len = *result + 1;
            /* Determine respective GETTEXT message */
            UINT msg_get_text = msg == WM_GETTEXTLENGTH ? WM_GETTEXT :
                (msg == CB_GETLBTEXTLEN ? CB_GETLBTEXT : LB_GETTEXT);
            /* wparam differs between the messages */
            WPARAM wp = msg == WM_GETTEXTLENGTH ? len : wparam;

            if (!(ptr = get_buffer( buffer, sizeof(buffer), len * sizeof(WCHAR) ))) break;

            res = send_message( hwnd, msg_get_text, wp, (LPARAM)ptr );
            *result = win32u_wctomb_size( &ansi_cp, ptr, res );
            free_buffer( buffer, ptr );
        }
        break;

    default:
        ret = callback( hwnd, msg, wparam, lparam, result, arg );
        break;
    }
    return ret;
}

/***********************************************************************
 *           process_message
 *
 * Backend implementation of the various SendMessage functions.
 */
BOOL send_notify_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, BOOL ansi );
static BOOL process_message( struct send_message_info *info, DWORD_PTR *res_ptr, BOOL ansi )
{
    struct ntuser_thread_info *thread_info = NtUserGetThreadInfo();
    INPUT_MESSAGE_SOURCE prev_source = thread_info->msg_source;
    DWORD dest_pid;
    BOOL ret;
    LRESULT result = 0;

    if (is_broadcast( info->hwnd )) return broadcast_message( info, res_ptr );

    if (info->msg == 0x0401 /* SB_SETTEXTA */ ||
        info->msg == 0x0404 /* SB_SETPARTS */ ||
        info->msg == 0x1006 /* LVM_SETITEMA */ ||
        info->msg == 0x1007 /* LVM_INSERTITEMA */ ||
        info->msg == 0x101b /* LVM_INSERTCOLUMNA */)
    {
        DbgPrint("[MSG-SEND] msg=0x%x hwnd=%p type=%u ansi=%d wp=0x%llx lp=%p params=%p\n",
                 info->msg, info->hwnd, info->type, ansi,
                 (unsigned long long)info->wparam, (void *)info->lparam, info->params);
        if (info->msg == 0x0401 && info->lparam)
        {
            DbgPrint("[MSG-SB] part=%llu text='%s'\n",
                     (unsigned long long)info->wparam, (const char *)info->lparam);
        }
    }

    if (!(info->dest_tid = get_window_thread( info->hwnd, &dest_pid ))) return FALSE;
    if (is_exiting_thread( info->dest_tid )) return FALSE;

    /* MyOS: on Windows the desktop window belongs to a system process that always takes
     * messages.  Here it belongs to the program's own first GUI thread, so a message another
     * thread sends to it would wait for that thread - and the program's main thread may be
     * waiting for the sender (Word joins its splash-screen thread, which registers a taskbar
     * tab: ITaskbarList::AddTab sends WM_USER+2 to GetDesktopWindow(); both waited for ever).
     * Such a message gets the desktop's default answer at once; Wine's internal messages
     * (0x80000000 and up) keep their way. */
    if (info->dest_tid != GetCurrentThreadId() && info->msg < 0x80000000 &&
        info->type != MSG_NOTIFY && info->type != MSG_CALLBACK && info->type != MSG_WINEVENT &&
        is_desktop_window( info->hwnd ))
    {
        if (res_ptr) *res_ptr = 0;
        return TRUE;
    }

    if (info->msg == WM_SETTEXT)
    {
        WCHAR *textW = NULL;
        const WCHAR *text = NULL;
        unsigned int text_len = 0;
        BOOL direct_server_text = FALSE;
        WND *win;
        int status;

        if (!(win = get_win_ptr( info->hwnd )))
            direct_server_text = TRUE;
        else if (win == WND_OTHER_PROCESS)
            direct_server_text = dest_pid != GetCurrentProcessId() &&
                !(get_window_long( info->hwnd, GWL_STYLE ) & WS_CHILD);
        else if (win != WND_DESKTOP)
            release_win_ptr( win );

        if (!direct_server_text)
            goto no_direct_server_text;

        if (info->lparam && IS_INTRESOURCE((const void *)info->lparam)) return FALSE;
        if (info->lparam)
        {
            if (ansi)
            {
                if (!(textW = towstr( (const char *)info->lparam )))
                {
                    RtlSetLastWin32Error( ERROR_NOT_ENOUGH_MEMORY );
                    return FALSE;
                }
                text = textW;
            }
            else text = (const WCHAR *)info->lparam;
            text_len = lstrlenW( text ) * sizeof(WCHAR);
        }

        status = myos_win32u_set_window_text_fast( wine_server_user_handle( info->hwnd ),
                                                   text, text_len );
        free( textW );
        if (status)
        {
            RtlSetLastWin32Error( window_error(status) );
            return FALSE;
        }
        /* its owner keeps the title too and draws it (its window procedure does not hear of this one, as on Windows) */
        if (dest_pid != GetCurrentProcessId()) send_notify_message( info->hwnd, WM_WINE_MYOS_TITLE_CHANGED, 0, 0, FALSE );
        if (res_ptr) *res_ptr = TRUE;
        return TRUE;
    }
    if (info->msg == WM_GETTEXT || info->msg == WM_GETTEXTLENGTH)
    {
        WND *win;

        if (!(win = get_win_ptr( info->hwnd )))
        {
            if (res_ptr)
                *res_ptr = get_server_window_text_message( info->hwnd, info->wparam,
                                                           info->lparam, ansi,
                                                           info->msg == WM_GETTEXTLENGTH );
            return TRUE;
        }
        if (win != WND_DESKTOP && win != WND_OTHER_PROCESS) release_win_ptr( win );
    }
no_direct_server_text:

    if (info->msg == WM_NOTIFY)
        MYOS_HOTPATH_DBG("[MSG-DISPATCH] cur_tid=%lu dest_tid=%lu cur_pid=%lu dest_pid=%lu hwnd=%p msg=0x%x type=%u same=%d ansi=%d wp=0x%llx lp=%p params=%p recur=%u\n",
                         GetCurrentThreadId(), info->dest_tid, GetCurrentProcessId(), dest_pid,
                         info->hwnd, info->msg, info->type,
                         info->dest_tid == GetCurrentThreadId(), ansi,
                         (unsigned long long)info->wparam, (void *)info->lparam, info->params,
                         thread_info->recursion_count);

    if (info->params && info->dest_tid == GetCurrentThreadId() &&
        !is_hooked( WH_CALLWNDPROC ) && !is_hooked( WH_CALLWNDPROCRET ) &&
        thread_info->recursion_count <= MAX_WINPROC_RECURSION)
    {
        /* if we're called from client side and need just a simple winproc call,
         * just fill dispatch params and let user32 do the rest */
        return init_window_call_params( info->params, info->hwnd, info->msg, info->wparam, info->lparam,
                                        ansi, info->wm_char );
    }

    thread_info->msg_source = msg_source_unavailable;
    spy_enter_message( SPY_SENDMESSAGE, info->hwnd, info->msg, info->wparam, info->lparam );

    if (info->dest_tid != GetCurrentThreadId() ||
        /* When the callback pointer is NULL and the data is 1, don't wait for the result */
        (info->type == MSG_CALLBACK && !info->callback && info->data == 1))
    {
        if (dest_pid != GetCurrentProcessId() && (info->type == MSG_ASCII || info->type == MSG_UNICODE))
            info->type = MSG_OTHER_PROCESS;

        /* MSG_ASCII can be sent unconverted except for WM_CHAR; everything else needs to be Unicode */
        if (ansi && (info->type != MSG_ASCII || info->msg == WM_CHAR))
            ret = call_messageAtoW( send_inter_thread_callback, info->hwnd, info->msg,
                                    info->wparam, info->lparam, &result, info, info->wm_char );
        else
            ret = send_inter_thread_message( info, &result );
    }
    else
    {
        result = call_window_proc( info->hwnd, info->msg, info->wparam, info->lparam,
                                   info->type, TRUE, info->wm_char, ansi );
        if (info->type == MSG_CALLBACK)
            call_sendmsg_callback( info->callback, info->hwnd, info->msg, info->data, result );
        ret = TRUE;
    }

    spy_exit_message( SPY_RESULT_OK, info->hwnd, info->msg, result, info->wparam, info->lparam );
    thread_info->msg_source = prev_source;
    if (ret && res_ptr) *res_ptr = result;
    return ret;
}

/***********************************************************************
 *           NtUserSetTimer (win32u.@)
 */
UINT_PTR WINAPI NtUserSetTimer( HWND hwnd, UINT_PTR id, UINT timeout, TIMERPROC proc, ULONG tolerance )
{
    UINT_PTR ret;
    WNDPROC winproc = 0;

    if (proc) winproc = alloc_winproc( (WNDPROC)proc, TRUE );

    timeout = min( max( USER_TIMER_MINIMUM, timeout ), USER_TIMER_MAXIMUM );

    SERVER_START_REQ( set_win_timer )
    {
        req->win    = wine_server_user_handle( hwnd );
        req->msg    = WM_TIMER;
        req->id     = id;
        req->rate   = timeout;
        req->lparam = (ULONG_PTR)winproc;
        if (!wine_server_call_err( req ))
        {
            ret = reply->id;
            if (!ret) ret = TRUE;
        }
        else ret = 0;
    }
    SERVER_END_REQ;

    TRACE( "Added %p %lx %p timeout %d\n", hwnd, (long)id, winproc, timeout );
    return ret;
}

/***********************************************************************
 *           NtUserSetSystemTimer (win32u.@)
 */
UINT_PTR WINAPI NtUserSetSystemTimer( HWND hwnd, UINT_PTR id, UINT timeout )
{
    UINT_PTR ret;

    TRACE( "window %p, id %#lx, timeout %u\n", hwnd, (long)id, timeout );

    timeout = min( max( USER_TIMER_MINIMUM, timeout ), USER_TIMER_MAXIMUM );

    SERVER_START_REQ( set_win_timer )
    {
        req->win    = wine_server_user_handle( hwnd );
        req->msg    = WM_SYSTIMER;
        req->id     = id;
        req->rate   = timeout;
        req->lparam = 0;
        if (!wine_server_call_err( req ))
        {
            ret = reply->id;
            if (!ret) ret = TRUE;
        }
        else ret = 0;
    }
    SERVER_END_REQ;

    return ret;
}

/***********************************************************************
 *           NtUserKillTimer (win32u.@)
 */
BOOL WINAPI NtUserKillTimer( HWND hwnd, UINT_PTR id )
{
    BOOL ret;

    SERVER_START_REQ( kill_win_timer )
    {
        NTSTATUS status;

        req->win = wine_server_user_handle( hwnd );
        req->msg = WM_TIMER;
        req->id  = id;
        status = wine_server_call( req );
        ret = !status;
        if (status && status != STATUS_INVALID_PARAMETER) RtlSetLastWin32Error( window_error( status ));    /* "no such timer" is none */
    }
    SERVER_END_REQ;
    return ret;
}

/***********************************************************************
 *           NtUserKillSystemTimer (win32u.@)
 */
BOOL WINAPI NtUserKillSystemTimer( HWND hwnd, UINT_PTR id )
{
    BOOL ret;

    SERVER_START_REQ( kill_win_timer )
    {
        req->win = wine_server_user_handle( hwnd );
        req->msg = WM_SYSTIMER;
        req->id  = id;
        ret = !wine_server_call_err( req );
    }
    SERVER_END_REQ;
    return ret;
}

static LRESULT send_window_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                    struct win_proc_params *client_params, BOOL ansi )
{
    struct send_message_info info;
    DWORD_PTR res = 0;

    info.type    = ansi ? MSG_ASCII : MSG_UNICODE;
    info.hwnd    = hwnd;
    info.msg     = msg;
    info.wparam  = wparam;
    info.lparam  = lparam;
    info.flags   = SMTO_NORMAL;
    info.timeout = 0;
    info.wm_char = WMCHAR_MAP_SENDMESSAGE;
    info.params  = client_params;

    process_message( &info, &res, ansi );
    return res;
}

/* see SendMessageTimeoutW */
static LRESULT send_client_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                    UINT flags, UINT timeout, DWORD_PTR *res_ptr, BOOL ansi )
{
    struct send_message_info info;

    info.type    = ansi ? MSG_ASCII : MSG_UNICODE;
    info.hwnd    = hwnd;
    info.msg     = msg;
    info.wparam  = wparam;
    info.lparam  = lparam;
    info.flags   = flags;
    info.timeout = timeout;
    info.wm_char = WMCHAR_MAP_SENDMESSAGETIMEOUT;
    info.params  = NULL;

    return process_message( &info, res_ptr, ansi );
}

LRESULT send_message_timeout( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                              UINT flags, UINT timeout, BOOL ansi )
{
    struct send_message_info info;
    DWORD_PTR res = 0;

    if (!is_pointer_message( msg, wparam ))
    {
        send_client_message( hwnd, msg, wparam, lparam, flags, timeout, &res, ansi );
        return res;
    }

    info.type    = MSG_OTHER_PROCESS;
    info.hwnd    = hwnd;
    info.msg     = msg;
    info.wparam  = wparam;
    info.lparam  = lparam;
    info.flags   = flags;
    info.timeout = timeout;
    info.wm_char = WMCHAR_MAP_SENDMESSAGETIMEOUT;
    info.params  = NULL;

    {
        BOOL pm_ret = process_message( &info, &res, ansi );
        if (msg == 0x81 /* WM_NCCREATE */ || msg == 0x01 /* WM_CREATE */)
            MYOS_HOTPATH_DBG("[SMT] msg=0x%x pm_ret=%d res=%Id\n", msg, pm_ret, (long long)res);
        return res;
    }
}

/* see SendMessageW */
LRESULT send_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    return send_message_timeout( hwnd, msg, wparam, lparam, SMTO_NORMAL, 0, FALSE );
}

/* see SendNotifyMessageW */
BOOL send_notify_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, BOOL ansi )
{
    struct send_message_info info;

    if (is_pointer_message( msg, wparam ))
    {
        RtlSetLastWin32Error( ERROR_MESSAGE_SYNC_ONLY );
        return FALSE;
    }

    info.type    = MSG_NOTIFY;
    info.hwnd    = hwnd;
    info.msg     = msg;
    info.wparam  = wparam;
    info.lparam  = lparam;
    info.flags   = 0;
    info.wm_char = WMCHAR_MAP_SENDMESSAGETIMEOUT;
    info.params  = NULL;

    return process_message( &info, NULL, ansi );
}

/* see SendMessageCallbackW */
static BOOL send_message_callback( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                   const struct send_message_callback_params *params, BOOL ansi )
{
    struct send_message_info info;

    if (is_pointer_message( msg, wparam ))
    {
        RtlSetLastWin32Error( ERROR_MESSAGE_SYNC_ONLY );
        return FALSE;
    }

    info.type     = MSG_CALLBACK;
    info.hwnd     = hwnd;
    info.msg      = msg;
    info.wparam   = wparam;
    info.lparam   = lparam;
    info.callback = params->callback;
    info.data     = params->data;
    info.flags    = 0;
    info.wm_char  = WMCHAR_MAP_SENDMESSAGETIMEOUT;
    info.params   = NULL;

    return process_message( &info, NULL, ansi );
}

/***********************************************************************
 *           NtUserPostMessage  (win32u.@)
 */
BOOL WINAPI NtUserPostMessage( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct send_message_info info;

    if (msg == WM_QUIT) myos_quit_trace( "PostMessage(WM_QUIT) to hwnd, wparam", (UINT_PTR)hwnd, wparam, __builtin_return_address( 0 ) );

    if (is_pointer_message( msg, wparam ))
    {
        RtlSetLastWin32Error( ERROR_MESSAGE_SYNC_ONLY );
        return FALSE;
    }

    TRACE( "hwnd %p msg %x (%s) wp %lx lp %lx\n",
           hwnd, msg, debugstr_msg_name(msg, hwnd), (long)wparam, lparam );

    info.type   = MSG_POSTED;
    info.hwnd   = hwnd;
    info.msg    = msg;
    info.wparam = wparam;
    info.lparam = lparam;
    info.flags  = 0;
    info.params = NULL;

    if (is_broadcast(hwnd)) return broadcast_message( &info, NULL );

    if (!hwnd) return NtUserPostThreadMessage( GetCurrentThreadId(), msg, wparam, lparam );

    /* MyOS: a session HWND that this thread owns but has no local WND for
     * (server-only handle from alloc_user_handle_access) would be queued
     * locally without the server ever seeing it. Ask the server for its
     * access/liveness state so No-READ and stale handles are rejected the
     * way wineserver's get_user_object access check rejects them. */
    {
        WND *guard_win = get_win_ptr( hwnd );
        if (!guard_win || guard_win == WND_OTHER_PROCESS)
        {
            unsigned int guard_flags = 0;
            int guard_status = myos_win32u_get_window_internal_flags_fast(
                wine_server_user_handle( hwnd ), &guard_flags );
            if (guard_status == STATUS_ACCESS_DENIED)
            {
                RtlSetLastWin32Error( ERROR_ACCESS_DENIED );
                return FALSE;
            }
            if (guard_status == STATUS_INVALID_HANDLE)
            {
                RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
                return FALSE;
            }
        }
        else if (guard_win != WND_DESKTOP) release_win_ptr( guard_win );
    }

    if (!(info.dest_tid = get_window_thread( hwnd, NULL ))) return FALSE;

    if (is_exiting_thread( info.dest_tid )) return TRUE;

    return put_message_in_queue( &info, NULL );
}

/**********************************************************************
 *           NtUserPostThreadMessage  (win32u.@)
 */
BOOL WINAPI NtUserPostThreadMessage( DWORD thread, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct send_message_info info;

    if (msg == WM_QUIT) myos_quit_trace( "PostThreadMessage(WM_QUIT) to thread, wparam", thread, wparam, __builtin_return_address( 0 ) );

    if (is_pointer_message( msg, wparam ))
    {
        RtlSetLastWin32Error( ERROR_MESSAGE_SYNC_ONLY );
        return FALSE;
    }
    if (is_exiting_thread( thread )) return TRUE;

    info.type     = MSG_POSTED;
    info.dest_tid = thread;
    info.hwnd     = 0;
    info.msg      = msg;
    info.wparam   = wparam;
    info.lparam   = lparam;
    info.flags    = 0;
    info.params   = NULL;
    return put_message_in_queue( &info, NULL );
}

/* Deep-recursion diagnostics: NtUserMessageCall is the universal message
 * dispatch entry (SendMessage/DefWindowProc/etc.).  A runaway WndProc that
 * keeps re-dispatching messages recurses through here; log the looping
 * (hwnd,msg,type) before the stack blows.  Counted per thread, like call_window_proc: the one number
 * for the whole program that stood here was changed by all its threads without a lock and crept up. */
static void myos_msgcall_leave( struct myos_cwp_level *saved )
{
    get_user_thread_info()->message_call_depth = saved->depth;
    get_user_thread_info()->message_call_frame = saved->frame;
}

LRESULT WINAPI NtUserMessageCall( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                  void *result_info, DWORD type, BOOL ansi )
{
    char myos_here;
    if ((ULONG_PTR)&myos_here >= get_user_thread_info()->message_call_frame) get_user_thread_info()->message_call_depth = 0;
    struct myos_cwp_level myos_mc_guard __attribute__((cleanup(myos_msgcall_leave))) =
        { get_user_thread_info()->message_call_depth, get_user_thread_info()->message_call_frame };
    UINT myos_msgcall_depth = ++get_user_thread_info()->message_call_depth;
    get_user_thread_info()->message_call_frame = (ULONG_PTR)&myos_here;
    if (myos_msgcall_depth >= 40 && myos_msgcall_depth < 240 && (myos_msgcall_depth & 7) == 0)
    {
        char _mcb[224];
        snprintf( _mcb, sizeof(_mcb),
                  "[MSGCALL-DEPTH] depth=%d tid=%lu hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx ntype=%lu\n",
                  myos_msgcall_depth, GetCurrentThreadId(), hwnd, msg,
                  (long)wparam, (long)lparam, (unsigned long)type );
        myos_print( _mcb );
    }
    /* Circuit breaker against runaway message reentrancy (see call_window_proc). */
    if (myos_msgcall_depth > 130)
    {
        static int mc_brk_log;
        if (mc_brk_log++ < 16)
        {
            char _bb[200];
            snprintf( _bb, sizeof(_bb),
                      "[MSGCALL-BREAK] runaway dispatch broken depth=%d tid=%lu hwnd=%p msg=0x%x ntype=%lu\n",
                      myos_msgcall_depth, GetCurrentThreadId(), hwnd, msg,
                      (unsigned long)type );
            myos_print( _bb );
        }
        return 0;
    }

    switch (type)
    {
    case NtUserScrollBarWndProc:
        return scroll_bar_window_proc( hwnd, msg, wparam, lparam, ansi );

    case NtUserPopupMenuWndProc:
        return popup_menu_window_proc( hwnd, msg, wparam, lparam, ansi );

    case NtUserDesktopWindowProc:
        return desktop_window_proc( hwnd, msg, wparam, lparam, ansi );

    case NtUserDefWindowProc:
        return default_window_proc( hwnd, msg, wparam, lparam, ansi );

    case NtUserCallWindowProc:
        return init_win_proc_params( (struct win_proc_params *)result_info, hwnd, msg,
                                     wparam, lparam, ansi );

    case NtUserSendMessage:
        return send_window_message( hwnd, msg, wparam, lparam, result_info, ansi );

    case NtUserSendMessageTimeout:
        {
            struct send_message_timeout_params *params = (void *)result_info;
            DWORD_PTR res = 0;
            params->result = send_client_message( hwnd, msg, wparam, lparam, params->flags,
                                                  params->timeout, &res, ansi );
            return res;
        }

    case NtUserSendNotifyMessage:
        return send_notify_message( hwnd, msg, wparam, lparam, ansi );

    case NtUserSendMessageCallback:
        return send_message_callback( hwnd, msg, wparam, lparam, result_info, ansi );

    case NtUserClipboardWindowProc:
        return user_driver->pClipboardWindowProc( hwnd, msg, wparam, lparam );

    case NtUserGetDispatchParams:
        if (!hwnd) return FALSE;
        if (init_window_call_params( result_info, hwnd, msg, wparam, lparam,
                                     ansi, WMCHAR_MAP_DISPATCHMESSAGE ))
            return TRUE;
        if (!is_window( hwnd )) RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
        else RtlSetLastWin32Error( ERROR_MESSAGE_SYNC_ONLY );
        return FALSE;

    case NtUserSpyEnter:
        spy_enter_message( ansi, hwnd, msg, wparam, lparam );
        return 0;

    case NtUserSpyGetMsgName:
        lstrcpynA( result_info, debugstr_msg_name( msg, hwnd ), wparam );
        return 0;

    case NtUserSpyExit:
        spy_exit_message( ansi, hwnd, msg, (LPARAM)result_info, wparam, lparam );
        return 0;

    case NtUserImeDriverCall:
        return ime_driver_call( hwnd, msg, wparam, lparam, result_info );

    case NtUserSystemTrayCall:
        return system_tray_call( hwnd, msg, wparam, lparam, result_info );

    case NtUserDragDropCall:
        return drag_drop_call( hwnd, msg, wparam, lparam, result_info );

    case NtUserPostDdeCall:
        return post_dde_message_call( hwnd, msg, wparam, lparam, result_info );

    case NtUserWintabDriverCall:
        return user_driver->pWintabProc( hwnd, msg, wparam, lparam, result_info );

    default:
        FIXME( "%p %x %lx %lx %p %x %x\n", hwnd, msg, (long)wparam, lparam, result_info, type, ansi );
    }
    return 0;
}

/***********************************************************************
 *           NtUserTranslateMessage (win32u.@)
 */
BOOL WINAPI NtUserTranslateMessage( const MSG *msg, UINT flags )
{
    UINT message;
    WCHAR wp[8];
    BYTE state[256];
    INT len;
    void *caller = __builtin_return_address( 0 );

    if (flags) FIXME( "unsupported flags %x\n", flags );

    if (msg->message < WM_KEYFIRST || msg->message > WM_KEYLAST) return FALSE;
    if (msg->message == WM_KEYUP || msg->message == WM_SYSKEYUP)
    {
        if (msg->wParam != VK_PROCESSKEY) return TRUE;
        return ImmTranslateMessage( msg->hwnd, msg->message, msg->wParam, msg->lParam );
    }
    if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN) return TRUE;

    if (msg->wParam == VK_UP || msg->wParam == VK_DOWN || msg->wParam == VK_LEFT || msg->wParam == VK_RIGHT)
    {
        DbgPrint("[XMSG-KEY] caller=%p msg_ptr=%p hwnd=%p msg=0x%x wp=0x%lx lp=0x%lx\n",
                 caller, msg, msg->hwnd, msg->message, (long)msg->wParam, msg->lParam);
    }

    TRACE_(key)( "Translating key %s (%04x), scancode %04x\n",
                 debugstr_vkey_name( msg->wParam ), LOWORD(msg->wParam), HIWORD(msg->lParam) );

    switch (msg->wParam)
    {
    case VK_PACKET:
        message = (msg->message == WM_KEYDOWN) ? WM_CHAR : WM_SYSCHAR;
        TRACE_(key)( "PostMessageW(%p,%s,%04x,%08x)\n", msg->hwnd,
                     debugstr_msg_name( message, msg->hwnd ),
                     HIWORD(msg->lParam), LOWORD(msg->lParam) );
        NtUserPostMessage( msg->hwnd, message, HIWORD(msg->lParam), LOWORD(msg->lParam) );
        return TRUE;

    case VK_PROCESSKEY:
        return ImmTranslateMessage( msg->hwnd, msg->message, msg->wParam, msg->lParam );
    }

    NtUserGetKeyboardState( state );
    len = NtUserToUnicodeEx( msg->wParam, HIWORD(msg->lParam), state, wp, ARRAY_SIZE(wp), 0,
                             NtUserGetKeyboardLayout(0) );
    if (len == -1)
    {
        message = msg->message == WM_KEYDOWN ? WM_DEADCHAR : WM_SYSDEADCHAR;
        TRACE_(key)( "-1 -> PostMessageW(%p,%s,%04x,%08lx)\n",
                     msg->hwnd, debugstr_msg_name( message, msg->hwnd ), wp[0], msg->lParam );
        NtUserPostMessage( msg->hwnd, message, wp[0], msg->lParam );
    }
    else if (len > 0)
    {
        INT i;

        message = msg->message == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR;
        TRACE_(key)( "%d -> PostMessageW(%p,%s,<x>,%08lx) for <x> in %s\n", len, msg->hwnd,
                     debugstr_msg_name(message, msg->hwnd), msg->lParam, debugstr_wn(wp, len) );
        for (i = 0; i < len; i++)
            NtUserPostMessage( msg->hwnd, message, wp[i], msg->lParam );
    }
    return TRUE;
}

/***********************************************************************
 *           NtUserGetCurrentInputMessageSource (win32u.@)
 */
BOOL WINAPI NtUserGetCurrentInputMessageSource( INPUT_MESSAGE_SOURCE *source )
{
    TRACE( "source %p.\n", source );

    if (!source)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    *source = NtUserGetThreadInfo()->msg_source;
    return TRUE;
}
