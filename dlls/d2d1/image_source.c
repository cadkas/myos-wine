/*
 * Sources of pictures
 *
 * Copyright 2026 Christian Kassler, CAD-KAS Kassler Computersoftware GbR, for MyOS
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

/* MyOS (0293): ID2D1ImageSourceFromWic, ID2D1ImageSource (of DXGI surfaces) and ID2D1TransformedImageSource.  One dot of such a picture is
 * one unit whatever its own resolution says; what Windows 11 does with them: build/apptest/apps/d2dsrc.cpp. */

#include "d2d1_private.h"
#include "wincodec.h"

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

#define MOST_PIXELS 16384               /* the widest texture there is */

struct d2d_image_source
{
    ID2D1ImageSourceFromWic ID2D1ImageSourceFromWic_iface;
    LONG refcount;

    ID2D1Factory *factory;
    IWICBitmapSource *source;           /* NULL: given back at once, or not from WIC */
    BOOL from_wic, on_demand;
    D2D1_SIZE_U size;
    struct d2d_bitmap *bitmap;          /* smaller than the picture when no texture is as large as that */
};

struct d2d_transformed_image_source
{
    ID2D1TransformedImageSource ID2D1TransformedImageSource_iface;
    LONG refcount;

    ID2D1Factory *factory;
    struct d2d_image_source *source;
    D2D1_TRANSFORMED_IMAGE_SOURCE_PROPERTIES properties;
};

static inline struct d2d_image_source *impl_from_ID2D1ImageSourceFromWic(ID2D1ImageSourceFromWic *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_image_source, ID2D1ImageSourceFromWic_iface);
}

static inline struct d2d_transformed_image_source *impl_from_ID2D1TransformedImageSource(ID2D1TransformedImageSource *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_transformed_image_source, ID2D1TransformedImageSource_iface);
}

/* ---- ID2D1ImageSourceFromWic */

static HRESULT STDMETHODCALLTYPE d2d_image_source_QueryInterface(ID2D1ImageSourceFromWic *iface, REFIID iid, void **out)
{
    struct d2d_image_source *source = impl_from_ID2D1ImageSourceFromWic(iface);

    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_ID2D1ImageSource)
            || (source->from_wic && IsEqualGUID(iid, &IID_ID2D1ImageSourceFromWic))
            || IsEqualGUID(iid, &IID_ID2D1Image)
            || IsEqualGUID(iid, &IID_ID2D1Resource)
            || IsEqualGUID(iid, &IID_IUnknown))
    {
        ID2D1ImageSourceFromWic_AddRef(iface);
        *out = iface;
        return S_OK;
    }

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE d2d_image_source_AddRef(ID2D1ImageSourceFromWic *iface)
{
    return InterlockedIncrement(&impl_from_ID2D1ImageSourceFromWic(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE d2d_image_source_Release(ID2D1ImageSourceFromWic *iface)
{
    struct d2d_image_source *source = impl_from_ID2D1ImageSourceFromWic(iface);
    ULONG refcount = InterlockedDecrement(&source->refcount);

    if (!refcount)
    {
        if (source->source)
            IWICBitmapSource_Release(source->source);
        if (source->bitmap)
            ID2D1Bitmap1_Release(&source->bitmap->ID2D1Bitmap1_iface);
        ID2D1Factory_Release(source->factory);
        free(source);
    }
    return refcount;
}

static void STDMETHODCALLTYPE d2d_image_source_GetFactory(ID2D1ImageSourceFromWic *iface, ID2D1Factory **factory)
{
    ID2D1Factory_AddRef(*factory = impl_from_ID2D1ImageSourceFromWic(iface)->factory);
}

static HRESULT STDMETHODCALLTYPE d2d_image_source_OfferResources(ID2D1ImageSourceFromWic *iface)
{
    TRACE("iface %p.\n", iface);

    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_image_source_TryReclaimResources(ID2D1ImageSourceFromWic *iface, BOOL *discarded)
{
    TRACE("iface %p, discarded %p.\n", iface, discarded);

    if (discarded)
        *discarded = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_image_source_EnsureCached(ID2D1ImageSourceFromWic *iface, const D2D1_RECT_U *rect)
{
    TRACE("iface %p, rect %s.\n", iface, debug_d2d_rect_u(rect));

    return impl_from_ID2D1ImageSourceFromWic(iface)->on_demand ? S_OK : D2DERR_UNSUPPORTED_OPERATION;
}

static HRESULT STDMETHODCALLTYPE d2d_image_source_TrimCache(ID2D1ImageSourceFromWic *iface, const D2D1_RECT_U *rect)
{
    TRACE("iface %p, rect %s.\n", iface, debug_d2d_rect_u(rect));

    return impl_from_ID2D1ImageSourceFromWic(iface)->on_demand ? S_OK : D2DERR_UNSUPPORTED_OPERATION;
}

static void STDMETHODCALLTYPE d2d_image_source_GetSource(ID2D1ImageSourceFromWic *iface, IWICBitmapSource **out)
{
    struct d2d_image_source *source = impl_from_ID2D1ImageSourceFromWic(iface);

    TRACE("iface %p, out %p.\n", iface, out);

    if ((*out = source->source))
        IWICBitmapSource_AddRef(*out);
}

static const ID2D1ImageSourceFromWicVtbl d2d_image_source_vtbl =
{
    d2d_image_source_QueryInterface,
    d2d_image_source_AddRef,
    d2d_image_source_Release,
    d2d_image_source_GetFactory,
    d2d_image_source_OfferResources,
    d2d_image_source_TryReclaimResources,
    d2d_image_source_EnsureCached,
    d2d_image_source_TrimCache,
    d2d_image_source_GetSource,
};

static struct d2d_image_source *unsafe_impl_from_image(ID2D1Image *image)
{
    if (!image || image->lpVtbl != (const ID2D1ImageVtbl *)&d2d_image_source_vtbl)
        return NULL;
    return impl_from_ID2D1ImageSourceFromWic((ID2D1ImageSourceFromWic *)image);
}

static struct d2d_image_source *d2d_image_source_alloc(struct d2d_device_context *context, UINT32 width, UINT32 height)
{
    struct d2d_image_source *source;

    if (!(source = calloc(1, sizeof(*source))))
        return NULL;
    source->ID2D1ImageSourceFromWic_iface.lpVtbl = &d2d_image_source_vtbl;
    source->refcount = 1;
    ID2D1Factory_AddRef(source->factory = context->factory);
    source->size.width = width;
    source->size.height = height;
    return source;
}

/* A panorama is wider than a texture may be: scaled down by WIC, and drawn as large as it is. */
static HRESULT d2d_wic_make_smaller(IWICBitmapSource *source, UINT32 width, UINT32 height, IWICBitmapSource **out)
{
    IWICImagingFactory *factory;
    IWICBitmapScaler *scaler;
    float f = (float)MOST_PIXELS / max(width, height);
    HRESULT hr;

    if (FAILED(hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&factory)))
        return hr;
    if (SUCCEEDED(hr = IWICImagingFactory_CreateBitmapScaler(factory, &scaler)))
    {
        if (SUCCEEDED(hr = IWICBitmapScaler_Initialize(scaler, source, max(1, (UINT)(width * f)), max(1, (UINT)(height * f)),
                WICBitmapInterpolationModeFant)))
            *out = (IWICBitmapSource *)scaler;
        else
            IWICBitmapScaler_Release(scaler);
    }
    IWICImagingFactory_Release(factory);
    return hr;
}

HRESULT d2d_image_source_create_from_wic(struct d2d_device_context *context, IWICBitmapSource *wic,
        D2D1_IMAGE_SOURCE_LOADING_OPTIONS options, D2D1_ALPHA_MODE alpha_mode, ID2D1ImageSourceFromWic **out)
{
    D2D1_BITMAP_PROPERTIES1 desc = {{DXGI_FORMAT_UNKNOWN, alpha_mode}, 96.0f, 96.0f, D2D1_BITMAP_OPTIONS_NONE, NULL};
    IWICBitmapSource *smaller = NULL;
    struct d2d_image_source *source;
    WICPixelFormatGUID format;
    UINT32 width, height;
    HRESULT hr;

    *out = NULL;
    if (options > D2D1_IMAGE_SOURCE_LOADING_OPTIONS_CACHE_ON_DEMAND)
        return E_INVALIDARG;
    if (FAILED(hr = IWICBitmapSource_GetPixelFormat(wic, &format)) || FAILED(hr = IWICBitmapSource_GetSize(wic, &width, &height)))
        return hr;
    if (IsEqualGUID(&format, &GUID_WICPixelFormat32bppRGBA1010102))         /* (a bitmap can be made of these) */
        return D2DERR_UNSUPPORTED_PIXEL_FORMAT;
    if (!(source = d2d_image_source_alloc(context, width, height)))
        return E_OUTOFMEMORY;
    source->from_wic = TRUE;
    source->on_demand = options == D2D1_IMAGE_SOURCE_LOADING_OPTIONS_CACHE_ON_DEMAND;
    if (options != D2D1_IMAGE_SOURCE_LOADING_OPTIONS_RELEASE_SOURCE)
        IWICBitmapSource_AddRef(source->source = wic);

    if (max(width, height) > MOST_PIXELS)
        hr = d2d_wic_make_smaller(wic, width, height, &smaller);
    if (SUCCEEDED(hr))
        hr = d2d_bitmap_create_from_wic_bitmap(context, smaller ? smaller : wic, &desc, &source->bitmap);
    if (smaller)
        IWICBitmapSource_Release(smaller);
    if (FAILED(hr))
    {
        ID2D1ImageSourceFromWic_Release(&source->ID2D1ImageSourceFromWic_iface);
        return hr;
    }
    *out = &source->ID2D1ImageSourceFromWic_iface;
    return S_OK;
}

HRESULT d2d_image_source_create_from_dxgi(struct d2d_device_context *context, IDXGISurface **surfaces, UINT32 count,
        DXGI_COLOR_SPACE_TYPE color_space, D2D1_IMAGE_SOURCE_FROM_DXGI_OPTIONS options, ID2D1ImageSource **out)
{
    BOOL colours = color_space != DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    struct d2d_bitmap *planes[3] = {0};
    struct d2d_image_source *source;
    DXGI_SURFACE_DESC desc;
    unsigned int i;
    HRESULT hr = S_OK;

    *out = NULL;
    if (options > D2D1_IMAGE_SOURCE_FROM_DXGI_OPTIONS_LOW_QUALITY_PRIMARY_CONVERSION || !count || count > ARRAY_SIZE(planes)
            || (colours ? count == 1 : count != 1))
        return E_INVALIDARG;
    for (i = 0; i < count && SUCCEEDED(hr); ++i)
    {
        D2D1_BITMAP_PROPERTIES1 p = {{DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_PREMULTIPLIED}, 96.0f, 96.0f, D2D1_BITMAP_OPTIONS_NONE, NULL};

        if (FAILED(hr = IDXGISurface_GetDesc(surfaces[i], &desc)))
            break;
        p.pixelFormat.format = desc.Format;
        if (colours)
        {
            if (desc.Format != DXGI_FORMAT_R8_UNORM && desc.Format != DXGI_FORMAT_R8G8_UNORM)
            {
                FIXME("Planes of format %#x.\n", desc.Format);
                hr = E_INVALIDARG;
                break;
            }
            p.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
        }
        else if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
        {
            hr = E_INVALIDARG;
            break;
        }
        hr = d2d_bitmap_create_shared(context, &IID_IDXGISurface, surfaces[i], &p, &planes[i]);
    }
    if (SUCCEEDED(hr))
    {
        if ((source = d2d_image_source_alloc(context, planes[0]->pixel_size.width, planes[0]->pixel_size.height)))
        {
            if (colours)
                hr = d2d_bitmap_create_from_planes(context, planes, count, color_space, &source->bitmap);
            else
                ID2D1Bitmap1_AddRef(&(source->bitmap = planes[0])->ID2D1Bitmap1_iface);
            if (SUCCEEDED(hr))
                *out = (ID2D1ImageSource *)&source->ID2D1ImageSourceFromWic_iface;
            else
                ID2D1ImageSourceFromWic_Release(&source->ID2D1ImageSourceFromWic_iface);
        }
        else
            hr = E_OUTOFMEMORY;
    }
    for (i = 0; i < count; ++i)
        if (planes[i])
            ID2D1Bitmap1_Release(&planes[i]->ID2D1Bitmap1_iface);
    return hr;
}

/* ---- ID2D1TransformedImageSource */

static HRESULT STDMETHODCALLTYPE d2d_transformed_image_source_QueryInterface(ID2D1TransformedImageSource *iface, REFIID iid, void **out)
{
    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_ID2D1TransformedImageSource)
            || IsEqualGUID(iid, &IID_ID2D1Image)
            || IsEqualGUID(iid, &IID_ID2D1Resource)
            || IsEqualGUID(iid, &IID_IUnknown))
    {
        ID2D1TransformedImageSource_AddRef(iface);
        *out = iface;
        return S_OK;
    }

    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE d2d_transformed_image_source_AddRef(ID2D1TransformedImageSource *iface)
{
    return InterlockedIncrement(&impl_from_ID2D1TransformedImageSource(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE d2d_transformed_image_source_Release(ID2D1TransformedImageSource *iface)
{
    struct d2d_transformed_image_source *transformed = impl_from_ID2D1TransformedImageSource(iface);
    ULONG refcount = InterlockedDecrement(&transformed->refcount);

    if (!refcount)
    {
        ID2D1ImageSourceFromWic_Release(&transformed->source->ID2D1ImageSourceFromWic_iface);
        ID2D1Factory_Release(transformed->factory);
        free(transformed);
    }
    return refcount;
}

static void STDMETHODCALLTYPE d2d_transformed_image_source_GetFactory(ID2D1TransformedImageSource *iface, ID2D1Factory **factory)
{
    ID2D1Factory_AddRef(*factory = impl_from_ID2D1TransformedImageSource(iface)->factory);
}

static void STDMETHODCALLTYPE d2d_transformed_image_source_GetSource(ID2D1TransformedImageSource *iface, ID2D1ImageSource **source)
{
    TRACE("iface %p, source %p.\n", iface, source);

    *source = (ID2D1ImageSource *)&impl_from_ID2D1TransformedImageSource(iface)->source->ID2D1ImageSourceFromWic_iface;
    ID2D1ImageSource_AddRef(*source);
}

static void STDMETHODCALLTYPE d2d_transformed_image_source_GetProperties(ID2D1TransformedImageSource *iface,
        D2D1_TRANSFORMED_IMAGE_SOURCE_PROPERTIES *properties)
{
    TRACE("iface %p, properties %p.\n", iface, properties);

    *properties = impl_from_ID2D1TransformedImageSource(iface)->properties;
}

static const ID2D1TransformedImageSourceVtbl d2d_transformed_image_source_vtbl =
{
    d2d_transformed_image_source_QueryInterface,
    d2d_transformed_image_source_AddRef,
    d2d_transformed_image_source_Release,
    d2d_transformed_image_source_GetFactory,
    d2d_transformed_image_source_GetSource,
    d2d_transformed_image_source_GetProperties,
};

HRESULT d2d_transformed_image_source_create(struct d2d_device_context *context, ID2D1ImageSource *source,
        const D2D1_TRANSFORMED_IMAGE_SOURCE_PROPERTIES *properties, ID2D1TransformedImageSource **out)
{
    struct d2d_image_source *of = unsafe_impl_from_image((ID2D1Image *)source);
    struct d2d_transformed_image_source *transformed;

    *out = NULL;
    if (!of || properties->interpolationMode > D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC
            || properties->options > D2D1_TRANSFORMED_IMAGE_SOURCE_OPTIONS_DISABLE_DPI_SCALE)
        return E_INVALIDARG;
    if (!(transformed = calloc(1, sizeof(*transformed))))
        return E_OUTOFMEMORY;
    transformed->ID2D1TransformedImageSource_iface.lpVtbl = &d2d_transformed_image_source_vtbl;
    transformed->refcount = 1;
    ID2D1Factory_AddRef(transformed->factory = context->factory);
    ID2D1ImageSourceFromWic_AddRef(&of->ID2D1ImageSourceFromWic_iface);
    transformed->source = of;
    transformed->properties = *properties;
    *out = &transformed->ID2D1TransformedImageSource_iface;
    return S_OK;
}

/* ---- how they are drawn: a bitmap and a matrix.  SCALE: pixels in a unit.  FALSE: it is something else. */

BOOL d2d_image_get_placed_bitmap(ID2D1Image *image, float scale, struct d2d_placed_bitmap *placed)
{
    static const signed char turns[9][6] =          /* x and y of the source for each axis, whether its width or height is added */
    {
        {1, 0, 0, 1, 0, 0},
        {1, 0, 0, 1, 0, 0},
        {-1, 0, 0, 1, 1, 0},
        {-1, 0, 0, -1, 1, 1},
        {1, 0, 0, -1, 0, 1},
        {0, 1, 1, 0, 0, 0},
        {0, -1, 1, 0, 0, 1},
        {0, -1, -1, 0, 1, 1},
        {0, 1, -1, 0, 1, 0},
    };
    D2D1_TRANSFORMED_IMAGE_SOURCE_PROPERTIES p = {D2D1_ORIENTATION_DEFAULT, 1.0f, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR,
            D2D1_TRANSFORMED_IMAGE_SOURCE_OPTIONS_NONE};
    struct d2d_image_source *source;
    D2D1_MATRIX_3X2_F *m = &placed->matrix;
    const signed char *turn;
    float w, h, fx, fy, t;

    if (!(source = unsafe_impl_from_image(image)))
    {
        if (!image || image->lpVtbl != (const ID2D1ImageVtbl *)&d2d_transformed_image_source_vtbl)
            return FALSE;
        p = impl_from_ID2D1TransformedImageSource((ID2D1TransformedImageSource *)image)->properties;
        source = impl_from_ID2D1TransformedImageSource((ID2D1TransformedImageSource *)image)->source;
    }
    if (p.options & D2D1_TRANSFORMED_IMAGE_SOURCE_OPTIONS_DISABLE_DPI_SCALE)
    {
        p.scaleX /= scale;
        p.scaleY /= scale;
    }
    placed->bitmap = source->bitmap;
    if (p.orientation < 1 || p.orientation > 8)     /* its size stays, nothing is drawn */
    {
        placed->bitmap = NULL;
        p.orientation = D2D1_ORIENTATION_DEFAULT;
    }
    placed->scaled = p.scaleX * scale != 1.0f || p.scaleY * scale != 1.0f;
    placed->mode = p.interpolationMode;

    w = source->size.width;
    h = source->size.height;
    fx = w / source->bitmap->pixel_size.width;
    fy = h / source->bitmap->pixel_size.height;
    turn = turns[p.orientation];
    m->_11 = turn[0] * fx * p.scaleX;
    m->_12 = turn[1] * fx * p.scaleY;
    m->_21 = turn[2] * fy * p.scaleX;
    m->_22 = turn[3] * fy * p.scaleY;
    if (p.orientation > D2D1_ORIENTATION_ROTATE_CLOCKWISE180_FLIP_HORIZONTAL)
    {
        t = w;
        w = h;
        h = t;
    }
    m->_31 = turn[4] * w * p.scaleX;
    m->_32 = turn[5] * h * p.scaleY;
    placed->size.width = w * p.scaleX;
    placed->size.height = h * p.scaleY;
    return TRUE;
}
