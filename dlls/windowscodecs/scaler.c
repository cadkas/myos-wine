/*
 * Copyright 2010 Vincent Povirk for CodeWeavers
 * Copyright 2016 Dmitry Timoshkov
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
#include <math.h>

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "objbase.h"

#include "wincodecs_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(wincodecs);

/* MyOS (0291): which pixels of a line make up each pixel of the new line, and how much of each */
struct scaler_axis
{
    UINT *start;                                /* where the entries of a pixel begin; one more at the end */
    UINT *index;
    float *weight;
    UINT span;                                  /* how far apart the first and the last one of a pixel are at most, + 1 */
};

typedef struct BitmapScaler {
    IWICBitmapScaler IWICBitmapScaler_iface;
    LONG ref;
    IMILBitmapScaler IMILBitmapScaler_iface;
    IWICBitmapSource *source;
    UINT width, height;
    UINT src_width, src_height;
    WICBitmapInterpolationMode mode;
    UINT bpp;
    UINT channels;                              /* of a byte each */
    BOOL straight;                              /* the colours are not multiplied with the alpha */
    struct scaler_axis across, down;
    CRITICAL_SECTION lock; /* must be held when initialized */
} BitmapScaler;

static void scaler_axis_free(struct scaler_axis *axis)
{
    free(axis->start);
    free(axis->index);
    free(axis->weight);
    memset(axis, 0, sizeof(*axis));
}

static float scaler_cubic(float t)
{
    t = fabsf(t);
    if (t < 1.0f) return (1.5f * t - 2.5f) * t * t + 1.0f;
    if (t < 2.0f) return ((-0.5f * t + 2.5f) * t - 4.0f) * t + 2.0f;
    return 0.0f;
}

/* MyOS (0291): FROM pixels become TO.  Measured on Windows 11 (build/apptest/apps/wicscale.cpp): the nearest pixel is the last one of its
 * piece; linear and cubic (Catmull-Rom) look at a point, with weights of 8 bits; Fant is the method of Karl M. Fant (1986): all of the
 * piece, with the line between the pixels drawn straight; high quality cubic is made as wide as the piece. */
static HRESULT scaler_axis_init(struct scaler_axis *axis, UINT from, UINT to, WICBitmapInterpolationMode mode)
{
    double step = (double)from / to, wide = max(step, 1.0), c = 0.0, inseg = 1.0, left, u, sum;
    UINT most, i, n = 0, x = 0, first, last;
    int k, j;
    float w;

    switch (mode)
    {
    case WICBitmapInterpolationModeNearestNeighbor: most = 1; break;
    case WICBitmapInterpolationModeLinear: most = 2; break;
    case WICBitmapInterpolationModeCubic: most = 4; break;
    case WICBitmapInterpolationModeFant: most = 2 * ((UINT)step + 3); break;
    default: most = (UINT)(4.0 * wide) + 3; break;
    }
    if ((ULONGLONG)most * to > 1u << 28) return E_OUTOFMEMORY;
    axis->start = malloc((to + 1) * sizeof(*axis->start));
    axis->index = malloc((size_t)most * to * sizeof(*axis->index));
    axis->weight = malloc((size_t)most * to * sizeof(*axis->weight));
    if (!axis->start || !axis->index || !axis->weight)
    {
        scaler_axis_free(axis);
        return E_OUTOFMEMORY;
    }

#define ADD(at, how_much) (axis->index[n] = max(0, min((int)from - 1, (int)(at))), axis->weight[n++] = (how_much))
    for (i = 0; i < to; ++i)
    {
        axis->start[i] = n;
        switch (mode)
        {
        case WICBitmapInterpolationModeNearestNeighbor:
            ADD(((ULONGLONG)from * i + from - 1) / to, 1.0f);
            break;
        case WICBitmapInterpolationModeLinear:
        case WICBitmapInterpolationModeCubic:
        {
            LONGLONG s = ((LONGLONG)from << 16) / to, at = s / 2 - 32768 + i * s;

            k = at >> 16;
            w = (at >> 8 & 255) / 256.0f;
            if (mode == WICBitmapInterpolationModeLinear)
            {
                ADD(k, 1.0f - w);
                ADD(k + 1, w);
            }
            else
            {
                for (j = -1; j < 3; ++j) ADD(k + j, scaler_cubic(j - w));
            }
            break;
        }
        case WICBitmapInterpolationModeFant:
            for (left = step; left > 1e-7 && x < from && n + 2 <= most * (i + 1); )
            {
                u = min(inseg, left);
                ADD(x, inseg * u / step);
                ADD(x + 1, (1.0 - inseg) * u / step);
                left -= u;
                inseg -= u;
                if (inseg <= 1e-7)
                {
                    ++x;
                    inseg = 1.0;
                }
            }
            break;
        default:
            c = (i + 0.5) * step - 0.5;
            for (k = ceil(c - 2.0 * wide), sum = 0.0; k <= floor(c + 2.0 * wide) && n < most * (i + 1); ++k)
            {
                w = scaler_cubic((k - c) / wide);
                sum += w;
                ADD(k, w);
            }
            for (k = axis->start[i]; k < n; ++k) axis->weight[k] /= sum;
            break;
        }
        for (k = axis->start[i], first = ~0u, last = 0; k < n; ++k)
        {
            first = min(first, axis->index[k]);
            last = max(last, axis->index[k]);
        }
        if (first <= last) axis->span = max(axis->span, last - first + 1);
    }
#undef ADD
    axis->start[to] = n;
    return S_OK;
}

static inline BitmapScaler *impl_from_IWICBitmapScaler(IWICBitmapScaler *iface)
{
    return CONTAINING_RECORD(iface, BitmapScaler, IWICBitmapScaler_iface);
}

static inline BitmapScaler *impl_from_IMILBitmapScaler(IMILBitmapScaler *iface)
{
    return CONTAINING_RECORD(iface, BitmapScaler, IMILBitmapScaler_iface);
}

static HRESULT WINAPI BitmapScaler_QueryInterface(IWICBitmapScaler *iface, REFIID iid,
    void **ppv)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    TRACE("(%p,%s,%p)\n", iface, debugstr_guid(iid), ppv);

    if (!ppv) return E_INVALIDARG;

    if (IsEqualIID(&IID_IUnknown, iid) ||
        IsEqualIID(&IID_IWICBitmapSource, iid) ||
        IsEqualIID(&IID_IWICBitmapScaler, iid))
    {
        *ppv = &This->IWICBitmapScaler_iface;
    }
    else if (IsEqualIID(&IID_IMILBitmapScaler, iid))
    {
        *ppv = &This->IMILBitmapScaler_iface;
    }
    else
    {
        FIXME("unknown interface %s\n", debugstr_guid(iid));
        *ppv = NULL;
        return E_NOINTERFACE;
    }

    IUnknown_AddRef((IUnknown*)*ppv);
    return S_OK;
}

static ULONG WINAPI BitmapScaler_AddRef(IWICBitmapScaler *iface)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    ULONG ref = InterlockedIncrement(&This->ref);

    TRACE("(%p) refcount=%lu\n", iface, ref);

    return ref;
}

static ULONG WINAPI BitmapScaler_Release(IWICBitmapScaler *iface)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    ULONG ref = InterlockedDecrement(&This->ref);

    TRACE("(%p) refcount=%lu\n", iface, ref);

    if (ref == 0)
    {
        This->lock.DebugInfo->Spare[0] = 0;
        DeleteCriticalSection(&This->lock);
        if (This->source) IWICBitmapSource_Release(This->source);
        scaler_axis_free(&This->across);
        scaler_axis_free(&This->down);
        free(This);
    }

    return ref;
}

static HRESULT WINAPI BitmapScaler_GetSize(IWICBitmapScaler *iface,
    UINT *puiWidth, UINT *puiHeight)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    TRACE("(%p,%p,%p)\n", iface, puiWidth, puiHeight);

    if (!This->source)
        return WINCODEC_ERR_NOTINITIALIZED;

    if (!puiWidth || !puiHeight)
        return E_INVALIDARG;

    *puiWidth = This->width;
    *puiHeight = This->height;

    return S_OK;
}

static HRESULT WINAPI BitmapScaler_GetPixelFormat(IWICBitmapScaler *iface,
    WICPixelFormatGUID *pPixelFormat)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    TRACE("(%p,%p)\n", iface, pPixelFormat);

    if (!pPixelFormat)
        return E_INVALIDARG;

    if (!This->source)
    {
        memcpy(pPixelFormat, &GUID_WICPixelFormatDontCare, sizeof(*pPixelFormat));
        return S_OK;
    }

    return IWICBitmapSource_GetPixelFormat(This->source, pPixelFormat);
}

static HRESULT WINAPI BitmapScaler_GetResolution(IWICBitmapScaler *iface,
    double *pDpiX, double *pDpiY)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    TRACE("(%p,%p,%p)\n", iface, pDpiX, pDpiY);

    if (!This->source)
        return WINCODEC_ERR_NOTINITIALIZED;

    if (!pDpiX || !pDpiY)
        return E_INVALIDARG;

    return IWICBitmapSource_GetResolution(This->source, pDpiX, pDpiY);
}

static HRESULT WINAPI BitmapScaler_CopyPalette(IWICBitmapScaler *iface,
    IWICPalette *pIPalette)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    TRACE("(%p,%p)\n", iface, pIPalette);

    if (!pIPalette)
        return E_INVALIDARG;

    if (!This->source)
        return WINCODEC_ERR_PALETTEUNAVAILABLE;

    return IWICBitmapSource_CopyPalette(This->source, pIPalette);
}

/* a line of the source, made to size across, for the pixels X to X + WIDTH of the result */
static HRESULT scaler_read_line(BitmapScaler *This, UINT line, UINT x, UINT width, UINT first, UINT count, BYTE *src, float *out)
{
    const struct scaler_axis *a = &This->across;
    const UINT channels = This->channels;
    WICRect rc = {first, line, count, 1};
    UINT i, k, c;
    HRESULT hr;

    if (FAILED(hr = IWICBitmapSource_CopyPixels(This->source, &rc, count * channels, count * channels, src))) return hr;
    memset(out, 0, width * channels * sizeof(*out));
    for (i = 0; i < width; ++i, out += channels)
    {
        for (k = a->start[x + i]; k < a->start[x + i + 1]; ++k)
        {
            const BYTE *p = src + (a->index[k] - first) * channels;
            float w = a->weight[k];

            if (This->straight)
            {
                w *= p[3] / 255.0f;             /* a pixel nobody sees has no say */
                for (c = 0; c < 3; ++c) out[c] += p[c] * w;
                out[3] += 255.0f * w;
            }
            else
            {
                for (c = 0; c < channels; ++c) out[c] += p[c] * w;
            }
        }
    }
    if (This->mode == WICBitmapInterpolationModeCubic)          /* it goes beyond the values there are: cut off before the way down, too */
    {
        out -= width * channels;
        for (i = 0; i < width * channels; ++i) out[i] = max(0.0f, min(255.0f, out[i]));
    }
    return S_OK;
}

static HRESULT WINAPI BitmapScaler_CopyPixels(IWICBitmapScaler *iface,
    const WICRect *prc, UINT cbStride, UINT cbBufferSize, BYTE *pbBuffer)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    HRESULT hr;
    WICRect dest_rect;
    const struct scaler_axis *down = &This->down;
    UINT first = ~0u, last = 0, values, lines, x, k, *have = NULL;
    float *rows = NULL, *sum = NULL, *row, half;
    BYTE *src = NULL;
    ULONG bytesperrow;
    UINT y;

    TRACE("(%p,%s,%u,%u,%p)\n", iface, debug_wic_rect(prc), cbStride, cbBufferSize, pbBuffer);

    EnterCriticalSection(&This->lock);

    if (!This->source)
    {
        hr = WINCODEC_ERR_NOTINITIALIZED;
        goto end;
    }

    if (prc)
        dest_rect = *prc;
    else
    {
        dest_rect.X = dest_rect.Y = 0;
        dest_rect.Width = This->width;
        dest_rect.Height = This->height;
    }

    if (dest_rect.X < 0 || dest_rect.Y < 0 ||
        dest_rect.X+dest_rect.Width > This->width|| dest_rect.Y+dest_rect.Height > This->height)
    {
        hr = E_INVALIDARG;
        goto end;
    }

    bytesperrow = ((This->bpp * dest_rect.Width)+7)/8;

    if (cbStride < bytesperrow)
    {
        hr = E_INVALIDARG;
        goto end;
    }

    if (cbStride * (dest_rect.Height - 1) + bytesperrow > cbBufferSize)
    {
        hr = E_INVALIDARG;
        goto end;
    }

    if (dest_rect.Width <= 0 || dest_rect.Height <= 0)
    {
        hr = S_OK;
        goto end;
    }

    /* MyOS (0291): lines of the source are read one after the other, made to size across and kept for as long as they are needed. */
    for (k = This->across.start[dest_rect.X]; k < This->across.start[dest_rect.X + dest_rect.Width]; ++k)
    {
        first = min(first, This->across.index[k]);
        last = max(last, This->across.index[k]);
    }
    first &= ~7u;                               /* (pixels smaller than a byte are only read from whole bytes on) */
    values = dest_rect.Width * This->channels;
    lines = down->span;
    rows = malloc((size_t)lines * values * sizeof(*rows));
    sum = malloc(values * sizeof(*sum));
    have = malloc(lines * sizeof(*have));
    src = malloc((size_t)(last - first + 1) * This->channels);
    if (!rows || !sum || !have || !src)
    {
        hr = E_OUTOFMEMORY;
        goto end;
    }
    for (k = 0; k < lines; ++k) have[k] = ~0u;
    half = This->mode == WICBitmapInterpolationModeFant || This->mode == 4 /* high quality cubic */ ? 0.5f : 0.001f;
    hr = S_OK;
    for (y = 0; SUCCEEDED(hr) && y < dest_rect.Height; ++y)
    {
        BYTE *out = pbBuffer + (size_t)cbStride * y;

        memset(sum, 0, values * sizeof(*sum));
        for (k = down->start[dest_rect.Y + y]; k < down->start[dest_rect.Y + y + 1]; ++k)
        {
            UINT line = down->index[k];
            float w = down->weight[k];

            if (!w) continue;
            row = rows + (size_t)(line % lines) * values;
            if (have[line % lines] != line)
            {
                if (FAILED(hr = scaler_read_line(This, line, dest_rect.X, dest_rect.Width, first, last - first + 1, src, row))) break;
                have[line % lines] = line;
            }
            for (x = 0; x < values; ++x) sum[x] += row[x] * w;
        }
        if (This->straight)
        {
            for (x = 0; x < values; x += 4)
            {
                for (k = 0; k < 3; ++k) sum[x + k] = sum[x + 3] > 0.0f ? sum[x + k] * 255.0f / sum[x + 3] : 0.0f;
            }
        }
        for (x = 0; x < values; ++x) out[x] = sum[x] <= 0.0f ? 0 : sum[x] >= 255.0f ? 255 : (BYTE)(sum[x] + half);
    }

end:
    LeaveCriticalSection(&This->lock);
    free(rows);
    free(sum);
    free(have);
    free(src);

    return hr;
}

/* pixels whose parts are a byte each; anything else becomes one of these, as on Windows */
static UINT scaler_channels(REFGUID format)
{
    static const struct { const GUID *format; UINT channels; } formats[] =
    {
        {&GUID_WICPixelFormat8bppGray, 1}, {&GUID_WICPixelFormat8bppAlpha, 1}, {&GUID_WICPixelFormat24bppBGR, 3}, {&GUID_WICPixelFormat24bppRGB, 3},
        {&GUID_WICPixelFormat32bppBGR, 4}, {&GUID_WICPixelFormat32bppBGRA, 4}, {&GUID_WICPixelFormat32bppPBGRA, 4}, {&GUID_WICPixelFormat32bppRGB, 4},
        {&GUID_WICPixelFormat32bppRGBA, 4}, {&GUID_WICPixelFormat32bppPRGBA, 4}, {&GUID_WICPixelFormat32bppCMYK, 4},
    };
    UINT i;

    for (i = 0; i < ARRAY_SIZE(formats); ++i)
        if (IsEqualGUID(format, formats[i].format)) return formats[i].channels;
    return 0;
}

static HRESULT WINAPI BitmapScaler_Initialize(IWICBitmapScaler *iface,
    IWICBitmapSource *pISource, UINT uiWidth, UINT uiHeight,
    WICBitmapInterpolationMode mode)
{
    BitmapScaler *This = impl_from_IWICBitmapScaler(iface);
    HRESULT hr;
    GUID src_pixelformat;

    TRACE("(%p,%p,%u,%u,%u)\n", iface, pISource, uiWidth, uiHeight, mode);

    if (!pISource || !uiWidth || !uiHeight)
        return E_INVALIDARG;

    EnterCriticalSection(&This->lock);

    if (This->source)
    {
        hr = WINCODEC_ERR_WRONGSTATE;
        goto end;
    }

    This->width = uiWidth;
    This->height = uiHeight;
    This->mode = mode;

    hr = IWICBitmapSource_GetSize(pISource, &This->src_width, &This->src_height);

    if (SUCCEEDED(hr))
        hr = IWICBitmapSource_GetPixelFormat(pISource, &src_pixelformat);

    if (SUCCEEDED(hr) && (This->channels = scaler_channels(&src_pixelformat)))
    {
        IWICBitmapSource_AddRef(pISource);
        This->source = pISource;
    }
    else if (SUCCEEDED(hr))
    {
        BOOL gray = IsEqualGUID(&src_pixelformat, &GUID_WICPixelFormatBlackWhite) || IsEqualGUID(&src_pixelformat, &GUID_WICPixelFormat2bppGray)
                || IsEqualGUID(&src_pixelformat, &GUID_WICPixelFormat4bppGray);

        This->channels = gray ? 1 : 4;
        if (gray)
        {
            IWICBitmapSource *color;

            if (SUCCEEDED(hr = WICConvertBitmapSource(&GUID_WICPixelFormat32bppBGRA, pISource, &color)))
            {
                hr = WICConvertBitmapSource(&GUID_WICPixelFormat8bppGray, color, &This->source);
                IWICBitmapSource_Release(color);
            }
        }
        else hr = WICConvertBitmapSource(&GUID_WICPixelFormat32bppPBGRA, pISource, &This->source);
    }
    This->bpp = This->channels * 8;
    This->straight = mode != WICBitmapInterpolationModeNearestNeighbor && (IsEqualGUID(&src_pixelformat, &GUID_WICPixelFormat32bppBGRA)
            || IsEqualGUID(&src_pixelformat, &GUID_WICPixelFormat32bppRGBA));
    if (SUCCEEDED(hr)) hr = scaler_axis_init(&This->across, This->src_width, uiWidth, mode);
    if (SUCCEEDED(hr)) hr = scaler_axis_init(&This->down, This->src_height, uiHeight, mode);
    if (FAILED(hr) && This->source)
    {
        IWICBitmapSource_Release(This->source);
        This->source = NULL;
        scaler_axis_free(&This->across);
        scaler_axis_free(&This->down);
    }

end:
    LeaveCriticalSection(&This->lock);

    return hr;
}

static const IWICBitmapScalerVtbl BitmapScaler_Vtbl = {
    BitmapScaler_QueryInterface,
    BitmapScaler_AddRef,
    BitmapScaler_Release,
    BitmapScaler_GetSize,
    BitmapScaler_GetPixelFormat,
    BitmapScaler_GetResolution,
    BitmapScaler_CopyPalette,
    BitmapScaler_CopyPixels,
    BitmapScaler_Initialize
};

static HRESULT WINAPI IMILBitmapScaler_QueryInterface(IMILBitmapScaler *iface, REFIID iid,
    void **ppv)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    TRACE("(%p,%s,%p)\n", iface, debugstr_guid(iid), ppv);
    return IWICBitmapScaler_QueryInterface(&This->IWICBitmapScaler_iface, iid, ppv);
}

static ULONG WINAPI IMILBitmapScaler_AddRef(IMILBitmapScaler *iface)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    return IWICBitmapScaler_AddRef(&This->IWICBitmapScaler_iface);
}

static ULONG WINAPI IMILBitmapScaler_Release(IMILBitmapScaler *iface)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    return IWICBitmapScaler_Release(&This->IWICBitmapScaler_iface);
}

static HRESULT WINAPI IMILBitmapScaler_GetSize(IMILBitmapScaler *iface,
    UINT *width, UINT *height)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    TRACE("(%p,%p,%p)\n", iface, width, height);
    return IWICBitmapScaler_GetSize(&This->IWICBitmapScaler_iface, width, height);
}

static HRESULT WINAPI IMILBitmapScaler_GetPixelFormat(IMILBitmapScaler *iface,
    int *format)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    IMILBitmapSource *source;
    HRESULT hr;

    TRACE("(%p,%p)\n", iface, format);

    if (!format) return E_INVALIDARG;

    if (!This->source)
        return WINCODEC_ERR_NOTINITIALIZED;

    hr = IWICBitmapSource_QueryInterface(This->source, &IID_IMILBitmapSource, (void **)&source);
    if (hr == S_OK)
    {
        hr = source->lpVtbl->GetPixelFormat(source, format);
        source->lpVtbl->Release(source);
    }
    return hr;
}

static HRESULT WINAPI IMILBitmapScaler_GetResolution(IMILBitmapScaler *iface,
    double *dpix, double *dpiy)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    TRACE("(%p,%p,%p)\n", iface, dpix, dpiy);
    return IWICBitmapScaler_GetResolution(&This->IWICBitmapScaler_iface, dpix, dpiy);
}

static HRESULT WINAPI IMILBitmapScaler_CopyPalette(IMILBitmapScaler *iface,
    IWICPalette *palette)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);

    TRACE("(%p,%p)\n", iface, palette);

    if (!This->source)
        return WINCODEC_ERR_NOTINITIALIZED;

    return IWICBitmapScaler_CopyPalette(&This->IWICBitmapScaler_iface, palette);
}

static HRESULT WINAPI IMILBitmapScaler_CopyPixels(IMILBitmapScaler *iface,
    const WICRect *rc, UINT stride, UINT size, BYTE *buffer)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    TRACE("(%p,%p,%u,%u,%p)\n", iface, rc, stride, size, buffer);
    return IWICBitmapScaler_CopyPixels(&This->IWICBitmapScaler_iface, rc, stride, size, buffer);
}

static HRESULT WINAPI IMILBitmapScaler_unknown1(IMILBitmapScaler *iface, void **ppv)
{
    TRACE("(%p,%p)\n", iface, ppv);
    return E_NOINTERFACE;
}

static HRESULT WINAPI IMILBitmapScaler_Initialize(IMILBitmapScaler *iface,
    IMILBitmapSource *mil_source, UINT width, UINT height,
    WICBitmapInterpolationMode mode)
{
    BitmapScaler *This = impl_from_IMILBitmapScaler(iface);
    IWICBitmapSource *wic_source;
    HRESULT hr;

    TRACE("(%p,%p,%u,%u,%u)\n", iface, mil_source, width, height, mode);

    if (!mil_source) return E_INVALIDARG;

    hr = mil_source->lpVtbl->QueryInterface(mil_source, &IID_IWICBitmapSource, (void **)&wic_source);
    if (hr == S_OK)
    {
        hr = IWICBitmapScaler_Initialize(&This->IWICBitmapScaler_iface, wic_source, width, height, mode);
        IWICBitmapSource_Release(wic_source);
    }
    return hr;
}

static const IMILBitmapScalerVtbl IMILBitmapScaler_Vtbl = {
    IMILBitmapScaler_QueryInterface,
    IMILBitmapScaler_AddRef,
    IMILBitmapScaler_Release,
    IMILBitmapScaler_GetSize,
    IMILBitmapScaler_GetPixelFormat,
    IMILBitmapScaler_GetResolution,
    IMILBitmapScaler_CopyPalette,
    IMILBitmapScaler_CopyPixels,
    IMILBitmapScaler_unknown1,
    IMILBitmapScaler_Initialize
};

HRESULT BitmapScaler_Create(IWICBitmapScaler **scaler)
{
    BitmapScaler *This;

    This = calloc(1, sizeof(BitmapScaler));
    if (!This) return E_OUTOFMEMORY;

    This->IWICBitmapScaler_iface.lpVtbl = &BitmapScaler_Vtbl;
    This->IMILBitmapScaler_iface.lpVtbl = &IMILBitmapScaler_Vtbl;
    This->ref = 1;
    This->source = NULL;
    This->width = 0;
    This->height = 0;
    This->src_width = 0;
    This->src_height = 0;
    This->mode = 0;
    This->bpp = 0;
    InitializeCriticalSectionEx(&This->lock, 0, RTL_CRITICAL_SECTION_FLAG_FORCE_DEBUG_INFO);
    This->lock.DebugInfo->Spare[0] = (DWORD_PTR)(__FILE__ ": BitmapScaler.lock");

    *scaler = &This->IWICBitmapScaler_iface;

    return S_OK;
}
