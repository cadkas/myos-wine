/*
 * The part of Direct2D only Microsoft's own composition engine uses
 * (dwmcorei.dll, the drawing half of WinUI 3 in the Windows App SDK).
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

/* Which function stands where was read off the calls the engine makes; what each one does was measured on Windows 11
 * (MyOS: build/apptest/apps/d2dpriv.cpp and its expected output).  Functions the engine does not call tell that they
 * are missing. */

#include "d2d1_private.h"

#include <math.h>

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

const GUID d2d_private_factory_id = {0x6f72c0a2, 0x6db7, 0x46e9, {0x9b, 0x62, 0xb5, 0x8a, 0x23, 0xf4, 0x92, 0x8b}};
const GUID d2d_private_device_id = {0x46fdbfea, 0x53f8, 0x440c, {0xb9, 0xe2, 0x81, 0xdf, 0xec, 0x61, 0x2a, 0x72}};
const GUID d2d_private_context_id = {0x2ea67ed7, 0xd42e, 0x4c07, {0x9d, 0xd5, 0xa9, 0x1e, 0xa2, 0x3e, 0x01, 0xd2}};

static HRESULT not_there(const char *what, unsigned int slot)
{
    ERR("%s: function %u of the private interface was called and does not exist here.\n", what, slot);
    return E_NOTIMPL;
}

#define MISSING(what, n) static HRESULT STDMETHODCALLTYPE what##_##n(void *iface) { return not_there(#what, n); }

/* The factory */

static struct d2d_factory *factory_from_private(void *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_factory, private_iface);
}

static HRESULT STDMETHODCALLTYPE factory_QueryInterface(void *iface, REFIID iid, void **out)
{
    return ID2D1Factory7_QueryInterface(&factory_from_private(iface)->ID2D1Factory7_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE factory_AddRef(void *iface)
{
    return ID2D1Factory7_AddRef(&factory_from_private(iface)->ID2D1Factory7_iface);
}

static ULONG STDMETHODCALLTYPE factory_Release(void *iface)
{
    return ID2D1Factory7_Release(&factory_from_private(iface)->ID2D1Factory7_iface);
}

/* A shape made of rectangles that do not overlap. */
static HRESULT STDMETHODCALLTYPE factory_CreateRegionGeometry(void *iface, const RECT *rects, UINT count,
        ID2D1Geometry **geometry)
{
    ID2D1Factory *factory = (ID2D1Factory *)&factory_from_private(iface)->ID2D1Factory7_iface;
    ID2D1PathGeometry *path;
    ID2D1GeometrySink *sink;
    unsigned int i, j;
    HRESULT hr;

    TRACE("iface %p, rects %p, count %u, geometry %p.\n", iface, rects, count, geometry);

    *geometry = NULL;
    if (FAILED(hr = ID2D1Factory_CreatePathGeometry(factory, &path)))
        return hr;
    if (FAILED(hr = ID2D1PathGeometry_Open(path, &sink)))
    {
        ID2D1PathGeometry_Release(path);
        return hr;
    }

    ID2D1GeometrySink_SetFillMode(sink, D2D1_FILL_MODE_WINDING);
    for (i = 0; i < count; ++i)
    {
        const RECT *r = &rects[i];
        D2D1_POINT_2F p[4] = {{r->left, r->top}, {r->right, r->top}, {r->right, r->bottom}, {r->left, r->bottom}};

        if (r->left >= r->right || r->top >= r->bottom)
            continue;
        ID2D1GeometrySink_BeginFigure(sink, p[0], D2D1_FIGURE_BEGIN_FILLED);
        for (j = 1; j < 4; ++j)
            ID2D1GeometrySink_AddLine(sink, p[j]);
        ID2D1GeometrySink_EndFigure(sink, D2D1_FIGURE_END_CLOSED);
    }

    hr = ID2D1GeometrySink_Close(sink);
    ID2D1GeometrySink_Release(sink);
    if (FAILED(hr))
    {
        ID2D1PathGeometry_Release(path);
        return hr;
    }
    *geometry = (ID2D1Geometry *)path;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE factory_CombineGeometry(void *iface, D2D1_COMBINE_MODE mode, ID2D1Geometry *first,
        const D2D1_MATRIX_3X2_F *first_transform, ID2D1Geometry *second, const D2D1_MATRIX_3X2_F *second_transform,
        float tolerance, ID2D1Geometry **geometry)
{
    ID2D1Factory *factory = (ID2D1Factory *)&factory_from_private(iface)->ID2D1Factory7_iface;
    ID2D1PathGeometry *path;
    ID2D1GeometrySink *sink;
    HRESULT hr, close_hr;

    TRACE("iface %p, mode %#x, first %p, first_transform %p, second %p, second_transform %p, tolerance %.8e, geometry %p.\n",
            iface, mode, first, first_transform, second, second_transform, tolerance, geometry);

    *geometry = NULL;
    if (FAILED(hr = ID2D1Factory_CreatePathGeometry(factory, &path)))
        return hr;
    if (FAILED(hr = ID2D1PathGeometry_Open(path, &sink)))
    {
        ID2D1PathGeometry_Release(path);
        return hr;
    }

    hr = d2d_geometry_combine(mode, first, first_transform, second, second_transform, tolerance,
            (ID2D1SimplifiedGeometrySink *)sink);
    close_hr = ID2D1GeometrySink_Close(sink);
    ID2D1GeometrySink_Release(sink);
    if (SUCCEEDED(hr))
        hr = close_hr;
    if (FAILED(hr))
    {
        ID2D1PathGeometry_Release(path);
        return hr;
    }
    *geometry = (ID2D1Geometry *)path;
    return S_OK;
}

static float srgb_to_linear(float v)
{
    return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

static float linear_to_srgb(float v)
{
    return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

static float unit(float v)
{
    return v > 0.0f ? v < 1.0f ? v : 1.0f : 0.0f;
}

static UINT16 half_from_float(float v)
{
    unsigned int sign = v < 0.0f ? 0x8000 : 0;
    int exponent;
    float m;

    if (!(v = fabsf(v)))
        return sign;
    if (v >= 65504.0f)
        return sign | 0x7bff;
    m = frexpf(v, &exponent);       /* 0.5 <= m < 1 */
    if (exponent < -13)
        return sign | (UINT16)(v * 16777216.0f);
    return sign | ((exponent + 14) << 10) + (UINT16)((m * 2.0f - 1.0f) * 1024.0f);
}

/* A row of pixels with the colours of a gradient.  "centres" = each pixel stands for the colour in its middle; without
 * it the first pixel has the first colour itself (a clamped gradient has its last colour in the last pixel in any case). */
static HRESULT STDMETHODCALLTYPE factory_GenerateGradientStrip(void *iface, const D2D1_GRADIENT_STOP *stops, UINT count,
        BOOL centres, D2D1_COLOR_SPACE stops_space, D2D1_COLOR_SPACE blend_space, D2D1_BUFFER_PRECISION precision,
        D2D1_EXTEND_MODE extend_mode, D2D1_COLOR_INTERPOLATION_MODE interpolation, DXGI_FORMAT format, void *data,
        UINT size)
{
    struct { float position, c[4]; } *s;
    unsigned int i, j, k, pixels, bytes;

    TRACE("iface %p, stops %p, count %u, centres %#x, stops_space %#x, blend_space %#x, precision %#x, extend_mode %#x, "
            "interpolation %#x, format %#x, data %p, size %u.\n", iface, stops, count, centres, stops_space, blend_space,
            precision, extend_mode, interpolation, format, data, size);

    switch (format)
    {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: bytes = 4; break;
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R16G16B16A16_FLOAT: bytes = 8; break;
        case DXGI_FORMAT_R32G32B32A32_FLOAT: bytes = 16; break;
        default:
            ERR("Gradient in format %#x is not there.\n", format);
            return E_INVALIDARG;
    }
    if (!stops || !count || !data || !(pixels = size / bytes))
        return E_INVALIDARG;
    if (!(s = calloc(count, sizeof(*s))))
        return E_OUTOFMEMORY;

    /* In the order of their places, in the space they are mixed in. */
    for (i = 0; i < count; ++i)
    {
        const D2D1_GRADIENT_STOP *stop = &stops[i];

        for (j = i; j && s[j - 1].position > stop->position; --j)
            s[j] = s[j - 1];
        s[j].position = stop->position;
        s[j].c[0] = stop->color.r;
        s[j].c[1] = stop->color.g;
        s[j].c[2] = stop->color.b;
        s[j].c[3] = stop->color.a;
        for (k = 0; k < 3; ++k)
        {
            if (stops_space != blend_space)
                s[j].c[k] = blend_space == D2D1_COLOR_SPACE_SCRGB ? srgb_to_linear(s[j].c[k]) : linear_to_srgb(s[j].c[k]);
            if (interpolation == D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED)
                s[j].c[k] *= s[j].c[3];
        }
    }

    for (i = 0, j = 0; i < pixels; ++i)
    {
        float t, c[4], f;

        if (extend_mode != D2D1_EXTEND_MODE_CLAMP)
            t = (i + 0.5f) / pixels;
        else if (centres)
            t = pixels > 1 ? (i + 0.5f) / (pixels - 1) : 0.5f;
        else
            t = pixels > 2 ? (i - 0.5f) / (pixels - 2) : i;

        while (j < count && s[j].position <= t)
            ++j;
        if (!j)
            memcpy(c, s[0].c, sizeof(c));
        else if (j == count)
            memcpy(c, s[count - 1].c, sizeof(c));
        else
        {
            f = (t - s[j - 1].position) / (s[j].position - s[j - 1].position);
            for (k = 0; k < 4; ++k)
                c[k] = s[j - 1].c[k] + f * (s[j].c[k] - s[j - 1].c[k]);
        }

        for (k = 0; k < 3; ++k)
        {
            if (interpolation == D2D1_COLOR_INTERPOLATION_MODE_PREMULTIPLIED)
                c[k] = c[3] > 0.0f ? c[k] / c[3] : 0.0f;
            if (blend_space == D2D1_COLOR_SPACE_SCRGB && format != DXGI_FORMAT_R32G32B32A32_FLOAT
                    && format != DXGI_FORMAT_R16G16B16A16_FLOAT)
                c[k] = linear_to_srgb(c[k]);
            c[k] *= c[3];
            if (format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)
                c[k] = linear_to_srgb(unit(c[k]));
        }

        if (format == DXGI_FORMAT_R32G32B32A32_FLOAT)
            memcpy((float *)data + 4 * i, c, sizeof(c));
        else if (format == DXGI_FORMAT_R16G16B16A16_FLOAT)
            for (k = 0; k < 4; ++k)
                ((UINT16 *)data)[4 * i + k] = half_from_float(c[k]);
        else if (format == DXGI_FORMAT_R16G16B16A16_UNORM)
            for (k = 0; k < 4; ++k)
                ((UINT16 *)data)[4 * i + k] = unit(c[k]) * 65535.0f + 0.5f;
        else
        {
            BYTE *p = (BYTE *)data + 4 * i;
            p[0] = unit(c[2]) * 255.0f + 0.5f;
            p[1] = unit(c[1]) * 255.0f + 0.5f;
            p[2] = unit(c[0]) * 255.0f + 0.5f;
            p[3] = unit(c[3]) * 255.0f + 0.5f;
        }
    }

    free(s);
    return S_OK;
}

/* Called once, at the start of the engine; nothing it could change is known here. */
static HRESULT STDMETHODCALLTYPE factory_6(void *iface, UINT value)
{
    TRACE("iface %p, value %u.\n", iface, value);
    return S_OK;
}

MISSING(factory, 7) MISSING(factory, 8) MISSING(factory, 9) MISSING(factory, 10) MISSING(factory, 11)
MISSING(factory, 12) MISSING(factory, 13) MISSING(factory, 14) MISSING(factory, 16) MISSING(factory, 17)
MISSING(factory, 18) MISSING(factory, 19)

static HRESULT STDMETHODCALLTYPE factory_CreateDevice(void *iface, UINT kind, IDXGIDevice *dxgi_device, void **device)
{
    ID2D1Factory1 *factory = (ID2D1Factory1 *)&factory_from_private(iface)->ID2D1Factory7_iface;

    TRACE("iface %p, kind %u, dxgi_device %p, device %p.\n", iface, kind, dxgi_device, device);

    return d2d_factory_create_device(factory, dxgi_device, true, &IID_ID2D1Device, device);
}

static const void * const factory_vtbl[] =
{
    factory_QueryInterface, factory_AddRef, factory_Release,
    factory_CreateRegionGeometry, factory_CombineGeometry, factory_GenerateGradientStrip, factory_6,
    factory_7, factory_8, factory_9, factory_10, factory_11, factory_12, factory_13, factory_14,
    factory_CreateDevice, factory_16, factory_17, factory_18, factory_19,
};

/* The device: the engine only asks whether it is there. */

static struct d2d_device *device_from_private(void *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_device, private_iface);
}

static HRESULT STDMETHODCALLTYPE device_QueryInterface(void *iface, REFIID iid, void **out)
{
    return ID2D1Device6_QueryInterface(&device_from_private(iface)->ID2D1Device6_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE device_AddRef(void *iface)
{
    return ID2D1Device6_AddRef(&device_from_private(iface)->ID2D1Device6_iface);
}

static ULONG STDMETHODCALLTYPE device_Release(void *iface)
{
    return ID2D1Device6_Release(&device_from_private(iface)->ID2D1Device6_iface);
}

/* Names from the public symbols of d2d1.dll: what lies in caches here goes with the device. */
static void STDMETHODCALLTYPE device_FlushD3DDevice(void *iface)
{
}

static void STDMETHODCALLTYPE device_ClearResources(void *iface, UINT32 unused_for, UINT64 bytes, BOOL *more)
{
    TRACE("iface %p, unused_for %u, bytes %s, more %p.\n", iface, unused_for, wine_dbgstr_longlong(bytes), more);

    if (more)
        *more = FALSE;
}

static void STDMETHODCALLTYPE device_ClearProtectedResources(void *iface)
{
}

MISSING(device, 3) MISSING(device, 7) MISSING(device, 8)
MISSING(device, 9) MISSING(device, 10) MISSING(device, 11) MISSING(device, 12)

static const void * const device_vtbl[] =
{
    device_QueryInterface, device_AddRef, device_Release,
    device_3, device_FlushD3DDevice, device_ClearResources, device_ClearProtectedResources, device_7, device_8, device_9, device_10, device_11, device_12,
};

/* The device context */

static struct d2d_device_context *context_from_private(void *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_device_context, private_iface);
}

static HRESULT STDMETHODCALLTYPE context_QueryInterface(void *iface, REFIID iid, void **out)
{
    return ID2D1DeviceContext6_QueryInterface(&context_from_private(iface)->ID2D1DeviceContext6_iface, iid, out);
}

static ULONG STDMETHODCALLTYPE context_AddRef(void *iface)
{
    return ID2D1DeviceContext6_AddRef(&context_from_private(iface)->ID2D1DeviceContext6_iface);
}

static ULONG STDMETHODCALLTYPE context_Release(void *iface)
{
    return ID2D1DeviceContext6_Release(&context_from_private(iface)->ID2D1DeviceContext6_iface);
}

/* The second picture is for the right eye; the engine of the Windows App SDK never has one. */
static void STDMETHODCALLTYPE context_SetTarget(void *iface, ID2D1Image *target, ID2D1Image *right)
{
    TRACE("iface %p, target %p, right %p.\n", iface, target, right);

    if (right)
        ERR("A second target is ignored.\n");
    ID2D1DeviceContext6_SetTarget(&context_from_private(iface)->ID2D1DeviceContext6_iface, target);
}

/* MyOS (0335): a clip beside those that are pushed.  The engine sets it for each part of the picture that lies in a list that scrolls, a rounded window ...; it cuts large areas itself,
 * everything small relies on this (measured: build/apptest/apps/d2dprim.cpp). */
static void STDMETHODCALLTYPE context_SetPrimitiveClip(void *iface, const D2D1_RECT_F *rect, D2D1_ANTIALIAS_MODE mode)
{
    TRACE("iface %p, rect %s, mode %#x.\n", iface, debug_d2d_rect_f(rect), mode);

    d2d_device_context_set_own_clip(context_from_private(iface), rect, mode);
}

/* Between Direct2D's own pictures the engine draws with Direct3D: its function finds the target, the viewport and the
 * clip in place, in a Direct3D state that is not the program's. */
static HRESULT STDMETHODCALLTYPE context_DrawCustom(void *iface, IUnknown *object)
{
    struct render_object { struct { HRESULT (STDMETHODCALLTYPE *f[3])(void); HRESULT (STDMETHODCALLTYPE *Render)(void *iface); } *vtbl; };
    struct render_object *render = (struct render_object *)object;

    TRACE("iface %p, object %p.\n", iface, object);

    d2d_device_context_draw_custom(context_from_private(iface), render->vtbl->Render, render);
    return S_OK;
}

/* There are no depth buffers: SetTarget says so when it is given one. */
static void STDMETHODCALLTYPE context_GetDepthBuffer(void *iface, IUnknown **buffer)
{
    *buffer = NULL;
}

/* A promise that nothing of a bitmap outside of this rectangle is looked at.  Every bitmap has a texture of its own here, there
 * is nothing to gain. */
static void STDMETHODCALLTYPE context_SetGuardRect(void *iface, ID2D1Bitmap *bitmap, const RECT *rect)
{
    TRACE("iface %p, bitmap %p, rect %s.\n", iface, bitmap, wine_dbgstr_rect(rect));
}

/* Another bitmap on the pixels of this one, with its own DPI, format and meaning of the alpha channel. */
static HRESULT STDMETHODCALLTYPE context_CreateSharedAtlasBitmap(void *iface, ID2D1Bitmap1 *atlas,
        const D2D1_BITMAP_PROPERTIES1 *properties, ID2D1Bitmap1 **bitmap)
{
    ID2D1DeviceContext6 *context = &context_from_private(iface)->ID2D1DeviceContext6_iface;
    D2D1_BITMAP_PROPERTIES1 p = {.dpiX = 96.0f, .dpiY = 96.0f};
    D2D1_PIXEL_FORMAT format;
    IDXGISurface *surface;
    HRESULT hr;

    TRACE("iface %p, atlas %p, properties %p, bitmap %p.\n", iface, atlas, properties, bitmap);

    *bitmap = NULL;
    if (properties)
        p = *properties;
    if (p.bitmapOptions != ID2D1Bitmap1_GetOptions(atlas))
        return E_INVALIDARG;
    format = ID2D1Bitmap1_GetPixelFormat(atlas);
    if (p.pixelFormat.format == DXGI_FORMAT_UNKNOWN)
        p.pixelFormat.format = format.format;
    if (p.pixelFormat.alphaMode == D2D1_ALPHA_MODE_UNKNOWN)
        p.pixelFormat.alphaMode = format.alphaMode;
    if (FAILED(hr = ID2D1Bitmap1_GetSurface(atlas, &surface)))
    {
        ERR("Bitmap %p has no surface, hr %#lx.\n", atlas, hr);
        return hr;
    }
    hr = ID2D1DeviceContext6_CreateBitmapFromDxgiSurface(context, surface, &p, bitmap);
    IDXGISurface_Release(surface);
    if (FAILED(hr))
        ERR("No bitmap with format %u, alpha mode %u, options %#x, hr %#lx.\n", p.pixelFormat.format, p.pixelFormat.alphaMode,
                p.bitmapOptions, hr);
    return hr;
}

static void STDMETHODCALLTYPE context_SetInkRenderingHint(void *iface, UINT hint)
{
    TRACE("iface %p, hint %u.\n", iface, hint);
}

static UINT STDMETHODCALLTYPE context_GetInkRenderingHint(void *iface)
{
    return 0;
}

MISSING(context, 3) MISSING(context, 4) MISSING(context, 5) MISSING(context, 6)
MISSING(context, 11) MISSING(context, 13) MISSING(context, 14) MISSING(context, 16)
MISSING(context, 19)

static const void * const context_vtbl[] =
{
    context_QueryInterface, context_AddRef, context_Release,
    context_3, context_4, context_5, context_6, context_SetTarget, context_GetDepthBuffer, context_SetGuardRect,
    context_SetPrimitiveClip,
    context_11, context_CreateSharedAtlasBitmap, context_13, context_14, context_DrawCustom, context_16,
    context_SetInkRenderingHint, context_GetInkRenderingHint, context_19,
};

void d2d_private_init_factory(struct d2d_factory *factory)
{
    factory->private_iface.vtbl = factory_vtbl;
}

void d2d_private_init_device(struct d2d_device *device)
{
    device->private_iface.vtbl = device_vtbl;
}

void d2d_private_init_context(struct d2d_device_context *context)
{
    context->private_iface.vtbl = context_vtbl;
}
