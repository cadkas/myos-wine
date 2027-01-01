/*
 * Copyright 2008 Henri Verbeet for CodeWeavers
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

WINE_DEFAULT_DEBUG_CHANNEL(dxgi);

static inline struct dxgi_factory *impl_from_IWineDXGIFactory(IWineDXGIFactory *iface)
{
    return CONTAINING_RECORD(iface, struct dxgi_factory, IWineDXGIFactory_iface);
}

/* MyOS (0244): whom to tell when something changes.  Here the adapters stay the same while the system runs, every window counts
 * as visible and nobody has stereo glasses: who asks to be told is remembered, and nothing is ever sent. */
enum dxgi_notice_kind
{
    DXGI_NOTICE_ADAPTERS,
    DXGI_NOTICE_OCCLUSION,
    DXGI_NOTICE_STEREO,
};

struct dxgi_notice
{
    struct dxgi_notice *next;
    enum dxgi_notice_kind kind;
    HANDLE event;
    DWORD cookie;
};

static HRESULT dxgi_notice_add(IWineDXGIFactory *iface, enum dxgi_notice_kind kind, HANDLE event, DWORD *cookie)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    struct dxgi_notice *notice, *other;
    static LONG last_cookie;
    DWORD flags;

    if (!cookie)
        return DXGI_ERROR_INVALID_CALL;
    if (event && !GetHandleInformation(event, &flags))
        return E_OUTOFMEMORY;
    if (!(notice = calloc(1, sizeof(*notice))))
        return E_OUTOFMEMORY;
    notice->kind = kind;
    notice->event = event;

    wined3d_mutex_lock();
    for (other = factory->notices; other; other = other->next)
    {
        if (kind == DXGI_NOTICE_ADAPTERS && other->kind == kind && other->event == event)
        {
            wined3d_mutex_unlock();
            free(notice);
            return DXGI_ERROR_INVALID_CALL;
        }
    }
    *cookie = notice->cookie = InterlockedIncrement(&last_cookie);
    notice->next = factory->notices;
    factory->notices = notice;
    wined3d_mutex_unlock();

    return S_OK;
}

static HRESULT dxgi_notice_remove(IWineDXGIFactory *iface, enum dxgi_notice_kind kind, DWORD cookie)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    struct dxgi_notice **place, *notice;

    wined3d_mutex_lock();
    for (place = &factory->notices; (notice = *place); place = &notice->next)
    {
        if (notice->cookie == cookie && notice->kind == kind)
        {
            *place = notice->next;
            break;
        }
    }
    wined3d_mutex_unlock();
    free(notice);

    return notice ? S_OK : DXGI_ERROR_NOT_FOUND;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_QueryInterface(IWineDXGIFactory *iface, REFIID iid, void **out)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_IWineDXGIFactory)
            || IsEqualGUID(iid, &IID_IDXGIFactory7)
            || IsEqualGUID(iid, &IID_IDXGIFactory6)
            || IsEqualGUID(iid, &IID_IDXGIFactory5)
            || IsEqualGUID(iid, &IID_IDXGIFactory4)
            || IsEqualGUID(iid, &IID_IDXGIFactory3)
            || IsEqualGUID(iid, &IID_IDXGIFactory2)
            || (factory->extended && IsEqualGUID(iid, &IID_IDXGIFactory1))
            || IsEqualGUID(iid, &IID_IDXGIFactory)
            || IsEqualGUID(iid, &IID_IDXGIObject)
            || IsEqualGUID(iid, &IID_IUnknown))
    {
        IUnknown_AddRef(iface);
        *out = iface;
        return S_OK;
    }

    if (IsEqualGUID(iid, &IID_IDXGIFactoryMedia))       /* MyOS (0302) */
    {
        IUnknown_AddRef(iface);
        *out = &factory->IDXGIFactoryMedia_iface;
        return S_OK;
    }

    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE dxgi_factory_AddRef(IWineDXGIFactory *iface)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    ULONG refcount = InterlockedIncrement(&factory->refcount);

    TRACE("%p increasing refcount to %lu.\n", iface, refcount);

    return refcount;
}

static ULONG STDMETHODCALLTYPE dxgi_factory_Release(IWineDXGIFactory *iface)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    ULONG refcount = InterlockedDecrement(&factory->refcount);

    TRACE("%p decreasing refcount to %lu.\n", iface, refcount);

    if (!refcount)
    {
        /* The last device reference can be released by a graphics worker
         * while the window's creating thread waits for that worker. */
        if (factory->device_window)
            SendNotifyMessageW(factory->device_window, WM_CLOSE, 0, 0);

        while (factory->notices)
        {
            struct dxgi_notice *notice = factory->notices;

            factory->notices = notice->next;
            free(notice);
        }

        wined3d_decref(factory->wined3d);
        wined3d_private_store_cleanup(&factory->private_store);
        free(factory);
    }

    return refcount;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_SetPrivateData(IWineDXGIFactory *iface,
        REFGUID guid, UINT data_size, const void *data)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);

    TRACE("iface %p, guid %s, data_size %u, data %p.\n", iface, debugstr_guid(guid), data_size, data);

    return dxgi_set_private_data(&factory->private_store, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_SetPrivateDataInterface(IWineDXGIFactory *iface,
        REFGUID guid, const IUnknown *object)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);

    TRACE("iface %p, guid %s, object %p.\n", iface, debugstr_guid(guid), object);

    return dxgi_set_private_data_interface(&factory->private_store, guid, object);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_GetPrivateData(IWineDXGIFactory *iface,
        REFGUID guid, UINT *data_size, void *data)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);

    TRACE("iface %p, guid %s, data_size %p, data %p.\n", iface, debugstr_guid(guid), data_size, data);

    return dxgi_get_private_data(&factory->private_store, guid, data_size, data);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_GetParent(IWineDXGIFactory *iface, REFIID iid, void **parent)
{
    WARN("iface %p, iid %s, parent %p.\n", iface, debugstr_guid(iid), parent);

    *parent = NULL;

    return E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_EnumAdapters1(IWineDXGIFactory *iface,
        UINT adapter_idx, IDXGIAdapter1 **adapter)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    struct dxgi_adapter *adapter_object;
    UINT adapter_count;
    HRESULT hr;

    TRACE("iface %p, adapter_idx %u, adapter %p.\n", iface, adapter_idx, adapter);

    if (!adapter)
        return DXGI_ERROR_INVALID_CALL;

    wined3d_mutex_lock();
    adapter_count = wined3d_get_adapter_count(factory->wined3d);
    wined3d_mutex_unlock();

    /* MyOS (0208): the last one is the software adapter, as on every Windows since 8 */
    if (!adapter_count || adapter_idx > adapter_count)
    {
        *adapter = NULL;
        return DXGI_ERROR_NOT_FOUND;
    }

    if (FAILED(hr = dxgi_adapter_create(factory, adapter_idx < adapter_count ? adapter_idx : 0, adapter_idx == adapter_count, &adapter_object)))
    {
        *adapter = NULL;
        return hr;
    }

    *adapter = (IDXGIAdapter1 *)&adapter_object->IWineDXGIAdapter_iface;

    TRACE("Returning adapter %p.\n", *adapter);

    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_EnumAdapters(IWineDXGIFactory *iface,
        UINT adapter_idx, IDXGIAdapter **adapter)
{
    TRACE("iface %p, adapter_idx %u, adapter %p.\n", iface, adapter_idx, adapter);

    return dxgi_factory_EnumAdapters1(iface, adapter_idx, (IDXGIAdapter1 **)adapter);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_MakeWindowAssociation(IWineDXGIFactory *iface,
        HWND window, UINT flags)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);

    TRACE("iface %p, window %p, flags %#x.\n", iface, window, flags);

    if (flags > DXGI_MWA_VALID)
        return DXGI_ERROR_INVALID_CALL;

    if (!window)
    {
        wined3d_unregister_windows(factory->wined3d);
        return S_OK;
    }

    if (!wined3d_register_window(factory->wined3d, window, NULL, flags))
        return E_FAIL;

    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_GetWindowAssociation(IWineDXGIFactory *iface, HWND *window)
{
    TRACE("iface %p, window %p.\n", iface, window);

    if (!window)
        return DXGI_ERROR_INVALID_CALL;

    /* The tests show that this always returns NULL for some unknown reason. */
    *window = NULL;

    return S_OK;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_CreateSwapChain(IWineDXGIFactory *iface,
        IUnknown *device, DXGI_SWAP_CHAIN_DESC *desc, IDXGISwapChain **swapchain)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fullscreen_desc;
    DXGI_SWAP_CHAIN_DESC1 swapchain_desc;

    TRACE("iface %p, device %p, desc %p, swapchain %p.\n", iface, device, desc, swapchain);

    if (!desc)
    {
        WARN("Invalid pointer.\n");
        return DXGI_ERROR_INVALID_CALL;
    }

    swapchain_desc.Width = desc->BufferDesc.Width;
    swapchain_desc.Height = desc->BufferDesc.Height;
    swapchain_desc.Format = desc->BufferDesc.Format;
    swapchain_desc.Stereo = FALSE;
    swapchain_desc.SampleDesc = desc->SampleDesc;
    swapchain_desc.BufferUsage = desc->BufferUsage;
    swapchain_desc.BufferCount = desc->BufferCount;
    swapchain_desc.Scaling = DXGI_SCALING_STRETCH;
    swapchain_desc.SwapEffect = desc->SwapEffect;
    swapchain_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    swapchain_desc.Flags = desc->Flags;

    fullscreen_desc.RefreshRate = desc->BufferDesc.RefreshRate;
    fullscreen_desc.ScanlineOrdering = desc->BufferDesc.ScanlineOrdering;
    fullscreen_desc.Scaling = desc->BufferDesc.Scaling;
    fullscreen_desc.Windowed = desc->Windowed;

    return IWineDXGIFactory_CreateSwapChainForHwnd(&factory->IWineDXGIFactory_iface,
            device, desc->OutputWindow, &swapchain_desc, &fullscreen_desc, NULL,
            (IDXGISwapChain1 **)swapchain);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_CreateSoftwareAdapter(IWineDXGIFactory *iface,
        HMODULE swrast, IDXGIAdapter **adapter)
{
    FIXME("iface %p, swrast %p, adapter %p stub!\n", iface, swrast, adapter);

    return E_NOTIMPL;
}

static BOOL STDMETHODCALLTYPE dxgi_factory_IsCurrent(IWineDXGIFactory *iface)
{
    static BOOL once = FALSE;

    if (!once++)
        FIXME("iface %p stub!\n", iface);
    else
        WARN("iface %p stub!\n", iface);

    return TRUE;
}

static BOOL STDMETHODCALLTYPE dxgi_factory_IsWindowedStereoEnabled(IWineDXGIFactory *iface)
{
    FIXME("iface %p stub!\n", iface);

    return FALSE;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_CreateSwapChainForHwnd(IWineDXGIFactory *iface,
        IUnknown *device, HWND window, const DXGI_SWAP_CHAIN_DESC1 *desc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen_desc,
        IDXGIOutput *output, IDXGISwapChain1 **swapchain)
{
    IWineDXGISwapChainFactory *swapchain_factory;
    ID3D12CommandQueue *command_queue;
    HRESULT hr;

    TRACE("iface %p, device %p, window %p, desc %p, fullscreen_desc %p, output %p, swapchain %p.\n",
            iface, device, window, desc, fullscreen_desc, output, swapchain);

    if (!device || !window || !desc || !swapchain)
    {
        WARN("Invalid pointer.\n");
        return DXGI_ERROR_INVALID_CALL;
    }

    if (desc->Stereo)
    {
        FIXME("Stereo swapchains are not supported.\n");
        return DXGI_ERROR_UNSUPPORTED;
    }

    if (!dxgi_validate_swapchain_desc(desc))
        return DXGI_ERROR_INVALID_CALL;

    if (output)
        FIXME("Ignoring output %p.\n", output);

    if (SUCCEEDED(IUnknown_QueryInterface(device, &IID_IWineDXGISwapChainFactory, (void **)&swapchain_factory)))
    {
        hr = IWineDXGISwapChainFactory_create_swapchain(swapchain_factory,
                (IDXGIFactory *)iface, window, desc, fullscreen_desc, output, swapchain);
        IWineDXGISwapChainFactory_Release(swapchain_factory);
        return hr;
    }

    if (SUCCEEDED(IUnknown_QueryInterface(device, &IID_ID3D12CommandQueue, (void **)&command_queue)))
    {
        hr = d3d12_swapchain_create(iface, command_queue, window, desc, fullscreen_desc, swapchain);
        ID3D12CommandQueue_Release(command_queue);
        return hr;
    }

    ERR("This is not the device we're looking for.\n");
    return DXGI_ERROR_UNSUPPORTED;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_CreateSwapChainForCoreWindow(IWineDXGIFactory *iface,
        IUnknown *device, IUnknown *window, const DXGI_SWAP_CHAIN_DESC1 *desc,
        IDXGIOutput *output, IDXGISwapChain1 **swapchain)
{
    FIXME("iface %p, device %p, window %p, desc %p, output %p, swapchain %p stub!\n",
            iface, device, window, desc, output, swapchain);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_GetSharedResourceAdapterLuid(IWineDXGIFactory *iface,
        HANDLE resource, LUID *luid)
{
    FIXME("iface %p, resource %p, luid %p stub!\n", iface, resource, luid);

    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_RegisterOcclusionStatusWindow(IWineDXGIFactory *iface,
        HWND window, UINT message, DWORD *cookie)
{
    TRACE("iface %p, window %p, message %#x, cookie %p.\n", iface, window, message, cookie);

    return window ? dxgi_notice_add(iface, DXGI_NOTICE_OCCLUSION, NULL, cookie) : DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_RegisterStereoStatusEvent(IWineDXGIFactory *iface,
        HANDLE event, DWORD *cookie)
{
    TRACE("iface %p, event %p, cookie %p.\n", iface, event, cookie);

    return event ? dxgi_notice_add(iface, DXGI_NOTICE_STEREO, event, cookie) : DXGI_ERROR_INVALID_CALL;
}

static void STDMETHODCALLTYPE dxgi_factory_UnregisterStereoStatus(IWineDXGIFactory *iface, DWORD cookie)
{
    TRACE("iface %p, cookie %#lx.\n", iface, cookie);

    dxgi_notice_remove(iface, DXGI_NOTICE_STEREO, cookie);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_RegisterStereoStatusWindow(IWineDXGIFactory *iface,
        HWND window, UINT message, DWORD *cookie)
{
    TRACE("iface %p, window %p, message %#x, cookie %p.\n", iface, window, message, cookie);

    return window ? dxgi_notice_add(iface, DXGI_NOTICE_STEREO, NULL, cookie) : DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_RegisterOcclusionStatusEvent(IWineDXGIFactory *iface,
        HANDLE event, DWORD *cookie)
{
    TRACE("iface %p, event %p, cookie %p.\n", iface, event, cookie);

    return event ? dxgi_notice_add(iface, DXGI_NOTICE_OCCLUSION, event, cookie) : DXGI_ERROR_INVALID_CALL;
}

static void STDMETHODCALLTYPE dxgi_factory_UnregisterOcclusionStatus(IWineDXGIFactory *iface, DWORD cookie)
{
    TRACE("iface %p, cookie %#lx.\n", iface, cookie);

    dxgi_notice_remove(iface, DXGI_NOTICE_OCCLUSION, cookie);
}

/* MyOS: a swap chain for DirectComposition.  It has no window of its own on Windows; here it is an
 * ordinary swap chain on a hidden window, and its presents go to the window of the composition
 * target it is the content of (dcomp.dll names that window in the swap chain's private data,
 * d3d11_swapchain_present passes it on as the destination window).  Enough for a program that shows
 * one swap chain in one window - Chromium's software compositor (WebView2 presents every frame
 * this way); no visual tree, transforms or effects. */
static const GUID composition_owner_guid =
        {0x04bf22dd, 0x722d, 0x4ab3, {0xaa, 0xb6, 0x71, 0xc2, 0x9c, 0xce, 0x27, 0x44}};

struct composition_window
{
    IUnknown IUnknown_iface;
    LONG refcount;
    HWND hwnd;
};

static HRESULT STDMETHODCALLTYPE composition_window_QueryInterface(IUnknown *iface, REFIID iid, void **out)
{
    if (!IsEqualGUID(iid, &IID_IUnknown))
    {
        *out = NULL;
        return E_NOINTERFACE;
    }
    IUnknown_AddRef(iface);
    *out = iface;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE composition_window_AddRef(IUnknown *iface)
{
    struct composition_window *owner = CONTAINING_RECORD(iface, struct composition_window, IUnknown_iface);
    return InterlockedIncrement(&owner->refcount);
}

static ULONG STDMETHODCALLTYPE composition_window_Release(IUnknown *iface)
{
    struct composition_window *owner = CONTAINING_RECORD(iface, struct composition_window, IUnknown_iface);
    ULONG refcount = InterlockedDecrement(&owner->refcount);

    if (!refcount)
    {
        /* WM_CLOSE calls DestroyWindow on the creating thread. Never wait for a
         * different thread while the graphics backend may hold its device lock. */
        if (owner->hwnd)
            SendNotifyMessageW(owner->hwnd, WM_CLOSE, 0, 0);
        free(owner);
    }
    return refcount;
}

static const IUnknownVtbl composition_window_vtbl =
{
    composition_window_QueryInterface,
    composition_window_AddRef,
    composition_window_Release,
};

/* surface: MyOS (0302), the handle the swap chain is made for, or NULL */
static HRESULT dxgi_factory_composition_swapchain(IWineDXGIFactory *iface, IUnknown *device, HANDLE surface,
        const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *output, IDXGISwapChain1 **swapchain)
{
    static const WCHAR class_name[] = L"WineDXGICompositionSwapChain";
    DXGI_SWAP_CHAIN_DESC1 hwnd_desc;
    WNDCLASSW wc = {0};
    struct composition_window *owner;
    HRESULT hr;

    TRACE("iface %p, device %p, surface %p, desc %p, output %p, swapchain %p.\n",
            iface, device, surface, desc, output, swapchain);

    if (!device || !desc || !swapchain || !desc->Width || !desc->Height)
        return DXGI_ERROR_INVALID_CALL;

    *swapchain = NULL;
    if (desc->SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL && desc->SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD)
        return DXGI_ERROR_INVALID_CALL;
    if (!desc->Format || desc->AlphaMode == DXGI_ALPHA_MODE_STRAIGHT)
        return DXGI_ERROR_INVALID_CALL;
    if (!(owner = calloc(1, sizeof(*owner))))
        return E_OUTOFMEMORY;
    owner->IUnknown_iface.lpVtbl = &composition_window_vtbl;
    owner->refcount = 1;

    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = class_name;
    RegisterClassW(&wc);        /* fails harmlessly once registered */
    if (!(owner->hwnd = CreateWindowExW(0, class_name, NULL, WS_POPUP, 0, 0, desc->Width, desc->Height,
            NULL, NULL, NULL, NULL)))
    {
        ERR("Failed to create the hidden window, error %lu.\n", GetLastError());
        IUnknown_Release(&owner->IUnknown_iface);
        return E_FAIL;
    }

    hwnd_desc = *desc;
    if (hwnd_desc.AlphaMode == DXGI_ALPHA_MODE_PREMULTIPLIED || hwnd_desc.AlphaMode == DXGI_ALPHA_MODE_STRAIGHT)
        hwnd_desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;      /* a window swap chain takes no alpha mode */
    /* MyOS (0277): the last picture has to stay: a tree may take the swap chain only after it has been presented */
    if (hwnd_desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD)
        hwnd_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    if (SUCCEEDED(hr = IWineDXGIFactory_CreateSwapChainForHwnd(iface, device, owner->hwnd, &hwnd_desc,
            NULL, output, swapchain)))
    {
        if (FAILED(hr = IDXGISwapChain1_SetPrivateDataInterface(*swapchain, &composition_owner_guid,
                &owner->IUnknown_iface)))
        {
            IDXGISwapChain1_Release(*swapchain);
            *swapchain = NULL;
        }
        else
            d3d11_swapchain_for_composition(*swapchain, desc);
    }
    IUnknown_Release(&owner->IUnknown_iface);
    if (SUCCEEDED(hr) && surface && FAILED(hr = d3d11_swapchain_for_handle(*swapchain, surface)))
    {
        IDXGISwapChain1_Release(*swapchain);
        *swapchain = NULL;
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_CreateSwapChainForComposition(IWineDXGIFactory *iface,
        IUnknown *device, const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *output, IDXGISwapChain1 **swapchain)
{
    if (device && desc && swapchain && desc->Width && desc->Height && desc->Scaling == DXGI_SCALING_NONE)
    {
        *swapchain = NULL;
        return DXGI_ERROR_INVALID_CALL;
    }
    return dxgi_factory_composition_swapchain(iface, device, NULL, desc, output, swapchain);
}

static UINT STDMETHODCALLTYPE dxgi_factory_GetCreationFlags(IWineDXGIFactory *iface)
{
    FIXME("iface %p stub!\n", iface);

    return 0;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_EnumAdapterByLuid(IWineDXGIFactory *iface,
        LUID luid, REFIID iid, void **adapter)
{
    unsigned int adapter_index;
    DXGI_ADAPTER_DESC1 desc;
    IDXGIAdapter1 *adapter1;
    HRESULT hr;

    TRACE("iface %p, luid %08lx:%08lx, iid %s, adapter %p.\n",
            iface, luid.HighPart, luid.LowPart, debugstr_guid(iid), adapter);

    if (!adapter)
        return DXGI_ERROR_INVALID_CALL;

    adapter_index = 0;
    while ((hr = dxgi_factory_EnumAdapters1(iface, adapter_index, &adapter1)) == S_OK)
    {
        if (FAILED(hr = IDXGIAdapter1_GetDesc1(adapter1, &desc)))
        {
            WARN("Failed to get adapter %u desc, hr %#lx.\n", adapter_index, hr);
            ++adapter_index;
            continue;
        }

        if (desc.AdapterLuid.LowPart == luid.LowPart
                && desc.AdapterLuid.HighPart == luid.HighPart)
        {
            hr = IDXGIAdapter1_QueryInterface(adapter1, iid, adapter);
            IDXGIAdapter1_Release(adapter1);
            return hr;
        }

        IDXGIAdapter1_Release(adapter1);
        ++adapter_index;
    }
    if (hr != DXGI_ERROR_NOT_FOUND)
        WARN("Failed to enumerate adapters, hr %#lx.\n", hr);

    WARN("Adapter could not be found.\n");
    return DXGI_ERROR_NOT_FOUND;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_EnumWarpAdapter(IWineDXGIFactory *iface,
        REFIID iid, void **adapter)
{
    struct dxgi_factory *factory = impl_from_IWineDXGIFactory(iface);
    struct dxgi_adapter *adapter_object;
    HRESULT hr;

    TRACE("iface %p, iid %s, adapter %p.\n", iface, debugstr_guid(iid), adapter);

    if (!adapter)
        return DXGI_ERROR_INVALID_CALL;
    *adapter = NULL;
    if (!wined3d_get_adapter_count(factory->wined3d))
        return DXGI_ERROR_NOT_FOUND;
    if (FAILED(hr = dxgi_adapter_create(factory, 0, TRUE, &adapter_object)))
        return hr;
    hr = IWineDXGIAdapter_QueryInterface(&adapter_object->IWineDXGIAdapter_iface, iid, adapter);
    IWineDXGIAdapter_Release(&adapter_object->IWineDXGIAdapter_iface);
    return hr;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_CheckFeatureSupport(IWineDXGIFactory *iface,
        DXGI_FEATURE feature, void *feature_data, UINT data_size)
{
    TRACE("iface %p, feature %#x, feature_data %p, data_size %u.\n",
            iface, feature, feature_data, data_size);

    switch (feature)
    {
        case DXGI_FEATURE_PRESENT_ALLOW_TEARING:
            if (data_size != sizeof(BOOL))
                return DXGI_ERROR_INVALID_CALL;
            *(BOOL *)feature_data = TRUE;
            return S_OK;

        default:
            WARN("Unsupported feature %#x.\n", feature);
            return DXGI_ERROR_INVALID_CALL;
    }
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_EnumAdapterByGpuPreference(IWineDXGIFactory *iface,
        UINT adapter_idx, DXGI_GPU_PREFERENCE gpu_preference, REFIID iid, void **adapter)
{
    IDXGIAdapter1 *adapter_object;
    HRESULT hr;

    TRACE("iface %p, adapter_idx %u, gpu_preference %#x, iid %s, adapter %p.\n",
            iface, adapter_idx, gpu_preference, debugstr_guid(iid), adapter);

    if (gpu_preference != DXGI_GPU_PREFERENCE_UNSPECIFIED)
        FIXME("Ignoring GPU preference %#x.\n", gpu_preference);

    if (FAILED(hr = dxgi_factory_EnumAdapters1(iface, adapter_idx, &adapter_object)))
        return hr;

    hr = IDXGIAdapter1_QueryInterface(adapter_object, iid, adapter);
    IDXGIAdapter1_Release(adapter_object);
    return hr;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_RegisterAdaptersChangedEvent(IWineDXGIFactory *iface,
        HANDLE event, DWORD *cookie)
{
    TRACE("iface %p, event %p, cookie %p.\n", iface, event, cookie);

    return event ? dxgi_notice_add(iface, DXGI_NOTICE_ADAPTERS, event, cookie) : DXGI_ERROR_INVALID_CALL;
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_UnregisterAdaptersChangedEvent(IWineDXGIFactory *iface,
        DWORD cookie)
{
    TRACE("iface %p, cookie %#lx.\n", iface, cookie);

    return dxgi_notice_remove(iface, DXGI_NOTICE_ADAPTERS, cookie);
}

static const struct IWineDXGIFactoryVtbl dxgi_factory_vtbl =
{
    dxgi_factory_QueryInterface,
    dxgi_factory_AddRef,
    dxgi_factory_Release,
    dxgi_factory_SetPrivateData,
    dxgi_factory_SetPrivateDataInterface,
    dxgi_factory_GetPrivateData,
    dxgi_factory_GetParent,
    dxgi_factory_EnumAdapters,
    dxgi_factory_MakeWindowAssociation,
    dxgi_factory_GetWindowAssociation,
    dxgi_factory_CreateSwapChain,
    dxgi_factory_CreateSoftwareAdapter,
    /* IDXGIFactory1 methods */
    dxgi_factory_EnumAdapters1,
    dxgi_factory_IsCurrent,
    /* IDXGIFactory2 methods */
    dxgi_factory_IsWindowedStereoEnabled,
    dxgi_factory_CreateSwapChainForHwnd,
    dxgi_factory_CreateSwapChainForCoreWindow,
    dxgi_factory_GetSharedResourceAdapterLuid,
    dxgi_factory_RegisterStereoStatusWindow,
    dxgi_factory_RegisterStereoStatusEvent,
    dxgi_factory_UnregisterStereoStatus,
    dxgi_factory_RegisterOcclusionStatusWindow,
    dxgi_factory_RegisterOcclusionStatusEvent,
    dxgi_factory_UnregisterOcclusionStatus,
    dxgi_factory_CreateSwapChainForComposition,
    /* IDXGIFactory3 methods */
    dxgi_factory_GetCreationFlags,
    /* IDXGIFactory4 methods */
    dxgi_factory_EnumAdapterByLuid,
    dxgi_factory_EnumWarpAdapter,
    /* IDXIGFactory5 methods */
    dxgi_factory_CheckFeatureSupport,
    /* IDXGIFactory6 methods */
    dxgi_factory_EnumAdapterByGpuPreference,
    /* IDXGIFactory7 methods */
    dxgi_factory_RegisterAdaptersChangedEvent,
    dxgi_factory_UnregisterAdaptersChangedEvent,
};

struct dxgi_factory *unsafe_impl_from_IDXGIFactory(IDXGIFactory *iface)
{
    IWineDXGIFactory *wine_factory;
    struct dxgi_factory *factory;
    HRESULT hr;

    if (!iface)
        return NULL;
    if (FAILED(hr = IDXGIFactory_QueryInterface(iface, &IID_IWineDXGIFactory, (void **)&wine_factory)))
    {
        ERR("Failed to get IWineDXGIFactory interface, hr %#lx.\n", hr);
        return NULL;
    }
    assert(wine_factory->lpVtbl == &dxgi_factory_vtbl);
    factory = CONTAINING_RECORD(wine_factory, struct dxgi_factory, IWineDXGIFactory_iface);
    IWineDXGIFactory_Release(wine_factory);
    return factory;
}

/* MyOS (0302): IDXGIFactoryMedia, swap chains for the handle of a composition surface (DCompositionCreateSurfaceHandle) */
static struct dxgi_factory *impl_from_IDXGIFactoryMedia(IDXGIFactoryMedia *iface)
{
    return CONTAINING_RECORD(iface, struct dxgi_factory, IDXGIFactoryMedia_iface);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_media_QueryInterface(IDXGIFactoryMedia *iface, REFIID iid, void **out)
{
    return IWineDXGIFactory_QueryInterface(&impl_from_IDXGIFactoryMedia(iface)->IWineDXGIFactory_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE dxgi_factory_media_AddRef(IDXGIFactoryMedia *iface)
{
    return IWineDXGIFactory_AddRef(&impl_from_IDXGIFactoryMedia(iface)->IWineDXGIFactory_iface);
}

static ULONG STDMETHODCALLTYPE dxgi_factory_media_Release(IDXGIFactoryMedia *iface)
{
    return IWineDXGIFactory_Release(&impl_from_IDXGIFactoryMedia(iface)->IWineDXGIFactory_iface);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_media_CreateSwapChainForCompositionSurfaceHandle(IDXGIFactoryMedia *iface,
        IUnknown *device, HANDLE surface, const DXGI_SWAP_CHAIN_DESC1 *desc, IDXGIOutput *output, IDXGISwapChain1 **swapchain)
{
    struct composition_page *page;
    BOOL taken, writable;
    HRESULT hr;

    TRACE("iface %p, device %p, surface %p, desc %p, output %p, swapchain %p.\n", iface, device, surface, desc, output, swapchain);

    if (surface && device && desc && swapchain && desc->Width && desc->Height)
    {
        *swapchain = NULL;
        if (FAILED(hr = composition_page_open(surface, &page)))
            return hr;
        taken = !!page->swapchain;
        writable = !!(page->rights & 2);
        UnmapViewOfFile(page);
        if (!writable)
            return E_ACCESSDENIED;
        if (taken)
            return DXGI_ERROR_ALREADY_EXISTS;
    }
    return dxgi_factory_composition_swapchain(&impl_from_IDXGIFactoryMedia(iface)->IWineDXGIFactory_iface, device, surface, desc,
            output, swapchain);
}

static HRESULT STDMETHODCALLTYPE dxgi_factory_media_CreateDecodeSwapChainForCompositionSurfaceHandle(IDXGIFactoryMedia *iface,
        IUnknown *device, HANDLE surface, DXGI_DECODE_SWAP_CHAIN_DESC *desc, IDXGIResource *buffers, IDXGIOutput *output,
        IDXGIDecodeSwapChain **swapchain)
{
    ERR("iface %p, device %p, surface %p: a swap chain over a decoder's pictures does not exist here.\n", iface, device, surface);

    if (swapchain)
        *swapchain = NULL;
    return DXGI_ERROR_UNSUPPORTED;
}

static const struct IDXGIFactoryMediaVtbl dxgi_factory_media_vtbl =
{
    dxgi_factory_media_QueryInterface,
    dxgi_factory_media_AddRef,
    dxgi_factory_media_Release,
    dxgi_factory_media_CreateSwapChainForCompositionSurfaceHandle,
    dxgi_factory_media_CreateDecodeSwapChainForCompositionSurfaceHandle,
};

static HRESULT dxgi_factory_init(struct dxgi_factory *factory, BOOL extended, BOOL from_driver)
{
    factory->IWineDXGIFactory_iface.lpVtbl = &dxgi_factory_vtbl;
    factory->IDXGIFactoryMedia_iface.lpVtbl = &dxgi_factory_media_vtbl;
    factory->refcount = 1;
    wined3d_private_store_init(&factory->private_store);

    /* MyOS (0376): Vulkan's loader wants the list of the cards and holds its own lock while it asks.  No 3D for that (it may be Mesa's, over
     * Vulkan again) and no waiting for a thread of ours which is in Vulkan: they waited for each other (chrome://gpu, Direct3D 12). */
    if (from_driver == 2)
        factory->wined3d = wined3d_create(WINED3D_CALLED_BY_LOADER);
    else
    /* MyOS (0087): break recursion when a hardware Vulkan/Zink ICD calls CreateDXGIFactory1
     * while wined3d_create(0) is initializing the 3D backend.
     * (0243): that is a call of the same thread, or one of a driver's own threads.  Two threads of a program may make
     * their devices at the same time (wined3d opens its lock while it is in the driver). */
    {
        DWORD flags = from_driver ? WINED3D_CALLED_BY_DRIVER : 0, tid = GetCurrentThreadId();
        static DWORD inside[32];
        unsigned int i, place = ARRAY_SIZE(inside);

        wined3d_mutex_lock();
        for (i = 0; i < ARRAY_SIZE(inside); ++i)
        {
            if (!inside[i])
                place = i;
            else if (from_driver || inside[i] == tid)
                flags |= WINED3D_NO3D;
        }
        if (flags & WINED3D_NO3D)
            place = ARRAY_SIZE(inside);
        if (place < ARRAY_SIZE(inside))
            inside[place] = tid;
        factory->wined3d = wined3d_create(flags);
        if (place < ARRAY_SIZE(inside))
            inside[place] = 0;
        wined3d_mutex_unlock();
    }
    if (!factory->wined3d)
    {
        wined3d_private_store_cleanup(&factory->private_store);
        return DXGI_ERROR_UNSUPPORTED;
    }

    factory->extended = extended;

    return S_OK;
}

HRESULT dxgi_factory_create(REFIID riid, void **factory, BOOL extended, BOOL from_driver)
{
    struct dxgi_factory *object;
    HRESULT hr;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;

    if (FAILED(hr = dxgi_factory_init(object, extended, from_driver)))
    {
        WARN("Failed to initialize factory, hr %#lx.\n", hr);
        free(object);
        return hr;
    }

    TRACE("Created factory %p.\n", object);

    hr = IWineDXGIFactory_QueryInterface(&object->IWineDXGIFactory_iface, riid, factory);
    IWineDXGIFactory_Release(&object->IWineDXGIFactory_iface);
    return hr;
}

HWND dxgi_factory_get_device_window(struct dxgi_factory *factory)
{
    wined3d_mutex_lock();

    if (!factory->device_window)
    {
        if (!(factory->device_window = CreateWindowA("static", "DXGI device window",
                WS_DISABLED, 0, 0, 0, 0, NULL, NULL, NULL, NULL)))
        {
            wined3d_mutex_unlock();
            ERR("Failed to create a window.\n");
            return NULL;
        }
        SetWindowPos(factory->device_window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        TRACE("Created device window %p for factory %p.\n", factory->device_window, factory);
    }

    wined3d_mutex_unlock();

    return factory->device_window;
}
