/*
 * Shapes with smooth edges, and lines with patterns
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

/* MyOS (0265): how much of each pixel a shape covers, worked out in LINES lines per pixel with exact ends.  A pen is a heap of
 * convex pieces (sides, joins, ends) that turn the same way round, so that what lies under several of them counts once. */

#include "d2d1_private.h"

#define LINES 16

struct d2d_edge
{
    float x, y0, y1, slope;             /* x at y0 */
    int winding;
};

struct d2d_shape
{
    ID2D1SimplifiedGeometrySink ID2D1SimplifiedGeometrySink_iface;
    struct d2d_edge *edges;
    size_t edges_size, edge_count;
    D2D1_POINT_2F *points;
    size_t points_size, count;
    BOOL hollow, winding;
    HRESULT hr;
    float left, top, right, bottom;

    /* the pen; without one the inside is filled */
    BOOL pen;
    float half, miter_limit, *dashes, dash_offset;
    unsigned int dash_count;
    D2D1_LINE_JOIN join;
    D2D1_CAP_STYLE start_cap, end_cap, dash_cap;
    D2D1_MATRIX_3X2_F transform;

    /* MyOS (0284): only one point is asked for, no edge is kept */
    BOOL ask, near_edge;
    D2D1_POINT_2F point;
    float reach;                        /* so far from an edge still counts */
    int crossings, turns;               /* of a line from the point to the right */

    /* MyOS (0322): the pieces go to somebody else, no edge is kept */
    ID2D1SimplifiedGeometrySink *out;
};

static inline struct d2d_shape *impl_from_ID2D1SimplifiedGeometrySink(ID2D1SimplifiedGeometrySink *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_shape, ID2D1SimplifiedGeometrySink_iface);
}

static void d2d_shape_ask_edge(struct d2d_shape *s, const D2D1_POINT_2F *a, const D2D1_POINT_2F *b)
{
    float ax = a->x - s->point.x, ay = a->y - s->point.y, bx = b->x - s->point.x, by = b->y - s->point.y;
    float dx = bx - ax, dy = by - ay, length = dx * dx + dy * dy, t;

    if ((ay <= 0.0f) != (by <= 0.0f) && ax - ay * dx / dy > 0.0f)
    {
        ++s->crossings;
        s->turns += dy > 0.0f ? 1 : -1;
    }
    if (!s->near_edge)
    {
        t = length > 0.0f ? -(ax * dx + ay * dy) / length : 0.0f;
        t = max(0.0f, min(1.0f, t));
        ax += t * dx;
        ay += t * dy;
        s->near_edge = ax * ax + ay * ay <= s->reach * s->reach;
    }
}

static void d2d_shape_add_edge(struct d2d_shape *s, const D2D1_POINT_2F *a, const D2D1_POINT_2F *b)
{
    struct d2d_edge *e;

    if (!isfinite(a->x) || !isfinite(a->y) || !isfinite(b->x) || !isfinite(b->y))
        return;
    if (s->ask)
    {
        d2d_shape_ask_edge(s, a, b);
        return;
    }
    s->left = min(s->left, min(a->x, b->x));
    s->right = max(s->right, max(a->x, b->x));
    s->top = min(s->top, min(a->y, b->y));
    s->bottom = max(s->bottom, max(a->y, b->y));
    if (a->y == b->y)
        return;
    if (!d2d_array_reserve((void **)&s->edges, &s->edges_size, s->edge_count + 1, sizeof(*s->edges)))
    {
        s->hr = E_OUTOFMEMORY;
        return;
    }
    e = &s->edges[s->edge_count++];
    e->winding = a->y < b->y ? 1 : -1;
    if (e->winding < 0)
    {
        const D2D1_POINT_2F *t = a;

        a = b;
        b = t;
    }
    e->x = a->x;
    e->y0 = a->y;
    e->y1 = b->y;
    e->slope = (b->x - a->x) / (b->y - a->y);
}

static void d2d_shape_add_polygon(struct d2d_shape *s, const D2D1_POINT_2F *points, size_t count)
{
    size_t i;

    if (s->out)
    {
        for (i = 0; i < count; ++i)
            if (!isfinite(points[i].x) || !isfinite(points[i].y))
                return;
        ID2D1SimplifiedGeometrySink_BeginFigure(s->out, points[0], D2D1_FIGURE_BEGIN_FILLED);
        ID2D1SimplifiedGeometrySink_AddLines(s->out, points + 1, count - 1);
        ID2D1SimplifiedGeometrySink_EndFigure(s->out, D2D1_FIGURE_END_CLOSED);
        return;
    }
    for (i = 0; i < count; ++i)
        d2d_shape_add_edge(s, &points[i], &points[(i + 1) % count]);
}

/* a convex piece of the pen: transformed, and always the same way round */
static void d2d_shape_add_piece(struct d2d_shape *s, const D2D1_POINT_2F *points, unsigned int count)
{
    D2D1_POINT_2F q[33], t;
    float area = 0.0f;
    unsigned int i;

    for (i = 0; i < count; ++i)
        d2d_point_transform(&q[i], &s->transform, points[i].x, points[i].y);
    for (i = 0; i < count; ++i)
        area += q[i].x * q[(i + 1) % count].y - q[(i + 1) % count].x * q[i].y;
    if (area < 0.0f)
    {
        for (i = 0; i < count / 2; ++i)
        {
            t = q[i];
            q[i] = q[count - 1 - i];
            q[count - 1 - i] = t;
        }
    }
    d2d_shape_add_polygon(s, q, count);
}

static void d2d_shape_add_circle(struct d2d_shape *s, const D2D1_POINT_2F *p)
{
    D2D1_POINT_2F q[32];
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(q); ++i)
    {
        q[i].x = p->x + s->half * cosf(i * 2.0f * (float)M_PI / ARRAY_SIZE(q));
        q[i].y = p->y + s->half * sinf(i * 2.0f * (float)M_PI / ARRAY_SIZE(q));
    }
    d2d_shape_add_piece(s, q, ARRAY_SIZE(q));
}

static BOOL d2d_shape_direction(D2D1_POINT_2F *d, const D2D1_POINT_2F *a, const D2D1_POINT_2F *b)
{
    float x = b->x - a->x, y = b->y - a->y, l = sqrtf(x * x + y * y);

    if (!(l > 0.0f))
        return FALSE;
    d->x = x / l;
    d->y = y / l;
    return TRUE;
}

static void d2d_shape_add_join(struct d2d_shape *s, const D2D1_POINT_2F *p, const D2D1_POINT_2F *d0, const D2D1_POINT_2F *d1)
{
    float cross = d0->x * d1->y - d0->y * d1->x, dot = d0->x * d1->x + d0->y * d1->y;
    float w = cross > 0.0f ? -s->half : s->half, x, y, l, ratio;
    BOOL miter = s->join == D2D1_LINE_JOIN_MITER || s->join == D2D1_LINE_JOIN_MITER_OR_BEVEL;
    D2D1_POINT_2F q[5];

    if (fabsf(cross) < 1e-6f && dot > 0.0f)
        return;
    /* Pieces of a curve run into each other, however the corners look. */
    if (dot > 0.94f)
        miter = TRUE;
    else if (s->join == D2D1_LINE_JOIN_ROUND)
    {
        d2d_shape_add_circle(s, p);
        return;
    }
    q[0] = *p;
    q[1].x = p->x - d0->y * w;
    q[1].y = p->y + d0->x * w;
    q[2].x = p->x - d1->y * w;
    q[2].y = p->y + d1->x * w;
    x = d0->x - d1->x;
    y = d0->y - d1->y;
    l = sqrtf(x * x + y * y);
    ratio = l < 1.99999f ? 1.0f / sqrtf(1.0f - l * l / 4.0f) : FLT_MAX;
    if (miter && l > 0.0f && (ratio <= s->miter_limit || s->join == D2D1_LINE_JOIN_MITER || dot > 0.94f))
    {
        if (ratio <= s->miter_limit || dot > 0.94f)
        {
            q[3] = q[2];
            q[2].x = p->x + x / l * ratio * s->half;
            q[2].y = p->y + y / l * ratio * s->half;
            d2d_shape_add_piece(s, q, 4);
            return;
        }
        else
        {
            /* The tip is cut off where the limit is. */
            float k = s->miter_limit * s->half, h = l / 2.0f, side;
            D2D1_POINT_2F u = {x / l, y / l}, v = {-u.y, u.x}, a = q[1], b = q[2];
            float along = (a.x - p->x) * u.x + (a.y - p->y) * u.y;

            side = (a.x - p->x) * v.x + (a.y - p->y) * v.y;
            /* Between the end of the side and the tip the width falls to nothing. */
            if (h > 0.0f && k > along && ratio * s->half > along)
            {
                float f = ratio == FLT_MAX ? 1.0f : (ratio * s->half - k) / (ratio * s->half - along);

                q[1] = a;
                q[2].x = p->x + u.x * k + v.x * side * f;
                q[2].y = p->y + u.y * k + v.y * side * f;
                q[3].x = p->x + u.x * k - v.x * side * f;
                q[3].y = p->y + u.y * k - v.y * side * f;
                q[4] = b;
                d2d_shape_add_piece(s, q, 5);
                return;
            }
        }
    }
    d2d_shape_add_piece(s, q, 3);
}

static void d2d_shape_add_cap(struct d2d_shape *s, const D2D1_POINT_2F *p, const D2D1_POINT_2F *out, D2D1_CAP_STYLE cap)
{
    float w = s->half;
    D2D1_POINT_2F q[4];

    if (cap == D2D1_CAP_STYLE_ROUND)
    {
        d2d_shape_add_circle(s, p);
        return;
    }
    if (cap != D2D1_CAP_STYLE_SQUARE && cap != D2D1_CAP_STYLE_TRIANGLE)
        return;
    q[0].x = p->x - out->y * w;
    q[0].y = p->y + out->x * w;
    if (cap == D2D1_CAP_STYLE_TRIANGLE)
    {
        q[1].x = p->x + out->x * w;
        q[1].y = p->y + out->y * w;
        q[2].x = p->x + out->y * w;
        q[2].y = p->y - out->x * w;
        d2d_shape_add_piece(s, q, 3);
        return;
    }
    q[1].x = q[0].x + out->x * w;
    q[1].y = q[0].y + out->y * w;
    q[3].x = p->x + out->y * w;
    q[3].y = p->y - out->x * w;
    q[2].x = q[3].x + out->x * w;
    q[2].y = q[3].y + out->y * w;
    d2d_shape_add_piece(s, q, 4);
}

/* a line through all the points, without gaps */
static void d2d_shape_add_line(struct d2d_shape *s, const D2D1_POINT_2F *points, size_t n, BOOL closed, D2D1_CAP_STYLE start_cap,
        D2D1_CAP_STYLE end_cap)
{
    D2D1_POINT_2F d, first, last, out, q[4];
    BOOL started = FALSE;
    float w = s->half;
    size_t i;

    for (i = 0; i + (closed ? 0 : 1) < n; ++i)
    {
        const D2D1_POINT_2F *a = &points[i], *b = &points[(i + 1) % n];

        if (!d2d_shape_direction(&d, a, b))
            continue;
        q[0].x = a->x - d.y * w;
        q[0].y = a->y + d.x * w;
        q[1].x = b->x - d.y * w;
        q[1].y = b->y + d.x * w;
        q[2].x = b->x + d.y * w;
        q[2].y = b->y - d.x * w;
        q[3].x = a->x + d.y * w;
        q[3].y = a->y - d.x * w;
        d2d_shape_add_piece(s, q, 4);
        if (started)
            d2d_shape_add_join(s, a, &last, &d);
        else
            first = d;
        last = d;
        started = TRUE;
    }
    if (!started)
    {
        /* A dot: only its ends are seen. */
        first.x = last.x = 1.0f;
        first.y = last.y = 0.0f;
        closed = FALSE;
        if (!n)
            return;
    }
    if (closed)
    {
        d2d_shape_add_join(s, &points[0], &last, &first);
        return;
    }
    out.x = -first.x;
    out.y = -first.y;
    d2d_shape_add_cap(s, &points[0], &out, start_cap);
    d2d_shape_add_cap(s, &points[n - 1], &last, end_cap);
}

/* the figure in s->points, cut into dashes */
static void d2d_shape_add_dashes(struct d2d_shape *s, BOOL closed)
{
    float total = 0.0f, at, left, unit = s->half * 2.0f, l, pos = 0.0f;
    size_t i, n = s->count, steps = closed ? n : n - 1, count = 0, size = 0, held = 0, held_size = 0;
    D2D1_POINT_2F d, p, *piece = NULL, *start = NULL;
    unsigned int k = 0;
    BOOL on = TRUE, first = TRUE;

    for (i = 0; i < s->dash_count; ++i)
        total += s->dashes[i];
    if (!(total * unit > 1e-4f))
    {
        d2d_shape_add_line(s, s->points, n, closed, s->start_cap, s->end_cap);
        return;
    }
    /* where in the pattern the figure begins */
    at = fmodf(s->dash_offset, s->dash_count & 1 ? 2.0f * total : total);
    if (at < 0.0f)
        at += s->dash_count & 1 ? 2.0f * total : total;
    while (at > 0.0f && at >= s->dashes[k])
    {
        at -= s->dashes[k];
        k = (k + 1) % s->dash_count;
        on = !on;
    }
    left = (s->dashes[k] - at) * unit;

#define ADD(q) do { if (!d2d_array_reserve((void **)&piece, &size, count + 1, sizeof(*piece))) { s->hr = E_OUTOFMEMORY; goto done; } piece[count++] = (q); } while (0)
    if (n && on)
        ADD(s->points[0]);
    for (i = 0; i < steps; ++i)
    {
        const D2D1_POINT_2F *a = &s->points[i], *b = &s->points[(i + 1) % n];

        if (!d2d_shape_direction(&d, a, b))
            continue;
        l = sqrtf((b->x - a->x) * (b->x - a->x) + (b->y - a->y) * (b->y - a->y));
        for (pos = 0.0f; l - pos >= left;)
        {
            pos += left;
            p.x = a->x + d.x * pos;
            p.y = a->y + d.y * pos;
            ADD(p);
            if (on)
            {
                /* A dash without length is a dot that knows its direction. */
                if (count >= 2 && !left)
                    piece[count - 1].x += d.x * unit * 1e-4f, piece[count - 1].y += d.y * unit * 1e-4f;
                /* The first dash of a closed figure waits for the last one: they may be one. */
                if (first && closed && d2d_array_reserve((void **)&start, &held_size, count, sizeof(*start)))
                {
                    memcpy(start, piece, count * sizeof(*start));
                    held = count;
                }
                else
                    d2d_shape_add_line(s, piece, count, FALSE, first && !closed ? s->start_cap : s->dash_cap, s->dash_cap);
                count = 0;
            }
            else
            {
                piece[0] = p;
                count = 1;
            }
            first = FALSE;
            on = !on;
            if (!on)
                count = 0;
            k = (k + 1) % s->dash_count;
            left = s->dashes[k] * unit;
            if (s->edge_count > 2000000)
                goto done;
        }
        left -= l - pos;
        if (on)
            ADD(*b);
    }
    if (on && count && held)
    {
        for (i = 1; i < held; ++i)
            ADD(start[i]);
        held = 0;
    }
    if (on && count >= 2)
        d2d_shape_add_line(s, piece, count, closed && first, first && !closed ? s->start_cap : s->dash_cap,
                closed ? s->dash_cap : s->end_cap);
#undef ADD
done:
    if (held)
        d2d_shape_add_line(s, start, held, FALSE, s->dash_cap, s->dash_cap);
    free(start);
    free(piece);
}

static HRESULT STDMETHODCALLTYPE d2d_shape_QueryInterface(ID2D1SimplifiedGeometrySink *iface, REFIID iid, void **out)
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
static ULONG STDMETHODCALLTYPE d2d_shape_AddRef(ID2D1SimplifiedGeometrySink *iface)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE d2d_shape_Release(ID2D1SimplifiedGeometrySink *iface)
{
    return 1;
}

static void STDMETHODCALLTYPE d2d_shape_SetFillMode(ID2D1SimplifiedGeometrySink *iface, D2D1_FILL_MODE mode)
{
    impl_from_ID2D1SimplifiedGeometrySink(iface)->winding = mode == D2D1_FILL_MODE_WINDING;
}

static void STDMETHODCALLTYPE d2d_shape_SetSegmentFlags(ID2D1SimplifiedGeometrySink *iface, D2D1_PATH_SEGMENT flags)
{
}

static void STDMETHODCALLTYPE d2d_shape_AddLines(ID2D1SimplifiedGeometrySink *iface, const D2D1_POINT_2F *points, UINT32 count)
{
    struct d2d_shape *s = impl_from_ID2D1SimplifiedGeometrySink(iface);

    if (!d2d_array_reserve((void **)&s->points, &s->points_size, s->count + count, sizeof(*s->points)))
    {
        s->hr = E_OUTOFMEMORY;
        return;
    }
    memcpy(&s->points[s->count], points, count * sizeof(*points));
    s->count += count;
}

static void STDMETHODCALLTYPE d2d_shape_BeginFigure(ID2D1SimplifiedGeometrySink *iface, D2D1_POINT_2F start_point,
        D2D1_FIGURE_BEGIN figure_begin)
{
    struct d2d_shape *s = impl_from_ID2D1SimplifiedGeometrySink(iface);

    s->count = 0;
    s->hollow = figure_begin == D2D1_FIGURE_BEGIN_HOLLOW;
    d2d_shape_AddLines(iface, &start_point, 1);
}

static void STDMETHODCALLTYPE d2d_shape_AddBeziers(ID2D1SimplifiedGeometrySink *iface, const D2D1_BEZIER_SEGMENT *beziers,
        UINT32 count)
{
    UINT32 i;

    /* only lines were asked for */
    for (i = 0; i < count; ++i)
        d2d_shape_AddLines(iface, &beziers[i].point3, 1);
}

static void STDMETHODCALLTYPE d2d_shape_EndFigure(ID2D1SimplifiedGeometrySink *iface, D2D1_FIGURE_END figure_end)
{
    struct d2d_shape *s = impl_from_ID2D1SimplifiedGeometrySink(iface);
    BOOL closed = figure_end == D2D1_FIGURE_END_CLOSED;

    if (SUCCEEDED(s->hr))
    {
        if (!s->pen)
        {
            if (!s->hollow)
                d2d_shape_add_polygon(s, s->points, s->count);
        }
        else if (s->dash_count)
            d2d_shape_add_dashes(s, closed);
        else
            d2d_shape_add_line(s, s->points, s->count, closed, s->start_cap, s->end_cap);
    }
    s->count = 0;
}

static HRESULT STDMETHODCALLTYPE d2d_shape_Close(ID2D1SimplifiedGeometrySink *iface)
{
    return S_OK;
}

static const ID2D1SimplifiedGeometrySinkVtbl d2d_shape_vtbl =
{
    d2d_shape_QueryInterface,
    d2d_shape_AddRef,
    d2d_shape_Release,
    d2d_shape_SetFillMode,
    d2d_shape_SetSegmentFlags,
    d2d_shape_BeginFigure,
    d2d_shape_AddLines,
    d2d_shape_AddBeziers,
    d2d_shape_EndFigure,
    d2d_shape_Close,
};

static int __cdecl d2d_edge_compare(const void *a, const void *b)
{
    const struct d2d_edge *l = a, *r = b;

    return l->y0 < r->y0 ? -1 : l->y0 > r->y0;
}

struct d2d_crossing
{
    float x;
    int winding;
};

/* covers the pixels between A and B of one line; LOW and HIGH: which part of the row is not empty any more */
static void d2d_mask_add_span(float *row, int width, float a, float b, float weight, int *low, int *high)
{
    int i, j;

    a = max(a, 0.0f);
    b = min(b, width);
    if (!(a < b))
        return;
    i = a;
    j = b;
    *low = min(*low, i);
    *high = max(*high, min(j + 1, width));
    if (i == j)
    {
        row[i] += (b - a) * weight;
        return;
    }
    row[i] += (i + 1 - a) * weight;
    if (j < width)
        row[j] += (b - j) * weight;
    for (++i; i < j; ++i)
        row[i] += weight;
}

static HRESULT d2d_shape_get_mask(struct d2d_shape *s, BOOL smooth, const RECT *clip, struct d2d_mask *mask)
{
    unsigned int lines = smooth ? LINES : 1, *active = NULL, active_count = 0, i, j;
    struct d2d_crossing *crossings = NULL;
    size_t next = 0;
    float *row = NULL;
    BOOL steady = FALSE;
    int x, y, width, height, low, high;
    HRESULT hr = S_OK;
    RECT r;

    memset(mask, 0, sizeof(*mask));
    if (FAILED(s->hr))
        return s->hr;
    if (!s->edge_count)
        return S_OK;
    r.left = floorf(max(s->left, clip->left));
    r.top = floorf(max(s->top, clip->top));
    r.right = ceilf(min(s->right, clip->right));
    r.bottom = ceilf(min(s->bottom, clip->bottom));
    if (r.left >= r.right || r.top >= r.bottom)
        return S_OK;
    width = r.right - r.left;
    height = r.bottom - r.top;
    qsort(s->edges, s->edge_count, sizeof(*s->edges), d2d_edge_compare);

    mask->bits = calloc(height, width);
    row = calloc(width + 1, sizeof(*row));
    active = malloc(s->edge_count * sizeof(*active));
    crossings = malloc(s->edge_count * sizeof(*crossings));
    if (!mask->bits || !row || !active || !crossings)
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    mask->left = r.left;
    mask->top = r.top;
    mask->width = width;
    mask->height = height;

    for (y = 0; y < height; ++y)
    {
        BYTE *bits = mask->bits + (size_t)y * width;
        float top = r.top + y, bottom = top + 1.0f;
        BOOL changes = FALSE, upright = TRUE;

        /* Which edges are in this row: the ones that have ended go, new ones come. */
        for (i = j = 0; i < active_count; ++i)
        {
            const struct d2d_edge *e = &s->edges[active[i]];

            if (e->y1 <= top)
            {
                changes = TRUE;
                continue;
            }
            active[j++] = active[i];
            if (e->y1 < bottom)
                changes = TRUE;
            if (e->slope)
                upright = FALSE;
        }
        active_count = j;
        for (; next < s->edge_count && s->edges[next].y0 < bottom; ++next)
        {
            if (s->edges[next].y1 <= top)
                continue;
            active[active_count++] = next;
            if (s->edges[next].y0 > top || s->edges[next].y1 < bottom || s->edges[next].slope || y)
                changes = TRUE;
            if (s->edges[next].slope)
                upright = FALSE;
        }
        if (!active_count)
        {
            steady = FALSE;
            continue;
        }
        /* The middle of a box looks like the row above. */
        if (steady && !changes && upright)
        {
            memcpy(bits, bits - width, width);
            continue;
        }

        low = width;
        high = 0;
        for (i = 0; i < lines; ++i)
        {
            float at = top + (i + 0.5f) / lines, start = 0.0f;
            unsigned int n = 0, k;
            int winding = 0;

            for (j = 0; j < active_count; ++j)
            {
                const struct d2d_edge *e = &s->edges[active[j]];
                struct d2d_crossing c;

                if (at < e->y0 || at >= e->y1)
                    continue;
                c.x = e->x + (at - e->y0) * e->slope - r.left;
                c.winding = e->winding;
                for (k = n++; k && crossings[k - 1].x > c.x; --k)
                    crossings[k] = crossings[k - 1];
                crossings[k] = c;
            }
            for (j = 0; j < n; ++j)
            {
                BOOL inside = s->pen || s->winding ? winding != 0 : winding & 1, now;

                winding += s->pen || s->winding ? crossings[j].winding : 1;
                now = s->pen || s->winding ? winding != 0 : winding & 1;
                if (!inside && now)
                    start = crossings[j].x;
                else if (inside && !now)
                {
                    if (smooth)
                        d2d_mask_add_span(row, width, start, crossings[j].x, 1.0f / LINES, &low, &high);
                    else        /* the pixels whose middle is inside */
                        d2d_mask_add_span(row, width, ceilf(start - 0.5f), ceilf(crossings[j].x - 0.5f), 1.0f,
                                &low, &high);
                }
            }
        }
        for (x = low; x < high; ++x)
        {
            bits[x] = min(row[x], 1.0f) * 255.0f + 0.5f;
            row[x] = 0.0f;
        }
        steady = upright && !changes;
    }

done:
    free(crossings);
    free(active);
    free(row);
    if (FAILED(hr))
        d2d_mask_free(mask);
    return hr;
}

static void d2d_shape_init(struct d2d_shape *s)
{
    memset(s, 0, sizeof(*s));
    s->ID2D1SimplifiedGeometrySink_iface.lpVtbl = &d2d_shape_vtbl;
    s->left = s->top = FLT_MAX;
    s->right = s->bottom = -FLT_MAX;
}

static void d2d_shape_cleanup(struct d2d_shape *s)
{
    free(s->edges);
    free(s->points);
}

void d2d_mask_free(struct d2d_mask *mask)
{
    free(mask->bits);
    mask->bits = NULL;
}

/* TRANSFORM leads to the pixels of the target.  A mask without bits: nothing is seen. */
HRESULT d2d_mask_create_fill(ID2D1Geometry *geometry, const D2D1_MATRIX_3X2_F *transform, BOOL smooth, const RECT *clip,
        struct d2d_mask *mask)
{
    struct d2d_shape s;
    HRESULT hr;

    mask->bits = NULL;
    d2d_shape_init(&s);
    if (SUCCEEDED(hr = ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES, transform, 0.025f,
            &s.ID2D1SimplifiedGeometrySink_iface)))
        hr = d2d_shape_get_mask(&s, smooth, clip, mask);
    d2d_shape_cleanup(&s);
    return hr;
}

/* What of the figure is under the pen; UNIT: length of a device independent unit for pens that do not grow with the drawing */
static HRESULT d2d_shape_add_stroke(struct d2d_shape *s, ID2D1Geometry *geometry, float width, const struct d2d_stroke_style *style,
        const D2D1_MATRIX_3X2_F *transform, float unit)
{
    static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
    static float pattern[][6] = {{0}, {2.0f, 2.0f}, {0.0f, 2.0f}, {2.0f, 2.0f, 0.0f, 2.0f}, {2.0f, 2.0f, 0.0f, 2.0f, 0.0f, 2.0f}};
    static const unsigned int pattern_count[] = {0, 2, 2, 4, 6};
    float scale = sqrtf(fabsf(transform->_11 * transform->_22 - transform->_12 * transform->_21));
    BOOL after = FALSE;
    unsigned int i;

    s->pen = TRUE;
    s->miter_limit = 10.0f;
    s->half = fabsf(width) / 2.0f;
    s->transform = *transform;
    if (style)
    {
        s->join = style->desc.lineJoin;
        s->start_cap = style->desc.startCap;
        s->end_cap = style->desc.endCap;
        s->dash_cap = style->desc.dashCap;
        s->miter_limit = max(style->desc.miterLimit, 1.0f);
        s->dash_offset = style->desc.dashOffset;
        if (style->desc.dashStyle == D2D1_DASH_STYLE_CUSTOM)
        {
            s->dashes = style->dashes;
            s->dash_count = style->dash_count;
        }
        else if (style->desc.dashStyle < ARRAY_SIZE(pattern))
        {
            s->dashes = pattern[style->desc.dashStyle];
            s->dash_count = pattern_count[style->desc.dashStyle];
        }
        for (i = 0; i < s->dash_count; ++i)
            if (!(s->dashes[i] >= 0.0f))
                s->dash_count = 0;
        /* A pen that does not grow with the drawing, or always is one pixel wide */
        if (style->desc.transformType != D2D1_STROKE_TRANSFORM_TYPE_NORMAL)
        {
            after = TRUE;
            s->transform = identity;
            s->half = style->desc.transformType == D2D1_STROKE_TRANSFORM_TYPE_HAIRLINE ? 0.5f : s->half * unit;
        }
    }
    return ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES, after ? transform : NULL,
            after || !(scale > 0.0f) ? 0.025f : 0.025f / scale, &s->ID2D1SimplifiedGeometrySink_iface);
}

HRESULT d2d_mask_create_stroke(ID2D1Geometry *geometry, float width, const struct d2d_stroke_style *style,
        const D2D1_MATRIX_3X2_F *transform, float unit, BOOL smooth, const RECT *clip, struct d2d_mask *mask)
{
    struct d2d_shape s;
    HRESULT hr;

    mask->bits = NULL;
    d2d_shape_init(&s);
    if (SUCCEEDED(hr = d2d_shape_add_stroke(&s, geometry, width, style, transform, unit)))
        hr = d2d_shape_get_mask(&s, smooth, clip, mask);
    d2d_shape_cleanup(&s);
    return hr;
}

/* MyOS (0284): FillContainsPoint and StrokeContainsPoint of every kind of geometry (measured on Windows 11: build/apptest/apps/d2dhit.cpp).  Curves become
 * chords that are at most TOLERANCE away, a point that is at most so far beside counts, too, in the space the transform leads to; one that is not above 0
 * means a quarter. */
HRESULT d2d_geometry_fill_contains(ID2D1Geometry *geometry, D2D1_POINT_2F point, const D2D1_MATRIX_3X2_F *transform,
        float tolerance, BOOL *contains)
{
    struct d2d_shape s;
    HRESULT hr;

    if (!(tolerance > 0.0f)) tolerance = D2D1_DEFAULT_FLATTENING_TOLERANCE;
    d2d_shape_init(&s);
    s.ask = TRUE;
    s.point = point;
    s.reach = tolerance;
    if (SUCCEEDED(hr = ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES, transform, tolerance,
            &s.ID2D1SimplifiedGeometrySink_iface)) && SUCCEEDED(hr = s.hr))
        *contains = s.near_edge || (s.winding ? s.turns != 0 : s.crossings & 1);
    d2d_shape_cleanup(&s);
    return hr;
}

/* SIMPLE: a rectangle or a circle; Windows works them out exactly, with a line of no width and a tolerance of nothing, too */
HRESULT d2d_geometry_stroke_contains(ID2D1Geometry *geometry, D2D1_POINT_2F point, float width, ID2D1StrokeStyle *style,
        const D2D1_MATRIX_3X2_F *transform, float tolerance, BOOL simple, D2D1_LINE_JOIN join, BOOL *contains)
{
    static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
    struct d2d_shape s;
    HRESULT hr;

    if (!transform) transform = &identity;
    if (!simple && (width == 0.0f || transform->_11 * transform->_22 == transform->_12 * transform->_21))
    {
        *contains = FALSE;
        return S_OK;
    }
    if (!(tolerance > 0.0f) && !(simple && tolerance == 0.0f)) tolerance = D2D1_DEFAULT_FLATTENING_TOLERANCE;
    d2d_shape_init(&s);
    s.ask = TRUE;
    s.point = point;
    s.reach = tolerance;
    s.join = join;
    if (SUCCEEDED(hr = d2d_shape_add_stroke(&s, geometry, width, unsafe_impl_from_ID2D1StrokeStyle(style), transform, 1.0f))
            && SUCCEEDED(hr = s.hr))
        *contains = s.near_edge || s.turns != 0;
    d2d_shape_cleanup(&s);
    return hr;
}

/* MyOS (0322): the outline of a shape as a shape of its own.  Its pieces lie over each other and all turn the same way round, so with D2D1_FILL_MODE_WINDING they cover what the
 * pen covers (compared with Windows 11: build/apptest/apps/d2dwiden.cpp).  There was none for any kind of geometry; Win2D's CanvasGeometry.Stroke works with it. */
HRESULT d2d_geometry_widen(ID2D1Geometry *geometry, float width, ID2D1StrokeStyle *style, const D2D1_MATRIX_3X2_F *transform,
        ID2D1SimplifiedGeometrySink *sink)
{
    static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};
    struct d2d_shape s;
    HRESULT hr;

    if (!transform) transform = &identity;
    ID2D1SimplifiedGeometrySink_SetFillMode(sink, D2D1_FILL_MODE_WINDING);
    if (width == 0.0f)
        return S_OK;
    d2d_shape_init(&s);
    s.out = sink;
    if (SUCCEEDED(hr = d2d_shape_add_stroke(&s, geometry, width, unsafe_impl_from_ID2D1StrokeStyle(style), transform, 1.0f)))
        hr = s.hr;
    d2d_shape_cleanup(&s);
    return hr;
}
