/*
 * Pictures of the built-in effects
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

/* MyOS (0264): the graph of effects is worked out by the processor, only as far as it is seen.  Microsoft's composition engine
 * makes the shadows of all WinUI programs with two of them, once for each kind of shadow. */

#include "d2d1_private.h"
#include "d2d1effects_2.h"
#include "wincodec.h"
#include "effect_more.h"

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

#define MAX_DEPTH 32

/* red, green, blue, alpha, multiplied by the alpha; everything outside is transparent */
struct d2d_picture
{
    int left, top, right, bottom;
    float *pixels;
};

struct d2d_effect_draw
{
    struct d2d_device_context *context;
    float scale;                        /* pixels in a unit */
    unsigned int depth;
};

static HRESULT d2d_draw_image(struct d2d_effect_draw *draw, ID2D1Image *image, const RECT *need, struct d2d_picture *out);
static HRESULT d2d_input_rect(struct d2d_effect_draw *draw, struct d2d_effect *effect, unsigned int index, RECT *r);

static HRESULT d2d_picture_init(struct d2d_picture *p, const RECT *r)
{
    p->left = r->left;
    p->top = r->top;
    p->right = max(r->left, r->right);
    p->bottom = max(r->top, r->bottom);
    if ((UINT64)(p->right - p->left) * (p->bottom - p->top) > 1u << 26)
    {
        WARN("A picture of %d x %d.\n", p->right - p->left, p->bottom - p->top);
        p->pixels = NULL;
        return D2DERR_MAX_TEXTURE_SIZE_EXCEEDED;
    }
    if (!(p->pixels = calloc((size_t)(p->right - p->left) * (p->bottom - p->top) + 1, 4 * sizeof(float))))
        return E_OUTOFMEMORY;
    return S_OK;
}

static void d2d_picture_free(struct d2d_picture *p)
{
    free(p->pixels);
    p->pixels = NULL;
}

static float *d2d_picture_at(const struct d2d_picture *p, int x, int y)
{
    static float nothing[4];

    if (x < p->left || x >= p->right || y < p->top || y >= p->bottom)
    {
        memset(nothing, 0, sizeof(nothing));
        return nothing;
    }
    return p->pixels + ((size_t)(y - p->top) * (p->right - p->left) + (x - p->left)) * 4;
}

static size_t d2d_picture_count(const struct d2d_picture *p)
{
    return (size_t)(p->right - p->left) * (p->bottom - p->top);
}

static HRESULT d2d_effect_value(struct d2d_effect *effect, UINT32 index, void *value, UINT32 size)
{
    return ID2D1Effect_GetValue(&effect->ID2D1Effect_iface, index, D2D1_PROPERTY_TYPE_UNKNOWN, value, size);
}

/* a rectangle of numbers that may be endless as whole pixels */
static void d2d_rect_to_pixels(RECT *r, const D2D1_RECT_F *f)
{
    static const float far_away = 16777216.0f;

    r->left = floorf(max(-far_away, min(far_away, f->left)) + 0.001f);
    r->top = floorf(max(-far_away, min(far_away, f->top)) + 0.001f);
    r->right = ceilf(max(-far_away, min(far_away, f->right)) - 0.001f);
    r->bottom = ceilf(max(-far_away, min(far_away, f->bottom)) - 0.001f);
}

static void d2d_transform_box(const D2D1_MATRIX_3X2_F *m, const D2D1_RECT_F *r, D2D1_RECT_F *box)
{
    D2D1_POINT_2F p;
    unsigned int i;

    for (i = 0; i < 4; ++i)
    {
        d2d_point_transform(&p, m, i & 1 ? r->right : r->left, i & 2 ? r->bottom : r->top);
        if (!i)
        {
            box->left = box->right = p.x;
            box->top = box->bottom = p.y;
        }
        else
        {
            d2d_rect_expand(box, &p);
        }
    }
}

/* one line of a bitmap: red, green, blue, alpha */
static void d2d_convert_line(const struct d2d_bitmap *bitmap, const BYTE *src, int width, float *dst)
{
    const float f = 1.0f / 255.0f;
    int x, i;

    switch (bitmap->format.format)
    {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            for (x = 0; x < width; ++x)
            {
                dst[x * 4] = src[x * 4 + 2] * f;
                dst[x * 4 + 1] = src[x * 4 + 1] * f;
                dst[x * 4 + 2] = src[x * 4] * f;
                dst[x * 4 + 3] = src[x * 4 + 3] * f;
            }
            break;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            for (x = 0; x < width * 4; ++x)
                dst[x] = src[x] * f;
            break;
        case DXGI_FORMAT_A8_UNORM:
            memset(dst, 0, (size_t)width * 4 * sizeof(*dst));
            for (x = 0; x < width; ++x)
                dst[x * 4 + 3] = src[x] * f;
            break;
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8G8_UNORM:                        /* MyOS (0289) */
            for (x = 0; x < width; ++x, dst += 4)
            {
                BOOL two = bitmap->format.format == DXGI_FORMAT_R8G8_UNORM;

                dst[0] = src[two ? x * 2 : x] * f;
                dst[1] = two ? src[x * 2 + 1] * f : 0.0f;
                dst[2] = 0.0f;
                dst[3] = 1.0f;
            }
            return;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            for (x = 0; x < width; ++x)
            {
                UINT32 u = ((const UINT32 *)src)[x];

                dst[x * 4] = (u & 1023) / 1023.0f;
                dst[x * 4 + 1] = (u >> 10 & 1023) / 1023.0f;
                dst[x * 4 + 2] = (u >> 20 & 1023) / 1023.0f;
                dst[x * 4 + 3] = (u >> 30) / 3.0f;
            }
            break;
        case DXGI_FORMAT_R16G16B16A16_UNORM:
            for (x = 0; x < width * 4; ++x)
                dst[x] = ((const UINT16 *)src)[x] / 65535.0f;
            break;
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
            memcpy(dst, src, (size_t)width * 16);
            break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            for (x = 0; x < width * 4; ++x)
            {
                UINT16 h = ((const UINT16 *)src)[x];
                int e = h >> 10 & 31;
                float m = h & 1023;

                m = e ? ldexpf(1024.0f + m, e - 25) : ldexpf(m, -24);
                dst[x] = h & 0x8000 ? -m : m;
            }
            break;
        default:
            memset(dst, 0, (size_t)width * 4 * sizeof(*dst));
            break;
    }
    if (bitmap->format.alphaMode == D2D1_ALPHA_MODE_IGNORE || bitmap->format.format == DXGI_FORMAT_B8G8R8X8_UNORM
            || bitmap->format.format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB)
    {
        for (x = 0; x < width; ++x)
            dst[x * 4 + 3] = 1.0f;
    }
    else if (bitmap->format.alphaMode == D2D1_ALPHA_MODE_STRAIGHT)
    {
        for (x = 0; x < width; ++x)
            for (i = 0; i < 3; ++i)
                dst[x * 4 + i] *= dst[x * 4 + 3];
    }
}

/* one part of a bitmap where the processor can read it */
struct d2d_bitmap_view
{
    ID3D11DeviceContext *context;
    ID3D11Texture2D *staging;
    D3D11_MAPPED_SUBRESOURCE map;
};

static void d2d_bitmap_view_close(struct d2d_bitmap_view *view)
{
    if (view->map.pData)
        ID3D11DeviceContext_Unmap(view->context, (ID3D11Resource *)view->staging, 0);
    if (view->context)
        ID3D11DeviceContext_Release(view->context);
    if (view->staging)
        ID3D11Texture2D_Release(view->staging);
}

static HRESULT d2d_bitmap_view_open(struct d2d_effect_draw *draw, struct d2d_bitmap *bitmap, const RECT *r,
        struct d2d_bitmap_view *view)
{
    ID3D11Device1 *device = draw->context->d3d_device;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_BOX box;
    HRESULT hr;

    memset(view, 0, sizeof(*view));
    memset(&desc, 0, sizeof(desc));
    desc.Width = r->right - r->left;
    desc.Height = r->bottom - r->top;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = bitmap->format.format;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr = ID3D11Device1_CreateTexture2D(device, &desc, NULL, &view->staging)))
        return hr;
    ID3D11Device1_GetImmediateContext(device, &view->context);
    box.left = r->left;
    box.top = r->top;
    box.right = r->right;
    box.bottom = r->bottom;
    box.front = 0;
    box.back = 1;
    ID3D11DeviceContext_CopySubresourceRegion(view->context, (ID3D11Resource *)view->staging, 0, 0, 0, 0, bitmap->resource, 0, &box);
    if (FAILED(hr = ID3D11DeviceContext_Map(view->context, (ID3D11Resource *)view->staging, 0, D3D11_MAP_READ, 0, &view->map)))
    {
        view->map.pData = NULL;
        d2d_bitmap_view_close(view);
    }
    return hr;
}

static HRESULT d2d_draw_bitmap(struct d2d_effect_draw *draw, struct d2d_bitmap *bitmap, const RECT *need,
        struct d2d_picture *out)
{
    RECT r = {0, 0, bitmap->pixel_size.width, bitmap->pixel_size.height};
    struct d2d_bitmap_view view;
    int y, width, height;
    HRESULT hr;

    IntersectRect(&r, &r, need);
    if (FAILED(hr = d2d_picture_init(out, &r)))
        return hr;
    if (!(width = out->right - out->left) || !(height = out->bottom - out->top))
        return S_OK;
    if (FAILED(hr = d2d_bitmap_view_open(draw, bitmap, &r, &view)))
        return hr;
    for (y = 0; y < height; ++y)
        d2d_convert_line(bitmap, (const BYTE *)view.map.pData + (size_t)y * view.map.RowPitch, width,
                out->pixels + (size_t)y * width * 4);
    d2d_bitmap_view_close(&view);
    return S_OK;
}

/* a command list is drawn into a bitmap of its own first */
static HRESULT d2d_draw_command_list(struct d2d_effect_draw *draw, struct d2d_command_list *command_list, const RECT *need,
        struct d2d_picture *out)
{
    D2D1_MATRIX_3X2_F world = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}}, old;
    struct d2d_device_context *context = draw->context;
    ID2D1DeviceContext6 *iface = &context->ID2D1DeviceContext6_iface;
    static const D2D1_COLOR_F clear;
    D2D1_BITMAP_PROPERTIES1 desc;
    struct d2d_bitmap *bitmap;
    D2D1_RECT_F bounds;
    ID2D1Image *target;
    D2D1_SIZE_U size;
    float dpi_x, dpi_y;
    HRESULT hr;
    RECT r;

    world._11 = world._22 = draw->scale;
    if (FAILED(hr = d2d_command_list_get_bounds(command_list, context, &world, &bounds)))
        return hr;
    d2d_rect_to_pixels(&r, &bounds);
    if (bounds.left > bounds.right || !IntersectRect(&r, &r, need))
        SetRectEmpty(&r);
    if (IsRectEmpty(&r))
        return d2d_picture_init(out, &r);

    size.width = r.right - r.left;
    size.height = r.bottom - r.top;
    memset(&desc, 0, sizeof(desc));
    desc.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    desc.dpiX = desc.dpiY = 96.0f;
    desc.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
    if (FAILED(hr = d2d_bitmap_create(context, size, NULL, 0, &desc, &bitmap)))
        return hr;

    ID2D1DeviceContext6_GetTarget(iface, &target);
    old = context->drawing_state.transform;
    dpi_x = context->dots_x;
    dpi_y = context->dots_y;
    ID2D1DeviceContext6_SetTarget(iface, (ID2D1Image *)&bitmap->ID2D1Bitmap1_iface);
    context->dots_x = context->dots_y = 96.0f;
    d2d_device_context_update_dots(context);
    ID2D1DeviceContext6_Clear(iface, &clear);
    world._31 = -r.left;
    world._32 = -r.top;
    context->drawing_state.transform = world;
    ID2D1DeviceContext6_DrawImage(iface, (ID2D1Image *)&command_list->ID2D1CommandList_iface, NULL, NULL,
            D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    context->drawing_state.transform = old;
    ID2D1DeviceContext6_SetTarget(iface, target);
    context->dots_x = dpi_x;
    context->dots_y = dpi_y;
    d2d_device_context_update_dots(context);
    if (target)
        ID2D1Image_Release(target);

    if (SUCCEEDED(hr = context->error.code))
    {
        RECT whole = {0, 0, size.width, size.height};

        if (SUCCEEDED(hr = d2d_draw_bitmap(draw, bitmap, &whole, out)))
        {
            out->left += r.left;
            out->right += r.left;
            out->top += r.top;
            out->bottom += r.top;
        }
    }
    ID2D1Bitmap1_Release(&bitmap->ID2D1Bitmap1_iface);
    return hr;
}

static HRESULT d2d_draw_input(struct d2d_effect_draw *draw, struct d2d_effect *effect, unsigned int index, const RECT *need,
        struct d2d_picture *out)
{
    ID2D1Image *image;
    HRESULT hr;

    memset(out, 0, sizeof(*out));
    ID2D1Effect_GetInput(&effect->ID2D1Effect_iface, index, &image);
    if (!image)
        return D2DERR_INVALID_GRAPH_CONFIGURATION;
    hr = d2d_draw_image(draw, image, need, out);
    ID2D1Image_Release(image);
    return hr;
}

/* The pixels Windows looks at on each side; it reaches 3 for 1.5 and 5 for 2, and about three times the deviation above. */
static int d2d_blur_get_radius(float deviation)
{
    return deviation <= 2.0f ? deviation * 2.25f + 0.5f : ceilf(deviation * 3.0f);
}

/* COUNT numbers with STEP floats between them, the same for CHANNELS neighbours */
static void d2d_blur_line(const float *kernel, int radius, const float *src, float *dst, int count, size_t step,
        unsigned int channels, BOOL hard, float *line)
{
    int i, k;
    unsigned int c;

    /* The line with its surroundings: transparent, or its first and last pixel again and again. */
    memset(line, 0, (count + 2 * radius) * channels * sizeof(*line));
    for (i = 0; i < count; ++i)
        for (c = 0; c < channels; ++c)
            line[(i + radius) * channels + c] = src[i * step + c];
    if (hard)
    {
        for (i = 0; i < radius; ++i)
        {
            for (c = 0; c < channels; ++c)
            {
                line[i * channels + c] = line[radius * channels + c];
                line[(count + radius + i) * channels + c] = line[(count + radius - 1) * channels + c];
            }
        }
    }
    for (i = 0; i < count; ++i)
    {
        const float *l = &line[i * channels];
        float sum[4] = {0.0f};

        for (k = 0; k <= 2 * radius; ++k, l += channels)
            for (c = 0; c < channels; ++c)
                sum[c] += l[c] * kernel[k];
        for (c = 0; c < channels; ++c)
            dst[i * step + c] = sum[c];
    }
}

/* blurs in place; WHICH: 1 = along the lines, 2 = across them */
static HRESULT d2d_blur_picture(struct d2d_picture *p, float deviation, unsigned int which, BOOL hard, BOOL alpha_only)
{
    int width = p->right - p->left, height = p->bottom - p->top, radius = d2d_blur_get_radius(deviation), i;
    unsigned int first = alpha_only ? 3 : 0, channels = alpha_only ? 1 : 4;
    float *kernel, *line, sum = 0.0f;

    if (!radius || !width || !height)
        return S_OK;
    if (!(kernel = malloc((2 * radius + 1) * sizeof(*kernel))))
        return E_OUTOFMEMORY;
    if (!(line = malloc(((size_t)max(width, height) + 2 * radius) * channels * sizeof(*line))))
    {
        free(kernel);
        return E_OUTOFMEMORY;
    }
    for (i = -radius; i <= radius; ++i)
        sum += kernel[i + radius] = expf(-(float)i * i / (2.0f * deviation * deviation));
    for (i = 0; i <= 2 * radius; ++i)
        kernel[i] /= sum;

    if (which & 1)
        for (i = 0; i < height; ++i)
            d2d_blur_line(kernel, radius, p->pixels + (size_t)i * width * 4 + first,
                    p->pixels + (size_t)i * width * 4 + first, width, 4, channels, hard, line);
    if (which & 2)
        for (i = 0; i < width; ++i)
            d2d_blur_line(kernel, radius, p->pixels + (size_t)i * 4 + first, p->pixels + (size_t)i * 4 + first, height,
                    (size_t)width * 4, channels, hard, line);
    free(line);
    free(kernel);
    return S_OK;
}

/* A strong blur is worked out on a smaller picture: nobody sees a difference, and it takes a fraction of the time. */
static HRESULT d2d_blur_small(struct d2d_picture *p, float deviation, BOOL alpha_only)
{
    unsigned int s = 1, c, first = alpha_only ? 3 : 0;
    struct d2d_picture tiny;
    int x, y, i, j;
    float d;
    HRESULT hr;
    RECT r;

    while (deviation / s >= 8.0f)
        s *= 2;
    if (s == 1)
        return d2d_blur_picture(p, deviation, 3, FALSE, alpha_only);

    r.left = floorf((float)p->left / s) - 1;
    r.top = floorf((float)p->top / s) - 1;
    r.right = ceilf((float)p->right / s) + 1;
    r.bottom = ceilf((float)p->bottom / s) + 1;
    if (FAILED(hr = d2d_picture_init(&tiny, &r)))
        return hr;
    for (y = p->top; y < p->bottom; ++y)
    {
        j = (y - r.top * (int)s) / (int)s + r.top;
        for (x = p->left; x < p->right; ++x)
        {
            const float *src = d2d_picture_at(p, x, y);
            float *dst = d2d_picture_at(&tiny, (x - r.left * (int)s) / (int)s + r.left, j);

            for (c = first; c < 4; ++c)
                dst[c] += src[c] / (s * s);
        }
    }
    /* Making it smaller and larger again blurs, too. */
    d = sqrtf(deviation * deviation - (s * s - 1.0f) / 12.0f - s * s / 6.0f) / s;
    if (SUCCEEDED(hr = d2d_blur_picture(&tiny, d, 3, FALSE, alpha_only)))
    {
        for (y = p->top; y < p->bottom; ++y)
        {
            float v = (y + 0.5f) / s - 0.5f, fy = v - floorf(v);

            for (x = p->left; x < p->right; ++x)
            {
                float u = (x + 0.5f) / s - 0.5f, fx = u - floorf(u);
                float *dst = d2d_picture_at(p, x, y);

                i = floorf(u);
                j = floorf(v);
                for (c = first; c < 4; ++c)
                {
                    float a = d2d_picture_at(&tiny, i, j)[c], b = d2d_picture_at(&tiny, i + 1, j)[c];
                    float e = d2d_picture_at(&tiny, i, j + 1)[c], f = d2d_picture_at(&tiny, i + 1, j + 1)[c];

                    dst[c] = (a + (b - a) * fx) * (1.0f - fy) + (e + (f - e) * fx) * fy;
                }
            }
        }
    }
    d2d_picture_free(&tiny);
    return hr;
}

/* the part of P in R, the rest of R stays transparent */
static HRESULT d2d_picture_fit(struct d2d_picture *p, const RECT *r)
{
    struct d2d_picture out;
    int y, left, right;
    HRESULT hr;

    if (p->left == r->left && p->top == r->top && p->right == r->right && p->bottom == r->bottom)
        return S_OK;
    if (FAILED(hr = d2d_picture_init(&out, r)))
        return hr;
    left = max(p->left, out.left);
    right = min(p->right, out.right);
    if (left < right)
        for (y = max(p->top, out.top); y < min(p->bottom, out.bottom); ++y)
            memcpy(d2d_picture_at(&out, left, y), d2d_picture_at(p, left, y), (size_t)(right - left) * 4 * sizeof(float));
    d2d_picture_free(p);
    *p = out;
    return S_OK;
}

static HRESULT d2d_draw_blur(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, float deviation,
        unsigned int which, BOOL hard, BOOL alpha_only, struct d2d_picture *out)
{
    RECT all = *need, r;
    int radius;
    HRESULT hr;

    deviation = min(max(deviation, 0.0f) * draw->scale, 250.0f);
    radius = d2d_blur_get_radius(deviation);
    InflateRect(&all, which & 1 ? radius : 0, which & 2 ? radius : 0);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, out)) || !radius)
        return hr;
    SetRect(&r, out->left, out->top, out->right, out->bottom);
    if (IsRectEmpty(&r))
        return S_OK;
    if (hard)
        return d2d_blur_picture(out, deviation, which, TRUE, alpha_only);
    InflateRect(&r, which & 1 ? radius : 0, which & 2 ? radius : 0);
    if (FAILED(hr = d2d_picture_fit(out, &r)))
        return hr;
    if (which == 3)
        return d2d_blur_small(out, deviation, alpha_only);
    return d2d_blur_picture(out, deviation, which, FALSE, alpha_only);
}

/* with bilinear filtering; X, Y = between the middles of the pixels */
static void d2d_picture_sample(const struct d2d_picture *p, float x, float y, BOOL hard, float *out)
{
    float fx, fy, *q[4];
    unsigned int c;
    int i, j;

    if (hard)
    {
        x = max(p->left, min(p->right - 1, x));
        y = max(p->top, min(p->bottom - 1, y));
    }
    fx = x - floorf(x);
    fy = y - floorf(y);
    i = floorf(x);
    j = floorf(y);
    for (c = 0; c < 4; ++c)
    {
        q[0] = d2d_picture_at(p, i, j);
        q[1] = d2d_picture_at(p, i + 1, j);
        q[2] = d2d_picture_at(p, i, j + 1);
        q[3] = d2d_picture_at(p, i + 1, j + 1);
        out[c] = q[0][c] * (1.0f - fx) * (1.0f - fy);
        if (fx)
            out[c] += q[1][c] * fx * (1.0f - fy);
        if (fy)
            out[c] += q[2][c] * (1.0f - fx) * fy;
        if (fx && fy)
            out[c] += q[3][c] * fx * fy;
    }
}

static HRESULT d2d_draw_directional_blur(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        struct d2d_picture *out)
{
    float deviation = 3.0f, angle = 0.0f, dx, dy, *kernel, sum = 0.0f;
    struct d2d_picture in;
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;
    int radius, x, y, k;
    unsigned int c;
    RECT all = *need, r;
    HRESULT hr;

    d2d_effect_value(effect, D2D1_DIRECTIONALBLUR_PROP_STANDARD_DEVIATION, &deviation, sizeof(deviation));
    d2d_effect_value(effect, D2D1_DIRECTIONALBLUR_PROP_ANGLE, &angle, sizeof(angle));
    d2d_effect_value(effect, D2D1_DIRECTIONALBLUR_PROP_BORDER_MODE, &border, sizeof(border));
    if (!fmodf(angle, 90.0f))
        return d2d_draw_blur(draw, effect, need, deviation, fmodf(angle, 180.0f) ? 2 : 1, border == D2D1_BORDER_MODE_HARD,
                FALSE, out);

    deviation = min(max(deviation, 0.0f) * draw->scale, 250.0f);
    radius = d2d_blur_get_radius(deviation);
    dx = cosf(angle * (float)M_PI / 180.0f);
    dy = -sinf(angle * (float)M_PI / 180.0f);
    InflateRect(&all, radius + 1, radius + 1);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    SetRect(&r, in.left, in.top, in.right, in.bottom);
    if (border != D2D1_BORDER_MODE_HARD && !IsRectEmpty(&r))
        InflateRect(&r, ceilf(fabsf(dx) * radius) + 1, ceilf(fabsf(dy) * radius) + 1);
    IntersectRect(&r, &r, need);
    if (!(kernel = malloc((2 * radius + 1) * sizeof(*kernel))))
        hr = E_OUTOFMEMORY;
    if (SUCCEEDED(hr) && SUCCEEDED(hr = d2d_picture_init(out, &r)))
    {
        for (k = -radius; k <= radius; ++k)
            sum += kernel[k + radius] = radius ? expf(-(float)k * k / (2.0f * deviation * deviation)) : 1.0f;
        for (y = r.top; y < r.bottom; ++y)
        {
            for (x = r.left; x < r.right; ++x)
            {
                float *dst = d2d_picture_at(out, x, y), v[4];

                for (k = -radius; k <= radius; ++k)
                {
                    d2d_picture_sample(&in, x + dx * k, y + dy * k, border == D2D1_BORDER_MODE_HARD, v);
                    for (c = 0; c < 4; ++c)
                        dst[c] += v[c] * kernel[k + radius] / sum;
                }
            }
        }
    }
    free(kernel);
    d2d_picture_free(&in);
    return hr;
}

/* MyOS (0295): how a picture is made larger or smaller, measured on Windows 11 (build/apptest/apps/d2deff.cpp, "scale ...") */
struct d2d_way
{
    unsigned int mode;                  /* D2D1_INTERPOLATION_MODE */
    BOOL hard;                          /* the border: its last pixel again and again, but nothing outside; else it fades out */
    float a;                            /* the depth of the cubic's trough */
};

static void d2d_way_init(struct d2d_way *way, unsigned int mode, BOOL hard, float sharpness)
{
    way->mode = mode > D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC ? D2D1_INTERPOLATION_MODE_LINEAR : mode;
    way->hard = hard;
    way->a = -0.5f - 1.5f * max(0.0f, min(1.0f, sharpness));
}

static BOOL d2d_way_is_soft(const struct d2d_way *way)
{
    return !way->hard && way->mode != D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR;
}

static float d2d_cubic(float d, float a)
{
    d = fabsf(d);
    if (d >= 2.0f)
        return 0.0f;
    if (d >= 1.0f)
        return a * (((d - 5.0f) * d + 8.0f) * d - 4.0f);
    return ((a + 2.0f) * d - (a + 3.0f)) * d * d + 1.0f;
}

/* how many pixels of the source go into one of the result at most; S: pixels of the result for one of the source, 1 at most */
static unsigned int d2d_way_count(const struct d2d_way *way, float s)
{
    return way->mode == D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC ? ceilf(4.0f / s) + 2 : max(6.0f, ceilf(1.0f / s) + 2);
}

/* the parts of the pixels FIRST ... in the pixel whose middle lies at POS in the source; returns their number */
static int d2d_way_parts(const struct d2d_way *way, float pos, float s, int *first, float *w)
{
    float c = pos - 0.5f, from, to, sum = 0.0f, r;
    int i, k, n = 0;

    switch (way->mode)
    {
        case D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR:
            *first = floorf(pos);
            w[0] = 1.0f;
            return 1;

        case D2D1_INTERPOLATION_MODE_CUBIC:
            s = 1.0f;
            /* fall through */
        case D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC:
            r = 2.0f / s;
            *first = (int)floorf(c - r) + 1;
            for (i = *first; i < c + r; ++i)
                sum += w[n++] = d2d_cubic((i - c) * s, way->a);
            for (i = 0; i < n; ++i)
                w[i] /= sum;
            return n;
    }
    if (way->mode == D2D1_INTERPOLATION_MODE_LINEAR || s >= 0.5f)
    {
        /* one look between two pixels; "multi sample": two */
        r = way->mode == D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR ? 0.25f / s : 0.0f;
        *first = floorf(c - r);
        n = (int)floorf(c + r) + 2 - *first;
        memset(w, 0, n * sizeof(*w));
        for (k = 0; k < 2; ++k)
        {
            from = k ? c + r : c - r;
            i = floorf(from);
            w[i - *first] += 0.5f * (1.0f - (from - i));
            w[i + 1 - *first] += 0.5f * (from - i);
        }
        return n;
    }
    /* everything that falls into the pixel */
    from = pos - 0.5f / s;
    to = pos + 0.5f / s;
    *first = floorf(from);
    for (i = *first; i < to; ++i)
        w[n++] = (min(to, i + 1.0f) - max(from, (float)i)) * s;
    return n;
}

/* the pixels a picture reaches (their middles count); IN: the picture in pixels before M */
static void d2d_way_extent(const struct d2d_way *way, const D2D1_MATRIX_3X2_F *m, const D2D1_RECT_F *in, RECT *r)
{
    BOOL soft = d2d_way_is_soft(way), high = way->mode == D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, turned = m->_12 || m->_21;
    float more = 0.0f, edge = 0.0f;
    D2D1_RECT_F f, box, exact;

    d2d_transform_box(m, in, &exact);
    if (soft)
    {
        edge = high || way->mode == D2D1_INTERPOLATION_MODE_CUBIC ? 1.5f : 0.5f;
        if (way->mode == D2D1_INTERPOLATION_MODE_MULTI_SAMPLE_LINEAR || way->mode == D2D1_INTERPOLATION_MODE_ANISOTROPIC)
            more = 0.8f;
    }
    f.left = in->left - edge;
    f.top = in->top - edge;
    f.right = in->right + edge;
    f.bottom = in->bottom + edge;
    d2d_transform_box(m, &f, &box);
    if (soft)
    {
        r->left = (int)floorf(box.left - more - 0.4999f) + 1;
        r->top = (int)floorf(box.top - more - 0.4999f) + 1;
    }
    else
    {
        r->left = ceilf(box.left - 0.5001f);
        r->top = ceilf(box.top - 0.5001f);
    }
    r->right = ceilf(box.right + more - 0.5001f);
    r->bottom = ceilf(box.bottom + more - 0.5001f);
    if (soft && high && !turned)            /* made smaller, it reaches two pixels further */
    {
        if (fabsf(m->_11) < 1.0f)
        {
            r->left = (int)ceilf(exact.left - 0.5001f) - 2;
            r->right = (int)ceilf(exact.right - 0.5001f) + 2;
        }
        if (fabsf(m->_22) < 1.0f)
        {
            r->top = (int)ceilf(exact.top - 0.5001f) - 2;
            r->bottom = (int)ceilf(exact.bottom - 0.5001f) + 2;
        }
    }
    r->right = max(r->left, r->right);
    r->bottom = max(r->top, r->bottom);
}

/* where the lines of a picture come from */
struct d2d_lines
{
    RECT r;                             /* what is there */
    const float *pixels;
    const struct d2d_bitmap *bitmap;    /* or: a bitmap, one line at a time */
    const BYTE *bits;
    size_t pitch;
    float *line;
};

static const float *d2d_lines_get(const struct d2d_lines *lines, int y)
{
    if (lines->pixels)
        return lines->pixels + (size_t)(y - lines->r.top) * (lines->r.right - lines->r.left) * 4;
    d2d_convert_line(lines->bitmap, lines->bits + (size_t)(y - lines->r.top) * lines->pitch, lines->r.right - lines->r.left, lines->line);
    return lines->line;
}

/* The matrix only scales and moves: first along the lines, then across them.  IMAGE: the whole picture; R: what is wanted. */
static HRESULT d2d_scale_lines(const struct d2d_lines *lines, const RECT *image, const D2D1_MATRIX_3X2_F *m, const struct d2d_way *way,
        const RECT *r, struct d2d_picture *out)
{
    float sx = min(1.0f, fabsf(m->_11)), sy = min(1.0f, fabsf(m->_22)), *weights, *across, *cache, *dst, *line, pos, q[4], w;
    unsigned int most_x = d2d_way_count(way, sx), most_y = d2d_way_count(way, sy), slot, c;
    BOOL inside = !d2d_way_is_soft(way);
    int width = r->right - r->left, *first, *count, *row_of, x, y, i, k, n, top, row, p;
    const float *src;
    HRESULT hr;

    if (FAILED(hr = d2d_picture_init(out, r)))
        return hr;
    if (!width || r->top >= r->bottom || IsRectEmpty(&lines->r))
        return S_OK;
    weights = malloc((size_t)width * most_x * sizeof(*weights) + most_y * sizeof(*across));
    cache = malloc((size_t)most_y * width * 4 * sizeof(*cache));
    first = malloc(((size_t)width * 2 + most_y) * sizeof(*first));
    if (!weights || !cache || !first)
    {
        free(weights);
        free(cache);
        free(first);
        return E_OUTOFMEMORY;
    }
    across = weights + (size_t)width * most_x;
    count = first + width;
    row_of = count + width;
    for (slot = 0; slot < most_y; ++slot)
        row_of[slot] = INT_MIN;
    for (x = 0; x < width; ++x)
    {
        pos = (r->left + x + 0.5f - m->_31) / m->_11;
        count[x] = inside && (pos < image->left || pos >= image->right) ? 0
                : d2d_way_parts(way, pos, sx, &first[x], &weights[(size_t)x * most_x]);
    }

    for (y = r->top; y < r->bottom; ++y)
    {
        pos = (y + 0.5f - m->_32) / m->_22;
        if (inside && (pos < image->top || pos >= image->bottom))
            continue;
        n = d2d_way_parts(way, pos, sy, &top, across);
        dst = out->pixels + (size_t)(y - r->top) * width * 4;
        for (k = 0; k < n; ++k)
        {
            if (!(w = across[k]))
                continue;
            row = top + k;
            if (way->hard)
                row = max(image->top, min(image->bottom - 1, row));
            else if (row < image->top || row >= image->bottom)
                continue;
            row = max(lines->r.top, min(lines->r.bottom - 1, row));
            slot = (unsigned int)(row - lines->r.top) % most_y;
            line = cache + (size_t)slot * width * 4;
            if (row_of[slot] != row)
            {
                row_of[slot] = row;
                src = d2d_lines_get(lines, row);
                for (x = 0; x < width; ++x)
                {
                    const float *part = &weights[(size_t)x * most_x];

                    q[0] = q[1] = q[2] = q[3] = 0.0f;
                    if (first[x] >= lines->r.left && first[x] + count[x] <= lines->r.right)
                    {
                        const float *s = src + (size_t)(first[x] - lines->r.left) * 4;

                        for (i = 0; i < count[x]; ++i, s += 4)
                            for (c = 0; c < 4; ++c)
                                q[c] += s[c] * part[i];
                    }
                    else for (i = 0; i < count[x]; ++i)
                    {
                        p = first[x] + i;
                        if (way->hard)
                            p = max(image->left, min(image->right - 1, p));
                        else if (p < image->left || p >= image->right)
                            continue;
                        p = max(lines->r.left, min(lines->r.right - 1, p)) - lines->r.left;
                        for (c = 0; c < 4; ++c)
                            q[c] += src[p * 4 + c] * part[i];
                    }
                    memcpy(line + x * 4, q, sizeof(q));
                }
            }
            for (x = 0; x < width * 4; ++x)
                dst[x] += line[x] * w;
        }
    }
    free(weights);
    free(cache);
    free(first);
    return S_OK;
}

/* any matrix; IN is what of the picture is there, IMAGE the whole of it */
static HRESULT d2d_turn_picture(const struct d2d_picture *in, const RECT *image, const D2D1_MATRIX_3X2_F *back, const struct d2d_way *way,
        const RECT *r, struct d2d_picture *out)
{
    float sx = 1.0f / max(1.0f, hypotf(back->_11, back->_21)), sy = 1.0f / max(1.0f, hypotf(back->_12, back->_22)), *wx, *wy, *dst, *q, w;
    BOOL inside = !d2d_way_is_soft(way);
    int x, y, i, k, left, top, nx, ny, px, py;
    D2D1_POINT_2F p;
    unsigned int c;
    HRESULT hr;

    if (FAILED(hr = d2d_picture_init(out, r)))
        return hr;
    if (in->left >= in->right || in->top >= in->bottom)
        return S_OK;
    if (!(wx = malloc((d2d_way_count(way, sx) + d2d_way_count(way, sy)) * sizeof(*wx))))
        return E_OUTOFMEMORY;
    wy = wx + d2d_way_count(way, sx);
    for (y = r->top; y < r->bottom; ++y)
    {
        for (x = r->left; x < r->right; ++x)
        {
            d2d_point_transform(&p, back, x + 0.5f, y + 0.5f);
            if (inside && (p.x < image->left || p.x >= image->right || p.y < image->top || p.y >= image->bottom))
                continue;
            nx = d2d_way_parts(way, p.x, sx, &left, wx);
            ny = d2d_way_parts(way, p.y, sy, &top, wy);
            dst = d2d_picture_at(out, x, y);
            for (k = 0; k < ny; ++k)
            {
                py = top + k;
                if (way->hard)
                    py = max(image->top, min(image->bottom - 1, py));
                for (i = 0; i < nx; ++i)
                {
                    px = left + i;
                    if (way->hard)
                        px = max(image->left, min(image->right - 1, px));
                    if (!(w = wx[i] * wy[k]))
                        continue;
                    q = d2d_picture_at(in, px, py);
                    for (c = 0; c < 4; ++c)
                        dst[c] += q[c] * w;
                }
            }
        }
    }
    free(wx);
    return S_OK;
}

/* what of a picture is wanted for R after M; how far the kernel reaches comes on top */
static void d2d_way_source(const struct d2d_way *way, const D2D1_MATRIX_3X2_F *back, const RECT *r, RECT *from)
{
    D2D1_RECT_F f = {r->left, r->top, r->right, r->bottom}, box;

    d2d_transform_box(back, &f, &box);
    d2d_rect_to_pixels(from, &box);
    InflateRect(from, d2d_way_count(way, 1.0f / max(1.0f, hypotf(back->_11, back->_21))) / 2 + 2,
            d2d_way_count(way, 1.0f / max(1.0f, hypotf(back->_12, back->_22))) / 2 + 2);
}

static BOOL d2d_matrix_is_whole_move(const D2D1_MATRIX_3X2_F *m)
{
    return m->_11 == 1.0f && m->_22 == 1.0f && !m->_12 && !m->_21 && m->_31 == floorf(m->_31) && m->_32 == floorf(m->_32);
}

static void d2d_picture_move(struct d2d_picture *p, int x, int y)
{
    p->left += x;
    p->right += x;
    p->top += y;
    p->bottom += y;
}

/* a bitmap scaled and moved (not turned), line by line: a photo has more pixels than are wanted at once */
static HRESULT d2d_draw_bitmap_scaled(struct d2d_effect_draw *draw, struct d2d_bitmap *bitmap, const D2D1_MATRIX_3X2_F *m,
        const D2D1_MATRIX_3X2_F *back, const struct d2d_way *way, const RECT *need, struct d2d_picture *out)
{
    RECT image = {0, 0, bitmap->pixel_size.width, bitmap->pixel_size.height}, r;
    D2D1_RECT_F f = {0.0f, 0.0f, image.right, image.bottom};
    struct d2d_bitmap_view view;
    struct d2d_lines lines;
    HRESULT hr;

    d2d_way_extent(way, m, &f, &r);
    if (!IntersectRect(&r, &r, need))
        SetRectEmpty(&r);
    memset(&lines, 0, sizeof(lines));
    d2d_way_source(way, back, &r, &lines.r);
    if (IsRectEmpty(&r) || !IntersectRect(&lines.r, &lines.r, &image))
        return d2d_picture_init(out, &r);
    if (FAILED(hr = d2d_bitmap_view_open(draw, bitmap, &lines.r, &view)))
        return hr;
    lines.bitmap = bitmap;
    lines.bits = view.map.pData;
    lines.pitch = view.map.RowPitch;
    if ((lines.line = malloc((size_t)(lines.r.right - lines.r.left) * 4 * sizeof(*lines.line))))
        hr = d2d_scale_lines(&lines, &image, m, way, &r, out);
    else
        hr = E_OUTOFMEMORY;
    free(lines.line);
    d2d_bitmap_view_close(&view);
    return hr;
}

/* the effects "scale" and "2D affine transform" */
static BOOL d2d_effect_get_matrix(struct d2d_effect *effect, const CLSID *id, D2D1_MATRIX_3X2_F *m, struct d2d_way *way)
{
    float s[2] = {1.0f, 1.0f}, middle[2] = {0.0f, 0.0f}, sharpness = 0.0f;
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;
    UINT32 mode = D2D1_INTERPOLATION_MODE_LINEAR;

    memset(m, 0, sizeof(*m));
    m->_11 = m->_22 = 1.0f;
    if (IsEqualGUID(id, &CLSID_D2D12DAffineTransform))
    {
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_INTERPOLATION_MODE, &mode, sizeof(mode));
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_BORDER_MODE, &border, sizeof(border));
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, m, sizeof(*m));
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_SHARPNESS, &sharpness, sizeof(sharpness));
    }
    else if (IsEqualGUID(id, &CLSID_D2D1Scale))
    {
        d2d_effect_value(effect, D2D1_SCALE_PROP_SCALE, s, sizeof(s));
        d2d_effect_value(effect, D2D1_SCALE_PROP_CENTER_POINT, middle, sizeof(middle));
        d2d_effect_value(effect, D2D1_SCALE_PROP_INTERPOLATION_MODE, &mode, sizeof(mode));
        d2d_effect_value(effect, D2D1_SCALE_PROP_BORDER_MODE, &border, sizeof(border));
        d2d_effect_value(effect, D2D1_SCALE_PROP_SHARPNESS, &sharpness, sizeof(sharpness));
        m->_11 = s[0];
        m->_22 = s[1];
        m->_31 = middle[0] * (1.0f - s[0]);
        m->_32 = middle[1] * (1.0f - s[1]);
    }
    else
        return FALSE;
    d2d_way_init(way, mode, border == D2D1_BORDER_MODE_HARD, sharpness);
    return TRUE;
}

static HRESULT d2d_draw_transform(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const D2D1_MATRIX_3X2_F *transform, const struct d2d_way *way, struct d2d_picture *out)
{
    D2D1_MATRIX_3X2_F m = *transform, back;
    struct d2d_bitmap *bitmap = NULL;
    struct d2d_placed_bitmap placed;
    struct d2d_lines lines = {0};
    struct d2d_picture in;
    ID2D1Bitmap *b = NULL;
    ID2D1Image *image;
    RECT from, all, r;
    D2D1_RECT_F f;
    HRESULT hr;

    m._31 *= draw->scale;
    m._32 *= draw->scale;
    if (!d2d_matrix_invert(&back, &m))
    {
        SetRectEmpty(&r);
        return d2d_picture_init(out, &r);
    }
    if (d2d_matrix_is_whole_move(&m))
    {
        all = *need;
        OffsetRect(&all, -(int)m._31, -(int)m._32);
        if (SUCCEEDED(hr = d2d_draw_input(draw, effect, 0, &all, out)))
            d2d_picture_move(out, m._31, m._32);
        return hr;
    }

    if (!m._12 && !m._21)
    {
        ID2D1Effect_GetInput(&effect->ID2D1Effect_iface, 0, &image);
        if (!image)
            return D2DERR_INVALID_GRAPH_CONFIGURATION;
        if (d2d_image_get_placed_bitmap(image, draw->scale, &placed))
        {
            if (placed.matrix._11 * draw->scale == 1.0f && placed.matrix._22 * draw->scale == 1.0f && !placed.matrix._12)
                bitmap = placed.bitmap;
        }
        else if (SUCCEEDED(ID2D1Image_QueryInterface(image, &IID_ID2D1Bitmap, (void **)&b)))
        {
            bitmap = unsafe_impl_from_ID2D1Bitmap(b);
        }
        if (bitmap)
            hr = d2d_draw_bitmap_scaled(draw, bitmap, &m, &back, way, need, out);
        if (b)
            ID2D1Bitmap_Release(b);
        ID2D1Image_Release(image);
        if (bitmap)
            return hr;
    }

    if (FAILED(hr = d2d_input_rect(draw, effect, 0, &from)))
        return hr;
    if (from.left < -(1 << 23) || from.top < -(1 << 23) || from.right > 1 << 23 || from.bottom > 1 << 23)
    {
        r = *need;                      /* without end */
    }
    else
    {
        f.left = from.left;
        f.top = from.top;
        f.right = from.right;
        f.bottom = from.bottom;
        d2d_way_extent(way, &m, &f, &r);
        if (!IntersectRect(&r, &r, need))
            SetRectEmpty(&r);
    }
    d2d_way_source(way, &back, &r, &all);
    if (IsRectEmpty(&r) || !IntersectRect(&all, &all, &from))
        return d2d_picture_init(out, &r);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    if (m._12 || m._21)
    {
        hr = d2d_turn_picture(&in, &from, &back, way, &r, out);
    }
    else
    {
        SetRect(&lines.r, in.left, in.top, in.right, in.bottom);
        lines.pixels = in.pixels;
        hr = d2d_scale_lines(&lines, &from, &m, way, &r, out);
    }
    d2d_picture_free(&in);
    return hr;
}

/* row vector times matrix, the last row is added */
static void d2d_picture_color_matrix(struct d2d_picture *p, const float m[5][4], BOOL straight, BOOL clamp)
{
    size_t i, n = d2d_picture_count(p);
    float *q = p->pixels, v[4], a;
    unsigned int c;

    for (i = 0; i < n; ++i, q += 4)
    {
        memcpy(v, q, sizeof(v));
        if (!straight && v[3] > 0.0f)
            for (c = 0; c < 3; ++c)
                v[c] /= v[3];
        for (c = 0; c < 4; ++c)
        {
            q[c] = v[0] * m[0][c] + v[1] * m[1][c] + v[2] * m[2][c] + v[3] * m[3][c] + m[4][c];
            if (clamp)
                q[c] = max(0.0f, min(1.0f, q[c]));
        }
        if (straight)
            continue;
        a = q[3];
        for (c = 0; c < 3; ++c)
            q[c] *= a;
    }
}

static void d2d_picture_composite(float *b, const float *s, unsigned int mode)
{
    float fb, fs, sa = s[3], ba = b[3];
    unsigned int c;

    if (mode == D2D1_COMPOSITE_MODE_MASK_INVERT)
    {
        for (c = 0; c < 3; ++c)
            b[c] = b[c] * (1.0f - sa) + s[c] * (1.0f - b[c]);
        return;
    }
    switch (mode)
    {
        default:
        case D2D1_COMPOSITE_MODE_SOURCE_OVER:           fs = 1.0f;          fb = 1.0f - sa; break;
        case D2D1_COMPOSITE_MODE_DESTINATION_OVER:      fs = 1.0f - ba;     fb = 1.0f; break;
        case D2D1_COMPOSITE_MODE_SOURCE_IN:             fs = ba;            fb = 0.0f; break;
        case D2D1_COMPOSITE_MODE_DESTINATION_IN:        fs = 0.0f;          fb = sa; break;
        case D2D1_COMPOSITE_MODE_SOURCE_OUT:            fs = 1.0f - ba;     fb = 0.0f; break;
        case D2D1_COMPOSITE_MODE_DESTINATION_OUT:       fs = 0.0f;          fb = 1.0f - sa; break;
        case D2D1_COMPOSITE_MODE_SOURCE_ATOP:           fs = ba;            fb = 1.0f - sa; break;
        case D2D1_COMPOSITE_MODE_DESTINATION_ATOP:      fs = 1.0f - ba;     fb = sa; break;
        case D2D1_COMPOSITE_MODE_XOR:                   fs = 1.0f - ba;     fb = 1.0f - sa; break;
        case D2D1_COMPOSITE_MODE_PLUS:                  fs = 1.0f;          fb = 1.0f; break;
        case D2D1_COMPOSITE_MODE_SOURCE_COPY:
        case D2D1_COMPOSITE_MODE_BOUNDED_SOURCE_COPY:   fs = 1.0f;          fb = 0.0f; break;
    }
    for (c = 0; c < 4; ++c)
        b[c] = s[c] * fs + b[c] * fb;
}

static float d2d_blend_burn(float b, float f)
{
    if (b >= 1.0f)
        return 1.0f;
    return f <= 0.0f ? 0.0f : 1.0f - min(1.0f, (1.0f - b) / f);
}

static float d2d_blend_dodge(float b, float f)
{
    if (b <= 0.0f)
        return 0.0f;
    return f >= 1.0f ? 1.0f : min(1.0f, b / (1.0f - f));
}

static float d2d_blend_channel(unsigned int mode, float b, float f)
{
    switch (mode)
    {
        case D2D1_BLEND_MODE_MULTIPLY:      return b * f;
        case D2D1_BLEND_MODE_SCREEN:        return b + f - b * f;
        case D2D1_BLEND_MODE_DARKEN:        return min(b, f);
        case D2D1_BLEND_MODE_LIGHTEN:       return max(b, f);
        case D2D1_BLEND_MODE_COLOR_BURN:    return d2d_blend_burn(b, f);
        case D2D1_BLEND_MODE_LINEAR_BURN:   return max(0.0f, b + f - 1.0f);
        case D2D1_BLEND_MODE_COLOR_DODGE:   return d2d_blend_dodge(b, f);
        case D2D1_BLEND_MODE_LINEAR_DODGE:  return min(1.0f, b + f);
        case D2D1_BLEND_MODE_OVERLAY:       return b <= 0.5f ? 2.0f * b * f : 1.0f - 2.0f * (1.0f - b) * (1.0f - f);
        case D2D1_BLEND_MODE_SOFT_LIGHT:
            if (f <= 0.5f)
                return b - (1.0f - 2.0f * f) * b * (1.0f - b);
            return b + (2.0f * f - 1.0f) * ((b <= 0.25f ? ((16.0f * b - 12.0f) * b + 4.0f) * b : sqrtf(b)) - b);
        case D2D1_BLEND_MODE_HARD_LIGHT:    return f <= 0.5f ? 2.0f * b * f : 1.0f - 2.0f * (1.0f - b) * (1.0f - f);
        case D2D1_BLEND_MODE_VIVID_LIGHT:   return f <= 0.5f ? d2d_blend_burn(b, 2.0f * f) : d2d_blend_dodge(b, 2.0f * f - 1.0f);
        case D2D1_BLEND_MODE_LINEAR_LIGHT:  return max(0.0f, min(1.0f, b + 2.0f * f - 1.0f));
        case D2D1_BLEND_MODE_PIN_LIGHT:     return f <= 0.5f ? min(b, 2.0f * f) : max(b, 2.0f * f - 1.0f);
        case D2D1_BLEND_MODE_HARD_MIX:      return b + f >= 1.0f ? 1.0f : 0.0f;
        case D2D1_BLEND_MODE_DIFFERENCE:    return fabsf(b - f);
        case D2D1_BLEND_MODE_EXCLUSION:     return b + f - 2.0f * b * f;
        case D2D1_BLEND_MODE_SUBTRACT:      return max(0.0f, b - f);
        case D2D1_BLEND_MODE_DIVISION:      return f <= 0.0f ? (b > 0.0f ? 1.0f : 0.0f) : min(1.0f, b / f);
        default:                            return f;
    }
}

static float d2d_color_luminosity(const float *c)
{
    return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2];
}

static float d2d_color_saturation(const float *c)
{
    return max(c[0], max(c[1], c[2])) - min(c[0], min(c[1], c[2]));
}

static void d2d_color_set_luminosity(float *c, float l)
{
    float d = l - d2d_color_luminosity(c), low, high;
    unsigned int i;

    for (i = 0; i < 3; ++i)
        c[i] += d;
    low = min(c[0], min(c[1], c[2]));
    high = max(c[0], max(c[1], c[2]));
    for (i = 0; i < 3; ++i)
    {
        if (low < 0.0f)
            c[i] = l + (c[i] - l) * l / (l - low);
        if (high > 1.0f)
            c[i] = l + (c[i] - l) * (1.0f - l) / (high - l);
    }
}

static void d2d_color_set_saturation(float *c, float s)
{
    float low = min(c[0], min(c[1], c[2])), high = max(c[0], max(c[1], c[2]));
    unsigned int i;

    for (i = 0; i < 3; ++i)
        c[i] = high > low ? (c[i] - low) * s / (high - low) : 0.0f;
}

static void d2d_picture_blend(float *b, const float *s, unsigned int mode)
{
    float cb[3] = {0.0f}, cs[3] = {0.0f}, r[3], sa = s[3], ba = b[3];
    unsigned int c;

    for (c = 0; c < 3; ++c)
    {
        if (ba > 0.0f)
            cb[c] = b[c] / ba;
        if (sa > 0.0f)
            cs[c] = s[c] / sa;
    }
    switch (mode)
    {
        case D2D1_BLEND_MODE_DARKER_COLOR:
            memcpy(r, d2d_color_luminosity(cs) < d2d_color_luminosity(cb) ? cs : cb, sizeof(r));
            break;
        case D2D1_BLEND_MODE_LIGHTER_COLOR:
            memcpy(r, d2d_color_luminosity(cs) > d2d_color_luminosity(cb) ? cs : cb, sizeof(r));
            break;
        case D2D1_BLEND_MODE_HUE:
            memcpy(r, cs, sizeof(r));
            d2d_color_set_saturation(r, d2d_color_saturation(cb));
            d2d_color_set_luminosity(r, d2d_color_luminosity(cb));
            break;
        case D2D1_BLEND_MODE_SATURATION:
            memcpy(r, cb, sizeof(r));
            d2d_color_set_saturation(r, d2d_color_saturation(cs));
            d2d_color_set_luminosity(r, d2d_color_luminosity(cb));
            break;
        case D2D1_BLEND_MODE_COLOR:
            memcpy(r, cs, sizeof(r));
            d2d_color_set_luminosity(r, d2d_color_luminosity(cb));
            break;
        case D2D1_BLEND_MODE_LUMINOSITY:
            memcpy(r, cb, sizeof(r));
            d2d_color_set_luminosity(r, d2d_color_luminosity(cs));
            break;
        default:
            for (c = 0; c < 3; ++c)
                r[c] = d2d_blend_channel(mode, cb[c], cs[c]);
            break;
    }
    for (c = 0; c < 3; ++c)
        b[c] = b[c] * (1.0f - sa) + s[c] * (1.0f - ba) + r[c] * sa * ba;
    b[3] = ba + sa - ba * sa;
}

/* two pictures, the first one is the lower one */
static HRESULT d2d_draw_pair(struct d2d_effect_draw *draw, struct d2d_effect *effect, unsigned int second, REFCLSID id,
        const RECT *need, struct d2d_picture *out)
{
    float k[4] = {1.0f, 0.0f, 0.0f, 0.0f}, *q;
    unsigned int mode = 0, c;
    struct d2d_picture top;
    BOOL clamp = FALSE;
    RECT r, r2;
    int x, y;
    HRESULT hr;

    if (FAILED(hr = d2d_draw_input(draw, effect, second, need, &top)))
        return hr;
    SetRect(&r, out->left, out->top, out->right, out->bottom);
    SetRect(&r2, top.left, top.top, top.right, top.bottom);
    UnionRect(&r, &r, &r2);
    if (FAILED(hr = d2d_picture_fit(out, &r)))
    {
        d2d_picture_free(&top);
        return hr;
    }
    if (IsEqualGUID(id, &CLSID_D2D1ArithmeticComposite))
    {
        d2d_effect_value(effect, D2D1_ARITHMETICCOMPOSITE_PROP_COEFFICIENTS, k, sizeof(k));
        d2d_effect_value(effect, D2D1_ARITHMETICCOMPOSITE_PROP_CLAMP_OUTPUT, &clamp, sizeof(clamp));
    }
    else
    {
        d2d_effect_value(effect, 0, &mode, sizeof(mode));
    }
    for (y = r.top, q = out->pixels; y < r.bottom; ++y)
    {
        for (x = r.left; x < r.right; ++x, q += 4)
        {
            const float *s = d2d_picture_at(&top, x, y);

            if (IsEqualGUID(id, &CLSID_D2D1Composite))
                d2d_picture_composite(q, s, mode);
            else if (IsEqualGUID(id, &CLSID_D2D1Blend))
                d2d_picture_blend(q, s, mode);
            else
            {
                for (c = 0; c < 4; ++c)
                {
                    q[c] = k[0] * q[c] * s[c] + k[1] * q[c] + k[2] * s[c] + k[3];
                    if (clamp)
                        q[c] = max(0.0f, min(1.0f, q[c]));
                }
            }
        }
    }
    d2d_picture_free(&top);
    return S_OK;
}

static HRESULT d2d_draw_crop(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, struct d2d_picture *out)
{
    D2D1_RECT_F rect = {0.0f, 0.0f, 0.0f, 0.0f};
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;
    unsigned int c;
    int x, y;
    HRESULT hr;
    RECT r;

    d2d_effect_value(effect, D2D1_CROP_PROP_RECT, &rect, sizeof(rect));
    d2d_effect_value(effect, D2D1_CROP_PROP_BORDER_MODE, &border, sizeof(border));
    rect.left = max(rect.left, -4194304.0f) * draw->scale;
    rect.top = max(rect.top, -4194304.0f) * draw->scale;
    rect.right = min(rect.right, 4194304.0f) * draw->scale;
    rect.bottom = min(rect.bottom, 4194304.0f) * draw->scale;
    d2d_rect_to_pixels(&r, &rect);
    if (!IntersectRect(&r, &r, need))
        SetRectEmpty(&r);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &r, out)))
        return hr;
    if (border != D2D1_BORDER_MODE_SOFT)
        return S_OK;
    for (y = out->top; y < out->bottom; ++y)
    {
        float cy = min(y + 1.0f, rect.bottom) - max(y, rect.top);

        for (x = out->left; x < out->right; ++x)
        {
            float a = (min(x + 1.0f, rect.right) - max(x, rect.left)) * cy;

            if (a < 0.9999f)
                for (c = 0; c < 4; ++c)
                    d2d_picture_at(out, x, y)[c] *= max(a, 0.0f);
        }
    }
    return S_OK;
}

/* ---- MyOS (0289): the other effects.  How each of them works out its pixels was measured on Windows 11: build/apptest/apps/d2deff.cpp */

enum { EDGE_CLAMP, EDGE_WRAP, EDGE_MIRROR };             /* D2D1_BORDER_EDGE_MODE */

static HRESULT d2d_image_get_extent(ID2D1Image *image, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r);

static void d2d_extent_to_pixels(const struct d2d_effect_draw *draw, const D2D1_RECT_F *f, RECT *r)
{
    D2D1_RECT_F p = {f->left * draw->scale, f->top * draw->scale, f->right * draw->scale, f->bottom * draw->scale};

    d2d_rect_to_pixels(r, &p);
}

static HRESULT d2d_input_rect(struct d2d_effect_draw *draw, struct d2d_effect *effect, unsigned int index, RECT *r)
{
    ID2D1Image *image;
    D2D1_RECT_F f;
    HRESULT hr;

    ID2D1Effect_GetInput(&effect->ID2D1Effect_iface, index, &image);
    if (!image)
        return D2DERR_INVALID_GRAPH_CONFIGURATION;
    hr = d2d_image_get_extent(image, draw->context, draw->scale, draw->depth + 1, &f);
    ID2D1Image_Release(image);
    if (SUCCEEDED(hr))
        d2d_extent_to_pixels(draw, &f, r);
    return hr;
}

static void d2d_straight(const float *q, float *v)
{
    unsigned int c;

    v[3] = q[3];
    for (c = 0; c < 3; ++c)
        v[c] = q[3] > 0.0f ? q[c] / q[3] : 0.0f;
}

static float d2d_transfer_table(const struct d2d_effect_blob *t, float v, BOOL steps)
{
    unsigned int n = t->size / sizeof(float), k;
    const float *q = (const float *)t->data;

    if (!n)
        return v;
    v = max(0.0f, min(1.0f, v));
    if (steps)
    {
        k = v * n;
        return q[min(k, n - 1)];
    }
    v *= n - 1;
    k = v;
    if (k >= n - 1)
        return q[n - 1];
    return q[k] + (v - k) * (q[k + 1] - q[k]);
}

/* gamma, line, table, steps: for each part of the straight colour */
static void d2d_picture_transfer(struct d2d_picture *p, REFCLSID id, const void *props)
{
    const struct { float amplitude, exponent, offset; BOOL off; } *gamma = props;
    const struct { float start, slope; BOOL off; } *line = props;
    const struct { struct d2d_effect_blob table; BOOL off; } *table = props;
    unsigned int kind = IsEqualGUID(id, &CLSID_D2D1GammaTransfer) ? 0 : IsEqualGUID(id, &CLSID_D2D1LinearTransfer) ? 1
            : IsEqualGUID(id, &CLSID_D2D1TableTransfer) ? 2 : 3, c;
    BOOL clamp = kind == 0 ? ((const struct gamma_transfer_properties *)props)->clamp_output
            : kind == 1 ? ((const struct linear_transfer_properties *)props)->clamp_output
            : kind == 2 ? ((const struct table_transfer_properties *)props)->clamp_output
            : ((const struct discrete_transfer_properties *)props)->clamp_output;
    size_t k, n = d2d_picture_count(p);
    float *q = p->pixels, v[4], x;

    for (k = 0; k < n; ++k, q += 4)
    {
        d2d_straight(q, v);
        for (c = 0; c < 4; ++c)
        {
            x = v[c];
            if (kind == 0 && !gamma[c].off)
                x = gamma[c].amplitude * (gamma[c].exponent == 1.0f ? x : powf(max(x, 0.0f), gamma[c].exponent)) + gamma[c].offset;
            else if (kind == 1 && !line[c].off)
                x = line[c].slope * x + line[c].start;
            else if (kind >= 2 && !table[c].off)
                x = d2d_transfer_table(&table[c].table, x, kind == 3);
            v[c] = clamp ? max(0.0f, min(1.0f, x)) : x;
        }
        q[3] = v[3];
        for (c = 0; c < 3; ++c)
            q[c] = v[c] * v[3];
    }
}

/* the smallest or the largest of its neighbours, first in the rows, then in the columns */
static HRESULT d2d_draw_morphology(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const struct morphology_properties *props, struct d2d_picture *out)
{
    int w = max(1, (int)(props->width * draw->scale + 0.5f)), h = max(1, (int)(props->height * draw->scale + 0.5f)), x, y, i;
    RECT all = {need->left - w / 2, need->top - h / 2, need->right + (w - 1) / 2, need->bottom + (h - 1) / 2}, r;
    BOOL grow = props->mode == 1 /* dilate */;
    struct d2d_picture in, rows;
    unsigned int c;
    float *q, *s;
    HRESULT hr;

    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    SetRect(&r, need->left, all.top, need->right, all.bottom);
    if (SUCCEEDED(hr = d2d_picture_init(&rows, &r)))
    {
        for (y = r.top; y < r.bottom; ++y)
            for (x = r.left; x < r.right; ++x)
                for (i = -(w / 2), q = d2d_picture_at(&rows, x, y); i <= (w - 1) / 2; ++i)
                    for (c = 0, s = d2d_picture_at(&in, x + i, y); c < 4; ++c)
                        if (i == -(w / 2) || (grow ? s[c] > q[c] : s[c] < q[c]))
                            q[c] = s[c];
        if (SUCCEEDED(hr = d2d_picture_init(out, need)))
        {
            for (y = need->top; y < need->bottom; ++y)
                for (x = need->left; x < need->right; ++x)
                    for (i = -(h / 2), q = d2d_picture_at(out, x, y); i <= (h - 1) / 2; ++i)
                        for (c = 0, s = d2d_picture_at(&rows, x, y + i); c < 4; ++c)
                            if (i == -(h / 2) || (grow ? s[c] > q[c] : s[c] < q[c]))
                                q[c] = s[c];
        }
        d2d_picture_free(&rows);
    }
    d2d_picture_free(&in);
    return hr;
}

/* where a pixel outside of the picture comes from: 0 the edge, 1 the same picture again, 2 mirrored */
static int d2d_border_at(int v, int from, int to, unsigned int mode)
{
    int n = to - from;

    v -= from;
    if (mode == EDGE_WRAP)
    {
        v %= n;
        if (v < 0)
            v += n;
    }
    else if (mode == EDGE_MIRROR)
    {
        v %= 2 * n;
        if (v < 0)
            v += 2 * n;
        if (v >= n)
            v = 2 * n - 1 - v;
    }
    else
        v = max(0, min(n - 1, v));
    return from + v;
}

static HRESULT d2d_draw_repeated(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, const RECT *of,
        unsigned int mode_x, unsigned int mode_y, struct d2d_picture *out)
{
    RECT part = {INT_MAX, INT_MAX, INT_MIN, INT_MIN};
    struct d2d_picture in;
    int x, y, i;
    HRESULT hr;

    if (IsRectEmpty(of))
    {
        SetRectEmpty(&part);
        return d2d_picture_init(out, &part);
    }
    for (x = need->left; x < need->right; ++x)
    {
        i = d2d_border_at(x, of->left, of->right, mode_x);
        part.left = min(part.left, i);
        part.right = max(part.right, i + 1);
    }
    for (y = need->top; y < need->bottom; ++y)
    {
        i = d2d_border_at(y, of->top, of->bottom, mode_y);
        part.top = min(part.top, i);
        part.bottom = max(part.bottom, i + 1);
    }
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &part, &in)))
        return hr;
    if (SUCCEEDED(hr = d2d_picture_init(out, need)))
    {
        for (y = need->top; y < need->bottom; ++y)
        {
            i = d2d_border_at(y, of->top, of->bottom, mode_y);
            for (x = need->left; x < need->right; ++x)
                memcpy(d2d_picture_at(out, x, y), d2d_picture_at(&in, d2d_border_at(x, of->left, of->right, mode_x), i),
                        4 * sizeof(float));
        }
    }
    d2d_picture_free(&in);
    return hr;
}

static HRESULT d2d_draw_atlas(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, const D2D1_RECT_F *rect,
        struct d2d_picture *out)
{
    int dx = rect->left * draw->scale, dy = rect->top * draw->scale;
    RECT r = *need;
    HRESULT hr;

    OffsetRect(&r, dx, dy);
    if (SUCCEEDED(hr = d2d_draw_input(draw, effect, 0, &r, out)))
    {
        out->left -= dx;
        out->right -= dx;
        out->top -= dy;
        out->bottom -= dy;
    }
    return hr;
}

static HRESULT d2d_draw_convolve(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const struct convolve_matrix_properties *props, struct d2d_picture *out)
{
    unsigned int kx = props->kernel_size_x, ky = props->kernel_size_y, i, j, c;
    float ux = props->kernel_unit_length[0] * draw->scale, uy = props->kernel_unit_length[1] * draw->scale;
    const float *kernel = (const float *)props->kernel_matrix.data, divisor = props->divisor ? props->divisor : 1.0f;
    float fx = (kx - 1) / 2.0f, fy = (ky - 1) / 2.0f, v[4], sum[4], *q, *s, k, dx, dy;
    BOOL hard = props->border_mode == D2D1_BORDER_MODE_HARD;
    struct d2d_picture in;
    RECT all = *need, from;
    int x, y;
    HRESULT hr;

    if (props->kernel_matrix.size < (size_t)kx * ky * sizeof(float))
    {
        WARN("%u numbers for a kernel of %u x %u.\n", (unsigned int)(props->kernel_matrix.size / sizeof(float)), kx, ky);
        return E_INVALIDARG;
    }
    InflateRect(&all, ceilf((fx + fabsf(props->kernel_offset[0])) * ux) + 1, ceilf((fy + fabsf(props->kernel_offset[1])) * uy) + 1);
    if (FAILED(hr = d2d_input_rect(draw, effect, 0, &from)))
        return hr;
    if (hard)
        IntersectRect(&all, &all, &from);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    if (props->preserve_alpha)
    {
        size_t n = d2d_picture_count(&in);

        for (q = in.pixels; n; --n, q += 4)
        {
            d2d_straight(q, v);
            memcpy(q, v, sizeof(v));
        }
    }
    if (SUCCEEDED(hr = d2d_picture_init(out, need)))
    {
        for (y = need->top; y < need->bottom; ++y)
        {
            for (x = need->left; x < need->right; ++x)
            {
                memset(sum, 0, sizeof(sum));
                for (j = 0; j < ky; ++j)
                {
                    for (i = 0; i < kx; ++i)
                    {
                        if (!(k = kernel[(ky - 1 - j) * kx + (kx - 1 - i)]))            /* turned round, as a convolution is */
                            continue;
                        dx = (i - fx + props->kernel_offset[0]) * ux;
                        dy = (j - fy + props->kernel_offset[1]) * uy;
                        if (!hard && dx == floorf(dx) && dy == floorf(dy))
                            s = d2d_picture_at(&in, x + (int)dx, y + (int)dy);
                        else
                            d2d_picture_sample(&in, x + dx, y + dy, hard, s = v);
                        for (c = 0; c < 4; ++c)
                            sum[c] += s[c] * k;
                    }
                }
                q = d2d_picture_at(out, x, y);
                q[3] = props->preserve_alpha ? d2d_picture_at(&in, x, y)[3] : max(0.0f, min(1.0f, sum[3] / divisor + props->bias));
                for (c = 0; c < 3; ++c)
                    q[c] = sum[c] / divisor + props->bias * q[3];
                for (c = 0; c < 3; ++c)
                {
                    if (props->preserve_alpha)
                        q[c] = max(0.0f, min(1.0f, q[c])) * q[3];
                    else if (props->clamp_output)
                        q[c] = max(0.0f, min(q[3], q[c]));
                }
            }
        }
    }
    d2d_picture_free(&in);
    return hr;
}

static HRESULT d2d_draw_displacement(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const struct displacement_map_properties *props, struct d2d_picture *out)
{
    float s = props->scale * draw->scale, v[4];
    struct d2d_picture in, map;
    RECT all = *need;
    int x, y, far_ = ceilf(fabsf(s) / 2.0f) + 1;
    HRESULT hr;

    InflateRect(&all, far_, far_);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    if (SUCCEEDED(hr = d2d_draw_input(draw, effect, 1, need, &map)))
    {
        if (SUCCEEDED(hr = d2d_picture_init(out, need)))
        {
            for (y = need->top; y < need->bottom; ++y)
            {
                for (x = need->left; x < need->right; ++x)
                {
                    d2d_straight(d2d_picture_at(&map, x, y), v);
                    d2d_picture_sample(&in, x + s * (v[min(props->xchannel_select, 3)] - 0.5f),
                            y + s * (v[min(props->ychannel_select, 3)] - 0.5f), FALSE, d2d_picture_at(out, x, y));
                }
            }
        }
        d2d_picture_free(&map);
    }
    d2d_picture_free(&in);
    return hr;
}

/* light from far away, from a point or from a spot on a surface whose height is the alpha of the picture (as in SVG) */
struct d2d_light
{
    enum { LIGHT_DISTANT, LIGHT_POINT, LIGHT_SPOT } kind;
    BOOL specular;
    float azimuth, elevation, position[3], points_at[3], focus, cone;
    float exponent, constant, surface, color[3], unit[2];
};

static void d2d_light_at(const struct d2d_light *l, const float *to_far, const float *spot, float a[3][3], float x, float y, float *q)
{
    float n[3], to[3], h, d;
    unsigned int c;

    n[0] = -l->surface * ((a[0][2] + 2.0f * a[1][2] + a[2][2]) - (a[0][0] + 2.0f * a[1][0] + a[2][0])) / 4.0f;
    n[1] = -l->surface * ((a[2][0] + 2.0f * a[2][1] + a[2][2]) - (a[0][0] + 2.0f * a[0][1] + a[0][2])) / 4.0f;
    d = sqrtf(n[0] * n[0] + n[1] * n[1] + 1.0f);
    n[0] /= d;
    n[1] /= d;
    n[2] = 1.0f / d;
    memcpy(to, to_far, sizeof(to));
    if (l->kind != LIGHT_DISTANT)
    {
        to[0] = l->position[0] - x;
        to[1] = l->position[1] - y;
        to[2] = l->position[2] - l->surface * a[1][1];
        d = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        for (c = 0; c < 3; ++c)
            to[c] /= d > 0.0f ? d : 1.0f;
    }
    if (l->specular)
    {
        h = sqrtf(to[0] * to[0] + to[1] * to[1] + (to[2] + 1.0f) * (to[2] + 1.0f));
        d = h > 0.0f ? (n[0] * to[0] + n[1] * to[1] + n[2] * (to[2] + 1.0f)) / h : 0.0f;
        d = d > 0.0f ? l->constant * powf(d, l->exponent) : 0.0f;
    }
    else
    {
        d = l->constant * max(0.0f, n[0] * to[0] + n[1] * to[1] + n[2] * to[2]);
    }
    if (l->kind == LIGHT_SPOT)
    {
        h = -(to[0] * spot[0] + to[1] * spot[1] + to[2] * spot[2]);
        d *= h > 0.0f && h >= cosf(l->cone * (float)M_PI / 180.0f) ? powf(h, l->focus) : 0.0f;
    }
    q[3] = 1.0f;
    for (c = 0; c < 3; ++c)
        q[c] = max(0.0f, min(1.0f, d * l->color[c]));
    if (l->specular)
    {
        q[3] = max(q[0], max(q[1], q[2]));
        for (c = 0; c < 3; ++c)
            q[c] *= q[3];
    }
}

static HRESULT d2d_draw_light(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, const struct d2d_light *l,
        struct d2d_picture *out)
{
    static const float rad = M_PI / 180.0f;
    float ux = l->unit[0] * draw->scale, uy = l->unit[1] * draw->scale, a[3][3], v[4], far_[3], spot[3], d;
    BOOL plain = ux == 1.0f && uy == 1.0f;
    struct d2d_picture in, rough;
    RECT all = *need, from, grid;
    unsigned int c;
    int x, y, i, j;
    HRESULT hr;

    if (FAILED(hr = d2d_input_rect(draw, effect, 0, &from)))
        return hr;
    InflateRect(&all, 2 * ceilf(ux) + 1, 2 * ceilf(uy) + 1);
    if (!IntersectRect(&all, &all, &from))
        SetRectEmpty(&all);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    far_[0] = cosf(l->azimuth * rad) * cosf(l->elevation * rad);
    far_[1] = sinf(l->azimuth * rad) * cosf(l->elevation * rad);
    far_[2] = sinf(l->elevation * rad);
    for (c = 0, d = 0.0f; c < 3; ++c)
    {
        spot[c] = l->points_at[c] - l->position[c];
        d += spot[c] * spot[c];
    }
    for (c = 0, d = d > 0.0f ? sqrtf(d) : 1.0f; c < 3; ++c)
        spot[c] /= d;

    /* Steps other than a pixel: worked out for a smaller (or larger) picture, which is made to fit then. */
    grid = *need;
    if (!plain)
        SetRect(&grid, floorf(need->left / ux) - 1, floorf(need->top / uy) - 1, ceilf(need->right / ux) + 1, ceilf(need->bottom / uy) + 1);
    if (SUCCEEDED(hr = d2d_picture_init(&rough, &grid)))
    {
        for (y = grid.top; y < grid.bottom; ++y)
        {
            for (x = grid.left; x < grid.right; ++x)
            {
                for (j = 0; j < 3; ++j)
                {
                    for (i = 0; i < 3; ++i)
                    {
                        if (plain)
                            a[j][i] = d2d_picture_at(&in, max(from.left, min(from.right - 1, x + i - 1)),
                                    max(from.top, min(from.bottom - 1, y + j - 1)))[3];
                        else
                        {
                            d2d_picture_sample(&in, (x + i - 0.5f) * ux - 0.5f, (y + j - 0.5f) * uy - 0.5f, FALSE, v);
                            a[j][i] = v[3];
                        }
                    }
                }
                d2d_light_at(l, far_, spot, a, (x + 0.5f) * l->unit[0] * (plain ? 1.0f / draw->scale : 1.0f),
                        (y + 0.5f) * l->unit[1] * (plain ? 1.0f / draw->scale : 1.0f), d2d_picture_at(&rough, x, y));
            }
        }
        if (plain)
        {
            *out = rough;
            rough.pixels = NULL;
        }
        else if (SUCCEEDED(hr = d2d_picture_init(out, need)))
        {
            /* only the part over the input counts, its edge goes on outwards */
            int x0 = max(grid.left, (int)floorf(from.left / ux)), x1 = min(grid.right, (int)ceilf(from.right / ux)) - 1;
            int y0 = max(grid.top, (int)floorf(from.top / uy)), y1 = min(grid.bottom, (int)ceilf(from.bottom / uy)) - 1;

            for (y = need->top; y < need->bottom; ++y)
                for (x = need->left; x < need->right; ++x)
                    d2d_picture_sample(&rough, max(x0, min(x1, (x + 0.5f) / ux - 0.5f)), max(y0, min(y1, (y + 0.5f) / uy - 0.5f)),
                            FALSE, d2d_picture_at(out, x, y));
        }
        d2d_picture_free(&rough);
    }
    d2d_picture_free(&in);
    return hr;
}

/* Perlin's noise, exactly as SVG 1.1 describes it (feTurbulence) */
struct d2d_noise
{
    int lattice[256 + 256 + 2];
    float gradient[4][256 + 256 + 2][2];
};

static int d2d_noise_random(int seed)
{
    int r = 16807 * (seed % 127773) - 2836 * (seed / 127773);

    return r <= 0 ? r + 2147483647 : r;
}

static void d2d_noise_init(struct d2d_noise *n, int seed)
{
    int i, j, k, t;
    float s;

    if (seed <= 0)
        seed = -(seed % 2147483646) + 1;
    if (seed > 2147483646)
        seed = 2147483646;
    for (k = 0; k < 4; ++k)
    {
        for (i = 0; i < 256; ++i)
        {
            n->lattice[i] = i;
            for (j = 0; j < 2; ++j)
            {
                seed = d2d_noise_random(seed);
                n->gradient[k][i][j] = (float)((seed % 512) - 256) / 256.0f;
            }
            s = sqrtf(n->gradient[k][i][0] * n->gradient[k][i][0] + n->gradient[k][i][1] * n->gradient[k][i][1]);
            n->gradient[k][i][0] /= s;
            n->gradient[k][i][1] /= s;
        }
    }
    while (--i)
    {
        k = n->lattice[i];
        seed = d2d_noise_random(seed);
        n->lattice[i] = n->lattice[j = seed % 256];
        n->lattice[j] = k;
    }
    for (i = 0; i < 256 + 2; ++i)
    {
        n->lattice[256 + i] = n->lattice[i];
        for (k = 0; k < 4; ++k)
            for (t = 0; t < 2; ++t)
                n->gradient[k][256 + i][t] = n->gradient[k][i][t];
    }
}

static float d2d_noise_at(const struct d2d_noise *n, unsigned int channel, float vx, float vy, const int *stitch)
{
    int bx0, bx1, by0, by1, i, j;
    float rx, ry, sx, sy, a, b, u, v, t;
    const float *q;

    t = vx + 4096.0f;
    bx0 = (int)t;
    bx1 = bx0 + 1;
    rx = t - (int)t;
    t = vy + 4096.0f;
    by0 = (int)t;
    by1 = by0 + 1;
    ry = t - (int)t;
    if (stitch)
    {
        if (bx0 >= stitch[2]) bx0 -= stitch[0];
        if (bx1 >= stitch[2]) bx1 -= stitch[0];
        if (by0 >= stitch[3]) by0 -= stitch[1];
        if (by1 >= stitch[3]) by1 -= stitch[1];
    }
    bx0 &= 255;
    bx1 &= 255;
    by0 &= 255;
    by1 &= 255;
    i = n->lattice[bx0];
    j = n->lattice[bx1];
    sx = rx * rx * (3.0f - 2.0f * rx);
    sy = ry * ry * (3.0f - 2.0f * ry);
    q = n->gradient[channel][n->lattice[i + by0]];
    u = rx * q[0] + ry * q[1];
    q = n->gradient[channel][n->lattice[j + by0]];
    v = (rx - 1.0f) * q[0] + ry * q[1];
    a = u + sx * (v - u);
    q = n->gradient[channel][n->lattice[i + by1]];
    u = rx * q[0] + (ry - 1.0f) * q[1];
    q = n->gradient[channel][n->lattice[j + by1]];
    v = (rx - 1.0f) * q[0] + (ry - 1.0f) * q[1];
    b = u + sx * (v - u);
    return a + sy * (b - a);
}

static HRESULT d2d_draw_turbulence(struct d2d_effect_draw *draw, const RECT *need, const struct turbulence_properties *props,
        struct d2d_picture *out)
{
    BOOL sum = props->noise == 0 /* fractal sum */;
    float f[2] = {props->base_frequency[0], props->base_frequency[1]}, px, py, v, ratio, *q, s[4];
    int stitch[4] = {0}, now[4];
    struct d2d_noise *noise;
    unsigned int c, k;
    int x, y;
    HRESULT hr;

    if (!(noise = calloc(1, sizeof(*noise))))
        return E_OUTOFMEMORY;
    d2d_noise_init(noise, props->seed);
    if (props->stitchable)
    {
        for (c = 0; c < 2; ++c)
        {
            float w = props->size[c], lo, hi;

            if (!f[c] || !w)
                continue;
            lo = floorf(w * f[c]) / w;
            hi = ceilf(w * f[c]) / w;
            f[c] = lo && f[c] / lo < hi / f[c] ? lo : hi;
            stitch[c] = w * f[c] + 0.5f;
            stitch[2 + c] = props->offset[c] * f[c] + 4096 + stitch[c];
        }
    }
    if (SUCCEEDED(hr = d2d_picture_init(out, need)))
    {
        for (y = need->top; y < need->bottom; ++y)
        {
            for (x = need->left; x < need->right; ++x)
            {
                px = x / draw->scale;                                   /* (the corner of the pixel, not its middle) */
                py = y / draw->scale;
                for (c = 0; c < 4; ++c)
                {
                    float vx = px * f[0], vy = py * f[1];

                    memcpy(now, stitch, sizeof(now));
                    for (k = 0, ratio = 1.0f, s[c] = 0.0f; k < props->num_octaves; ++k)
                    {
                        v = d2d_noise_at(noise, c, vx, vy, props->stitchable ? now : NULL);
                        s[c] += (sum ? v : fabsf(v)) / ratio;
                        vx *= 2.0f;
                        vy *= 2.0f;
                        ratio *= 2.0f;
                        now[0] *= 2;
                        now[1] *= 2;
                        now[2] = 2 * now[2] - 4096;
                        now[3] = 2 * now[3] - 4096;
                    }
                    if (sum)
                        s[c] = (s[c] + 1.0f) / 2.0f;
                    s[c] = max(0.0f, min(1.0f, s[c]));
                }
                q = d2d_picture_at(out, x, y);
                q[3] = s[3];
                for (c = 0; c < 3; ++c)
                    q[c] = s[c] * s[3];
            }
        }
    }
    free(noise);
    return hr;
}

/* ---- turned in space: row vector (x, y, 1) times a matrix, divided by the third */

static BOOL d2d_space_invert(const float m[3][3], float r[3][3])
{
    float d = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
            + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    unsigned int i, j;

    if (fabsf(d) < 1e-12f)
        return FALSE;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            r[j][i] = (m[(i + 1) % 3][(j + 1) % 3] * m[(i + 2) % 3][(j + 2) % 3]
                    - m[(i + 1) % 3][(j + 2) % 3] * m[(i + 2) % 3][(j + 1) % 3]) / d;
    return TRUE;
}

static void d2d_space_point(const float m[3][3], float x, float y, float *px, float *py, float *w)
{
    *w = x * m[0][2] + y * m[1][2] + m[2][2];
    *px = (x * m[0][0] + y * m[1][0] + m[2][0]) / (*w ? *w : 1e-6f);
    *py = (x * m[0][1] + y * m[1][1] + m[2][1]) / (*w ? *w : 1e-6f);
}

/* the matrix of an effect in units: a box of the output for a box of the input */
static void d2d_space_box(const float m[3][3], const D2D1_RECT_F *r, float soft, D2D1_RECT_F *box)
{
    float x, y, w;
    unsigned int i;

    box->left = box->top = FLT_MAX;
    box->right = box->bottom = -FLT_MAX;
    for (i = 0; i < 4; ++i)
    {
        d2d_space_point(m, i & 1 ? r->right : r->left, i & 2 ? r->bottom : r->top, &x, &y, &w);
        if (w <= 0.0f)                                  /* behind the eye: as far as it goes */
        {
            box->left = box->top = -FLT_MAX;
            box->right = box->bottom = FLT_MAX;
            return;
        }
        box->left = min(box->left, x - soft);
        box->top = min(box->top, y - soft);
        box->right = max(box->right, x + soft);
        box->bottom = max(box->bottom, y + soft);
    }
}

static void d2d_matrix4_multiply(const float a[4][4], const float b[4][4], float out[4][4])
{
    unsigned int i, j, k;
    float r[4][4];

    for (i = 0; i < 4; ++i)
        for (j = 0; j < 4; ++j)
            for (r[i][j] = 0.0f, k = 0; k < 4; ++k)
                r[i][j] += a[i][k] * b[k][j];
    memcpy(out, r, sizeof(r));
}

static void d2d_matrix4_move(float m[4][4], float x, float y, float z)
{
    const float t[4][4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {x, y, z, 1.0f}};

    d2d_matrix4_multiply(m, t, m);
}

static void d2d_matrix4_turn(float m[4][4], unsigned int axis, float angle)
{
    float s = sinf(angle * (float)M_PI / 180.0f), c = cosf(angle * (float)M_PI / 180.0f);
    unsigned int a = (axis + 1) % 3, b = (axis + 2) % 3;
    float t[4][4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

    t[a][a] = t[b][b] = c;
    t[a][b] = s;
    t[b][a] = -s;
    d2d_matrix4_multiply(m, t, m);
}

/* FALSE: not one of these effects */
static BOOL d2d_effect_get_space(struct d2d_effect_draw *draw, struct d2d_effect *effect, REFCLSID id, float m[3][3],
        BOOL *nearest, BOOL *hard)
{
    float f[4][4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
    static const unsigned int row[3] = {0, 1, 3};
    unsigned int mode = 1, i, j;
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;

    if (IsEqualGUID(id, &CLSID_D2D13DTransform))
    {
        const struct _3d_transform_properties *props = d2d_effect_get_impl_properties(effect);

        memcpy(f, props->transform_matrix, sizeof(f));
        mode = props->interpolation_mode;
        border = props->border_mode;
    }
    else if (IsEqualGUID(id, &CLSID_D2D13DPerspectiveTransform))
    {
        float depth = 1000.0f, origin[2] = {0.0f}, local[3] = {0.0f}, global[3] = {0.0f}, middle[3] = {0.0f}, turn[3] = {0.0f};
        float eye[4][4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};

        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_INTERPOLATION_MODE, &mode, sizeof(mode));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_BORDER_MODE, &border, sizeof(border));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_DEPTH, &depth, sizeof(depth));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_PERSPECTIVE_ORIGIN, origin, sizeof(origin));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_LOCAL_OFFSET, local, sizeof(local));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_GLOBAL_OFFSET, global, sizeof(global));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION_ORIGIN, middle, sizeof(middle));
        d2d_effect_value(effect, D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION, turn, sizeof(turn));
        d2d_matrix4_move(f, local[0] - middle[0], local[1] - middle[1], local[2] - middle[2]);
        for (i = 0; i < 3; ++i)
            d2d_matrix4_turn(f, i, turn[i]);
        d2d_matrix4_move(f, middle[0] + global[0] - origin[0], middle[1] + global[1] - origin[1], middle[2] + global[2]);
        eye[2][3] = depth > 0.0f ? -1.0f / depth : 0.0f;
        d2d_matrix4_multiply(f, eye, f);
        d2d_matrix4_move(f, origin[0], origin[1], 0.0f);
    }
    else if (IsEqualGUID(id, &CLSID_D2D1DpiCompensation))
    {
        const struct dpi_compensation_properties *props = d2d_effect_get_impl_properties(effect);

        f[0][0] = props->input_dpi[0] > 0.0f ? 96.0f * draw->scale / props->input_dpi[0] : 1.0f;
        f[1][1] = props->input_dpi[1] > 0.0f ? 96.0f * draw->scale / props->input_dpi[1] : 1.0f;
        mode = props->interpolation_mode;
        border = props->border_mode;
    }
    else
        return FALSE;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            m[i][j] = f[row[i]][row[j]];
    *nearest = !mode;
    *hard = border == D2D1_BORDER_MODE_HARD;
    return TRUE;
}

static HRESULT d2d_draw_space(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, const float units[3][3],
        BOOL nearest, BOOL hard, struct d2d_picture *out)
{
    D2D1_RECT_F f = {need->left, need->top, need->right, need->bottom}, box;
    float m[3][3], back[3][3], x, y, w;
    struct d2d_picture in;
    RECT all, from;
    int i, j;
    HRESULT hr;

    /* in pixels */
    memcpy(m, units, sizeof(m));
    m[2][0] *= draw->scale;
    m[2][1] *= draw->scale;
    m[0][2] /= draw->scale;
    m[1][2] /= draw->scale;
    if (!d2d_space_invert(m, back))
    {
        SetRectEmpty(&all);
        return d2d_picture_init(out, &all);
    }
    if (FAILED(hr = d2d_input_rect(draw, effect, 0, &from)))
        return hr;
    d2d_space_box(back, &f, 0.0f, &box);
    d2d_rect_to_pixels(&all, &box);
    InflateRect(&all, 2, 2);
    if (!IntersectRect(&all, &all, &from))
        SetRectEmpty(&all);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    if (SUCCEEDED(hr = d2d_picture_init(out, need)))
    {
        for (j = need->top; j < need->bottom; ++j)
        {
            for (i = need->left; i < need->right; ++i)
            {
                d2d_space_point(back, i + 0.5f, j + 0.5f, &x, &y, &w);
                if (w <= 0.0f)
                    continue;
                if ((nearest || hard) && (x < in.left || x >= in.right || y < in.top || y >= in.bottom))
                    continue;
                if (nearest)
                    memcpy(d2d_picture_at(out, i, j), d2d_picture_at(&in, floorf(x), floorf(y)), 4 * sizeof(float));
                else
                    d2d_picture_sample(&in, x - 0.5f, y - 0.5f, hard, d2d_picture_at(out, i, j));
            }
        }
    }
    d2d_picture_free(&in);
    return hr;
}

/* brightness and colour of a video or a JPEG in two pictures */
static HRESULT d2d_draw_ycbcr(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const struct ycbcr_properties *props, struct d2d_picture *out)
{
    float sx = props->chroma_subsampling == D2D1_YCBCR_CHROMA_SUBSAMPLING_440 ? 1.0f
            : props->chroma_subsampling == D2D1_YCBCR_CHROMA_SUBSAMPLING_444 ? 1.0f : 0.5f;
    float sy = props->chroma_subsampling == D2D1_YCBCR_CHROMA_SUBSAMPLING_422
            || props->chroma_subsampling == D2D1_YCBCR_CHROMA_SUBSAMPLING_444 ? 1.0f : 0.5f;
    RECT r = {floorf(need->left * sx) - 1, floorf(need->top * sy) - 1, ceilf(need->right * sx) + 1, ceilf(need->bottom * sy) + 1};
    struct d2d_picture color;
    float v[4], y, *q;
    int i, j;
    HRESULT hr;

    if (FAILED(hr = d2d_draw_input(draw, effect, 0, need, out)))
        return hr;
    if (FAILED(hr = d2d_draw_input(draw, effect, 1, &r, &color)))
    {
        d2d_picture_free(out);
        return hr;
    }
    for (j = out->top; j < out->bottom; ++j)
    {
        for (i = out->left; i < out->right; ++i)
        {
            q = d2d_picture_at(out, i, j);
            d2d_picture_sample(&color, (i + 0.5f) * sx - 0.5f, (j + 0.5f) * sy - 0.5f, TRUE, v);
            y = q[0];
            v[0] -= 128.0f / 255.0f;
            v[1] -= 128.0f / 255.0f;
            q[0] = max(0.0f, min(1.0f, y + 1.402f * v[1]));
            q[1] = max(0.0f, min(1.0f, y - 0.344136f * v[0] - 0.714136f * v[1]));
            q[2] = max(0.0f, min(1.0f, y + 1.772f * v[0]));
            q[3] = 1.0f;
        }
    }
    d2d_picture_free(&color);
    return S_OK;
}

static HRESULT d2d_draw_color_management(struct d2d_picture *p, const struct color_management_properties *props)
{
    struct d2d_color_change *change;
    size_t k, n = d2d_picture_count(p);
    float *q = p->pixels, v[4];
    unsigned int c;
    HRESULT hr;

    if (FAILED(hr = d2d_color_change_create((ID2D1ColorContext *)props->source_color_context,
            (ID2D1ColorContext *)props->destination_color_context, &change)))
        return hr;
    for (k = 0; k < n; ++k, q += 4)
    {
        if (props->alpha_mode == 2 /* straight */)
        {
            d2d_color_change_apply(change, q);
            continue;
        }
        if (q[3] <= 0.0f)
            continue;
        d2d_straight(q, v);
        d2d_color_change_apply(change, v);
        for (c = 0; c < 3; ++c)
            q[c] = v[c] * q[3];
    }
    d2d_color_change_destroy(change);
    return S_OK;
}

/* It draws nothing: what it has counted can be read afterwards. */
static HRESULT d2d_draw_histogram(struct d2d_effect_draw *draw, struct d2d_effect *effect, struct histogram_properties *props,
        struct d2d_picture *out)
{
    unsigned int bins = props->num_bins, c = min(props->channel_select, 3), i;
    struct d2d_picture in;
    float *h, v[4];
    size_t k, n;
    RECT all;
    HRESULT hr;

    if (FAILED(hr = d2d_input_rect(draw, effect, 0, &all)) || FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;
    if ((h = calloc(bins, sizeof(*h))))
    {
        n = d2d_picture_count(&in);
        for (k = 0; k < n; ++k)
        {
            d2d_straight(in.pixels + k * 4, v);
            i = max(0.0f, min(1.0f, v[c])) * bins;
            h[min(i, bins - 1)] += 1.0f;
        }
        for (i = 0; n && i < bins; ++i)
            h[i] /= n;
        free(props->histogram_output.data);
        props->histogram_output.data = (BYTE *)h;
        props->histogram_output.size = bins * sizeof(*h);
    }
    d2d_picture_free(&in);
    SetRectEmpty(&all);
    return d2d_picture_init(out, &all);
}

/* a picture of WIC, turned as a camera says */
static HRESULT d2d_bitmap_source_open(struct bitmap_source_properties *props, UINT *width, UINT *height)
{
    IWICBitmapSource *source = NULL, *straight = NULL;
    IWICImagingFactory *factory;
    IWICBitmap *bitmap;
    HRESULT hr;

    *width = *height = 0;
    if (!props->wic_bitmap_source)
        return D2DERR_INVALID_GRAPH_CONFIGURATION;
    if (FAILED(hr = IUnknown_QueryInterface(props->wic_bitmap_source, &IID_IWICBitmapSource, (void **)&source)))
        return hr;
    if (SUCCEEDED(IWICBitmapSource_QueryInterface(source, &IID_IWICBitmap, (void **)&bitmap)))
    {
        /* its pixels lie in memory already */
        IWICBitmap_Release(bitmap);
    }
    else if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&factory)))
    {
        /* reading the file again for every picture would take long: kept from now on */
        if (SUCCEEDED(WICConvertBitmapSource(&GUID_WICPixelFormat32bppPBGRA, source, &straight)))
        {
            if (SUCCEEDED(IWICImagingFactory_CreateBitmapFromSource(factory, straight, WICBitmapCacheOnLoad, &bitmap)))
            {
                IUnknown_Release(props->wic_bitmap_source);
                props->wic_bitmap_source = (IUnknown *)bitmap;
                IWICBitmap_AddRef(bitmap);
                IWICBitmapSource_Release(source);
                source = (IWICBitmapSource *)bitmap;
            }
            IWICBitmapSource_Release(straight);
        }
        IWICImagingFactory_Release(factory);
    }
    hr = IWICBitmapSource_GetSize(source, width, height);
    IWICBitmapSource_Release(source);
    return hr;
}

static void d2d_bitmap_source_size(const struct bitmap_source_properties *props, UINT width, UINT height, float *w, float *h)
{
    BOOL side = props->orientation >= 5;

    *w = (side ? height : width) * props->scale[0];
    *h = (side ? width : height) * props->scale[1];
}

static HRESULT d2d_draw_bitmap_source(struct d2d_effect_draw *draw, struct bitmap_source_properties *props, const RECT *need,
        struct d2d_picture *out)
{
    float w, h, u, v, s, *q, sum[4], count;
    IWICBitmapSource *source, *plain;
    struct d2d_picture in;
    UINT width, height;
    unsigned int c, a, b;
    BYTE *bits, *p;
    size_t k, n;
    HRESULT hr;
    int x, y, steps;
    RECT all;

    if (FAILED(hr = d2d_bitmap_source_open(props, &width, &height)))
        return hr;
    if (FAILED(hr = IUnknown_QueryInterface(props->wic_bitmap_source, &IID_IWICBitmapSource, (void **)&source)))
        return hr;
    hr = WICConvertBitmapSource(props->alpha_mode == 2 /* straight */ ? &GUID_WICPixelFormat32bppBGRA
            : &GUID_WICPixelFormat32bppPBGRA, source, &plain);
    IWICBitmapSource_Release(source);
    if (FAILED(hr))
        return hr;
    SetRect(&all, 0, 0, width, height);
    if (SUCCEEDED(hr = d2d_picture_init(&in, &all)))
    {
        n = d2d_picture_count(&in);
        if (!(bits = malloc(n * 4 + 1)))
            hr = E_OUTOFMEMORY;
        else if (SUCCEEDED(hr = IWICBitmapSource_CopyPixels(plain, NULL, width * 4, n * 4, bits)))
        {
            for (k = 0, q = in.pixels, p = bits; k < n; ++k, q += 4, p += 4)
            {
                q[0] = p[2] / 255.0f;
                q[1] = p[1] / 255.0f;
                q[2] = p[0] / 255.0f;
                q[3] = p[3] / 255.0f;
            }
        }
        free(bits);
        if (SUCCEEDED(hr) && SUCCEEDED(hr = d2d_picture_init(out, need)))
        {
            d2d_bitmap_source_size(props, width, height, &w, &h);
            s = min(props->scale[0], props->scale[1]);
            steps = s < 0.99f ? min(8, (int)ceilf(1.0f / max(s, 0.01f))) : 1;     /* made smaller: the mean of several places */
            for (y = need->top; y < need->bottom; ++y)
            {
                for (x = need->left; x < need->right; ++x)
                {
                    memset(sum, 0, sizeof(sum));
                    count = steps * steps;
                    for (b = 0; b < steps; ++b)
                    {
                        for (a = 0; a < steps; ++a)
                        {
                            float t[4], px, py;

                            u = (x + (a + 0.5f) / steps) / draw->scale / w;     /* 0..1 of the finished picture */
                            v = (y + (b + 0.5f) / steps) / draw->scale / h;
                            switch (props->orientation)
                            {
                                case 2: px = 1.0f - u; py = v; break;               /* (5 and 7 are the other way round than in EXIF) */
                                case 3: px = 1.0f - u; py = 1.0f - v; break;
                                case 4: px = u; py = 1.0f - v; break;
                                case 5: px = 1.0f - v; py = 1.0f - u; break;
                                case 6: px = v; py = 1.0f - u; break;
                                case 7: px = v; py = u; break;
                                case 8: px = 1.0f - v; py = u; break;
                                default: px = u; py = v; break;
                            }
                            if (px < 0.0f || px >= 1.0f || py < 0.0f || py >= 1.0f)
                                continue;
                            d2d_picture_sample(&in, px * width - 0.5f, py * height - 0.5f, TRUE, t);
                            for (c = 0; c < 4; ++c)
                                sum[c] += t[c];
                        }
                    }
                    q = d2d_picture_at(out, x, y);
                    for (c = 0; c < 4; ++c)
                        q[c] = sum[c] / count;
                }
            }
        }
        d2d_picture_free(&in);
    }
    IWICBitmapSource_Release(plain);
    return hr;
}

/* Lights and shadows: what Windows makes of a grey area, for a strength of -1, -0.6, 0 (nothing), 0.3, 0.6 and 1, in steps of 17.  Colours follow their brightness.  Its way
 * with small bright or dark spots is not known; here each pixel stands for itself. */
static float d2d_tone(unsigned int which, float strength, float v)
{
    static const float at[] = {-1.0f, -0.6f, 0.0f, 0.3f, 0.6f, 1.0f};
    static const BYTE tone[2][6][16] =
    {
        {
            {0, 14, 25, 33, 38, 43, 46, 48, 51, 55, 61, 70, 85, 111, 159, 255},
            {0, 15, 27, 38, 46, 55, 63, 71, 80, 90, 103, 119, 140, 167, 204, 255},
            {0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255},
            {0, 19, 40, 62, 84, 106, 127, 146, 165, 182, 198, 213, 226, 237, 247, 255},
            {0, 22, 46, 72, 97, 121, 143, 164, 182, 199, 214, 226, 236, 245, 251, 255},
            {0, 24, 51, 79, 105, 130, 153, 174, 193, 209, 222, 233, 242, 249, 253, 255},
        },
        {
            {0, 5, 15, 29, 45, 64, 83, 103, 123, 143, 163, 183, 202, 220, 238, 255},
            {0, 7, 19, 34, 51, 70, 89, 108, 128, 147, 166, 185, 203, 221, 238, 255},
            {0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255},
            {0, 23, 41, 57, 73, 89, 105, 121, 138, 154, 171, 187, 204, 221, 238, 255},
            {0, 31, 48, 63, 78, 93, 108, 123, 139, 155, 171, 188, 204, 221, 238, 255},
            {0, 43, 58, 71, 84, 97, 111, 125, 140, 156, 171, 188, 204, 221, 238, 255},
        },
    };
    unsigned int i, k;
    float f, a, b;

    for (i = 0; i < ARRAY_SIZE(at) - 2 && strength > at[i + 1]; ++i) ;
    f = max(0.0f, min(1.0f, (strength - at[i]) / (at[i + 1] - at[i])));
    v = max(0.0f, min(1.0f, v)) * 15.0f;
    k = min((unsigned int)v, 14);
    v -= k;
    a = tone[which][i][k] * (1.0f - v) + tone[which][i][k + 1] * v;
    b = tone[which][i + 1][k] * (1.0f - v) + tone[which][i + 1][k + 1] * v;
    return (a * (1.0f - f) + b * f) / 255.0f;
}

static HRESULT d2d_draw_highlights(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const struct highlights_shadows_properties *props, struct d2d_picture *out)
{
    struct d2d_picture mask = {0};
    float v[4], l, m, *q, *b;
    unsigned int c;
    size_t k, n;
    HRESULT hr;

    if (FAILED(hr = d2d_draw_input(draw, effect, 0, need, out)))
        return hr;
    if (props->clarity && FAILED(hr = d2d_draw_blur(draw, effect, need, props->mask_blur_radius * 4.0f, 3, TRUE, FALSE, &mask)))
    {
        d2d_picture_free(out);
        return hr;
    }
    n = d2d_picture_count(out);
    for (k = 0, q = out->pixels; k < n; ++k, q += 4)
    {
        if (q[3] <= 0.0f)
            continue;
        d2d_straight(q, v);
        l = 0.299f * v[0] + 0.587f * v[1] + 0.114f * v[2];
        m = l;
        if (props->highlights)
            m = d2d_tone(0, props->highlights, m);
        if (props->shadows)
            m = d2d_tone(1, props->shadows, m);
        if (props->clarity)
        {
            b = d2d_picture_at(&mask, out->left + (int)(k % (out->right - out->left)), out->top + (int)(k / (out->right - out->left)));
            if (b[3] > 0.0f)
                m += props->clarity * 0.5f * (l - (0.299f * b[0] + 0.587f * b[1] + 0.114f * b[2]) / b[3]);
        }
        for (c = 0; c < 3; ++c)
            q[c] = max(0.0f, min(1.0f, v[c] + (m - l) * (l > 0.0f ? 0.5f + 0.5f * v[c] / l : 1.0f))) * q[3];
    }
    d2d_picture_free(&mask);
    return S_OK;
}

/* TRUE: one of the effects here (*hr and OUT are set) */
static BOOL d2d_draw_more(struct d2d_effect_draw *draw, struct d2d_effect *effect, const CLSID *id, const RECT *want,
        struct d2d_picture *out, HRESULT *hr)
{
    void *props = d2d_effect_get_impl_properties(effect);
    BOOL nearest = FALSE, hard = FALSE;
    unsigned int c;
    D2D1_RECT_F f;
    float m[3][3], *q;
    size_t k, n;
    RECT need, r;

    if (!d2d_effect_is_more(id))
        return FALSE;
    memset(out, 0, sizeof(*out));
    if (IsEqualGUID(id, &CLSID_D2D1Histogram))
    {
        *hr = d2d_draw_histogram(draw, effect, props, out);
        return TRUE;
    }
    if (IsEqualGUID(id, &CLSID_D2D1OpacityMetadata))
    {
        *hr = d2d_draw_input(draw, effect, 0, want, out);
        return TRUE;
    }

    /* only as far as the effect reaches: some of them make something out of nothing */
    if (FAILED(*hr = d2d_effect_get_extent(effect, draw->context, draw->scale, draw->depth, &f)))
        return TRUE;
    d2d_extent_to_pixels(draw, &f, &r);
    if (!IntersectRect(&need, &r, want))
    {
        SetRectEmpty(&need);
        *hr = d2d_picture_init(out, &need);
        return TRUE;
    }

    if (d2d_effect_get_space(draw, effect, id, m, &nearest, &hard))
        *hr = d2d_draw_space(draw, effect, &need, m, nearest, hard, out);
    else if (IsEqualGUID(id, &CLSID_D2D1Morphology))
        *hr = d2d_draw_morphology(draw, effect, &need, props, out);
    else if (IsEqualGUID(id, &CLSID_D2D1Border))
    {
        if (SUCCEEDED(*hr = d2d_input_rect(draw, effect, 0, &r)))
            *hr = d2d_draw_repeated(draw, effect, &need, &r, ((struct border_properties *)props)->edge_mode_x,
                    ((struct border_properties *)props)->edge_mode_y, out);
    }
    else if (IsEqualGUID(id, &CLSID_D2D1Tile))
    {
        d2d_extent_to_pixels(draw, (const D2D1_RECT_F *)((struct tile_properties *)props)->rect, &r);
        *hr = d2d_draw_repeated(draw, effect, &need, &r, EDGE_WRAP, EDGE_WRAP, out);
    }
    else if (IsEqualGUID(id, &CLSID_D2D1Atlas))
        *hr = d2d_draw_atlas(draw, effect, &need, (const D2D1_RECT_F *)((struct atlas_properties *)props)->input_rect, out);
    else if (IsEqualGUID(id, &CLSID_D2D1ConvolveMatrix))
        *hr = d2d_draw_convolve(draw, effect, &need, props, out);
    else if (IsEqualGUID(id, &CLSID_D2D1DisplacementMap))
        *hr = d2d_draw_displacement(draw, effect, &need, props, out);
    else if (IsEqualGUID(id, &CLSID_D2D1Turbulence))
        *hr = d2d_draw_turbulence(draw, &need, props, out);
    else if (IsEqualGUID(id, &CLSID_D2D1YCbCr))
        *hr = d2d_draw_ycbcr(draw, effect, &need, props, out);
    else if (IsEqualGUID(id, &CLSID_D2D1BitmapSource))
        *hr = d2d_draw_bitmap_source(draw, props, &need, out);
    else if (IsEqualGUID(id, &CLSID_D2D1HighlightsShadows))
        *hr = d2d_draw_highlights(draw, effect, &need, props, out);
    else if (IsEqualGUID(id, &CLSID_D2D1DistantDiffuse) || IsEqualGUID(id, &CLSID_D2D1DistantSpecular)
            || IsEqualGUID(id, &CLSID_D2D1PointDiffuse) || IsEqualGUID(id, &CLSID_D2D1PointSpecular)
            || IsEqualGUID(id, &CLSID_D2D1SpotDiffuse) || IsEqualGUID(id, &CLSID_D2D1SpotSpecular))
    {
        struct d2d_light l = {0};

        l.specular = IsEqualGUID(id, &CLSID_D2D1DistantSpecular) || IsEqualGUID(id, &CLSID_D2D1PointSpecular)
                || IsEqualGUID(id, &CLSID_D2D1SpotSpecular);
        c = 0;
        if (IsEqualGUID(id, &CLSID_D2D1DistantDiffuse) || IsEqualGUID(id, &CLSID_D2D1DistantSpecular))
        {
            l.kind = LIGHT_DISTANT;
            d2d_effect_value(effect, c++, &l.azimuth, sizeof(float));
            d2d_effect_value(effect, c++, &l.elevation, sizeof(float));
        }
        else
        {
            l.kind = LIGHT_POINT;
            d2d_effect_value(effect, c++, l.position, sizeof(l.position));
            if (IsEqualGUID(id, &CLSID_D2D1SpotDiffuse) || IsEqualGUID(id, &CLSID_D2D1SpotSpecular))
            {
                l.kind = LIGHT_SPOT;
                d2d_effect_value(effect, c++, l.points_at, sizeof(l.points_at));
                d2d_effect_value(effect, c++, &l.focus, sizeof(float));
                d2d_effect_value(effect, c++, &l.cone, sizeof(float));
            }
        }
        if (l.specular)
            d2d_effect_value(effect, c++, &l.exponent, sizeof(float));
        d2d_effect_value(effect, c++, &l.constant, sizeof(float));
        d2d_effect_value(effect, c++, &l.surface, sizeof(float));
        d2d_effect_value(effect, c++, l.color, sizeof(l.color));
        l.unit[0] = l.unit[1] = 1.0f;
        d2d_effect_value(effect, c, l.unit, sizeof(l.unit));
        *hr = d2d_draw_light(draw, effect, &need, &l, out);
    }
    else if (SUCCEEDED(*hr = d2d_draw_input(draw, effect, 0, &need, out)))
    {
        if (FAILED(*hr = d2d_picture_fit(out, &need)))
            return TRUE;
        n = d2d_picture_count(out);
        if (IsEqualGUID(id, &CLSID_D2D1ColorManagement))
            *hr = d2d_draw_color_management(out, props);
        else if (IsEqualGUID(id, &CLSID_D2D1LuminanceToAlpha))
        {
            for (k = 0, q = out->pixels; k < n; ++k, q += 4)
            {
                float v[4];

                d2d_straight(q, v);
                q[3] = 0.2125f * v[0] + 0.7154f * v[1] + 0.0721f * v[2];
                q[0] = q[1] = q[2] = 0.0f;
            }
        }
        else if (IsEqualGUID(id, &CLSID_D2D1Premultiply) || IsEqualGUID(id, &CLSID_D2D1UnPremultiply))
        {
            hard = IsEqualGUID(id, &CLSID_D2D1UnPremultiply);
            for (k = 0, q = out->pixels; k < n; ++k, q += 4)
                for (c = 0; c < 3; ++c)
                    q[c] = !hard ? q[c] * q[3] : q[3] > 0.0f ? q[c] / q[3] : 0.0f;
        }
        else
            d2d_picture_transfer(out, id, props);
    }
    return TRUE;
}

/* how far one of these effects reaches; R: its (first) input */
static void d2d_more_extent(struct d2d_effect *effect, struct d2d_device_context *context, float scale, const CLSID *id, D2D1_RECT_F *r)
{
    void *props = d2d_effect_get_impl_properties(effect);
    struct d2d_effect_draw draw = {context, scale, 0};
    BOOL nearest = FALSE, hard = FALSE;
    D2D1_RECT_F q = *r;
    float m[3][3], f;

    if (IsEqualGUID(id, &CLSID_D2D1Histogram))
        memset(r, 0, sizeof(*r));
    else if (IsEqualGUID(id, &CLSID_D2D1Border) || IsEqualGUID(id, &CLSID_D2D1Tile))
    {
        r->left = r->top = -FLT_MAX;
        r->right = r->bottom = FLT_MAX;
    }
    else if (IsEqualGUID(id, &CLSID_D2D1Atlas))
    {
        const float *in = ((struct atlas_properties *)props)->input_rect;

        r->left = max(q.left - in[0], 0.0f);
        r->top = max(q.top - in[1], 0.0f);
        r->right = max(min(q.right, in[2]) - in[0], r->left);
        r->bottom = max(min(q.bottom, in[3]) - in[1], r->top);
    }
    else if (IsEqualGUID(id, &CLSID_D2D1Turbulence))
    {
        const struct turbulence_properties *t = props;

        r->left = t->offset[0];
        r->top = t->offset[1];
        r->right = t->offset[0] + t->size[0];
        r->bottom = t->offset[1] + t->size[1];
    }
    else if (IsEqualGUID(id, &CLSID_D2D1BitmapSource))
    {
        UINT width, height;

        memset(r, 0, sizeof(*r));
        if (SUCCEEDED(d2d_bitmap_source_open(props, &width, &height)))
            d2d_bitmap_source_size(props, width, height, &r->right, &r->bottom);
    }
    else if (!(r->left < r->right) || r->left <= -FLT_MAX || r->right >= FLT_MAX)
        return;
    else if (IsEqualGUID(id, &CLSID_D2D1Morphology))
    {
        const struct morphology_properties *p = props;
        int w = max(1, (int)(p->width * scale + 0.5f)), h = max(1, (int)(p->height * scale + 0.5f));

        if (p->mode == 1 /* dilate */)
        {
            r->left -= ((w - 1) / 2) / scale;
            r->right += (w / 2) / scale;
            r->top -= ((h - 1) / 2) / scale;
            r->bottom += (h / 2) / scale;
        }
        else
        {
            r->left += (w / 2) / scale;
            r->right -= ((w - 1) / 2) / scale;
            r->top += (h / 2) / scale;
            r->bottom -= ((h - 1) / 2) / scale;
            r->right = max(r->left, r->right);
            r->bottom = max(r->top, r->bottom);
        }
    }
    else if (IsEqualGUID(id, &CLSID_D2D1ConvolveMatrix))
    {
        const struct convolve_matrix_properties *p = props;

        if (p->border_mode == D2D1_BORDER_MODE_HARD)
            return;
        f = (p->kernel_size_x - 1) / 2.0f;
        r->left -= ceilf((f + p->kernel_offset[0]) * p->kernel_unit_length[0] * scale) / scale;
        r->right += ceilf((f - p->kernel_offset[0]) * p->kernel_unit_length[0] * scale) / scale;
        f = (p->kernel_size_y - 1) / 2.0f;
        r->top -= ceilf((f + p->kernel_offset[1]) * p->kernel_unit_length[1] * scale) / scale;
        r->bottom += ceilf((f - p->kernel_offset[1]) * p->kernel_unit_length[1] * scale) / scale;
    }
    else if (IsEqualGUID(id, &CLSID_D2D1DisplacementMap))
    {
        f = ceilf(fabsf(((struct displacement_map_properties *)props)->scale) * scale / 2.0f) / scale;
        r->left -= f;
        r->top -= f;
        r->right += f;
        r->bottom += f;
    }
    else if (d2d_effect_get_space(&draw, effect, id, m, &nearest, &hard))
    {
        d2d_space_box(m, &q, nearest || hard ? 0.0f : 0.01f / scale, r);        /* a soft edge on a whole pixel reaches into the next one */
        if (r->left > -FLT_MAX && r->right < FLT_MAX)
        {
            r->left = floorf(r->left * scale + 0.0001f) / scale;
            r->top = floorf(r->top * scale + 0.0001f) / scale;
            r->right = ceilf(r->right * scale - 0.0001f) / scale;
            r->bottom = ceilf(r->bottom * scale - 0.0001f) / scale;
        }
    }
}

static HRESULT d2d_draw_effect(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, struct d2d_picture *out)
{
    D2D1_MATRIX_3X2_F matrix;
    struct d2d_way way;
    float m[5][4] = {{0.0f}}, v[4] = {0.0f, 0.0f, 0.0f, 1.0f}, f = 0.0f, *q;
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;
    unsigned int mode = 0, i, c;
    BOOL clamp = FALSE;
    size_t k, n;
    HRESULT hr;
    CLSID id;

    if (FAILED(hr = d2d_effect_value(effect, D2D1_PROPERTY_CLSID, &id, sizeof(id))))
        return hr;

    if (d2d_draw_more(draw, effect, &id, need, out, &hr))
        return hr;
    if (IsEqualGUID(&id, &CLSID_D2D1Flood))
    {
        d2d_effect_value(effect, D2D1_FLOOD_PROP_COLOR, v, sizeof(v));
        if (FAILED(hr = d2d_picture_init(out, need)))
            return hr;
        for (k = 0, n = d2d_picture_count(out); k < n; ++k)
            memcpy(&out->pixels[k * 4], v, sizeof(v));
        return S_OK;
    }
    if (IsEqualGUID(&id, &CLSID_D2D1Shadow))
    {
        f = 3.0f;
        d2d_effect_value(effect, D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, &f, sizeof(f));
        d2d_effect_value(effect, D2D1_SHADOW_PROP_COLOR, v, sizeof(v));
        if (FAILED(hr = d2d_draw_blur(draw, effect, need, f, 3, FALSE, TRUE, out)))
            return hr;
        for (k = 0, n = d2d_picture_count(out), q = out->pixels; k < n; ++k, q += 4)
        {
            q[3] *= v[3];
            for (c = 0; c < 3; ++c)
                q[c] = v[c] * q[3];
        }
        return S_OK;
    }
    if (IsEqualGUID(&id, &CLSID_D2D1GaussianBlur))
    {
        f = 3.0f;
        d2d_effect_value(effect, D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, &f, sizeof(f));
        d2d_effect_value(effect, D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, &border, sizeof(border));
        return d2d_draw_blur(draw, effect, need, f, 3, border == D2D1_BORDER_MODE_HARD, FALSE, out);
    }
    if (IsEqualGUID(&id, &CLSID_D2D1DirectionalBlur))
        return d2d_draw_directional_blur(draw, effect, need, out);
    if (d2d_effect_get_matrix(effect, &id, &matrix, &way))
        return d2d_draw_transform(draw, effect, need, &matrix, &way, out);
    if (IsEqualGUID(&id, &CLSID_D2D1Crop))
        return d2d_draw_crop(draw, effect, need, out);

    if (effect->impl && !effect->input_count)
    {
        RECT nothing = {0, 0, 0, 0};

        FIXME("The effect %s is not drawn.\n", debugstr_guid(&id));
        return d2d_picture_init(out, &nothing);
    }
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, need, out)))
        return hr;

    if (IsEqualGUID(&id, &CLSID_D2D1Composite) || IsEqualGUID(&id, &CLSID_D2D1Blend)
            || IsEqualGUID(&id, &CLSID_D2D1ArithmeticComposite))
    {
        for (i = 1; SUCCEEDED(hr) && i < effect->input_count; ++i)
            hr = d2d_draw_pair(draw, effect, i, &id, need, out);
        return hr;
    }

    /* The others change the colour of each pixel on its own. */
    m[3][3] = 1.0f;
    if (IsEqualGUID(&id, &CLSID_D2D1ColorMatrix))
    {
        mode = D2D1_COLORMATRIX_ALPHA_MODE_PREMULTIPLIED;
        m[0][0] = m[1][1] = m[2][2] = 1.0f;
        d2d_effect_value(effect, D2D1_COLORMATRIX_PROP_COLOR_MATRIX, m, sizeof(m));
        d2d_effect_value(effect, D2D1_COLORMATRIX_PROP_ALPHA_MODE, &mode, sizeof(mode));
        d2d_effect_value(effect, D2D1_COLORMATRIX_PROP_CLAMP_OUTPUT, &clamp, sizeof(clamp));
        d2d_picture_color_matrix(out, m, mode == D2D1_COLORMATRIX_ALPHA_MODE_STRAIGHT, clamp);
    }
    else if (IsEqualGUID(&id, &CLSID_D2D1Grayscale))
    {
        for (c = 0; c < 3; ++c)
        {
            m[0][c] = 0.299f;
            m[1][c] = 0.587f;
            m[2][c] = 0.114f;
        }
        d2d_picture_color_matrix(out, m, TRUE, FALSE);
    }
    else if (IsEqualGUID(&id, &CLSID_D2D1Saturation))
    {
        f = 0.5f;
        d2d_effect_value(effect, D2D1_SATURATION_PROP_SATURATION, &f, sizeof(f));
        for (c = 0; c < 3; ++c)
        {
            m[0][c] = 0.213f * (1.0f - f);
            m[1][c] = 0.715f * (1.0f - f);
            m[2][c] = 0.072f * (1.0f - f);
            m[c][c] += f;
        }
        d2d_picture_color_matrix(out, m, TRUE, FALSE);
    }
    else if (IsEqualGUID(&id, &CLSID_D2D1HueRotation))
    {
        static const float l[3] = {0.213f, 0.715f, 0.072f};
        static const float turn[3][3] = {{-0.213f, 0.143f, -0.787f}, {-0.715f, 0.140f, 0.715f}, {0.928f, -0.283f, 0.072f}};
        float s, co;
        unsigned int row;

        d2d_effect_value(effect, D2D1_HUEROTATION_PROP_ANGLE, &f, sizeof(f));
        s = sinf(f * (float)M_PI / 180.0f);
        co = cosf(f * (float)M_PI / 180.0f);
        for (row = 0; row < 3; ++row)
            for (c = 0; c < 3; ++c)
                m[row][c] = l[row] + co * ((row == c ? 1.0f : 0.0f) - l[row]) + s * turn[row][c];
        d2d_picture_color_matrix(out, m, TRUE, FALSE);
    }
    else
    {
        FIXME("The effect %s is left out, its input is shown as it is.\n", debugstr_guid(&id));
    }
    return S_OK;
}

/* MyOS (0293): a dot of such a picture is a unit, not a pixel as with bitmaps */
static HRESULT d2d_draw_placed_bitmap(struct d2d_effect_draw *draw, const struct d2d_placed_bitmap *placed, const RECT *need,
        struct d2d_picture *out)
{
    D2D1_MATRIX_3X2_F m = placed->matrix, scale = {{{draw->scale, 0.0f, 0.0f, draw->scale, 0.0f, 0.0f}}}, back;
    struct d2d_picture in;
    struct d2d_way way;
    D2D1_RECT_F f;
    RECT image, all, r;
    HRESULT hr;

    d2d_matrix_multiply(&m, &scale);
    if (!placed->bitmap || !d2d_matrix_invert(&back, &m))
    {
        SetRectEmpty(&all);
        return d2d_picture_init(out, &all);
    }
    if (m._11 == 1.0f && m._22 == 1.0f && !m._12 && !m._21)
        return d2d_draw_bitmap(draw, placed->bitmap, need, out);
    d2d_way_init(&way, placed->mode, TRUE, 0.0f);
    if (!m._12 && !m._21)
        return d2d_draw_bitmap_scaled(draw, placed->bitmap, &m, &back, &way, need, out);
    SetRect(&image, 0, 0, placed->bitmap->pixel_size.width, placed->bitmap->pixel_size.height);
    f.left = f.top = 0.0f;
    f.right = image.right;
    f.bottom = image.bottom;
    d2d_way_extent(&way, &m, &f, &r);
    if (!IntersectRect(&r, &r, need))
        SetRectEmpty(&r);
    d2d_way_source(&way, &back, &r, &all);
    if (SUCCEEDED(hr = d2d_draw_bitmap(draw, placed->bitmap, &all, &in)))
        hr = d2d_turn_picture(&in, &image, &back, &way, &r, out);
    d2d_picture_free(&in);
    return hr;
}

static HRESULT d2d_draw_image(struct d2d_effect_draw *draw, ID2D1Image *image, const RECT *need, struct d2d_picture *out)
{
    ID2D1CommandList *command_list;
    struct d2d_placed_bitmap placed;
    struct d2d_effect *effect;
    ID2D1Bitmap *bitmap;
    HRESULT hr;

    memset(out, 0, sizeof(*out));
    if ((effect = d2d_effect_from_image(image)))
    {
        if (draw->depth >= MAX_DEPTH)
            return D2DERR_CYCLIC_GRAPH;
        ++draw->depth;
        hr = d2d_draw_effect(draw, effect, need, out);
        --draw->depth;
    }
    else if (d2d_image_get_placed_bitmap(image, draw->scale, &placed))
    {
        hr = d2d_draw_placed_bitmap(draw, &placed, need, out);
    }
    else if (SUCCEEDED(ID2D1Image_QueryInterface(image, &IID_ID2D1Bitmap, (void **)&bitmap)))
    {
        hr = d2d_draw_bitmap(draw, unsafe_impl_from_ID2D1Bitmap(bitmap), need, out);
        ID2D1Bitmap_Release(bitmap);
    }
    else if (SUCCEEDED(ID2D1Image_QueryInterface(image, &IID_ID2D1CommandList, (void **)&command_list)))
    {
        hr = d2d_draw_command_list(draw, unsafe_impl_from_ID2D1CommandList(command_list), need, out);
        ID2D1CommandList_Release(command_list);
    }
    else
    {
        FIXME("Unhandled image %p.\n", image);
        hr = E_NOTIMPL;
    }
    if (FAILED(hr))
        d2d_picture_free(out);
    return hr;
}

/* a picture as a bitmap of the size of PART (which covers it) */
static HRESULT d2d_picture_to_bitmap(const struct d2d_picture *p, struct d2d_device_context *context, float scale, const RECT *part,
        struct d2d_bitmap **bitmap)
{
    int width = p->right - p->left, x, y;
    D2D1_BITMAP_PROPERTIES1 desc;
    D2D1_SIZE_U size;
    const float *q;
    BYTE *bits, *b;
    HRESULT hr;

    size.width = part->right - part->left;
    size.height = part->bottom - part->top;
    if (!(bits = calloc((size_t)size.width * size.height, 4)))
        return E_OUTOFMEMORY;
    for (y = p->top; y < p->bottom; ++y)
    {
        q = p->pixels + (size_t)(y - p->top) * width * 4;
        b = bits + ((size_t)(y - part->top) * size.width + (p->left - part->left)) * 4;
        for (x = 0; x < width; ++x, q += 4, b += 4)
        {
            b[0] = max(0.0f, min(1.0f, q[2])) * 255.0f + 0.5f;
            b[1] = max(0.0f, min(1.0f, q[1])) * 255.0f + 0.5f;
            b[2] = max(0.0f, min(1.0f, q[0])) * 255.0f + 0.5f;
            b[3] = max(0.0f, min(1.0f, q[3])) * 255.0f + 0.5f;
        }
    }

    memset(&desc, 0, sizeof(desc));
    desc.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    desc.dpiX = desc.dpiY = 96.0f * scale;
    hr = d2d_bitmap_create(context, size, bits, size.width * 4, &desc, bitmap);
    free(bits);
    return hr;
}

/* What of an effect lies in NEED (pixels) as a bitmap; its corner lies at LEFT, TOP.  No bitmap when there is nothing. */
HRESULT d2d_effect_render(struct d2d_effect *effect, struct d2d_device_context *context, float scale, const RECT *need,
        struct d2d_bitmap **bitmap, int *left, int *top)
{
    struct d2d_effect_draw draw = {context, scale, 0};
    struct d2d_picture p;
    HRESULT hr;
    RECT all;

    *bitmap = NULL;
    if (FAILED(hr = d2d_draw_image(&draw, &effect->ID2D1Image_iface, need, &p)))
        return hr;
    SetRect(&all, p.left, p.top, p.right, p.bottom);
    if (!IsRectEmpty(&all))
        hr = d2d_picture_to_bitmap(&p, context, scale, &all, bitmap);
    *left = p.left;
    *top = p.top;
    d2d_picture_free(&p);
    return hr;
}

/* MyOS (0293): for brushes */
HRESULT d2d_image_render_part(ID2D1Image *image, struct d2d_device_context *context, float scale, const RECT *part,
        struct d2d_bitmap **bitmap)
{
    struct d2d_effect_draw draw = {context, scale, 0};
    struct d2d_picture p;
    HRESULT hr;

    *bitmap = NULL;
    if ((UINT64)(part->right - part->left) * (part->bottom - part->top) > 1u << 26)
        return D2DERR_MAX_TEXTURE_SIZE_EXCEEDED;
    if (SUCCEEDED(hr = d2d_draw_image(&draw, image, part, &p)))
        hr = d2d_picture_to_bitmap(&p, context, scale, part, bitmap);
    d2d_picture_free(&p);
    return hr;
}

/* MyOS (0293): brightness and two colours, as cameras and films give them */
HRESULT d2d_bitmap_create_from_planes(struct d2d_device_context *context, struct d2d_bitmap **planes, unsigned int count,
        DXGI_COLOR_SPACE_TYPE color_space, struct d2d_bitmap **bitmap)
{
    float kr = 0.2126f, kb = 0.0722f, y0 = 0.0f, ys = 1.0f, cs = 1.0f, l, u, v, r, g, b;
    struct d2d_effect_draw draw = {context, 1.0f, 0};
    struct d2d_picture p[3] = {{0}};
    unsigned int i, x, y, shift_x, shift_y;
    HRESULT hr = S_OK;
    float *q, *c;
    RECT all;

    *bitmap = NULL;
    switch (color_space)
    {
        case DXGI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601:
        case DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601:
            kr = 0.299f;
            kb = 0.114f;
            break;
        case DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601:
            kr = 0.299f;
            kb = 0.114f;
            /* fall through */
        case DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709:
            y0 = 16.0f / 255.0f;
            ys = 255.0f / 219.0f;
            cs = 255.0f / 224.0f;
            break;
        case DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709:
            break;
        default:
            FIXME("Colour space %#x.\n", color_space);
            return E_INVALIDARG;
    }
    for (i = 0; i < count && SUCCEEDED(hr); ++i)
    {
        SetRect(&all, 0, 0, planes[i]->pixel_size.width, planes[i]->pixel_size.height);
        hr = d2d_draw_bitmap(&draw, planes[i], &all, &p[i]);
    }
    if (SUCCEEDED(hr) && p[1].right && p[1].bottom)
    {
        shift_x = max(1, p[0].right / p[1].right);
        shift_y = max(1, p[0].bottom / p[1].bottom);
        for (y = 0, q = p[0].pixels; y < p[0].bottom; ++y)
        {
            for (x = 0; x < p[0].right; ++x, q += 4)
            {
                c = d2d_picture_at(&p[1], min(x / shift_x, p[1].right - 1), min(y / shift_y, p[1].bottom - 1));
                l = (q[0] - y0) * ys;
                u = (c[0] - 128.0f / 255.0f) * cs;
                if (count > 2)
                    c = d2d_picture_at(&p[2], min(x / shift_x, p[2].right - 1), min(y / shift_y, p[2].bottom - 1)) - 1;
                v = (c[1] - 128.0f / 255.0f) * cs;
                r = l + 2.0f * (1.0f - kr) * v;
                b = l + 2.0f * (1.0f - kb) * u;
                g = (l - kr * r - kb * b) / (1.0f - kr - kb);
                q[0] = r;
                q[1] = g;
                q[2] = b;
                q[3] = 1.0f;
            }
        }
        SetRect(&all, 0, 0, p[0].right, p[0].bottom);
        hr = d2d_picture_to_bitmap(&p[0], context, 1.0f, &all, bitmap);
    }
    for (i = 0; i < count; ++i)
        d2d_picture_free(&p[i]);
    return hr;
}

static HRESULT d2d_image_get_extent(ID2D1Image *image, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r);

/* how far an effect reaches, in units */
HRESULT d2d_effect_get_extent(struct d2d_effect *effect, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r)
{
    D2D1_MATRIX_3X2_F matrix;
    struct d2d_way way;
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;
    ID2D1Image *image;
    D2D1_RECT_F q;
    unsigned int i;
    HRESULT hr;
    CLSID id;

    if (depth >= MAX_DEPTH)
        return D2DERR_CYCLIC_GRAPH;
    if (FAILED(hr = d2d_effect_value(effect, D2D1_PROPERTY_CLSID, &id, sizeof(id))))
        return hr;
    if (IsEqualGUID(&id, &CLSID_D2D1Flood))
    {
        r->left = r->top = -FLT_MAX;
        r->right = r->bottom = FLT_MAX;
        return S_OK;
    }
    if (!effect->input_count && d2d_effect_is_more(&id))
    {
        memset(r, 0, sizeof(*r));
        d2d_more_extent(effect, context, scale, &id, r);
        return S_OK;
    }
    for (i = 0; i < max(effect->input_count, 1); ++i)
    {
        ID2D1Effect_GetInput(&effect->ID2D1Effect_iface, i, &image);
        if (!image)
            return D2DERR_INVALID_GRAPH_CONFIGURATION;
        hr = d2d_image_get_extent(image, context, scale, depth + 1, i ? &q : r);
        ID2D1Image_Release(image);
        if (FAILED(hr))
            return hr;
        if (i)
        {
            r->left = min(r->left, q.left);
            r->top = min(r->top, q.top);
            r->right = max(r->right, q.right);
            r->bottom = max(r->bottom, q.bottom);
        }
    }

    if (IsEqualGUID(&id, &CLSID_D2D1Shadow) || IsEqualGUID(&id, &CLSID_D2D1GaussianBlur))
    {
        float f = 3.0f;

        d2d_effect_value(effect, 0, &f, sizeof(f));
        if (IsEqualGUID(&id, &CLSID_D2D1GaussianBlur))
            d2d_effect_value(effect, D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, &border, sizeof(border));
        if (border == D2D1_BORDER_MODE_SOFT && r->left < r->right)
        {
            f = d2d_blur_get_radius(max(f, 0.0f) * scale) / scale;
            r->left -= f;
            r->top -= f;
            r->right += f;
            r->bottom += f;
        }
    }
    else if (IsEqualGUID(&id, &CLSID_D2D1Crop))
    {
        D2D1_RECT_F cut = {0.0f, 0.0f, 0.0f, 0.0f};

        d2d_effect_value(effect, D2D1_CROP_PROP_RECT, &cut, sizeof(cut));
        r->left = max(r->left, cut.left);
        r->top = max(r->top, cut.top);
        r->right = min(r->right, cut.right);
        r->bottom = min(r->bottom, cut.bottom);
    }
    else if (d2d_effect_get_matrix(effect, &id, &matrix, &way))
    {
        if (r->left > -FLT_MAX && r->right < FLT_MAX && r->left < r->right && !(d2d_matrix_is_whole_move(&matrix) && scale == 1.0f
                && matrix._31 == 0.0f && matrix._32 == 0.0f))
        {
            RECT pixels;

            q.left = r->left * scale;
            q.top = r->top * scale;
            q.right = r->right * scale;
            q.bottom = r->bottom * scale;
            matrix._31 *= scale;
            matrix._32 *= scale;
            d2d_way_extent(&way, &matrix, &q, &pixels);
            r->left = pixels.left / scale;
            r->top = pixels.top / scale;
            r->right = pixels.right / scale;
            r->bottom = pixels.bottom / scale;
        }
    }
    else if (d2d_effect_is_more(&id))
    {
        d2d_more_extent(effect, context, scale, &id, r);
    }
    return S_OK;
}

static HRESULT d2d_image_get_extent(ID2D1Image *image, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r)
{
    struct d2d_placed_bitmap placed;
    struct d2d_effect *effect;
    ID2D1Bitmap *bitmap;
    D2D1_SIZE_U size;

    if ((effect = d2d_effect_from_image(image)))
        return d2d_effect_get_extent(effect, context, scale, depth, r);
    if (d2d_image_get_placed_bitmap(image, scale, &placed))     /* MyOS (0293) */
    {
        r->left = min(0.0f, placed.size.width);
        r->top = min(0.0f, placed.size.height);
        r->right = max(0.0f, placed.size.width);
        r->bottom = max(0.0f, placed.size.height);
        return S_OK;
    }
    if (FAILED(ID2D1Image_QueryInterface(image, &IID_ID2D1Bitmap, (void **)&bitmap)))
        return ID2D1DeviceContext6_GetImageLocalBounds(&context->ID2D1DeviceContext6_iface, image, r);
    /* Its resolution does not count in an effect. */
    size = ID2D1Bitmap_GetPixelSize(bitmap);
    ID2D1Bitmap_Release(bitmap);
    r->left = r->top = 0.0f;
    r->right = size.width / scale;
    r->bottom = size.height / scale;
    return S_OK;
}
