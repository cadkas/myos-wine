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

static HRESULT d2d_draw_bitmap(struct d2d_effect_draw *draw, struct d2d_bitmap *bitmap, const RECT *need,
        struct d2d_picture *out)
{
    ID3D11Device1 *device = draw->context->d3d_device;
    RECT r = {0, 0, bitmap->pixel_size.width, bitmap->pixel_size.height};
    ID3D11DeviceContext *d3d_context;
    D3D11_MAPPED_SUBRESOURCE map;
    ID3D11Texture2D *staging;
    D3D11_TEXTURE2D_DESC desc;
    int x, y, width, height;
    D3D11_BOX box;
    HRESULT hr;

    IntersectRect(&r, &r, need);
    if (FAILED(hr = d2d_picture_init(out, &r)))
        return hr;
    if (!(width = out->right - out->left) || !(height = out->bottom - out->top))
        return S_OK;

    memset(&desc, 0, sizeof(desc));
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = bitmap->format.format;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(hr = ID3D11Device1_CreateTexture2D(device, &desc, NULL, &staging)))
        return hr;
    ID3D11Device1_GetImmediateContext(device, &d3d_context);
    box.left = r.left;
    box.top = r.top;
    box.right = r.right;
    box.bottom = r.bottom;
    box.front = 0;
    box.back = 1;
    ID3D11DeviceContext_CopySubresourceRegion(d3d_context, (ID3D11Resource *)staging, 0, 0, 0, 0, bitmap->resource, 0, &box);
    if (SUCCEEDED(hr = ID3D11DeviceContext_Map(d3d_context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
    {
        for (y = 0; y < height; ++y)
        {
            const BYTE *src = (const BYTE *)map.pData + (size_t)y * map.RowPitch;
            float *dst = out->pixels + (size_t)y * width * 4;

            for (x = 0; x < width; ++x, dst += 4)
            {
                switch (desc.Format)
                {
                    case DXGI_FORMAT_B8G8R8A8_UNORM:
                    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                    case DXGI_FORMAT_B8G8R8X8_UNORM:
                    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
                        dst[0] = src[x * 4 + 2] / 255.0f;
                        dst[1] = src[x * 4 + 1] / 255.0f;
                        dst[2] = src[x * 4] / 255.0f;
                        dst[3] = desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM || desc.Format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB
                                ? 1.0f : src[x * 4 + 3] / 255.0f;
                        break;
                    case DXGI_FORMAT_R8G8B8A8_UNORM:
                    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                        dst[0] = src[x * 4] / 255.0f;
                        dst[1] = src[x * 4 + 1] / 255.0f;
                        dst[2] = src[x * 4 + 2] / 255.0f;
                        dst[3] = src[x * 4 + 3] / 255.0f;
                        break;
                    case DXGI_FORMAT_A8_UNORM:
                        dst[3] = src[x] / 255.0f;
                        break;
                    case DXGI_FORMAT_R8_UNORM:
                        dst[0] = src[x] / 255.0f;
                        dst[3] = 1.0f;
                        break;
                    case DXGI_FORMAT_R32G32B32A32_FLOAT:
                        memcpy(dst, &src[x * 16], 16);
                        break;
                    case DXGI_FORMAT_R16G16B16A16_FLOAT:
                    {
                        unsigned int i;

                        for (i = 0; i < 4; ++i)
                        {
                            UINT16 h = ((const UINT16 *)src)[x * 4 + i];
                            int e = h >> 10 & 31;
                            float m = h & 1023;

                            m = e ? ldexpf(1024.0f + m, e - 25) : ldexpf(m, -24);
                            dst[i] = h & 0x8000 ? -m : m;
                        }
                        break;
                    }
                    default:
                        if (!x && !y)
                            FIXME("Bitmaps of format %#x are not read.\n", desc.Format);
                        break;
                }
                if (bitmap->format.alphaMode == D2D1_ALPHA_MODE_IGNORE)
                    dst[3] = 1.0f;
                else if (bitmap->format.alphaMode == D2D1_ALPHA_MODE_STRAIGHT)
                {
                    dst[0] *= dst[3];
                    dst[1] *= dst[3];
                    dst[2] *= dst[3];
                }
            }
        }
        ID3D11DeviceContext_Unmap(d3d_context, (ID3D11Resource *)staging, 0);
    }
    ID3D11DeviceContext_Release(d3d_context);
    ID3D11Texture2D_Release(staging);
    return hr;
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
    dpi_x = context->desc.dpiX;
    dpi_y = context->desc.dpiY;
    ID2D1DeviceContext6_SetTarget(iface, (ID2D1Image *)&bitmap->ID2D1Bitmap1_iface);
    context->desc.dpiX = context->desc.dpiY = 96.0f;
    ID2D1DeviceContext6_Clear(iface, &clear);
    world._31 = -r.left;
    world._32 = -r.top;
    context->drawing_state.transform = world;
    ID2D1DeviceContext6_DrawImage(iface, (ID2D1Image *)&command_list->ID2D1CommandList_iface, NULL, NULL,
            D2D1_INTERPOLATION_MODE_LINEAR, D2D1_COMPOSITE_MODE_SOURCE_OVER);
    context->drawing_state.transform = old;
    ID2D1DeviceContext6_SetTarget(iface, target);
    context->desc.dpiX = dpi_x;
    context->desc.dpiY = dpi_y;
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

static HRESULT d2d_draw_transform(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need,
        const D2D1_MATRIX_3X2_F *transform, BOOL nearest, BOOL hard, struct d2d_picture *out)
{
    D2D1_MATRIX_3X2_F m = *transform, back;
    D2D1_RECT_F box, f;
    struct d2d_picture in;
    RECT all, r;
    int x, y;
    HRESULT hr;

    m._31 *= draw->scale;
    m._32 *= draw->scale;
    if (!d2d_matrix_invert(&back, &m))
    {
        SetRectEmpty(&r);
        return d2d_picture_init(out, &r);
    }
    f.left = need->left;
    f.top = need->top;
    f.right = need->right;
    f.bottom = need->bottom;
    d2d_transform_box(&back, &f, &box);
    d2d_rect_to_pixels(&all, &box);
    InflateRect(&all, 2, 2);
    if (FAILED(hr = d2d_draw_input(draw, effect, 0, &all, &in)))
        return hr;

    if (m._11 == 1.0f && m._22 == 1.0f && !m._12 && !m._21 && m._31 == floorf(m._31) && m._32 == floorf(m._32))
    {
        in.left += (int)m._31;
        in.right += (int)m._31;
        in.top += (int)m._32;
        in.bottom += (int)m._32;
        *out = in;
        return S_OK;
    }

    f.left = in.left;
    f.top = in.top;
    f.right = in.right;
    f.bottom = in.bottom;
    d2d_transform_box(&m, &f, &box);
    d2d_rect_to_pixels(&r, &box);
    if (!nearest && !hard && in.left < in.right && in.top < in.bottom)
        InflateRect(&r, ceilf(fabsf(m._11) + fabsf(m._21)), ceilf(fabsf(m._12) + fabsf(m._22)));
    if (!IntersectRect(&r, &r, need) || in.left >= in.right || in.top >= in.bottom)
        SetRectEmpty(&r);
    if (SUCCEEDED(hr = d2d_picture_init(out, &r)))
    {
        for (y = r.top; y < r.bottom; ++y)
        {
            for (x = r.left; x < r.right; ++x)
            {
                D2D1_POINT_2F p;

                d2d_point_transform(&p, &back, x + 0.5f, y + 0.5f);
                if ((nearest || hard) && (p.x < in.left || p.x >= in.right || p.y < in.top || p.y >= in.bottom))
                    continue;
                if (nearest)
                    memcpy(d2d_picture_at(out, x, y), d2d_picture_at(&in, floorf(p.x), floorf(p.y)), 4 * sizeof(float));
                else
                    d2d_picture_sample(&in, p.x - 0.5f, p.y - 0.5f, hard, d2d_picture_at(out, x, y));
            }
        }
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

static HRESULT d2d_draw_effect(struct d2d_effect_draw *draw, struct d2d_effect *effect, const RECT *need, struct d2d_picture *out)
{
    float m[5][4] = {{0.0f}}, v[4] = {0.0f, 0.0f, 0.0f, 1.0f}, f = 0.0f, *q;
    D2D1_BORDER_MODE border = D2D1_BORDER_MODE_SOFT;
    unsigned int mode = 0, i, c;
    BOOL clamp = FALSE;
    size_t k, n;
    HRESULT hr;
    CLSID id;

    if (FAILED(hr = d2d_effect_value(effect, D2D1_PROPERTY_CLSID, &id, sizeof(id))))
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
    if (IsEqualGUID(&id, &CLSID_D2D12DAffineTransform))
    {
        D2D1_MATRIX_3X2_F t = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};

        mode = D2D1_2DAFFINETRANSFORM_INTERPOLATION_MODE_LINEAR;
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_INTERPOLATION_MODE, &mode, sizeof(mode));
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_BORDER_MODE, &border, sizeof(border));
        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, &t, sizeof(t));
        return d2d_draw_transform(draw, effect, need, &t, mode == D2D1_2DAFFINETRANSFORM_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                border == D2D1_BORDER_MODE_HARD, out);
    }
    if (IsEqualGUID(&id, &CLSID_D2D1Scale))
    {
        D2D1_MATRIX_3X2_F t = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
        float s[2] = {1.0f, 1.0f}, middle[2] = {0.0f, 0.0f};

        mode = D2D1_SCALE_INTERPOLATION_MODE_LINEAR;
        d2d_effect_value(effect, D2D1_SCALE_PROP_SCALE, s, sizeof(s));
        d2d_effect_value(effect, D2D1_SCALE_PROP_CENTER_POINT, middle, sizeof(middle));
        d2d_effect_value(effect, D2D1_SCALE_PROP_INTERPOLATION_MODE, &mode, sizeof(mode));
        d2d_effect_value(effect, D2D1_SCALE_PROP_BORDER_MODE, &border, sizeof(border));
        t._11 = s[0];
        t._22 = s[1];
        t._31 = middle[0] * (1.0f - s[0]);
        t._32 = middle[1] * (1.0f - s[1]);
        return d2d_draw_transform(draw, effect, need, &t, mode == D2D1_SCALE_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                border == D2D1_BORDER_MODE_HARD, out);
    }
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

static HRESULT d2d_draw_image(struct d2d_effect_draw *draw, ID2D1Image *image, const RECT *need, struct d2d_picture *out)
{
    ID2D1CommandList *command_list;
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

/* What of an effect lies in NEED (pixels) as a bitmap; its corner lies at LEFT, TOP.  No bitmap when there is nothing. */
HRESULT d2d_effect_render(struct d2d_effect *effect, struct d2d_device_context *context, float scale, const RECT *need,
        struct d2d_bitmap **bitmap, int *left, int *top)
{
    struct d2d_effect_draw draw = {context, scale, 0};
    D2D1_BITMAP_PROPERTIES1 desc;
    struct d2d_picture p;
    D2D1_SIZE_U size;
    BYTE *bits, *b;
    const float *q;
    size_t i, n;
    HRESULT hr;

    *bitmap = NULL;
    if (FAILED(hr = d2d_draw_image(&draw, &effect->ID2D1Image_iface, need, &p)))
        return hr;
    size.width = p.right - p.left;
    size.height = p.bottom - p.top;
    if (!size.width || !size.height)
    {
        d2d_picture_free(&p);
        return S_OK;
    }
    n = d2d_picture_count(&p);
    if (!(bits = malloc(n * 4)))
    {
        d2d_picture_free(&p);
        return E_OUTOFMEMORY;
    }
    for (i = 0, q = p.pixels, b = bits; i < n; ++i, q += 4, b += 4)
    {
        b[0] = max(0.0f, min(1.0f, q[2])) * 255.0f + 0.5f;
        b[1] = max(0.0f, min(1.0f, q[1])) * 255.0f + 0.5f;
        b[2] = max(0.0f, min(1.0f, q[0])) * 255.0f + 0.5f;
        b[3] = max(0.0f, min(1.0f, q[3])) * 255.0f + 0.5f;
    }
    *left = p.left;
    *top = p.top;
    d2d_picture_free(&p);

    memset(&desc, 0, sizeof(desc));
    desc.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    desc.dpiX = desc.dpiY = 96.0f * scale;
    hr = d2d_bitmap_create(context, size, bits, size.width * 4, &desc, bitmap);
    free(bits);
    return hr;
}

static HRESULT d2d_image_get_extent(ID2D1Image *image, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r);

/* how far an effect reaches, in units */
HRESULT d2d_effect_get_extent(struct d2d_effect *effect, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r)
{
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
    else if (IsEqualGUID(&id, &CLSID_D2D12DAffineTransform))
    {
        D2D1_MATRIX_3X2_F t = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};

        d2d_effect_value(effect, D2D1_2DAFFINETRANSFORM_PROP_TRANSFORM_MATRIX, &t, sizeof(t));
        q = *r;
        if (q.left > -FLT_MAX && q.right < FLT_MAX)
            d2d_transform_box(&t, &q, r);
    }
    return S_OK;
}

static HRESULT d2d_image_get_extent(ID2D1Image *image, struct d2d_device_context *context, float scale, unsigned int depth,
        D2D1_RECT_F *r)
{
    struct d2d_effect *effect;
    ID2D1Bitmap *bitmap;
    D2D1_SIZE_U size;

    if ((effect = d2d_effect_from_image(image)))
        return d2d_effect_get_extent(effect, context, scale, depth, r);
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
