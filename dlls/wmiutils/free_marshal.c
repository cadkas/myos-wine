#include <stdarg.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "objbase.h"
#include "wbemcli.h"
#include "wmiutils.h"

#include "wmiutils_private.h"

/*
 * MyOS (0301): the objects of WMI belong to no apartment - on Windows they carry the free-threaded marshaler.  .NET makes them in a thread without
 * windows and uses them in one with windows (System.Management); without this it asked for a proxy of IWbemPath, and there is none.
 */
struct free_marshal
{
    IMarshal  IMarshal_iface;
    LONG      refs;
    IUnknown *object;
    IMarshal *inner;
};

static inline struct free_marshal *impl_from_IMarshal( IMarshal *iface )
{
    return CONTAINING_RECORD( iface, struct free_marshal, IMarshal_iface );
}

static HRESULT WINAPI free_marshal_QueryInterface( IMarshal *iface, REFIID riid, void **obj )
{
    if (IsEqualGUID( riid, &IID_IMarshal ))
    {
        *obj = iface;
        IMarshal_AddRef( iface );
        return S_OK;
    }
    return IUnknown_QueryInterface( impl_from_IMarshal( iface )->object, riid, obj );
}

static ULONG WINAPI free_marshal_AddRef( IMarshal *iface )
{
    return InterlockedIncrement( &impl_from_IMarshal( iface )->refs );
}

static ULONG WINAPI free_marshal_Release( IMarshal *iface )
{
    struct free_marshal *marshal = impl_from_IMarshal( iface );
    LONG refs = InterlockedDecrement( &marshal->refs );

    if (!refs)
    {
        IUnknown_Release( marshal->object );
        IMarshal_Release( marshal->inner );
        free( marshal );
    }
    return refs;
}

static HRESULT WINAPI free_marshal_GetUnmarshalClass( IMarshal *iface, REFIID riid, void *pv, DWORD context, void *pv_context, DWORD flags, CLSID *clsid )
{
    return IMarshal_GetUnmarshalClass( impl_from_IMarshal( iface )->inner, riid, pv, context, pv_context, flags, clsid );
}

static HRESULT WINAPI free_marshal_GetMarshalSizeMax( IMarshal *iface, REFIID riid, void *pv, DWORD context, void *pv_context, DWORD flags, DWORD *size )
{
    return IMarshal_GetMarshalSizeMax( impl_from_IMarshal( iface )->inner, riid, pv, context, pv_context, flags, size );
}

static HRESULT WINAPI free_marshal_MarshalInterface( IMarshal *iface, IStream *stream, REFIID riid, void *pv, DWORD context, void *pv_context, DWORD flags )
{
    return IMarshal_MarshalInterface( impl_from_IMarshal( iface )->inner, stream, riid, pv, context, pv_context, flags );
}

static HRESULT WINAPI free_marshal_UnmarshalInterface( IMarshal *iface, IStream *stream, REFIID riid, void **obj )
{
    return IMarshal_UnmarshalInterface( impl_from_IMarshal( iface )->inner, stream, riid, obj );
}

static HRESULT WINAPI free_marshal_ReleaseMarshalData( IMarshal *iface, IStream *stream )
{
    return IMarshal_ReleaseMarshalData( impl_from_IMarshal( iface )->inner, stream );
}

static HRESULT WINAPI free_marshal_DisconnectObject( IMarshal *iface, DWORD reserved )
{
    return IMarshal_DisconnectObject( impl_from_IMarshal( iface )->inner, reserved );
}

static const IMarshalVtbl free_marshal_vtbl =
{
    free_marshal_QueryInterface,
    free_marshal_AddRef,
    free_marshal_Release,
    free_marshal_GetUnmarshalClass,
    free_marshal_GetMarshalSizeMax,
    free_marshal_MarshalInterface,
    free_marshal_UnmarshalInterface,
    free_marshal_ReleaseMarshalData,
    free_marshal_DisconnectObject
};

HRESULT create_free_marshal( IUnknown *object, void **obj )
{
    struct free_marshal *marshal;
    IUnknown *inner;
    HRESULT hr;

    *obj = NULL;
    if (!(marshal = calloc( 1, sizeof(*marshal) ))) return E_OUTOFMEMORY;
    if (SUCCEEDED(hr = CoCreateFreeThreadedMarshaler( NULL, &inner )))
    {
        hr = IUnknown_QueryInterface( inner, &IID_IMarshal, (void **)&marshal->inner );
        IUnknown_Release( inner );
    }
    if (FAILED(hr))
    {
        free( marshal );
        return hr;
    }
    marshal->IMarshal_iface.lpVtbl = &free_marshal_vtbl;
    marshal->refs = 1;
    marshal->object = object;
    IUnknown_AddRef( object );
    *obj = &marshal->IMarshal_iface;
    return S_OK;
}
