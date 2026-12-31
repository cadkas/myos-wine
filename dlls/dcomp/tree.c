/*
 * DirectComposition with a tree of visuals: the devices of version 2 and 3.
 *
 * Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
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

/* On Windows the desktop window manager keeps these trees and draws them with everything else on the screen.  Here the
 * program does it itself: Commit() walks the tree of each window, draws it with Direct2D on the device the contents
 * live on, and presents the result in the window.
 *
 * Contents are surfaces (one texture each), plain colours and other trees.  Commit() returns at once, as on Windows;
 * the commit counts as shown at the next tick of a clock with 60 ticks a second - programs that draw one picture after
 * the other wait for that.
 *
 * A swap chain for composition is a surface, too: each picture it presents is copied into one (chain_picture).
 *
 * Not here: animations run (a property gets the value its animation ends with), 3D (only the flat part of a matrix),
 * round corners of clips, effects other than opacity, trees of other processes. */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define COBJMACROS
#define INITGUID
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winreg.h"
#include "objidl.h"
#include "dxgi1_3.h"
#include "d3d11_4.h"
#include "d2d1_3.h"
#include "dcomp.h"
#include "wine/debug.h"
#include "wine/list.h"

#include "dcomp_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(dcomp);

DEFINE_GUID(IID_dc_device3,       0x0987cb06, 0xf916, 0x48bf, 0x8d, 0x35, 0xce, 0x76, 0x41, 0x78, 0x1b, 0xd9);
DEFINE_GUID(IID_dc_visual_debug,  0xfed2b808, 0x5eb4, 0x43a0, 0xae, 0xa3, 0x35, 0xf6, 0x52, 0x80, 0xf9, 0x1b);
DEFINE_GUID(IID_dc_visual3,       0x2775f462, 0xb6c1, 0x4015, 0xb0, 0xbe, 0xb3, 0xe7, 0xd6, 0xa4, 0x97, 0x6d);

/* What only Microsoft's own libraries ask for (the helper library of the Windows App SDK): which function stands where
 * was read off its calls. */
DEFINE_GUID(IID_dc_device_open,   0xd14b6158, 0xc3fa, 0x4bce, 0x9c, 0x1f, 0xb6, 0x1d, 0x86, 0x65, 0xea, 0xb0);
DEFINE_GUID(IID_dc_device_shapes, 0x6083f66a, 0x8533, 0x4f7e, 0xa3, 0x7e, 0x6c, 0x22, 0x21, 0x34, 0x28, 0x0b);
DEFINE_GUID(IID_dc_device_event,  0x6b556968, 0x2d25, 0x11e2, 0x99, 0xf6, 0x8b, 0xc3, 0x60, 0x88, 0x70, 0x9b);
DEFINE_GUID(IID_dc_device_batch,  0x28d6ad3d, 0xee2a, 0x4bcd, 0x94, 0x19, 0x7d, 0x54, 0x80, 0x04, 0x35, 0xb1);
DEFINE_GUID(IID_dc_surface_size,  0x5680c979, 0x14c8, 0x48b5, 0x8b, 0x92, 0x32, 0x47, 0x37, 0x9f, 0xd9, 0x07);
DEFINE_GUID(IID_dc_visual_size,   0x2c4eef28, 0x1bc0, 0x4736, 0xb7, 0xdd, 0xb6, 0x26, 0x92, 0xf9, 0xbd, 0x67);
DEFINE_GUID(IID_dc_visual_input,  0xc12a8aa7, 0x363a, 0x4145, 0x9c, 0xc4, 0xb0, 0x11, 0xda, 0x24, 0x7d, 0x4e);

/* Our own question: is this object one of ours, and which? */
DEFINE_GUID(IID_dc_own_object,    0x4d594f53, 0x1d1b, 0x4b6a, 0x9c, 0x0e, 0x5b, 0x0b, 0x7f, 0x2a, 0x61, 0x38);

static CRITICAL_SECTION dc_cs;
static CRITICAL_SECTION_DEBUG dc_cs_debug =
{
    0, 0, &dc_cs,
    { &dc_cs_debug.ProcessLocksList, &dc_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": dc_cs") }
};
static CRITICAL_SECTION dc_cs = { &dc_cs_debug, -1, 0, 0, 0, 0 };

/* An interface of one of our objects: every interface knows its object, so one function serves many tables. */
struct face
{
    const void *vtbl;
    void *object;
};

static inline void *object_of(void *iface)
{
    return ((struct face *)iface)->object;
}

static HRESULT not_there(const char *what, unsigned int slot)
{
    ERR("%s: function %u was called and does not exist here.\n", what, slot);
    return E_NOTIMPL;
}

#define MISSING(what, n) static HRESULT WINAPI what##_##n(void *iface) { return not_there(#what, n); }

enum kind
{
    KIND_DEVICE,
    KIND_FACTORY,
    KIND_TARGET,
    KIND_VISUAL,
    KIND_SURFACE,
    KIND_PRIMITIVE,
    KIND_SHAPES,
    KIND_PARAMETERS,
    KIND_ANIMATION,
    KIND_WINDOW,
};

/* What all objects begin with. */
struct object
{
    struct face face;           /* the first interface; its table begins with the functions of IUnknown */
    enum kind kind;
    LONG ref;                   /* what the program holds */
    LONG uses;                  /* what holds the object: other objects, and the program while ref is not 0 */
};

static void object_use(struct object *object)
{
    InterlockedIncrement(&object->uses);
}

static void object_unuse(struct object *object);

/* The device a content is drawn with. */
struct renderer
{
    struct list entry;
    LONG ref;
    ID3D11Device *device;
    ID3D11DeviceContext *immediate;
    ID3D11Multithread *protection;
    IDXGIFactory2 *factory;
    ID2D1Device *d2d;
    ID2D1DeviceContext *context;
};

static struct list renderers = LIST_INIT(renderers);

struct device
{
    struct object object;       /* IDCompositionDevice2, IDCompositionDesktopDevice */
    struct face v1, v3, open, shapes, event_face, batch;
    unsigned int version;       /* 2 or 3: which function made it */
    IUnknown *rendering_device;
    struct list drawn;          /* surfaces somebody has drawn on since the last commit */
    HANDLE event;               /* told when a commit is shown */
    HANDLE shown_event;
    TP_TIMER *timer;
    BOOL waiting;
    UINT current, committed, confirmed;
};

struct factory
{
    struct object object;
    struct device *device;
    IUnknown *rendering_device;
};

struct chain_sink;

struct surface
{
    struct object object;       /* IDCompositionVirtualSurface */
    struct chain_sink *sink;    /* its pictures come from a swap chain ... */
    HANDLE behind;              /* ... or from the ones made for this handle: maybe there is none yet (0302) */
    struct list behind_entry;   /* (in handle_surfaces) */
    D2D1_MATRIX_3X2_F matrix;   /* ... which has a matrix of its own */
    struct face size_face;
    struct device *device;
    struct renderer *renderer;
    ID2D1Device *d2d;           /* the program's own Direct2D device, when it draws with that */
    BOOL is_virtual;
    UINT width, height;
    DXGI_FORMAT format;
    DXGI_ALPHA_MODE alpha;
    ID3D11Texture2D *texture;
    RECT kept;                  /* the part of the surface the texture holds: all of it, unless it is a virtual one */
    ID2D1Bitmap1 *bitmap;
    BOOL drawing, suspended;
    RECT drawing_rect;
    ID2D1DeviceContext *drawing_context;
    struct list drawn_entry;    /* in the device's list while "pending" is not empty */
    RECT pending;               /* drawn since the last commit */
    UINT version;               /* counts the commits that changed something */
    UINT dirty_since;           /* what they have changed since this one is in here: */
    RECT dirty;

    struct renderer *copy_renderer;     /* the same on another device */
    ID3D11Texture2D *copy;
    ID2D1Bitmap1 *copy_bitmap;
    UINT copy_version;
};

struct primitive
{
    struct object object;
    D2D1_RECT_F rect;
    D2D1_MATRIX_3X2_F matrix;
    float opacity;
    struct surface *surface;
    D2D1_COLOR_F color;
};

struct shapes
{
    struct object object;
    struct primitive **members;
    UINT count;
};

/* Transforms, clips and effect groups: a few numbers that are set one by one. */
enum parameters_type
{
    PARAMETERS_TRANSLATE,
    PARAMETERS_SCALE,
    PARAMETERS_ROTATE,
    PARAMETERS_SKEW,
    PARAMETERS_MATRIX,
    PARAMETERS_GROUP,
    PARAMETERS_TRANSLATE_3D,
    PARAMETERS_SCALE_3D,
    PARAMETERS_ROTATE_3D,
    PARAMETERS_MATRIX_3D,
    PARAMETERS_GROUP_3D,
    PARAMETERS_EFFECTS,
    PARAMETERS_CLIP,
};

struct parameters
{
    struct object object;
    enum parameters_type type;
    float v[16];
    struct parameters **members;
    UINT count;
};

struct animation
{
    struct object object;
    BOOL has_value, ended;
    float value;
};

struct visual
{
    struct object object;       /* IDCompositionVisual3 */
    struct face size_face, input_face;
    struct visual *parent;
    struct target *target;      /* the target this visual is the root of */
    struct list entry, children;
    float offset[3];
    float size[2], relative_offset[2], relative_size[2];    /* the relative ones: parts of the parent's size */
    BOOL has_matrix;
    D2D1_MATRIX_3X2_F matrix;
    struct parameters *transform;
    struct visual *transform_parent;
    float opacity;
    struct parameters *effect;
    BOOL has_clip;
    D2D1_RECT_F clip;
    struct parameters *clip_object;
    struct object *known;       /* a surface or a group of colours */
    IUnknown *content;          /* something else */
    struct shared *shared;      /* the content is the tree behind this handle */
    int interpolation, border, opacity_mode;
    BOOL hidden, filled;
    D2D1_COLOR_F fill;          /* a colour that fills all of it (compositor.c) */
    BOOL pictured;              /* MyOS (0285): the content is shown as by a brush, in the box of the visual */
    struct tree_brush brush;
    HWND input;                 /* who gets the mouse over this part (a composition input sink of win32u) */
};

/* What two programs know of a tree they share: the memory behind its handle.  One has the target and puts a tree there, the
 * other one has the visual that shows it.  What can be shown of another program's tree is a window (WebView2: the browser's). */
struct shared_content
{
    ULONGLONG window;
    D2D1_MATRIX_3X2_F matrix;
    D2D1_RECT_F clip;
    float opacity;
};

struct shared_page
{
    DWORD magic;
    LONG target_side, visual_side;      /* the processes that have them, 0 nobody */
    LONG version;
    struct shared_content content;
    WCHAR event[64];                    /* name of the event that tells of a new version */
};

#define SHARED_PAGE_MAGIC 0x43446d79

/* A tree that is shown wherever its handle is used. */
struct shared
{
    struct list entry;
    HANDLE handle;              /* a section with a struct shared_page */
    struct shared_page *page;
    HANDLE event, wait;
    LONG ref;
    struct target *target;      /* who puts the tree there */
    struct visual *root;
};

static struct list shared_visuals = LIST_INIT(shared_visuals);

/* The content of a window, most times of another program (CreateSurfaceFromHwnd). */
struct window_content
{
    struct object object;
    HWND window;
};

/* A clip with round corners, in the coordinates of the target. */
struct round
{
    D2D1_RECT_F rect;
    float x[4], y[4];           /* top left, top right, bottom left, bottom right */
};

/* One thing to draw. */
struct leaf
{
    HWND window;                /* not drawn: the window itself is put there */
    struct surface *surface;    /* NULL: a colour */
    UINT version;
    D2D1_COLOR_F color;
    D2D1_RECT_F rect;
    D2D1_MATRIX_3X2_F matrix;
    D2D1_RECT_F clip;
    float opacity;
    UINT interpolation;
    BOOL tinted;                /* the surface is a mask for the colour */
    BOOL rounded;               /* corners are missing */
    struct round round;
};

struct target
{
    struct object object;
    struct device *device;
    struct list entry;
    HWND window;
    BOOL topmost;
    struct shared *shared;
    struct visual *root;

    struct renderer *renderer;
    IDXGISwapChain1 *swapchain;
    ID3D11Texture2D *picture, *copy;    /* instead of a swap chain, for a window whose clear parts show what is behind it */
    BOOL clear;
    ID2D1Bitmap1 *back;
    UINT width, height;
    struct leaf *shown;
    UINT shown_count;
    BOOL shows_shared;          /* a tree of somebody else is part of the picture */
    BOOL shows_others;          /* so are the trees of windows beside this one ... */
    BOOL new_neighbour;         /* ... and one of them has just come */
    BOOL has_picture;
    D2D1_COLOR_F behind;        /* the colour behind the clear parts of the last picture */
    HWND input;                 /* the property MyOSInputSink of the window */
};

static struct list targets = LIST_INIT(targets);

/* ---- matrices (a point is a row: p' = p * m) ---- */

static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};

static D2D1_MATRIX_3X2_F multiply(const D2D1_MATRIX_3X2_F *a, const D2D1_MATRIX_3X2_F *b)
{
    D2D1_MATRIX_3X2_F r;

    r._11 = a->_11 * b->_11 + a->_12 * b->_21;
    r._12 = a->_11 * b->_12 + a->_12 * b->_22;
    r._21 = a->_21 * b->_11 + a->_22 * b->_21;
    r._22 = a->_21 * b->_12 + a->_22 * b->_22;
    r._31 = a->_31 * b->_11 + a->_32 * b->_21 + b->_31;
    r._32 = a->_31 * b->_12 + a->_32 * b->_22 + b->_32;
    return r;
}

static D2D1_MATRIX_3X2_F make_matrix(float a, float b, float c, float d, float x, float y)
{
    D2D1_MATRIX_3X2_F r;

    r._11 = a;
    r._12 = b;
    r._21 = c;
    r._22 = d;
    r._31 = x;
    r._32 = y;
    return r;
}

/* the same around a centre */
static D2D1_MATRIX_3X2_F centred(D2D1_MATRIX_3X2_F m, float cx, float cy)
{
    m._31 += cx - (cx * m._11 + cy * m._21);
    m._32 += cy - (cx * m._12 + cy * m._22);
    return m;
}

static BOOL is_upright(const D2D1_MATRIX_3X2_F *m)
{
    return (fabsf(m->_12) < 1e-5f && fabsf(m->_21) < 1e-5f) || (fabsf(m->_11) < 1e-5f && fabsf(m->_22) < 1e-5f);
}

static D2D1_RECT_F transform_rect(const D2D1_RECT_F *r, const D2D1_MATRIX_3X2_F *m)
{
    float x[4], y[4];
    D2D1_RECT_F o;
    unsigned int i;

    for (i = 0; i < 4; ++i)
    {
        float px = i & 1 ? r->right : r->left, py = i & 2 ? r->bottom : r->top;

        x[i] = px * m->_11 + py * m->_21 + m->_31;
        y[i] = px * m->_12 + py * m->_22 + m->_32;
    }
    o.left = min(min(x[0], x[1]), min(x[2], x[3]));
    o.right = max(max(x[0], x[1]), max(x[2], x[3]));
    o.top = min(min(y[0], y[1]), min(y[2], y[3]));
    o.bottom = max(max(y[0], y[1]), max(y[2], y[3]));
    return o;
}

static D2D1_RECT_F intersect(const D2D1_RECT_F *a, const D2D1_RECT_F *b)
{
    D2D1_RECT_F o;

    o.left = max(a->left, b->left);
    o.top = max(a->top, b->top);
    o.right = max(o.left, min(a->right, b->right));
    o.bottom = max(o.top, min(a->bottom, b->bottom));
    return o;
}

static BOOL is_empty(const D2D1_RECT_F *r)
{
    return !(r->left < r->right && r->top < r->bottom);
}

static D2D1_MATRIX_3X2_F parameters_matrix(const struct parameters *p)
{
    const float *v = p->v;
    D2D1_MATRIX_3X2_F m = identity, o;
    float s, c;
    UINT i;

    switch (p->type)
    {
        case PARAMETERS_TRANSLATE:
        case PARAMETERS_TRANSLATE_3D:
            return make_matrix(1.0f, 0.0f, 0.0f, 1.0f, v[0], v[1]);

        case PARAMETERS_SCALE:
            return centred(make_matrix(v[0], 0.0f, 0.0f, v[1], 0.0f, 0.0f), v[2], v[3]);

        case PARAMETERS_SCALE_3D:
            return centred(make_matrix(v[0], 0.0f, 0.0f, v[1], 0.0f, 0.0f), v[3], v[4]);

        case PARAMETERS_ROTATE:
        case PARAMETERS_ROTATE_3D:
            s = sinf(v[0] * (float)M_PI / 180.0f);
            c = cosf(v[0] * (float)M_PI / 180.0f);
            if (p->type == PARAMETERS_ROTATE)
                return centred(make_matrix(c, s, -s, c, 0.0f, 0.0f), v[1], v[2]);
            /* around the axis that points to the viewer; around the others the picture gets narrower */
            if (fabsf(v[3]) > 1e-5f)
                return centred(make_matrix(c, v[3] < 0.0f ? -s : s, v[3] < 0.0f ? s : -s, c, 0.0f, 0.0f), v[4], v[5]);
            return centred(make_matrix(fabsf(v[2]) > 1e-5f ? c : 1.0f, 0.0f, 0.0f, fabsf(v[1]) > 1e-5f ? c : 1.0f,
                    0.0f, 0.0f), v[4], v[5]);

        case PARAMETERS_SKEW:
            return centred(make_matrix(1.0f, tanf(v[1] * (float)M_PI / 180.0f), tanf(v[0] * (float)M_PI / 180.0f), 1.0f,
                    0.0f, 0.0f), v[2], v[3]);

        case PARAMETERS_MATRIX:
            return make_matrix(v[0], v[1], v[2], v[3], v[4], v[5]);

        case PARAMETERS_MATRIX_3D:
            return make_matrix(v[0], v[1], v[4], v[5], v[12], v[13]);

        case PARAMETERS_GROUP:
        case PARAMETERS_GROUP_3D:
            for (i = 0; i < p->count; ++i)
            {
                o = parameters_matrix(p->members[i]);
                m = multiply(&m, &o);
            }
            return m;

        case PARAMETERS_EFFECTS:
            return p->count ? parameters_matrix(p->members[0]) : identity;

        case PARAMETERS_CLIP:
            break;
    }
    return identity;
}

/* ---- the device that draws ---- */

static HRESULT load_direct2d(IDXGIDevice *dxgi, ID2D1Device **device)
{
    static HRESULT (WINAPI *create)(IDXGIDevice *, const D2D1_CREATION_PROPERTIES *, ID2D1Device **);
    D2D1_CREATION_PROPERTIES properties = {D2D1_THREADING_MODE_MULTI_THREADED, D2D1_DEBUG_LEVEL_NONE,
            D2D1_DEVICE_CONTEXT_OPTIONS_NONE};

    if (!create)
    {
        HMODULE module = LoadLibraryW(L"d2d1.dll");

        if (!module || !(create = (void *)GetProcAddress(module, "D2D1CreateDevice")))
            return HRESULT_FROM_WIN32(GetLastError());
    }
    return create(dxgi, &properties, device);
}

static void renderer_release(struct renderer *r)
{
    if (!r || InterlockedDecrement(&r->ref))
        return;
    list_remove(&r->entry);
    if (r->context)
        ID2D1DeviceContext_Release(r->context);
    if (r->d2d)
        ID2D1Device_Release(r->d2d);
    if (r->factory)
        IDXGIFactory2_Release(r->factory);
    if (r->protection)
        ID3D11Multithread_Release(r->protection);
    if (r->immediate)
        ID3D11DeviceContext_Release(r->immediate);
    if (r->device)
        ID3D11Device_Release(r->device);
    free(r);
}

/* dc_cs held; the caller gets a reference */
static const GUID lock_of_any_device = {0x4d594f53, 0x0327, 0x4c4b, {0x9a, 0x11, 0x47, 0x75, 0x61, 0x72, 0x64, 0x02}};

static HRESULT renderer_for_device(ID3D11Device *device, struct renderer **out)
{
    IDXGIAdapter *adapter;
    struct renderer *r;
    IDXGIDevice *dxgi;
    HRESULT hr;

    LIST_FOR_EACH_ENTRY(r, &renderers, struct renderer, entry)
    {
        if (r->device == device)
        {
            InterlockedIncrement(&r->ref);
            *out = r;
            return S_OK;
        }
    }

    if (!(r = calloc(1, sizeof(*r))))
        return E_OUTOFMEMORY;
    r->ref = 1;
    list_add_tail(&renderers, &r->entry);
    ID3D11Device_AddRef(r->device = device);
    ID3D11Device_GetImmediateContext(device, &r->immediate);
    /* MyOS (0327): also of a device the program has made for one thread: we draw with it in others (d3d11, device.c) */
    ID3D11DeviceContext_QueryInterface(r->immediate, &lock_of_any_device, (void **)&r->protection);
    if (SUCCEEDED(hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi)))
    {
        if (SUCCEEDED(hr = IDXGIDevice_GetAdapter(dxgi, &adapter)))
        {
            hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&r->factory);
            IDXGIAdapter_Release(adapter);
        }
        if (SUCCEEDED(hr) && SUCCEEDED(hr = load_direct2d(dxgi, &r->d2d)))
            hr = ID2D1Device_CreateDeviceContext(r->d2d, D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &r->context);
        IDXGIDevice_Release(dxgi);
    }
    if (FAILED(hr))
    {
        ERR("No Direct2D on the device of the contents, hr %#lx.\n", hr);
        renderer_release(r);
        return hr;
    }
    *out = r;
    return S_OK;
}

/* the Direct3D device behind what a program gives as its rendering device; d2d: its Direct2D device, if it is one */
static HRESULT renderer_for_unknown(IUnknown *unknown, struct renderer **out, ID2D1Device **d2d)
{
    ID3D11Device *device = NULL;
    ID2D1Device2 *device2;
    IDXGIDevice *dxgi;
    HRESULT hr;

    *out = NULL;
    *d2d = NULL;
    if (!unknown)
        return E_INVALIDARG;
    if (SUCCEEDED(IUnknown_QueryInterface(unknown, &IID_ID2D1Device2, (void **)&device2)))
    {
        if (SUCCEEDED(hr = ID2D1Device2_GetDxgiDevice(device2, &dxgi)))
        {
            hr = IDXGIDevice_QueryInterface(dxgi, &IID_ID3D11Device, (void **)&device);
            IDXGIDevice_Release(dxgi);
        }
        if (SUCCEEDED(hr))
            *d2d = (ID2D1Device *)device2;
        else
            ID2D1Device2_Release(device2);
    }
    else
    {
        hr = IUnknown_QueryInterface(unknown, &IID_ID3D11Device, (void **)&device);
    }
    if (FAILED(hr))
    {
        ERR("%p is no device surfaces can be made with, hr %#lx.\n", unknown, hr);
        return E_NOINTERFACE;
    }
    hr = renderer_for_device(device, out);
    ID3D11Device_Release(device);
    if (FAILED(hr) && *d2d)
    {
        ID2D1Device_Release(*d2d);
        *d2d = NULL;
    }
    return hr;
}

/* for trees that hold nothing but colours */
static HRESULT renderer_of_our_own(struct renderer **out)
{
    static HRESULT (WINAPI *create)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
            ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
    ID3D11Device *device;
    HRESULT hr;

    if (!list_empty(&renderers))
    {
        struct renderer *r = LIST_ENTRY(list_head(&renderers), struct renderer, entry);

        InterlockedIncrement(&r->ref);
        *out = r;
        return S_OK;
    }
    if (!create)
    {
        HMODULE module = LoadLibraryW(L"d3d11.dll");

        if (!module || !(create = (void *)GetProcAddress(module, "D3D11CreateDevice")))
            return HRESULT_FROM_WIN32(GetLastError());
    }
    /* (without a graphics driver the processor does it) */
    if (FAILED(hr = create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0,
            D3D11_SDK_VERSION, &device, NULL, NULL)) && FAILED(hr = create(NULL, D3D_DRIVER_TYPE_WARP, NULL,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL)))
        return hr;
    hr = renderer_for_device(device, out);
    ID3D11Device_Release(device);
    return hr;
}

static HRESULT bitmap_for_texture(struct renderer *r, ID3D11Texture2D *texture, DXGI_FORMAT format, BOOL opaque,
        D2D1_BITMAP_OPTIONS options, ID2D1Bitmap1 **bitmap)
{
    D2D1_BITMAP_PROPERTIES1 desc = {{format, opaque ? D2D1_ALPHA_MODE_IGNORE : D2D1_ALPHA_MODE_PREMULTIPLIED},
            96.0f, 96.0f, options, NULL};
    IDXGISurface *surface;
    HRESULT hr;

    if (FAILED(hr = ID3D11Texture2D_QueryInterface(texture, &IID_IDXGISurface, (void **)&surface)))
        return hr;
    hr = ID2D1DeviceContext_CreateBitmapFromDxgiSurface(r->context, surface, &desc, bitmap);
    IDXGISurface_Release(surface);
    return hr;
}

/* ---- surfaces ---- */

static HRESULT surface_make_texture(struct surface *s, UINT width, UINT height, ID3D11Texture2D **texture)
{
    D3D11_TEXTURE2D_DESC desc = {0};

    desc.Width = max(1, width);
    desc.Height = max(1, height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = s->format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (s->format == DXGI_FORMAT_B8G8R8A8_UNORM)
        desc.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;    /* (IDXGISurface1::GetDC) */
    return ID3D11Device_CreateTexture2D(s->renderer->device, &desc, NULL, texture);
}

/* As on Windows only the part of a surface somebody is drawing can be changed, and nothing at all in between: Direct3D's
 * clears, Direct2D and the device context of GDI keep to this rectangle of the texture (see also d3d11's private
 * device interface).  dc_cs held */
static const GUID guard_rect = {0x4d594f53, 0x6a72, 0x4e1d, {0x9a, 0x11, 0x47, 0x75, 0x61, 0x72, 0x64, 0x01}};

static void surface_guard(struct surface *s, const RECT *part)
{
    RECT rect;

    SetRectEmpty(&rect);
    if (part)
    {
        rect = *part;
        OffsetRect(&rect, -s->kept.left, -s->kept.top);
    }
    ID3D11Texture2D_SetPrivateData(s->texture, &guard_rect, sizeof(rect), &rect);
}

static void surface_forget_copy(struct surface *s)
{
    if (s->copy_bitmap)
        ID2D1Bitmap1_Release(s->copy_bitmap);
    if (s->copy)
        ID3D11Texture2D_Release(s->copy);
    renderer_release(s->copy_renderer);
    s->copy_bitmap = NULL;
    s->copy = NULL;
    s->copy_renderer = NULL;
}

/* What somebody draws counts from the next commit on: programs go on drawing after EndDraw, too, and another device's
 * commit may come in between.  dc_cs held */
static void surface_note_drawing(struct surface *s, const RECT *rect)
{
    if (IsRectEmpty(&s->pending))
        list_add_tail(&s->device->drawn, &s->drawn_entry);
    UnionRect(&s->pending, &s->pending, rect);
}

/* Another texture for a surface, with what the old one holds.  dc_cs held */
static HRESULT surface_keep(struct surface *s, const RECT *kept)
{
    ID3D11Texture2D *texture;
    D3D11_BOX box;
    HRESULT hr;
    RECT both;

    if (FAILED(hr = surface_make_texture(s, kept->right - kept->left, kept->bottom - kept->top, &texture)))
        return hr;
    if (s->texture && IntersectRect(&both, &s->kept, kept))
    {
        box.left = both.left - s->kept.left;
        box.top = both.top - s->kept.top;
        box.right = both.right - s->kept.left;
        box.bottom = both.bottom - s->kept.top;
        box.front = 0;
        box.back = 1;
        ID3D11DeviceContext_CopySubresourceRegion(s->renderer->immediate, (ID3D11Resource *)texture, 0,
                both.left - kept->left, both.top - kept->top, 0, (ID3D11Resource *)s->texture, 0, &box);
    }
    if (s->bitmap)
        ID2D1Bitmap1_Release(s->bitmap);
    s->bitmap = NULL;
    if (s->texture)
        ID3D11Texture2D_Release(s->texture);
    s->texture = texture;
    s->kept = *kept;
    surface_forget_copy(s);
    surface_note_drawing(s, kept);
    return S_OK;
}

/* dc_cs held */
static HRESULT surface_resize(struct surface *s, UINT width, UINT height)
{
    HRESULT hr = S_OK;
    RECT all, kept;

    if (s->drawing)
        return DCOMPOSITION_ERROR_SURFACE_BEING_RENDERED;
    if ((s->width == width && s->height == height) || s->sink)
        return S_OK;
    SetRect(&all, 0, 0, width, height);
    if (!s->is_virtual)
        hr = surface_keep(s, &all);
    else if (s->texture && IntersectRect(&kept, &s->kept, &all) && !EqualRect(&kept, &s->kept))
        hr = surface_keep(s, &kept);
    if (SUCCEEDED(hr))
    {
        s->width = width;
        s->height = height;
    }
    return hr;
}

/* A virtual surface gets a texture where somebody draws.  dc_cs held */
static HRESULT surface_make_room(struct surface *s, const RECT *rect)
{
    RECT kept;

    if (s->texture && rect->left >= s->kept.left && rect->top >= s->kept.top && rect->right <= s->kept.right
            && rect->bottom <= s->kept.bottom)
        return S_OK;
    UnionRect(&kept, s->texture ? &s->kept : rect, rect);
    if (kept.right - kept.left > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION - 512
            || kept.bottom - kept.top > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION - 512)
        kept = *rect;
    kept.left &= ~255;
    kept.top &= ~255;
    kept.right = min((LONG)s->width, (kept.right + 255) & ~255);
    kept.bottom = min((LONG)s->height, (kept.bottom + 255) & ~255);
    return surface_keep(s, &kept);
}

/* The picture of a surface for a renderer; one that lives on another device goes through the processor. */
static HRESULT surface_bitmap(struct surface *s, struct renderer *r, ID2D1Bitmap1 **bitmap)
{
    BOOL opaque = s->alpha != DXGI_ALPHA_MODE_PREMULTIPLIED;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Texture2D *staging;
    D3D11_TEXTURE2D_DESC desc;
    HRESULT hr;

    *bitmap = NULL;
    if (!s->texture)
        return S_OK;
    if (s->renderer == r)
    {
        if (!s->bitmap && FAILED(hr = bitmap_for_texture(r, s->texture, s->format, opaque, D2D1_BITMAP_OPTIONS_NONE,
                &s->bitmap)))
            return hr;
        *bitmap = s->bitmap;
        return S_OK;
    }

    if (s->copy_renderer != r)
    {
        surface_forget_copy(s);
        ID3D11Texture2D_GetDesc(s->texture, &desc);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = 0;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(r->device, &desc, NULL, &s->copy)))
            return hr;
        InterlockedIncrement(&r->ref);
        s->copy_renderer = r;
        s->copy_version = s->version - 1;
        if (FAILED(hr = bitmap_for_texture(r, s->copy, s->format, opaque, D2D1_BITMAP_OPTIONS_NONE, &s->copy_bitmap)))
        {
            surface_forget_copy(s);
            return hr;
        }
    }
    if (s->copy_version != s->version)
    {
        ID3D11Texture2D_GetDesc(s->texture, &desc);
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(s->renderer->device, &desc, NULL, &staging)))
            return hr;
        ID3D11DeviceContext_CopyResource(s->renderer->immediate, (ID3D11Resource *)staging, (ID3D11Resource *)s->texture);
        if (SUCCEEDED(hr = ID3D11DeviceContext_Map(s->renderer->immediate, (ID3D11Resource *)staging, 0, D3D11_MAP_READ,
                0, &map)))
        {
            ID3D11DeviceContext_UpdateSubresource(r->immediate, (ID3D11Resource *)s->copy, 0, NULL, map.pData,
                    map.RowPitch, 0);
            ID3D11DeviceContext_Unmap(s->renderer->immediate, (ID3D11Resource *)staging, 0);
            s->copy_version = s->version;
        }
        ID3D11Texture2D_Release(staging);
        if (FAILED(hr))
            return hr;
    }
    *bitmap = s->copy_bitmap;
    return S_OK;
}

static HRESULT surface_begin_draw(void *iface, const RECT *rect, REFIID iid, void **out, POINT *offset)
{
    struct surface *s = object_of(iface);
    ID2D1DeviceContext *context;
    ID2D1Bitmap1 *bitmap;
    RECT whole, r;
    HRESULT hr;

    TRACE("surface %p, rect %s, iid %s, out %p, offset %p.\n", s, wine_dbgstr_rect(rect), debugstr_guid(iid), out, offset);

    if (!out || !offset)
        return E_INVALIDARG;
    *out = NULL;

    if (s->sink)
        return DXGI_ERROR_INVALID_CALL;         /* the swap chain draws */

    EnterCriticalSection(&dc_cs);
    SetRect(&whole, 0, 0, s->width, s->height);
    r = rect ? *rect : whole;
    if (r.left >= r.right || r.top >= r.bottom || r.left < 0 || r.top < 0 || r.right > whole.right
            || r.bottom > whole.bottom)
    {
        WARN("Nothing to draw in %s of a surface with %ux%u.\n", wine_dbgstr_rect(&r), s->width, s->height);
        hr = E_INVALIDARG;
    }
    else if (s->drawing_context)
    {
        hr = ID2D1DeviceContext_QueryInterface(s->drawing_context, iid, out);
    }
    else if (FAILED(hr = surface_make_room(s, &r)))
    {
        ERR("No room for %s of a surface with %ux%u, hr %#lx.\n", wine_dbgstr_rect(&r), s->width, s->height, hr);
    }
    else if (!s->d2d || (!IsEqualGUID(iid, &IID_ID2D1DeviceContext) && !IsEqualGUID(iid, &IID_ID2D1RenderTarget)))
    {
        hr = ID3D11Texture2D_QueryInterface(s->texture, iid, out);
    }
    else if (SUCCEEDED(hr = ID2D1Device_CreateDeviceContext(s->d2d, D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &context)))
    {
        if (SUCCEEDED(hr = ID2D1DeviceContext_QueryInterface(context, iid, out)))
        {
            D2D1_BITMAP_PROPERTIES1 desc = {{s->format, s->alpha == DXGI_ALPHA_MODE_PREMULTIPLIED
                    ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE}, 96.0f, 96.0f,
                    D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, NULL};
            IDXGISurface *surface;

            ID3D11Texture2D_QueryInterface(s->texture, &IID_IDXGISurface, (void **)&surface);
            if (SUCCEEDED(hr = ID2D1DeviceContext_CreateBitmapFromDxgiSurface(context, surface, &desc, &bitmap)))
            {
                D2D1_RECT_F clip = {r.left - s->kept.left, r.top - s->kept.top, r.right - s->kept.left,
                        r.bottom - s->kept.top};

                ID2D1DeviceContext_SetTarget(context, (ID2D1Image *)bitmap);
                ID2D1Bitmap1_Release(bitmap);
                ID2D1DeviceContext_BeginDraw(context);
                ID2D1DeviceContext_PushAxisAlignedClip(context, &clip, D2D1_ANTIALIAS_MODE_ALIASED);
                ID2D1DeviceContext_AddRef(s->drawing_context = context);
            }
            else
            {
                IUnknown_Release((IUnknown *)*out);
                *out = NULL;
            }
            IDXGISurface_Release(surface);
        }
        ID2D1DeviceContext_Release(context);
    }

    if (SUCCEEDED(hr))
    {
        offset->x = r.left - s->kept.left;
        offset->y = r.top - s->kept.top;
        if (!s->drawing)
            SetRectEmpty(&s->drawing_rect);
        UnionRect(&s->drawing_rect, &s->drawing_rect, &r);
        s->drawing = TRUE;
        s->suspended = FALSE;
        surface_guard(s, &s->drawing_rect);
        surface_note_drawing(s, &r);
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI surface_BeginDraw(void *iface, const RECT *rect, REFIID iid, void **out, POINT *offset)
{
    return surface_begin_draw(iface, rect, iid, out, offset);
}

static HRESULT WINAPI surface_EndDraw(void *iface)
{
    struct surface *s = object_of(iface);
    HRESULT hr = S_OK;

    TRACE("surface %p.\n", s);

    EnterCriticalSection(&dc_cs);
    if (!s->drawing)
    {
        hr = DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED;
    }
    else
    {
        if (s->drawing_context)
        {
            ID2D1DeviceContext_PopAxisAlignedClip(s->drawing_context);
            hr = ID2D1DeviceContext_EndDraw(s->drawing_context, NULL, NULL);
            ID2D1DeviceContext_SetTarget(s->drawing_context, NULL);
            ID2D1DeviceContext_Release(s->drawing_context);
            s->drawing_context = NULL;
        }
        s->drawing = FALSE;
        surface_guard(s, NULL);
        surface_note_drawing(s, &s->drawing_rect);
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI surface_SuspendDraw(void *iface)
{
    struct surface *s = object_of(iface);
    HRESULT hr = S_OK;

    TRACE("surface %p.\n", s);

    EnterCriticalSection(&dc_cs);
    if (!s->drawing || s->suspended)
    {
        hr = s->drawing ? DCOMPOSITION_ERROR_SURFACE_BEING_RENDERED : DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED;
    }
    else
    {
        s->suspended = TRUE;
        surface_guard(s, NULL);
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI surface_ResumeDraw(void *iface)
{
    struct surface *s = object_of(iface);
    HRESULT hr = S_OK;

    TRACE("surface %p.\n", s);

    EnterCriticalSection(&dc_cs);
    if (!s->drawing || !s->suspended)
    {
        hr = s->drawing ? DCOMPOSITION_ERROR_SURFACE_BEING_RENDERED : DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED;
    }
    else
    {
        s->suspended = FALSE;
        surface_guard(s, &s->drawing_rect);
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI surface_Scroll(void *iface, const RECT *scroll, const RECT *clip, int dx, int dy)
{
    struct surface *s = object_of(iface);
    ID3D11Texture2D *between;
    RECT whole, from, to;
    HRESULT hr = S_OK;
    D3D11_BOX box;

    TRACE("surface %p, scroll %s, clip %s, by %d, %d.\n", s, wine_dbgstr_rect(scroll), wine_dbgstr_rect(clip), dx, dy);

    EnterCriticalSection(&dc_cs);
    whole = s->kept;
    from = whole;
    if (scroll)
        IntersectRect(&from, &from, scroll);
    to = from;
    OffsetRect(&to, dx, dy);
    IntersectRect(&to, &to, &whole);
    if (clip)
        IntersectRect(&to, &to, clip);
    if (s->drawing)
    {
        hr = DCOMPOSITION_ERROR_SURFACE_BEING_RENDERED;
    }
    else if (s->texture && !IsRectEmpty(&to))
    {
        box.left = to.left - dx - whole.left;
        box.top = to.top - dy - whole.top;
        box.right = to.right - dx - whole.left;
        box.bottom = to.bottom - dy - whole.top;
        box.front = 0;
        box.back = 1;
        if (SUCCEEDED(hr = surface_make_texture(s, to.right - to.left, to.bottom - to.top, &between)))
        {
            ID3D11DeviceContext_CopySubresourceRegion(s->renderer->immediate, (ID3D11Resource *)between, 0, 0, 0, 0,
                    (ID3D11Resource *)s->texture, 0, &box);
            ID3D11DeviceContext_CopySubresourceRegion(s->renderer->immediate, (ID3D11Resource *)s->texture, 0,
                    to.left - whole.left, to.top - whole.top, 0, (ID3D11Resource *)between, 0, NULL);
            ID3D11Texture2D_Release(between);
            surface_note_drawing(s, &to);
        }
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI surface_Resize(void *iface, UINT width, UINT height)
{
    struct surface *s = object_of(iface);
    HRESULT hr;

    TRACE("surface %p, %ux%u.\n", s, width, height);

    EnterCriticalSection(&dc_cs);
    hr = surface_resize(s, width, height);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI surface_Trim(void *iface, const RECT *rects, UINT count)
{
    TRACE("iface %p, rects %p, count %u: everything is kept.\n", iface, rects, count);
    return S_OK;
}

static HRESULT WINAPI object_QueryInterface(void *iface, REFIID iid, void **out);
static ULONG WINAPI object_AddRef(void *iface);
static ULONG WINAPI object_Release(void *iface);

static const struct
{
    void *f[10];
} surface_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, surface_BeginDraw, surface_EndDraw, surface_SuspendDraw,
    surface_ResumeDraw, surface_Scroll, surface_Resize, surface_Trim,
}};

MISSING(surface_size, 3) MISSING(surface_size, 4) MISSING(surface_size, 5) MISSING(surface_size, 6)
MISSING(surface_size, 7) MISSING(surface_size, 8) MISSING(surface_size, 9) MISSING(surface_size, 10)
MISSING(surface_size, 12) MISSING(surface_size, 13) MISSING(surface_size, 14) MISSING(surface_size, 15)

static const struct
{
    void *f[16];
} surface_size_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, surface_size_3, surface_size_4, surface_size_5,
    surface_size_6, surface_size_7, surface_size_8, surface_size_9, surface_size_10, surface_Resize, surface_size_12,
    surface_size_13, surface_size_14, surface_size_15,
}};

static void object_init(struct object *object, enum kind kind, const void *vtbl)
{
    object->face.vtbl = vtbl;
    object->face.object = object;
    object->kind = kind;
    object->ref = 1;
    object->uses = 1;
}

static void face_init(struct face *face, const void *vtbl, void *object)
{
    face->vtbl = vtbl;
    face->object = object;
}

static BOOL surface_format_exists(DXGI_FORMAT format, DXGI_ALPHA_MODE alpha)
{
    switch (format)
    {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return alpha == DXGI_ALPHA_MODE_UNSPECIFIED || alpha == DXGI_ALPHA_MODE_PREMULTIPLIED
                    || alpha == DXGI_ALPHA_MODE_IGNORE;
        case DXGI_FORMAT_A8_UNORM:
            return alpha == DXGI_ALPHA_MODE_PREMULTIPLIED;
        default:
            return FALSE;
    }
}

static HRESULT surface_create(struct device *device, IUnknown *rendering_device, UINT width, UINT height, DXGI_FORMAT format,
        DXGI_ALPHA_MODE alpha, BOOL is_virtual, void **out)
{
    struct surface *s;
    HRESULT hr;

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!width || !height || !surface_format_exists(format, alpha))
        return E_INVALIDARG;
    if (!rendering_device)
        return E_ILLEGAL_METHOD_CALL;
    if (!(s = calloc(1, sizeof(*s))))
        return E_OUTOFMEMORY;
    object_init(&s->object, KIND_SURFACE, &surface_vtbl);
    face_init(&s->size_face, &surface_size_vtbl, s);
    s->format = format;
    s->alpha = alpha;
    s->is_virtual = is_virtual;
    object_use(&device->object);
    s->device = device;

    EnterCriticalSection(&dc_cs);
    if (SUCCEEDED(hr = renderer_for_unknown(rendering_device, &s->renderer, &s->d2d)))
        hr = surface_resize(s, width, height);
    LeaveCriticalSection(&dc_cs);
    if (FAILED(hr))
    {
        ERR("No surface with %ux%u, format %u, hr %#lx.\n", width, height, format, hr);
        object_unuse(&s->object);
        return hr;
    }
    TRACE("-> surface %p.\n", s);
    *out = &s->object.face;
    return S_OK;
}

static HRESULT WINAPI factory_CreateSurface(void *iface, UINT width, UINT height, DXGI_FORMAT format,
        DXGI_ALPHA_MODE alpha, void **surface)
{
    struct factory *f = object_of(iface);

    TRACE("factory %p, %ux%u, format %u, alpha %u, surface %p.\n", f, width, height, format, alpha, surface);

    return surface_create(f->device, f->rendering_device, width, height, format, alpha, FALSE, surface);
}

static HRESULT WINAPI factory_CreateVirtualSurface(void *iface, UINT width, UINT height, DXGI_FORMAT format,
        DXGI_ALPHA_MODE alpha, void **surface)
{
    struct factory *f = object_of(iface);

    TRACE("factory %p, %ux%u, format %u, alpha %u, surface %p.\n", f, width, height, format, alpha, surface);

    return surface_create(f->device, f->rendering_device, width, height, format, alpha, TRUE, surface);
}

static const struct
{
    void *f[5];
} factory_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, factory_CreateSurface, factory_CreateVirtualSurface,
}};

/* ---- animations ---- */

static HRESULT WINAPI animation_Reset(void *iface)
{
    struct animation *a = object_of(iface);

    a->has_value = a->ended = FALSE;
    return S_OK;
}

static HRESULT WINAPI animation_SetAbsoluteBeginTime(void *iface, LARGE_INTEGER time)
{
    return S_OK;
}

static HRESULT WINAPI animation_AddCubic(void *iface, double offset, float constant, float linear, float quadratic,
        float cubic)
{
    struct animation *a = object_of(iface);

    if (a->ended)
        return E_INVALIDARG;
    a->has_value = TRUE;
    a->value = constant;
    return S_OK;
}

static HRESULT WINAPI animation_AddSinusoidal(void *iface, double offset, float bias, float amplitude, float frequency,
        float phase)
{
    struct animation *a = object_of(iface);

    if (a->ended)
        return E_INVALIDARG;
    a->has_value = TRUE;
    a->value = bias;
    return S_OK;
}

static HRESULT WINAPI animation_AddRepeat(void *iface, double offset, double duration)
{
    return S_OK;
}

static HRESULT WINAPI animation_End(void *iface, double offset, float value)
{
    struct animation *a = object_of(iface);

    if (a->ended || !a->has_value)
        return E_INVALIDARG;
    a->ended = TRUE;
    a->value = value;
    return S_OK;
}

static const struct
{
    void *f[9];
} animation_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, animation_Reset, animation_SetAbsoluteBeginTime,
    animation_AddCubic, animation_AddSinusoidal, animation_AddRepeat, animation_End,
}};

static struct object *known_object(void *unknown, enum kind kind)
{
    struct object *object;

    if (!unknown || FAILED(IUnknown_QueryInterface((IUnknown *)unknown, &IID_dc_own_object, (void **)&object)))
        return NULL;
    return object->kind == kind ? object : NULL;      /* this question gives no reference */
}

/* the value an animation leaves a property with */
static HRESULT animated_value(void *animation, float *value)
{
    struct animation *a = (struct animation *)known_object(animation, KIND_ANIMATION);

    if (!a || !a->has_value)
        return E_INVALIDARG;
    *value = a->value;
    return S_OK;
}

/* ---- transforms, clips, effect groups ---- */

static HRESULT parameters_set(void *iface, unsigned int n, float value)
{
    struct parameters *p = object_of(iface);

    TRACE("%p, value %u: %.8e.\n", p, n, value);
    if (isnan(value) || isinf(value))
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    p->v[n] = value;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT parameters_animate(void *iface, unsigned int n, void *animation)
{
    struct parameters *p = object_of(iface);
    HRESULT hr;

    TRACE("%p, value %u: animation %p.\n", p, n, animation);
    EnterCriticalSection(&dc_cs);
    hr = animated_value(animation, &p->v[n]);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

#define VALUE(n) \
    static HRESULT WINAPI set_##n(void *iface, float value) { return parameters_set(iface, n, value); } \
    static HRESULT WINAPI animate_##n(void *iface, void *animation) { return parameters_animate(iface, n, animation); }
VALUE(0) VALUE(1) VALUE(2) VALUE(3) VALUE(4) VALUE(5) VALUE(6) VALUE(7) VALUE(8) VALUE(9) VALUE(10) VALUE(11)
#undef VALUE

static HRESULT WINAPI matrix_SetMatrix(void *iface, const D2D1_MATRIX_3X2_F *matrix)
{
    struct parameters *p = object_of(iface);

    if (!matrix)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    memcpy(p->v, matrix, sizeof(*matrix));
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI matrix_SetMatrixElementAnimation(void *iface, int row, int column, void *animation)
{
    if (row < 0 || row > 2 || column < 0 || column > 1)
        return E_INVALIDARG;
    return parameters_animate(iface, row * 2 + column, animation);
}

static HRESULT WINAPI matrix_SetMatrixElement(void *iface, int row, int column, float value)
{
    if (row < 0 || row > 2 || column < 0 || column > 1)
        return E_INVALIDARG;
    return parameters_set(iface, row * 2 + column, value);
}

static HRESULT WINAPI matrix3d_SetMatrix(void *iface, const float *matrix)
{
    struct parameters *p = object_of(iface);

    if (!matrix)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    memcpy(p->v, matrix, sizeof(p->v));
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI matrix3d_SetMatrixElementAnimation(void *iface, int row, int column, void *animation)
{
    if (row < 0 || row > 3 || column < 0 || column > 3)
        return E_INVALIDARG;
    return parameters_animate(iface, row * 4 + column, animation);
}

static HRESULT WINAPI matrix3d_SetMatrixElement(void *iface, int row, int column, float value)
{
    if (row < 0 || row > 3 || column < 0 || column > 3)
        return E_INVALIDARG;
    return parameters_set(iface, row * 4 + column, value);
}

static struct parameters *known_transform(void *unknown)
{
    struct parameters *p = (struct parameters *)known_object(unknown, KIND_PARAMETERS);

    return p && p->type < PARAMETERS_EFFECTS ? p : NULL;
}

static HRESULT WINAPI effects_SetTransform3D(void *iface, void *transform)
{
    struct parameters *p = object_of(iface), *t = known_transform(transform);

    if (transform && !t)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (t)
        object_use(&t->object);
    if (p->count)
        object_unuse(&p->members[0]->object);
    p->members[0] = t;
    p->count = !!t;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

#define PAIR(n) animate_##n, set_##n

static const struct
{
    void *f[27];
} parameters_vtbls[] =
{
    /* PARAMETERS_TRANSLATE */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1)}},
    /* PARAMETERS_SCALE */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2), PAIR(3)}},
    /* PARAMETERS_ROTATE */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2)}},
    /* PARAMETERS_SKEW */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2), PAIR(3)}},
    /* PARAMETERS_MATRIX */
    {{object_QueryInterface, object_AddRef, object_Release, matrix_SetMatrix, matrix_SetMatrixElementAnimation,
            matrix_SetMatrixElement}},
    /* PARAMETERS_GROUP */
    {{object_QueryInterface, object_AddRef, object_Release}},
    /* PARAMETERS_TRANSLATE_3D */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2)}},
    /* PARAMETERS_SCALE_3D */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2), PAIR(3), PAIR(4), PAIR(5)}},
    /* PARAMETERS_ROTATE_3D */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2), PAIR(3), PAIR(4), PAIR(5),
            PAIR(6)}},
    /* PARAMETERS_MATRIX_3D */
    {{object_QueryInterface, object_AddRef, object_Release, matrix3d_SetMatrix, matrix3d_SetMatrixElementAnimation,
            matrix3d_SetMatrixElement}},
    /* PARAMETERS_GROUP_3D */
    {{object_QueryInterface, object_AddRef, object_Release}},
    /* PARAMETERS_EFFECTS */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), effects_SetTransform3D}},
    /* PARAMETERS_CLIP: left, top, right, bottom, then the two radii of each corner */
    {{object_QueryInterface, object_AddRef, object_Release, PAIR(0), PAIR(1), PAIR(2), PAIR(3), PAIR(4), PAIR(5),
            PAIR(6), PAIR(7), PAIR(8), PAIR(9), PAIR(10), PAIR(11)}},
};

static HRESULT parameters_create(enum parameters_type type, void **members, UINT count, void **out)
{
    struct parameters *p;
    UINT i;

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!(p = calloc(1, sizeof(*p))) || !(p->members = calloc(count + 1, sizeof(*p->members))))
    {
        free(p);
        return E_OUTOFMEMORY;
    }
    object_init(&p->object, KIND_PARAMETERS, &parameters_vtbls[type]);
    p->type = type;
    switch (type)
    {
        case PARAMETERS_SCALE:
        case PARAMETERS_EFFECTS:
            p->v[0] = p->v[1] = 1.0f;
            break;
        case PARAMETERS_SCALE_3D:
            p->v[0] = p->v[1] = p->v[2] = 1.0f;
            break;
        case PARAMETERS_ROTATE_3D:
            p->v[3] = 1.0f;
            break;
        case PARAMETERS_MATRIX:
            p->v[0] = p->v[3] = 1.0f;
            break;
        case PARAMETERS_MATRIX_3D:
            p->v[0] = p->v[5] = p->v[10] = p->v[15] = 1.0f;
            break;
        case PARAMETERS_CLIP:
            p->v[0] = p->v[1] = -16777216.0f;
            p->v[2] = p->v[3] = 16777216.0f;
            break;
        default:
            break;
    }
    for (i = 0; i < count; ++i)
    {
        if (!(p->members[i] = known_transform(members[i])))
        {
            object_unuse(&p->object);
            return E_INVALIDARG;
        }
        object_use(&p->members[i]->object);
        ++p->count;
    }
    *out = &p->object.face;
    return S_OK;
}

/* ---- colours and pieces of surfaces ---- */

MISSING(primitive, 3) MISSING(primitive, 4) MISSING(primitive, 5) MISSING(primitive, 6) MISSING(primitive, 7)
MISSING(primitive, 8) MISSING(primitive, 9) MISSING(primitive, 10) MISSING(primitive, 11) MISSING(primitive, 12)

static const struct
{
    void *f[13];
} primitive_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, primitive_3, primitive_4, primitive_5, primitive_6,
    primitive_7, primitive_8, primitive_9, primitive_10, primitive_11, primitive_12,
}};

static HRESULT WINAPI shapes_Add(void *iface, void *primitive, UINT unknown)
{
    struct primitive *p = (struct primitive *)known_object(primitive, KIND_PRIMITIVE);
    struct shapes *s = object_of(iface);
    struct primitive **members;

    TRACE("%p, primitive %p, %u.\n", s, primitive, unknown);
    if (!p)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if ((members = realloc(s->members, (s->count + 1) * sizeof(*members))))
    {
        object_use(&p->object);
        s->members = members;
        s->members[s->count++] = p;
    }
    LeaveCriticalSection(&dc_cs);
    return members ? S_OK : E_OUTOFMEMORY;
}

MISSING(shapes, 4) MISSING(shapes, 5) MISSING(shapes, 6) MISSING(shapes, 7) MISSING(shapes, 8) MISSING(shapes, 9)
MISSING(shapes, 10) MISSING(shapes, 11) MISSING(shapes, 12)

static const struct
{
    void *f[13];
} shapes_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, shapes_Add, shapes_4, shapes_5, shapes_6, shapes_7, shapes_8,
    shapes_9, shapes_10, shapes_11, shapes_12,
}};

/* ---- visuals ---- */

static void shared_release(struct shared *s)
{
    if (!s || InterlockedDecrement(&s->ref))
        return;
    list_remove(&s->entry);
    CloseHandle(s->handle);
    if (s->root)
        object_unuse(&s->root->object);
    free(s);
}

static HRESULT visual_set_float(struct visual *v, float *property, float value)
{
    if (isnan(value) || isinf(value))
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    *property = value;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT visual_animate(struct visual *v, float *property, void *animation)
{
    HRESULT hr;

    EnterCriticalSection(&dc_cs);
    hr = animated_value(animation, property);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI visual_SetOffsetXAnimation(void *iface, void *animation)
{
    struct visual *v = object_of(iface);

    return visual_animate(v, &v->offset[0], animation);
}

static HRESULT WINAPI visual_SetOffsetX(void *iface, float offset)
{
    struct visual *v = object_of(iface);

    TRACE("visual %p, %.8e.\n", v, offset);
    return visual_set_float(v, &v->offset[0], offset);
}

static HRESULT WINAPI visual_SetOffsetYAnimation(void *iface, void *animation)
{
    struct visual *v = object_of(iface);

    return visual_animate(v, &v->offset[1], animation);
}

static HRESULT WINAPI visual_SetOffsetY(void *iface, float offset)
{
    struct visual *v = object_of(iface);

    TRACE("visual %p, %.8e.\n", v, offset);
    return visual_set_float(v, &v->offset[1], offset);
}

static HRESULT WINAPI visual_SetTransformObject(void *iface, void *transform)
{
    struct parameters *t = known_transform(transform), *old;
    struct visual *v = object_of(iface);

    TRACE("visual %p, transform %p.\n", v, transform);
    if (transform && !t)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (t)
        object_use(&t->object);
    old = v->transform;
    v->transform = t;
    v->has_matrix = FALSE;
    if (old)
        object_unuse(&old->object);
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT visual_set_matrix(struct visual *v, D2D1_MATRIX_3X2_F matrix)
{
    struct parameters *old;

    EnterCriticalSection(&dc_cs);
    old = v->transform;
    v->transform = NULL;
    v->has_matrix = TRUE;
    v->matrix = matrix;
    if (old)
        object_unuse(&old->object);
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI visual_SetTransform(void *iface, const D2D1_MATRIX_3X2_F *matrix)
{
    TRACE("visual %p, matrix %p.\n", object_of(iface), matrix);
    return matrix ? visual_set_matrix(object_of(iface), *matrix) : E_INVALIDARG;
}

static HRESULT WINAPI visual_SetTransform3D(void *iface, const float *m)
{
    TRACE("visual %p, matrix %p.\n", object_of(iface), m);
    return m ? visual_set_matrix(object_of(iface), make_matrix(m[0], m[1], m[4], m[5], m[12], m[13])) : E_INVALIDARG;
}

static HRESULT WINAPI visual_SetTransformParent(void *iface, void *parent)
{
    struct visual *v = object_of(iface), *p = (struct visual *)known_object(parent, KIND_VISUAL);

    TRACE("visual %p, parent %p.\n", v, parent);
    if (parent && !p)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (p)
        object_use(&p->object);
    if (v->transform_parent)
        object_unuse(&v->transform_parent->object);
    v->transform_parent = p;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI visual_SetEffect(void *iface, void *effect)
{
    struct parameters *e = (struct parameters *)known_object(effect, KIND_PARAMETERS);
    struct visual *v = object_of(iface);

    TRACE("visual %p, effect %p.\n", v, effect);
    if (effect && !e)
    {
        ERR("Effect %p is none of ours and is left out.\n", effect);
        return S_OK;
    }
    EnterCriticalSection(&dc_cs);
    if (e)
        object_use(&e->object);
    if (v->effect)
        object_unuse(&v->effect->object);
    v->effect = e;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

/* -1 is "as the parent" */
static BOOL mode_exists(int mode, int last)
{
    return mode >= -1 && mode <= last;
}

static HRESULT WINAPI visual_SetBitmapInterpolationMode(void *iface, int mode)
{
    struct visual *v = object_of(iface);

    if (!mode_exists(mode, DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR))
        return E_INVALIDARG;
    v->interpolation = mode;
    return S_OK;
}

/* soft (0) or hard (1) edges */
static HRESULT WINAPI visual_SetBorderMode(void *iface, int mode)
{
    struct visual *v = object_of(iface);

    if (!mode_exists(mode, 1))
        return E_INVALIDARG;
    v->border = mode;
    return S_OK;
}

static HRESULT WINAPI visual_SetClipObject(void *iface, void *clip)
{
    struct parameters *c = (struct parameters *)known_object(clip, KIND_PARAMETERS);
    struct visual *v = object_of(iface);

    TRACE("visual %p, clip %p.\n", v, clip);
    if (clip && (!c || c->type != PARAMETERS_CLIP))
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (c)
        object_use(&c->object);
    if (v->clip_object)
        object_unuse(&v->clip_object->object);
    v->clip_object = c;
    v->has_clip = FALSE;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI visual_SetClip(void *iface, const D2D1_RECT_F *rect)
{
    struct visual *v = object_of(iface);

    TRACE("visual %p, rect %p.\n", v, rect);
    if (!rect)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (v->clip_object)
        object_unuse(&v->clip_object->object);
    v->clip_object = NULL;
    v->has_clip = TRUE;
    v->clip = *rect;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

/* ---- swap chains ---- */

/* MyOS (0277): dxgi.dll hands every picture of a swap chain for composition to this object, which lies in the swap chain's
 * private data (dxgi/swapchain.c, struct composition_sink). */
struct chain_sink
{
    const void *vtbl;
    LONG ref;
    struct surface *surface;    /* dc_cs; NULL: gone */
};

static const GUID chain_sink_guid = {0xa1c6e2f0, 0x5d3b, 0x4f6e, {0x9a, 0x27, 0x4d, 0x59, 0x4f, 0x53, 0x00, 0x02}};

/* what lies behind the handle of a swap chain (dxgi_private.h, struct composition_page) */
struct chain_page
{
    DWORD magic;
    DWORD process;
    ULONGLONG swapchain;
    DWORD rights, reserved;     /* COMPOSITIONOBJECT_* */
};

#define CHAIN_PAGE_MAGIC 0x43536d79

/* surfaces that were opened through a handle: the next swap chain made for it gives its pictures to them (0302) */
static struct list handle_surfaces = LIST_INIT(handle_surfaces);

static HRESULT target_show(struct target *t);
static void pictures_shown(void);

static HRESULT WINAPI chain_sink_QueryInterface(struct chain_sink *sink, REFIID iid, void **out)
{
    *out = NULL;
    if (!IsEqualGUID(iid, &IID_IUnknown))
        return E_NOINTERFACE;
    InterlockedIncrement(&sink->ref);
    *out = sink;
    return S_OK;
}

static ULONG WINAPI chain_sink_AddRef(struct chain_sink *sink)
{
    return InterlockedIncrement(&sink->ref);
}

/* (called with Direct3D's lock held when a swap chain goes: nothing may be waited for here) */
static ULONG WINAPI chain_sink_Release(struct chain_sink *sink)
{
    ULONG ref = InterlockedDecrement(&sink->ref);

    if (!ref)
        free(sink);
    return ref;
}

/* The picture of a swap chain goes into its surface.  dc_cs held */
static HRESULT chain_picture(struct surface *s, ID3D11Texture2D *picture, const D2D1_MATRIX_3X2_F *matrix, UINT width, UINT height)
{
    D3D11_BOX box = {0, 0, 0, 0, 0, 1};
    ID3D11Texture2D *texture;
    struct renderer *renderer;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Device *device;
    HRESULT hr;

    /* (0302: the first picture tells the device; the next swap chain for the same handle may have another one) */
    ID3D11Texture2D_GetDevice(picture, &device);
    if (!s->renderer || s->renderer->device != device)
    {
        if (FAILED(hr = renderer_for_device(device, &renderer)))
        {
            ID3D11Device_Release(device);
            return hr;
        }
        surface_forget_copy(s);
        if (s->bitmap)
            ID2D1Bitmap1_Release(s->bitmap);
        s->bitmap = NULL;
        if (s->texture)
            ID3D11Texture2D_Release(s->texture);
        s->texture = NULL;
        renderer_release(s->renderer);
        s->renderer = renderer;
    }
    ID3D11Device_Release(device);

    ID3D11Texture2D_GetDesc(picture, &desc);
    box.right = max(1, min(width, desc.Width));
    box.bottom = max(1, min(height, desc.Height));
    if (!s->texture || s->width != box.right || s->height != box.bottom || s->format != desc.Format)
    {
        s->format = desc.Format;
        if (FAILED(hr = surface_make_texture(s, box.right, box.bottom, &texture)))
        {
            ERR("No texture for a swap chain with %ux%u, format %u, hr %#lx.\n", box.right, box.bottom, desc.Format, hr);
            return hr;
        }
        surface_forget_copy(s);
        if (s->bitmap)
            ID2D1Bitmap1_Release(s->bitmap);
        s->bitmap = NULL;
        if (s->texture)
            ID3D11Texture2D_Release(s->texture);
        s->texture = texture;
        s->width = box.right;
        s->height = box.bottom;
        SetRect(&s->kept, 0, 0, box.right, box.bottom);
    }
    ID3D11DeviceContext_CopySubresourceRegion(s->renderer->immediate, (ID3D11Resource *)s->texture, 0, 0, 0, 0,
            (ID3D11Resource *)picture, 0, &box);
    s->matrix = *matrix;
    s->dirty = s->kept;
    ++s->version;
    return S_OK;
}

static BOOL target_shows(const struct target *t, const struct surface *s)
{
    UINT i;

    for (i = 0; i < t->shown_count; ++i)
        if (t->shown[i].surface == s)
            return TRUE;
    return FALSE;
}

static void WINAPI chain_sink_Picture(struct chain_sink *sink, IUnknown *picture, const D2D1_MATRIX_3X2_F *matrix, UINT width, UINT height)
{
    ID3D11Texture2D *texture;
    struct surface *s;
    struct target *t;
    BOOL first;

    if (FAILED(IUnknown_QueryInterface(picture, &IID_ID3D11Texture2D, (void **)&texture)))
        return;
    EnterCriticalSection(&dc_cs);
    s = sink->surface;
    first = s && !s->texture;           /* (it had no size: no picture has it so far) */
    if (s && SUCCEEDED(chain_picture(s, texture, matrix, width, height)))
    {
        LIST_FOR_EACH_ENTRY(t, &targets, struct target, entry)
            if (t->window && (first || target_shows(t, s)))
                target_show(t);
        pictures_shown();
    }
    LeaveCriticalSection(&dc_cs);
    ID3D11Texture2D_Release(texture);
}

static const struct
{
    void *f[4];
} chain_sink_vtbl =
{{
    chain_sink_QueryInterface, chain_sink_AddRef, chain_sink_Release, chain_sink_Picture,
}};

static BOOL object_use_alive(struct object *object)
{
    LONG uses = object->uses, was;

    while (uses)
    {
        if ((was = InterlockedCompareExchange(&object->uses, uses + 1, uses)) == uses)
            return TRUE;
        uses = was;
    }
    return FALSE;
}

/* The surface a swap chain's pictures go to; the caller gets a use of it.  dc_cs held */
static HRESULT surface_of_chain(IDXGISwapChain1 *chain, struct surface **out)
{
    D2D1_MATRIX_3X2_F matrix = identity;
    struct chain_sink *sink = NULL;
    UINT size = sizeof(sink), count = 0, width = ~0u, height = ~0u;
    DXGI_SWAP_CHAIN_DESC1 desc;
    IDXGISwapChain2 *chain2;
    ID3D11Texture2D *texture;
    ID3D11Device *device;
    struct surface *s;
    HRESULT hr;

    *out = NULL;
    if (SUCCEEDED(IDXGISwapChain1_GetPrivateData(chain, &chain_sink_guid, &size, &sink)) && sink)
    {
        s = sink->surface;
        if (s && !object_use_alive(&s->object))
            s = NULL;
        chain_sink_Release(sink);
        if ((*out = s))
            return S_OK;
    }

    if (FAILED(hr = IDXGISwapChain1_GetDevice(chain, &IID_ID3D11Device, (void **)&device)))
    {
        ERR("Swap chain %p is not one of Direct3D 11, hr %#lx: not shown.\n", chain, hr);
        return hr;
    }
    s = calloc(1, sizeof(*s));
    sink = calloc(1, sizeof(*sink));
    if (!s || !sink)
    {
        ID3D11Device_Release(device);
        free(s);
        free(sink);
        return E_OUTOFMEMORY;
    }
    sink->vtbl = &chain_sink_vtbl;
    sink->ref = 1;
    sink->surface = s;
    object_init(&s->object, KIND_SURFACE, &surface_vtbl);
    s->object.ref = 0;          /* no program has it yet */
    face_init(&s->size_face, &surface_size_vtbl, s);
    s->sink = sink;
    s->matrix = identity;
    IDXGISwapChain1_GetDesc1(chain, &desc);
    s->format = desc.Format;
    s->alpha = desc.AlphaMode;
    hr = renderer_for_device(device, &s->renderer);
    ID3D11Device_Release(device);

    /* What it has presented so far; its surface has the right size in any case, or it would not count as a part of the picture. */
    if (SUCCEEDED(hr))
    {
        if (SUCCEEDED(IDXGISwapChain1_QueryInterface(chain, &IID_IDXGISwapChain2, (void **)&chain2)))
        {
            IDXGISwapChain2_GetMatrixTransform(chain2, (DXGI_MATRIX_3X2_F *)&matrix);
            IDXGISwapChain2_GetSourceSize(chain2, &width, &height);
            IDXGISwapChain2_Release(chain2);
        }
        IDXGISwapChain1_GetLastPresentCount(chain, &count);
        if (SUCCEEDED(hr = IDXGISwapChain1_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&texture)))     /* (keeps the last picture) */
        {
            hr = chain_picture(s, texture, &matrix, width, height);
            ID3D11Texture2D_Release(texture);
        }
    }
    if (SUCCEEDED(hr))
        hr = IDXGISwapChain1_SetPrivateDataInterface(chain, &chain_sink_guid, (IUnknown *)sink);
    if (FAILED(hr))
    {
        ERR("Swap chain %p, %ux%u, format %u, is not shown, hr %#lx.\n", chain, desc.Width, desc.Height, desc.Format, hr);
        object_unuse(&s->object);
        return hr;
    }
    TRACE("swap chain %p, %ux%u, alpha %u, %u presents so far: surface %p.\n", chain, desc.Width, desc.Height, desc.AlphaMode, count, s);
    *out = s;
    return S_OK;
}

/* the swap chain behind a handle (dxgi's private interface gives it to Microsoft's composition engine); the caller releases it.
 * rights: COMPOSITIONOBJECT_*, 0 when the handle is none of a composition surface */
static IDXGISwapChain1 *chain_behind(HANDLE handle, DWORD *rights)
{
    struct chain_page *page = MapViewOfFile(handle, FILE_MAP_READ, 0, 0, sizeof(*page));
    IDXGISwapChain1 *chain = NULL;

    *rights = 0;
    if (!page)
        return NULL;
    if (page->magic == CHAIN_PAGE_MAGIC)
    {
        *rights = page->rights | 0x80000000;
        if (page->swapchain && page->process != GetCurrentProcessId())
            ERR("Handle %p is a swap chain of process %04lx: not shown.\n", handle, page->process);
        else if ((chain = (IDXGISwapChain1 *)(ULONG_PTR)page->swapchain))
            IDXGISwapChain1_AddRef(chain);
    }
    UnmapViewOfFile(page);
    return chain;
}

static BOOL same_object(HANDLE a, HANDLE b)
{
    static BOOL (WINAPI *same)(HANDLE, HANDLE);

    if (!same)
        same = (void *)GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CompareObjectHandles");
    return a == b || (same && same(a, b));
}

/* the surface somebody has opened through this handle before, or NULL; the caller gets a use of it.  dc_cs held */
static struct surface *surface_of_handle(HANDLE handle)
{
    struct surface *s;

    LIST_FOR_EACH_ENTRY(s, &handle_surfaces, struct surface, behind_entry)
        if (same_object(s->behind, handle) && object_use_alive(&s->object))
            return s;
    return NULL;
}

/* A surface that waits for the first swap chain of its handle: without a size, so nothing is drawn for it.  dc_cs held */
static HRESULT surface_that_waits(struct surface **out)
{
    struct chain_sink *sink = calloc(1, sizeof(*sink));
    struct surface *s = calloc(1, sizeof(*s));

    if (!s || !sink)
    {
        free(sink);
        free(s);
        return E_OUTOFMEMORY;
    }
    sink->vtbl = &chain_sink_vtbl;
    sink->ref = 1;
    sink->surface = s;
    object_init(&s->object, KIND_SURFACE, &surface_vtbl);
    s->object.ref = 0;          /* no program has it yet */
    face_init(&s->size_face, &surface_size_vtbl, s);
    s->sink = sink;
    s->matrix = identity;
    s->alpha = DXGI_ALPHA_MODE_IGNORE;
    *out = s;
    return S_OK;
}

/* dc_cs held; S_FALSE: the handle is none of a composition surface */
static HRESULT open_chain(HANDLE handle, IUnknown **out)
{
    IDXGISwapChain1 *chain;
    struct surface *s;
    HRESULT hr = S_OK;
    DWORD rights;

    chain = chain_behind(handle, &rights);
    if (!rights)
        return S_FALSE;
    if (!(rights & 1))          /* COMPOSITIONOBJECT_READ */
    {
        if (chain)
            IDXGISwapChain1_Release(chain);
        return E_ACCESSDENIED;
    }
    if (chain)
        hr = surface_of_chain(chain, &s);
    else if (!(s = surface_of_handle(handle)))
        hr = surface_that_waits(&s);
    if (SUCCEEDED(hr))
    {
        if (!s->behind && DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &s->behind, 0, FALSE, DUPLICATE_SAME_ACCESS))
            list_add_tail(&handle_surfaces, &s->behind_entry);
        hr = object_QueryInterface(&s->object.face, &IID_IUnknown, (void **)out);
        object_unuse(&s->object);
    }
    if (chain)
        IDXGISwapChain1_Release(chain);
    return hr;
}

/* number 5001, ours: dxgi.dll has made a swap chain for a handle.  A surface that was opened before takes its pictures. */
void WINAPI dcomp_chain_made(HANDLE handle, IDXGISwapChain1 *chain)
{
    DXGI_SWAP_CHAIN_DESC1 desc;
    struct surface *s;

    TRACE("handle %p, swap chain %p.\n", handle, chain);

    EnterCriticalSection(&dc_cs);
    if ((s = surface_of_handle(handle)))
    {
        IDXGISwapChain1_GetDesc1(chain, &desc);
        s->alpha = desc.AlphaMode;
        if (s->bitmap)
            ID2D1Bitmap1_Release(s->bitmap);        /* (the kind of transparency belongs to it) */
        s->bitmap = NULL;
        IDXGISwapChain1_SetPrivateDataInterface(chain, &chain_sink_guid, (IUnknown *)s->sink);
        object_unuse(&s->object);
    }
    LeaveCriticalSection(&dc_cs);
}

/* the handle of a surface whose swap chain comes later: a section with a struct chain_page (0x00200000: its kind is
 * "DxgkCompositionObject" when somebody asks; MyOS' ntdll, NtCreateSection) */
HRESULT WINAPI DCompositionCreateSurfaceHandle(DWORD access, SECURITY_ATTRIBUTES *attributes, HANDLE *handle)
{
    static LONG (WINAPI *create)(HANDLE *, ACCESS_MASK, void *, LARGE_INTEGER *, ULONG, ULONG, HANDLE);
    LARGE_INTEGER size = {.QuadPart = sizeof(struct chain_page)};
    struct chain_page *page;
    HANDLE section = NULL;
    HRESULT hr;

    TRACE("access %#lx, attributes %p, handle %p.\n", access, attributes, handle);

    if (!handle)
        return E_INVALIDARG;
    *handle = NULL;
    if (!create)
        create = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateSection");
    if (create(&section, SECTION_ALL_ACCESS, NULL, &size, PAGE_READWRITE, SEC_COMMIT | 0x00200000, NULL) || !section)
        return E_OUTOFMEMORY;
    if (!(page = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(*page))))
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(section);
        return hr;
    }
    page->magic = CHAIN_PAGE_MAGIC;
    page->rights = access & MAXIMUM_ALLOWED ? COMPOSITIONOBJECT_ALL_ACCESS : access & COMPOSITIONOBJECT_ALL_ACCESS;
    UnmapViewOfFile(page);
    if (attributes && attributes->bInheritHandle)
        SetHandleInformation(section, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    *handle = section;
    return S_OK;
}

static HRESULT WINAPI visual_SetContent(void *iface, IUnknown *content)
{
    struct visual *v = object_of(iface);
    struct object *known = NULL;
    struct surface *chain_surface = NULL;
    IUnknown *old;

    TRACE("visual %p, content %p.\n", v, content);

    if (content && SUCCEEDED(IUnknown_QueryInterface(content, &IID_dc_own_object, (void **)&known)))
    {
        if (known->kind != KIND_SURFACE && known->kind != KIND_SHAPES && known->kind != KIND_WINDOW)
            return E_INVALIDARG;
        content = NULL;
    }
    else if (content)
    {
        IDXGISwapChain1 *swapchain;

        known = NULL;
        if (FAILED(IUnknown_QueryInterface(content, &IID_IDXGISwapChain1, (void **)&swapchain)))
            return E_INVALIDARG;
        EnterCriticalSection(&dc_cs);
        if (SUCCEEDED(surface_of_chain(swapchain, &chain_surface)))
            known = &chain_surface->object;
        LeaveCriticalSection(&dc_cs);
        IDXGISwapChain1_Release(swapchain);
    }
    EnterCriticalSection(&dc_cs);
    if (content)
        IUnknown_AddRef(content);
    if (known)
        object_use(known);
    old = v->content;
    v->content = content;
    if (v->known)
        object_unuse(v->known);
    v->known = known;
    LeaveCriticalSection(&dc_cs);
    if (chain_surface)
        object_unuse(&chain_surface->object);
    if (old)
        IUnknown_Release(old);
    return S_OK;
}

static BOOL is_inside(const struct visual *v, const struct visual *tree)
{
    for (; v; v = v->parent)
        if (v == tree)
            return TRUE;
    return FALSE;
}

/* Without a visual to compare with "above" is above nothing: below all others. */
static HRESULT WINAPI visual_AddVisual(void *iface, void *child, BOOL above, void *reference)
{
    struct visual *c = (struct visual *)known_object(child, KIND_VISUAL);
    struct visual *r = (struct visual *)known_object(reference, KIND_VISUAL);
    struct visual *v = object_of(iface);
    HRESULT hr = S_OK;

    TRACE("visual %p, child %p, above %d, reference %p.\n", v, child, above, reference);

    if (!c || (reference && !r))
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (c->parent || c->target || is_inside(v, c) || (r && r->parent != v))
    {
        WARN("Visual %p cannot become a child of %p.\n", c, v);
        hr = E_INVALIDARG;
    }
    else
    {
        object_use(&c->object);
        c->parent = v;
        if (r)
        {
            if (above)
                list_add_after(&r->entry, &c->entry);
            else
                list_add_before(&r->entry, &c->entry);
        }
        else if (above)
            list_add_head(&v->children, &c->entry);
        else
            list_add_tail(&v->children, &c->entry);
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

/* dc_cs held */
static void visual_leave_parent(struct visual *v)
{
    list_remove(&v->entry);
    v->parent = NULL;
    object_unuse(&v->object);
}

static HRESULT WINAPI visual_RemoveVisual(void *iface, void *child)
{
    struct visual *v = object_of(iface), *c = (struct visual *)known_object(child, KIND_VISUAL);
    HRESULT hr = E_INVALIDARG;

    TRACE("visual %p, child %p.\n", v, child);

    EnterCriticalSection(&dc_cs);
    if (c && c->parent == v)
    {
        visual_leave_parent(c);
        hr = S_OK;
    }
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI visual_RemoveAllVisuals(void *iface)
{
    struct visual *v = object_of(iface);

    TRACE("visual %p.\n", v);

    EnterCriticalSection(&dc_cs);
    while (!list_empty(&v->children))
        visual_leave_parent(LIST_ENTRY(list_head(&v->children), struct visual, entry));
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI visual_SetCompositeMode(void *iface, int mode)
{
    if (!mode_exists(mode, DCOMPOSITION_COMPOSITE_MODE_MIN_BLEND))
        return E_INVALIDARG;
    if (mode > DCOMPOSITION_COMPOSITE_MODE_SOURCE_OVER)
        ERR("Visual %p: mode %d is drawn as \"over\".\n", object_of(iface), mode);
    return S_OK;
}

static HRESULT WINAPI visual_SetOpacityMode(void *iface, int mode)
{
    struct visual *v = object_of(iface);

    if (!mode_exists(mode, 1))
        return E_INVALIDARG;
    v->opacity_mode = mode;
    return S_OK;
}

static HRESULT WINAPI visual_SetOtherMode(void *iface, int mode)
{
    return mode_exists(mode, 1) ? S_OK : E_INVALIDARG;
}

static HRESULT WINAPI visual_nothing(void *iface, UINT value)
{
    return S_OK;
}

static HRESULT WINAPI visual_nothing_at_all(void *iface)
{
    return S_OK;
}

static HRESULT WINAPI visual_SetOffsetZAnimation(void *iface, void *animation)
{
    struct visual *v = object_of(iface);

    return visual_animate(v, &v->offset[2], animation);
}

static HRESULT WINAPI visual_SetOffsetZ(void *iface, float offset)
{
    struct visual *v = object_of(iface);

    return visual_set_float(v, &v->offset[2], offset);
}

static HRESULT WINAPI visual_SetOpacityAnimation(void *iface, void *animation)
{
    struct visual *v = object_of(iface);

    return visual_animate(v, &v->opacity, animation);
}

static HRESULT WINAPI visual_SetOpacity(void *iface, float opacity)
{
    struct visual *v = object_of(iface);

    TRACE("visual %p, %.8e.\n", v, opacity);
    return visual_set_float(v, &v->opacity, opacity);
}

static HRESULT WINAPI visual_SetVisible(void *iface, BOOL visible)
{
    struct visual *v = object_of(iface);

    TRACE("visual %p, visible %d.\n", v, visible);
    v->hidden = !visible;
    return S_OK;
}

/* The size of a visual does not cut or stretch what it shows; its children may be placed by parts of it. */
#define VISUAL_NUMBER(name, field) \
static HRESULT WINAPI visual_##name(void *iface, float value) \
{ \
    struct visual *v = object_of(iface); \
\
    TRACE("visual %p, " #name " %.8e.\n", v, value); \
    return visual_set_float(v, &v->field, value); \
}
VISUAL_NUMBER(SetWidth, size[0])
VISUAL_NUMBER(SetHeight, size[1])
VISUAL_NUMBER(SetRelativeOffsetX, relative_offset[0])
VISUAL_NUMBER(SetRelativeOffsetY, relative_offset[1])
VISUAL_NUMBER(SetRelativeWidth, relative_size[0])
VISUAL_NUMBER(SetRelativeHeight, relative_size[1])

static const struct
{
    void *f[34];
} visual_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release,
    visual_SetOffsetXAnimation, visual_SetOffsetX, visual_SetOffsetYAnimation, visual_SetOffsetY,
    visual_SetTransformObject, visual_SetTransform, visual_SetTransformParent, visual_SetEffect,
    visual_SetBitmapInterpolationMode, visual_SetBorderMode, visual_SetClipObject, visual_SetClip, visual_SetContent,
    visual_AddVisual, visual_RemoveVisual, visual_RemoveAllVisuals, visual_SetCompositeMode,
    /* IDCompositionVisual2 */
    visual_SetOpacityMode, visual_SetOtherMode /* SetBackFaceVisibility */,
    /* IDCompositionVisualDebug */
    visual_nothing /* EnableHeatMap */, visual_nothing_at_all, visual_nothing_at_all, visual_nothing_at_all,
    /* IDCompositionVisual3 */
    visual_SetOtherMode /* SetDepthMode */, visual_SetOffsetZAnimation, visual_SetOffsetZ, visual_SetOpacityAnimation,
    visual_SetOpacity, visual_SetTransformObject, visual_SetTransform3D, visual_SetVisible,
}};

/* A sink is a window here, win32u tells which one; the target's window gets a property with it, and win32u sends what the mouse
 * does over that window there (MyOS: wine/win32u_myos/inputsink.h). */
static HRESULT WINAPI visual_SetInputSink(void *iface, HANDLE sink)
{
    LONG (WINAPI *luid_of)(HANDLE, LUID *);
    struct visual *v = object_of(iface);
    LUID luid = {0};

    TRACE("visual %p, sink %p.\n", v, sink);
    luid_of = (void *)GetProcAddress(GetModuleHandleW(L"win32u.dll"), "NtQueryCompositionInputSinkLuid");
    if (sink && (!luid_of || luid_of(sink, &luid) < 0))
        return E_INVALIDARG;
    v->input = (HWND)(LONG_PTR)(LONG)luid.LowPart;
    return S_OK;
}

MISSING(visual_size, 34) MISSING(visual_size, 42) MISSING(visual_size, 43) MISSING(visual_size, 44) MISSING(visual_size, 45)

#define VISUAL3 \
    object_QueryInterface, object_AddRef, object_Release, \
    visual_SetOffsetXAnimation, visual_SetOffsetX, visual_SetOffsetYAnimation, visual_SetOffsetY, \
    visual_SetTransformObject, visual_SetTransform, visual_SetTransformParent, visual_SetEffect, \
    visual_SetBitmapInterpolationMode, visual_SetBorderMode, visual_SetClipObject, visual_SetClip, visual_SetContent, \
    visual_AddVisual, visual_RemoveVisual, visual_RemoveAllVisuals, visual_SetCompositeMode, visual_SetOpacityMode, \
    visual_SetOtherMode, visual_nothing, visual_nothing_at_all, visual_nothing_at_all, visual_nothing_at_all, \
    visual_SetOtherMode, visual_SetOffsetZAnimation, visual_SetOffsetZ, visual_SetOpacityAnimation, visual_SetOpacity, \
    visual_SetTransformObject, visual_SetTransform3D, visual_SetVisible

static const struct
{
    void *f[46];
} visual_size_vtbl =
{{
    VISUAL3, visual_size_34, visual_SetInputSink, visual_SetWidth, visual_SetHeight, visual_SetRelativeOffsetX,
    visual_SetRelativeOffsetY, visual_SetRelativeWidth, visual_SetRelativeHeight, visual_size_42, visual_size_43,
    visual_size_44, visual_size_45,
}};

MISSING(visual_input, 34) MISSING(visual_input, 35) MISSING(visual_input, 36) MISSING(visual_input, 37)
MISSING(visual_input, 38) MISSING(visual_input, 39) MISSING(visual_input, 40) MISSING(visual_input, 41)
MISSING(visual_input, 42) MISSING(visual_input, 44) MISSING(visual_input, 45)

static const struct
{
    void *f[46];
} visual_input_vtbl =
{{
    VISUAL3, visual_input_34, visual_input_35, visual_input_36, visual_input_37, visual_input_38, visual_input_39,
    visual_input_40, visual_input_41, visual_input_42, visual_nothing /* SetTransparentForInput */, visual_input_44,
    visual_input_45,
}};

static HRESULT visual_create(void **out)
{
    struct visual *v;

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!(v = calloc(1, sizeof(*v))))
        return E_OUTOFMEMORY;
    object_init(&v->object, KIND_VISUAL, &visual_vtbl);
    face_init(&v->size_face, &visual_size_vtbl, v);
    face_init(&v->input_face, &visual_input_vtbl, v);
    list_init(&v->children);
    v->opacity = 1.0f;
    v->interpolation = v->border = v->opacity_mode = -1;
    TRACE("-> visual %p.\n", v);
    *out = &v->object.face;
    return S_OK;
}

/* ---- from the tree to the picture ---- */

struct picture
{
    struct leaf *leaves;
    UINT count, size;
    BOOL failed, shared;
    HWND input;                 /* the topmost part's */
    const struct round *round;  /* what is added now lies in such a clip */
};

/* does a round corner cut anything off? */
static BOOL round_cuts(const struct round *round, const D2D1_RECT_F *r)
{
    const D2D1_RECT_F *q = &round->rect;
    UINT i;

    for (i = 0; i < 4; ++i)
        if (round->x[i] > 0.0f && round->y[i] > 0.0f && (i & 1 ? r->right > q->right - round->x[i] : r->left < q->left + round->x[i])
                && (i & 2 ? r->bottom > q->bottom - round->y[i] : r->top < q->top + round->y[i]))
            return TRUE;
    return FALSE;
}

static void picture_add(struct picture *p, const struct leaf *leaf)
{
    struct leaf *leaves;

    if (is_empty(&leaf->clip) || leaf->opacity <= 0.0f)
        return;
    if (p->count == p->size)
    {
        if (!(leaves = realloc(p->leaves, (p->size + 16) * sizeof(*leaves))))
        {
            p->failed = TRUE;
            return;
        }
        p->leaves = leaves;
        p->size += 16;
    }
    p->leaves[p->count] = *leaf;
    if (p->round && round_cuts(p->round, &leaf->clip))
    {
        p->leaves[p->count].rounded = TRUE;
        p->leaves[p->count].round = *p->round;
    }
    ++p->count;
}

/* The size of a visual (own part + share of the parent's) and that of the room it lies in: its parent or, for a root, the
 * window.  A tree that is shown through its handle lies in the visual that shows it. */
static D2D1_SIZE_F room_of(const struct visual *v, const struct visual *host);

/* The picture of a brush: its place in the box of the visual. */
static D2D1_MATRIX_3X2_F brush_matrix(const struct tree_brush *b, const D2D1_SIZE_F *box, float width, float height)
{
    D2D1_MATRIX_3X2_F m = identity;
    float x = 1.0f, y = 1.0f;

    if (b->stretch && width > 0.0f && height > 0.0f)
    {
        x = box->width / width;
        y = box->height / height;
        if (b->stretch == 2)
            x = y = min(x, y);
        else if (b->stretch == 3)
            x = y = max(x, y);
    }
    m._11 = x;
    m._22 = y;
    m._31 = (box->width - width * x) * b->align[0];
    m._32 = (box->height - height * y) * b->align[1];
    return multiply(&m, &b->matrix);
}

static D2D1_SIZE_F size_of(const struct visual *v, const struct visual *host)
{
    D2D1_SIZE_F size = {v->size[0], v->size[1]}, room;

    if (v->relative_size[0] || v->relative_size[1])
    {
        room = room_of(v, host);
        size.width += v->relative_size[0] * room.width;
        size.height += v->relative_size[1] * room.height;
    }
    return size;
}

static D2D1_SIZE_F room_of(const struct visual *v, const struct visual *host)
{
    D2D1_SIZE_F room = {0.0f, 0.0f};
    RECT client;

    if (v->parent)
        return size_of(v->parent, host);
    if (host && host != v)
        return size_of(host, NULL);
    if (v->target && v->target->window && GetClientRect(v->target->window, &client))
    {
        room.width = client.right;
        room.height = client.bottom;
    }
    return room;
}

static D2D1_MATRIX_3X2_F visual_matrix(const struct visual *v, const struct visual *host)
{
    D2D1_MATRIX_3X2_F m = make_matrix(1.0f, 0.0f, 0.0f, 1.0f, v->offset[0], v->offset[1]), t;
    D2D1_SIZE_F room;

    if (v->relative_offset[0] || v->relative_offset[1])
    {
        room = room_of(v, host);
        m._31 += v->relative_offset[0] * room.width;
        m._32 += v->relative_offset[1] * room.height;
    }

    if (v->has_matrix)
        m = multiply(&m, &v->matrix);
    else if (v->transform)
    {
        t = parameters_matrix(v->transform);
        m = multiply(&m, &t);
    }
    /* A three-dimensional transform is an effect, too.  Microsoft's composition engine gives the place of what other compositors draw this way: the ground of a CommandBarFlyout
     * covered its upper left quarter only on a display with 200 %. */
    if (v->effect && (v->effect->type != PARAMETERS_EFFECTS || v->effect->count))
    {
        t = parameters_matrix(v->effect);
        m = multiply(&m, &t);
    }
    return m;
}

/* where a visual lies in its target, for those that borrow the coordinates of another one */
static D2D1_MATRIX_3X2_F matrix_to_root(const struct visual *v)
{
    D2D1_MATRIX_3X2_F m = visual_matrix(v, NULL), p;

    if (v->transform_parent)
        p = matrix_to_root(v->transform_parent);
    else if (v->parent)
        p = matrix_to_root(v->parent);
    else
        return m;
    return multiply(&m, &p);
}

/* host: the visual that shows the tree v belongs to through its handle, NULL for the target's own tree */
static void walk(struct picture *p, const struct visual *v, const struct visual *host, const D2D1_MATRIX_3X2_F *parent,
        D2D1_RECT_F clip, float opacity, int interpolation, UINT depth)
{
    D2D1_MATRIX_3X2_F m = visual_matrix(v, host), o;
    const struct round *before = p->round, *round = before;
    const struct visual *child;
    struct round corners;
    struct leaf leaf;
    D2D1_RECT_F r;
    UINT i;

    if (v->hidden || depth > 256)
        return;
    if (v->transform_parent)
    {
        o = matrix_to_root(v->transform_parent);
        m = multiply(&m, &o);
    }
    else
        m = multiply(&m, parent);
    opacity *= max(0.0f, min(1.0f, v->opacity));
    if (v->effect && v->effect->type == PARAMETERS_EFFECTS)
        opacity *= max(0.0f, min(1.0f, v->effect->v[0]));
    if (v->interpolation >= 0)
        interpolation = v->interpolation;
    if (v->has_clip || v->clip_object)
    {
        static BOOL told;

        if (v->has_clip)
            r = v->clip;
        else
        {
            r.left = v->clip_object->v[0];
            r.top = v->clip_object->v[1];
            r.right = v->clip_object->v[2];
            r.bottom = v->clip_object->v[3];
        }
        if (!is_upright(&m) && !told)
        {
            told = TRUE;
            ERR("A turned clip is taken as the upright box around it.\n");
        }
        r = transform_rect(&r, &m);
        clip = intersect(&clip, &r);
        if (v->clip_object && m._11 > 0.0f && m._22 > 0.0f && is_upright(&m))
        {
            corners.rect = r;
            for (i = 0; i < 4; ++i)
            {
                corners.x[i] = min(max(v->clip_object->v[4 + 2 * i], 0.0f) * m._11, (r.right - r.left) / 2.0f);
                corners.y[i] = min(max(v->clip_object->v[5 + 2 * i], 0.0f) * m._22, (r.bottom - r.top) / 2.0f);
                if (corners.x[i] > 0.0f && corners.y[i] > 0.0f)
                    round = &corners;
            }
        }
    }
    if (is_empty(&clip) || opacity <= 0.0f)
        return;
    p->round = round;

    if (v->input)
        p->input = v->input;
    memset(&leaf, 0, sizeof(leaf));
    leaf.interpolation = interpolation;
    if (v->filled)
    {
        D2D1_SIZE_F size = size_of(v, host);

        leaf.color = v->fill;
        leaf.rect.right = size.width;
        leaf.rect.bottom = size.height;
        leaf.matrix = m;
        leaf.opacity = opacity;
        r = transform_rect(&leaf.rect, &m);
        leaf.clip = intersect(&clip, &r);
        picture_add(p, &leaf);
        memset(&leaf, 0, sizeof(leaf));
        leaf.interpolation = interpolation;
    }
    if (v->known && v->known->kind == KIND_SURFACE)
    {
        struct surface *s = (struct surface *)v->known;

        leaf.surface = s;
        leaf.version = s->version;
        leaf.rect.left = s->kept.left;
        leaf.rect.top = s->kept.top;
        leaf.rect.right = s->kept.right;
        leaf.rect.bottom = s->kept.bottom;
        leaf.matrix = s->sink ? multiply(&s->matrix, &m) : m;
        leaf.opacity = opacity;
        if (v->pictured)
        {
            D2D1_SIZE_F box = size_of(v, host);
            D2D1_RECT_F all = {0.0f, 0.0f, box.width, box.height};

            leaf.matrix = brush_matrix(&v->brush, &box, s->width, s->height);
            leaf.matrix = multiply(&leaf.matrix, &m);
            leaf.opacity *= v->brush.strength;
            leaf.color = v->brush.tint;
            leaf.tinted = v->brush.tinted;
            r = transform_rect(&all, &m);
            clip = intersect(&clip, &r);        /* (a brush has no children: nothing else is cut) */
            leaf.interpolation = v->brush.interpolation ? DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR
                    : DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR;
        }
        r = transform_rect(&leaf.rect, &leaf.matrix);
        leaf.clip = intersect(&clip, &r);
        picture_add(p, &leaf);
    }
    else if (v->known && v->known->kind == KIND_WINDOW)
    {
        RECT size;

        /* its size does not matter: it changes without anybody telling (Edge's is still empty when it hands it over) */
        leaf.window = ((struct window_content *)v->known)->window;
        if (GetClientRect(leaf.window, &size))
        {
            leaf.rect.right = max(1, size.right);
            leaf.rect.bottom = max(1, size.bottom);
            leaf.matrix = m;
            leaf.opacity = opacity;
            leaf.clip = clip;
            picture_add(p, &leaf);
        }
    }
    else if (v->known && v->known->kind == KIND_SHAPES)
    {
        struct shapes *s = (struct shapes *)v->known;

        for (i = 0; i < s->count; ++i)
        {
            struct primitive *q = s->members[i];

            leaf.surface = q->surface;
            leaf.version = q->surface ? q->surface->version : 0;
            leaf.color = q->color;
            leaf.rect = q->rect;
            leaf.matrix = multiply(&q->matrix, &m);
            leaf.opacity = opacity * q->opacity;
            r = transform_rect(&leaf.rect, &leaf.matrix);
            leaf.clip = intersect(&clip, &r);
            picture_add(p, &leaf);
        }
    }
    if (v->shared)
    {
        const struct shared_content *c = &v->shared->page->content;
        RECT size;

        p->shared = TRUE;
        if (v->shared->root)
            walk(p, v->shared->root, v, &m, clip, opacity, interpolation, depth + 1);
        else if (v->shared->page->target_side != GetCurrentProcessId() && c->window
                && GetClientRect((HWND)(ULONG_PTR)c->window, &size))
        {
            memset(&leaf, 0, sizeof(leaf));
            leaf.window = (HWND)(ULONG_PTR)c->window;
            leaf.rect.right = size.right;
            leaf.rect.bottom = size.bottom;
            leaf.matrix = multiply(&c->matrix, &m);
            leaf.opacity = opacity * c->opacity;
            r = transform_rect(&c->clip, &m);
            leaf.clip = intersect(&clip, &r);
            picture_add(p, &leaf);
        }
    }

    LIST_FOR_EACH_ENTRY(child, &v->children, struct visual, entry)
        walk(p, child, host, &m, clip, opacity, interpolation, depth + 1);
    p->round = before;
}

/* The colour behind transparent parts: what the window would show itself.  A window says what it wants there with DwmSetWindowAttribute (dwmapi keeps it in window
 * properties): one of Windows 11's backdrops, whose tone the window driver uses, too (win32u, read_glass), and whether it is dark.  Without a word from the window the
 * system's setting counts.  Until December 2026 only that did: Paint, set to dark by its user, had white texts on a light ground. */
static D2D1_COLOR_F window_color(HWND window)
{
    static const D2D1_COLOR_F light = {0.953f, 0.953f, 0.953f, 1.0f}, dark = {0.125f, 0.125f, 0.125f, 1.0f},
            light_tabs = {0.910f, 0.910f, 0.910f, 1.0f}, dark_tabs = {0.110f, 0.110f, 0.110f, 1.0f},
            light_menu = {0.976f, 0.976f, 0.976f, 1.0f}, dark_menu = {0.173f, 0.173f, 0.173f, 1.0f};
    HWND root = GetAncestor(window, GA_ROOT);
    ULONG_PTR backdrop = (ULONG_PTR)GetPropW(root, L"MyOSBackdrop");
    BOOL is_dark = !!GetPropW(root, L"MyOSDwmDark");
    DWORD value = 1, size = sizeof(value);

    if (backdrop == 3)      /* DWMSBT_TRANSIENTWINDOW */
        return is_dark ? dark_menu : light_menu;
    if (backdrop == 4)      /* DWMSBT_TABBEDWINDOW */
        return is_dark ? dark_tabs : light_tabs;
    if (backdrop == 2 || is_dark)
        return is_dark ? dark : light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &value, &size);
    return value ? light : dark;
}

/* A pop-up window that has no surface of its own (WS_EX_NOREDIRECTIONBITMAP) is nothing but its tree: where that is clear, the windows
 * behind it are seen, for instance around the round corners and in the shadow of a menu.  The window manager does so for layered
 * windows with a picture of their own (UpdateLayeredWindow).  The style is set by the thread the window belongs to, when it makes
 * the target: that sends messages. */
static void target_look_at_window(struct target *t)
{
    DWORD style = GetWindowLongW(t->window, GWL_STYLE), ex_style = GetWindowLongW(t->window, GWL_EXSTYLE), flags;

    if (!(ex_style & WS_EX_NOREDIRECTIONBITMAP) || (style & (WS_CHILD | WS_POPUP)) != WS_POPUP
            || (style & WS_CAPTION) == WS_CAPTION || GetWindowThreadProcessId(t->window, NULL) != GetCurrentThreadId())
        return;
    if (ex_style & WS_EX_LAYERED)
    {
        /* The program shows it as a whole (SetLayeredWindowAttributes): the two do not go together. */
        if (GetLayeredWindowAttributes(t->window, NULL, NULL, &flags))
            return;
    }
    else
        SetWindowLongW(t->window, GWL_EXSTYLE, ex_style | WS_EX_LAYERED);
    TRACE("window %p shows what is behind it.\n", t->window);
    t->clear = TRUE;
}

/* the finished picture of such a window goes to the window manager */
static HRESULT target_show_clear(struct target *t, struct renderer *renderer)
{
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    SIZE size = {t->width, t->height};
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11DeviceContext *context;
    POINT from = {0, 0};
    BITMAPINFO info = {{sizeof(info.bmiHeader)}};
    HBITMAP bitmap, before;
    HRESULT hr;
    void *bits;
    HDC dc;
    UINT y;

    info.bmiHeader.biWidth = t->width;
    info.bmiHeader.biHeight = -(LONG)t->height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    if (!(dc = CreateCompatibleDC(NULL)))
        return E_OUTOFMEMORY;
    if (!(bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0)))
    {
        DeleteDC(dc);
        return E_OUTOFMEMORY;
    }
    ID3D11Device_GetImmediateContext(renderer->device, &context);
    if (renderer->protection)
        ID3D11Multithread_Enter(renderer->protection);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)t->copy, (ID3D11Resource *)t->picture);
    if (SUCCEEDED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)t->copy, 0, D3D11_MAP_READ, 0, &map)))
    {
        for (y = 0; y < t->height; ++y)
            memcpy((BYTE *)bits + (size_t)y * t->width * 4, (const BYTE *)map.pData + (size_t)y * map.RowPitch, (size_t)t->width * 4);
        ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)t->copy, 0);
    }
    if (renderer->protection)
        ID3D11Multithread_Leave(renderer->protection);
    ID3D11DeviceContext_Release(context);
    if (SUCCEEDED(hr))
    {
        before = SelectObject(dc, bitmap);
        if (!UpdateLayeredWindow(t->window, NULL, NULL, &size, dc, &from, 0, &blend, ULW_ALPHA))
            hr = HRESULT_FROM_WIN32(GetLastError());
        SelectObject(dc, before);
    }
    DeleteObject(bitmap);
    DeleteDC(dc);
    return hr;
}

static void target_forget_output(struct target *t)
{
    if (t->back)
        ID2D1Bitmap1_Release(t->back);
    if (t->swapchain)
        IDXGISwapChain1_Release(t->swapchain);
    if (t->picture)
        ID3D11Texture2D_Release(t->picture);
    if (t->copy)
        ID3D11Texture2D_Release(t->copy);
    renderer_release(t->renderer);
    t->picture = t->copy = NULL;
    t->back = NULL;
    t->swapchain = NULL;
    t->renderer = NULL;
    t->has_picture = FALSE;
}

static HRESULT target_make_output(struct target *t, struct renderer *renderer, UINT width, UINT height)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    ID3D11Texture2D *texture;
    HRESULT hr;

    if (t->renderer != renderer || (t->clear && (t->width != width || t->height != height)))
        target_forget_output(t);
    if (t->clear)
    {
        D3D11_TEXTURE2D_DESC texture_desc = {width, height, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1}, D3D11_USAGE_DEFAULT,
                D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};

        if (t->back)
            return S_OK;
        if (FAILED(hr = ID3D11Device_CreateTexture2D(renderer->device, &texture_desc, NULL, &t->picture)))
            return hr;
        texture_desc.Usage = D3D11_USAGE_STAGING;
        texture_desc.BindFlags = 0;
        texture_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(hr = ID3D11Device_CreateTexture2D(renderer->device, &texture_desc, NULL, &t->copy)))
            hr = bitmap_for_texture(renderer, t->picture, DXGI_FORMAT_B8G8R8A8_UNORM, FALSE,
                    D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, &t->back);
        InterlockedIncrement(&renderer->ref);
        t->renderer = renderer;
        t->width = width;
        t->height = height;
        if (FAILED(hr))
            target_forget_output(t);
        return hr;
    }
    if (!t->swapchain)
    {
        desc.Width = width;
        desc.Height = height;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        if (FAILED(hr = IDXGIFactory2_CreateSwapChainForHwnd(renderer->factory, (IUnknown *)renderer->device, t->window,
                &desc, NULL, NULL, &t->swapchain)))
        {
            ERR("No swap chain, hr %#lx.\n", hr);
            return hr;
        }
        IDXGIFactory2_MakeWindowAssociation(renderer->factory, t->window, DXGI_MWA_NO_WINDOW_CHANGES
                | DXGI_MWA_NO_ALT_ENTER);
        InterlockedIncrement(&renderer->ref);
        t->renderer = renderer;
    }
    else if (t->width != width || t->height != height)
    {
        if (t->back)
            ID2D1Bitmap1_Release(t->back);
        t->back = NULL;
        t->has_picture = FALSE;
        if (FAILED(hr = IDXGISwapChain1_ResizeBuffers(t->swapchain, 0, width, height, DXGI_FORMAT_UNKNOWN, 0)))
        {
            ERR("No other size, hr %#lx.\n", hr);
            return hr;
        }
    }
    t->width = width;
    t->height = height;
    if (!t->back)
    {
        if (FAILED(hr = IDXGISwapChain1_GetBuffer(t->swapchain, 0, &IID_ID3D11Texture2D, (void **)&texture)))
            return hr;
        hr = bitmap_for_texture(renderer, texture, DXGI_FORMAT_B8G8R8A8_UNORM, TRUE,
                D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, &t->back);
        ID3D11Texture2D_Release(texture);
        if (FAILED(hr))
            return hr;
    }
    return S_OK;
}

/* what a clip with round corners leaves of a colour or a picture; FALSE: it has to be drawn as it is */
static BOOL draw_rounded_leaf(struct renderer *r, const struct leaf *leaf)
{
    const float left = leaf->round.rect.left, top = leaf->round.rect.top, right = leaf->round.rect.right,
            bottom = leaf->round.rect.bottom, *x = leaf->round.x, *y = leaf->round.y;
    /* a line to the first point of each corner, then its arc to the second one */
    const D2D1_POINT_2F lines[4] = {{right - x[1], top}, {right, bottom - y[3]}, {left + x[2], bottom}, {left, top + y[0]}};
    const D2D1_ARC_SEGMENT arcs[4] =
    {
        {{right, top + y[1]}, {x[1], y[1]}, 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL},
        {{right - x[3], bottom}, {x[3], y[3]}, 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL},
        {{left, bottom - y[2]}, {x[2], y[2]}, 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL},
        {{left + x[0], top}, {x[0], y[0]}, 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL},
    };
    static const UINT corners[4] = {1, 3, 2, 0};
    ID2D1DeviceContext *context = r->context;
    ID2D1GeometrySink *sink;
    ID2D1PathGeometry *path;
    ID2D1Brush *brush = NULL;
    ID2D1Factory *factory;
    ID2D1Bitmap1 *bitmap;
    HRESULT hr;
    UINT i;

    if (leaf->tinted || !is_upright(&leaf->matrix))
        return FALSE;
    if (leaf->surface)
    {
        const D2D1_BITMAP_BRUSH_PROPERTIES1 desc = {D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                leaf->interpolation == DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_LINEAR};
        const D2D1_MATRIX_3X2_F start = make_matrix(1.0f, 0.0f, 0.0f, 1.0f, leaf->rect.left, leaf->rect.top);
        const D2D1_BRUSH_PROPERTIES place = {leaf->opacity, multiply(&start, &leaf->matrix)};

        if (FAILED(surface_bitmap(leaf->surface, r, &bitmap)) || !bitmap || FAILED(ID2D1DeviceContext_CreateBitmapBrush(context,
                (ID2D1Bitmap *)bitmap, &desc, &place, (ID2D1BitmapBrush1 **)&brush)))
            return FALSE;
    }
    else
    {
        if (FAILED(ID2D1DeviceContext_CreateSolidColorBrush(context, &leaf->color, NULL, (ID2D1SolidColorBrush **)&brush)))
            return FALSE;
        ID2D1Brush_SetOpacity(brush, leaf->opacity);
    }

    ID2D1DeviceContext_GetFactory(context, &factory);
    if (SUCCEEDED(hr = ID2D1Factory_CreatePathGeometry(factory, &path)))
    {
        if (SUCCEEDED(hr = ID2D1PathGeometry_Open(path, &sink)))
        {
            ID2D1GeometrySink_BeginFigure(sink, arcs[3].point, D2D1_FIGURE_BEGIN_FILLED);
            for (i = 0; i < 4; ++i)
            {
                ID2D1GeometrySink_AddLine(sink, lines[i]);
                if (x[corners[i]] > 0.0f && y[corners[i]] > 0.0f)
                    ID2D1GeometrySink_AddArc(sink, &arcs[i]);
            }
            ID2D1GeometrySink_EndFigure(sink, D2D1_FIGURE_END_CLOSED);
            hr = ID2D1GeometrySink_Close(sink);
            ID2D1GeometrySink_Release(sink);
        }
        if (SUCCEEDED(hr))
        {
            ID2D1DeviceContext_PushAxisAlignedClip(context, &leaf->clip, D2D1_ANTIALIAS_MODE_ALIASED);
            ID2D1DeviceContext_SetTransform(context, &identity);
            ID2D1DeviceContext_SetAntialiasMode(context, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            ID2D1DeviceContext_FillGeometry(context, (ID2D1Geometry *)path, brush, NULL);
            ID2D1DeviceContext_PopAxisAlignedClip(context);
        }
        ID2D1PathGeometry_Release(path);
    }
    ID2D1Factory_Release(factory);
    ID2D1Brush_Release(brush);
    return SUCCEEDED(hr);
}

static void draw_leaf(struct renderer *r, const struct leaf *leaf)
{
    ID2D1DeviceContext *context = r->context;
    ID2D1SolidColorBrush *brush;
    ID2D1Bitmap1 *bitmap;
    BOOL whole_pixels;
    HRESULT hr;

    if (leaf->window || (leaf->rounded && draw_rounded_leaf(r, leaf)))
        return;
    whole_pixels = leaf->matrix._11 == 1.0f && leaf->matrix._22 == 1.0f && !leaf->matrix._12 && !leaf->matrix._21
            && leaf->matrix._31 == floorf(leaf->matrix._31) && leaf->matrix._32 == floorf(leaf->matrix._32);
    ID2D1DeviceContext_PushAxisAlignedClip(context, &leaf->clip, D2D1_ANTIALIAS_MODE_ALIASED);
    ID2D1DeviceContext_SetTransform(context, &leaf->matrix);
    ID2D1DeviceContext_SetAntialiasMode(context, whole_pixels ? D2D1_ANTIALIAS_MODE_ALIASED
            : D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (leaf->surface)
    {
        if (SUCCEEDED(hr = surface_bitmap(leaf->surface, r, &bitmap)) && bitmap && leaf->tinted)
        {
            /* the picture says where, the colour what */
            if (SUCCEEDED(ID2D1DeviceContext_CreateSolidColorBrush(context, &leaf->color, NULL, &brush)))
            {
                ID2D1SolidColorBrush_SetOpacity(brush, leaf->opacity);
                ID2D1DeviceContext_SetAntialiasMode(context, D2D1_ANTIALIAS_MODE_ALIASED);
                ID2D1DeviceContext_FillOpacityMask(context, (ID2D1Bitmap *)bitmap, (ID2D1Brush *)brush, &leaf->rect, NULL);
                ID2D1SolidColorBrush_Release(brush);
            }
        }
        else if (SUCCEEDED(hr) && bitmap)
            ID2D1DeviceContext_DrawBitmap(context, (ID2D1Bitmap *)bitmap, &leaf->rect, leaf->opacity,
                    whole_pixels || leaf->interpolation == DCOMPOSITION_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
                    ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_LINEAR, NULL, NULL);
        else if (FAILED(hr))
            ERR("Surface %p cannot be drawn, hr %#lx.\n", leaf->surface, hr);
    }
    else if (SUCCEEDED(ID2D1DeviceContext_CreateSolidColorBrush(context, &leaf->color, NULL, &brush)))
    {
        ID2D1SolidColorBrush_SetOpacity(brush, leaf->opacity);
        ID2D1DeviceContext_FillRectangle(context, &leaf->rect, (ID2D1Brush *)brush);
        ID2D1SolidColorBrush_Release(brush);
    }
    ID2D1DeviceContext_SetTransform(context, &identity);
    ID2D1DeviceContext_PopAxisAlignedClip(context);
}

static BOOL same_place(const struct leaf *a, const struct leaf *b)
{
    return a->window == b->window && a->surface == b->surface && !memcmp(&a->color, &b->color, sizeof(a->color))
            && !memcmp(&a->rect, &b->rect, sizeof(a->rect)) && !memcmp(&a->matrix, &b->matrix, sizeof(a->matrix))
            && !memcmp(&a->clip, &b->clip, sizeof(a->clip)) && a->opacity == b->opacity
            && a->interpolation == b->interpolation && !a->tinted == !b->tinted
            && !a->rounded == !b->rounded && (!a->rounded || !memcmp(&a->round, &b->round, sizeof(a->round)));
}

/* Windows that lie side by side in the same window may have trees, all of them: the content and, over it, the buttons of a
 * title bar.  Each shows what belongs to all, in the order the windows lie in: what is under the clear parts of the upper
 * ones is seen there, as on Windows, and it does not matter whose picture comes last.  dc_cs held. */
#define MAX_BESIDE 8
static UINT targets_beside(struct target *t, struct target **list)
{
    HWND parent = GetAncestor(t->window, GA_PARENT), w;
    UINT count = 0, others = 0;
    struct target *o;
    int layer;

    if (parent && parent != GetDesktopWindow())
        LIST_FOR_EACH_ENTRY(o, &targets, struct target, entry)
            if (o != t && o->window && o->root && GetAncestor(o->window, GA_PARENT) == parent)
                ++others;
    for (w = others ? GetWindow(t->window, GW_HWNDLAST) : NULL; w; w = GetWindow(w, GW_HWNDPREV))
        for (layer = 0; layer < 2; ++layer)
            LIST_FOR_EACH_ENTRY(o, &targets, struct target, entry)
                if (o->window == w && !o->topmost == !layer && (o == t || (o->root && IsWindowVisible(w)))
                        && count < MAX_BESIDE)
                    list[count++] = o;
    for (others = 0; others < count && list[others] != t; ++others) ;
    if (others == count)
    {
        list[0] = t;
        count = 1;
    }
    return count;
}

/* There is no picture of another program's window to draw with: the window itself is what is seen.  On Windows a web view's
 * is hidden from the screen by its own program, because its picture is a part of ours.  Here the window manager lays it over
 * our window, at its place in the tree: it moves with it, comes and goes with it, never meets the mouse (that goes to our
 * window, whose program passes it on as on Windows) and leaves room for the windows above the one it is seen in that have
 * something to show (the buttons of a title bar).  Another program is asked by messages: that is done by a thread of the
 * pool that holds nothing somebody could be waiting for. */
#define WM_MYOS_RIDE 0x80001043         /* wine/win32u_myos/myos_driver.c */
#define MAX_ROOM 4
struct place
{
    struct list entry;
    HWND window, over;          /* this one is seen in that one */
    POINT at;                   /* there, in its client area */
    POINT in_root;              /* the same place in the top-level window, in pixels of the screen */
    RECT room[MAX_BESIDE];      /* parts of that client area which others need */
    BOOL wanted, seen;
    LONG version, done;
};
static struct list places = LIST_INIT(places);      /* dc_cs */
static BOOL places_busy;

static POINT place_in_root(HWND over, POINT at)
{
    DPI_AWARENESS_CONTEXT before = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RECT root = {0};

    GetWindowRect(GetAncestor(over, GA_ROOT), &root);
    MapWindowPoints(over, NULL, &at, 1);
    at.x -= root.left;
    at.y -= root.top;
    SetThreadDpiAwarenessContext(before);
    return at;
}

static void place_apply(struct place *p)            /* p: a copy */
{
    DWORD flags = LWA_ALPHA;
    UINT i, count = 0;
    COLORREF key = 0;
    BYTE alpha = 0;

    if (!IsWindow(p->window))
        return;
    TRACE("window %p over %p, wanted %d: at %ld,%ld in its top-level window.\n", p->window, p->over, p->wanted, p->in_root.x, p->in_root.y);
    PostMessageW(p->window, WM_MYOS_RIDE, 0, p->wanted ? (LONG)(LONG_PTR)GetAncestor(p->over, GA_ROOT) : 0);
    PostMessageW(p->window, WM_MYOS_RIDE, 1, MAKELPARAM(p->in_root.x, p->in_root.y));
    for (i = 0; i < MAX_BESIDE && count < MAX_ROOM; ++i)
    {
        const RECT *r = &p->room[i];

        if (IsRectEmpty(r))
            continue;
        PostMessageW(p->window, WM_MYOS_RIDE, 2 + 2 * count, MAKELPARAM(r->left - p->at.x, r->top - p->at.y));
        PostMessageW(p->window, WM_MYOS_RIDE, 3 + 2 * count, MAKELPARAM(r->right - r->left, r->bottom - r->top));
        ++count;
    }
    PostMessageW(p->window, WM_MYOS_RIDE, 0x100, count);

    /* Its program makes the window invisible (a layered one, nothing of it shines through), again and again: where a window
     * is seen in a tree its own opacity does not count.  win32u's get_layered_attributes looks for the property; the
     * window's program looks when it hears of the attributes. */
    if (p->wanted)
        SetPropW(p->window, L"MyOSSeenIn", p->over);
    else
        RemovePropW(p->window, L"MyOSSeenIn");
    if (GetWindowLongW(p->window, GWL_EXSTYLE) & WS_EX_LAYERED)
    {
        GetLayeredWindowAttributes(p->window, &key, &alpha, &flags);
        SetLayeredWindowAttributes(p->window, key, alpha, flags);
    }
}

static DWORD CALLBACK places_work(void *unused)
{
    struct place *p, copy;
    BOOL more = TRUE;

    while (more)
    {
        more = FALSE;
        EnterCriticalSection(&dc_cs);
        LIST_FOR_EACH_ENTRY(p, &places, struct place, entry)
        {
            if (p->done == p->version)
                continue;
            p->done = p->version;
            copy = *p;
            more = TRUE;
            if (!p->wanted && !IsWindow(p->window))
            {
                list_remove(&p->entry);
                free(p);
            }
            break;
        }
        if (!more)
            places_busy = FALSE;
        LeaveCriticalSection(&dc_cs);
        if (more)
            place_apply(&copy);
    }
    return 0;
}

/* first .. last - 1: what is the target's own in the picture; room: what others show above that.  dc_cs held */
static void place_windows(struct target *t, const struct picture *picture, UINT first, UINT last, const RECT *room)
{
    struct place *p;
    BOOL news = FALSE;
    UINT i;

    LIST_FOR_EACH_ENTRY(p, &places, struct place, entry)
        p->seen = p->over != t->window;
    for (i = first; i < last; ++i)
    {
        const struct leaf *leaf = &picture->leaves[i];
        struct place *found = NULL;
        POINT at, in_root;

        if (!leaf->window)
            continue;
        at.x = floorf(leaf->matrix._31 + 0.5f);
        at.y = floorf(leaf->matrix._32 + 0.5f);
        LIST_FOR_EACH_ENTRY(p, &places, struct place, entry)
            if (p->window == leaf->window)
                found = p;
        if (!found)
        {
            if (!(found = calloc(1, sizeof(*found))))
                continue;
            found->window = leaf->window;
            list_add_tail(&places, &found->entry);
        }
        found->seen = TRUE;
        in_root = place_in_root(t->window, at);
        if (found->wanted && found->over == t->window && !memcmp(&found->at, &at, sizeof(at))
                && !memcmp(&found->in_root, &in_root, sizeof(in_root)) && !memcmp(found->room, room, sizeof(found->room)))
            continue;
        TRACE("window %p is seen in %p at %ld,%ld: now %#lx, ex %#lx, visible %d, parent %p.\n", leaf->window, t->window, at.x, at.y,
                GetWindowLongW(leaf->window, GWL_STYLE), GetWindowLongW(leaf->window, GWL_EXSTYLE), IsWindowVisible(leaf->window),
                GetAncestor(leaf->window, GA_PARENT));
        found->over = t->window;
        found->at = at;
        found->in_root = in_root;
        memcpy(found->room, room, sizeof(found->room));
        found->wanted = TRUE;
        ++found->version;
        news = TRUE;
    }
    LIST_FOR_EACH_ENTRY(p, &places, struct place, entry)
    {
        if (p->seen || !p->wanted)
            continue;
        p->wanted = FALSE;
        ++p->version;
        news = TRUE;
    }
    if (news && !places_busy && QueueUserWorkItem(places_work, NULL, WT_EXECUTELONGFUNCTION))
        places_busy = TRUE;
}

/* The tree of this program that another one shows: tell it what there is.  dc_cs held. */
static void target_publish(struct target *t)
{
    D2D1_RECT_F whole = {-1e6f, -1e6f, 1e6f, 1e6f};
    struct shared_page *page = t->shared->page;
    struct shared_content content = {0};
    D2D1_MATRIX_3X2_F start = identity;
    struct picture picture = {0};
    UINT i, other = 0;

    if (t->shared->root)
        walk(&picture, t->shared->root, NULL, &start, whole, 1.0f, DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR, 0);
    for (i = 0; i < picture.count; ++i)
    {
        const struct leaf *leaf = &picture.leaves[i];

        if (!leaf->window)
        {
            ++other;
            continue;
        }
        content.window = (ULONG_PTR)leaf->window;
        content.matrix = leaf->matrix;
        content.clip = leaf->clip;
        content.opacity = leaf->opacity;
    }
    free(picture.leaves);
    if (other && page->visual_side && page->visual_side != GetCurrentProcessId())
        ERR("%u thing(s) that are no windows are not shown in process %04lx.\n", other, page->visual_side);
    TRACE("%u things in the shared target %p, %u of them no windows; window %p.\n", picture.count, t, other, (void *)(ULONG_PTR)content.window);
    if (!memcmp(&content, &page->content, sizeof(content)))
        return;
    page->content = content;
    InterlockedIncrement(&page->version);
    if (t->shared->event)
        SetEvent(t->shared->event);
}

/* dc_cs held */
static HRESULT target_show(struct target *t)
{
    D2D1_MATRIX_3X2_F start = identity;
    struct picture picture = {0};
    struct renderer *renderer = NULL;
    DXGI_PRESENT_PARAMETERS parameters = {0};
    struct target *beside[MAX_BESIDE];
    RECT client, r, room[MAX_BESIDE] = {{0}};
    UINT i, count, before, first = 0, last = 0;
    D2D1_RECT_F whole, changed, part;
    BOOL all, shared = FALSE;
    D2D1_COLOR_F color;
    HWND input = NULL;
    HRESULT hr = S_OK;

    if (!t->window && t->shared)
        target_publish(t);
    if (!t->window)
        return S_OK;
    if (!GetClientRect(t->window, &client) || IsRectEmpty(&client))
    {
        /* What its tree shows has not been looked at: with the next commit of anybody it is tried again.  (A menu of WinUI gets its size
         * after its tree, and what lies in it is committed by another device.) */
        t->shows_shared = TRUE;
        return S_OK;
    }
    whole.left = whole.top = 0.0f;
    whole.right = client.right;
    whole.bottom = client.bottom;
    count = targets_beside(t, beside);
    for (i = 0; i < count; ++i)
    {
        struct target *o = beside[i];
        POINT at = {0, 0};

        before = picture.count;
        if (o == t)
        {
            picture.input = NULL;
            picture.shared = FALSE;
            if (t->root)
                walk(&picture, t->root, NULL, &start, whole, 1.0f, DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR, 0);
            input = picture.input;
            shared = picture.shared;
            first = before;
            last = picture.count;
            continue;
        }
        if (!o->shows_others)
            o->shows_others = o->new_neighbour = TRUE;
        MapWindowPoints(o->window, t->window, &at, 1);
        GetClientRect(o->window, &r);
        OffsetRect(&r, at.x, at.y);
        part.left = r.left;
        part.top = r.top;
        part.right = r.right;
        part.bottom = r.bottom;
        part = intersect(&part, &whole);
        start = make_matrix(1.0f, 0.0f, 0.0f, 1.0f, at.x, at.y);
        walk(&picture, o->root, NULL, &start, part, 1.0f, DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR, 0);
        start = identity;
        if (last && picture.count != before)
            room[i] = r;
    }
    t->shows_others = count > 1;
    t->shows_shared = shared;
    picture.input = input;
    if (TRACE_ON(dcomp) && picture.count != t->shown_count)
    {
        TRACE("window %p, %ldx%ld: %u things.\n", t->window, client.right, client.bottom, picture.count);
        for (i = 0; i < picture.count; ++i)
        {
            const struct leaf *l = &picture.leaves[i];

            TRACE("  %u: surface %p window %p colour %.2f %.2f %.2f %.2f rect %.0f,%.0f-%.0f,%.0f at %.1f,%.1f scale %.2f,%.2f clip %.0f,%.0f-%.0f,%.0f opacity %.2f.\n",
                    i, l->surface, l->window, l->color.r, l->color.g, l->color.b, l->color.a, l->rect.left, l->rect.top, l->rect.right,
                    l->rect.bottom, l->matrix._31, l->matrix._32, l->matrix._11, l->matrix._22, l->clip.left, l->clip.top, l->clip.right,
                    l->clip.bottom, l->opacity);
        }
    }
    place_windows(t, &picture, first, last, room);
    if (picture.input != t->input)
    {
        if ((t->input = picture.input))
            SetPropW(t->window, L"MyOSInputSink", t->input);
        else
            RemovePropW(t->window, L"MyOSInputSink");
    }

    /* what has changed since the last picture? */
    all = !t->has_picture || picture.count != t->shown_count || t->width != client.right || t->height != client.bottom;
    if (t->clear)
        memset(&color, 0, sizeof(color));
    else
        color = window_color(t->window);
    if (memcmp(&color, &t->behind, sizeof(color)))
    {
        t->behind = color;
        all = TRUE;
    }
    changed.left = changed.top = 1e9f;
    changed.right = changed.bottom = -1e9f;
    for (i = 0; !all && i < picture.count; ++i)
    {
        const struct leaf *leaf = &picture.leaves[i];

        if (!same_place(leaf, &t->shown[i]))
            all = TRUE;
        else if (leaf->version != t->shown[i].version)
        {
            struct surface *surface = leaf->surface;
            D2D1_RECT_F d = {surface->dirty.left, surface->dirty.top, surface->dirty.right, surface->dirty.bottom};

            if ((int)(t->shown[i].version - surface->dirty_since) < 0)
                d = leaf->rect;         /* another picture has used up what is known about the changes */
            d = transform_rect(&d, &leaf->matrix);
            d = intersect(&d, &leaf->clip);
            if (is_empty(&d))
                continue;
            changed.left = min(changed.left, d.left);
            changed.top = min(changed.top, d.top);
            changed.right = max(changed.right, d.right);
            changed.bottom = max(changed.bottom, d.bottom);
        }
    }
    if (all)
        changed = whole;
    else if (is_empty(&changed))
    {
        free(t->shown);
        t->shown = picture.leaves;
        t->shown_count = picture.count;
        return S_OK;
    }

    /* (the device of a swap chain is the program's own: only when there is no other) */
    for (i = 0; i < picture.count && !renderer; ++i)
        if (picture.leaves[i].surface && !picture.leaves[i].surface->sink)
            InterlockedIncrement(&(renderer = picture.leaves[i].surface->renderer)->ref);
    if (!renderer && t->renderer)
        InterlockedIncrement(&(renderer = t->renderer)->ref);
    for (i = 0; i < picture.count && !renderer; ++i)
        if (picture.leaves[i].surface)
            InterlockedIncrement(&(renderer = picture.leaves[i].surface->renderer)->ref);
    if (!renderer && FAILED(hr = renderer_of_our_own(&renderer)))
        ERR("No device of our own, hr %#lx.\n", hr);
    if (SUCCEEDED(hr))
        hr = target_make_output(t, renderer, client.right, client.bottom);
    if (FAILED(hr))
    {
        ERR("No picture for window %p, %ldx%ld, hr %#lx.\n", t->window, client.right, client.bottom, hr);
        renderer_release(renderer);
        free(picture.leaves);
        return hr;
    }

    r.left = floorf(max(0.0f, changed.left));
    r.top = floorf(max(0.0f, changed.top));
    r.right = min(client.right, (LONG)ceilf(changed.right));
    r.bottom = min(client.bottom, (LONG)ceilf(changed.bottom));
    changed.left = r.left;
    changed.top = r.top;
    changed.right = r.right;
    changed.bottom = r.bottom;
    TRACE("window %p, %ldx%ld: %u things to draw, %s.\n", t->window, client.right, client.bottom, picture.count,
            wine_dbgstr_rect(&r));

    if (renderer->protection)
        ID3D11Multithread_Enter(renderer->protection);
    ID2D1DeviceContext_SetTarget(renderer->context, (ID2D1Image *)t->back);
    ID2D1DeviceContext_BeginDraw(renderer->context);
    ID2D1DeviceContext_SetTransform(renderer->context, &identity);
    ID2D1DeviceContext_PushAxisAlignedClip(renderer->context, &changed, D2D1_ANTIALIAS_MODE_ALIASED);
    ID2D1DeviceContext_Clear(renderer->context, &color);
    for (i = 0; i < picture.count; ++i)
        draw_leaf(renderer, &picture.leaves[i]);
    ID2D1DeviceContext_PopAxisAlignedClip(renderer->context);
    hr = ID2D1DeviceContext_EndDraw(renderer->context, NULL, NULL);
    ID2D1DeviceContext_SetTarget(renderer->context, NULL);
    if (renderer->protection)
        ID3D11Multithread_Leave(renderer->protection);
    if (FAILED(hr))
        ERR("Window %p: drawing failed, hr %#lx.\n", t->window, hr);

    parameters.DirtyRectsCount = all ? 0 : 1;
    parameters.pDirtyRects = all ? NULL : &r;
    if (FAILED(hr = t->clear ? target_show_clear(t, renderer) : IDXGISwapChain1_Present1(t->swapchain, 0, 0, &parameters)))
        ERR("Window %p: the picture is not shown, hr %#lx.\n", t->window, hr);
    t->has_picture = SUCCEEDED(hr);
    renderer_release(renderer);

    free(t->shown);
    t->shown = picture.leaves;
    t->shown_count = picture.count;
    return S_OK;
}

/* ---- targets ---- */

/* dc_cs held */
static void target_set_root(struct target *t, struct visual *root)
{
    struct visual **place = t->shared ? &t->shared->root : &t->root;

    if (root)
    {
        object_use(&root->object);
        root->target = t;
    }
    if (*place)
    {
        (*place)->target = NULL;
        object_unuse(&(*place)->object);
    }
    *place = root;
}

static HRESULT WINAPI target_SetRoot(void *iface, void *visual)
{
    struct visual *v = (struct visual *)known_object(visual, KIND_VISUAL);
    struct target *t = object_of(iface);
    HRESULT hr = S_OK;

    TRACE("target %p, visual %p.\n", t, visual);
    if (t->shared)
        TRACE("shared target %p gets visual %p.\n", t, v);

    if (visual && !v)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    if (v && (v->parent || (v->target && v->target != t)))
        hr = E_INVALIDARG;
    else if (!v || v->target != t)
        target_set_root(t, v);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static const struct
{
    void *f[4];
} target_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, target_SetRoot,
}};

static HRESULT target_create(struct device *device, HWND window, BOOL topmost, struct shared *shared, void **out)
{
    struct target *t;

    if (!(t = calloc(1, sizeof(*t))))
        return E_OUTOFMEMORY;
    object_init(&t->object, KIND_TARGET, &target_vtbl);
    t->device = device;
    t->window = window;
    t->topmost = topmost;
    if ((t->shared = shared))
    {
        InterlockedIncrement(&shared->ref);
        shared->target = t;
    }
    if (device)
        object_use(&device->object);
    if (window)
        target_look_at_window(t);
    list_add_tail(&targets, &t->entry);
    *out = &t->object.face;
    return S_OK;
}

/* ---- the device ---- */

#define TICKS_PER_SECOND 60

static void CALLBACK device_tick(TP_CALLBACK_INSTANCE *instance, void *context, TP_TIMER *timer)
{
    struct device *d = context;

    EnterCriticalSection(&dc_cs);
    d->waiting = FALSE;
    d->confirmed = d->committed;
    if (d->event)
        SetEvent(d->event);
    SetEvent(d->shown_event);
    LeaveCriticalSection(&dc_cs);
}

/* A commit is on the screen with the next tick. */
static void device_expect_tick(struct device *d)
{
    LARGE_INTEGER now, frequency;
    ULONGLONG left;
    FILETIME due;

    if (d->waiting)
        return;
    d->waiting = TRUE;
    ResetEvent(d->shown_event);
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    left = frequency.QuadPart / TICKS_PER_SECOND - now.QuadPart % (frequency.QuadPart / TICKS_PER_SECOND);
    left = -(LONGLONG)(left * 10000000 / frequency.QuadPart + 1);
    due.dwLowDateTime = (DWORD)left;
    due.dwHighDateTime = left >> 32;
    SetThreadpoolTimer(d->timer, &due, 0, 0);
}

/* The targets have been shown: those beside a new one again, and what is known about changes is used up.  dc_cs held */
static void pictures_shown(void)
{
    struct target *t;
    UINT i;

    LIST_FOR_EACH_ENTRY(t, &targets, struct target, entry)
    {
        if (t->new_neighbour)
        {
            t->new_neighbour = FALSE;
            target_show(t);
        }

        for (i = 0; i < t->shown_count; ++i)
        {
            struct surface *s = t->shown[i].surface;

            if (!s || t->shown[i].version != s->version)
                continue;
            SetRectEmpty(&s->dirty);
            s->dirty_since = s->version;
        }
    }
}

static HRESULT WINAPI device_Commit(void *iface)
{
    struct device *d = object_of(iface);
    struct target *t;

    TRACE("device %p, batch %u.\n", d, d->current);

    EnterCriticalSection(&dc_cs);
    while (!list_empty(&d->drawn))
    {
        struct surface *s = LIST_ENTRY(list_head(&d->drawn), struct surface, drawn_entry);

        list_remove(&s->drawn_entry);
        UnionRect(&s->dirty, &s->dirty, &s->pending);
        SetRectEmpty(&s->pending);
        ++s->version;
    }
    LIST_FOR_EACH_ENTRY(t, &targets, struct target, entry)
        if (t->device == d || t->shows_shared || t->shows_others || (!t->device && t->shared))
            target_show(t);
    pictures_shown();
    d->committed = d->current++;
    device_expect_tick(d);
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

/* another program has changed the tree it shares with this one */
static void CALLBACK shared_changed(void *context, BOOLEAN timeout)
{
    struct target *t;

    TRACE("a shared tree has changed.\n");
    EnterCriticalSection(&dc_cs);
    LIST_FOR_EACH_ENTRY(t, &targets, struct target, entry)
        if (t->window && (t->shows_shared || t->shows_others))
            target_show(t);
    LeaveCriticalSection(&dc_cs);
}

static HRESULT WINAPI device_WaitForCommitCompletion(void *iface)
{
    struct device *d = object_of(iface);

    TRACE("device %p.\n", d);
    WaitForSingleObject(d->shown_event, 1000);
    return S_OK;
}

static HRESULT WINAPI device_GetFrameStatistics(void *iface, DCOMPOSITION_FRAME_STATISTICS *statistics)
{
    LARGE_INTEGER now, frequency;
    LONGLONG period;

    TRACE("device %p, statistics %p.\n", object_of(iface), statistics);
    if (!statistics)
        return E_INVALIDARG;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    period = frequency.QuadPart / TICKS_PER_SECOND;
    statistics->lastFrameTime.QuadPart = now.QuadPart - now.QuadPart % period;
    statistics->currentCompositionRate.Numerator = TICKS_PER_SECOND;
    statistics->currentCompositionRate.Denominator = 1;
    statistics->currentTime = now;
    statistics->timeFrequency = frequency;
    statistics->nextEstimatedFrameTime.QuadPart = statistics->lastFrameTime.QuadPart + period;
    return S_OK;
}

static HRESULT WINAPI device_CreateVisual(void *iface, void **visual)
{
    TRACE("device %p, visual %p.\n", object_of(iface), visual);
    return visual_create(visual);
}

static HRESULT WINAPI device_CreateSurfaceFactory(void *iface, IUnknown *rendering_device, void **out)
{
    struct device *d = object_of(iface);
    struct renderer *renderer;
    struct factory *f;
    ID2D1Device *d2d;
    HRESULT hr;

    TRACE("device %p, rendering device %p, out %p.\n", d, rendering_device, out);

    if (!out || !rendering_device)
        return E_INVALIDARG;
    *out = NULL;
    EnterCriticalSection(&dc_cs);
    if (SUCCEEDED(hr = renderer_for_unknown(rendering_device, &renderer, &d2d)))
    {
        if (d2d)
            ID2D1Device_Release(d2d);
        renderer_release(renderer);
    }
    LeaveCriticalSection(&dc_cs);
    if (FAILED(hr))
        return hr;
    if (!(f = calloc(1, sizeof(*f))))
        return E_OUTOFMEMORY;
    object_init(&f->object, KIND_FACTORY, &factory_vtbl);
    IUnknown_AddRef(f->rendering_device = rendering_device);
    object_use(&d->object);
    f->device = d;
    *out = &f->object.face;
    return S_OK;
}

static HRESULT WINAPI device_CreateSurface(void *iface, UINT width, UINT height, DXGI_FORMAT format,
        DXGI_ALPHA_MODE alpha, void **surface)
{
    struct device *d = object_of(iface);

    TRACE("device %p, %ux%u, format %u, alpha %u, surface %p.\n", d, width, height, format, alpha, surface);
    return surface_create(d, d->rendering_device, width, height, format, alpha, FALSE, surface);
}

static HRESULT WINAPI device_CreateVirtualSurface(void *iface, UINT width, UINT height, DXGI_FORMAT format,
        DXGI_ALPHA_MODE alpha, void **surface)
{
    struct device *d = object_of(iface);

    TRACE("device %p, %ux%u, format %u, alpha %u, surface %p.\n", d, width, height, format, alpha, surface);
    return surface_create(d, d->rendering_device, width, height, format, alpha, TRUE, surface);
}

#define CREATE(name, type) \
    static HRESULT WINAPI device_Create##name(void *iface, void **out) { return parameters_create(type, NULL, 0, out); }
CREATE(TranslateTransform, PARAMETERS_TRANSLATE)
CREATE(ScaleTransform, PARAMETERS_SCALE)
CREATE(RotateTransform, PARAMETERS_ROTATE)
CREATE(SkewTransform, PARAMETERS_SKEW)
CREATE(MatrixTransform, PARAMETERS_MATRIX)
CREATE(TranslateTransform3D, PARAMETERS_TRANSLATE_3D)
CREATE(ScaleTransform3D, PARAMETERS_SCALE_3D)
CREATE(RotateTransform3D, PARAMETERS_ROTATE_3D)
CREATE(MatrixTransform3D, PARAMETERS_MATRIX_3D)
CREATE(EffectGroup, PARAMETERS_EFFECTS)
CREATE(RectangleClip, PARAMETERS_CLIP)
#undef CREATE

static HRESULT WINAPI device_CreateTransformGroup(void *iface, void **members, UINT count, void **out)
{
    return parameters_create(PARAMETERS_GROUP, members, count, out);
}

static HRESULT WINAPI device_CreateTransform3DGroup(void *iface, void **members, UINT count, void **out)
{
    return parameters_create(PARAMETERS_GROUP_3D, members, count, out);
}

static HRESULT WINAPI device_CreateAnimation(void *iface, void **out)
{
    struct animation *a;

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!(a = calloc(1, sizeof(*a))))
        return E_OUTOFMEMORY;
    object_init(&a->object, KIND_ANIMATION, &animation_vtbl);
    *out = &a->object.face;
    return S_OK;
}

static HRESULT WINAPI device_CreateTargetForHwnd(void *iface, HWND window, BOOL topmost, void **out)
{
    struct device *d = object_of(iface);
    HRESULT hr = S_OK;
    struct target *t;

    TRACE("device %p, window %p, topmost %d, out %p.\n", d, window, topmost, out);

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!IsWindow(window))
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    LIST_FOR_EACH_ENTRY(t, &targets, struct target, entry)
        if (t->window == window && !t->topmost == !topmost)
            hr = DCOMPOSITION_ERROR_WINDOW_ALREADY_COMPOSED;
    if (SUCCEEDED(hr))
        hr = target_create(d, window, topmost, NULL, out);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI device_CreateSurfaceFromHandle(void *iface, HANDLE handle, IUnknown **surface)
{
    HRESULT hr;

    TRACE("device %p, handle %p, surface %p.\n", object_of(iface), handle, surface);

    if (!surface)
        return E_INVALIDARG;
    *surface = NULL;
    EnterCriticalSection(&dc_cs);
    hr = open_chain(handle, surface);
    LeaveCriticalSection(&dc_cs);
    if (hr != S_FALSE)
        return hr;
    ERR("device %p, handle %p: surfaces of other programs do not exist here.\n", object_of(iface), handle);
    return E_NOTIMPL;
}

static const struct
{
    void *f[3];
} window_content_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release,
}};

static HRESULT WINAPI device_CreateSurfaceFromHwnd(void *iface, HWND window, IUnknown **surface)
{
    struct window_content *w;

    TRACE("device %p, window %p, surface %p.\n", object_of(iface), window, surface);
    TRACE("content of window %p.\n", window);

    if (!surface)
        return E_INVALIDARG;
    *surface = NULL;
    if (!IsWindow(window))
        return E_INVALIDARG;
    if (!(w = calloc(1, sizeof(*w))))
        return E_OUTOFMEMORY;
    object_init(&w->object, KIND_WINDOW, &window_content_vtbl);
    w->window = window;
    *surface = (IUnknown *)&w->object.face;
    return S_OK;
}

static HRESULT WINAPI device_CheckDeviceState(void *iface, BOOL *valid)
{
    if (!valid)
        return E_INVALIDARG;
    *valid = TRUE;
    return S_OK;
}

static HRESULT WINAPI device_create_effect(void *iface, void **out)
{
    ERR("device %p: effects do not exist here.\n", object_of(iface));
    if (out)
        *out = NULL;
    return E_NOTIMPL;
}

#define DEVICE2 \
    object_QueryInterface, object_AddRef, object_Release, device_Commit, device_WaitForCommitCompletion, \
    device_GetFrameStatistics, device_CreateVisual, device_CreateSurfaceFactory, device_CreateSurface, \
    device_CreateVirtualSurface, device_CreateTranslateTransform, device_CreateScaleTransform, \
    device_CreateRotateTransform, device_CreateSkewTransform, device_CreateMatrixTransform, \
    device_CreateTransformGroup, device_CreateTranslateTransform3D, device_CreateScaleTransform3D, \
    device_CreateRotateTransform3D, device_CreateMatrixTransform3D, device_CreateTransform3DGroup, \
    device_CreateEffectGroup, device_CreateRectangleClip, device_CreateAnimation

/* IDCompositionDesktopDevice */
static const struct
{
    void *f[27];
} device_vtbl =
{{
    DEVICE2, device_CreateTargetForHwnd, device_CreateSurfaceFromHandle, device_CreateSurfaceFromHwnd,
}};

/* IDCompositionDevice3 */
static const struct
{
    void *f[37];
} device3_vtbl =
{{
    DEVICE2,
    device_create_effect, device_create_effect, device_create_effect, device_create_effect, device_create_effect,
    device_create_effect, device_create_effect, device_create_effect, device_create_effect, device_create_effect,
    device_create_effect, device_create_effect, device_create_effect,
}};

/* IDCompositionDevice */
static const struct
{
    void *f[27];
} device1_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, device_Commit, device_WaitForCommitCompletion,
    device_GetFrameStatistics, device_CreateTargetForHwnd, device_CreateVisual, device_CreateSurface,
    device_CreateVirtualSurface, device_CreateSurfaceFromHandle, device_CreateSurfaceFromHwnd,
    device_CreateTranslateTransform, device_CreateScaleTransform, device_CreateRotateTransform,
    device_CreateSkewTransform, device_CreateMatrixTransform, device_CreateTransformGroup,
    device_CreateTranslateTransform3D, device_CreateScaleTransform3D, device_CreateRotateTransform3D,
    device_CreateMatrixTransform3D, device_CreateTransform3DGroup, device_CreateEffectGroup,
    device_CreateRectangleClip, device_CreateAnimation, device_CheckDeviceState,
}};

static BOOL is_visual_iid(REFIID iid)
{
    return IsEqualGUID(iid, &IID_IDCompositionVisual) || IsEqualGUID(iid, &IID_IDCompositionVisual2)
            || IsEqualGUID(iid, &IID_dc_visual_debug) || IsEqualGUID(iid, &IID_dc_visual3);
}

static void CALLBACK shared_changed(void *context, BOOLEAN timeout);

/* dc_cs held; page: the view of the section, taken over in any case */
static struct shared *shared_add(HANDLE handle, struct shared_page *page)
{
    struct shared *s = calloc(1, sizeof(*s));

    if (s && DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &s->handle, 0, FALSE, DUPLICATE_SAME_ACCESS))
    {
        s->page = page;
        s->event = CreateEventW(NULL, FALSE, FALSE, page->event);
        s->ref = 1;             /* the list keeps it: nobody tells when the last handle is closed */
        list_add_tail(&shared_visuals, &s->entry);
        return s;
    }
    UnmapViewOfFile(page);
    free(s);
    return NULL;
}

/* dc_cs held; also trees of other programs */
static struct shared *find_shared(HANDLE handle)
{
    struct shared_page *page;
    struct shared *s;

    LIST_FOR_EACH_ENTRY(s, &shared_visuals, struct shared, entry)
        if (same_object(s->handle, handle))
            return s;
    if (!(page = MapViewOfFile(handle, FILE_MAP_WRITE, 0, 0, sizeof(*page))))
        return NULL;
    if (page->magic != SHARED_PAGE_MAGIC)
    {
        UnmapViewOfFile(page);
        return NULL;
    }
    return shared_add(handle, page);
}

/* A name for a tree: one side puts the tree behind the handle, the other one shows it. */
static HRESULT shared_create(struct shared **out)
{
    /* a section whose kind is "Composition" when somebody asks (0x00100000: MyOS' ntdll, NtCreateSection): programs that get such a handle look at that */
    static LONG (WINAPI *create)(HANDLE *, ACCESS_MASK, void *, LARGE_INTEGER *, ULONG, ULONG, HANDLE);
    static LONG number;
    LARGE_INTEGER size = {.QuadPart = sizeof(struct shared_page)};
    struct shared_page *page;
    HANDLE section = NULL;
    HRESULT hr;

    if (!create)
        create = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateSection");
    if (create(&section, SECTION_ALL_ACCESS, NULL, &size, PAGE_READWRITE, SEC_COMMIT | 0x00100000, NULL) || !section)
        return E_OUTOFMEMORY;
    if (!(page = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(*page))))
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(section);
        return hr;
    }
    page->magic = SHARED_PAGE_MAGIC;
    wsprintfW(page->event, L"MyOSCompositionTree-%lx-%lx", GetCurrentProcessId(), InterlockedIncrement(&number));
    EnterCriticalSection(&dc_cs);
    *out = shared_add(section, page);
    LeaveCriticalSection(&dc_cs);
    CloseHandle(section);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static HRESULT shared_handle(struct shared *s, HANDLE *handle)
{
    if (DuplicateHandle(GetCurrentProcess(), s->handle, GetCurrentProcess(), handle, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return S_OK;
    return HRESULT_FROM_WIN32(GetLastError());
}

HRESULT WINAPI DCompositionCreateSharedVisualHandle(HANDLE *handle)
{
    struct shared *s;
    HRESULT hr;

    TRACE("%p.\n", handle);

    if (!handle)
        return E_INVALIDARG;
    *handle = NULL;
    if (FAILED(hr = shared_create(&s)))
        return hr;
    return shared_handle(s, handle);
}

/* The two sides of a tree, each of them there once.  dc_cs held. */
static HRESULT shared_side(struct device *d, struct shared *s, REFIID iid, void **out)
{
    LONG pid = GetCurrentProcessId();
    IUnknown *visual;
    HRESULT hr;

    if (IsEqualGUID(iid, &IID_IDCompositionTarget))
    {
        if (InterlockedCompareExchange(&s->page->target_side, pid, 0))
            return E_ACCESSDENIED;
        if (FAILED(hr = target_create(d, NULL, FALSE, s, out)))
            s->page->target_side = 0;
        return hr;
    }
    if (!is_visual_iid(iid))
        return E_INVALIDARG;
    if (InterlockedCompareExchange(&s->page->visual_side, pid, 0))
        return E_ACCESSDENIED;
    if (SUCCEEDED(hr = visual_create((void **)&visual)))
    {
        struct visual *v = object_of(visual);

        InterlockedIncrement(&s->ref);
        v->shared = s;
        if (!s->wait && s->event)
            RegisterWaitForSingleObject(&s->wait, s->event, shared_changed, NULL, INFINITE, WT_EXECUTEDEFAULT);
        hr = IUnknown_QueryInterface(visual, iid, out);
        IUnknown_Release(visual);
    }
    else
        s->page->visual_side = 0;
    return hr;
}

static HRESULT WINAPI device_CreateSharedResource(void *iface, REFIID iid, void **out)
{
    struct device *d = object_of(iface);
    struct shared *s;
    HRESULT hr;

    TRACE("device %p, iid %s, out %p.\n", d, debugstr_guid(iid), out);
    TRACE("a new shared tree, this side %s.\n", debugstr_guid(iid));

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!IsEqualGUID(iid, &IID_IDCompositionTarget) && !is_visual_iid(iid))
        return E_INVALIDARG;
    if (FAILED(hr = shared_create(&s)))
        return hr;
    EnterCriticalSection(&dc_cs);
    hr = shared_side(d, s, iid, out);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI device_OpenSharedResourceHandle(void *iface, IUnknown *resource, HANDLE *handle)
{
    struct target *t = (struct target *)known_object(resource, KIND_TARGET);
    struct visual *v = (struct visual *)known_object(resource, KIND_VISUAL);
    struct shared *s = t ? t->shared : v ? v->shared : NULL;

    TRACE("device %p, resource %p, handle %p.\n", object_of(iface), resource, handle);
    TRACE("a handle for %p of the shared tree %p.\n", resource, s);

    if (!handle)
        return E_INVALIDARG;
    *handle = NULL;
    return s ? shared_handle(s, handle) : E_INVALIDARG;
}

/* number 1038: the side of a tree behind a handle that puts a visual there, without a device */
HRESULT WINAPI DCompositionCreateTargetForHandle(HANDLE handle, IDCompositionTarget **target)
{
    struct shared *s;
    HRESULT hr;

    TRACE("handle %p, target %p.\n", handle, target);
    TRACE("a target for handle %p.\n", handle);

    if (!target)
        return E_INVALIDARG;
    *target = NULL;
    EnterCriticalSection(&dc_cs);
    if (!(s = find_shared(handle)))
    {
        ERR("Handle %p is no tree.\n", handle);
        hr = E_HANDLE;
    }
    else if (SUCCEEDED(hr = target_create(NULL, NULL, FALSE, s, (void **)target)))
        s->page->target_side = GetCurrentProcessId();
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI device_OpenSharedObject(void *iface, HANDLE handle, REFIID iid, void **out)
{
    struct device *d = object_of(iface);
    IDXGISwapChain1 *chain;
    struct shared *s;
    DWORD rights;
    HRESULT hr;

    TRACE("device %p, handle %p, iid %s, out %p.\n", d, handle, debugstr_guid(iid), out);
    TRACE("side %s of the shared tree behind %p.\n", debugstr_guid(iid), handle);

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if ((chain = chain_behind(handle, &rights)))
        IDXGISwapChain1_Release(chain);
    if (rights)
        return E_INVALIDARG;            /* (as on Windows: only CreateSurfaceFromHandle takes it) */
    EnterCriticalSection(&dc_cs);
    if (!(s = find_shared(handle)))
    {
        ERR("Handle %p is no tree.\n", handle);
        hr = E_HANDLE;
    }
    else
        hr = shared_side(d, s, iid, out);
    LeaveCriticalSection(&dc_cs);
    return hr;
}

static HRESULT WINAPI device_CreatePrimitive(void *iface, const D2D1_RECT_F *rect, const D2D1_MATRIX_3X2_F *matrix,
        float opacity, void *surface, const D2D1_RECT_F *source, UINT edges, const D2D1_COLOR_F *color, void **out)
{
    struct surface *s = (struct surface *)known_object(surface, KIND_SURFACE);
    struct primitive *p;

    TRACE("device %p, rect %p, matrix %p, opacity %.8e, surface %p, source %p, edges %#x, color %p, out %p.\n",
            object_of(iface), rect, matrix, opacity, surface, source, edges, color, out);

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!rect || (surface && !s))
        return E_INVALIDARG;
    if (source)
        ERR("A part of a surface is taken as all of it.\n");
    if (!(p = calloc(1, sizeof(*p))))
        return E_OUTOFMEMORY;
    object_init(&p->object, KIND_PRIMITIVE, &primitive_vtbl);
    p->rect = *rect;
    p->matrix = matrix ? *matrix : identity;
    p->opacity = opacity;
    if (color)
        p->color = *color;
    if ((p->surface = s))
        object_use(&s->object);
    *out = &p->object.face;
    return S_OK;
}

static HRESULT WINAPI device_CreatePrimitiveGroup(void *iface, void **out)
{
    struct shapes *s;

    TRACE("device %p, out %p.\n", object_of(iface), out);

    if (!out)
        return E_INVALIDARG;
    *out = NULL;
    if (!(s = calloc(1, sizeof(*s))))
        return E_OUTOFMEMORY;
    object_init(&s->object, KIND_SHAPES, &shapes_vtbl);
    *out = &s->object.face;
    return S_OK;
}

static HRESULT WINAPI device_SetCommitCompletionEvent(void *iface, HANDLE event)
{
    struct device *d = object_of(iface);
    HANDLE copy = NULL;

    TRACE("device %p, event %p.\n", d, event);

    if (event && !DuplicateHandle(GetCurrentProcess(), event, GetCurrentProcess(), &copy, 0, FALSE,
            DUPLICATE_SAME_ACCESS))
        return HRESULT_FROM_WIN32(GetLastError());
    EnterCriticalSection(&dc_cs);
    if (d->event)
        CloseHandle(d->event);
    d->event = copy;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI device_GetCurrentBatchId(void *iface, UINT *id)
{
    struct device *d = object_of(iface);

    if (!id)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    *id = d->current;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

static HRESULT WINAPI device_GetLastConfirmedBatchId(void *iface, UINT *id)
{
    struct device *d = object_of(iface);

    if (!id)
        return E_INVALIDARG;
    EnterCriticalSection(&dc_cs);
    *id = d->confirmed;
    LeaveCriticalSection(&dc_cs);
    return S_OK;
}

#define TEN(what, t) MISSING(what, t##0) MISSING(what, t##1) MISSING(what, t##2) MISSING(what, t##3) MISSING(what, t##4) \
    MISSING(what, t##5) MISSING(what, t##6) MISSING(what, t##7) MISSING(what, t##8) MISSING(what, t##9)
#define NAMES(what, t) what##_##t##0, what##_##t##1, what##_##t##2, what##_##t##3, what##_##t##4, what##_##t##5, \
    what##_##t##6, what##_##t##7, what##_##t##8, what##_##t##9

MISSING(device_open, 3) MISSING(device_open, 4) MISSING(device_open, 5) MISSING(device_open, 6) MISSING(device_open, 7)
MISSING(device_open, 8) MISSING(device_open, 9)
TEN(device_open, 1)
MISSING(device_open, 20) MISSING(device_open, 21) MISSING(device_open, 22) MISSING(device_open, 23)
MISSING(device_open, 24) MISSING(device_open, 25) MISSING(device_open, 26)
TEN(device_open, 3)

static const struct
{
    void *f[40];
} device_open_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, device_open_3, device_open_4, device_open_5, device_open_6,
    device_open_7, device_open_8, device_open_9, NAMES(device_open, 1), device_open_20, device_open_21, device_open_22,
    device_open_23, device_open_24, device_open_25, device_open_26, device_CreateSharedResource,
    device_OpenSharedResourceHandle,
    device_OpenSharedObject, NAMES(device_open, 3),
}};

MISSING(device_shapes, 3) MISSING(device_shapes, 4) MISSING(device_shapes, 5) MISSING(device_shapes, 6)
MISSING(device_shapes, 7) MISSING(device_shapes, 8) MISSING(device_shapes, 9) MISSING(device_shapes, 10)
MISSING(device_shapes, 13) MISSING(device_shapes, 14) MISSING(device_shapes, 15) MISSING(device_shapes, 16)
MISSING(device_shapes, 17) MISSING(device_shapes, 18) MISSING(device_shapes, 19)

static const struct
{
    void *f[20];
} device_shapes_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, device_shapes_3, device_shapes_4, device_shapes_5,
    device_shapes_6, device_shapes_7, device_shapes_8, device_shapes_9, device_shapes_10, device_CreatePrimitive,
    device_CreatePrimitiveGroup, device_shapes_13, device_shapes_14, device_shapes_15, device_shapes_16,
    device_shapes_17, device_shapes_18, device_shapes_19,
}};

/* Hints how large the surfaces of a program are going to be: nothing to do here. */
static HRESULT WINAPI device_HintSize(void *iface, UINT width, UINT height)
{
    TRACE("iface %p, %ux%u.\n", iface, width, height);
    return S_OK;
}

static HRESULT WINAPI device_HintTiles(void *iface, const RECT *rects, UINT count)
{
    UINT i;

    TRACE("iface %p, rects %p, count %u.\n", iface, rects, count);

    if (!rects || !count)
        return E_INVALIDARG;
    for (i = 0; i < count; ++i)
    {
        if (rects[i].left >= rects[i].right || rects[i].top >= rects[i].bottom)
            return E_INVALIDARG;
    }
    return S_OK;
}

static HRESULT WINAPI device_TelemetrySetApplicationId(void *iface, USHORT length, const WCHAR *name)
{
    TRACE("iface %p, name %s.\n", iface, debugstr_wn(name, length));
    return length && name ? S_OK : E_INVALIDARG;
}

MISSING(device_event, 7) MISSING(device_event, 8) MISSING(device_event, 9)

static const struct
{
    void *f[10];
} device_event_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, device_HintSize, device_HintTiles,
    device_SetCommitCompletionEvent, device_TelemetrySetApplicationId, device_event_7, device_event_8, device_event_9,
}};

MISSING(device_batch, 3) MISSING(device_batch, 4) MISSING(device_batch, 5) MISSING(device_batch, 6)
MISSING(device_batch, 7) MISSING(device_batch, 8) MISSING(device_batch, 9)
TEN(device_batch, 1) TEN(device_batch, 2) TEN(device_batch, 3)
MISSING(device_batch, 40) MISSING(device_batch, 41) MISSING(device_batch, 42) MISSING(device_batch, 43)
MISSING(device_batch, 44) MISSING(device_batch, 47) MISSING(device_batch, 48) MISSING(device_batch, 49)

static const struct
{
    void *f[50];
} device_batch_vtbl =
{{
    object_QueryInterface, object_AddRef, object_Release, device_batch_3, device_batch_4, device_batch_5,
    device_batch_6, device_batch_7, device_batch_8, device_batch_9, NAMES(device_batch, 1), NAMES(device_batch, 2),
    NAMES(device_batch, 3), device_batch_40, device_batch_41, device_batch_42, device_batch_43, device_batch_44,
    device_GetCurrentBatchId, device_GetLastConfirmedBatchId, device_batch_47, device_batch_48, device_batch_49,
}};

/* ---- every object ---- */

static struct face *device_face(struct device *d, REFIID iid)
{
    if (IsEqualGUID(iid, &IID_IDCompositionDevice2) || IsEqualGUID(iid, &IID_IDCompositionDesktopDevice))
        return &d->object.face;
    if (IsEqualGUID(iid, &IID_IDCompositionDevice))
        return &d->v1;
    if (d->version >= 3 && IsEqualGUID(iid, &IID_dc_device3))
        return &d->v3;
    if (IsEqualGUID(iid, &IID_dc_device_open))
        return &d->open;
    if (IsEqualGUID(iid, &IID_dc_device_shapes))
        return &d->shapes;
    if (IsEqualGUID(iid, &IID_dc_device_event))
        return &d->event_face;
    if (IsEqualGUID(iid, &IID_dc_device_batch))
        return &d->batch;
    return NULL;
}

static struct face *visual_face(struct visual *v, REFIID iid)
{
    if (is_visual_iid(iid))
        return &v->object.face;
    if (IsEqualGUID(iid, &IID_dc_visual_size))
        return &v->size_face;
    if (IsEqualGUID(iid, &IID_dc_visual_input))
        return &v->input_face;
    return NULL;
}

static struct face *surface_face(struct surface *s, REFIID iid)
{
    if (IsEqualGUID(iid, &IID_IDCompositionSurface)
            || (s->is_virtual && IsEqualGUID(iid, &IID_IDCompositionVirtualSurface)))
        return &s->object.face;
    if (IsEqualGUID(iid, &IID_dc_surface_size))
        return &s->size_face;
    return NULL;
}

static struct face *parameters_face(struct parameters *p, REFIID iid)
{
    static const GUID *const own[] =
    {
        &IID_IDCompositionTranslateTransform, &IID_IDCompositionScaleTransform, &IID_IDCompositionRotateTransform,
        &IID_IDCompositionSkewTransform, &IID_IDCompositionMatrixTransform, &IID_IDCompositionTransform,
        &IID_IDCompositionTranslateTransform3D, &IID_IDCompositionScaleTransform3D, &IID_IDCompositionRotateTransform3D,
        &IID_IDCompositionMatrixTransform3D, &IID_IDCompositionTransform3D, &IID_IDCompositionEffectGroup,
        &IID_IDCompositionRectangleClip,
    };

    if (IsEqualGUID(iid, own[p->type])
            || (p->type <= PARAMETERS_GROUP && IsEqualGUID(iid, &IID_IDCompositionTransform))
            || (p->type < PARAMETERS_EFFECTS && IsEqualGUID(iid, &IID_IDCompositionTransform3D))
            || (p->type <= PARAMETERS_EFFECTS && IsEqualGUID(iid, &IID_IDCompositionEffect))
            || (p->type == PARAMETERS_CLIP && IsEqualGUID(iid, &IID_IDCompositionClip)))
        return &p->object.face;
    return NULL;
}

static HRESULT WINAPI object_QueryInterface(void *iface, REFIID iid, void **out)
{
    struct object *object = object_of(iface);
    struct face *face = NULL;

    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_dc_own_object))
    {
        *out = object;          /* no reference */
        return S_OK;
    }
    if (IsEqualGUID(iid, &IID_IUnknown))
        face = &object->face;
    else switch (object->kind)
    {
        case KIND_DEVICE:
            face = device_face((struct device *)object, iid);
            break;
        case KIND_VISUAL:
            face = visual_face((struct visual *)object, iid);
            break;
        case KIND_SURFACE:
            face = surface_face((struct surface *)object, iid);
            break;
        case KIND_PARAMETERS:
            face = parameters_face((struct parameters *)object, iid);
            break;
        case KIND_FACTORY:
            if (IsEqualGUID(iid, &IID_IDCompositionSurfaceFactory))
                face = &object->face;
            break;
        case KIND_TARGET:
            if (IsEqualGUID(iid, &IID_IDCompositionTarget))
                face = &object->face;
            break;
        case KIND_ANIMATION:
            if (IsEqualGUID(iid, &IID_IDCompositionAnimation))
                face = &object->face;
            break;
        case KIND_PRIMITIVE:
        case KIND_SHAPES:
        case KIND_WINDOW:
            break;
    }
    *out = face;
    if (!face)
    {
        ERR("Object %p (kind %u) does not have %s.\n", object, object->kind, debugstr_guid(iid));
        return E_NOINTERFACE;
    }
    object_AddRef(face);
    return S_OK;
}

static ULONG WINAPI object_AddRef(void *iface)
{
    struct object *object = object_of(iface);
    ULONG ref = InterlockedIncrement(&object->ref);

    if (ref == 1)
        object_use(object);
    return ref;
}

static ULONG WINAPI object_Release(void *iface)
{
    struct object *object = object_of(iface);
    ULONG ref = InterlockedDecrement(&object->ref);

    if (!ref)
        object_unuse(object);
    return ref;
}

static void device_destroy(struct device *d)
{
    SetThreadpoolTimer(d->timer, NULL, 0, 0);
    WaitForThreadpoolTimerCallbacks(d->timer, TRUE);
    CloseThreadpoolTimer(d->timer);
    if (d->event)
        CloseHandle(d->event);
    CloseHandle(d->shown_event);
    if (d->rendering_device)
        IUnknown_Release(d->rendering_device);
    free(d);
}

/* The last pictures must not compare themselves with a surface that is gone: another one may get its place. */
static void forget_surface(const struct surface *s)
{
    struct target *t;
    UINT i;

    LIST_FOR_EACH_ENTRY(t, &targets, struct target, entry)
        for (i = 0; i < t->shown_count; ++i)
            if (t->shown[i].surface == s)
                t->has_picture = FALSE;
}

static void object_unuse(struct object *object)
{
    struct device *owner = NULL;
    UINT i;

    if (InterlockedDecrement(&object->uses))
        return;

    TRACE("object %p (kind %u) goes.\n", object, object->kind);

    if (object->kind == KIND_DEVICE)
    {
        device_destroy((struct device *)object);
        return;
    }

    EnterCriticalSection(&dc_cs);
    switch (object->kind)
    {
        case KIND_FACTORY:
        {
            struct factory *f = (struct factory *)object;

            IUnknown_Release(f->rendering_device);
            owner = f->device;
            break;
        }

        case KIND_TARGET:
        {
            struct target *t = (struct target *)object;
            struct device *d = t->device;

            if (t->input)
                RemovePropW(t->window, L"MyOSInputSink");
            target_set_root(t, NULL);
            if (t->window)
            {
                static const struct picture nothing;
                static const RECT no_room[MAX_BESIDE];

                place_windows(t, &nothing, 0, 0, no_room);
            }
            target_forget_output(t);
            if (t->shared)
            {
                t->shared->target = NULL;
                t->shared->page->target_side = 0;
                memset(&t->shared->page->content, 0, sizeof(t->shared->page->content));
                if (t->shared->event)
                    SetEvent(t->shared->event);
            }
            shared_release(t->shared);
            list_remove(&t->entry);
            free(t->shown);
            LeaveCriticalSection(&dc_cs);
            free(t);
            if (d)
                object_unuse(&d->object);
            return;
        }

        case KIND_VISUAL:
        {
            struct visual *v = (struct visual *)object;

            while (!list_empty(&v->children))
                visual_leave_parent(LIST_ENTRY(list_head(&v->children), struct visual, entry));
            if (v->transform)
                object_unuse(&v->transform->object);
            if (v->transform_parent)
                object_unuse(&v->transform_parent->object);
            if (v->effect)
                object_unuse(&v->effect->object);
            if (v->clip_object)
                object_unuse(&v->clip_object->object);
            if (v->shared)
                v->shared->page->visual_side = 0;
            shared_release(v->shared);
            if (v->known)
                object_unuse(v->known);
            if (v->content)
                IUnknown_Release(v->content);
            break;
        }

        case KIND_SURFACE:
        {
            struct surface *s = (struct surface *)object;

            forget_surface(s);
            if (s->sink)
            {
                s->sink->surface = NULL;
                chain_sink_Release(s->sink);
            }
            if (s->behind)
            {
                list_remove(&s->behind_entry);
                CloseHandle(s->behind);
            }
            if (!IsRectEmpty(&s->pending))
                list_remove(&s->drawn_entry);
            owner = s->device;
            if (s->drawing_context)
                ID2D1DeviceContext_Release(s->drawing_context);
            surface_forget_copy(s);
            if (s->bitmap)
                ID2D1Bitmap1_Release(s->bitmap);
            if (s->texture)
                ID3D11Texture2D_Release(s->texture);
            if (s->d2d)
                ID2D1Device_Release(s->d2d);
            renderer_release(s->renderer);
            break;
        }

        case KIND_PRIMITIVE:
        {
            struct primitive *p = (struct primitive *)object;

            if (p->surface)
                object_unuse(&p->surface->object);
            break;
        }

        case KIND_SHAPES:
        {
            struct shapes *s = (struct shapes *)object;

            for (i = 0; i < s->count; ++i)
                object_unuse(&s->members[i]->object);
            free(s->members);
            break;
        }

        case KIND_PARAMETERS:
        {
            struct parameters *p = (struct parameters *)object;

            for (i = 0; i < p->count; ++i)
                object_unuse(&p->members[i]->object);
            free(p->members);
            break;
        }

        case KIND_ANIMATION:
        case KIND_WINDOW:
        case KIND_DEVICE:
            break;
    }
    LeaveCriticalSection(&dc_cs);
    free(object);
    if (owner)
        object_unuse(&owner->object);
}

HRESULT tree_device_create(IUnknown *rendering_device, unsigned int version, REFIID iid, void **out)
{
    struct device *d;
    HRESULT hr;

    if (!(d = calloc(1, sizeof(*d))))
        return E_OUTOFMEMORY;
    object_init(&d->object, KIND_DEVICE, &device_vtbl);
    face_init(&d->v1, &device1_vtbl, d);
    face_init(&d->v3, &device3_vtbl, d);
    face_init(&d->open, &device_open_vtbl, d);
    face_init(&d->shapes, &device_shapes_vtbl, d);
    face_init(&d->event_face, &device_event_vtbl, d);
    face_init(&d->batch, &device_batch_vtbl, d);
    list_init(&d->drawn);
    d->current = 1;
    d->shown_event = CreateEventW(NULL, TRUE, TRUE, NULL);
    d->timer = CreateThreadpoolTimer(device_tick, d, NULL);
    if ((d->rendering_device = rendering_device))
        IUnknown_AddRef(rendering_device);
    if (!d->shown_event || !d->timer)
    {
        if (d->timer)
            CloseThreadpoolTimer(d->timer);
        if (d->shown_event)
            CloseHandle(d->shown_event);
        if (rendering_device)
            IUnknown_Release(rendering_device);
        free(d);
        return E_OUTOFMEMORY;
    }
    TRACE("-> device %p.\n", d);
    d->version = version;
    if (IsEqualGUID(iid, &IID_IDCompositionDevice) || IsEqualGUID(iid, &IID_IDCompositionDesktopDevice)
            || IsEqualGUID(iid, &IID_IUnknown))
        hr = object_QueryInterface(&d->object.face, iid, out);
    else
        hr = E_NOINTERFACE;     /* the other interfaces have to be asked for */
    object_Release(&d->object.face);
    return hr;
}

/* ---- for the classes of the Windows Runtime (compositor.c) ---- */

HRESULT tree_visual_create(IUnknown **visual)
{
    return visual_create((void **)visual);
}

void tree_visual_place(IUnknown *visual, float x, float y, float width, float height, float relative_x, float relative_y,
        float relative_width, float relative_height, float opacity, BOOL hidden)
{
    struct visual *v = object_of(visual);

    EnterCriticalSection(&dc_cs);
    v->offset[0] = x;
    v->offset[1] = y;
    v->size[0] = width;
    v->size[1] = height;
    v->relative_offset[0] = relative_x;
    v->relative_offset[1] = relative_y;
    v->relative_size[0] = relative_width;
    v->relative_size[1] = relative_height;
    v->opacity = opacity;
    v->hidden = hidden;
    LeaveCriticalSection(&dc_cs);
}

void tree_visual_fill(IUnknown *visual, const D2D1_COLOR_F *color)
{
    struct visual *v = object_of(visual);

    EnterCriticalSection(&dc_cs);
    if ((v->filled = !!color))
        v->fill = *color;
    LeaveCriticalSection(&dc_cs);
}

HRESULT tree_visual_add(IUnknown *parent, IUnknown *child, IUnknown *sibling, BOOL above)
{
    return visual_AddVisual(parent, child, sibling ? above : !above, sibling);
}

void tree_visual_remove(IUnknown *parent, IUnknown *child)
{
    visual_RemoveVisual(parent, child);
}

HRESULT tree_open_shared_target(IUnknown *device, HANDLE handle, IUnknown **target)
{
    return device_OpenSharedObject(device, handle, &IID_IDCompositionTarget, (void **)target);
}

HRESULT tree_visual_picture(IUnknown *visual, IUnknown *content, const struct tree_brush *brush)
{
    struct visual *v = object_of(visual);
    HRESULT hr;

    if (!content && !v->pictured)
        return S_OK;
    hr = visual_SetContent(visual, content);
    EnterCriticalSection(&dc_cs);
    if ((v->pictured = content && SUCCEEDED(hr)))
        v->brush = *brush;
    LeaveCriticalSection(&dc_cs);
    return hr;
}

HRESULT tree_surface_from_handle(IUnknown *device, HANDLE handle, IUnknown **surface)
{
    return device_CreateSurfaceFromHandle(device, handle, surface);
}
