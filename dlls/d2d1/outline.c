/*
 * Lengths of shapes, and how much room their outlines take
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

/* MyOS (0263): the shape is taken apart into lines; each of them, their joins and their ends are looked at in turn. */

#include "d2d1_private.h"

struct d2d_outline_sink
{
    ID2D1SimplifiedGeometrySink ID2D1SimplifiedGeometrySink_iface;
    D2D1_POINT_2F *points;
    size_t points_size, count;
    HRESULT hr;

    double length;

    BOOL widen, any;
    float half;                         /* of the width of the pen */
    D2D1_LINE_JOIN join;
    D2D1_CAP_STYLE start_cap, end_cap;
    float miter_limit;
    D2D1_MATRIX_3X2_F transform;
    D2D1_RECT_F bounds;
};

static inline struct d2d_outline_sink *impl_from_ID2D1SimplifiedGeometrySink(ID2D1SimplifiedGeometrySink *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_outline_sink, ID2D1SimplifiedGeometrySink_iface);
}

static void d2d_outline_add(struct d2d_outline_sink *sink, float x, float y)
{
    D2D1_POINT_2F p;

    d2d_point_transform(&p, &sink->transform, x, y);
    if (sink->any)
    {
        d2d_rect_expand(&sink->bounds, &p);
        return;
    }
    sink->bounds.left = sink->bounds.right = p.x;
    sink->bounds.top = sink->bounds.bottom = p.y;
    sink->any = TRUE;
}

static void d2d_outline_add_circle(struct d2d_outline_sink *sink, const D2D1_POINT_2F *p)
{
    const D2D1_MATRIX_3X2_F *m = &sink->transform;
    float x = sink->half * sqrtf(m->_11 * m->_11 + m->_21 * m->_21);
    float y = sink->half * sqrtf(m->_12 * m->_12 + m->_22 * m->_22);
    D2D1_POINT_2F c, q;

    d2d_outline_add(sink, p->x, p->y);
    d2d_point_transform(&c, m, p->x, p->y);
    q.x = c.x - x;
    q.y = c.y - y;
    d2d_rect_expand(&sink->bounds, &q);
    q.x = c.x + x;
    q.y = c.y + y;
    d2d_rect_expand(&sink->bounds, &q);
}

/* the direction from A to B; FALSE when they are the same point */
static BOOL d2d_outline_direction(D2D1_POINT_2F *d, const D2D1_POINT_2F *a, const D2D1_POINT_2F *b)
{
    float x = b->x - a->x, y = b->y - a->y, l = sqrtf(x * x + y * y);

    if (!(l > 0.0f))
        return FALSE;
    d->x = x / l;
    d->y = y / l;
    return TRUE;
}

/* two lines meet in P, the first one comes in direction D0, the second one leaves in direction D1 */
static void d2d_outline_join(struct d2d_outline_sink *sink, const D2D1_POINT_2F *p, const D2D1_POINT_2F *d0,
        const D2D1_POINT_2F *d1)
{
    float x = d0->x - d1->x, y = d0->y - d1->y, l, ratio;

    if (sink->join == D2D1_LINE_JOIN_BEVEL)
        return;
    if (sink->join == D2D1_LINE_JOIN_ROUND)
    {
        d2d_outline_add_circle(sink, p);
        return;
    }
    /* The tip lies on the bisector; l / 2 = sin(half of the turn) = cos(half of the angle between the lines). */
    if (!((l = sqrtf(x * x + y * y)) > 0.001f))
        return;
    if (l >= 1.99999f)
        ratio = FLT_MAX;
    else
        ratio = 1.0f / sqrtf(1.0f - l * l / 4.0f);
    if (ratio > sink->miter_limit)
    {
        if (sink->join == D2D1_LINE_JOIN_MITER_OR_BEVEL)
            return;
        ratio = sink->miter_limit;
    }
    d2d_outline_add(sink, p->x + x / l * ratio * sink->half, p->y + y / l * ratio * sink->half);
}

static void d2d_outline_cap(struct d2d_outline_sink *sink, const D2D1_POINT_2F *p, const D2D1_POINT_2F *out,
        D2D1_CAP_STYLE cap)
{
    float w = sink->half;

    if (cap == D2D1_CAP_STYLE_ROUND)
        d2d_outline_add_circle(sink, p);
    else if (cap == D2D1_CAP_STYLE_TRIANGLE)
        d2d_outline_add(sink, p->x + out->x * w, p->y + out->y * w);
    else if (cap == D2D1_CAP_STYLE_SQUARE)
    {
        d2d_outline_add(sink, p->x + (out->x - out->y) * w, p->y + (out->y + out->x) * w);
        d2d_outline_add(sink, p->x + (out->x + out->y) * w, p->y + (out->y - out->x) * w);
    }
}

static void d2d_outline_figure(struct d2d_outline_sink *sink, BOOL closed)
{
    D2D1_POINT_2F d, first, last, out;
    BOOL started = FALSE;
    size_t i, n = sink->count;

    if (!n)
        return;
    for (i = 0; i < (closed ? n : n - 1); ++i)
    {
        const D2D1_POINT_2F *a = &sink->points[i], *b = &sink->points[(i + 1) % n];

        if (!d2d_outline_direction(&d, a, b))
            continue;
        sink->length += sqrt((double)(b->x - a->x) * (b->x - a->x) + (double)(b->y - a->y) * (b->y - a->y));
        if (sink->widen)
        {
            d2d_outline_add(sink, a->x - d.y * sink->half, a->y + d.x * sink->half);
            d2d_outline_add(sink, a->x + d.y * sink->half, a->y - d.x * sink->half);
            d2d_outline_add(sink, b->x - d.y * sink->half, b->y + d.x * sink->half);
            d2d_outline_add(sink, b->x + d.y * sink->half, b->y - d.x * sink->half);
            if (started)
                d2d_outline_join(sink, a, &last, &d);
        }
        if (!started)
            first = d;
        last = d;
        started = TRUE;
    }
    if (!sink->widen)
        return;
    if (!started)
    {
        d2d_outline_add_circle(sink, &sink->points[0]);
        return;
    }
    if (closed)
    {
        d2d_outline_join(sink, &sink->points[0], &last, &first);
        return;
    }
    out.x = -first.x;
    out.y = -first.y;
    d2d_outline_cap(sink, &sink->points[0], &out, sink->start_cap);
    d2d_outline_cap(sink, &sink->points[n - 1], &last, sink->end_cap);
}

static HRESULT STDMETHODCALLTYPE d2d_outline_sink_QueryInterface(ID2D1SimplifiedGeometrySink *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_ID2D1SimplifiedGeometrySink) || IsEqualGUID(iid, &IID_IUnknown))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

/* it lives on the stack of its only user */
static ULONG STDMETHODCALLTYPE d2d_outline_sink_AddRef(ID2D1SimplifiedGeometrySink *iface)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE d2d_outline_sink_Release(ID2D1SimplifiedGeometrySink *iface)
{
    return 1;
}

static void STDMETHODCALLTYPE d2d_outline_sink_SetFillMode(ID2D1SimplifiedGeometrySink *iface, D2D1_FILL_MODE mode)
{
}

static void STDMETHODCALLTYPE d2d_outline_sink_SetSegmentFlags(ID2D1SimplifiedGeometrySink *iface,
        D2D1_PATH_SEGMENT vertex_flags)
{
}

static void STDMETHODCALLTYPE d2d_outline_sink_AddLines(ID2D1SimplifiedGeometrySink *iface,
        const D2D1_POINT_2F *points, UINT32 count)
{
    struct d2d_outline_sink *sink = impl_from_ID2D1SimplifiedGeometrySink(iface);

    if (!d2d_array_reserve((void **)&sink->points, &sink->points_size, sink->count + count, sizeof(*sink->points)))
    {
        sink->hr = E_OUTOFMEMORY;
        return;
    }
    memcpy(&sink->points[sink->count], points, count * sizeof(*points));
    sink->count += count;
}

static void STDMETHODCALLTYPE d2d_outline_sink_BeginFigure(ID2D1SimplifiedGeometrySink *iface,
        D2D1_POINT_2F start_point, D2D1_FIGURE_BEGIN figure_begin)
{
    struct d2d_outline_sink *sink = impl_from_ID2D1SimplifiedGeometrySink(iface);

    sink->count = 0;
    d2d_outline_sink_AddLines(iface, &start_point, 1);
}

static void STDMETHODCALLTYPE d2d_outline_sink_AddBeziers(ID2D1SimplifiedGeometrySink *iface,
        const D2D1_BEZIER_SEGMENT *beziers, UINT32 count)
{
    UINT32 i;

    /* only lines were asked for */
    for (i = 0; i < count; ++i)
        d2d_outline_sink_AddLines(iface, &beziers[i].point3, 1);
}

static void STDMETHODCALLTYPE d2d_outline_sink_EndFigure(ID2D1SimplifiedGeometrySink *iface, D2D1_FIGURE_END figure_end)
{
    struct d2d_outline_sink *sink = impl_from_ID2D1SimplifiedGeometrySink(iface);

    if (SUCCEEDED(sink->hr))
        d2d_outline_figure(sink, figure_end == D2D1_FIGURE_END_CLOSED);
    sink->count = 0;
}

static HRESULT STDMETHODCALLTYPE d2d_outline_sink_Close(ID2D1SimplifiedGeometrySink *iface)
{
    return S_OK;
}

static const ID2D1SimplifiedGeometrySinkVtbl d2d_outline_sink_vtbl =
{
    d2d_outline_sink_QueryInterface,
    d2d_outline_sink_AddRef,
    d2d_outline_sink_Release,
    d2d_outline_sink_SetFillMode,
    d2d_outline_sink_SetSegmentFlags,
    d2d_outline_sink_BeginFigure,
    d2d_outline_sink_AddLines,
    d2d_outline_sink_AddBeziers,
    d2d_outline_sink_EndFigure,
    d2d_outline_sink_Close,
};

HRESULT d2d_geometry_get_widened_bounds(ID2D1Geometry *geometry, float stroke_width, ID2D1StrokeStyle *stroke_style,
        const D2D1_MATRIX_3X2_F *transform, float tolerance, D2D1_RECT_F *bounds)
{
    static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
    struct d2d_stroke_style *style = unsafe_impl_from_ID2D1StrokeStyle(stroke_style);
    struct d2d_outline_sink sink;
    HRESULT hr;

    memset(&sink, 0, sizeof(sink));
    sink.ID2D1SimplifiedGeometrySink_iface.lpVtbl = &d2d_outline_sink_vtbl;
    sink.widen = TRUE;
    sink.half = fabsf(stroke_width) / 2.0f;
    sink.join = style ? style->desc.lineJoin : D2D1_LINE_JOIN_MITER;
    sink.miter_limit = style ? max(style->desc.miterLimit, 1.0f) : 10.0f;
    sink.start_cap = style ? style->desc.startCap : D2D1_CAP_STYLE_FLAT;
    sink.end_cap = style ? style->desc.endCap : D2D1_CAP_STYLE_FLAT;
    sink.transform = transform ? *transform : identity;

    /* The pen belongs to the shape: both are transformed together, afterwards. */
    hr = ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES, NULL, tolerance,
            &sink.ID2D1SimplifiedGeometrySink_iface);
    if (SUCCEEDED(hr))
        hr = sink.hr;
    free(sink.points);
    if (FAILED(hr))
        return hr;
    if (sink.any)
    {
        *bounds = sink.bounds;
    }
    else
    {
        bounds->left = bounds->top = INFINITY;
        bounds->right = bounds->bottom = FLT_MAX;
    }
    return S_OK;
}

HRESULT d2d_geometry_compute_length(ID2D1Geometry *geometry, const D2D1_MATRIX_3X2_F *transform, float tolerance,
        float *length)
{
    struct d2d_outline_sink sink;
    HRESULT hr;

    memset(&sink, 0, sizeof(sink));
    sink.ID2D1SimplifiedGeometrySink_iface.lpVtbl = &d2d_outline_sink_vtbl;
    hr = ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES, transform, tolerance,
            &sink.ID2D1SimplifiedGeometrySink_iface);
    if (SUCCEEDED(hr))
        hr = sink.hr;
    free(sink.points);
    if (SUCCEEDED(hr))
        *length = sink.length;
    return hr;
}

/* the smallest rectangle around ellipses of one size; the outline of a shape with round corners is stretched between four */
void d2d_ellipses_get_bounds(const D2D1_POINT_2F *centres, unsigned int count, float rx, float ry,
        const D2D1_MATRIX_3X2_F *transform, D2D1_RECT_F *bounds)
{
    float x = rx, y = ry;
    D2D1_POINT_2F c;
    unsigned int i;

    if (transform)
    {
        x = sqrtf(rx * rx * transform->_11 * transform->_11 + ry * ry * transform->_21 * transform->_21);
        y = sqrtf(rx * rx * transform->_12 * transform->_12 + ry * ry * transform->_22 * transform->_22);
    }
    for (i = 0; i < count; ++i)
    {
        c = centres[i];
        if (transform)
            d2d_point_transform(&c, transform, centres[i].x, centres[i].y);
        if (!i)
        {
            bounds->left = bounds->right = c.x;
            bounds->top = bounds->bottom = c.y;
        }
        else
        {
            d2d_rect_expand(bounds, &c);
        }
    }
    bounds->left -= x;
    bounds->top -= y;
    bounds->right += x;
    bounds->bottom += y;
}
