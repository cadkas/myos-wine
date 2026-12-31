/*
 * Colour contexts: what the numbers of a picture mean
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

/* MyOS (0289): a colour space, an ICC profile (three primaries and three curves, as cameras, telephones and displays have them), a colour space of DXGI or a
 * simple profile; and the way from one to the other for the effect "colour management".  Answers of Windows: build/apptest/apps/d2deff.cpp. */

#include "d2d1_private.h"
#include "wincodec.h"

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

struct d2d_color_context
{
    ID2D1ColorContext1 ID2D1ColorContext1_iface;
    LONG refcount;
    ID2D1Factory *factory;
    D2D1_COLOR_CONTEXT_TYPE type;
    D2D1_COLOR_SPACE space;
    DXGI_COLOR_SPACE_TYPE dxgi;
    D2D1_SIMPLE_COLOR_PROFILE simple;
    BYTE *profile;
    UINT32 profile_size;
};

static inline struct d2d_color_context *impl_from_ID2D1ColorContext1(ID2D1ColorContext1 *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_color_context, ID2D1ColorContext1_iface);
}

static HRESULT STDMETHODCALLTYPE d2d_color_context_QueryInterface(ID2D1ColorContext1 *iface, REFIID iid, void **out)
{
    TRACE("iface %p, iid %s, out %p.\n", iface, debugstr_guid(iid), out);

    if (IsEqualGUID(iid, &IID_ID2D1ColorContext1) || IsEqualGUID(iid, &IID_ID2D1ColorContext)
            || IsEqualGUID(iid, &IID_ID2D1Resource) || IsEqualGUID(iid, &IID_IUnknown))
    {
        ID2D1ColorContext1_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    WARN("%s not implemented, returning E_NOINTERFACE.\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE d2d_color_context_AddRef(ID2D1ColorContext1 *iface)
{
    return InterlockedIncrement(&impl_from_ID2D1ColorContext1(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE d2d_color_context_Release(ID2D1ColorContext1 *iface)
{
    struct d2d_color_context *context = impl_from_ID2D1ColorContext1(iface);
    ULONG refcount = InterlockedDecrement(&context->refcount);

    if (!refcount)
    {
        ID2D1Factory_Release(context->factory);
        free(context->profile);
        free(context);
    }
    return refcount;
}

static void STDMETHODCALLTYPE d2d_color_context_GetFactory(ID2D1ColorContext1 *iface, ID2D1Factory **factory)
{
    ID2D1Factory_AddRef(*factory = impl_from_ID2D1ColorContext1(iface)->factory);
}

static D2D1_COLOR_SPACE STDMETHODCALLTYPE d2d_color_context_GetColorSpace(ID2D1ColorContext1 *iface)
{
    return impl_from_ID2D1ColorContext1(iface)->space;
}

static UINT32 STDMETHODCALLTYPE d2d_color_context_GetProfileSize(ID2D1ColorContext1 *iface)
{
    return impl_from_ID2D1ColorContext1(iface)->profile_size;
}

static HRESULT STDMETHODCALLTYPE d2d_color_context_GetProfile(ID2D1ColorContext1 *iface, BYTE *profile, UINT32 size)
{
    struct d2d_color_context *context = impl_from_ID2D1ColorContext1(iface);

    TRACE("iface %p, profile %p, size %u.\n", iface, profile, size);

    if (!context->profile)
        return E_INVALIDARG;
    if (size < context->profile_size)
        return E_NOT_SUFFICIENT_BUFFER;
    memcpy(profile, context->profile, context->profile_size);
    return S_OK;
}

static D2D1_COLOR_CONTEXT_TYPE STDMETHODCALLTYPE d2d_color_context_GetColorContextType(ID2D1ColorContext1 *iface)
{
    return impl_from_ID2D1ColorContext1(iface)->type;
}

static DXGI_COLOR_SPACE_TYPE STDMETHODCALLTYPE d2d_color_context_GetDXGIColorSpace(ID2D1ColorContext1 *iface)
{
    return impl_from_ID2D1ColorContext1(iface)->dxgi;
}

static HRESULT STDMETHODCALLTYPE d2d_color_context_GetSimpleColorProfile(ID2D1ColorContext1 *iface,
        D2D1_SIMPLE_COLOR_PROFILE *profile)
{
    struct d2d_color_context *context = impl_from_ID2D1ColorContext1(iface);

    if (context->type != D2D1_COLOR_CONTEXT_TYPE_SIMPLE)
        return E_INVALIDARG;
    *profile = context->simple;
    return S_OK;
}

static const struct ID2D1ColorContext1Vtbl d2d_color_context_vtbl =
{
    d2d_color_context_QueryInterface,
    d2d_color_context_AddRef,
    d2d_color_context_Release,
    d2d_color_context_GetFactory,
    d2d_color_context_GetColorSpace,
    d2d_color_context_GetProfileSize,
    d2d_color_context_GetProfile,
    d2d_color_context_GetColorContextType,
    d2d_color_context_GetDXGIColorSpace,
    d2d_color_context_GetSimpleColorProfile,
};

/* ---- ICC profiles */

static UINT32 d2d_icc_u32(const BYTE *b)
{
    return (UINT32)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

static float d2d_icc_fixed(const BYTE *b)
{
    return (INT32)d2d_icc_u32(b) / 65536.0f;
}

static BOOL d2d_icc_valid(const BYTE *profile, UINT32 size)
{
    return profile && size >= 132 && !memcmp(profile + 36, "acsp", 4) && d2d_icc_u32(profile + 128) < 200
            && 132 + d2d_icc_u32(profile + 128) * 12 <= size;
}

static const BYTE *d2d_icc_tag(const BYTE *profile, UINT32 size, const char *name, UINT32 *tag_size)
{
    UINT32 i, count = d2d_icc_u32(profile + 128), at, n;

    for (i = 0; i < count; ++i)
    {
        const BYTE *t = profile + 132 + i * 12;

        if (memcmp(t, name, 4))
            continue;
        at = d2d_icc_u32(t + 4);
        n = d2d_icc_u32(t + 8);
        if (at > size || n > size - at || n < 8)
            return NULL;
        *tag_size = n;
        return profile + at;
    }
    return NULL;
}

/* a curve: 0..1 -> 0..1 (light), in the shape of a profile's "para", or a table */
struct d2d_curve
{
    float g, a, b, c, d, e, f;              /* x >= d: (a x + b) ^ g + e;  x < d: c x + f */
    const BYTE *table;
    unsigned int count;
};

static const struct d2d_curve srgb_curve = {2.4f, 1.0f / 1.055f, 0.055f / 1.055f, 1.0f / 12.92f, 0.04045f, 0.0f, 0.0f};
static const struct d2d_curve linear_curve = {1.0f, 1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f};

static float d2d_curve_eval(const struct d2d_curve *k, float x)
{
    float s = 1.0f;

    if (x < 0.0f)
    {
        x = -x;                             /* (scRGB goes below nothing) */
        s = -1.0f;
    }
    if (k->table)
    {
        unsigned int i;

        x = min(x, 1.0f) * (k->count - 1);
        i = x;
        if (i >= k->count - 1)
            return s * (k->table[k->count * 2 - 2] << 8 | k->table[k->count * 2 - 1]) / 65535.0f;
        x -= i;
        return s * ((k->table[i * 2] << 8 | k->table[i * 2 + 1]) * (1.0f - x)
                + (k->table[i * 2 + 2] << 8 | k->table[i * 2 + 3]) * x) / 65535.0f;
    }
    if (x < k->d)
        return s * (k->c * x + k->f);
    x = k->a * x + k->b;
    return s * ((k->g == 1.0f ? x : powf(max(x, 0.0f), k->g)) + k->e);
}

static float d2d_curve_back(const struct d2d_curve *k, float y)
{
    float lo = 0.0f, hi = 1.0f, s = 1.0f, x;
    unsigned int i;

    if (y < 0.0f)
    {
        y = -y;
        s = -1.0f;
    }
    if (!k->table && k->a)
    {
        if (k->d > 0.0f && k->c && y < k->c * k->d + k->f)
            return s * (y - k->f) / k->c;
        x = max(y - k->e, 0.0f);
        return s * ((k->g == 1.0f ? x : powf(x, 1.0f / k->g)) - k->b) / k->a;
    }
    for (i = 0; i < 20; ++i)
    {
        x = (lo + hi) / 2.0f;
        if (d2d_curve_eval(k, x) < y)
            lo = x;
        else
            hi = x;
    }
    return s * hi;
}

static BOOL d2d_icc_curve(const BYTE *profile, UINT32 size, const char *name, struct d2d_curve *k)
{
    static const unsigned int params[] = {1, 3, 4, 5, 7};
    unsigned int i, n;
    float p[7];
    UINT32 z;
    const BYTE *t = d2d_icc_tag(profile, size, name, &z);

    *k = linear_curve;
    if (!t || z < 12)
        return FALSE;
    if (!memcmp(t, "curv", 4))
    {
        n = d2d_icc_u32(t + 8);
        if (!n)
            return TRUE;
        if (n > (z - 12) / 2)
            return FALSE;
        if (n == 1)
            k->g = (t[12] << 8 | t[13]) / 256.0f;
        else
        {
            k->table = t + 12;
            k->count = n;
        }
        return TRUE;
    }
    if (memcmp(t, "para", 4))
        return FALSE;
    n = t[8] << 8 | t[9];
    if (n > 4 || z < 12 + params[n] * 4)
        return FALSE;
    for (i = 0; i < params[n]; ++i)
        p[i] = d2d_icc_fixed(t + 12 + i * 4);
    k->g = p[0];
    if (n)
    {
        k->a = p[1];
        k->b = p[2];
        k->d = p[1] ? -p[2] / p[1] : 0.0f;
    }
    if (n == 2)
        k->e = k->f = p[3];
    if (n >= 3)
    {
        k->c = p[3];
        k->d = p[4];
    }
    if (n == 4)
    {
        k->e = p[5];
        k->f = p[6];
    }
    return TRUE;
}

/* ---- how a context sees colours: curves, then a matrix to XYZ (D50) */

struct d2d_color_way
{
    struct d2d_curve curve[3];
    float m[3][3];                          /* row vector times matrix */
};

static const float srgb_primaries[3][3] =
{
    {0.4360657f, 0.2224884f, 0.0139160f},
    {0.3851471f, 0.7168732f, 0.0970764f},
    {0.1430664f, 0.0606079f, 0.7140961f},
};
static const float adobe_primaries[3][3] =
{
    {0.6097412f, 0.3111115f, 0.0194702f},
    {0.2052765f, 0.6256714f, 0.0608673f},
    {0.1492157f, 0.0632172f, 0.7445679f},
};

static BOOL d2d_invert3(const float m[3][3], float r[3][3])
{
    float d = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
            + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
    unsigned int i, j;

    if (fabsf(d) < 1e-9f)
        return FALSE;
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            r[j][i] = (m[(i + 1) % 3][(j + 1) % 3] * m[(i + 2) % 3][(j + 2) % 3]
                    - m[(i + 1) % 3][(j + 2) % 3] * m[(i + 2) % 3][(j + 1) % 3]) / d;
    return TRUE;
}

/* primaries and white as x, y (white as X, Z) -> a matrix to XYZ seen under D50 (Bradford) */
static void d2d_primaries_to_d50(const D2D1_SIMPLE_COLOR_PROFILE *p, float out[3][3])
{
    static const float bradford[3][3] = {{0.8951f, -0.7502f, 0.0389f}, {0.2664f, 1.7135f, -0.0685f}, {-0.1614f, 0.0367f, 1.0296f}};
    static const float d50[3] = {0.9642f, 1.0f, 0.8249f};
    const D2D1_POINT_2F *c[3] = {&p->redPrimary, &p->greenPrimary, &p->bluePrimary};
    float white[3] = {p->whitePointXZ.x, 1.0f, p->whitePointXZ.y}, m[3][3], b[3][3], s[3], from[3], to[3], back[3][3], t[3][3];
    unsigned int i, j, k;

    for (i = 0; i < 3; ++i)
    {
        float y = c[i]->y ? c[i]->y : 1.0f;

        m[i][0] = c[i]->x / y;
        m[i][1] = 1.0f;
        m[i][2] = (1.0f - c[i]->x - c[i]->y) / y;
    }
    memcpy(out, srgb_primaries, sizeof(srgb_primaries));
    if (!d2d_invert3(m, b) || !d2d_invert3(bradford, back))
        return;
    for (i = 0; i < 3; ++i)
    {
        s[i] = white[0] * b[0][i] + white[1] * b[1][i] + white[2] * b[2][i];
        from[i] = white[0] * bradford[0][i] + white[1] * bradford[1][i] + white[2] * bradford[2][i];
        to[i] = d50[0] * bradford[0][i] + d50[1] * bradford[1][i] + d50[2] * bradford[2][i];
    }
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            for (t[i][j] = 0.0f, k = 0; k < 3; ++k)
                t[i][j] += bradford[i][k] * (from[k] ? to[k] / from[k] : 1.0f) * back[k][j];
    for (i = 0; i < 3; ++i)
        for (j = 0; j < 3; ++j)
            for (out[i][j] = 0.0f, k = 0; k < 3; ++k)
                out[i][j] += s[i] * m[i][k] * t[k][j];
}

static BOOL d2d_icc_way(const BYTE *profile, UINT32 size, struct d2d_color_way *way)
{
    static const char *const colors[] = {"rXYZ", "gXYZ", "bXYZ"}, *const curves[] = {"rTRC", "gTRC", "bTRC"};
    unsigned int i, j;
    const BYTE *t;
    UINT32 z;

    for (i = 0; i < 3; ++i)
    {
        if (!(t = d2d_icc_tag(profile, size, colors[i], &z)) || z < 20 || !d2d_icc_curve(profile, size, curves[i], &way->curve[i]))
        {
            if (!memcmp(profile + 16, "GRAY", 4) && d2d_icc_curve(profile, size, "kTRC", &way->curve[0]))
            {
                way->curve[1] = way->curve[2] = way->curve[0];
                memcpy(way->m, srgb_primaries, sizeof(way->m));
                return TRUE;
            }
            return FALSE;
        }
        for (j = 0; j < 3; ++j)
            way->m[i][j] = d2d_icc_fixed(t + 8 + j * 4);
    }
    return TRUE;
}

static void d2d_color_context_way(const struct d2d_color_context *context, struct d2d_color_way *way)
{
    static const D2D1_SIMPLE_COLOR_PROFILE bt2020 = {{0.708f, 0.292f}, {0.170f, 0.797f}, {0.131f, 0.046f}, {0.95046f, 1.08906f}};
    const struct d2d_curve *curve = &srgb_curve;

    memcpy(way->m, srgb_primaries, sizeof(way->m));
    if (context && context->type == D2D1_COLOR_CONTEXT_TYPE_SIMPLE)
    {
        d2d_primaries_to_d50(&context->simple, way->m);
        if (context->simple.gamma == D2D1_GAMMA1_G10)
            curve = &linear_curve;
    }
    else if (context && context->space == D2D1_COLOR_SPACE_SCRGB)
    {
        curve = &linear_curve;
    }
    else if (context && context->type == D2D1_COLOR_CONTEXT_TYPE_DXGI && context->space == D2D1_COLOR_SPACE_CUSTOM)
    {
        switch (context->dxgi)
        {
            case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020:
            case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
                d2d_primaries_to_d50(&bt2020, way->m);
                break;
            default:
                break;
        }
    }
    else if (context && context->space == D2D1_COLOR_SPACE_CUSTOM && context->profile)
    {
        if (d2d_icc_way(context->profile, context->profile_size, way))
            return;
        FIXME("A profile without primaries (%.4s) is taken for sRGB.\n", context->profile + 16);
        memcpy(way->m, srgb_primaries, sizeof(way->m));
    }
    way->curve[0] = way->curve[1] = way->curve[2] = *curve;
}

static BOOL d2d_way_is_srgb(const struct d2d_color_way *way)
{
    unsigned int i, j;
    float x;

    for (i = 0; i < 3; ++i)
    {
        for (j = 0; j < 3; ++j)
            if (fabsf(way->m[i][j] - srgb_primaries[i][j]) > 0.002f)
                return FALSE;
        for (x = 0.05f; x < 1.0f; x += 0.1f)
            if (fabsf(d2d_curve_eval(&way->curve[i], x) - d2d_curve_eval(&srgb_curve, x)) > 0.003f)
                return FALSE;
    }
    return TRUE;
}

/* ---- the change from one context to the other */

#define STEPS 4096

struct d2d_color_change
{
    struct d2d_color_way from, to;
    float m[3][3];
    float in[3][STEPS + 2], out[3][STEPS + 2];      /* out: over the square root */
    BOOL same, linear_in, linear_out;
};

HRESULT d2d_color_change_create(ID2D1ColorContext *from, ID2D1ColorContext *to, struct d2d_color_change **out)
{
    struct d2d_color_change *c;
    unsigned int i, j, k;
    float back[3][3], x;

    if (!(c = calloc(1, sizeof(*c))))
        return E_OUTOFMEMORY;
    d2d_color_context_way(from ? impl_from_ID2D1ColorContext1((ID2D1ColorContext1 *)from) : NULL, &c->from);
    d2d_color_context_way(to ? impl_from_ID2D1ColorContext1((ID2D1ColorContext1 *)to) : NULL, &c->to);
    c->linear_in = !memcmp(&c->from.curve[0], &linear_curve, sizeof(linear_curve));
    c->linear_out = !memcmp(&c->to.curve[0], &linear_curve, sizeof(linear_curve));
    c->same = from == to || (d2d_way_is_srgb(&c->from) && d2d_way_is_srgb(&c->to));
    if (!d2d_invert3(c->to.m, back))
        c->same = TRUE;
    else
    {
        for (i = 0; i < 3; ++i)
            for (j = 0; j < 3; ++j)
                for (k = 0; k < 3; ++k)
                    c->m[i][j] += c->from.m[i][k] * back[k][j];
    }
    for (i = 0; !c->same && i < 3; ++i)
    {
        for (j = 0; j < STEPS + 2; ++j)
        {
            x = min(j, STEPS) / (float)STEPS;
            c->in[i][j] = d2d_curve_eval(&c->from.curve[i], x);
            c->out[i][j] = d2d_curve_back(&c->to.curve[i], x * x);
        }
    }
    *out = c;
    return S_OK;
}

/* straight colours */
void d2d_color_change_apply(const struct d2d_color_change *c, float *rgb)
{
    float v[3], x;
    unsigned int i, k;

    if (c->same)
        return;
    for (i = 0; i < 3; ++i)
    {
        x = rgb[i];
        if (!c->linear_in)
        {
            if (x < 0.0f || x > 1.0f)
                x = d2d_curve_eval(&c->from.curve[i], x);
            else
            {
                x *= STEPS;
                k = x;
                x = c->in[i][k] + (c->in[i][k + 1] - c->in[i][k]) * (x - k);
            }
        }
        v[i] = x;
    }
    for (i = 0; i < 3; ++i)
    {
        x = v[0] * c->m[0][i] + v[1] * c->m[1][i] + v[2] * c->m[2][i];
        if (!c->linear_out)
        {
            if (x < 0.0f || x > 1.0f)
                x = d2d_curve_back(&c->to.curve[i], x);
            else
            {
                x = sqrtf(x) * STEPS;
                k = x;
                x = c->out[i][k] + (c->out[i][k + 1] - c->out[i][k]) * (x - k);
            }
        }
        rgb[i] = x;
    }
}

void d2d_color_change_destroy(struct d2d_color_change *c)
{
    free(c);
}

/* ---- making them */

static void d2d_icc_put(BYTE *b, UINT32 v)
{
    b[0] = v >> 24;
    b[1] = v >> 16;
    b[2] = v >> 8;
    b[3] = v;
}

/* a small profile of our own for the colour spaces that have a name */
static BYTE *d2d_icc_make(const char *name, const float primaries[3][3], const struct d2d_curve *curve, UINT32 *size)
{
    static const char *const tags[] = {"desc", "cprt", "wtpt", "rXYZ", "gXYZ", "bXYZ", "rTRC", "gTRC", "bTRC"};
    static const float white[3] = {0.9642f, 1.0f, 0.8249f};
    const float p[] = {curve->g, curve->a, curve->b, curve->c, max(curve->d, 0.0f)};
    UINT32 at = 132 + ARRAY_SIZE(tags) * 12, n, i, k, text = strlen(name) + 1;
    BYTE *b;

    if (!(b = calloc(1, 700)))
        return NULL;
    d2d_icc_put(b + 8, 0x02400000);
    memcpy(b + 12, "mntrRGB XYZ ", 12);
    d2d_icc_put(b + 24, 0x07ea0001);
    d2d_icc_put(b + 28, 0x00010000);
    memcpy(b + 36, "acsp", 4);
    for (k = 0; k < 3; ++k)
        d2d_icc_put(b + 68 + k * 4, white[k] * 65536.0f + 0.5f);
    d2d_icc_put(b + 128, ARRAY_SIZE(tags));
    for (i = 0; i < ARRAY_SIZE(tags); ++i)
    {
        n = !i ? 90 + text : i == 1 ? 8 + sizeof("No copyright") : i < 6 ? 20 : 32;
        memcpy(b + 132 + i * 12, tags[i], 4);
        if (i > 6)                          /* the three curves are one */
        {
            memcpy(b + 136 + i * 12, b + 136 + 6 * 12, 8);
            continue;
        }
        d2d_icc_put(b + 136 + i * 12, at);
        d2d_icc_put(b + 140 + i * 12, n);
        if (!i)
        {
            memcpy(b + at, "desc", 4);
            d2d_icc_put(b + at + 8, text);
            memcpy(b + at + 12, name, text);
        }
        else if (i == 1)
        {
            memcpy(b + at, "text", 4);
            strcpy((char *)b + at + 8, "No copyright");
        }
        else if (i < 6)
        {
            memcpy(b + at, "XYZ ", 4);
            for (k = 0; k < 3; ++k)
                d2d_icc_put(b + at + 8 + k * 4, (i == 2 ? white[k] : primaries[i - 3][k]) * 65536.0f + 0.5f);
        }
        else
        {
            memcpy(b + at, "para", 4);
            b[at + 9] = 3;
            for (k = 0; k < 5; ++k)
                d2d_icc_put(b + at + 12 + k * 4, p[k] * 65536.0f + 0.5f);
        }
        at += (n + 3) & ~3u;
    }
    d2d_icc_put(b, at);
    *size = at;
    return b;
}

static HRESULT d2d_color_context_new(struct d2d_factory *factory, D2D1_COLOR_CONTEXT_TYPE type, D2D1_COLOR_SPACE space,
        DXGI_COLOR_SPACE_TYPE dxgi, struct d2d_color_context **out)
{
    struct d2d_color_context *object;

    if (!(object = calloc(1, sizeof(*object))))
        return E_OUTOFMEMORY;
    object->ID2D1ColorContext1_iface.lpVtbl = &d2d_color_context_vtbl;
    object->refcount = 1;
    object->type = type;
    object->space = space;
    object->dxgi = dxgi;
    ID2D1Factory_AddRef(object->factory = (ID2D1Factory *)&factory->ID2D1Factory7_iface);
    *out = object;
    return S_OK;
}

HRESULT d2d_color_context_create(struct d2d_factory *factory, D2D1_COLOR_SPACE space, const BYTE *profile, UINT32 size,
        ID2D1ColorContext **context)
{
    struct d2d_color_context *object;
    struct d2d_color_way way;
    HRESULT hr;

    *context = NULL;
    if (space > D2D1_COLOR_SPACE_SCRGB)
        return E_INVALIDARG;
    if (space == D2D1_COLOR_SPACE_CUSTOM)
    {
        if (!d2d_icc_valid(profile, size))
            return HRESULT_FROM_WIN32(ERROR_INVALID_PROFILE);
        if (d2d_icc_way(profile, size, &way) && d2d_way_is_srgb(&way))
            space = D2D1_COLOR_SPACE_SRGB;
    }
    else
    {
        profile = NULL;
    }
    if (FAILED(hr = d2d_color_context_new(factory, D2D1_COLOR_CONTEXT_TYPE_ICC, space, space == D2D1_COLOR_SPACE_SRGB
            ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : space == D2D1_COLOR_SPACE_SCRGB ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
            : DXGI_COLOR_SPACE_CUSTOM, &object)))
        return hr;
    if (profile)
    {
        if ((object->profile = malloc(size)))
            memcpy(object->profile, profile, object->profile_size = size);
    }
    else
    {
        object->profile = d2d_icc_make(space == D2D1_COLOR_SPACE_SRGB ? "sRGB" : "scRGB", srgb_primaries,
                space == D2D1_COLOR_SPACE_SRGB ? &srgb_curve : &linear_curve, &object->profile_size);
    }
    if (!object->profile)
    {
        ID2D1ColorContext1_Release(&object->ID2D1ColorContext1_iface);
        return E_OUTOFMEMORY;
    }
    *context = (ID2D1ColorContext *)&object->ID2D1ColorContext1_iface;
    return S_OK;
}

HRESULT d2d_color_context_create_from_file(struct d2d_factory *factory, const WCHAR *filename, ID2D1ColorContext **context)
{
    static const WCHAR folder[] = L"spool\\drivers\\color\\";
    LARGE_INTEGER size;
    BYTE *b = NULL;
    WCHAR *path;
    DWORD got;
    HANDLE f;
    HRESULT hr;
    UINT n;

    *context = NULL;
    f = CreateFileW(filename, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE && !wcschr(filename, '\\') && !wcschr(filename, '/'))
    {
        /* a name alone: the folder of the profiles */
        n = GetSystemDirectoryW(NULL, 0) + 1 + ARRAY_SIZE(folder) + wcslen(filename);
        if (!(path = malloc(n * sizeof(*path))))
            return E_OUTOFMEMORY;
        GetSystemDirectoryW(path, n);
        wcscat(path, L"\\");
        wcscat(path, folder);
        wcscat(path, filename);
        f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        free(path);
    }
    if (f == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(GetLastError());
    if (!GetFileSizeEx(f, &size))
        hr = HRESULT_FROM_WIN32(GetLastError());
    else if (size.QuadPart > 64 << 20)
        hr = HRESULT_FROM_WIN32(ERROR_INVALID_PROFILE);
    else if (!(b = malloc(size.u.LowPart + 1)))
        hr = E_OUTOFMEMORY;
    else if (!ReadFile(f, b, size.u.LowPart, &got, NULL))
        hr = HRESULT_FROM_WIN32(GetLastError());
    else
        hr = d2d_color_context_create(factory, D2D1_COLOR_SPACE_CUSTOM, b, got, context);
    CloseHandle(f);
    free(b);
    return hr;
}

HRESULT d2d_color_context_create_from_wic(struct d2d_factory *factory, IWICColorContext *wic, ID2D1ColorContext **context)
{
    static const struct d2d_curve adobe = {2.19921875f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    WICColorContextType type;
    UINT exif, size = 0;
    UINT32 made;
    HRESULT hr;
    BYTE *b;

    *context = NULL;
    if (FAILED(hr = IWICColorContext_GetType(wic, &type)))
        return hr;
    if (type == WICColorContextExifColorSpace)
    {
        if (FAILED(hr = IWICColorContext_GetExifColorSpace(wic, &exif)))
            return hr;
        if (exif != 2)                      /* anything but Adobe RGB counts as sRGB */
            return d2d_color_context_create(factory, D2D1_COLOR_SPACE_SRGB, NULL, 0, context);
        if (!(b = d2d_icc_make("Adobe RGB (1998)", adobe_primaries, &adobe, &made)))
            return E_OUTOFMEMORY;
        hr = d2d_color_context_create(factory, D2D1_COLOR_SPACE_CUSTOM, b, made, context);
        free(b);
        return hr;
    }
    if (type != WICColorContextProfile)
        return E_INVALIDARG;
    if (FAILED(hr = IWICColorContext_GetProfileBytes(wic, 0, NULL, &size)))
        return hr;
    if (!(b = malloc(size + 1)))
        return E_OUTOFMEMORY;
    if (SUCCEEDED(hr = IWICColorContext_GetProfileBytes(wic, size, b, &size)))
        hr = d2d_color_context_create(factory, D2D1_COLOR_SPACE_CUSTOM, b, size, context);
    free(b);
    return hr;
}

HRESULT d2d_color_context_create_from_dxgi(struct d2d_factory *factory, DXGI_COLOR_SPACE_TYPE dxgi, ID2D1ColorContext1 **context)
{
    struct d2d_color_context *object;
    HRESULT hr;

    *context = NULL;
    if (dxgi == DXGI_COLOR_SPACE_CUSTOM)
        return E_INVALIDARG;
    if (SUCCEEDED(hr = d2d_color_context_new(factory, D2D1_COLOR_CONTEXT_TYPE_DXGI,
            dxgi == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? D2D1_COLOR_SPACE_SRGB
            : dxgi == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 ? D2D1_COLOR_SPACE_SCRGB : D2D1_COLOR_SPACE_CUSTOM, dxgi, &object)))
        *context = &object->ID2D1ColorContext1_iface;
    return hr;
}

HRESULT d2d_color_context_create_simple(struct d2d_factory *factory, const D2D1_SIMPLE_COLOR_PROFILE *profile,
        ID2D1ColorContext1 **context)
{
    struct d2d_color_context *object;
    HRESULT hr;

    *context = NULL;
    if (!profile)
        return E_INVALIDARG;
    if (SUCCEEDED(hr = d2d_color_context_new(factory, D2D1_COLOR_CONTEXT_TYPE_SIMPLE, D2D1_COLOR_SPACE_CUSTOM,
            DXGI_COLOR_SPACE_CUSTOM, &object)))
    {
        object->simple = *profile;
        *context = &object->ID2D1ColorContext1_iface;
    }
    return hr;
}
