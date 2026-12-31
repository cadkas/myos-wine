/* The queue of work of a thread (Windows.System.DispatcherQueue)
 *
 * Copyright 2024 Mohamad Al-Jaf
 * Copyright 2026 Christian Kassler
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

/* A thread has one queue at most.  The work runs in the thread's message loop, one piece for each message: the urgent
 * pieces first, then the normal ones, and those of low order when no other message waits (a timer message tells that).
 * The end is ordered: ShutdownStarting comes before the work that waits, somebody may ask for more time there, then
 * everything that is left is done, then ShutdownCompleted comes; from then on the queue takes nothing any more.
 * A thread that ends without that leaves a queue that takes work and never does it, as on Windows. */

#include "initguid.h"
#include "private.h"
#include "winuser.h"
#include "objbase.h"
#include "dispatcherqueue.h"
#include "wine/list.h"
#include "weakref.h"

WINE_DEFAULT_DEBUG_CHANNEL(messaging);

#define WM_QUEUE_WORK  (WM_USER + 1)
#define WM_QUEUE_CHECK (WM_USER + 2)
#define LOW_TIMER 1

enum level { URGENT, NORMAL, LOW, LEVELS };
enum state { RUNNING, ENDING, DRAINING, OVER, ABANDONED };

/* the handlers of an event; all delegates that get a sender and something more look the same */
struct event_handler
{
    const struct
    {
        HRESULT (WINAPI *QueryInterface)( struct event_handler *, REFIID, void ** );
        ULONG   (WINAPI *AddRef)( struct event_handler * );
        ULONG   (WINAPI *Release)( struct event_handler * );
        HRESULT (WINAPI *Invoke)( struct event_handler *, void *sender, void *args );
    } *lpVtbl;
};

struct event_entry
{
    struct list entry;
    INT64 token;
    struct event_handler *handler;
};

struct timer;

struct work
{
    struct list entry;
    IDispatcherQueueHandler *handler;
    struct timer *timer;                /* or this one has a tick, */
    BOOL ends;                          /* or the end of the queue begins */
};

struct queue
{
    IDispatcherQueue IDispatcherQueue_iface;
    IDispatcherQueue2 IDispatcherQueue2_iface;
    struct weak_reference_source weak;  /* (counts the references, too) */

    CRITICAL_SECTION cs;
    DWORD thread;
    HWND window;
    BOOL own_thread;                    /* the thread is there for this queue only */
    enum state state;
    struct list work[LEVELS];
    BOOL announced, low_announced;      /* a message is on its way */
    LONG deferrals;
    struct list starting, completed;
    HANDLE over;
    struct work end;
};

struct timer
{
    IDispatcherQueueTimer IDispatcherQueueTimer_iface;
    struct weak_reference_source weak;
    IWeakReference *itself;             /* leads here as long as somebody holds the timer */
    struct queue *queue;
    TP_TIMER *clock;
    struct list ticked;
    INT64 interval, next;               /* in units of 100 ns */
    BOOL repeating, running, waits;     /* waits: the tick stands in the queue */
    struct work tick;
};

static DWORD queue_tls = TLS_OUT_OF_INDEXES;
static LONG64 last_token;

static INT64 now_100ns(void)
{
    LARGE_INTEGER count, frequency;

    QueryPerformanceCounter( &count );
    QueryPerformanceFrequency( &frequency );
    return count.QuadPart / frequency.QuadPart * 10000000 + count.QuadPart % frequency.QuadPart * 10000000 / frequency.QuadPart;
}

static HRESULT class_name( const WCHAR *name, HSTRING *out )
{
    return WindowsCreateString( name, wcslen( name ), out );
}

/* ---- events ---- */

static HRESULT event_add( struct queue *queue, struct list *event, void *handler, EventRegistrationToken *token )
{
    struct event_entry *entry;

    if (!handler || !token) return E_POINTER;
    if (!(entry = calloc( 1, sizeof(*entry) ))) return E_OUTOFMEMORY;
    entry->handler = handler;
    entry->handler->lpVtbl->AddRef( entry->handler );
    entry->token = token->value = InterlockedIncrement64( &last_token );
    EnterCriticalSection( &queue->cs );
    list_add_tail( event, &entry->entry );
    LeaveCriticalSection( &queue->cs );
    return S_OK;
}

static HRESULT event_remove( struct queue *queue, struct list *event, EventRegistrationToken token )
{
    struct event_entry *entry, *found = NULL;

    EnterCriticalSection( &queue->cs );
    LIST_FOR_EACH_ENTRY( entry, event, struct event_entry, entry ) if (entry->token == token.value) { found = entry; break; }
    if (found) list_remove( &found->entry );
    LeaveCriticalSection( &queue->cs );
    if (found)
    {
        found->handler->lpVtbl->Release( found->handler );
        free( found );
    }
    return S_OK;
}

static void event_raise( struct queue *queue, struct list *event, void *sender, void *args )
{
    struct event_handler *handlers[32];
    struct event_entry *entry;
    UINT count = 0, i;

    EnterCriticalSection( &queue->cs );
    LIST_FOR_EACH_ENTRY( entry, event, struct event_entry, entry )
    {
        if (count == ARRAY_SIZE(handlers))
        {
            FIXME( "more than %u handlers.\n", count );
            break;
        }
        handlers[count] = entry->handler;
        entry->handler->lpVtbl->AddRef( entry->handler );
        count++;
    }
    LeaveCriticalSection( &queue->cs );
    for (i = 0; i < count; i++)
    {
        handlers[i]->lpVtbl->Invoke( handlers[i], sender, args );
        handlers[i]->lpVtbl->Release( handlers[i] );
    }
}

static void event_free( struct list *event )
{
    struct event_entry *entry, *next;

    LIST_FOR_EACH_ENTRY_SAFE( entry, next, event, struct event_entry, entry )
    {
        list_remove( &entry->entry );
        entry->handler->lpVtbl->Release( entry->handler );
        free( entry );
    }
}

/* ---- the queue ---- */

/* cs held */
static BOOL queue_has_work( struct queue *queue )
{
    return !list_empty( &queue->work[URGENT] ) || !list_empty( &queue->work[NORMAL] ) || !list_empty( &queue->work[LOW] );
}

/* cs held; the thread hears that there is something to do */
static void queue_announce( struct queue *queue )
{
    if (!queue->window) return;
    if (!list_empty( &queue->work[URGENT] ) || !list_empty( &queue->work[NORMAL] ))
    {
        if (!queue->announced && !(queue->announced = PostMessageW( queue->window, WM_QUEUE_WORK, 0, 0 )))
            SetTimer( queue->window, LOW_TIMER, 0, NULL );      /* no room for a message: later */
    }
    else if (!list_empty( &queue->work[LOW] ) && !queue->low_announced)
        queue->low_announced = !!SetTimer( queue->window, LOW_TIMER, 0, NULL );
}

/* cs held */
static void queue_put( struct queue *queue, enum level level, struct work *work )
{
    list_add_tail( &queue->work[level], &work->entry );
    queue_announce( queue );
}

static BOOL timer_grab( struct timer *timer );
static void timer_tick( struct timer *timer );

static void queue_begin_end( struct queue *queue );

/* One piece of work.  What is left is announced before it runs: it may have a message loop of its own. */
static BOOL queue_run_one( struct queue *queue, enum level worst )
{
    IDispatcherQueueHandler *handler = NULL;
    struct timer *timer = NULL;
    BOOL found, ends = FALSE;
    struct work *work;
    UINT level;

    EnterCriticalSection( &queue->cs );
    for (level = 0; level <= worst; level++) if (!list_empty( &queue->work[level] )) break;
    if ((found = level <= worst))
    {
        work = LIST_ENTRY( list_head( &queue->work[level] ), struct work, entry );
        list_remove( &work->entry );
        ends = work->ends;
        if ((timer = work->timer))
        {
            timer->waits = FALSE;
            if (!timer_grab( timer )) timer = NULL;             /* somebody is just letting it go */
        }
        else if (!ends)
        {
            handler = work->handler;
            free( work );
        }
        queue_announce( queue );
    }
    LeaveCriticalSection( &queue->cs );
    if (!found) return FALSE;

    if (ends) queue_begin_end( queue );
    else if (timer)
    {
        timer_tick( timer );
        IDispatcherQueueTimer_Release( &timer->IDispatcherQueueTimer_iface );
    }
    else if (handler)
    {
        IDispatcherQueueHandler_Invoke( handler );
        IDispatcherQueueHandler_Release( handler );
    }
    return TRUE;
}

/* everything is done and nobody has asked for more time: this was the queue */
static void queue_check_end( struct queue *queue )
{
    HWND window;

    EnterCriticalSection( &queue->cs );
    if (queue->state != DRAINING || queue->deferrals || queue_has_work( queue ))
    {
        LeaveCriticalSection( &queue->cs );
        return;
    }
    queue->state = OVER;
    window = queue->window;
    queue->window = 0;
    LeaveCriticalSection( &queue->cs );

    TRACE( "queue %p is over.\n", queue );
    event_raise( queue, &queue->completed, &queue->IDispatcherQueue_iface, NULL );
    TlsSetValue( queue_tls, NULL );
    SetWindowLongPtrW( window, GWLP_USERDATA, 0 );
    DestroyWindow( window );
    SetEvent( queue->over );
    if (queue->own_thread) PostQuitMessage( 0 );
    IDispatcherQueue_Release( &queue->IDispatcherQueue_iface );
}

static LRESULT CALLBACK queue_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct queue *queue = (struct queue *)GetWindowLongPtrW( hwnd, GWLP_USERDATA );

    if (!queue || (msg != WM_QUEUE_WORK && msg != WM_QUEUE_CHECK && msg != WM_TIMER)) return DefWindowProcW( hwnd, msg, wparam, lparam );

    IDispatcherQueue_AddRef( &queue->IDispatcherQueue_iface );
    if (msg == WM_QUEUE_WORK)
    {
        EnterCriticalSection( &queue->cs );
        queue->announced = FALSE;
        LeaveCriticalSection( &queue->cs );
        queue_run_one( queue, NORMAL );
    }
    else if (msg == WM_TIMER)
    {
        KillTimer( hwnd, LOW_TIMER );
        EnterCriticalSection( &queue->cs );
        queue->low_announced = FALSE;
        LeaveCriticalSection( &queue->cs );
        while (queue_run_one( queue, LOW ) && queue->window && !HIWORD( GetQueueStatus( QS_ALLINPUT ) )) ;
    }
    queue_check_end( queue );
    IDispatcherQueue_Release( &queue->IDispatcherQueue_iface );
    return 0;
}

static struct queue *impl_from_IDispatcherQueue( IDispatcherQueue *iface )
{
    return CONTAINING_RECORD( iface, struct queue, IDispatcherQueue_iface );
}

static HRESULT WINAPI queue_QueryInterface( IDispatcherQueue *iface, REFIID iid, void **out )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject )
            || IsEqualGUID( iid, &IID_IDispatcherQueue ))
        *out = &queue->IDispatcherQueue_iface;
    else if (IsEqualGUID( iid, &IID_IDispatcherQueue2 )) *out = &queue->IDispatcherQueue2_iface;
    else if (IsEqualGUID( iid, &IID_IWeakReferenceSource )) *out = &queue->weak.IWeakReferenceSource_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IDispatcherQueue_AddRef( iface );
    return S_OK;
}

static ULONG WINAPI queue_AddRef( IDispatcherQueue *iface )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );

    return weak_reference_strong_add_ref( &queue->weak );
}

static ULONG WINAPI queue_Release( IDispatcherQueue *iface )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );
    ULONG ref = weak_reference_strong_release( &queue->weak );
    struct work *work, *next;
    UINT i;

    if (ref) return ref;
    TRACE( "queue %p is freed.\n", queue );
    for (i = 0; i < LEVELS; i++)
        LIST_FOR_EACH_ENTRY_SAFE( work, next, &queue->work[i], struct work, entry )
        {
            list_remove( &work->entry );
            if (!work->handler) continue;           /* (timers hold the queue: there are none any more) */
            IDispatcherQueueHandler_Release( work->handler );
            free( work );
        }
    event_free( &queue->starting );
    event_free( &queue->completed );
    CloseHandle( queue->over );
    DeleteCriticalSection( &queue->cs );
    free( queue );
    return 0;
}

static HRESULT WINAPI queue_GetIids( IDispatcherQueue *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI queue_GetRuntimeClassName( IDispatcherQueue *iface, HSTRING *name )
{
    return class_name( RuntimeClass_Windows_System_DispatcherQueue, name );
}

static HRESULT WINAPI queue_GetTrustLevel( IDispatcherQueue *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT timer_create( struct queue *queue, IDispatcherQueueTimer **out );

static HRESULT WINAPI queue_CreateTimer( IDispatcherQueue *iface, IDispatcherQueueTimer **result )
{
    TRACE( "iface %p, result %p.\n", iface, result );

    if (!result) return E_POINTER;
    *result = NULL;
    return timer_create( impl_from_IDispatcherQueue( iface ), result );
}

static HRESULT WINAPI queue_TryEnqueueWithPriority( IDispatcherQueue *iface, DispatcherQueuePriority priority,
                                                    IDispatcherQueueHandler *handler, boolean *result )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );
    struct work *work;
    enum level level;

    TRACE( "iface %p, priority %d, handler %p, result %p.\n", iface, priority, handler, result );

    if (!result) return E_POINTER;
    *result = FALSE;
    if (!handler) return E_POINTER;
    switch (priority)
    {
    case DispatcherQueuePriority_High:   level = URGENT; break;
    case DispatcherQueuePriority_Normal: level = NORMAL; break;
    case DispatcherQueuePriority_Low:    level = LOW; break;
    default: return E_INVALIDARG;
    }

    if (!(work = calloc( 1, sizeof(*work) ))) return E_OUTOFMEMORY;
    IDispatcherQueueHandler_AddRef( (work->handler = handler) );
    EnterCriticalSection( &queue->cs );
    if (queue->state != OVER)
    {
        queue_put( queue, level, work );
        *result = TRUE;
    }
    LeaveCriticalSection( &queue->cs );
    if (!*result)
    {
        IDispatcherQueueHandler_Release( handler );
        free( work );
    }
    return S_OK;
}

static HRESULT WINAPI queue_TryEnqueue( IDispatcherQueue *iface, IDispatcherQueueHandler *handler, boolean *result )
{
    return queue_TryEnqueueWithPriority( iface, DispatcherQueuePriority_Normal, handler, result );
}

static HRESULT WINAPI queue_add_ShutdownStarting( IDispatcherQueue *iface,
        ITypedEventHandler_DispatcherQueue_DispatcherQueueShutdownStartingEventArgs *handler, EventRegistrationToken *token )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );

    TRACE( "iface %p, handler %p, token %p.\n", iface, handler, token );
    return event_add( queue, &queue->starting, handler, token );
}

static HRESULT WINAPI queue_remove_ShutdownStarting( IDispatcherQueue *iface, EventRegistrationToken token )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );

    TRACE( "iface %p, token %#I64x.\n", iface, token.value );
    return event_remove( queue, &queue->starting, token );
}

static HRESULT WINAPI queue_add_ShutdownCompleted( IDispatcherQueue *iface, ITypedEventHandler_DispatcherQueue_IInspectable *handler,
                                                   EventRegistrationToken *token )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );

    TRACE( "iface %p, handler %p, token %p.\n", iface, handler, token );
    return event_add( queue, &queue->completed, handler, token );
}

static HRESULT WINAPI queue_remove_ShutdownCompleted( IDispatcherQueue *iface, EventRegistrationToken token )
{
    struct queue *queue = impl_from_IDispatcherQueue( iface );

    TRACE( "iface %p, token %#I64x.\n", iface, token.value );
    return event_remove( queue, &queue->completed, token );
}

static const struct IDispatcherQueueVtbl queue_vtbl =
{
    queue_QueryInterface,
    queue_AddRef,
    queue_Release,
    /* IInspectable methods */
    queue_GetIids,
    queue_GetRuntimeClassName,
    queue_GetTrustLevel,
    /* IDispatcherQueue methods */
    queue_CreateTimer,
    queue_TryEnqueue,
    queue_TryEnqueueWithPriority,
    queue_add_ShutdownStarting,
    queue_remove_ShutdownStarting,
    queue_add_ShutdownCompleted,
    queue_remove_ShutdownCompleted,
};

DEFINE_IINSPECTABLE( queue2, IDispatcherQueue2, struct queue, IDispatcherQueue_iface )

static HRESULT WINAPI queue2_get_HasThreadAccess( IDispatcherQueue2 *iface, boolean *value )
{
    struct queue *queue = impl_from_IDispatcherQueue2( iface );

    if (!value) return E_POINTER;
    *value = queue->state != ABANDONED && queue->thread == GetCurrentThreadId();
    return S_OK;
}

static const struct IDispatcherQueue2Vtbl queue2_vtbl =
{
    queue2_QueryInterface,
    queue2_AddRef,
    queue2_Release,
    /* IInspectable methods */
    queue2_GetIids,
    queue2_GetRuntimeClassName,
    queue2_GetTrustLevel,
    /* IDispatcherQueue2 methods */
    queue2_get_HasThreadAccess,
};

/* a queue for this thread */
static HRESULT queue_create( BOOL own_thread, struct queue **out )
{
    WNDCLASSW class = { .lpfnWndProc = queue_proc, .lpszClassName = L"DispatcherQueue" };
    struct queue *queue;
    HMODULE module;
    UINT i;

    if (queue_tls == TLS_OUT_OF_INDEXES) return E_OUTOFMEMORY;
    if (TlsGetValue( queue_tls )) return RPC_E_WRONG_THREAD;
    if (!(queue = calloc( 1, sizeof(*queue) ))) return E_OUTOFMEMORY;

    /* a window's function must not go away */
    GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (const WCHAR *)queue_proc, &module );
    class.hInstance = module;
    RegisterClassW( &class );
    if (FAILED(weak_reference_source_init( &queue->weak, (IUnknown *)&queue->IDispatcherQueue_iface )))
    {
        free( queue );
        return E_OUTOFMEMORY;
    }
    if (!(queue->over = CreateEventW( NULL, TRUE, FALSE, NULL ))
            || !(queue->window = CreateWindowExW( 0, class.lpszClassName, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, 0, module, NULL )))
    {
        HRESULT hr = HRESULT_FROM_WIN32( GetLastError() );

        if (queue->over) CloseHandle( queue->over );
        weak_reference_strong_release( &queue->weak );
        free( queue );
        return hr;
    }
    queue->IDispatcherQueue_iface.lpVtbl = &queue_vtbl;
    queue->IDispatcherQueue2_iface.lpVtbl = &queue2_vtbl;
    weak_reference_strong_add_ref( &queue->weak );          /* the caller's and the thread's */
    InitializeCriticalSectionEx( &queue->cs, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO );
    queue->cs.DebugInfo->Spare[0] = (DWORD_PTR)( __FILE__ ": queue.cs" );
    queue->thread = GetCurrentThreadId();
    queue->own_thread = own_thread;
    queue->end.ends = TRUE;
    for (i = 0; i < LEVELS; i++) list_init( &queue->work[i] );
    list_init( &queue->starting );
    list_init( &queue->completed );
    SetWindowLongPtrW( queue->window, GWLP_USERDATA, (LONG_PTR)queue );
    TlsSetValue( queue_tls, queue );

    TRACE( "created queue %p.\n", queue );
    *out = queue;
    return S_OK;
}

/* ---- the end ---- */

struct starting_args
{
    IDispatcherQueueShutdownStartingEventArgs IDispatcherQueueShutdownStartingEventArgs_iface;
    LONG ref;
    struct queue *queue;
};

struct deferral
{
    IDeferral IDeferral_iface;
    IClosable IClosable_iface;
    LONG ref;
    LONG done;
    struct queue *queue;
};

static struct deferral *impl_from_IDeferral( IDeferral *iface )
{
    return CONTAINING_RECORD( iface, struct deferral, IDeferral_iface );
}

static HRESULT WINAPI deferral_QueryInterface( IDeferral *iface, REFIID iid, void **out )
{
    struct deferral *deferral = impl_from_IDeferral( iface );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject )
            || IsEqualGUID( iid, &IID_IDeferral ))
        *out = &deferral->IDeferral_iface;
    else if (IsEqualGUID( iid, &IID_IClosable )) *out = &deferral->IClosable_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    IDeferral_AddRef( iface );
    return S_OK;
}

static ULONG WINAPI deferral_AddRef( IDeferral *iface )
{
    struct deferral *deferral = impl_from_IDeferral( iface );

    return InterlockedIncrement( &deferral->ref );
}

static HRESULT WINAPI deferral_Complete( IDeferral *iface )
{
    struct deferral *deferral = impl_from_IDeferral( iface );
    struct queue *queue = deferral->queue;

    TRACE( "iface %p.\n", iface );

    if (InterlockedExchange( &deferral->done, TRUE )) return S_OK;
    EnterCriticalSection( &queue->cs );
    if (!--queue->deferrals && queue->window) PostMessageW( queue->window, WM_QUEUE_CHECK, 0, 0 );
    LeaveCriticalSection( &queue->cs );
    return S_OK;
}

static ULONG WINAPI deferral_Release( IDeferral *iface )
{
    struct deferral *deferral = impl_from_IDeferral( iface );
    ULONG ref = InterlockedDecrement( &deferral->ref );

    if (!ref)
    {
        deferral_Complete( iface );
        IDispatcherQueue_Release( &deferral->queue->IDispatcherQueue_iface );
        free( deferral );
    }
    return ref;
}

static HRESULT WINAPI deferral_GetIids( IDeferral *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI deferral_GetRuntimeClassName( IDeferral *iface, HSTRING *name )
{
    return class_name( RuntimeClass_Windows_Foundation_Deferral, name );
}

static HRESULT WINAPI deferral_GetTrustLevel( IDeferral *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static const struct IDeferralVtbl deferral_vtbl =
{
    deferral_QueryInterface,
    deferral_AddRef,
    deferral_Release,
    /* IInspectable methods */
    deferral_GetIids,
    deferral_GetRuntimeClassName,
    deferral_GetTrustLevel,
    /* IDeferral methods */
    deferral_Complete,
};

DEFINE_IINSPECTABLE( deferral_closable, IClosable, struct deferral, IDeferral_iface )

static HRESULT WINAPI deferral_closable_Close( IClosable *iface )
{
    struct deferral *deferral = impl_from_IClosable( iface );

    return IDeferral_Complete( &deferral->IDeferral_iface );
}

static const struct IClosableVtbl deferral_closable_vtbl =
{
    deferral_closable_QueryInterface,
    deferral_closable_AddRef,
    deferral_closable_Release,
    /* IInspectable methods */
    deferral_closable_GetIids,
    deferral_closable_GetRuntimeClassName,
    deferral_closable_GetTrustLevel,
    /* IClosable methods */
    deferral_closable_Close,
};

static struct starting_args *impl_from_IDispatcherQueueShutdownStartingEventArgs( IDispatcherQueueShutdownStartingEventArgs *iface )
{
    return CONTAINING_RECORD( iface, struct starting_args, IDispatcherQueueShutdownStartingEventArgs_iface );
}

static HRESULT WINAPI starting_args_QueryInterface( IDispatcherQueueShutdownStartingEventArgs *iface, REFIID iid, void **out )
{
    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject )
            || IsEqualGUID( iid, &IID_IDispatcherQueueShutdownStartingEventArgs ))
    {
        IDispatcherQueueShutdownStartingEventArgs_AddRef( iface );
        *out = iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI starting_args_AddRef( IDispatcherQueueShutdownStartingEventArgs *iface )
{
    struct starting_args *args = impl_from_IDispatcherQueueShutdownStartingEventArgs( iface );

    return InterlockedIncrement( &args->ref );
}

static ULONG WINAPI starting_args_Release( IDispatcherQueueShutdownStartingEventArgs *iface )
{
    struct starting_args *args = impl_from_IDispatcherQueueShutdownStartingEventArgs( iface );
    ULONG ref = InterlockedDecrement( &args->ref );

    if (!ref)
    {
        IDispatcherQueue_Release( &args->queue->IDispatcherQueue_iface );
        free( args );
    }
    return ref;
}

static HRESULT WINAPI starting_args_GetIids( IDispatcherQueueShutdownStartingEventArgs *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI starting_args_GetRuntimeClassName( IDispatcherQueueShutdownStartingEventArgs *iface, HSTRING *name )
{
    return class_name( RuntimeClass_Windows_System_DispatcherQueueShutdownStartingEventArgs, name );
}

static HRESULT WINAPI starting_args_GetTrustLevel( IDispatcherQueueShutdownStartingEventArgs *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI starting_args_GetDeferral( IDispatcherQueueShutdownStartingEventArgs *iface, IDeferral **result )
{
    struct starting_args *args = impl_from_IDispatcherQueueShutdownStartingEventArgs( iface );
    struct deferral *deferral;

    TRACE( "iface %p, result %p.\n", iface, result );

    if (!result) return E_POINTER;
    *result = NULL;
    if (!(deferral = calloc( 1, sizeof(*deferral) ))) return E_OUTOFMEMORY;
    deferral->IDeferral_iface.lpVtbl = &deferral_vtbl;
    deferral->IClosable_iface.lpVtbl = &deferral_closable_vtbl;
    deferral->ref = 1;
    IDispatcherQueue_AddRef( &(deferral->queue = args->queue)->IDispatcherQueue_iface );
    EnterCriticalSection( &args->queue->cs );
    args->queue->deferrals++;
    LeaveCriticalSection( &args->queue->cs );
    *result = &deferral->IDeferral_iface;
    return S_OK;
}

static const struct IDispatcherQueueShutdownStartingEventArgsVtbl starting_args_vtbl =
{
    starting_args_QueryInterface,
    starting_args_AddRef,
    starting_args_Release,
    /* IInspectable methods */
    starting_args_GetIids,
    starting_args_GetRuntimeClassName,
    starting_args_GetTrustLevel,
    /* IDispatcherQueueShutdownStartingEventArgs methods */
    starting_args_GetDeferral,
};

static void queue_begin_end( struct queue *queue )
{
    struct starting_args *args;

    TRACE( "queue %p.\n", queue );

    if ((args = calloc( 1, sizeof(*args) )))
    {
        args->IDispatcherQueueShutdownStartingEventArgs_iface.lpVtbl = &starting_args_vtbl;
        args->ref = 1;
        IDispatcherQueue_AddRef( &(args->queue = queue)->IDispatcherQueue_iface );
        event_raise( queue, &queue->starting, &queue->IDispatcherQueue_iface, &args->IDispatcherQueueShutdownStartingEventArgs_iface );
        IDispatcherQueueShutdownStartingEventArgs_Release( &args->IDispatcherQueueShutdownStartingEventArgs_iface );
    }
    EnterCriticalSection( &queue->cs );
    if (queue->state == ENDING) queue->state = DRAINING;
    LeaveCriticalSection( &queue->cs );
}

/* ---- timers ---- */

static struct timer *impl_from_IDispatcherQueueTimer( IDispatcherQueueTimer *iface )
{
    return CONTAINING_RECORD( iface, struct timer, IDispatcherQueueTimer_iface );
}

/* a reference, but only when there are others */
static BOOL timer_grab( struct timer *timer )
{
    IInspectable *timer_too;

    return IWeakReference_Resolve( timer->itself, &IID_IUnknown, &timer_too ) == S_OK && timer_too;
}

/* the queue's cs held */
static void timer_wind( struct timer *timer )
{
    INT64 left = timer->next - now_100ns();
    LARGE_INTEGER due;
    FILETIME time;

    due.QuadPart = -max( left, 1 );
    time.dwLowDateTime = due.LowPart;
    time.dwHighDateTime = due.HighPart;
    SetThreadpoolTimer( timer->clock, &time, 0, 0 );
}

static void CALLBACK timer_due( TP_CALLBACK_INSTANCE *instance, void *context, TP_TIMER *clock )
{
    struct timer *timer = context;
    struct queue *queue = timer->queue;

    EnterCriticalSection( &queue->cs );
    if (timer->running && !timer->waits && queue->state != OVER)
    {
        if (timer->next - now_100ns() > 10000) timer_wind( timer );         /* started anew meanwhile */
        else
        {
            timer->waits = TRUE;
            queue_put( queue, NORMAL, &timer->tick );
        }
    }
    LeaveCriticalSection( &queue->cs );
}

static void timer_tick( struct timer *timer )
{
    struct queue *queue = timer->queue;
    BOOL ticks;

    EnterCriticalSection( &queue->cs );
    if ((ticks = timer->running))
    {
        if (timer->repeating)
        {
            INT64 now = now_100ns();

            timer->next += max( timer->interval, 10000 );
            if (timer->next < now) timer->next = now;
            timer_wind( timer );
        }
        else timer->running = FALSE;
    }
    LeaveCriticalSection( &queue->cs );
    if (ticks) event_raise( queue, &timer->ticked, &timer->IDispatcherQueueTimer_iface, NULL );
}

/* the queue's cs held */
static void timer_stop( struct timer *timer )
{
    timer->running = FALSE;
    SetThreadpoolTimer( timer->clock, NULL, 0, 0 );
    if (!timer->waits) return;
    list_remove( &timer->tick.entry );
    timer->waits = FALSE;
}

static HRESULT WINAPI timer_QueryInterface( IDispatcherQueueTimer *iface, REFIID iid, void **out )
{
    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject )
            || IsEqualGUID( iid, &IID_IDispatcherQueueTimer ))
    {
        IDispatcherQueueTimer_AddRef( iface );
        *out = iface;
        return S_OK;
    }
    if (IsEqualGUID( iid, &IID_IWeakReferenceSource ))      /* MyOS (0305) */
    {
        IDispatcherQueueTimer_AddRef( iface );
        *out = &impl_from_IDispatcherQueueTimer( iface )->weak.IWeakReferenceSource_iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI timer_AddRef( IDispatcherQueueTimer *iface )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    return weak_reference_strong_add_ref( &timer->weak );
}

/* a timer nobody holds any more does not tick any more, as on Windows */
static ULONG WINAPI timer_Release( IDispatcherQueueTimer *iface )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );
    ULONG ref = weak_reference_strong_release( &timer->weak );
    struct queue *queue = timer->queue;

    if (ref) return ref;
    EnterCriticalSection( &queue->cs );
    timer_stop( timer );
    LeaveCriticalSection( &queue->cs );
    WaitForThreadpoolTimerCallbacks( timer->clock, TRUE );
    CloseThreadpoolTimer( timer->clock );
    event_free( &timer->ticked );
    IWeakReference_Release( timer->itself );
    free( timer );
    IDispatcherQueue_Release( &queue->IDispatcherQueue_iface );
    return 0;
}

static HRESULT WINAPI timer_GetIids( IDispatcherQueueTimer *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI timer_GetRuntimeClassName( IDispatcherQueueTimer *iface, HSTRING *name )
{
    return class_name( RuntimeClass_Windows_System_DispatcherQueueTimer, name );
}

static HRESULT WINAPI timer_GetTrustLevel( IDispatcherQueueTimer *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI timer_get_Interval( IDispatcherQueueTimer *iface, TimeSpan *value )
{
    if (!value) return E_POINTER;
    value->Duration = impl_from_IDispatcherQueueTimer( iface )->interval;
    return S_OK;
}

static HRESULT WINAPI timer_put_Interval( IDispatcherQueueTimer *iface, TimeSpan value )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    TRACE( "iface %p, value %I64d.\n", iface, value.Duration );

    if (value.Duration < 0) return E_INVALIDARG;
    EnterCriticalSection( &timer->queue->cs );
    timer->interval = value.Duration;
    LeaveCriticalSection( &timer->queue->cs );
    return S_OK;
}

static HRESULT WINAPI timer_get_IsRunning( IDispatcherQueueTimer *iface, boolean *value )
{
    if (!value) return E_POINTER;
    *value = impl_from_IDispatcherQueueTimer( iface )->running;
    return S_OK;
}

static HRESULT WINAPI timer_get_IsRepeating( IDispatcherQueueTimer *iface, boolean *value )
{
    if (!value) return E_POINTER;
    *value = impl_from_IDispatcherQueueTimer( iface )->repeating;
    return S_OK;
}

static HRESULT WINAPI timer_put_IsRepeating( IDispatcherQueueTimer *iface, boolean value )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    TRACE( "iface %p, value %d.\n", iface, value );

    EnterCriticalSection( &timer->queue->cs );
    timer->repeating = !!value;
    LeaveCriticalSection( &timer->queue->cs );
    return S_OK;
}

static HRESULT WINAPI timer_Start( IDispatcherQueueTimer *iface )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    TRACE( "iface %p.\n", iface );

    EnterCriticalSection( &timer->queue->cs );
    timer_stop( timer );
    timer->running = TRUE;
    timer->next = now_100ns() + timer->interval;
    timer_wind( timer );
    LeaveCriticalSection( &timer->queue->cs );
    return S_OK;
}

static HRESULT WINAPI timer_Stop( IDispatcherQueueTimer *iface )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    TRACE( "iface %p.\n", iface );

    EnterCriticalSection( &timer->queue->cs );
    timer_stop( timer );
    LeaveCriticalSection( &timer->queue->cs );
    return S_OK;
}

static HRESULT WINAPI timer_add_Tick( IDispatcherQueueTimer *iface, ITypedEventHandler_DispatcherQueueTimer_IInspectable *handler,
                                      EventRegistrationToken *token )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    TRACE( "iface %p, handler %p, token %p.\n", iface, handler, token );
    return event_add( timer->queue, &timer->ticked, handler, token );
}

static HRESULT WINAPI timer_remove_Tick( IDispatcherQueueTimer *iface, EventRegistrationToken token )
{
    struct timer *timer = impl_from_IDispatcherQueueTimer( iface );

    TRACE( "iface %p, token %#I64x.\n", iface, token.value );
    return event_remove( timer->queue, &timer->ticked, token );
}

static const struct IDispatcherQueueTimerVtbl timer_vtbl =
{
    timer_QueryInterface,
    timer_AddRef,
    timer_Release,
    /* IInspectable methods */
    timer_GetIids,
    timer_GetRuntimeClassName,
    timer_GetTrustLevel,
    /* IDispatcherQueueTimer methods */
    timer_get_Interval,
    timer_put_Interval,
    timer_get_IsRunning,
    timer_get_IsRepeating,
    timer_put_IsRepeating,
    timer_Start,
    timer_Stop,
    timer_add_Tick,
    timer_remove_Tick,
};

static HRESULT timer_create( struct queue *queue, IDispatcherQueueTimer **out )
{
    struct timer *timer;

    if (!(timer = calloc( 1, sizeof(*timer) ))) return E_OUTOFMEMORY;
    timer->IDispatcherQueueTimer_iface.lpVtbl = &timer_vtbl;
    if (FAILED(weak_reference_source_init( &timer->weak, (IUnknown *)&timer->IDispatcherQueueTimer_iface )))
    {
        free( timer );
        return E_OUTOFMEMORY;
    }
    IWeakReferenceSource_GetWeakReference( &timer->weak.IWeakReferenceSource_iface, &timer->itself );
    timer->repeating = TRUE;
    timer->tick.timer = timer;
    list_init( &timer->ticked );
    if (!(timer->clock = CreateThreadpoolTimer( timer_due, timer, NULL )))
    {
        weak_reference_strong_release( &timer->weak );
        IWeakReference_Release( timer->itself );
        free( timer );
        return HRESULT_FROM_WIN32( GetLastError() );
    }
    IDispatcherQueue_AddRef( &(timer->queue = queue)->IDispatcherQueue_iface );
    *out = &timer->IDispatcherQueueTimer_iface;
    return S_OK;
}

/* ---- the one who has made the queue ---- */

struct controller
{
    IDispatcherQueueController IDispatcherQueueController_iface;
    struct weak_reference_source weak;
    struct queue *queue;
};

static struct controller *impl_from_IDispatcherQueueController( IDispatcherQueueController *iface )
{
    return CONTAINING_RECORD( iface, struct controller, IDispatcherQueueController_iface );
}

static HRESULT WINAPI controller_QueryInterface( IDispatcherQueueController *iface, REFIID iid, void **out )
{
    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject )
            || IsEqualGUID( iid, &IID_IDispatcherQueueController ))
    {
        IDispatcherQueueController_AddRef( iface );
        *out = iface;
        return S_OK;
    }
    if (IsEqualGUID( iid, &IID_IWeakReferenceSource ))      /* MyOS (0305) */
    {
        IDispatcherQueueController_AddRef( iface );
        *out = &impl_from_IDispatcherQueueController( iface )->weak.IWeakReferenceSource_iface;
        return S_OK;
    }
    FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI controller_AddRef( IDispatcherQueueController *iface )
{
    struct controller *controller = impl_from_IDispatcherQueueController( iface );

    return weak_reference_strong_add_ref( &controller->weak );
}

static ULONG WINAPI controller_Release( IDispatcherQueueController *iface )
{
    struct controller *controller = impl_from_IDispatcherQueueController( iface );
    ULONG ref = weak_reference_strong_release( &controller->weak );

    if (!ref)
    {
        IDispatcherQueue_Release( &controller->queue->IDispatcherQueue_iface );     /* it stays the thread's */
        free( controller );
    }
    return ref;
}

static HRESULT WINAPI controller_GetIids( IDispatcherQueueController *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI controller_GetRuntimeClassName( IDispatcherQueueController *iface, HSTRING *name )
{
    return class_name( RuntimeClass_Windows_System_DispatcherQueueController, name );
}

static HRESULT WINAPI controller_GetTrustLevel( IDispatcherQueueController *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI controller_get_DispatcherQueue( IDispatcherQueueController *iface, IDispatcherQueue **value )
{
    struct controller *controller = impl_from_IDispatcherQueueController( iface );

    TRACE( "iface %p, value %p.\n", iface, value );

    if (!value) return E_POINTER;
    IDispatcherQueue_AddRef( (*value = &controller->queue->IDispatcherQueue_iface) );
    return S_OK;
}

static HRESULT queue_is_over( IUnknown *invoker, IUnknown *param, PROPVARIANT *result, BOOL called_async )
{
    struct queue *queue = impl_from_IDispatcherQueue( (IDispatcherQueue *)invoker );

    if (!called_async) return STATUS_PENDING;
    WaitForSingleObject( queue->over, INFINITE );
    return S_OK;
}

static HRESULT WINAPI controller_ShutdownQueueAsync( IDispatcherQueueController *iface, IAsyncAction **operation )
{
    struct controller *controller = impl_from_IDispatcherQueueController( iface );
    struct queue *queue = controller->queue;
    HRESULT hr;

    TRACE( "iface %p, operation %p.\n", iface, operation );

    if (!operation) return E_POINTER;
    *operation = NULL;
    EnterCriticalSection( &queue->cs );
    if (queue->state != RUNNING) hr = E_UNEXPECTED;
    else if (SUCCEEDED(hr = async_action_create( (IUnknown *)&queue->IDispatcherQueue_iface, queue_is_over, operation )))
    {
        queue->state = ENDING;
        queue_put( queue, URGENT, &queue->end );
    }
    LeaveCriticalSection( &queue->cs );
    return hr;
}

static const struct IDispatcherQueueControllerVtbl controller_vtbl =
{
    controller_QueryInterface,
    controller_AddRef,
    controller_Release,
    /* IInspectable methods */
    controller_GetIids,
    controller_GetRuntimeClassName,
    controller_GetTrustLevel,
    /* IDispatcherQueueController methods */
    controller_get_DispatcherQueue,
    controller_ShutdownQueueAsync,
};

static HRESULT controller_create( BOOL own_thread, IDispatcherQueueController **out )
{
    struct controller *controller;
    HRESULT hr;

    if (!(controller = calloc( 1, sizeof(*controller) ))) return E_OUTOFMEMORY;
    controller->IDispatcherQueueController_iface.lpVtbl = &controller_vtbl;
    if (FAILED(weak_reference_source_init( &controller->weak, (IUnknown *)&controller->IDispatcherQueueController_iface )))
    {
        free( controller );
        return E_OUTOFMEMORY;
    }
    if (FAILED(hr = queue_create( own_thread, &controller->queue )))
    {
        weak_reference_strong_release( &controller->weak );
        free( controller );
        return hr;
    }
    *out = &controller->IDispatcherQueueController_iface;
    return S_OK;
}

struct thread_start
{
    IDispatcherQueueController **out;
    HANDLE ready;
    HRESULT hr;
};

static DWORD WINAPI queue_thread( void *arg )
{
    struct thread_start *start = arg;
    BOOL made;
    MSG msg;

    CoInitializeEx( NULL, COINIT_APARTMENTTHREADED );
    made = SUCCEEDED(start->hr = controller_create( TRUE, start->out ));
    SetEvent( start->ready );
    while (made && GetMessageW( &msg, 0, 0, 0 ) > 0)
    {
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }
    CoUninitialize();
    return 0;
}

static HRESULT controller_create_with_thread( IDispatcherQueueController **out )
{
    struct thread_start start = { out, CreateEventW( NULL, TRUE, FALSE, NULL ), E_FAIL };
    HANDLE thread;

    if (!start.ready) return HRESULT_FROM_WIN32( GetLastError() );
    if ((thread = CreateThread( NULL, 0, queue_thread, &start, 0, NULL )))
    {
        WaitForSingleObject( start.ready, INFINITE );
        CloseHandle( thread );
    }
    else start.hr = HRESULT_FROM_WIN32( GetLastError() );
    CloseHandle( start.ready );
    return start.hr;
}

/***********************************************************************
 *           CreateDispatcherQueueController   (coremessaging.@)
 */
HRESULT WINAPI CreateDispatcherQueueController( DispatcherQueueOptions options, PDISPATCHERQUEUECONTROLLER *controller )
{
    TRACE( "size %lu, thread %d, apartment %d, controller %p.\n", options.dwSize, options.threadType, options.apartmentType, controller );

    if (!controller) return E_POINTER;
    if (options.dwSize != sizeof(options)) return E_INVALIDARG;
    if (options.threadType != DQTYPE_THREAD_DEDICATED && options.threadType != DQTYPE_THREAD_CURRENT) return E_INVALIDARG;
    if (options.threadType == DQTYPE_THREAD_DEDICATED && options.apartmentType != DQTAT_COM_ASTA && options.apartmentType != DQTAT_COM_STA)
        return E_INVALIDARG;
    *controller = NULL;
    if (options.threadType == DQTYPE_THREAD_DEDICATED) return controller_create_with_thread( controller );
    return controller_create( FALSE, controller );
}

/***********************************************************************
 *           GetDispatcherQueueForCurrentThread   (coremessaging.@)
 */
HRESULT WINAPI GetDispatcherQueueForCurrentThread( IDispatcherQueue **out )
{
    struct queue *queue = queue_tls == TLS_OUT_OF_INDEXES ? NULL : TlsGetValue( queue_tls );

    TRACE( "out %p, queue %p.\n", out, queue );

    if (!out) return E_POINTER;
    if ((*out = queue ? &queue->IDispatcherQueue_iface : NULL)) IDispatcherQueue_AddRef( *out );
    return S_OK;
}

/* ---- the classes ---- */

struct factory
{
    IActivationFactory IActivationFactory_iface;
    IDispatcherQueueControllerStatics IDispatcherQueueControllerStatics_iface;
    IDispatcherQueueStatics IDispatcherQueueStatics_iface;
    const WCHAR *name;
};

static struct factory *impl_from_IActivationFactory( IActivationFactory *iface )
{
    return CONTAINING_RECORD( iface, struct factory, IActivationFactory_iface );
}

static struct factory controller_factory, queue_factory;

static HRESULT WINAPI factory_QueryInterface( IActivationFactory *iface, REFIID iid, void **out )
{
    struct factory *factory = impl_from_IActivationFactory( iface );

    TRACE( "iface %p, iid %s, out %p.\n", iface, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &IID_IInspectable ) || IsEqualGUID( iid, &IID_IAgileObject )
            || IsEqualGUID( iid, &IID_IActivationFactory ))
        *out = &factory->IActivationFactory_iface;
    else if (factory == &controller_factory && IsEqualGUID( iid, &IID_IDispatcherQueueControllerStatics ))
        *out = &factory->IDispatcherQueueControllerStatics_iface;
    else if (factory == &queue_factory && IsEqualGUID( iid, &IID_IDispatcherQueueStatics ))
        *out = &factory->IDispatcherQueueStatics_iface;
    else
    {
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
        *out = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

static ULONG WINAPI factory_AddRef( IActivationFactory *iface )
{
    return 2;
}

static ULONG WINAPI factory_Release( IActivationFactory *iface )
{
    return 1;
}

static HRESULT WINAPI factory_GetIids( IActivationFactory *iface, ULONG *iid_count, IID **iids )
{
    FIXME( "iface %p, iid_count %p, iids %p stub!\n", iface, iid_count, iids );
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_GetRuntimeClassName( IActivationFactory *iface, HSTRING *name )
{
    return class_name( impl_from_IActivationFactory( iface )->name, name );
}

static HRESULT WINAPI factory_GetTrustLevel( IActivationFactory *iface, TrustLevel *trust_level )
{
    *trust_level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI factory_ActivateInstance( IActivationFactory *iface, IInspectable **instance )
{
    FIXME( "iface %p, instance %p stub!\n", iface, instance );
    return E_NOTIMPL;
}

static const struct IActivationFactoryVtbl factory_vtbl =
{
    factory_QueryInterface,
    factory_AddRef,
    factory_Release,
    /* IInspectable methods */
    factory_GetIids,
    factory_GetRuntimeClassName,
    factory_GetTrustLevel,
    /* IActivationFactory methods */
    factory_ActivateInstance,
};

DEFINE_IINSPECTABLE( controller_statics, IDispatcherQueueControllerStatics, struct factory, IActivationFactory_iface )

static HRESULT WINAPI controller_statics_CreateOnDedicatedThread( IDispatcherQueueControllerStatics *iface, IDispatcherQueueController **result )
{
    TRACE( "iface %p, result %p.\n", iface, result );

    if (!result) return E_POINTER;
    *result = NULL;
    return controller_create_with_thread( result );
}

static const struct IDispatcherQueueControllerStaticsVtbl controller_statics_vtbl =
{
    controller_statics_QueryInterface,
    controller_statics_AddRef,
    controller_statics_Release,
    /* IInspectable methods */
    controller_statics_GetIids,
    controller_statics_GetRuntimeClassName,
    controller_statics_GetTrustLevel,
    /* IDispatcherQueueControllerStatics methods */
    controller_statics_CreateOnDedicatedThread,
};

DEFINE_IINSPECTABLE( queue_statics, IDispatcherQueueStatics, struct factory, IActivationFactory_iface )

static HRESULT WINAPI queue_statics_GetForCurrentThread( IDispatcherQueueStatics *iface, IDispatcherQueue **result )
{
    return GetDispatcherQueueForCurrentThread( result );
}

static const struct IDispatcherQueueStaticsVtbl queue_statics_vtbl =
{
    queue_statics_QueryInterface,
    queue_statics_AddRef,
    queue_statics_Release,
    /* IInspectable methods */
    queue_statics_GetIids,
    queue_statics_GetRuntimeClassName,
    queue_statics_GetTrustLevel,
    /* IDispatcherQueueStatics methods */
    queue_statics_GetForCurrentThread,
};

static struct factory controller_factory =
{
    {&factory_vtbl},
    {&controller_statics_vtbl},
    {&queue_statics_vtbl},
    RuntimeClass_Windows_System_DispatcherQueueController,
};

static struct factory queue_factory =
{
    {&factory_vtbl},
    {&controller_statics_vtbl},
    {&queue_statics_vtbl},
    RuntimeClass_Windows_System_DispatcherQueue,
};

/***********************************************************************
 *           DllGetActivationFactory   (coremessaging.@)
 */
HRESULT WINAPI DllGetActivationFactory( HSTRING classid, IActivationFactory **factory )
{
    const WCHAR *name = WindowsGetStringRawBuffer( classid, NULL );

    TRACE( "classid %s, factory %p.\n", debugstr_hstring( classid ), factory );

    *factory = NULL;
    if (!wcscmp( name, controller_factory.name )) *factory = &controller_factory.IActivationFactory_iface;
    else if (!wcscmp( name, queue_factory.name )) *factory = &queue_factory.IActivationFactory_iface;
    return *factory ? S_OK : CLASS_E_CLASSNOTAVAILABLE;
}

/* ---- from DllMain ---- */

void queue_process_attach(void)
{
    queue_tls = TlsAlloc();
}

void queue_process_detach(void)
{
    if (queue_tls != TLS_OUT_OF_INDEXES) TlsFree( queue_tls );
}

/* the thread ends without having shut its queue down (its windows go with it) */
void queue_thread_detach(void)
{
    struct queue *queue = queue_tls == TLS_OUT_OF_INDEXES ? NULL : TlsGetValue( queue_tls );

    if (!queue) return;
    TlsSetValue( queue_tls, NULL );
    EnterCriticalSection( &queue->cs );
    queue->state = ABANDONED;
    queue->window = 0;
    LeaveCriticalSection( &queue->cs );
    SetEvent( queue->over );
    IDispatcherQueue_Release( &queue->IDispatcherQueue_iface );
}
