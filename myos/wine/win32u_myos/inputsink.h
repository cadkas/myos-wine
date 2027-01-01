/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* inputsink.h - what the mouse tells as a "pointer", and input that goes to another window (part of message.c).
 *
 * WinUI 3 (Windows App SDK) takes the mouse off the windows of a program: a thread of its own makes a "composition input sink" for a window
 * nobody sees, hangs it on a part of the DirectComposition tree, and gets WM_POINTER messages there for everything the pointer does over that
 * part.  dcomp.dll tells here which window shows that tree (property MyOSInputSink of the window = the sink's window; patch 0238).
 * What a pointer message says is asked for with GetPointerInfo and its relatives, by the thread that got the message, until the next one.
 * All values were measured on Windows 11 (build/apptest/apps/mouseptr.cpp). */

#define WM_WINE_MYOS_POINTER 0x80000ff5         /* there is a pointer message for this window in pointer_notes */
#define MOUSE_POINTER_ID 1

struct pointer_state
{
    POINTER_INFO    info;
    INPUT_TRANSFORM transform;                  /* from the window's place to the screen's */
    BOOL            has_transform;
    BOOL            valid;
    HWND            captured;                   /* the mouse was captured for a button that is down */
    HWND            inside;                     /* the pointer is over this window that has a sink */
};

struct pointer_note
{
    struct list          entry;
    HWND                 sink;
    UINT                 message;
    WPARAM               wparam;
    LPARAM               lparam;
    struct pointer_state state;
};

struct input_sink
{
    struct list entry;
    HANDLE      handle;
    HWND        hwnd;
};

static struct list pointer_notes = LIST_INIT( pointer_notes );
static struct list input_sinks = LIST_INIT( input_sinks );
static pthread_mutex_t pointer_lock = PTHREAD_MUTEX_INITIALIZER;
static LONG pointer_frame;
static BOOL sinks_in_use;                       /* some window of this program had one */

static struct pointer_state *pointer_state_of( BOOL make )
{
    struct user_thread_info *info = get_user_thread_info();

    if (!info->pointer && make) info->pointer = calloc( 1, sizeof(*info->pointer) );
    return info->pointer;
}

/* The state of a mouse message (raw: before double clicks are looked for) as a pointer; returns the pointer message, 0 for none. */
static UINT pointer_from_mouse( const MSG *msg, HWND target, struct pointer_state *state, WORD *message_flags )
{
    WORD buttons = pointer_buttons_from_mouse_buttons( LOWORD( msg->wParam ));
    POINTER_INFO *info = &state->info;
    LARGE_INTEGER counter;
    UINT message, dpi;
    WORD flags = POINTER_MESSAGE_FLAG_INRANGE | POINTER_MESSAGE_FLAG_PRIMARY;

    memset( state, 0, sizeof(*state) );
    if (buttons) flags |= buttons | POINTER_MESSAGE_FLAG_INCONTACT;
    switch (msg->message)
    {
    case WM_MOUSEMOVE:
        message = WM_POINTERUPDATE;
        break;
    case WM_LBUTTONDOWN:
        info->ButtonChangeType = POINTER_CHANGE_FIRSTBUTTON_DOWN;
        message = buttons & (buttons - 1) ? WM_POINTERUPDATE : WM_POINTERDOWN;
        break;
    case WM_RBUTTONDOWN:
        info->ButtonChangeType = POINTER_CHANGE_SECONDBUTTON_DOWN;
        message = buttons & (buttons - 1) ? WM_POINTERUPDATE : WM_POINTERDOWN;
        break;
    case WM_MBUTTONDOWN:
        info->ButtonChangeType = POINTER_CHANGE_THIRDBUTTON_DOWN;
        message = buttons & (buttons - 1) ? WM_POINTERUPDATE : WM_POINTERDOWN;
        break;
    case WM_XBUTTONDOWN:
        info->ButtonChangeType = HIWORD( msg->wParam ) == XBUTTON2 ? POINTER_CHANGE_FIFTHBUTTON_DOWN : POINTER_CHANGE_FOURTHBUTTON_DOWN;
        message = buttons & (buttons - 1) ? WM_POINTERUPDATE : WM_POINTERDOWN;
        break;
    case WM_LBUTTONUP:
        info->ButtonChangeType = POINTER_CHANGE_FIRSTBUTTON_UP;
        message = buttons ? WM_POINTERUPDATE : WM_POINTERUP;
        break;
    case WM_RBUTTONUP:
        info->ButtonChangeType = POINTER_CHANGE_SECONDBUTTON_UP;
        message = buttons ? WM_POINTERUPDATE : WM_POINTERUP;
        break;
    case WM_MBUTTONUP:
        info->ButtonChangeType = POINTER_CHANGE_THIRDBUTTON_UP;
        message = buttons ? WM_POINTERUPDATE : WM_POINTERUP;
        break;
    case WM_XBUTTONUP:
        info->ButtonChangeType = HIWORD( msg->wParam ) == XBUTTON2 ? POINTER_CHANGE_FIFTHBUTTON_UP : POINTER_CHANGE_FOURTHBUTTON_UP;
        message = buttons ? WM_POINTERUPDATE : WM_POINTERUP;
        break;
    case WM_MOUSEWHEEL:
        message = WM_POINTERWHEEL;
        info->InputData = (short)HIWORD( msg->wParam );
        break;
    case WM_MOUSEHWHEEL:
        message = WM_POINTERHWHEEL;
        info->InputData = (short)HIWORD( msg->wParam );
        break;
    case WM_MOUSELEAVE:
        message = WM_POINTERLEAVE;
        break;
    default:
        return 0;
    }

    info->pointerType  = PT_MOUSE;
    info->pointerId    = MOUSE_POINTER_ID;
    info->frameId      = InterlockedIncrement( &pointer_frame );
    info->pointerFlags = flags;
    if (message == WM_POINTERDOWN) info->pointerFlags |= POINTER_FLAG_DOWN;
    else if (message == WM_POINTERUP) info->pointerFlags |= POINTER_FLAG_UP;
    else if (message == WM_POINTERWHEEL) info->pointerFlags |= POINTER_FLAG_WHEEL;
    else if (message == WM_POINTERHWHEEL) info->pointerFlags |= POINTER_FLAG_HWHEEL;
    else info->pointerFlags |= POINTER_FLAG_UPDATE;
    info->sourceDevice = INVALID_HANDLE_VALUE;
    info->hwndTarget   = target;
    info->ptPixelLocation = info->ptPixelLocationRaw = msg->pt;
    dpi = get_system_dpi();                 /* (whoever makes pixels of it again takes that one: ninput) */
    info->ptHimetricLocation.x = muldiv( msg->pt.x, 2540, dpi );
    info->ptHimetricLocation.y = muldiv( msg->pt.y, 2540, dpi );
    info->ptHimetricLocationRaw = info->ptHimetricLocation;
    info->dwTime       = msg->time;
    info->historyCount = 1;
    info->dwKeyStates  = LOWORD( msg->wParam );
    NtQueryPerformanceCounter( &counter, NULL );
    info->PerformanceCount = counter.QuadPart;
    state->valid = TRUE;
    *message_flags = message == WM_POINTERWHEEL || message == WM_POINTERHWHEEL ? HIWORD( msg->wParam ) : flags;
    return message;
}

/* The window that gets the input of this one, or of the one it lies in. */
static HWND input_sink_of( HWND hwnd, HWND *target )
{
    static const WCHAR name[] = {'M','y','O','S','I','n','p','u','t','S','i','n','k',0};
    UINT depth = 0;
    HWND sink;

    if (!sinks_in_use) return 0;
    while (hwnd && depth++ < 64)
    {
        if ((sink = NtUserGetProp( hwnd, name )))
        {
            if (!is_window( sink )) return 0;
            *target = hwnd;
            return sink;
        }
        if (!(get_window_long( hwnd, GWL_STYLE ) & WS_CHILD)) break;
        hwnd = NtUserGetAncestor( hwnd, GA_PARENT );
    }
    return 0;
}

static void pointer_to_sink( const MSG *msg, HWND target, HWND sink )
{
    struct pointer_note *note, *last;
    POINT origin = {0};
    WORD flags;

    if (!(note = calloc( 1, sizeof(*note) ))) return;
    if (!(note->message = pointer_from_mouse( msg, target, &note->state, &flags )))
    {
        free( note );
        return;
    }
    note->sink   = sink;
    note->wparam = MAKEWPARAM( MOUSE_POINTER_ID, flags );
    note->lparam = MAKELONG( msg->pt.x, msg->pt.y );
    client_to_screen( target, &origin );
    note->state.transform._11 = note->state.transform._22 = note->state.transform._33 = note->state.transform._44 = 1.0f;
    note->state.transform._41 = origin.x;
    note->state.transform._42 = origin.y;
    note->state.has_transform = TRUE;

    pthread_mutex_lock( &pointer_lock );
    if (!list_empty( &pointer_notes ) && msg->message == WM_MOUSEMOVE)
    {
        /* a movement nobody has taken yet: only the last place counts */
        last = LIST_ENTRY( list_tail( &pointer_notes ), struct pointer_note, entry );
        if (last->sink == sink && last->message == WM_POINTERUPDATE && !last->state.info.ButtonChangeType && last->wparam == note->wparam)
        {
            list_remove( &last->entry );
            list_add_tail( &pointer_notes, &note->entry );
            pthread_mutex_unlock( &pointer_lock );
            free( last );
            return;
        }
    }
    list_add_tail( &pointer_notes, &note->entry );
    pthread_mutex_unlock( &pointer_lock );
    if (!NtUserPostMessage( sink, WM_WINE_MYOS_POINTER, 0, 0 ))
    {
        pthread_mutex_lock( &pointer_lock );
        list_remove( &note->entry );
        pthread_mutex_unlock( &pointer_lock );
        free( note );
    }
}

/* The thread of the sink takes the message out of its queue. */
static BOOL take_pointer_note( MSG *msg, BOOL remove )
{
    struct pointer_state *state;
    struct pointer_note *note;
    BOOL found = FALSE;

    pthread_mutex_lock( &pointer_lock );
    LIST_FOR_EACH_ENTRY( note, &pointer_notes, struct pointer_note, entry )
    {
        if (note->sink != msg->hwnd) continue;
        found = TRUE;
        msg->message = note->message;
        msg->wParam  = note->wparam;
        msg->lParam  = note->lparam;
        msg->pt      = note->state.info.ptPixelLocation;
        msg->time    = note->state.info.dwTime;
        if (remove) list_remove( &note->entry );
        break;
    }
    pthread_mutex_unlock( &pointer_lock );
    if (!found) return FALSE;
    if (remove)
    {
        if ((state = pointer_state_of( TRUE )))
        {
            note->state.captured = state->captured;
            note->state.inside = state->inside;
            *state = note->state;
        }
        free( note );
    }
    return TRUE;
}

/* The pointer is not over the window with the sink any more. */
static void pointer_leaves( HWND hwnd )
{
    struct pointer_state *state = pointer_state_of( FALSE );
    HWND sink, target;
    MSG msg = {0};

    if (!state || state->inside != hwnd) return;
    state->inside = 0;
    if (!(sink = input_sink_of( hwnd, &target ))) return;
    msg.message = WM_MOUSELEAVE;
    msg.hwnd = hwnd;
    msg.time = NtGetTickCount();
    NtUserGetCursorPos( &msg.pt );
    pointer_to_sink( &msg, target, sink );
}

/* A mouse message for a window with a sink; the window is active already.  Held buttons keep the mouse. */
static void mouse_to_sink( const MSG *msg, HWND target, HWND sink, HWND capture )
{
    struct pointer_state *state = pointer_state_of( TRUE );
    TRACKMOUSEEVENT track = { .cbSize = sizeof(track), .dwFlags = TME_LEAVE, .hwndTrack = msg->hwnd };
    WORD buttons = pointer_buttons_from_mouse_buttons( LOWORD( msg->wParam ));

    if (!state) return;
    if (state->inside != msg->hwnd)
    {
        state->inside = msg->hwnd;
        NtUserTrackMouseEvent( &track );
    }
    pointer_to_sink( msg, target, sink );
    if (buttons && !capture)
    {
        state->captured = msg->hwnd;
        NtUserSetCapture( msg->hwnd );
    }
    else if (!buttons && state->captured)
    {
        if (capture == state->captured) NtUserReleaseCapture();
        state->captured = 0;
    }
}

void pointer_thread_gone(void)
{
    struct user_thread_info *info = get_user_thread_info();

    free( info->pointer );
    info->pointer = NULL;
}

void pointer_window_gone( HWND hwnd )
{
    struct pointer_note *note, *next;
    struct input_sink *sink;

    if (!sinks_in_use) return;
    pthread_mutex_lock( &pointer_lock );
    LIST_FOR_EACH_ENTRY_SAFE( note, next, &pointer_notes, struct pointer_note, entry )
    {
        if (note->sink != hwnd) continue;
        list_remove( &note->entry );
        free( note );
    }
    LIST_FOR_EACH_ENTRY( sink, &input_sinks, struct input_sink, entry )
        if (sink->hwnd == hwnd) sink->hwnd = 0;
    pthread_mutex_unlock( &pointer_lock );
}

/**********************************************************************
 *       NtUserGetPointerInfoList    (win32u.@)
 */
BOOL WINAPI NtUserGetPointerInfoList( UINT32 id, POINTER_INPUT_TYPE type, UINT_PTR unk0, UINT_PTR unk1, SIZE_T size,
                                      UINT32 *entry_count, UINT32 *pointer_count, void *pointer_info )
{
    struct pointer_state *state = pointer_state_of( FALSE );

    TRACE( "id %#x, type %#x, size %#lx, entry_count %p, pointer_count %p, pointer_info %p\n", id, type, (long)size,
           entry_count, pointer_count, pointer_info );

    if (id != MOUSE_POINTER_ID || !state || !state->valid || size < sizeof(state->info) || !entry_count || !pointer_count ||
        (pointer_info && (!*entry_count || !*pointer_count)))
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    if (pointer_info)
    {
        memset( pointer_info, 0, size );
        memcpy( pointer_info, &state->info, sizeof(state->info) );
    }
    *entry_count = *pointer_count = 1;
    return TRUE;
}

/**********************************************************************
 *       NtUserGetPointerInputTransform    (win32u.@)
 */
BOOL WINAPI NtUserGetPointerInputTransform( UINT32 id, UINT32 count, INPUT_TRANSFORM *transform )
{
    struct pointer_state *state = pointer_state_of( FALSE );

    TRACE( "id %#x, count %u, transform %p\n", id, count, transform );

    if (id != MOUSE_POINTER_ID || !state || !state->valid || !count || !transform)
    {
        RtlSetLastWin32Error( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    if (!state->has_transform)
    {
        RtlSetLastWin32Error( ERROR_NO_DATA );
        return FALSE;
    }
    *transform = state->transform;
    return TRUE;
}

/**********************************************************************
 *       NtCreateCompositionInputSink    (win32u.@)
 *
 * The description: its size, then for each of four kinds of input what gets it: a type (2 = a window), the window, more.
 */
NTSTATUS WINAPI NtCreateCompositionInputSink( const void *description, HANDLE *handle )
{
    const struct { SIZE_T size; struct { UINT type; HWND hwnd; } mouse; } *desc = description;
    struct input_sink *sink;
    NTSTATUS status;

    TRACE( "description %p, handle %p\n", description, handle );

    if (!desc || !handle || desc->size < sizeof(*desc)) return STATUS_INVALID_PARAMETER;
    if (desc->mouse.type != 2 || !is_window( desc->mouse.hwnd ))
    {
        ERR( "a sink of type %u for window %p does not exist here\n", desc->mouse.type, desc->mouse.hwnd );
        return STATUS_INVALID_PARAMETER;
    }
    if (!(sink = calloc( 1, sizeof(*sink) ))) return STATUS_NO_MEMORY;
    if ((status = NtCreateEvent( &sink->handle, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE )))
    {
        free( sink );
        return status;
    }
    sink->hwnd = desc->mouse.hwnd;
    pthread_mutex_lock( &pointer_lock );
    list_add_tail( &input_sinks, &sink->entry );
    sinks_in_use = TRUE;
    pthread_mutex_unlock( &pointer_lock );
    *handle = sink->handle;
    return STATUS_SUCCESS;
}

/**********************************************************************
 *       NtCloseCompositionInputSink    (win32u.@)
 */
NTSTATUS WINAPI NtCloseCompositionInputSink( HANDLE handle )
{
    struct input_sink *sink;
    BOOL found = FALSE;

    TRACE( "handle %p\n", handle );

    pthread_mutex_lock( &pointer_lock );
    LIST_FOR_EACH_ENTRY( sink, &input_sinks, struct input_sink, entry )
    {
        if (sink->handle != handle) continue;
        list_remove( &sink->entry );
        found = TRUE;
        break;
    }
    pthread_mutex_unlock( &pointer_lock );
    if (!found) return STATUS_INVALID_HANDLE;
    NtClose( handle );
    free( sink );
    return STATUS_SUCCESS;
}

/**********************************************************************
 *       NtQueryCompositionInputSinkLuid    (win32u.@)
 *
 * The number of a sink; here it is its window, and dcomp.dll takes it for that.
 */
NTSTATUS WINAPI NtQueryCompositionInputSinkLuid( HANDLE handle, LUID *luid )
{
    NTSTATUS status = STATUS_INVALID_HANDLE;
    struct input_sink *sink;

    TRACE( "handle %p, luid %p\n", handle, luid );

    if (!luid) return STATUS_INVALID_PARAMETER;
    pthread_mutex_lock( &pointer_lock );
    LIST_FOR_EACH_ENTRY( sink, &input_sinks, struct input_sink, entry )
    {
        if (sink->handle != handle) continue;
        luid->LowPart = HandleToULong( sink->hwnd );
        luid->HighPart = 0;
        status = STATUS_SUCCESS;
        break;
    }
    pthread_mutex_unlock( &pointer_lock );
    return status;
}
