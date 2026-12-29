/* Sessions of the message service (CoreUICreate)
 *
 * Copyright 2026-2027 Christian Kassler, CAD-KAS Kassler Computersoftware GbR, for MyOS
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

/* A thread has one session.  In it there are ports with endpoints: a callback under a number, and a name in the
 * registrar under which others find the number.  Here all of it stays inside one program: that is enough for WinUI 3,
 * which only publishes an endpoint for Visual Studio's live view.  What is not there says so (ERR) with its name. */

#include <stdarg.h>
#include <stddef.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "objbase.h"
#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(messaging);

void queue_process_attach(void);         /* queue.c */
void queue_process_detach(void);
void queue_thread_detach(void);

#define CUI_E_NAME_TAKEN    ((HRESULT)0x87b20803)
#define CUI_E_NO_ENDPOINT   ((HRESULT)0x87b20806)
#define CUI_E_NO_MESSAGE    ((HRESULT)0x87b20808)
#define CUI_E_NOT_PUBLISHED ((HRESULT)0x87b20809)

static const GUID iid_session   = {0x4b2edab9,0x129b,0x4733,{0xbe,0x15,0x35,0x68,0x53,0xd5,0x5a,0xce}};
static const GUID iid_registrar = {0x37a94c05,0x1aa6,0x4cea,{0x90,0x49,0x08,0x3b,0xba,0x05,0x5c,0xec}};
static const GUID iid_port      = {0xfcd9d50d,0x0902,0x4a2d,{0xac,0x94,0xb9,0x5c,0x33,0x16,0xf6,0xa0}};
static const GUID iid_agile     = {0x94ea2b94,0xe9cc,0x49e0,{0xc0,0xff,0xee,0x64,0xca,0x8f,0x5b,0x90}};

typedef HRESULT (CALLBACK *endpoint_callback)( void *context, const void *data, INT size );

struct sender_info
{
    GUID  reserved;
    DWORD pid;
    DWORD tid;
    BYTE  local;
};

struct part                 /* an object of a session: itself, its registrar, its message info, a port */
{
    const void *const *vtbl;
    const GUID *iid;
    LONG ref;
    struct session *session;
};

struct session
{
    struct part itself, registrar, info;
    HWND window;            /* where its endpoints' messages arrive */
    const struct sender_info *sender;   /* of the message that is being handled */
};

struct endpoint
{
    struct list entry;
    UINT64 id;
    UINT64 target;          /* a number somebody found by name: the endpoint behind it */
    endpoint_callback callback;
    void *context;
    HWND window;
};

struct name
{
    struct list entry;
    UINT64 id;
    INT scope;
    WCHAR name[1];
};

struct arrival
{
    UINT64 id;
    struct sender_info sender;
    INT size;
    BYTE data[1];
};

static CRITICAL_SECTION lock;
static CRITICAL_SECTION_DEBUG lock_debug =
{
    0, 0, &lock, { &lock_debug.ProcessLocksList, &lock_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": lock") }
};
static CRITICAL_SECTION lock = { &lock_debug, -1, 0, 0, 0, 0 };

static struct list endpoints = LIST_INIT( endpoints );
static struct list names = LIST_INIT( names );
static UINT64 next_id = 0x10000;
static DWORD tls = TLS_OUT_OF_INDEXES;

static struct session *current_session(void)
{
    return tls == TLS_OUT_OF_INDEXES ? NULL : TlsGetValue( tls );
}

static struct endpoint *find_endpoint( UINT64 id, BOOL follow )
{
    struct endpoint *endpoint;

    LIST_FOR_EACH_ENTRY( endpoint, &endpoints, struct endpoint, entry )
        if (endpoint->id == id) return follow && endpoint->target ? find_endpoint( endpoint->target, FALSE ) : endpoint;
    return NULL;
}

static struct name *find_name( const WCHAR *name, INT scope )
{
    struct name *published;

    LIST_FOR_EACH_ENTRY( published, &names, struct name, entry )
        if ((scope < 0 || published->scope == scope) && !wcscmp( published->name, name )) return published;
    return NULL;
}

/* what all objects have in common */

static HRESULT WINAPI part_QueryInterface( struct part *part, REFIID iid, void **out )
{
    TRACE( "part %p, iid %s, out %p.\n", part, debugstr_guid( iid ), out );

    if (IsEqualGUID( iid, &IID_IUnknown ) || IsEqualGUID( iid, &iid_agile ) || IsEqualGUID( iid, part->iid ))
    {
        InterlockedIncrement( &part->ref );
        *out = part;
        return S_OK;
    }
    if (!IsEqualGUID( iid, &IID_IMarshal ) && !IsEqualGUID( iid, &IID_INoMarshal ))
        FIXME( "%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid( iid ) );
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI part_AddRef( struct part *part )
{
    return InterlockedIncrement( &part->ref );
}

static ULONG WINAPI port_Release( struct part *part )
{
    ULONG ref = InterlockedDecrement( &part->ref );

    if (!ref) free( part );
    return ref;
}

/* a session and its parts live as long as their thread */
static ULONG WINAPI part_Release( struct part *part )
{
    return InterlockedDecrement( &part->ref );
}

#define NOT_THERE(name) \
    static HRESULT WINAPI name( struct part *part ) { ERR( #name " is not there.\n" ); return E_NOTIMPL; }

/* IMessagePort */
NOT_THERE(port_get_ReceivesHighPriorityMessages)
NOT_THERE(port_set_ReceivesHighPriorityMessages)
NOT_THERE(port_AddListener)
NOT_THERE(port_RemoveListener)

static const void *const port_vtbl[] =
{
    part_QueryInterface,
    part_AddRef,
    port_Release,
    port_get_ReceivesHighPriorityMessages,
    port_set_ReceivesHighPriorityMessages,
    port_AddListener,
    port_RemoveListener,
};

/* IMessageInfo */
static HRESULT WINAPI info_get_CurrentSenderInfo( struct part *part, struct sender_info *sender )
{
    if (!part->session->sender) return CUI_E_NO_MESSAGE;
    *sender = *part->session->sender;
    return S_OK;
}

static const void *const info_vtbl[] =
{
    part_QueryInterface,
    part_AddRef,
    part_Release,
    info_get_CurrentSenderInfo,
};

/* IMessageRegistrar */
static HRESULT WINAPI registrar_FindProcessEndpointTimeout( struct part *part, const WCHAR *name, UINT pid, UINT timeout, UINT64 *id )
{
    struct endpoint *found = NULL;
    struct name *published;
    DWORD start = GetTickCount();

    TRACE( "part %p, name %s, pid %u, timeout %u, id %p.\n", part, debugstr_w( name ), pid, timeout, id );

    *id = 0;
    if (!name || !*name) return E_POINTER;
    if (pid && pid != GetCurrentProcessId())
    {
        ERR( "endpoints of other programs are not found: %s of %u\n", debugstr_w( name ), pid );
        return CUI_E_NOT_PUBLISHED;
    }
    for (;;)
    {
        EnterCriticalSection( &lock );
        if ((published = find_name( name, -1 )) && (found = calloc( 1, sizeof(*found) )))
        {
            found->id = next_id++;
            found->target = published->id;
            list_add_tail( &endpoints, &found->entry );
            *id = found->id;
        }
        LeaveCriticalSection( &lock );
        if (found) return S_OK;
        if (published) return E_OUTOFMEMORY;
        if (GetTickCount() - start >= timeout) return CUI_E_NOT_PUBLISHED;
        Sleep( 10 );
    }
}

static HRESULT WINAPI registrar_FindProcessEndpoint( struct part *part, const WCHAR *name, UINT pid, UINT64 *id )
{
    return registrar_FindProcessEndpointTimeout( part, name, pid, 0, id );
}

static HRESULT WINAPI registrar_FindEndpoint( struct part *part, const WCHAR *name, INT scope, UINT64 *id )
{
    return registrar_FindProcessEndpointTimeout( part, name, 0, 0, id );
}

static HRESULT WINAPI registrar_PublishEndpoint( struct part *part, const WCHAR *name, UINT64 id, INT scope )
{
    struct name *published;
    HRESULT hr = S_OK;

    TRACE( "part %p, name %s, id %#I64x, scope %d.\n", part, debugstr_w( name ), id, scope );

    if (!name || !*name) return E_POINTER;
    if (scope < 0 || scope > 2) return E_INVALIDARG;

    EnterCriticalSection( &lock );
    if (find_name( name, scope )) hr = CUI_E_NAME_TAKEN;
    else if (!find_endpoint( id, FALSE )) hr = CUI_E_NO_ENDPOINT;
    else if (!(published = malloc( offsetof( struct name, name[wcslen( name ) + 1] )))) hr = E_OUTOFMEMORY;
    else
    {
        published->id = id;
        published->scope = scope;
        wcscpy( published->name, name );
        list_add_tail( &names, &published->entry );
    }
    LeaveCriticalSection( &lock );
    return hr;
}

static HRESULT WINAPI registrar_RevokeEndpoint( struct part *part, const WCHAR *name, INT scope )
{
    struct name *published;

    TRACE( "part %p, name %s, scope %d.\n", part, debugstr_w( name ), scope );

    if (!name || !*name) return E_POINTER;
    EnterCriticalSection( &lock );
    if ((published = find_name( name, scope )))
    {
        list_remove( &published->entry );
        free( published );
    }
    LeaveCriticalSection( &lock );
    return published ? S_OK : CUI_E_NOT_PUBLISHED;
}

NOT_THERE(registrar_FindEndpointInfo)

static const void *const registrar_vtbl[] =
{
    part_QueryInterface,
    part_AddRef,
    part_Release,
    registrar_FindEndpoint,
    registrar_FindProcessEndpoint,
    registrar_PublishEndpoint,
    registrar_RevokeEndpoint,
    registrar_FindEndpointInfo,
    registrar_FindProcessEndpointTimeout,
};

/* IMessageSession */
static LRESULT CALLBACK session_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct arrival *arrival = (struct arrival *)lparam;
    struct session *session = current_session();
    const struct sender_info *before;
    endpoint_callback callback = NULL;
    struct endpoint *endpoint;
    void *context = NULL;

    if (msg != WM_USER || !arrival) return DefWindowProcW( hwnd, msg, wparam, lparam );

    EnterCriticalSection( &lock );
    if ((endpoint = find_endpoint( arrival->id, TRUE )))
    {
        callback = endpoint->callback;
        context = endpoint->context;
    }
    LeaveCriticalSection( &lock );
    if (callback && session)
    {
        before = session->sender;
        session->sender = &arrival->sender;
        callback( context, arrival->data, arrival->size );
        session->sender = before;
    }
    free( arrival );
    return 0;
}

static HWND session_window( struct session *session )
{
    static const WCHAR class_name[] = L"CoreUIMessageSession";
    WNDCLASSW class = { .lpfnWndProc = session_proc, .hInstance = GetModuleHandleW( L"coremessaging.dll" ), .lpszClassName = class_name };

    if (!session->window)
    {
        RegisterClassW( &class );
        session->window = CreateWindowW( class_name, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, 0, class.hInstance, NULL );
    }
    return session->window;
}

static HRESULT WINAPI session_get_MessageRegistrar( struct part *part, struct part **out )
{
    *out = &part->session->registrar;
    part_AddRef( *out );
    return S_OK;
}

static HRESULT WINAPI session_get_MessageInfo( struct part *part, struct part **out )
{
    *out = &part->session->info;
    part_AddRef( *out );
    return S_OK;
}

static HRESULT WINAPI session_CreatePort( struct part *part, void *descriptor, struct part **out )
{
    struct part *port;

    TRACE( "part %p, descriptor %p, out %p.\n", part, descriptor, out );

    if (!(port = calloc( 1, sizeof(*port) ))) return E_OUTOFMEMORY;
    port->vtbl = port_vtbl;
    port->iid = &iid_port;
    port->ref = 1;
    port->session = part->session;
    *out = port;
    return S_OK;
}

static HRESULT WINAPI session_CreateEndpoint( struct part *part, endpoint_callback callback, void *context, struct part *port, UINT64 *id )
{
    struct endpoint *endpoint;
    HWND window;

    TRACE( "part %p, callback %p, context %p, port %p, id %p.\n", part, callback, context, port, id );

    *id = 0;
    if (!callback) return E_POINTER;
    if (!(window = session_window( part->session ))) return HRESULT_FROM_WIN32( GetLastError() );
    if (!(endpoint = calloc( 1, sizeof(*endpoint) ))) return E_OUTOFMEMORY;
    endpoint->callback = callback;
    endpoint->context = context;
    endpoint->window = window;
    EnterCriticalSection( &lock );
    *id = endpoint->id = next_id++;
    list_add_tail( &endpoints, &endpoint->entry );
    LeaveCriticalSection( &lock );
    return S_OK;
}

static HRESULT WINAPI session_CloseEndpoint( struct part *part, UINT64 id )
{
    struct endpoint *endpoint;
    struct name *published, *next;

    TRACE( "part %p, id %#I64x.\n", part, id );

    EnterCriticalSection( &lock );
    if ((endpoint = find_endpoint( id, FALSE )))
    {
        LIST_FOR_EACH_ENTRY_SAFE( published, next, &names, struct name, entry )
        {
            if (published->id != id) continue;
            list_remove( &published->entry );
            free( published );
        }
        list_remove( &endpoint->entry );
        free( endpoint );
    }
    LeaveCriticalSection( &lock );
    return endpoint ? S_OK : CUI_E_NO_ENDPOINT;
}

static HRESULT WINAPI session_Send( struct part *part, UINT64 id, const void *data, UINT size )
{
    struct endpoint *endpoint;
    struct arrival *arrival;
    HWND window = NULL;

    TRACE( "part %p, id %#I64x, data %p, size %u.\n", part, id, data, size );

    EnterCriticalSection( &lock );
    if ((endpoint = find_endpoint( id, TRUE ))) window = endpoint->window;
    LeaveCriticalSection( &lock );
    if (!window) return CUI_E_NO_ENDPOINT;
    if (!(arrival = calloc( 1, offsetof( struct arrival, data[size + 1] )))) return E_OUTOFMEMORY;
    arrival->id = id;
    arrival->sender.pid = GetCurrentProcessId();
    arrival->sender.tid = GetCurrentThreadId();
    arrival->sender.local = 1;
    arrival->size = size;
    memcpy( arrival->data, data, size );
    if (PostMessageW( window, WM_USER, 0, (LPARAM)arrival )) return S_OK;
    free( arrival );
    return CUI_E_NO_ENDPOINT;
}

NOT_THERE(session_get_MessageLoopExtensions)
NOT_THERE(session_slot_6)
NOT_THERE(session_slot_7)
NOT_THERE(session_OpenPort)
NOT_THERE(session_OpenPortByName)
NOT_THERE(session_CreateGroup)
NOT_THERE(session_CreateGroupWithPriority)
NOT_THERE(session_CreateEndpointWithHandler)
NOT_THERE(session_OpenEndpointWithRoutingInfo)
NOT_THERE(session_GetMessagePort)
NOT_THERE(session_GetEndpointInfo)
NOT_THERE(session_CreateTimer)
NOT_THERE(session_DeferInvoke)
NOT_THERE(session_CloseEndpointWithHandler)
NOT_THERE(session_SendWithPriority)
NOT_THERE(session_SendInPlace)
NOT_THERE(session_SendInPlaceWithPriority)
NOT_THERE(session_CancelSendInPlace)
NOT_THERE(session_DisconnectClient)
NOT_THERE(session_DisconnectClientByIds)
NOT_THERE(session_Run)
NOT_THERE(session_Exit)
NOT_THERE(session_RegisterDispatchCallback)
NOT_THERE(session_RegisterDispatchCallbackWithPriority)
NOT_THERE(session_UnregisterDispatchCallback)
NOT_THERE(session_RegisterWait)
NOT_THERE(session_UnregisterWait)
NOT_THERE(session_ImpersonateClient)
NOT_THERE(session_JoinConversationAsServer)
NOT_THERE(session_JoinConversationAsServerWithSecurity)
NOT_THERE(session_JoinConversationAsClient)
NOT_THERE(session_JoinConversationAsManualClient)
NOT_THERE(session_ImpersonateCaller)
NOT_THERE(session_JoinConversationAsEagerClient)

static const void *const session_vtbl[] =
{
    part_QueryInterface,
    part_AddRef,
    part_Release,
    session_get_MessageRegistrar,
    session_get_MessageInfo,
    session_get_MessageLoopExtensions,
    session_slot_6,
    session_slot_7,
    session_CreatePort,
    session_OpenPort,
    session_OpenPortByName,
    session_CreateGroup,
    session_CreateGroupWithPriority,
    session_CreateEndpoint,
    session_CreateEndpointWithHandler,
    session_OpenEndpointWithRoutingInfo,
    session_GetMessagePort,
    session_GetEndpointInfo,
    session_CreateTimer,
    session_DeferInvoke,
    session_CloseEndpointWithHandler,
    session_CloseEndpoint,
    session_SendWithPriority,
    session_Send,
    session_SendInPlace,
    session_SendInPlaceWithPriority,
    session_CancelSendInPlace,
    session_DisconnectClient,
    session_DisconnectClientByIds,
    session_Run,
    session_Exit,
    session_RegisterDispatchCallback,
    session_RegisterDispatchCallbackWithPriority,
    session_UnregisterDispatchCallback,
    session_RegisterWait,
    session_UnregisterWait,
    session_ImpersonateClient,
    session_JoinConversationAsServer,
    session_JoinConversationAsServerWithSecurity,
    session_JoinConversationAsClient,
    session_JoinConversationAsManualClient,
    session_ImpersonateCaller,
    session_JoinConversationAsEagerClient,
};

/***********************************************************************
 *           CoreUICreate   (coremessaging.@)
 */
HRESULT WINAPI CoreUICreate( void **out )
{
    struct session *session = current_session();

    TRACE( "out %p.\n", out );

    if (!out) return E_POINTER;
    *out = NULL;
    if (tls == TLS_OUT_OF_INDEXES) return E_OUTOFMEMORY;
    if (!session)
    {
        if (!(session = calloc( 1, sizeof(*session) ))) return E_OUTOFMEMORY;
        session->itself.vtbl = session_vtbl;
        session->itself.iid = &iid_session;
        session->registrar.vtbl = registrar_vtbl;
        session->registrar.iid = &iid_registrar;
        session->info.vtbl = info_vtbl;
        session->info.iid = &IID_IUnknown;
        session->itself.session = session->registrar.session = session->info.session = session;
        TlsSetValue( tls, session );
    }
    part_AddRef( &session->itself );
    *out = &session->itself;
    return S_OK;
}

/* a thread ends: its endpoints are gone, too.  The session itself stays, somebody may still hold it. */
static void thread_detach(void)
{
    struct session *session = current_session();
    struct endpoint *endpoint, *next;

    if (!session || !session->window) return;
    EnterCriticalSection( &lock );
    LIST_FOR_EACH_ENTRY_SAFE( endpoint, next, &endpoints, struct endpoint, entry )
    {
        if (endpoint->window != session->window) continue;
        list_remove( &endpoint->entry );
        free( endpoint );
    }
    LeaveCriticalSection( &lock );
}

BOOL WINAPI DllMain( HINSTANCE instance, DWORD reason, void *reserved )
{
    switch (reason)
    {
    case DLL_PROCESS_ATTACH:
        tls = TlsAlloc();
        queue_process_attach();
        break;
    case DLL_THREAD_DETACH:
        thread_detach();
        queue_thread_detach();
        break;
    case DLL_PROCESS_DETACH:
        if (reserved) break;
        if (tls != TLS_OUT_OF_INDEXES) TlsFree( tls );
        queue_process_detach();
        break;
    }
    return TRUE;
}
