/*
 * The objects of the Windows Runtime around a DXGI device and a DXGI surface
 *
 * Copyright 2026 Christian Kassler, CAD-KAS Kassler Computersoftware GbR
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

/* Behaviour as measured on Windows 11: build/apptest/apps/d3dwinrt.cpp in the MyOS tree. */

#define COBJMACROS
#include "d3d11_private.h"
#include "initguid.h"
#include "roapi.h"
#include "winstring.h"
#include "weakreference.h"
#define WIDL_using_Windows_Foundation
#include "windows.foundation.h"
#define WIDL_using_Windows_Graphics_DirectX_Direct3D11
#include "windows.graphics.directx.direct3d11.h"

WINE_DEFAULT_DEBUG_CHANNEL(d3d11);

DEFINE_GUID(IID_bridge_device,   0xa37624ab, 0x8d5f, 0x4650, 0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70);
DEFINE_GUID(IID_bridge_surface,  0x0bf4a146, 0x13c1, 0x4694, 0xbe, 0xe3, 0x7a, 0xbf, 0x15, 0xea, 0xf5, 0x86);
DEFINE_GUID(IID_bridge_access,   0xa9b3d012, 0x3df2, 0x4ee3, 0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1);
DEFINE_GUID(IID_bridge_closable, 0x30d5a829, 0x7fa4, 0x4026, 0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e);
DEFINE_GUID(IID_bridge_weak_src, 0x00000038, 0x0000, 0x0000, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
DEFINE_GUID(IID_bridge_weak_ref, 0x00000037, 0x0000, 0x0000, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);

#ifndef RO_E_CLOSED
#define RO_E_CLOSED ((HRESULT)0x80000013)
#endif

/* IDirect3DDxgiInterfaceAccess: a classic interface */
struct bridge_access;
struct bridge_access_vtbl
{
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(struct bridge_access *iface, REFIID iid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(struct bridge_access *iface);
    ULONG (STDMETHODCALLTYPE *Release)(struct bridge_access *iface);
    HRESULT (STDMETHODCALLTYPE *GetInterface)(struct bridge_access *iface, REFIID iid, void **out);
};
struct bridge_access
{
    const struct bridge_access_vtbl *vtbl;
};

/* lives as long as somebody holds the object or a weak reference to it */
struct bridge_life
{
    IWeakReference IWeakReference_iface;
    LONG refcount;          /* weak references, plus one of the object itself */
    LONG strong;            /* the references of the object */
    IInspectable *object;
};

struct bridge
{
    union
    {
        IInspectable inspectable;
        IDirect3DDevice device;
        IDirect3DSurface surface;
    } u;
    struct bridge_access access_iface;
    IClosable IClosable_iface;
    IWeakReferenceSource IWeakReferenceSource_iface;
    struct bridge_life *life;
    IUnknown *marshal;
    SRWLOCK lock;
    IUnknown *inner;        /* the IDXGIDevice or IDXGISurface; NULL: closed */
    BOOL is_surface;
};

static inline struct bridge *impl_from_inspectable(void *iface)
{
    return CONTAINING_RECORD(iface, struct bridge, u);
}

/* the DXGI object with a reference of its own, NULL when this one is closed */
static IUnknown *bridge_get_inner(struct bridge *bridge)
{
    IUnknown *inner;

    AcquireSRWLockShared(&bridge->lock);
    if ((inner = bridge->inner)) IUnknown_AddRef(inner);
    ReleaseSRWLockShared(&bridge->lock);
    return inner;
}

static void bridge_close(struct bridge *bridge)
{
    IUnknown *inner;

    AcquireSRWLockExclusive(&bridge->lock);
    inner = bridge->inner;
    bridge->inner = NULL;
    ReleaseSRWLockExclusive(&bridge->lock);
    if (inner) IUnknown_Release(inner);
}

/* ---- weak references ---- */

static inline struct bridge_life *impl_from_IWeakReference(IWeakReference *iface)
{
    return CONTAINING_RECORD(iface, struct bridge_life, IWeakReference_iface);
}

static HRESULT STDMETHODCALLTYPE weak_reference_QueryInterface(IWeakReference *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IAgileObject) || IsEqualGUID(iid, &IID_bridge_weak_ref))
    {
        IWeakReference_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE weak_reference_AddRef(IWeakReference *iface)
{
    return InterlockedIncrement(&impl_from_IWeakReference(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE weak_reference_Release(IWeakReference *iface)
{
    struct bridge_life *life = impl_from_IWeakReference(iface);
    ULONG refcount = InterlockedDecrement(&life->refcount);

    if (!refcount) free(life);
    return refcount;
}

static HRESULT STDMETHODCALLTYPE weak_reference_Resolve(IWeakReference *iface, REFIID iid, IInspectable **out)
{
    struct bridge_life *life = impl_from_IWeakReference(iface);
    LONG strong = life->strong, old;
    HRESULT hr;

    *out = NULL;
    for (;;)
    {
        if (!strong) return S_OK;       /* it is gone */
        if ((old = InterlockedCompareExchange(&life->strong, strong + 1, strong)) == strong) break;
        strong = old;
    }
    hr = IInspectable_QueryInterface(life->object, iid, (void **)out);
    IInspectable_Release(life->object);
    return hr;
}

static const IWeakReferenceVtbl weak_reference_vtbl =
{
    weak_reference_QueryInterface,
    weak_reference_AddRef,
    weak_reference_Release,
    weak_reference_Resolve,
};

/* ---- the object itself; IDirect3DDevice and IDirect3DSurface begin alike ---- */

static HRESULT STDMETHODCALLTYPE bridge_QueryInterface(void *iface, REFIID iid, void **out)
{
    struct bridge *bridge = impl_from_inspectable(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (!out) return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IInspectable) || IsEqualGUID(iid, &IID_IAgileObject)
            || IsEqualGUID(iid, bridge->is_surface ? &IID_bridge_surface : &IID_bridge_device))
        *out = &bridge->u;
    else if (IsEqualGUID(iid, &IID_bridge_access))
        *out = &bridge->access_iface;
    else if (IsEqualGUID(iid, &IID_bridge_closable))
        *out = &bridge->IClosable_iface;
    else if (IsEqualGUID(iid, &IID_bridge_weak_src))
        *out = &bridge->IWeakReferenceSource_iface;
    else if (IsEqualGUID(iid, &IID_IMarshal))
        return IUnknown_QueryInterface(bridge->marshal, iid, out);
    else
    {
        WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&bridge->life->strong);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE bridge_AddRef(void *iface)
{
    return InterlockedIncrement(&impl_from_inspectable(iface)->life->strong);
}

static ULONG STDMETHODCALLTYPE bridge_Release(void *iface)
{
    struct bridge *bridge = impl_from_inspectable(iface);
    ULONG refcount = InterlockedDecrement(&bridge->life->strong);

    TRACE("%p, refcount %lu.\n", bridge, refcount);
    if (!refcount)
    {
        bridge_close(bridge);
        IUnknown_Release(bridge->marshal);
        IWeakReference_Release(&bridge->life->IWeakReference_iface);
        free(bridge);
    }
    return refcount;
}

static HRESULT STDMETHODCALLTYPE bridge_GetIids(void *iface, ULONG *count, IID **iids)
{
    struct bridge *bridge = impl_from_inspectable(iface);

    if (!(*iids = CoTaskMemAlloc(3 * sizeof(**iids))))
    {
        *count = 0;
        return E_OUTOFMEMORY;
    }
    (*iids)[0] = bridge->is_surface ? IID_bridge_surface : IID_bridge_device;
    (*iids)[1] = IID_bridge_weak_src;
    (*iids)[2] = IID_bridge_closable;
    *count = 3;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE bridge_GetRuntimeClassName(void *iface, HSTRING *name)
{
    static const WCHAR device[] = L"Windows.Graphics.DirectX.Direct3D11.IDirect3DDevice";
    static const WCHAR surface[] = L"Windows.Graphics.DirectX.Direct3D11.IDirect3DSurface";

    if (impl_from_inspectable(iface)->is_surface) return WindowsCreateString(surface, ARRAY_SIZE(surface) - 1, name);
    return WindowsCreateString(device, ARRAY_SIZE(device) - 1, name);
}

static HRESULT STDMETHODCALLTYPE bridge_GetTrustLevel(void *iface, TrustLevel *level)
{
    *level = BaseTrust;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE bridge_device_Trim(IDirect3DDevice *iface)
{
    IUnknown *inner = bridge_get_inner(impl_from_inspectable(iface));
    IDXGIDevice3 *device;

    TRACE("iface %p.\n", iface);

    if (!inner) return RO_E_CLOSED;
    if (SUCCEEDED(IUnknown_QueryInterface(inner, &IID_IDXGIDevice3, (void **)&device)))
    {
        IDXGIDevice3_Trim(device);
        IDXGIDevice3_Release(device);
    }
    IUnknown_Release(inner);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE bridge_surface_get_Description(IDirect3DSurface *iface, Direct3DSurfaceDescription *desc)
{
    IUnknown *inner = bridge_get_inner(impl_from_inspectable(iface));
    DXGI_SURFACE_DESC surface_desc;
    HRESULT hr;

    TRACE("iface %p, desc %p.\n", iface, desc);

    if (!inner) return RO_E_CLOSED;
    if (SUCCEEDED(hr = IDXGISurface_GetDesc((IDXGISurface *)inner, &surface_desc)))
    {
        desc->Width = surface_desc.Width;
        desc->Height = surface_desc.Height;
        desc->Format = (int)surface_desc.Format;
        desc->MultisampleDescription.Count = surface_desc.SampleDesc.Count;
        desc->MultisampleDescription.Quality = surface_desc.SampleDesc.Quality;
    }
    IUnknown_Release(inner);
    return hr;
}

static const IDirect3DDeviceVtbl bridge_device_vtbl =
{
    (void *)bridge_QueryInterface,
    (void *)bridge_AddRef,
    (void *)bridge_Release,
    (void *)bridge_GetIids,
    (void *)bridge_GetRuntimeClassName,
    (void *)bridge_GetTrustLevel,
    bridge_device_Trim,
};

static const IDirect3DSurfaceVtbl bridge_surface_vtbl =
{
    (void *)bridge_QueryInterface,
    (void *)bridge_AddRef,
    (void *)bridge_Release,
    (void *)bridge_GetIids,
    (void *)bridge_GetRuntimeClassName,
    (void *)bridge_GetTrustLevel,
    bridge_surface_get_Description,
};

/* ---- IDirect3DDxgiInterfaceAccess ---- */

static inline struct bridge *impl_from_access(struct bridge_access *iface)
{
    return CONTAINING_RECORD(iface, struct bridge, access_iface);
}

static HRESULT STDMETHODCALLTYPE bridge_access_QueryInterface(struct bridge_access *iface, REFIID iid, void **out)
{
    return bridge_QueryInterface(&impl_from_access(iface)->u, iid, out);
}

static ULONG STDMETHODCALLTYPE bridge_access_AddRef(struct bridge_access *iface)
{
    return bridge_AddRef(&impl_from_access(iface)->u);
}

static ULONG STDMETHODCALLTYPE bridge_access_Release(struct bridge_access *iface)
{
    return bridge_Release(&impl_from_access(iface)->u);
}

static HRESULT STDMETHODCALLTYPE bridge_access_GetInterface(struct bridge_access *iface, REFIID iid, void **out)
{
    IUnknown *inner = bridge_get_inner(impl_from_access(iface));
    HRESULT hr;

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (!inner) return RO_E_CLOSED;
    hr = IUnknown_QueryInterface(inner, iid, out);
    IUnknown_Release(inner);
    return hr;
}

static const struct bridge_access_vtbl bridge_access_vtbl =
{
    bridge_access_QueryInterface,
    bridge_access_AddRef,
    bridge_access_Release,
    bridge_access_GetInterface,
};

/* ---- IClosable ---- */

static inline struct bridge *impl_from_IClosable(IClosable *iface)
{
    return CONTAINING_RECORD(iface, struct bridge, IClosable_iface);
}

static HRESULT STDMETHODCALLTYPE bridge_closable_QueryInterface(IClosable *iface, REFIID iid, void **out)
{
    return bridge_QueryInterface(&impl_from_IClosable(iface)->u, iid, out);
}

static ULONG STDMETHODCALLTYPE bridge_closable_AddRef(IClosable *iface)
{
    return bridge_AddRef(&impl_from_IClosable(iface)->u);
}

static ULONG STDMETHODCALLTYPE bridge_closable_Release(IClosable *iface)
{
    return bridge_Release(&impl_from_IClosable(iface)->u);
}

static HRESULT STDMETHODCALLTYPE bridge_closable_GetIids(IClosable *iface, ULONG *count, IID **iids)
{
    return bridge_GetIids(&impl_from_IClosable(iface)->u, count, iids);
}

static HRESULT STDMETHODCALLTYPE bridge_closable_GetRuntimeClassName(IClosable *iface, HSTRING *name)
{
    return bridge_GetRuntimeClassName(&impl_from_IClosable(iface)->u, name);
}

static HRESULT STDMETHODCALLTYPE bridge_closable_GetTrustLevel(IClosable *iface, TrustLevel *level)
{
    return bridge_GetTrustLevel(&impl_from_IClosable(iface)->u, level);
}

static HRESULT STDMETHODCALLTYPE bridge_closable_Close(IClosable *iface)
{
    TRACE("iface %p.\n", iface);
    bridge_close(impl_from_IClosable(iface));
    return S_OK;
}

static const IClosableVtbl bridge_closable_vtbl =
{
    bridge_closable_QueryInterface,
    bridge_closable_AddRef,
    bridge_closable_Release,
    bridge_closable_GetIids,
    bridge_closable_GetRuntimeClassName,
    bridge_closable_GetTrustLevel,
    bridge_closable_Close,
};

/* ---- IWeakReferenceSource ---- */

static inline struct bridge *impl_from_IWeakReferenceSource(IWeakReferenceSource *iface)
{
    return CONTAINING_RECORD(iface, struct bridge, IWeakReferenceSource_iface);
}

static HRESULT STDMETHODCALLTYPE bridge_weak_source_QueryInterface(IWeakReferenceSource *iface, REFIID iid, void **out)
{
    return bridge_QueryInterface(&impl_from_IWeakReferenceSource(iface)->u, iid, out);
}

static ULONG STDMETHODCALLTYPE bridge_weak_source_AddRef(IWeakReferenceSource *iface)
{
    return bridge_AddRef(&impl_from_IWeakReferenceSource(iface)->u);
}

static ULONG STDMETHODCALLTYPE bridge_weak_source_Release(IWeakReferenceSource *iface)
{
    return bridge_Release(&impl_from_IWeakReferenceSource(iface)->u);
}

static HRESULT STDMETHODCALLTYPE bridge_weak_source_GetWeakReference(IWeakReferenceSource *iface, IWeakReference **out)
{
    struct bridge *bridge = impl_from_IWeakReferenceSource(iface);

    *out = &bridge->life->IWeakReference_iface;
    IWeakReference_AddRef(*out);
    return S_OK;
}

static const IWeakReferenceSourceVtbl bridge_weak_source_vtbl =
{
    bridge_weak_source_QueryInterface,
    bridge_weak_source_AddRef,
    bridge_weak_source_Release,
    bridge_weak_source_GetWeakReference,
};

static HRESULT bridge_create(IUnknown *dxgi_object, BOOL is_surface, IInspectable **out)
{
    struct bridge_life *life = NULL;
    struct bridge *bridge = NULL;
    IUnknown *inner;
    HRESULT hr;

    if (!dxgi_object) return E_INVALIDARG;
    if (FAILED(hr = IUnknown_QueryInterface(dxgi_object, is_surface ? &IID_IDXGISurface : &IID_IDXGIDevice, (void **)&inner)))
        return hr;
    if (!(bridge = calloc(1, sizeof(*bridge))) || !(life = calloc(1, sizeof(*life))))
    {
        free(bridge);
        IUnknown_Release(inner);
        return E_OUTOFMEMORY;
    }
    if (is_surface) bridge->u.surface.lpVtbl = &bridge_surface_vtbl;
    else bridge->u.device.lpVtbl = &bridge_device_vtbl;
    bridge->access_iface.vtbl = &bridge_access_vtbl;
    bridge->IClosable_iface.lpVtbl = &bridge_closable_vtbl;
    bridge->IWeakReferenceSource_iface.lpVtbl = &bridge_weak_source_vtbl;
    InitializeSRWLock(&bridge->lock);
    bridge->is_surface = is_surface;
    bridge->inner = inner;
    bridge->life = life;
    life->IWeakReference_iface.lpVtbl = &weak_reference_vtbl;
    life->refcount = life->strong = 1;
    life->object = &bridge->u.inspectable;
    if (FAILED(hr = CoCreateFreeThreadedMarshaler((IUnknown *)&bridge->u, &bridge->marshal)))
    {
        IUnknown_Release(inner);
        free(life);
        free(bridge);
        return hr;
    }

    TRACE("Created %s %p.\n", is_surface ? "surface" : "device", bridge);
    *out = &bridge->u.inspectable;
    return S_OK;
}

/***********************************************************************
 *           CreateDirect3D11DeviceFromDXGIDevice   (D3D11.@)
 */
HRESULT WINAPI CreateDirect3D11DeviceFromDXGIDevice(IDXGIDevice *dxgi_device, IInspectable **device)
{
    TRACE("dxgi_device %p, device %p.\n", dxgi_device, device);

    return bridge_create((IUnknown *)dxgi_device, FALSE, device);
}

/***********************************************************************
 *           CreateDirect3D11SurfaceFromDXGISurface   (D3D11.@)
 */
HRESULT WINAPI CreateDirect3D11SurfaceFromDXGISurface(IDXGISurface *dxgi_surface, IInspectable **surface)
{
    TRACE("dxgi_surface %p, surface %p.\n", dxgi_surface, surface);

    return bridge_create((IUnknown *)dxgi_surface, TRUE, surface);
}
