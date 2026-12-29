/*
 * Copyright 2009 Henri Verbeet for CodeWeavers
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
 *
 */

#include "dxgi_private.h"
#include "d3d11.h"

WINE_DEFAULT_DEBUG_CHANNEL(dxgi);

/* MyOS (wine/patches/0029): one texture on two devices.
 * A program may create a shared texture on one Direct3D device and open it on another one of the
 * same process (Microsoft Office draws its text and icons on a rasterization device and shows them
 * with a second device).  wined3d devices do not share their OpenGL objects, so the opening device
 * gets a texture of its own with the same description - a copy - and the content travels when the
 * keyed mutex changes hands between resources: the acquirer's texture is filled from the texture of
 * whoever released last.  A shared texture without a keyed mutex has no such hand-over point and is
 * copied once, when it is opened. */
static const GUID myos_IID_ID3D11Texture2D = {0x6f15aaf2, 0xd208, 0x4e89, {0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c}};

static struct dxgi_resource *dxgi_key_resource(struct dxgi_resource *resource)
{
    return resource->origin ? resource->origin : resource;
}

static void dxgi_shared_sync(struct dxgi_resource *src, struct dxgi_resource *dst)
{
    ID3D11Texture2D *src_tex = NULL, *dst_tex = NULL, *staging = NULL;
    ID3D11DeviceContext *src_ctx = NULL, *dst_ctx = NULL;
    ID3D11Device *src_dev = NULL, *dst_dev = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    D3D11_TEXTURE2D_DESC desc;
    unsigned int i;

    if (FAILED(IUnknown_QueryInterface(src->outer_unknown, &myos_IID_ID3D11Texture2D, (void **)&src_tex))
            || FAILED(IUnknown_QueryInterface(dst->outer_unknown, &myos_IID_ID3D11Texture2D, (void **)&dst_tex)))
    {
        FIXME("Shared resource %p -> %p is not a 2D texture, content not copied.\n", src, dst);
        goto done;
    }
    ID3D11Texture2D_GetDevice(src_tex, &src_dev);
    ID3D11Texture2D_GetDevice(dst_tex, &dst_dev);
    ID3D11Device_GetImmediateContext(src_dev, &src_ctx);
    ID3D11Device_GetImmediateContext(dst_dev, &dst_ctx);
    ID3D11Texture2D_GetDesc(src_tex, &desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(src_dev, &desc, NULL, &staging)))
    {
        WARN("No staging texture for the shared copy %p -> %p.\n", src, dst);
        goto done;
    }
    ID3D11DeviceContext_CopyResource(src_ctx, (ID3D11Resource *)staging, (ID3D11Resource *)src_tex);
    for (i = 0; i < desc.MipLevels * desc.ArraySize; ++i)
    {
        if (FAILED(ID3D11DeviceContext_Map(src_ctx, (ID3D11Resource *)staging, i, D3D11_MAP_READ, 0, &map)))
            continue;
        ID3D11DeviceContext_UpdateSubresource(dst_ctx, (ID3D11Resource *)dst_tex, i, NULL,
                map.pData, map.RowPitch, map.DepthPitch);
        ID3D11DeviceContext_Unmap(src_ctx, (ID3D11Resource *)staging, i);
    }
    TRACE("Copied shared texture %p -> %p (%ux%u).\n", src, dst, desc.Width, desc.Height);

done:
    if (staging) ID3D11Texture2D_Release(staging);
    if (src_ctx) ID3D11DeviceContext_Release(src_ctx);
    if (dst_ctx) ID3D11DeviceContext_Release(dst_ctx);
    if (src_dev) ID3D11Device_Release(src_dev);
    if (dst_dev) ID3D11Device_Release(dst_dev);
    if (src_tex) ID3D11Texture2D_Release(src_tex);
    if (dst_tex) ID3D11Texture2D_Release(dst_tex);
}

/* MyOS (wine/patches/0005): shared handles of resources, valid inside this process.  Programs such
 * as Firefox create a keyed-mutex texture and ask for its shared handle even when everything runs in
 * one process (WebRender in the parent: the "sync object"); without one ANGLE / WebRender does not
 * start.  GetSharedHandle gives a value from a private range, CreateSharedHandle a real (unnamed)
 * event handle, so that the caller can close it or pass it to another process.  OpenSharedResource
 * finds the resource in this process only.
 * MyOS (0251): it does so with every handle to that event, a duplicated one, too (Microsoft's
 * composition engine keeps only such a copy). */
LONG WINAPI NtCompareObjects(HANDLE first, HANDLE second);

struct dxgi_shared_entry
{
    HANDLE handle;          /* the value, or a handle of our own to the event */
    BOOL object;
    struct dxgi_resource *resource;
};
static CRITICAL_SECTION dxgi_shared_cs;
static CRITICAL_SECTION_DEBUG dxgi_shared_cs_debug =
{
    0, 0, &dxgi_shared_cs,
    { &dxgi_shared_cs_debug.ProcessLocksList, &dxgi_shared_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": dxgi_shared_cs") }
};
static CRITICAL_SECTION dxgi_shared_cs = { &dxgi_shared_cs_debug, -1, 0, 0, 0, 0 };
static struct dxgi_shared_entry *dxgi_shared_table;
static unsigned int dxgi_shared_count, dxgi_shared_size;
static LONG dxgi_shared_next;
#define DXGI_MYOS_SHARED_HANDLE_BASE 0x40000000u

static BOOL dxgi_shared_add(struct dxgi_resource *resource, HANDLE handle, BOOL object)
{
    EnterCriticalSection(&dxgi_shared_cs);
    if (dxgi_shared_count == dxgi_shared_size)
    {
        unsigned int size = dxgi_shared_size ? dxgi_shared_size * 2 : 64;
        struct dxgi_shared_entry *table = realloc(dxgi_shared_table, size * sizeof(*table));

        if (!table)
        {
            LeaveCriticalSection(&dxgi_shared_cs);
            return FALSE;
        }
        dxgi_shared_table = table;
        dxgi_shared_size = size;
    }
    dxgi_shared_table[dxgi_shared_count].handle = handle;
    dxgi_shared_table[dxgi_shared_count].object = object;
    dxgi_shared_table[dxgi_shared_count].resource = resource;
    ++dxgi_shared_count;
    LeaveCriticalSection(&dxgi_shared_cs);
    return TRUE;
}

static void dxgi_shared_forget(struct dxgi_resource *resource)
{
    unsigned int i;

    EnterCriticalSection(&dxgi_shared_cs);
    for (i = 0; i < dxgi_shared_count;)
    {
        if (dxgi_shared_table[i].resource == resource)
        {
            TRACE("resource %p, handle %p, object %d: gone.\n", resource, dxgi_shared_table[i].handle, dxgi_shared_table[i].object);
            if (dxgi_shared_table[i].object)
                CloseHandle(dxgi_shared_table[i].handle);
            dxgi_shared_table[i] = dxgi_shared_table[--dxgi_shared_count];
        }
        else
            ++i;
    }
    LeaveCriticalSection(&dxgi_shared_cs);
    resource->shared_handle = NULL;
}

HRESULT WINAPI WineDXGIOpenSharedResource(HANDLE handle, REFIID iid, void **out)
{
    HRESULT hr = E_INVALIDARG;
    unsigned int i;

    TRACE("handle %p, iid %s, out %p.\n", handle, debugstr_guid(iid), out);

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!handle)
        return E_INVALIDARG;
    EnterCriticalSection(&dxgi_shared_cs);
    for (i = 0; i < dxgi_shared_count; ++i)
    {
        if (dxgi_shared_table[i].object ? !NtCompareObjects(dxgi_shared_table[i].handle, handle)
                : dxgi_shared_table[i].handle == handle)
        {
            hr = IUnknown_QueryInterface(dxgi_shared_table[i].resource->outer_unknown, iid, out);
            break;
        }
    }
    if (FAILED(hr))
        WARN("handle %p is none of %u resources, hr %#lx.\n", handle, dxgi_shared_count, hr);
    LeaveCriticalSection(&dxgi_shared_cs);
    return hr;
}



/* Inner IUnknown methods */

static inline struct dxgi_resource *impl_from_IUnknown(IUnknown *iface)
{
    return CONTAINING_RECORD(iface, struct dxgi_resource, IUnknown_iface);
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_inner_QueryInterface(IUnknown *iface, REFIID riid, void **out)
{
    struct dxgi_resource *resource = impl_from_IUnknown(iface);
    bool is_subresource = !!resource->parent_resource;

    TRACE("iface %p, riid %s, out %p.\n", iface, debugstr_guid(riid), out);

    if ((IsEqualGUID(riid, &IID_IDXGISurface2)
            || IsEqualGUID(riid, &IID_IDXGISurface1)
            || IsEqualGUID(riid, &IID_IDXGISurface)) && resource->IDXGISurface2_iface.lpVtbl != NULL)
    {
        IDXGISurface2_AddRef(&resource->IDXGISurface2_iface);
        *out = &resource->IDXGISurface2_iface;
        return S_OK;
    }
    else if ((!is_subresource && (IsEqualGUID(riid, &IID_IDXGIResource)
            || IsEqualGUID(riid, &IID_IDXGIResource1)))
            || IsEqualGUID(riid, &IID_IDXGIDeviceSubObject)
            || IsEqualGUID(riid, &IID_IDXGIObject)
            || IsEqualGUID(riid, &IID_IUnknown))
    {
        IDXGIResource1_AddRef(&resource->IDXGIResource1_iface);
        *out = &resource->IDXGIResource1_iface;
        return S_OK;
    }
    else if (IsEqualGUID(riid, &IID_IDXGIKeyedMutex) && !is_subresource
            && (resource->shared_flags & DXGI_USAGE_MYOS_SHARED_KEYEDMUTEX))
    {
        IDXGIKeyedMutex_AddRef(&resource->IDXGIKeyedMutex_iface);
        *out = &resource->IDXGIKeyedMutex_iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE\n", debugstr_guid(riid));

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE dxgi_resource_inner_AddRef(IUnknown *iface)
{
    struct dxgi_resource *resource = impl_from_IUnknown(iface);
    ULONG refcount = InterlockedIncrement(&resource->refcount);

    TRACE("%p increasing refcount to %lu.\n", resource, refcount);

    return refcount;
}

static ULONG STDMETHODCALLTYPE dxgi_resource_inner_Release(IUnknown *iface)
{
    struct dxgi_resource *resource = impl_from_IUnknown(iface);
    ULONG refcount = InterlockedDecrement(&resource->refcount);

    TRACE("%p decreasing refcount to %lu.\n", resource, refcount);

    if (!refcount)
    {
        if (resource->parent_resource)
            IDXGIResource1_Release(resource->parent_resource);
        if (resource->shared_flags)
            dxgi_shared_forget(resource);
        if (resource->origin)
        {
            struct dxgi_resource *origin = resource->origin;

            AcquireSRWLockExclusive(&origin->keyed_lock);
            if (origin->holder == resource)
                origin->holder = NULL;
            ReleaseSRWLockExclusive(&origin->keyed_lock);
            IUnknown_Release(origin->outer_unknown);
        }
        wined3d_private_store_cleanup(&resource->private_store);
        free(resource);
    }

    return refcount;
}

static inline struct dxgi_resource *impl_from_IDXGISurface2(IDXGISurface2 *iface)
{
    return CONTAINING_RECORD(iface, struct dxgi_resource, IDXGISurface2_iface);
}

/* IUnknown methods */

static HRESULT STDMETHODCALLTYPE dxgi_surface_QueryInterface(IDXGISurface2 *iface, REFIID riid,
        void **object)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_QueryInterface(&resource->IDXGIResource1_iface, riid, object);
}

static ULONG STDMETHODCALLTYPE dxgi_surface_AddRef(IDXGISurface2 *iface)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_AddRef(&resource->IDXGIResource1_iface);
}

static ULONG STDMETHODCALLTYPE dxgi_surface_Release(IDXGISurface2 *iface)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_Release(&resource->IDXGIResource1_iface);
}

/* IDXGIObject methods */

static HRESULT STDMETHODCALLTYPE dxgi_surface_SetPrivateData(IDXGISurface2 *iface,
        REFGUID guid, UINT data_size, const void *data)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_SetPrivateData(&resource->IDXGIResource1_iface, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_surface_SetPrivateDataInterface(IDXGISurface2 *iface,
        REFGUID guid, const IUnknown *object)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_SetPrivateDataInterface(&resource->IDXGIResource1_iface, guid, object);
}

static HRESULT STDMETHODCALLTYPE dxgi_surface_GetPrivateData(IDXGISurface2 *iface,
        REFGUID guid, UINT *data_size, void *data)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_GetPrivateData(&resource->IDXGIResource1_iface, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_surface_GetParent(IDXGISurface2 *iface, REFIID riid, void **parent)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_GetParent(&resource->IDXGIResource1_iface, riid, parent);
}

/* IDXGIDeviceSubObject methods */

static HRESULT STDMETHODCALLTYPE dxgi_surface_GetDevice(IDXGISurface2 *iface, REFIID riid, void **device)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    return IDXGIResource1_GetDevice(&resource->IDXGIResource1_iface, riid, device);
}

/* IDXGISurface methods */
static HRESULT STDMETHODCALLTYPE dxgi_surface_GetDesc(IDXGISurface2 *iface, DXGI_SURFACE_DESC *desc)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    bool is_subresource = !!resource->parent_resource, is_buffer = false;
    struct wined3d_sub_resource_desc subresource_desc;
    struct wined3d_resource_desc resource_desc;

    TRACE("iface %p, desc %p.\n", iface, desc);

    wined3d_mutex_lock();
    wined3d_resource_get_sub_resource_desc(resource->wined3d_resource, resource->subresource_idx, &subresource_desc);
    if (is_subresource)
    {
        wined3d_resource_get_desc(resource->wined3d_resource, &resource_desc);
        is_buffer = resource_desc.resource_type == WINED3D_RTYPE_BUFFER;
    }
    wined3d_mutex_unlock();
    desc->Width = subresource_desc.width;
    desc->Height = subresource_desc.height;
    desc->Format = is_buffer ? DXGI_FORMAT_UNKNOWN : dxgi_format_from_wined3dformat(subresource_desc.format);
    dxgi_sample_desc_from_wined3d(&desc->SampleDesc, subresource_desc.multisample_type, subresource_desc.multisample_quality);

    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_surface_Map(IDXGISurface2 *iface, DXGI_MAPPED_RECT *mapped_rect, UINT flags)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    struct wined3d_map_desc wined3d_map_desc;
    DWORD wined3d_map_flags = 0;
    HRESULT hr;

    TRACE("iface %p, mapped_rect %p, flags %#x.\n", iface, mapped_rect, flags);

    if (flags & DXGI_MAP_READ)
        wined3d_map_flags |= WINED3D_MAP_READ;
    if (flags & DXGI_MAP_WRITE)
        wined3d_map_flags |= WINED3D_MAP_WRITE;
    if (flags & DXGI_MAP_DISCARD)
        wined3d_map_flags |= WINED3D_MAP_DISCARD;

    if (SUCCEEDED(hr = wined3d_resource_map(resource->wined3d_resource, resource->subresource_idx,
            &wined3d_map_desc, NULL, wined3d_map_flags)))
    {
        mapped_rect->Pitch = wined3d_map_desc.row_pitch;
        mapped_rect->pBits = wined3d_map_desc.data;
    }

    return hr;
}

static HRESULT STDMETHODCALLTYPE dxgi_surface_Unmap(IDXGISurface2 *iface)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);

    TRACE("iface %p.\n", iface);
    wined3d_resource_unmap(resource->wined3d_resource, resource->subresource_idx);
    return S_OK;
}

/* MyOS: the part of a texture that may be drawn (d3d11's private device interface, surfaces of DirectComposition) */
static const GUID guard_rect = {0x4d594f53, 0x6a72, 0x4e1d, {0x9a, 0x11, 0x47, 0x75, 0x61, 0x72, 0x64, 0x01}};

/* IDXGISurface1 methods */
static HRESULT STDMETHODCALLTYPE dxgi_surface_GetDC(IDXGISurface2 *iface, BOOL discard, HDC *hdc)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    UINT size = sizeof(RECT);
    HRESULT hr;
    HRGN part;
    RECT rect;

    FIXME("iface %p, discard %d, hdc %p semi-stub!\n", iface, discard, hdc);

    if (!hdc)
        return E_INVALIDARG;

    wined3d_mutex_lock();
    hr = wined3d_texture_get_dc(wined3d_texture_from_resource(resource->wined3d_resource),
            resource->subresource_idx, hdc);
    wined3d_mutex_unlock();

    if (SUCCEEDED(hr))
       resource->dc = *hdc;

    if (SUCCEEDED(hr) && SUCCEEDED(IDXGISurface2_GetPrivateData(iface, &guard_rect, &size, &rect)) && size == sizeof(rect)
            && (part = CreateRectRgnIndirect(&rect)))
    {
        SelectClipRgn(*hdc, part);
        DeleteObject(part);
    }

    return hr;
}

static HRESULT STDMETHODCALLTYPE dxgi_surface_ReleaseDC(IDXGISurface2 *iface, RECT *dirty_rect)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    HRESULT hr;

    TRACE("iface %p, rect %s\n", iface, wine_dbgstr_rect(dirty_rect));

    if (!IsRectEmpty(dirty_rect))
        FIXME("dirty rectangle is ignored.\n");

    wined3d_mutex_lock();
    hr = wined3d_texture_release_dc(wined3d_texture_from_resource(resource->wined3d_resource),
            resource->subresource_idx, resource->dc);
    wined3d_mutex_unlock();

    return hr;
}

/* IDXGISurface2 methods */
static HRESULT STDMETHODCALLTYPE dxgi_surface_GetResource(IDXGISurface2 *iface, REFIID iid,
        void **parent_resource, UINT *subresource_idx)
{
    struct dxgi_resource *resource = impl_from_IDXGISurface2(iface);
    HRESULT hr;

    TRACE("iface %p, iid %s, parent_resource %p, subresource_idx %p stub!\n", iface,
            wine_dbgstr_guid(iid), parent_resource, subresource_idx);

    if (!parent_resource)
        return E_POINTER;

    if (resource->parent_resource)
        hr = IDXGIResource1_QueryInterface(resource->parent_resource, iid, parent_resource);
    else
        hr = IDXGIResource1_QueryInterface(&resource->IDXGIResource1_iface, iid, parent_resource);

    if (SUCCEEDED(hr))
        *subresource_idx = resource->subresource_idx;
    else
        parent_resource = NULL;
    return hr;
}

static const struct IDXGISurface2Vtbl dxgi_surface_vtbl =
{
    /* IUnknown methods */
    dxgi_surface_QueryInterface,
    dxgi_surface_AddRef,
    dxgi_surface_Release,
    /* IDXGIObject methods */
    dxgi_surface_SetPrivateData,
    dxgi_surface_SetPrivateDataInterface,
    dxgi_surface_GetPrivateData,
    dxgi_surface_GetParent,
    /* IDXGIDeviceSubObject methods */
    dxgi_surface_GetDevice,
    /* IDXGISurface methods */
    dxgi_surface_GetDesc,
    dxgi_surface_Map,
    dxgi_surface_Unmap,
    /* IDXGISurface1 methods */
    dxgi_surface_GetDC,
    dxgi_surface_ReleaseDC,
    /* IDXGISurface2 methods */
    dxgi_surface_GetResource,
};

static inline struct dxgi_resource *impl_from_IDXGIResource1(IDXGIResource1 *iface)
{
    return CONTAINING_RECORD(iface, struct dxgi_resource, IDXGIResource1_iface);
}

/* IUnknown methods */

static HRESULT STDMETHODCALLTYPE dxgi_resource_QueryInterface(IDXGIResource1 *iface, REFIID riid,
        void **object)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);
    TRACE("Forwarding to outer IUnknown\n");
    return IUnknown_QueryInterface(resource->outer_unknown, riid, object);
}

static ULONG STDMETHODCALLTYPE dxgi_resource_AddRef(IDXGIResource1 *iface)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);
    TRACE("Forwarding to outer IUnknown\n");
    return IUnknown_AddRef(resource->outer_unknown);
}

static ULONG STDMETHODCALLTYPE dxgi_resource_Release(IDXGIResource1 *iface)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);
    TRACE("Forwarding to outer IUnknown\n");
    return IUnknown_Release(resource->outer_unknown);
}

/* IDXGIObject methods */

static HRESULT STDMETHODCALLTYPE dxgi_resource_SetPrivateData(IDXGIResource1 *iface,
        REFGUID guid, UINT data_size, const void *data)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);

    TRACE("iface %p, guid %s, data_size %u, data %p.\n", iface, debugstr_guid(guid), data_size, data);

    return dxgi_set_private_data(&resource->private_store, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_SetPrivateDataInterface(IDXGIResource1 *iface,
        REFGUID guid, const IUnknown *object)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);

    TRACE("iface %p, guid %s, object %p.\n", iface, debugstr_guid(guid), object);

    return dxgi_set_private_data_interface(&resource->private_store, guid, object);
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_GetPrivateData(IDXGIResource1 *iface,
        REFGUID guid, UINT *data_size, void *data)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);

    TRACE("iface %p, guid %s, data_size %p, data %p.\n", iface, debugstr_guid(guid), data_size, data);

    return dxgi_get_private_data(&resource->private_store, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_GetParent(IDXGIResource1 *iface, REFIID riid, void **parent)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);

    TRACE("iface %p, riid %s, parent %p.\n", iface, debugstr_guid(riid), parent);

    return IDXGIDevice_QueryInterface(resource->device, riid, parent);
}

/* IDXGIDeviceSubObject methods */

static HRESULT STDMETHODCALLTYPE dxgi_resource_GetDevice(IDXGIResource1 *iface, REFIID riid, void **device)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);

    TRACE("iface %p, riid %s, device %p.\n", iface, debugstr_guid(riid), device);

    return IDXGIDevice_QueryInterface(resource->device, riid, device);
}

/* IDXGIResource methods */
static HRESULT STDMETHODCALLTYPE dxgi_resource_GetSharedHandle(IDXGIResource1 *iface, HANDLE *shared_handle)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);

    TRACE("iface %p, shared_handle %p.\n", iface, shared_handle);

    if (!shared_handle)
        return E_INVALIDARG;
    *shared_handle = NULL;
    if (!(resource->shared_flags & DXGI_USAGE_MYOS_SHARED))
        return E_INVALIDARG;
    if (!resource->shared_handle)
    {
        HANDLE value = ULongToHandle(DXGI_MYOS_SHARED_HANDLE_BASE
                | ((InterlockedIncrement(&dxgi_shared_next) & 0x0fffffff) << 2));

        if (!dxgi_shared_add(resource, value, FALSE))
            return E_OUTOFMEMORY;
        resource->shared_handle = value;
    }
    *shared_handle = resource->shared_handle;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_GetUsage(IDXGIResource1 *iface, DXGI_USAGE *usage)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);
    struct wined3d_resource_desc resource_desc;

    TRACE("iface %p, usage %p.\n", iface, usage);

    wined3d_resource_get_desc(resource->wined3d_resource, &resource_desc);

    *usage = dxgi_usage_from_wined3d_bind_flags(resource_desc.bind_flags);

    if (resource_desc.resource_type != WINED3D_RTYPE_BUFFER)
    {
        struct wined3d_texture *texture = wined3d_texture_from_resource(resource->wined3d_resource);
        struct wined3d_swapchain_desc swapchain_desc;
        struct wined3d_swapchain *swapchain;

        if ((swapchain = wined3d_texture_get_swapchain(texture)))
        {
            *usage |= DXGI_USAGE_BACK_BUFFER;

            wined3d_swapchain_get_desc(swapchain, &swapchain_desc);
            if (swapchain_desc.swap_effect == WINED3D_SWAP_EFFECT_DISCARD)
                *usage |= DXGI_USAGE_DISCARD_ON_PRESENT;

            if (wined3d_swapchain_get_back_buffer(swapchain, 0) != texture)
                *usage |= DXGI_USAGE_READ_ONLY;
        }
    }

    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_SetEvictionPriority(IDXGIResource1 *iface, UINT eviction_priority)
{
    FIXME("iface %p, eviction_priority %u stub!\n", iface, eviction_priority);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_GetEvictionPriority(IDXGIResource1 *iface, UINT *eviction_priority)
{
    FIXME("iface %p, eviction_priority %p stub!\n", iface, eviction_priority);

    return E_NOTIMPL;
}

/* IDXGIResource1 methods */
static HRESULT STDMETHODCALLTYPE dxgi_resource_CreateSubresourceSurface(IDXGIResource1 *iface,
        UINT index, IDXGISurface2 **surface)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface), *subresource;
    struct wined3d_resource_desc desc;
    unsigned int subresource_count;
    HRESULT hr;

    TRACE("iface %p, index %u, surface %p.\n", iface, index, surface);

    wined3d_mutex_lock();
    wined3d_resource_get_desc(resource->wined3d_resource, &desc);
    subresource_count = wined3d_resource_get_sub_resource_count(resource->wined3d_resource);
    wined3d_mutex_unlock();

    if ((desc.resource_type == WINED3D_RTYPE_TEXTURE_3D && desc.depth > 1)
            || index >= subresource_count)
        return E_INVALIDARG;

    if (!(subresource = calloc(1, sizeof(*subresource))))
    {
        ERR("Failed to allocate DXGI subresource surface object memory.\n");
        return E_OUTOFMEMORY;
    }

    if (FAILED(hr = dxgi_resource_init(subresource, resource->device, NULL, TRUE,
            resource->wined3d_resource, iface, index)))
    {
        WARN("Failed to initialise resource, hr %#lx.\n", hr);
        free(subresource);
        return hr;
    }

    *surface = &subresource->IDXGISurface2_iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_resource_CreateSharedHandle(IDXGIResource1 *iface,
        const SECURITY_ATTRIBUTES *attributes, DWORD access, const WCHAR *name, HANDLE *handle)
{
    struct dxgi_resource *resource = impl_from_IDXGIResource1(iface);
    HANDLE event, own;

    TRACE("iface %p, attributes %p, access %#lx, name %s, handle %p.\n", iface, attributes,
            access, wine_dbgstr_w(name), handle);

    if (!handle)
        return E_INVALIDARG;
    *handle = NULL;
    if (!(resource->shared_flags & DXGI_USAGE_MYOS_SHARED))
        return E_INVALIDARG;
    /* MyOS (wine/patches/0005): a real kernel object stands for the resource */
    if (!(event = CreateEventW((SECURITY_ATTRIBUTES *)attributes, TRUE, FALSE, name)))
        return HRESULT_FROM_WIN32(GetLastError());
    if (!DuplicateHandle(GetCurrentProcess(), event, GetCurrentProcess(), &own, 0, FALSE, DUPLICATE_SAME_ACCESS))
    {
        CloseHandle(event);
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (!dxgi_shared_add(resource, own, TRUE))
    {
        CloseHandle(own);
        CloseHandle(event);
        return E_OUTOFMEMORY;
    }
    *handle = event;
    TRACE("resource %p has handle %p.\n", resource, event);
    return S_OK;
}

static const struct IDXGIResource1Vtbl dxgi_resource_vtbl =
{
    /* IUnknown methods */
    dxgi_resource_QueryInterface,
    dxgi_resource_AddRef,
    dxgi_resource_Release,
    /* IDXGIObject methods */
    dxgi_resource_SetPrivateData,
    dxgi_resource_SetPrivateDataInterface,
    dxgi_resource_GetPrivateData,
    dxgi_resource_GetParent,
    /* IDXGIDeviceSubObject methods */
    dxgi_resource_GetDevice,
    /* IDXGIResource methods */
    dxgi_resource_GetSharedHandle,
    dxgi_resource_GetUsage,
    dxgi_resource_SetEvictionPriority,
    dxgi_resource_GetEvictionPriority,
    /* IDXGIResource1 methods */
    dxgi_resource_CreateSubresourceSurface,
    dxgi_resource_CreateSharedHandle,
};

/* MyOS (wine/patches/0005): IDXGIKeyedMutex of a resource created with
 * D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, inside one process: AcquireSync(key) waits until the
 * mutex is released with that key (it starts released with key 0). */
static inline struct dxgi_resource *impl_from_IDXGIKeyedMutex(IDXGIKeyedMutex *iface)
{
    return CONTAINING_RECORD(iface, struct dxgi_resource, IDXGIKeyedMutex_iface);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_QueryInterface(IDXGIKeyedMutex *iface, REFIID riid, void **object)
{
    return IUnknown_QueryInterface(impl_from_IDXGIKeyedMutex(iface)->outer_unknown, riid, object);
}

static ULONG STDMETHODCALLTYPE dxgi_keyed_mutex_AddRef(IDXGIKeyedMutex *iface)
{
    return IUnknown_AddRef(impl_from_IDXGIKeyedMutex(iface)->outer_unknown);
}

static ULONG STDMETHODCALLTYPE dxgi_keyed_mutex_Release(IDXGIKeyedMutex *iface)
{
    return IUnknown_Release(impl_from_IDXGIKeyedMutex(iface)->outer_unknown);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_SetPrivateData(IDXGIKeyedMutex *iface,
        REFGUID guid, UINT data_size, const void *data)
{
    return IDXGIResource1_SetPrivateData(&impl_from_IDXGIKeyedMutex(iface)->IDXGIResource1_iface, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_SetPrivateDataInterface(IDXGIKeyedMutex *iface,
        REFGUID guid, const IUnknown *object)
{
    return IDXGIResource1_SetPrivateDataInterface(&impl_from_IDXGIKeyedMutex(iface)->IDXGIResource1_iface, guid, object);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_GetPrivateData(IDXGIKeyedMutex *iface,
        REFGUID guid, UINT *data_size, void *data)
{
    return IDXGIResource1_GetPrivateData(&impl_from_IDXGIKeyedMutex(iface)->IDXGIResource1_iface, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_GetParent(IDXGIKeyedMutex *iface, REFIID riid, void **parent)
{
    return IDXGIResource1_GetParent(&impl_from_IDXGIKeyedMutex(iface)->IDXGIResource1_iface, riid, parent);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_GetDevice(IDXGIKeyedMutex *iface, REFIID riid, void **device)
{
    return IDXGIResource1_GetDevice(&impl_from_IDXGIKeyedMutex(iface)->IDXGIResource1_iface, riid, device);
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_AcquireSync(IDXGIKeyedMutex *iface, UINT64 key, DWORD timeout)
{
    struct dxgi_resource *self = impl_from_IDXGIKeyedMutex(iface);
    struct dxgi_resource *resource = dxgi_key_resource(self), *content = NULL;
    DWORD start = GetTickCount();
    LONG version;

    TRACE("iface %p, key %s, timeout %lu.\n", iface, wine_dbgstr_longlong(key), timeout);

    AcquireSRWLockExclusive(&resource->keyed_lock);
    while (resource->keyed_owned || resource->keyed_key != key)
    {
        DWORD wait = INFINITE;

        if (timeout != INFINITE)
        {
            DWORD spent = GetTickCount() - start;

            if (spent >= timeout)
            {
                ReleaseSRWLockExclusive(&resource->keyed_lock);
                return WAIT_TIMEOUT;
            }
            wait = timeout - spent;
        }
        SleepConditionVariableSRW(&resource->keyed_cv, &resource->keyed_lock, wait, 0);
    }
    resource->keyed_owned = TRUE;
    version = resource->version;
    if (resource->holder && resource->holder != self && self->seen != version)
        content = resource->holder;
    ReleaseSRWLockExclusive(&resource->keyed_lock);
    /* we own the key now: nobody else draws into either texture */
    if (content)
        dxgi_shared_sync(content, self);
    self->seen = version;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_keyed_mutex_ReleaseSync(IDXGIKeyedMutex *iface, UINT64 key)
{
    struct dxgi_resource *self = impl_from_IDXGIKeyedMutex(iface);
    struct dxgi_resource *resource = dxgi_key_resource(self);

    TRACE("iface %p, key %s.\n", iface, wine_dbgstr_longlong(key));

    AcquireSRWLockExclusive(&resource->keyed_lock);
    if (!resource->keyed_owned)
    {
        ReleaseSRWLockExclusive(&resource->keyed_lock);
        return DXGI_ERROR_INVALID_CALL;
    }
    resource->keyed_owned = FALSE;
    resource->keyed_key = key;
    resource->holder = self;            /* the releaser's texture has the current content */
    self->seen = ++resource->version;
    WakeAllConditionVariable(&resource->keyed_cv);
    ReleaseSRWLockExclusive(&resource->keyed_lock);
    return S_OK;
}

static const struct IDXGIKeyedMutexVtbl dxgi_keyed_mutex_vtbl =
{
    dxgi_keyed_mutex_QueryInterface,
    dxgi_keyed_mutex_AddRef,
    dxgi_keyed_mutex_Release,
    dxgi_keyed_mutex_SetPrivateData,
    dxgi_keyed_mutex_SetPrivateDataInterface,
    dxgi_keyed_mutex_GetPrivateData,
    dxgi_keyed_mutex_GetParent,
    dxgi_keyed_mutex_GetDevice,
    dxgi_keyed_mutex_AcquireSync,
    dxgi_keyed_mutex_ReleaseSync,
};

static const struct IUnknownVtbl dxgi_resource_inner_unknown_vtbl =
{
    /* IUnknown methods */
    dxgi_resource_inner_QueryInterface,
    dxgi_resource_inner_AddRef,
    dxgi_resource_inner_Release,
};

HRESULT dxgi_resource_init(struct dxgi_resource *resource, IDXGIDevice *device,
        IUnknown *outer, BOOL needs_surface, struct wined3d_resource *wined3d_resource,
        IDXGIResource1 *parent_resource, unsigned int subresource_index)
{
    struct wined3d_resource_desc desc;
    bool is_subresource;

    is_subresource = !!parent_resource;
    wined3d_resource_get_desc(wined3d_resource, &desc);
    if (((desc.resource_type == WINED3D_RTYPE_TEXTURE_1D || desc.resource_type == WINED3D_RTYPE_TEXTURE_2D)
            && needs_surface) || is_subresource)
    {
        resource->IDXGISurface2_iface.lpVtbl = &dxgi_surface_vtbl;
    }
    else
        resource->IDXGISurface2_iface.lpVtbl = NULL;
    resource->IDXGIResource1_iface.lpVtbl = &dxgi_resource_vtbl;
    resource->IUnknown_iface.lpVtbl = &dxgi_resource_inner_unknown_vtbl;
    resource->refcount = 1;
    wined3d_private_store_init(&resource->private_store);
    resource->outer_unknown = outer ? outer : &resource->IUnknown_iface;
    resource->device = device;
    resource->wined3d_resource = wined3d_resource;
    resource->dc = NULL;
    resource->IDXGIKeyedMutex_iface.lpVtbl = &dxgi_keyed_mutex_vtbl;
    resource->shared_flags = 0;
    resource->shared_handle = NULL;
    InitializeSRWLock(&resource->keyed_lock);
    InitializeConditionVariable(&resource->keyed_cv);
    resource->keyed_key = 0;
    resource->keyed_owned = FALSE;
    if (is_subresource)
    {
        resource->parent_resource = parent_resource;
        IDXGIResource1_AddRef(parent_resource);
        resource->subresource_idx = subresource_index;
    }
    else
    {
        resource->parent_resource = NULL;
        resource->subresource_idx = 0;
    }

    return S_OK;
}

/* MyOS (wine/patches/0029): d3d11 made "copy" on its device for the shared resource "origin" of
 * another device; from now on they are one texture to the program (see the top of this file). */
HRESULT WINAPI WineDXGILinkSharedCopy(IUnknown *copy_iface, IUnknown *origin_iface)
{
    IDXGIResource1 *copy_res = NULL, *origin_res = NULL;
    struct dxgi_resource *copy, *origin;
    HRESULT hr = E_INVALIDARG;

    TRACE("copy %p, origin %p.\n", copy_iface, origin_iface);

    if (!copy_iface || !origin_iface
            || FAILED(IUnknown_QueryInterface(copy_iface, &IID_IDXGIResource1, (void **)&copy_res))
            || FAILED(IUnknown_QueryInterface(origin_iface, &IID_IDXGIResource1, (void **)&origin_res)))
        goto done;
    copy = impl_from_IDXGIResource1(copy_res);
    origin = dxgi_key_resource(impl_from_IDXGIResource1(origin_res));
    if (copy == origin || copy->origin)
        goto done;

    AcquireSRWLockExclusive(&origin->keyed_lock);
    if (!origin->holder)
    {
        origin->holder = origin;
        origin->seen = ++origin->version;
    }
    ReleaseSRWLockExclusive(&origin->keyed_lock);
    IUnknown_AddRef(origin->outer_unknown);
    copy->origin = origin;
    copy->seen = 0;
    if (!(origin->shared_flags & DXGI_USAGE_MYOS_SHARED_KEYEDMUTEX))
    {
        FIXME("Shared resource %p without a keyed mutex opened on another device: copied once.\n", origin);
        dxgi_shared_sync(origin, copy);
    }
    hr = S_OK;

done:
    if (copy_res) IDXGIResource1_Release(copy_res);
    if (origin_res) IDXGIResource1_Release(origin_res);
    return hr;
}
