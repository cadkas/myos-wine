/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* coreport.h - a completion port that belongs to the message queue of a thread (part of message.c).
 *
 * The message library of the Windows App SDK (CoreMessagingXP.dll: every WinUI 3 program has it, and Firefox) builds on it since Windows 11.
 * NtUserInitThreadCoreMessagingIocp2 gives up to two windows of a thread one completion port.  What arrives there ends a wait for messages, too;
 * it is put into a list in a block the program keeps in its thread (the key is the entry, the second value says which window's it is, 0 or 1),
 * and the window hears of it: message 0x60 with 1, behind the posted messages, before timers and painting.  NtUserScheduleDispatchNotification
 * asks for a call of its own: 0x60 with 0, behind the input, too.  The rules were measured on Windows 11 (build/apptest/apps/coremsg.c).
 *
 * A wait of COM (combase says so: CORE_COM_PEEK, CORE_COM_WAIT) lets a dispatch happen that was asked for and leaves alone what has arrived
 * (build/apptest/apps/cowaitdq.cpp).  Windows' own dispatcher queue is stricter: work of it is never done inside of other work of it, whoever takes
 * messages there, nor in a wait of COM.  XAML of the Store's programs counts on that, WinUI 3 ends the program when it happens.  So a thread whose
 * Windows.UI.Xaml is WinUI 3 (wine/myosxaml) asks for the stricter rule: NtUserCallOneParam( 1, 0x4d59 ).
 * What is most urgent CoreMessagingXP.dll does not leave to all that: it sends the window a 0x60 with 5 (SendMessageCallback without a function, data 1), and a sent message
 * is handled in every wait.  Under the stricter rule it waits for its turn, too (core_port_sent; probe build/apptest/apps/coresent.c). */

#define WM_CORE_DISPATCH 0x60
#define CORE_COM_PEEK 0x4000        /* PeekMessage: a wait of COM looks for messages */
#define CORE_COM_WAIT 0x40000000    /* the kinds of messages a wait is for: it is one of COM */
#define CORE_NEWS  1            /* something has arrived that a window has not heard of */
#define CORE_ASKED 2            /* a window has asked for a dispatch */

struct core_asked
{
    HWND   hwnd;
    WPARAM wparam;
    LPARAM lparam;
};

struct core_port
{
    HANDLE    port;             /* made for the first window, stays until the thread ends */
    HWND      win[2];           /* whose entries arrive under 0 and 1 */
    BOOL      news[2];
    ULONG_PTR stray[8];         /* second values that are nobody's: every window hears of them (0x60 with 8) */
    UINT      strays;
    struct core_asked *asked;   /* windows that have asked for a dispatch, in this order, one of them maybe several times, and with which 0x60 */
    UINT      count, room;
    const struct peek_message_filter *filter;   /* the GetMessage that waits takes only this */
    BOOL      once;             /* nothing of it is done in the middle of its own work, nor in a wait of COM */
    UINT      inside, com;      /* how deep the thread is in the one and in the other */
};

/* The block: one of the last places of the thread's memory for the window library, of its 32-bit half in a 32-bit program. */
#define CORE_BLOCK_SLOT 61
C_ASSERT( sizeof(struct user_thread_info) <= CORE_BLOCK_SLOT * sizeof(ULONG_PTR) );

static struct core_port *core_port_of( BOOL make )
{
    struct user_thread_info *info = get_user_thread_info();

    if (!info->core_port && make) info->core_port = calloc( 1, sizeof(*info->core_port) );
    return info->core_port;
}

void core_port_once( BOOL on )
{
    struct core_port *core = core_port_of( TRUE );

    if (core) core->once = on;
}

/* COM begins (1) or ends (-1) to look for messages or to wait for them */
static void core_port_com( int step )
{
    struct core_port *core = get_user_thread_info()->core_port;

    if (core && (step > 0 || core->com)) core->com += step;
}

static BOOL core_port_put( UINT index, ULONG_PTR entry )
{
    TEB *teb = NtCurrentTeb();
    BOOL ret = FALSE;

    __TRY
    {
        if (teb->WowTebOffset)
        {
            ULONG *block = UlongToPtr( ((ULONG *)((char *)teb + teb->WowTebOffset + 0x6cc))[CORE_BLOCK_SLOT] );
            if (block && entry)
            {
                *(ULONG *)entry = block[1 + index];
                block[1 + index] = entry;
                ret = TRUE;
            }
        }
        else
        {
            ULONG_PTR *block = ((ULONG_PTR **)teb->Win32ClientInfo)[CORE_BLOCK_SLOT];
            if (block && entry)
            {
                *(ULONG_PTR *)entry = block[1 + index];
                block[1 + index] = entry;
                ret = TRUE;
            }
        }
    }
    __EXCEPT_PAGE_FAULT
    {
        ERR( "entry %lx of the message port is no memory\n", entry );
    }
    __ENDTRY
    return ret;
}

/* what has arrived goes into the lists; the last one is the first there, as on Windows */
static void core_port_drain( struct core_port *core )
{
    FILE_IO_COMPLETION_INFORMATION got[16];
    LARGE_INTEGER now = { .QuadPart = 0 };
    ULONG count, i;

    if (!core->port) return;
    do
    {
        count = 0;
        if (NtRemoveIoCompletionEx( core->port, got, ARRAY_SIZE(got), &count, &now, FALSE )) return;
        for (i = 0; i < count; i++)
        {
            ULONG_PTR whose = got[i].CompletionValue;

            if (whose < 2 && core->win[whose])
            {
                if (core_port_put( whose, got[i].CompletionKey )) core->news[whose] = TRUE;
            }
            else if (core->strays < ARRAY_SIZE(core->stray)) core->stray[core->strays++] = whose;
        }
    } while (count == ARRAY_SIZE(got));
}

/* What of it a PeekMessage with this filter takes: arrivals belong to the posted messages, a dispatch is made by every call that looks for
 * all kinds of them, whatever window or numbers it is about. */
static UINT core_port_due( HWND hwnd, UINT first, UINT last, UINT flags, UINT mask )
{
    struct core_port *core = get_user_thread_info()->core_port;
    UINT kinds = flags >> 16 ? flags >> 16 : QS_ALLINPUT, ret = 0, i;

    if (!core || (core->once && (core->inside || core->com))) return 0;
    if (!core->com && (kinds & QS_POSTMESSAGE) && first <= WM_CORE_DISPATCH && last >= WM_CORE_DISPATCH)
    {
        core_port_drain( core );
        for (i = 0; i < 2; i++) if (core->news[i] && (!hwnd || hwnd == core->win[i])) ret |= CORE_NEWS;
        if (core->strays && !hwnd) ret |= CORE_NEWS;
    }
    if (core->count && (mask || !(flags >> 16) || (kinds & QS_ALLINPUT) == QS_ALLINPUT)) ret |= CORE_ASKED;
    return ret;
}

static void core_port_call( HWND hwnd, WPARAM wparam, LPARAM lparam )
{
    struct core_port *core = get_user_thread_info()->core_port;
    struct win_proc_params params;
    UINT com = core->com;

    if (!init_window_call_params( &params, hwnd, WM_CORE_DISPATCH, wparam, lparam, FALSE, WMCHAR_MAP_DISPATCHMESSAGE )) return;
    core->inside++;
    core->com = 0;                              /* (what happens in there is no wait of COM until it begins one) */
    dispatch_win_proc_params( &params, sizeof(params), NULL, NULL );
    if (!(core = get_user_thread_info()->core_port)) return;
    core->com = com;
    if (core->inside) core->inside--;
}

/* The window hears of what has arrived: it is called, and then the caller gets a message that says so once more.  A caller that only looks gets the
 * message alone. */
static BOOL core_port_tell( HWND hwnd, UINT flags, MSG *msg )
{
    struct core_port *core = get_user_thread_info()->core_port;
    POINT pt;
    UINT i;

    if (core->strays && !hwnd && (flags & PM_REMOVE))
    {
        ULONG_PTR stray = core->stray[0];

        memmove( core->stray, core->stray + 1, --core->strays * sizeof(core->stray[0]) );
        for (i = 0; i < 2; i++) if (core->win[i]) core_port_call( core->win[i], 8, stray );
        return FALSE;
    }
    for (i = 0; i < 2; i++) if (core->news[i] && (!hwnd || hwnd == core->win[i])) break;
    if (i == 2) return FALSE;

    memset( msg, 0, sizeof(*msg) );
    msg->hwnd = core->win[i];
    msg->message = WM_CORE_DISPATCH;
    msg->wParam = 1;
    msg->time = NtGetTickCount();
    if (NtUserGetCursorPos( &pt )) msg->pt = pt;
    if (flags & PM_REMOVE)
    {
        core->news[i] = FALSE;
        msg->wParam = 0x80000001;
        core_port_call( msg->hwnd, 1, 0 );
    }
    return TRUE;
}

static void core_port_dispatch(void)
{
    struct core_port *core = get_user_thread_info()->core_port;
    struct core_asked ask;

    if (!core->count) return;
    ask = core->asked[0];
    memmove( core->asked, core->asked + 1, --core->count * sizeof(*core->asked) );
    if (is_window( ask.hwnd )) core_port_call( ask.hwnd, ask.wparam, ask.lparam );
}

static BOOL core_port_later( HWND hwnd, WPARAM wparam, LPARAM lparam )
{
    struct core_port *core = core_port_of( TRUE );

    if (!core) return FALSE;
    if (core->count == core->room)
    {
        UINT room = core->room ? core->room * 2 : 8;
        struct core_asked *asked = realloc( core->asked, room * sizeof(*asked) );

        if (!asked) return FALSE;
        core->asked = asked;
        core->room = room;
    }
    core->asked[core->count].hwnd = hwnd;
    core->asked[core->count].wparam = wparam;
    core->asked[core->count++].lparam = lparam;
    return TRUE;
}

/* a window of this thread asks for a dispatch */
static BOOL core_port_ask( HWND hwnd )
{
    return core_port_later( hwnd, 0, 0 );
}

/* A message that was sent to a window of this thread: TRUE when it was a 0x60 for the stricter rule.  In the middle of the queue's own work and while COM waits it is only
 * noted down, else it is done now, as work of the queue. */
static BOOL core_port_sent( const MSG *msg )
{
    struct core_port *core = get_user_thread_info()->core_port;

    if (msg->message != WM_CORE_DISPATCH || !core || !core->once || !msg->hwnd || (msg->hwnd != core->win[0] && msg->hwnd != core->win[1])) return FALSE;
    if ((core->inside || core->com) && core_port_later( msg->hwnd, msg->wParam, msg->lParam )) return TRUE;
    core_port_call( msg->hwnd, msg->wParam, msg->lParam );
    return TRUE;
}

/* whether a wait for these kinds of messages ends */
static BOOL core_port_ready( struct core_port *core, UINT mask )
{
    if (core->filter) return core_port_due( core->filter->hwnd, core->filter->first, core->filter->last ? core->filter->last : ~0u,
                                            core->filter->flags, core->filter->mask ) != 0;
    core_port_drain( core );                    /* (also when nobody is told: the port has to be empty for the wait to go on) */
    if (core->once && (core->inside || core->com)) return FALSE;
    if (!core->com && (core->news[0] || core->news[1] || core->strays) && (mask & (QS_POSTMESSAGE | QS_ALLPOSTMESSAGE))) return TRUE;
    return core->count && (mask & QS_SENDMESSAGE);
}

void core_port_window_gone( HWND hwnd )
{
    struct core_port *core = get_user_thread_info()->core_port;
    UINT i;

    if (!core) return;
    for (i = 0; i < 2; i++) if (core->win[i] == hwnd) { core->win[i] = 0; core->news[i] = FALSE; }
}

void core_port_thread_gone(void)
{
    struct user_thread_info *info = get_user_thread_info();
    struct core_port *core = info->core_port;
    OBJECT_HANDLE_FLAG_INFORMATION open = { 0 };

    if (!core) return;
    info->core_port = NULL;
    if (core->port)
    {
        NtSetInformationObject( core->port, ObjectHandleFlagInformation, &open, sizeof(open) );
        NtClose( core->port );
    }
    free( core->asked );
    free( core );
}

/* whose window it is: 0 and the error when it is none, or not one of this program (this_thread: of this thread) */
static DWORD core_port_owner( HWND hwnd, BOOL this_thread )
{
    DWORD pid = 0, tid = get_window_thread( hwnd, &pid );

    if (!tid) RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
    else if (pid != GetCurrentProcessId() || is_desktop_window( hwnd ) || (this_thread && tid != GetCurrentThreadId()))
    {
        RtlSetLastWin32Error( ERROR_ACCESS_DENIED );
        tid = 0;
    }
    return tid;
}

/***********************************************************************
 *           NtUserInitThreadCoreMessagingIocp2 (win32u.@)
 */
HANDLE WINAPI NtUserInitThreadCoreMessagingIocp2( HWND hwnd, UINT *index )
{
    OBJECT_HANDLE_FLAG_INFORMATION keep = { .ProtectFromClose = TRUE };
    struct core_port *core;
    NTSTATUS status;
    UINT i;

    if (!core_port_owner( hwnd, TRUE )) return 0;
    hwnd = get_full_window_handle( hwnd );
    if (!(core = core_port_of( TRUE )))
    {
        RtlSetLastWin32Error( ERROR_NOT_ENOUGH_MEMORY );
        return 0;
    }
    if (core->win[0] == hwnd || core->win[1] == hwnd)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return 0;
    }
    for (i = 0; i < 2; i++) if (!core->win[i]) break;
    if (i == 2)
    {
        RtlSetLastWin32Error( ERROR_ALREADY_INITIALIZED );
        return 0;
    }
    if (!core->port)
    {
        if ((status = NtCreateIoCompletion( &core->port, IO_COMPLETION_ALL_ACCESS, NULL, 0 )))
        {
            core->port = 0;
            RtlSetLastWin32Error( RtlNtStatusToDosError( status ));
            return 0;
        }
        NtSetInformationObject( core->port, ObjectHandleFlagInformation, &keep, sizeof(keep) );
    }
    core->win[i] = hwnd;
    core->news[i] = FALSE;
    *index = i;
    return core->port;
}

/***********************************************************************
 *           NtUserDrainThreadCoreMessagingCompletions2 (win32u.@)
 */
BOOL WINAPI NtUserDrainThreadCoreMessagingCompletions2( HWND hwnd )
{
    struct core_port *core = get_user_thread_info()->core_port;
    UINT i;

    if (!core_port_owner( hwnd, TRUE )) return FALSE;
    hwnd = get_full_window_handle( hwnd );
    for (i = 0; core && i < 2; i++)
    {
        if (core->win[i] != hwnd) continue;
        core_port_drain( core );
        core->news[i] = FALSE;      /* it knows */
        return TRUE;
    }
    RtlSetLastWin32Error( ERROR_ACCESS_DENIED );
    return FALSE;
}

/***********************************************************************
 *           NtUserScheduleDispatchNotification (win32u.@)
 *
 * 2 = the window will be called.  (1 would mean that the caller has to post a message itself; Windows never said so in our tests.)
 */
INT WINAPI NtUserScheduleDispatchNotification( HWND hwnd )
{
    DWORD tid = core_port_owner( hwnd, FALSE );

    if (!tid) return 0;
    hwnd = get_full_window_handle( hwnd );
    if (tid == GetCurrentThreadId()) return core_port_ask( hwnd ) ? 2 : 0;
    return send_notify_message( hwnd, WM_WINE_MYOS_DISPATCH, 0, 0, FALSE ) ? 2 : 0;
}
