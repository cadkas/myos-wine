/*
 * Any pixel format into any other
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

/* MyOS (0297): Windows converts every pixel format into every other one.  Whole numbers are sRGB, numbers with a point (and the "fixed
 * point" formats) are linear, grey is the brightness of the linear colours, a picture that is only alpha is white.  Measured on Windows 11 with
 * all pairs; build/apptest/apps/wicconv.cpp.  Inks are worked out without a colour profile. */

#include <stdarg.h>
#include <stdio.h>
#include <math.h>

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "objbase.h"

#include "wincodecs_private.h"



enum number { U8, U16, F32, F16, S13, S24, P555, P565, P5551, P101010, P1010102, PXR, RGBE, BITS, INK8, INK16 };

struct wic_any
{
    const GUID *guid;
    unsigned int bpp;
    enum number number;
    const char *order;          /* the channels one after the other; Y: grey, x: nothing */
    BOOL pre;                   /* multiplied by the alpha */
};

static const struct wic_any formats[] =
{
    {&GUID_WICPixelFormatBlackWhite,            1,   BITS,     "Y"},
    {&GUID_WICPixelFormat2bppGray,              2,   BITS,     "Y"},
    {&GUID_WICPixelFormat4bppGray,              4,   BITS,     "Y"},
    {&GUID_WICPixelFormat8bppGray,              8,   U8,       "Y"},
    {&GUID_WICPixelFormat8bppAlpha,             8,   U8,       "A"},
    {&GUID_WICPixelFormat16bppGray,             16,  U16,      "Y"},
    {&GUID_WICPixelFormat24bppBGR,              24,  U8,       "BGR"},
    {&GUID_WICPixelFormat24bppRGB,              24,  U8,       "RGB"},
    {&GUID_WICPixelFormat24bpp3Channels,        24,  U8,       "RGB"},
    {&GUID_WICPixelFormat32bppBGR,              32,  U8,       "BGRx"},
    {&GUID_WICPixelFormat32bppRGB,              32,  U8,       "RGBx"},
    {&GUID_WICPixelFormat32bppBGRA,             32,  U8,       "BGRA"},
    {&GUID_WICPixelFormat32bppRGBA,             32,  U8,       "RGBA"},
    {&GUID_WICPixelFormat32bppPBGRA,            32,  U8,       "BGRA", TRUE},
    {&GUID_WICPixelFormat32bppPRGBA,            32,  U8,       "RGBA", TRUE},
    {&GUID_WICPixelFormat48bppRGB,              48,  U16,      "RGB"},
    {&GUID_WICPixelFormat48bppBGR,              48,  U16,      "BGR"},
    {&GUID_WICPixelFormat48bpp3Channels,        48,  U16,      "RGB"},
    {&GUID_WICPixelFormat64bppRGB,              64,  U16,      "RGBx"},
    {&GUID_WICPixelFormat64bppRGBA,             64,  U16,      "RGBA"},
    {&GUID_WICPixelFormat64bppBGRA,             64,  U16,      "BGRA"},
    {&GUID_WICPixelFormat64bppPRGBA,            64,  U16,      "RGBA", TRUE},
    {&GUID_WICPixelFormat64bppPBGRA,            64,  U16,      "BGRA", TRUE},
    {&GUID_WICPixelFormat32bppGrayFloat,        32,  F32,      "Y"},
    {&GUID_WICPixelFormat96bppRGBFloat,         96,  F32,      "RGB"},
    {&GUID_WICPixelFormat128bppRGBAFloat,       128, F32,      "RGBA"},
    {&GUID_WICPixelFormat128bppPRGBAFloat,      128, F32,      "RGBA", TRUE},
    {&GUID_WICPixelFormat128bppRGBFloat,        128, F32,      "RGBx"},
    {&GUID_WICPixelFormat16bppGrayHalf,         16,  F16,      "Y"},
    {&GUID_WICPixelFormat48bppRGBHalf,          48,  F16,      "RGB"},
    {&GUID_WICPixelFormat64bppRGBAHalf,         64,  F16,      "RGBA"},
    {&GUID_WICPixelFormat64bppPRGBAHalf,        64,  F16,      "RGBA", TRUE},
    {&GUID_WICPixelFormat64bppRGBHalf,          64,  F16,      "RGBx"},
    {&GUID_WICPixelFormat16bppGrayFixedPoint,   16,  S13,      "Y"},
    {&GUID_WICPixelFormat48bppRGBFixedPoint,    48,  S13,      "RGB"},
    {&GUID_WICPixelFormat48bppBGRFixedPoint,    48,  S13,      "BGR"},
    {&GUID_WICPixelFormat64bppRGBAFixedPoint,   64,  S13,      "RGBA"},
    {&GUID_WICPixelFormat64bppBGRAFixedPoint,   64,  S13,      "BGRA"},
    {&GUID_WICPixelFormat64bppRGBFixedPoint,    64,  S13,      "RGBx"},
    {&GUID_WICPixelFormat32bppGrayFixedPoint,   32,  S24,      "Y"},
    {&GUID_WICPixelFormat96bppRGBFixedPoint,    96,  S24,      "RGB"},
    {&GUID_WICPixelFormat128bppRGBAFixedPoint,  128, S24,      "RGBA"},
    {&GUID_WICPixelFormat128bppRGBFixedPoint,   128, S24,      "RGBx"},
    {&GUID_WICPixelFormat16bppBGR555,           16,  P555,     "RGB"},
    {&GUID_WICPixelFormat16bppBGR565,           16,  P565,     "RGB"},
    {&GUID_WICPixelFormat16bppBGRA5551,         16,  P5551,    "RGBA"},
    {&GUID_WICPixelFormat32bppBGR101010,        32,  P101010,  "RGB"},
    {&GUID_WICPixelFormat32bppRGBA1010102,      32,  P1010102, "RGBA"},
    {&GUID_WICPixelFormat32bppR10G10B10A2,      32,  P1010102, "RGBA"},
    {&GUID_WICPixelFormat32bppRGBA1010102XR,    32,  PXR,      "RGBA"},
    {&GUID_WICPixelFormat32bppRGBE,             32,  RGBE,     "RGB"},
    {&GUID_WICPixelFormat32bppCMYK,             32,  INK8,     "RGB"},
    {&GUID_WICPixelFormat32bpp4Channels,        32,  INK8,     "RGB"},
    {&GUID_WICPixelFormat40bppCMYKAlpha,        40,  INK8,     "RGBA"},
    {&GUID_WICPixelFormat64bppCMYK,             64,  INK16,    "RGB"},
    {&GUID_WICPixelFormat64bpp4Channels,        64,  INK16,    "RGB"},
    {&GUID_WICPixelFormat80bppCMYKAlpha,        80,  INK16,    "RGBA"},
};

const struct wic_any *wic_any_get(const GUID *guid)
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(formats); ++i)
        if (IsEqualGUID(formats[i].guid, guid)) return &formats[i];
    return NULL;
}

/* the ways of converter.c are quick and right between these */
static BOOL is_plain(const struct wic_any *a)
{
    return a->number == U8 && a->order[0] != 'A' && a->bpp >= 24;
}

BOOL wic_any_can(const struct wic_any *src, const struct wic_any *dst)
{
    return src && dst && !IsEqualGUID(dst->guid, &GUID_WICPixelFormat32bppR10G10B10A2);
}

BOOL wic_any_is_better(const struct wic_any *src, const struct wic_any *dst)
{
    if (src && dst && src->pre && !dst->pre && !strchr(dst->order, 'A')) return wic_any_can(src, dst);      /* the functions of converter.c forget that the colours are multiplied */
    return wic_any_can(src, dst) && src != dst && !((is_plain(src) || src->bpp == 8) && is_plain(dst));
}

static BOOL is_linear(const struct wic_any *a)
{
    return a->number == F32 || a->number == F16 || a->number == S13 || a->number == S24 || a->number == RGBE;
}

static float to_linear(float v)
{
    float f = fabsf(v);

    f = f <= 0.04045f ? f / 12.92f : powf((f + 0.055f) / 1.055f, 2.4f);
    return v < 0.0f ? -f : f;
}

static float to_srgb(float v)
{
    v = max(0.0f, min(1.0f, v));
    return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

/* 8 bits both ways without powf() */
static float linear_of[256], edge_of[256];
static BYTE guess_of[4097];

static BOOL WINAPI make_tables(INIT_ONCE *once, void *param, void **context)
{
    unsigned int i, k = 0;

    for (i = 0; i < 256; ++i)
    {
        linear_of[i] = to_linear(i / 255.0f);
        edge_of[i] = i < 255 ? to_linear((i + 0.484f) / 255.0f) : 2.0f;         /* (Windows goes up a little before the middle: MyOS, wicgray.cpp) */
    }
    for (i = 0; i <= 4096; ++i)
    {
        while (edge_of[k] <= i / 4096.0f) ++k;
        guess_of[i] = k;
    }
    return TRUE;
}

static BYTE linear_to_byte(float v)
{
    unsigned int k;

    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    k = guess_of[(int)(v * 4096.0f)];
    while (edge_of[k] <= v) ++k;
    return k;
}

static float half_to_float(USHORT h)
{
    int e = h >> 10 & 31;
    float f = h & 1023;

    f = e == 31 ? (f ? NAN : INFINITY) : e ? ldexpf(f + 1024.0f, e - 25) : ldexpf(f, -24);
    return h & 0x8000 ? -f : f;
}

static USHORT float_to_half(float f)
{
    USHORT sign = f < 0.0f ? 0x8000 : 0;
    int e;

    if (f != f) return 0x7e00;
    f = fabsf(f);
    if (f >= 65520.0f) return sign | 0x7c00;
    if (f < ldexpf(1.0f, -14)) return sign | (USHORT)(ldexpf(f, 24) + 0.5f);
    f = frexpf(f, &e);                          /* 0.5 .. 1 */
    return sign | (USHORT)(((e + 14) << 10) + (int)(ldexpf(f, 11) + 0.5f) - 1024);
}

static int whole(float v, int most)
{
    return v > 0.0f ? v < 1.0f ? (int)(v * most + 0.5f) : most : 0;
}

/* one line as red, green, blue, alpha; grey is in all three */
static void load(const struct wic_any *a, const BYTE *src, int width, float *line)
{
    static const signed char place[128] = {['R'] = 0, ['G'] = 1, ['B'] = 2, ['A'] = 3, ['Y'] = 4, ['x'] = 5};
    int channels = strlen(a->order), x, i, at[4];
    float *p = line, v, k;
    UINT32 u;

    for (i = 0; i < channels; ++i) at[i] = place[(int)a->order[i]];
    for (x = 0; x < width; ++x, p += 4)
    {
        p[0] = p[1] = p[2] = p[3] = 1.0f;
        switch (a->number)
        {
        case U8: case U16: case F32: case F16: case S13: case S24:
            for (i = 0; i < channels; ++i)
            {
                switch (a->number)
                {
                case U8:  v = src[x * channels + i] / 255.0f; break;
                case U16: v = ((const USHORT *)src)[x * channels + i] / 65535.0f; break;
                case F16: v = half_to_float(((const USHORT *)src)[x * channels + i]); break;
                case S13: v = ((const SHORT *)src)[x * channels + i] / 8192.0f; break;
                case S24: v = ((const INT32 *)src)[x * channels + i] / 16777216.0f; break;
                default:  v = ((const float *)src)[x * channels + i]; break;
                }
                if (at[i] < 4) p[at[i]] = v;
                else if (at[i] == 4) p[0] = p[1] = p[2] = v;
            }
            break;
        case BITS:
            u = src[x * a->bpp / 8] >> (8 - a->bpp - x * a->bpp % 8) & ((1 << a->bpp) - 1);
            p[0] = p[1] = p[2] = (float)u / ((1 << a->bpp) - 1);
            break;
        case P565:
            u = ((const USHORT *)src)[x];
            p[0] = (u >> 11) / 31.0f;
            p[1] = (u >> 5 & 63) / 63.0f;
            p[2] = (u & 31) / 31.0f;
            break;
        case P555: case P5551:
            u = ((const USHORT *)src)[x];
            p[0] = (u >> 10 & 31) / 31.0f;
            p[1] = (u >> 5 & 31) / 31.0f;
            p[2] = (u & 31) / 31.0f;
            if (a->number == P5551) p[3] = u >> 15;
            break;
        case P101010:
            u = ((const UINT32 *)src)[x];
            p[0] = (u >> 20 & 1023) / 1023.0f;
            p[1] = (u >> 10 & 1023) / 1023.0f;
            p[2] = (u & 1023) / 1023.0f;
            break;
        case P1010102: case PXR:
            u = ((const UINT32 *)src)[x];
            for (i = 0; i < 3; ++i)
            {
                v = u >> (i * 10) & 1023;
                p[i] = a->number == PXR ? (v - 384.0f) / 510.0f : v / 1023.0f;
            }
            p[3] = (u >> 30) / 3.0f;
            break;
        case RGBE:
            for (i = 0; i < 3; ++i) p[i] = src[x * 4 + 3] ? ldexpf(src[x * 4 + i], src[x * 4 + 3] - 136) : 0.0f;
            break;
        case INK8: case INK16:
            i = a->bpp / (a->number == INK8 ? 8 : 16);          /* numbers for one dot */
            for (k = 0.0f, channels = i; channels--; )
            {
                v = a->number == INK8 ? src[x * i + channels] / 255.0f : ((const USHORT *)src)[x * i + channels] / 65535.0f;
                if (channels == 4) p[3] = v;
                else if (channels == 3) k = v;
                else p[channels] = (1.0f - v) * (1.0f - k);
            }
            break;
        }
    }
}

static void store(const struct wic_any *a, const float *line, int width, BYTE *dst)
{
    static const signed char place[128] = {['R'] = 0, ['G'] = 1, ['B'] = 2, ['A'] = 3, ['Y'] = 0};
    int channels = strlen(a->order), x, i, e, n;
    const float *p = line;
    float v, k;
    UINT32 u;

    if (a->number == BITS)
    {
        memset(dst, 0, width * a->bpp / 8);
        if (width * a->bpp % 8) dst[width * a->bpp / 8] &= 0xff >> width * a->bpp % 8;      /* nobody touches what lies behind the line */
    }
    for (x = 0; x < width; ++x, p += 4)
    {
        switch (a->number)
        {
        case U8: case U16: case F32: case F16: case S13: case S24:
            for (i = 0; i < channels; ++i)
            {
                v = a->order[i] == 'x' ? 1.0f : p[place[(int)a->order[i]]];
                switch (a->number)
                {
                case U8:  dst[x * channels + i] = whole(v, 255); break;
                case U16: ((USHORT *)dst)[x * channels + i] = whole(v, 65535); break;
                case F16: ((USHORT *)dst)[x * channels + i] = float_to_half(v); break;
                case S13: ((SHORT *)dst)[x * channels + i] = floorf(max(-4.0f, min(3.99987f, v)) * 8192.0f + 0.5f); break;
                case S24: ((INT32 *)dst)[x * channels + i] = floor(max(-128.0f, min(127.9999f, v)) * 16777216.0 + 0.5); break;
                default:  ((float *)dst)[x * channels + i] = v; break;
                }
            }
            break;
        case BITS:
            /* 16 tones are the upper bits of 256, 4 and 2 are the nearest ones */
            dst[x * a->bpp / 8] |= (a->bpp == 4 ? whole(p[0], 255) >> 4 : whole(p[0], (1 << a->bpp) - 1)) << (8 - a->bpp - x * a->bpp % 8);
            break;
        case P565:
            ((USHORT *)dst)[x] = whole(p[0], 31) << 11 | whole(p[1], 63) << 5 | whole(p[2], 31);
            break;
        case P555: case P5551:
            ((USHORT *)dst)[x] = whole(p[0], 31) << 10 | whole(p[1], 31) << 5 | whole(p[2], 31)
                    | (a->number == P5551 && p[3] >= 0.5f ? 0x8000 : 0);
            break;
        case P101010:
            ((UINT32 *)dst)[x] = whole(p[0], 1023) << 20 | whole(p[1], 1023) << 10 | whole(p[2], 1023);
            break;
        case P1010102: case PXR:
            for (i = 0, u = (UINT32)whole(p[3], 3) << 30; i < 3; ++i)
                u |= (UINT32)(a->number == PXR ? (int)max(0.0f, min(1023.0f, p[i] * 510.0f + 384.5f)) : whole(p[i], 1023)) << (i * 10);
            ((UINT32 *)dst)[x] = u;
            break;
        case RGBE:
            v = max(p[0], max(p[1], p[2]));
            if (v < 1e-32f)
            {
                memset(&dst[x * 4], 0, 4);
                break;
            }
            v = frexpf(v, &e) * 256.0f / v;
            for (i = 0; i < 3; ++i) dst[x * 4 + i] = max(0.0f, min(255.0f, p[i] * v));
            dst[x * 4 + 3] = e + 128;
            break;
        case INK8: case INK16:
            n = a->bpp / (a->number == INK8 ? 8 : 16);
            k = 1.0f - max(p[0], max(p[1], p[2]));
            for (i = 0; i < n; ++i)
            {
                v = i == 4 ? p[3] : i == 3 ? k : k < 1.0f ? (1.0f - p[i] - k) / (1.0f - k) : 0.0f;
                if (a->number == INK8) dst[x * n + i] = whole(v, 255);
                else ((USHORT *)dst)[x * n + i] = whole(v, 65535);
            }
            break;
        }
    }
}

static void convert(const struct wic_any *src, const struct wic_any *dst, int width, const BYTE *from, float *line, BYTE *to)
{
    BOOL linear = is_linear(src), want = is_linear(dst), grey = src->order[0] == 'Y', brightness = dst->order[0] == 'Y' && !grey,
            pre = src->pre, bytes;
    int x, i, count = width * 4;
    float *p;

    load(src, from, width, line);
    if (dst->order[0] == 'A')
    {
        store(dst, line, width, to);
        return;
    }
    /* colours that stay as they are may stay multiplied as well */
    if (pre && !(dst->pre && linear == want && !brightness))
    {
        for (p = line; p < line + count; p += 4)
        {
            float f = p[3] ? 1.0f / p[3] : 0.0f;

            for (i = 0; i < 3; ++i) p[i] *= f;
            if (src->number == U8) for (i = 0; i < 3; ++i) p[i] = p[i] < 1.0f ? floorf(p[i] * 255.0f + 0.002f) / 255.0f : 1.0f;     /* whole numbers, never up */
        }
        pre = FALSE;
    }
    if (!linear && (want || brightness))
    {
        for (p = line; p < line + count; p += 4)
        {
            if (src->number == U8) for (i = 0; i < 3; ++i) p[i] = linear_of[(int)(p[i] * 255.0f + 0.5f)];
            else for (i = 0; i < 3; ++i) p[i] = to_linear(p[i]);
        }
        linear = TRUE;
    }
    if (brightness)
        for (p = line; p < line + count; p += 4) p[0] = p[1] = p[2] = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
    bytes = linear && !want && (dst->number == U8 || dst->number == BITS) && !dst->pre;
    if (bytes)          /* straight into the 8 bits */
    {
        for (p = line; p < line + count; p += 4)
            for (i = 0; i < 3; ++i) p[i] = linear_to_byte(p[i]) / 255.0f;
    }
    else if (linear && !want)
    {
        for (p = line; p < line + count; p += 4)
            for (i = 0; i < 3; ++i) p[i] = to_srgb(p[i]);
    }
    if (dst->pre && !pre)
        for (x = 0, p = line; x < width; ++x, p += 4)
            for (i = 0; i < 3; ++i) p[i] *= p[3];
    store(dst, line, width, to);
}

HRESULT wic_any_copy(IWICBitmapSource *source, const struct wic_any *src, const struct wic_any *dst, const WICRect *prc,
        UINT stride, UINT size, BYTE *buffer)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    UINT pitch = (prc->Width * src->bpp + 7) / 8, need = (prc->Width * dst->bpp + 7) / 8, lines, y, k;
    WICRect rc = *prc;
    HRESULT hr = S_OK;
    float *line;
    BYTE *from;

    if (prc->Width < 0 || prc->Height < 0) return E_INVALIDARG;
    if (!prc->Width || !prc->Height) return S_OK;
    if (stride < need) return E_INVALIDARG;
    if ((UINT64)stride * (prc->Height - 1) + need > size) return WINCODEC_ERR_INSUFFICIENTBUFFER;
    InitOnceExecuteOnce(&once, make_tables, NULL, NULL);

    pitch = (pitch + 3) & ~3u;
    lines = max(1, min(65536 / pitch, (UINT)prc->Height));      /* some lines at once: the source may have to be unpacked for each call */
    line = malloc((size_t)prc->Width * 4 * sizeof(*line));
    from = malloc((size_t)pitch * lines);
    if (!line || !from) hr = E_OUTOFMEMORY;
    for (y = 0; y < prc->Height && SUCCEEDED(hr); y += lines)
    {
        rc.Y = prc->Y + y;
        rc.Height = min(lines, prc->Height - y);
        if (FAILED(hr = IWICBitmapSource_CopyPixels(source, &rc, pitch, pitch * rc.Height, from))) break;
        for (k = 0; k < rc.Height; ++k)
            convert(src, dst, prc->Width, from + (size_t)k * pitch, line, buffer + (size_t)(y + k) * stride);
    }
    free(line);
    free(from);
    return hr;
}

const GUID *wic_any_guid(const struct wic_any *a)
{
    return a->guid;
}

/* What the registry does not tell about a format: names and numbers of Windows 11. */
void wic_any_describe(const struct wic_any *a, UINT *bpp, UINT *channels, BOOL *transparent,
        WICPixelFormatNumericRepresentation *numbers, WCHAR name[64])
{
    static const struct { const GUID *guid; const WCHAR *name; } special[] =
    {
        {&GUID_WICPixelFormatBlackWhite,         L"Black and White"},
        {&GUID_WICPixelFormat24bpp3Channels,     L"24bpp 3 Channels"},
        {&GUID_WICPixelFormat48bpp3Channels,     L"48bpp 3 Channels"},
        {&GUID_WICPixelFormat32bpp4Channels,     L"32bpp 4 Channels"},
        {&GUID_WICPixelFormat64bpp4Channels,     L"64bpp 4 Channels"},
        {&GUID_WICPixelFormat16bppBGR555,        L"16bpp BGR555"},
        {&GUID_WICPixelFormat16bppBGR565,        L"16bpp BGR565"},
        {&GUID_WICPixelFormat16bppBGRA5551,      L"16bpp BGRA5551"},
        {&GUID_WICPixelFormat32bppBGR101010,     L"32bpp BGR101010"},
        {&GUID_WICPixelFormat32bppRGBA1010102,   L"32bpp RGBA1010102"},
        {&GUID_WICPixelFormat32bppR10G10B10A2,   L"32bpp R10G10B10A2"},
        {&GUID_WICPixelFormat32bppRGBA1010102XR, L"32bpp RGBA1010102 Extended Range"},
        {&GUID_WICPixelFormat32bppRGBE,          L"32bpp RGBE"},
        {&GUID_WICPixelFormat32bppCMYK,          L"32bpp CMYK"},
        {&GUID_WICPixelFormat64bppCMYK,          L"64bpp CMYK"},
        {&GUID_WICPixelFormat40bppCMYKAlpha,     L"40bpp CMYK with Alpha"},
        {&GUID_WICPixelFormat80bppCMYKAlpha,     L"80bpp CMYK with Alpha"},
    };
    const WCHAR *end = L"";
    WCHAR order[8];
    unsigned int i;

    *bpp = a->bpp;
    *transparent = strchr(a->order, 'A') != NULL;
    *channels = strchr(a->order, 'x') ? 3 : strlen(a->order);
    if (a->number == INK8 || a->number == INK16) *channels = *transparent ? 5 : 4;
    *numbers = WICPixelFormatNumericRepresentationUnsignedInteger;
    if (a->number == S13 || a->number == S24 || a->number == PXR) *numbers = WICPixelFormatNumericRepresentationFixed;
    else if (a->number == F32 || a->number == F16) *numbers = WICPixelFormatNumericRepresentationFloat;

    for (i = 0; i < ARRAY_SIZE(special); ++i)
    {
        if (!IsEqualGUID(special[i].guid, a->guid)) continue;
        lstrcpyW(name, special[i].name);
        return;
    }
    if (*channels == 1) lstrcpyW(order, a->order[0] == 'A' ? L"Alpha" : L"Gray");
    else
    {
        for (i = 0; i < *channels; ++i) order[i + a->pre] = a->order[i];
        if (a->pre) order[0] = 'p';
        order[*channels + a->pre] = 0;
    }
    if (a->number == F32) end = L" float";
    else if (a->number == F16) end = L" half";
    else if (*numbers == WICPixelFormatNumericRepresentationFixed) end = L" fixed";
    swprintf(name, 64, L"%ubpp %s%s", a->bpp, order, end);
}

/* the bits of one channel in a dot; returns the bytes a dot has */
UINT wic_any_mask(const struct wic_any *a, UINT channel, BYTE mask[16])
{
    static const UINT32 packed[][4] =
    {
        {0x001f, 0x03e0, 0x7c00, 0x8000},
        {0x001f, 0x07e0, 0xf800},
        {0x001f, 0x03e0, 0x7c00, 0x8000},
        {0x000003ff, 0x000ffc00, 0x3ff00000},
        {0x000003ff, 0x000ffc00, 0x3ff00000, 0xc0000000},
        {0x000003ff, 0x000ffc00, 0x3ff00000, 0xc0000000},
        {0xff0000ff, 0xff00ff00, 0xffff0000},
    };
    unsigned int bits;

    memset(mask, 0, 16);
    if (a->number >= P555 && a->number <= RGBE)
    {
        memcpy(mask, &packed[a->number - P555][channel], 4);
        return a->bpp / 8;
    }
    if (a->bpp < 8)
    {
        mask[0] = (1 << a->bpp) - 1;
        return 1;
    }
    bits = a->number == U8 || a->number == INK8 ? 1 : a->number == F32 || a->number == S24 ? 4 : 2;
    memset(mask + channel * bits, 0xff, bits);
    return a->bpp / 8;
}
