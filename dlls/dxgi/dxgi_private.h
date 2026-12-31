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
 */

#ifndef __WINE_DXGI_PRIVATE_H
#define __WINE_DXGI_PRIVATE_H

#include "wine/debug.h"

#include <assert.h>

#define COBJMACROS
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "objbase.h"
#include "winnls.h"

#include "dxgi1_6.h"
#include "d3d10_1.h"
#include "d3d12.h"
#ifdef DXGI_INIT_GUID
#include "initguid.h"
#endif
#include "wine/wined3d.h"
#include "wine/winedxgi.h"
#include "wine/list.h"

enum dxgi_frame_latency
{
    DXGI_FRAME_LATENCY_MAX     = 16,
};

/* Layered device */
enum dxgi_device_layer_id
{
    DXGI_DEVICE_LAYER_DEBUG1        = 0x8,
    DXGI_DEVICE_LAYER_THREAD_SAFE   = 0x10,
    DXGI_DEVICE_LAYER_DEBUG2        = 0x20,
    DXGI_DEVICE_LAYER_SWITCH_TO_REF = 0x30,
    DXGI_DEVICE_LAYER_D3D10_DEVICE  = 0xffffffff,
};

struct layer_get_size_args
{
    DWORD unknown0;
    DWORD unknown1;
    DWORD *unknown2;
    DWORD *unknown3;
    IDXGIAdapter *adapter;
    WORD interface_major;
    WORD interface_minor;
    WORD version_build;
    WORD version_revision;
};

struct dxgi_device_layer
{
    enum dxgi_device_layer_id id;
    HRESULT (WINAPI *init)(enum dxgi_device_layer_id id, DWORD *count, DWORD *values);
    UINT (WINAPI *get_size)(enum dxgi_device_layer_id id, struct layer_get_size_args *args, DWORD unknown0);
    HRESULT (WINAPI *create)(enum dxgi_device_layer_id id, void **layer_base, DWORD unknown0,
            void *device_object, REFIID riid, void **device_layer);
};

/* TRACE helper functions */
const char *debug_dxgi_format(DXGI_FORMAT format);
const char *debug_dxgi_mode(const DXGI_MODE_DESC *desc);
const char *debug_dxgi_mode1(const DXGI_MODE_DESC1 *desc);
void dump_feature_levels(const D3D_FEATURE_LEVEL *feature_levels, unsigned int level_count);

DXGI_FORMAT dxgi_format_from_wined3dformat(enum wined3d_format_id format);
enum wined3d_format_id wined3dformat_from_dxgi_format(DXGI_FORMAT format);
void dxgi_sample_desc_from_wined3d(DXGI_SAMPLE_DESC *desc,
        enum wined3d_multisample_type wined3d_type, unsigned int wined3d_quality);
void wined3d_sample_desc_from_dxgi(enum wined3d_multisample_type *wined3d_type,
        unsigned int *wined3d_quality, const DXGI_SAMPLE_DESC *dxgi_desc);
void wined3d_display_mode_from_dxgi(struct wined3d_display_mode *wined3d_mode,
        const DXGI_MODE_DESC *mode);
void wined3d_display_mode_from_dxgi1(struct wined3d_display_mode *wined3d_mode,
        const DXGI_MODE_DESC1 *mode);
DXGI_USAGE dxgi_usage_from_wined3d_bind_flags(unsigned int wined3d_bind_flags);
unsigned int wined3d_bind_flags_from_dxgi_usage(DXGI_USAGE usage);
unsigned int dxgi_swapchain_flags_from_wined3d(unsigned int wined3d_flags);
HRESULT dxgi_get_output_from_window(IWineDXGIFactory *factory, HWND window, IDXGIOutput **dxgi_output)
       ;
HRESULT wined3d_swapchain_desc_from_dxgi(struct wined3d_swapchain_desc *wined3d_desc,
        IDXGIOutput *dxgi_containing_output, HWND window, const DXGI_SWAP_CHAIN_DESC1 *dxgi_desc,
        const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *dxgi_fullscreen_desc);

HRESULT dxgi_get_private_data(struct wined3d_private_store *store,
        REFGUID guid, UINT *data_size, void *data);
HRESULT dxgi_set_private_data(struct wined3d_private_store *store,
        REFGUID guid, UINT data_size, const void *data);
HRESULT dxgi_set_private_data_interface(struct wined3d_private_store *store,
        REFGUID guid, const IUnknown *object);

/* IDXGIFactory */
struct dxgi_factory
{
    IWineDXGIFactory IWineDXGIFactory_iface;
    LONG refcount;
    struct wined3d_private_store private_store;
    struct wined3d *wined3d;
    BOOL extended;
    HWND device_window;
    struct dxgi_notice *notices;    /* MyOS (0244) */
    IDXGIFactoryMedia IDXGIFactoryMedia_iface;      /* MyOS (0302) */
};

HRESULT dxgi_factory_create(REFIID riid, void **factory, BOOL extended, BOOL from_driver);
HWND dxgi_factory_get_device_window(struct dxgi_factory *factory);
struct dxgi_factory *unsafe_impl_from_IDXGIFactory(IDXGIFactory *iface);

/* IDXGIDevice */
struct dxgi_device
{
    IWineDXGIDevice IWineDXGIDevice_iface;
    IWineDXGISwapChainFactory IWineDXGISwapChainFactory_iface;
    IUnknown *child_layer;
    LONG refcount;
    struct wined3d_private_store private_store;
    struct wined3d_device *wined3d_device;
    struct wined3d_swapchain *implicit_swapchain;
    IWineDXGIAdapter *adapter;
};

HRESULT dxgi_device_init(struct dxgi_device *device, struct dxgi_device_layer *layer,
        IDXGIFactory *factory, IDXGIAdapter *adapter, unsigned int flags,
        const D3D_FEATURE_LEVEL *feature_levels, unsigned int level_count);

/* IDXGIOutput */
struct dxgi_output
{
    IDXGIOutput6 IDXGIOutput6_iface;
    LONG refcount;
    struct wined3d_output *wined3d_output;
    struct wined3d_private_store private_store;
    struct dxgi_adapter *adapter;
};

HRESULT dxgi_output_create(struct dxgi_adapter *adapter, unsigned int output_idx,
        struct dxgi_output **output);
struct dxgi_output *unsafe_impl_from_IDXGIOutput(IDXGIOutput *iface);

/* IDXGIAdapter */
struct dxgi_adapter
{
    IWineDXGIAdapter IWineDXGIAdapter_iface;
    LONG refcount;
    struct wined3d_adapter *wined3d_adapter;
    struct wined3d_private_store private_store;
    UINT ordinal;
    BOOL software;      /* MyOS (0208): the "Microsoft Basic Render Driver" at the end of the list, without outputs */
    struct dxgi_factory *factory;
};

HRESULT dxgi_adapter_create(struct dxgi_factory *factory, UINT ordinal, BOOL software,
        struct dxgi_adapter **adapter);
struct dxgi_adapter *unsafe_impl_from_IDXGIAdapter(IDXGIAdapter *iface);

/* IDXGISwapChain */
struct d3d11_swapchain
{
    IDXGISwapChain4 IDXGISwapChain4_iface;
    LONG refcount;
    struct wined3d_private_store private_store;
    struct wined3d_swapchain *wined3d_swapchain;
    struct wined3d_swapchain_state_parent state_parent;
    IWineDXGIDevice *device;
    IWineDXGIFactory *factory;

    IDXGIOutput *target;
    LONG present_count;
    LONG in_set_fullscreen_state;
    /* MyOS (0162): counts the frames a program may still queue; made when it asks for the waitable object */
    HANDLE frame_latency_semaphore;
    LONG frame_latency;
    /* MyOS (0277): a swap chain for composition */
    IUnknown partner_iface;             /* what the composition engine of the Windows App SDK asks for; not all of IUnknown's rest */
    BOOL composition;
    DXGI_ALPHA_MODE alpha;              /* as the program has asked for them */
    DXGI_SWAP_EFFECT effect;
    DXGI_SCALING scaling;
    DXGI_MATRIX_3X2_F matrix;
    UINT source_width, source_height;   /* ~0u: all of it */
    HANDLE surface_handle;
    struct composition_page *surface_page;
    /* MyOS (0288): its buffers are flipped; the window server knows it for this window */
    BOOL flips;
    HWND pictures_window;
};

void dxgi_window_shows_pictures(HWND *shown, HWND window, const void *swapchain, BOOL clear);

/* The memory behind the handle of such a swap chain; dcomp/tree.c looks into it. */
struct composition_page
{
    DWORD magic;
    DWORD process;
    ULONGLONG swapchain;                /* IDXGISwapChain1 *, 0 when it is gone */
    DWORD rights, reserved;             /* MyOS (0302): COMPOSITIONOBJECT_*, what the handle was made with */
};
#define COMPOSITION_PAGE_MAGIC 0x43536d79

void d3d11_swapchain_for_composition(IDXGISwapChain1 *iface, const DXGI_SWAP_CHAIN_DESC1 *desc);
HRESULT d3d11_swapchain_for_handle(IDXGISwapChain1 *iface, HANDLE handle);
HRESULT composition_page_open(HANDLE handle, struct composition_page **page);

HRESULT d3d11_swapchain_init(struct d3d11_swapchain *swapchain, struct dxgi_device *device,
        struct wined3d_swapchain_desc *desc);

HRESULT d3d12_swapchain_create(IWineDXGIFactory *factory, ID3D12CommandQueue *queue, HWND window,
        const DXGI_SWAP_CHAIN_DESC1 *swapchain_desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen_desc,
        IDXGISwapChain1 **swapchain);

BOOL dxgi_validate_swapchain_desc(const DXGI_SWAP_CHAIN_DESC1 *desc);

/* IDXGISurface/IDXGIResource */
struct dxgi_resource
{
    IDXGISurface2 IDXGISurface2_iface;
    IDXGIResource1 IDXGIResource1_iface;
    IUnknown IUnknown_iface;
    IUnknown *outer_unknown;
    LONG refcount;
    struct wined3d_private_store private_store;
    IDXGIDevice *device;
    IDXGIResource1 *parent_resource;
    struct wined3d_resource *wined3d_resource;
    unsigned int subresource_idx;
    HDC dc;
    /* MyOS (wine/patches/0005): shared resources inside one process */
    IDXGIKeyedMutex IDXGIKeyedMutex_iface;
    unsigned int shared_flags;
    HANDLE shared_handle;
    SRWLOCK keyed_lock;
    CONDITION_VARIABLE keyed_cv;
    UINT64 keyed_key;
    BOOL keyed_owned;
    /* MyOS (wine/patches/0029): a shared resource opened on another device is a copy there */
    struct dxgi_resource *origin;   /* the resource the shared handle names; NULL for that one itself */
    struct dxgi_resource *holder;   /* origin only: whose texture has the current content */
    LONG version;                   /* origin only: counts hand-overs of the keyed mutex */
    LONG seen;                      /* the version this resource's own texture has */
    /* MyOS (wine/patches/0262): the same without a keyed mutex; dxgi_shared_cs protects it */
    struct list shared_entry;       /* an opened one: in dxgi_shared_copies */
    BOOL linked;
    RECT dirty;                     /* an opened one: what it has to fetch */
    unsigned int shared_layers;     /* the original one */
    BOOL guarded;                   /* and the part that is being drawn now */
    RECT guard;
};

/* MyOS: d3d11 passes D3D11_RESOURCE_MISC_SHARED* in these private bits of the usage argument of
 * IWineDXGIDevice::create_resource; the resource then answers IDXGIKeyedMutex and GetSharedHandle
 * with a handle that OpenSharedResource resolves in the same process (wine/patches/0005). */
#define DXGI_USAGE_MYOS_SHARED            0x80000000u
#define DXGI_USAGE_MYOS_SHARED_KEYEDMUTEX 0x40000000u

HRESULT dxgi_resource_init(struct dxgi_resource *resource, IDXGIDevice *device,
        IUnknown *outer, BOOL needs_surface, struct wined3d_resource *wined3d_resource,
        IDXGIResource1 *parent_resource, unsigned int subresource_index);

#endif /* __WINE_DXGI_PRIVATE_H */
