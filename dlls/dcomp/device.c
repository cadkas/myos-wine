/*
 * Copyright 2020 Nikolay Sivov for CodeWeavers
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
#include <stdarg.h>
#include <stdlib.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "objidl.h"
#include "dxgi.h"
#include "dcomp.h"
#include "wine/debug.h"

#include "dcomp_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(dcomp);

/* MyOS: a small DirectComposition - one swap chain shown in one window.
 *
 * A device makes targets (one per window) and visuals; a target has a root visual, a visual has a
 * content.  When the content of a target's root visual is a DXGI swap chain made by
 * IDXGIFactory2::CreateSwapChainForComposition, the swap chain is told the target's window
 * (private data WINE_DXGI_COMPOSITION_TARGET_WINDOW) and presents into it (dxgi/swapchain.c).
 * That is what a program does that only needs a window without a redirection surface: Chromium's
 * software compositor (viz::SoftwareOutputDeviceWinSwapChain; every WebView2 frame).
 *
 * Not here: child visuals, offsets, transforms, clips, effects, animations, surfaces - their
 * setters succeed and do nothing, their creators fail with E_NOTIMPL.
 *
 * The devices of version 2 / 3 with a tree of visuals are in tree.c.  They are given to Microsoft's
 * own libraries only (the Windows App SDK: WinUI 3), which cannot do without: browsers would send
 * every picture through them instead of the faster way they take now.  MYOS_DCOMP=1 in the
 * environment gives them to everybody, MYOS_DCOMP=0 to nobody. */

static const GUID WINE_DXGI_COMPOSITION_TARGET_WINDOW =
        {0xa1c6e2f0, 0x5d3b, 0x4f6e, {0x9a, 0x27, 0x4d, 0x59, 0x4f, 0x53, 0x00, 0x01}};

static CRITICAL_SECTION dcomp_cs;
static CRITICAL_SECTION_DEBUG dcomp_cs_debug =
{
    0, 0, &dcomp_cs,
    { &dcomp_cs_debug.ProcessLocksList, &dcomp_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": dcomp_cs") }
};
static CRITICAL_SECTION dcomp_cs = { &dcomp_cs_debug, -1, 0, 0, 0, 0 };

struct composition_target;

struct composition_visual
{
    IDCompositionVisual2 IDCompositionVisual2_iface;
    LONG ref;
    IUnknown *content;
    struct composition_target *target;      /* the target this visual is the root of; not a reference */
};

struct composition_target
{
    IDCompositionTarget IDCompositionTarget_iface;
    LONG ref;
    HWND hwnd;
    struct composition_visual *root;        /* a reference */
};

struct composition_device
{
    IDCompositionDevice IDCompositionDevice_iface;
    LONG ref;
};

/* tell the swap chain that is the content of a target's root visual which window shows it
 * (window NULL: none any more).  dcomp_cs held. */
static void visual_bind_content(struct composition_visual *visual, HWND window)
{
    IDXGISwapChain *swapchain;

    if (!visual->content) return;
    if (FAILED(IUnknown_QueryInterface(visual->content, &IID_IDXGISwapChain, (void **)&swapchain))) return;
    if (window) IDXGISwapChain_SetPrivateData(swapchain, &WINE_DXGI_COMPOSITION_TARGET_WINDOW, sizeof(window), &window);
    else IDXGISwapChain_SetPrivateData(swapchain, &WINE_DXGI_COMPOSITION_TARGET_WINDOW, 0, NULL);
    TRACE("swap chain %p -> window %p.\n", swapchain, window);
    IDXGISwapChain_Release(swapchain);
}

/* ---- visual ---- */

static inline struct composition_visual *impl_from_IDCompositionVisual2(IDCompositionVisual2 *iface)
{
    return CONTAINING_RECORD(iface, struct composition_visual, IDCompositionVisual2_iface);
}

static HRESULT STDMETHODCALLTYPE visual_QueryInterface(IDCompositionVisual2 *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDCompositionVisual)
            || IsEqualGUID(iid, &IID_IDCompositionVisual2))
    {
        IDCompositionVisual2_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    WARN("%s not implemented.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE visual_AddRef(IDCompositionVisual2 *iface)
{
    return InterlockedIncrement(&impl_from_IDCompositionVisual2(iface)->ref);
}

static ULONG STDMETHODCALLTYPE visual_Release(IDCompositionVisual2 *iface)
{
    struct composition_visual *visual = impl_from_IDCompositionVisual2(iface);
    ULONG ref = InterlockedDecrement(&visual->ref);

    if (!ref)
    {
        if (visual->content) IUnknown_Release(visual->content);
        free(visual);
    }
    return ref;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetXAnimation(IDCompositionVisual2 *iface, IDCompositionAnimation *animation)
{
    FIXME("iface %p, animation %p stub!\n", iface, animation);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetX(IDCompositionVisual2 *iface, float offset)
{
    if (offset != 0.0f) FIXME("iface %p, offset %.8e ignored.\n", iface, offset);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetYAnimation(IDCompositionVisual2 *iface, IDCompositionAnimation *animation)
{
    FIXME("iface %p, animation %p stub!\n", iface, animation);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetOffsetY(IDCompositionVisual2 *iface, float offset)
{
    if (offset != 0.0f) FIXME("iface %p, offset %.8e ignored.\n", iface, offset);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetTransformObject(IDCompositionVisual2 *iface, IDCompositionTransform *transform)
{
    if (transform) FIXME("iface %p, transform %p ignored.\n", iface, transform);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetTransform(IDCompositionVisual2 *iface, const D2D_MATRIX_3X2_F *matrix)
{
    FIXME("iface %p, matrix %p ignored.\n", iface, matrix);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetTransformParent(IDCompositionVisual2 *iface, IDCompositionVisual *parent)
{
    if (parent) FIXME("iface %p, parent %p ignored.\n", iface, parent);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetEffect(IDCompositionVisual2 *iface, IDCompositionEffect *effect)
{
    if (effect) FIXME("iface %p, effect %p ignored.\n", iface, effect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetBitmapInterpolationMode(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_BITMAP_INTERPOLATION_MODE mode)
{
    TRACE("iface %p, mode %d.\n", iface, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetBorderMode(IDCompositionVisual2 *iface, enum DCOMPOSITION_BORDER_MODE mode)
{
    TRACE("iface %p, mode %d.\n", iface, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetClipObject(IDCompositionVisual2 *iface, IDCompositionClip *clip)
{
    if (clip) FIXME("iface %p, clip %p ignored.\n", iface, clip);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetClip(IDCompositionVisual2 *iface, const D2D_RECT_F *rect)
{
    FIXME("iface %p, rect %p ignored.\n", iface, rect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetContent(IDCompositionVisual2 *iface, IUnknown *content)
{
    struct composition_visual *visual = impl_from_IDCompositionVisual2(iface);

    TRACE("iface %p, content %p.\n", iface, content);

    EnterCriticalSection(&dcomp_cs);
    if (visual->content)
    {
        if (visual->target) visual_bind_content(visual, NULL);
        IUnknown_Release(visual->content);
    }
    if ((visual->content = content))
    {
        IUnknown_AddRef(content);
        if (visual->target) visual_bind_content(visual, visual->target->hwnd);
    }
    LeaveCriticalSection(&dcomp_cs);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_AddVisual(IDCompositionVisual2 *iface, IDCompositionVisual *child,
        BOOL insert_above, IDCompositionVisual *reference)
{
    FIXME("iface %p, child %p, insert_above %d, reference %p: child visuals are not shown.\n",
            iface, child, insert_above, reference);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_RemoveVisual(IDCompositionVisual2 *iface, IDCompositionVisual *child)
{
    TRACE("iface %p, child %p.\n", iface, child);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_RemoveAllVisuals(IDCompositionVisual2 *iface)
{
    TRACE("iface %p.\n", iface);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetCompositeMode(IDCompositionVisual2 *iface, enum DCOMPOSITION_COMPOSITE_MODE mode)
{
    TRACE("iface %p, mode %d.\n", iface, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetOpacityMode(IDCompositionVisual2 *iface, enum DCOMPOSITION_OPACITY_MODE mode)
{
    TRACE("iface %p, mode %d.\n", iface, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE visual_SetBackFaceVisibility(IDCompositionVisual2 *iface,
        enum DCOMPOSITION_BACKFACE_VISIBILITY visibility)
{
    TRACE("iface %p, visibility %d.\n", iface, visibility);
    return S_OK;
}

static const struct IDCompositionVisual2Vtbl visual_vtbl =
{
    visual_QueryInterface,
    visual_AddRef,
    visual_Release,
    visual_SetOffsetXAnimation,
    visual_SetOffsetX,
    visual_SetOffsetYAnimation,
    visual_SetOffsetY,
    visual_SetTransformObject,
    visual_SetTransform,
    visual_SetTransformParent,
    visual_SetEffect,
    visual_SetBitmapInterpolationMode,
    visual_SetBorderMode,
    visual_SetClipObject,
    visual_SetClip,
    visual_SetContent,
    visual_AddVisual,
    visual_RemoveVisual,
    visual_RemoveAllVisuals,
    visual_SetCompositeMode,
    visual_SetOpacityMode,
    visual_SetBackFaceVisibility,
};

/* ---- target ---- */

static inline struct composition_target *impl_from_IDCompositionTarget(IDCompositionTarget *iface)
{
    return CONTAINING_RECORD(iface, struct composition_target, IDCompositionTarget_iface);
}

static HRESULT STDMETHODCALLTYPE target_QueryInterface(IDCompositionTarget *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDCompositionTarget))
    {
        IDCompositionTarget_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    WARN("%s not implemented.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE target_AddRef(IDCompositionTarget *iface)
{
    return InterlockedIncrement(&impl_from_IDCompositionTarget(iface)->ref);
}

/* dcomp_cs held */
static void target_set_root(struct composition_target *target, struct composition_visual *root)
{
    if (target->root)
    {
        visual_bind_content(target->root, NULL);
        target->root->target = NULL;
        IDCompositionVisual2_Release(&target->root->IDCompositionVisual2_iface);
    }
    if ((target->root = root))
    {
        IDCompositionVisual2_AddRef(&root->IDCompositionVisual2_iface);
        root->target = target;
        visual_bind_content(root, target->hwnd);
    }
}

static ULONG STDMETHODCALLTYPE target_Release(IDCompositionTarget *iface)
{
    struct composition_target *target = impl_from_IDCompositionTarget(iface);
    ULONG ref = InterlockedDecrement(&target->ref);

    if (!ref)
    {
        EnterCriticalSection(&dcomp_cs);
        target_set_root(target, NULL);
        LeaveCriticalSection(&dcomp_cs);
        free(target);
    }
    return ref;
}

static HRESULT STDMETHODCALLTYPE target_SetRoot(IDCompositionTarget *iface, IDCompositionVisual *visual)
{
    struct composition_target *target = impl_from_IDCompositionTarget(iface);
    struct composition_visual *root = NULL;

    TRACE("iface %p, visual %p.\n", iface, visual);

    if (visual)
    {
        if (visual->lpVtbl != (const IDCompositionVisualVtbl *)&visual_vtbl) return E_INVALIDARG;
        root = impl_from_IDCompositionVisual2((IDCompositionVisual2 *)visual);
    }
    EnterCriticalSection(&dcomp_cs);
    target_set_root(target, root);
    LeaveCriticalSection(&dcomp_cs);
    return S_OK;
}

static const struct IDCompositionTargetVtbl target_vtbl =
{
    target_QueryInterface,
    target_AddRef,
    target_Release,
    target_SetRoot,
};

/* ---- device ---- */

static inline struct composition_device *impl_from_IDCompositionDevice(IDCompositionDevice *iface)
{
    return CONTAINING_RECORD(iface, struct composition_device, IDCompositionDevice_iface);
}

static HRESULT STDMETHODCALLTYPE device_QueryInterface(IDCompositionDevice *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IDCompositionDevice))
    {
        IDCompositionDevice_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    WARN("%s not implemented.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE device_AddRef(IDCompositionDevice *iface)
{
    return InterlockedIncrement(&impl_from_IDCompositionDevice(iface)->ref);
}

static ULONG STDMETHODCALLTYPE device_Release(IDCompositionDevice *iface)
{
    struct composition_device *device = impl_from_IDCompositionDevice(iface);
    ULONG ref = InterlockedDecrement(&device->ref);

    if (!ref) free(device);
    return ref;
}

static HRESULT STDMETHODCALLTYPE device_Commit(IDCompositionDevice *iface)
{
    TRACE("iface %p.\n", iface);
    return S_OK;        /* every change takes effect when it is made */
}

static HRESULT STDMETHODCALLTYPE device_WaitForCommitCompletion(IDCompositionDevice *iface)
{
    TRACE("iface %p.\n", iface);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_GetFrameStatistics(IDCompositionDevice *iface, DCOMPOSITION_FRAME_STATISTICS *statistics)
{
    FIXME("iface %p, statistics %p stub!\n", iface, statistics);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateTargetForHwnd(IDCompositionDevice *iface, HWND hwnd, BOOL topmost,
        IDCompositionTarget **out)
{
    struct composition_target *target;

    TRACE("iface %p, hwnd %p, topmost %d, out %p.\n", iface, hwnd, topmost, out);

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!hwnd) return E_INVALIDARG;      /* no user32 import: the window is checked when a frame is presented */
    if (!(target = calloc(1, sizeof(*target)))) return E_OUTOFMEMORY;
    target->IDCompositionTarget_iface.lpVtbl = &target_vtbl;
    target->ref = 1;
    target->hwnd = hwnd;
    *out = &target->IDCompositionTarget_iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_CreateVisual(IDCompositionDevice *iface, IDCompositionVisual **out)
{
    struct composition_visual *visual;

    TRACE("iface %p, out %p.\n", iface, out);

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!(visual = calloc(1, sizeof(*visual)))) return E_OUTOFMEMORY;
    visual->IDCompositionVisual2_iface.lpVtbl = &visual_vtbl;
    visual->ref = 1;
    *out = (IDCompositionVisual *)&visual->IDCompositionVisual2_iface;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE device_CreateSurface(IDCompositionDevice *iface, UINT width, UINT height,
        DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode, IDCompositionSurface **surface)
{
    FIXME("iface %p, %ux%u, format %#x, alpha_mode %#x, surface %p stub!\n", iface, width, height, format, alpha_mode, surface);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateVirtualSurface(IDCompositionDevice *iface, UINT width, UINT height,
        DXGI_FORMAT format, DXGI_ALPHA_MODE alpha_mode, IDCompositionVirtualSurface **surface)
{
    FIXME("iface %p, %ux%u, format %#x, alpha_mode %#x, surface %p stub!\n", iface, width, height, format, alpha_mode, surface);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateSurfaceFromHandle(IDCompositionDevice *iface, HANDLE handle, IUnknown **surface)
{
    FIXME("iface %p, handle %p, surface %p stub!\n", iface, handle, surface);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CreateSurfaceFromHwnd(IDCompositionDevice *iface, HWND hwnd, IUnknown **surface)
{
    FIXME("iface %p, hwnd %p, surface %p stub!\n", iface, hwnd, surface);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_create_stub(IDCompositionDevice *iface, void **out)
{
    FIXME("iface %p, out %p: transforms, effects, clips and animations are not implemented.\n", iface, out);
    if (out) *out = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_create_group_stub(IDCompositionDevice *iface, void **elements, UINT count, void **out)
{
    FIXME("iface %p, elements %p, count %u, out %p stub!\n", iface, elements, count, out);
    if (out) *out = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE device_CheckDeviceState(IDCompositionDevice *iface, BOOL *valid)
{
    TRACE("iface %p, valid %p.\n", iface, valid);
    if (!valid) return E_INVALIDARG;
    *valid = TRUE;
    return S_OK;
}

static const struct IDCompositionDeviceVtbl device_vtbl =
{
    device_QueryInterface,
    device_AddRef,
    device_Release,
    device_Commit,
    device_WaitForCommitCompletion,
    device_GetFrameStatistics,
    device_CreateTargetForHwnd,
    device_CreateVisual,
    device_CreateSurface,
    device_CreateVirtualSurface,
    device_CreateSurfaceFromHandle,
    device_CreateSurfaceFromHwnd,
    (void *)device_create_stub,         /* CreateTranslateTransform */
    (void *)device_create_stub,         /* CreateScaleTransform */
    (void *)device_create_stub,         /* CreateRotateTransform */
    (void *)device_create_stub,         /* CreateSkewTransform */
    (void *)device_create_stub,         /* CreateMatrixTransform */
    (void *)device_create_group_stub,   /* CreateTransformGroup */
    (void *)device_create_stub,         /* CreateTranslateTransform3D */
    (void *)device_create_stub,         /* CreateScaleTransform3D */
    (void *)device_create_stub,         /* CreateRotateTransform3D */
    (void *)device_create_stub,         /* CreateMatrixTransform3D */
    (void *)device_create_group_stub,   /* CreateTransform3DGroup */
    (void *)device_create_stub,         /* CreateEffectGroup */
    (void *)device_create_stub,         /* CreateRectangleClip */
    (void *)device_create_stub,         /* CreateAnimation */
    device_CheckDeviceState,
};

HRESULT WINAPI DCompositionCreateDevice(IDXGIDevice *dxgi_device, REFIID iid, void **out)
{
    struct composition_device *device;
    HRESULT hr;

    TRACE("%p, %s, %p.\n", dxgi_device, debugstr_guid(iid), out);

    if (!out) return E_INVALIDARG;
    *out = NULL;
    if (!(device = calloc(1, sizeof(*device)))) return E_OUTOFMEMORY;
    device->IDCompositionDevice_iface.lpVtbl = &device_vtbl;
    device->ref = 1;
    hr = IDCompositionDevice_QueryInterface(&device->IDCompositionDevice_iface, iid, out);
    IDCompositionDevice_Release(&device->IDCompositionDevice_iface);
    return hr;
}

/* may the code that calls have a device with a tree? */
static BOOL is_web_view_browser(void)
{
    /* the browser of a WebView2 control (msedgewebview2.exe without --type=): it hands its window over to the program with the
     * control in a tree; its helpers and the browsers themselves draw into windows */
    const WCHAR *line = GetCommandLineW();

    return wcsstr(line, L"--embedded-browser-webview=1") && !wcsstr(line, L"--type=");
}

static BOOL may_have_tree(const void *caller)
{
    WCHAR path[MAX_PATH], *name;
    HMODULE module;

    if (GetEnvironmentVariableW(L"MYOS_DCOMP", path, ARRAY_SIZE(path)))
        return path[0] != '0';
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            caller, &module) || !GetModuleFileNameW(module, path, ARRAY_SIZE(path)))
        return FALSE;
    path[ARRAY_SIZE(path) - 1] = 0;
    name = wcsrchr(path, '\\');
    name = name ? name + 1 : path;
    return !wcsicmp(name, L"dwmcorei.dll") || !wcsicmp(name, L"dcompi.dll") || !wcsnicmp(name, L"Microsoft.", 10)
            || !wcsicmp(name, L"EmbeddedBrowserWebView.dll")
            || !wcsicmp(name, L"windows.ui.xaml.dll")  /* MyOS (0316): it hangs the browser's picture into the tree of an old program */
            || (!wcsicmp(name, L"msedge.dll") && is_web_view_browser());
}

static HRESULT create_tree_device(IUnknown *rendering_device, unsigned int version, REFIID iid, void **device,
        const void *caller)
{
    if (!device) return E_INVALIDARG;
    *device = NULL;
    TRACE("device of version %u for %p: %d.\n", version, caller, may_have_tree(caller));
    if (!may_have_tree(caller))
    {
        FIXME("%p, %s, %p: only Microsoft's own libraries get this device.\n", rendering_device, debugstr_guid(iid), device);
        return E_NOTIMPL;
    }
    return tree_device_create(rendering_device, version, iid, device);
}

HRESULT WINAPI DCompositionCreateDevice2(IUnknown *rendering_device, REFIID iid, void **device)
{
    TRACE("%p, %s, %p.\n", rendering_device, debugstr_guid(iid), device);

    return create_tree_device(rendering_device, 2, iid, device, __builtin_return_address(0));
}

HRESULT WINAPI DCompositionCreateDevice3(IUnknown *rendering_device, REFIID iid, void **device)
{
    TRACE("%p, %s, %p.\n", rendering_device, debugstr_guid(iid), device);

    return create_tree_device(rendering_device, 3, iid, device, __builtin_return_address(0));
}
