/*
 * Direct2D: two shapes made into one (union, intersection, what only one of them has, the first without the second).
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

/* Both shapes are asked for their outlines as straight lines.  Every height at which a line begins, ends or meets another
 * one cuts the plane into bands; inside a band no two lines cross, so walking through it from left to right tells which
 * parts belong to the result.  The borders of those parts, and the pieces of the cuts that have the result on one side
 * only, are the new outline; they are put together to closed figures at the end.  All points lie on a fine grid, so equal
 * points are equal to the last bit. */

#include "d2d1_private.h"

#include <float.h>
#include <math.h>

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

#define GRID 1024.0

struct line
{
    double x0, y0, x1, y1;          /* y0 < y1 */
    int down;                       /* the outline ran downwards here: 1, upwards: -1 */
    unsigned int shape;             /* 0 or 1 */
};

struct outline_sink
{
    ID2D1SimplifiedGeometrySink ID2D1SimplifiedGeometrySink_iface;
    LONG refcount;
    struct line *lines;
    size_t size, count;
    D2D1_FILL_MODE fill[2];
    unsigned int shape;
    BOOL filled, failed;
    double grid;
    double start_x, start_y, x, y;
};

static struct outline_sink *impl_from_sink(ID2D1SimplifiedGeometrySink *iface)
{
    return CONTAINING_RECORD(iface, struct outline_sink, ID2D1SimplifiedGeometrySink_iface);
}

static double on_grid(const struct outline_sink *o, double v)
{
    return floor(v * o->grid + 0.5) / o->grid;
}

static void outline_line_to(struct outline_sink *o, double x, double y)
{
    struct line *l;

    if (o->filled && y != o->y)
    {
        if (!d2d_array_reserve((void **)&o->lines, &o->size, o->count + 1, sizeof(*o->lines)))
        {
            o->failed = TRUE;
            return;
        }
        l = &o->lines[o->count++];
        l->down = y > o->y ? 1 : -1;
        l->shape = o->shape;
        if (l->down > 0)
            l->x0 = o->x, l->y0 = o->y, l->x1 = x, l->y1 = y;
        else
            l->x0 = x, l->y0 = y, l->x1 = o->x, l->y1 = o->y;
    }
    o->x = x;
    o->y = y;
}

static HRESULT STDMETHODCALLTYPE outline_sink_QueryInterface(ID2D1SimplifiedGeometrySink *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_ID2D1SimplifiedGeometrySink) || IsEqualGUID(iid, &IID_IUnknown))
    {
        *out = iface;
        ID2D1SimplifiedGeometrySink_AddRef(iface);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE outline_sink_AddRef(ID2D1SimplifiedGeometrySink *iface)
{
    return InterlockedIncrement(&impl_from_sink(iface)->refcount);
}

static ULONG STDMETHODCALLTYPE outline_sink_Release(ID2D1SimplifiedGeometrySink *iface)
{
    return InterlockedDecrement(&impl_from_sink(iface)->refcount);
}

static void STDMETHODCALLTYPE outline_sink_SetFillMode(ID2D1SimplifiedGeometrySink *iface, D2D1_FILL_MODE mode)
{
    struct outline_sink *o = impl_from_sink(iface);

    o->fill[o->shape] = mode;
}

static void STDMETHODCALLTYPE outline_sink_SetSegmentFlags(ID2D1SimplifiedGeometrySink *iface, D2D1_PATH_SEGMENT flags)
{
}

static void STDMETHODCALLTYPE outline_sink_BeginFigure(ID2D1SimplifiedGeometrySink *iface, D2D1_POINT_2F start,
        D2D1_FIGURE_BEGIN begin)
{
    struct outline_sink *o = impl_from_sink(iface);

    o->filled = begin == D2D1_FIGURE_BEGIN_FILLED;
    o->x = o->start_x = on_grid(o, start.x);
    o->y = o->start_y = on_grid(o, start.y);
}

static void STDMETHODCALLTYPE outline_sink_AddLines(ID2D1SimplifiedGeometrySink *iface, const D2D1_POINT_2F *points,
        UINT32 count)
{
    struct outline_sink *o = impl_from_sink(iface);
    UINT32 i;

    for (i = 0; i < count; ++i)
        outline_line_to(o, on_grid(o, points[i].x), on_grid(o, points[i].y));
}

static void STDMETHODCALLTYPE outline_sink_AddBeziers(ID2D1SimplifiedGeometrySink *iface,
        const D2D1_BEZIER_SEGMENT *beziers, UINT32 count)
{
    struct outline_sink *o = impl_from_sink(iface);
    UINT32 i, j;

    /* A shape that was asked for lines has none; if one comes all the same it is cut into pieces here. */
    for (i = 0; i < count; ++i)
    {
        double x = o->x, y = o->y;

        for (j = 1; j <= 16; ++j)
        {
            double t = j / 16.0, u = 1.0 - t, a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;

            outline_line_to(o, on_grid(o, a * x + b * beziers[i].point1.x + c * beziers[i].point2.x + d * beziers[i].point3.x),
                    on_grid(o, a * y + b * beziers[i].point1.y + c * beziers[i].point2.y + d * beziers[i].point3.y));
        }
    }
}

static void STDMETHODCALLTYPE outline_sink_EndFigure(ID2D1SimplifiedGeometrySink *iface, D2D1_FIGURE_END end)
{
    struct outline_sink *o = impl_from_sink(iface);

    outline_line_to(o, o->start_x, o->start_y);
}

static HRESULT STDMETHODCALLTYPE outline_sink_Close(ID2D1SimplifiedGeometrySink *iface)
{
    return S_OK;
}

static const struct ID2D1SimplifiedGeometrySinkVtbl outline_sink_vtbl =
{
    outline_sink_QueryInterface,
    outline_sink_AddRef,
    outline_sink_Release,
    outline_sink_SetFillMode,
    outline_sink_SetSegmentFlags,
    outline_sink_BeginFigure,
    outline_sink_AddLines,
    outline_sink_AddBeziers,
    outline_sink_EndFigure,
    outline_sink_Close,
};

static int __cdecl compare_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return x < y ? -1 : x > y;
}

struct crossing
{
    double x;                       /* in the middle of the band */
    const struct line *line;
};

static int __cdecl compare_crossing(const void *a, const void *b)
{
    const struct crossing *x = a, *y = b;

    if (x->x != y->x)
        return x->x < y->x ? -1 : 1;
    return x->line < y->line ? -1 : x->line > y->line;
}

struct border
{
    double x0, y0, x1, y1;          /* the result lies to the right of the way from 0 to 1 (y grows downwards) */
    int next;                       /* the next border that begins at the same place, -1 = none */
    BOOL used;
};

struct borders
{
    struct border *b;
    size_t size, count;
    BOOL failed;
};

static void borders_add(struct borders *borders, double x0, double y0, double x1, double y1)
{
    struct border *b;

    if (x0 == x1 && y0 == y1)
        return;
    if (!d2d_array_reserve((void **)&borders->b, &borders->size, borders->count + 1, sizeof(*borders->b)))
    {
        borders->failed = TRUE;
        return;
    }
    b = &borders->b[borders->count++];
    b->x0 = x0, b->y0 = y0, b->x1 = x1, b->y1 = y1;
    b->next = -1;
    b->used = FALSE;
}

static double line_x(const struct line *l, double y)
{
    if (y <= l->y0)
        return l->x0;
    if (y >= l->y1)
        return l->x1;
    return l->x0 + (l->x1 - l->x0) * (y - l->y0) / (l->y1 - l->y0);
}

static BOOL belongs(D2D1_COMBINE_MODE mode, const D2D1_FILL_MODE *fill, const int *winding, const int *crossed)
{
    BOOL a = fill[0] == D2D1_FILL_MODE_WINDING ? winding[0] != 0 : crossed[0] & 1;
    BOOL b = fill[1] == D2D1_FILL_MODE_WINDING ? winding[1] != 0 : crossed[1] & 1;

    switch (mode)
    {
        case D2D1_COMBINE_MODE_INTERSECT: return a && b;
        case D2D1_COMBINE_MODE_XOR:       return !a != !b;
        case D2D1_COMBINE_MODE_EXCLUDE:   return a && !b;
        default:                          return a || b;
    }
}

/* The heights at which something changes. */
static double *find_levels(const struct outline_sink *o, size_t *count)
{
    size_t i, j, size = 0, n = 0, m;
    double *y = NULL;

    if (!d2d_array_reserve((void **)&y, &size, 2 * o->count + 1, sizeof(*y)))
        return NULL;
    for (i = 0; i < o->count; ++i)
    {
        y[n++] = o->lines[i].y0;
        y[n++] = o->lines[i].y1;
    }
    for (i = 0; i < o->count; ++i)
    {
        const struct line *a = &o->lines[i];
        double a_left = min(a->x0, a->x1), a_right = max(a->x0, a->x1);

        for (j = i + 1; j < o->count; ++j)
        {
            const struct line *b = &o->lines[j];
            double top = max(a->y0, b->y0), bottom = min(a->y1, b->y1), d0, d1, at;

            if (top >= bottom || max(b->x0, b->x1) < a_left || min(b->x0, b->x1) > a_right)
                continue;
            d0 = line_x(a, top) - line_x(b, top);
            d1 = line_x(a, bottom) - line_x(b, bottom);
            if (!((d0 < 0.0 && d1 > 0.0) || (d0 > 0.0 && d1 < 0.0)))
                continue;
            at = on_grid(o, top + (bottom - top) * d0 / (d0 - d1));
            if (at <= top || at >= bottom)
                continue;
            if (!d2d_array_reserve((void **)&y, &size, n + 1, sizeof(*y)))
            {
                free(y);
                return NULL;
            }
            y[n++] = at;
        }
    }
    qsort(y, n, sizeof(*y), compare_double);
    for (i = 0, m = 0; i < n; ++i)
        if (!m || y[i] != y[m - 1])
            y[m++] = y[i];
    *count = m;
    return y;
}

/* The pieces of a cut with the result on one side only.  "above" and "below" are pairs of left and right ends. */
static void add_cut(struct borders *borders, double y, const double *above, size_t above_count, const double *below,
        size_t below_count)
{
    size_t i = 0, j = 0;
    double x = 0.0;

    while (i < above_count || j < below_count)
    {
        double next = i < above_count && (j >= below_count || above[i] <= below[j]) ? above[i] : below[j];

        if (next > x && (i & 1) != (j & 1))
        {
            if (j & 1)
                borders_add(borders, x, y, next, y);
            else
                borders_add(borders, next, y, x, y);
        }
        x = next;
        while (i < above_count && above[i] == next) ++i;
        while (j < below_count && below[j] == next) ++j;
    }
}

static BOOL find_borders(const struct outline_sink *o, D2D1_COMBINE_MODE mode, const double *levels, size_t level_count,
        struct borders *borders)
{
    double *above = NULL, *below = NULL, *bottom = NULL, *swap;
    size_t above_count = 0, below_count, bottom_count, n, i, k;
    struct crossing *c = NULL;
    BOOL ret = FALSE;

    if (!(c = malloc((o->count + 1) * sizeof(*c))) || !(above = malloc((o->count + 2) * sizeof(*above)))
            || !(below = malloc((o->count + 2) * sizeof(*below))) || !(bottom = malloc((o->count + 2) * sizeof(*bottom))))
        goto done;

    for (k = 0; k + 1 < level_count; ++k)
    {
        double y0 = levels[k], y1 = levels[k + 1], middle = (y0 + y1) / 2.0, last0 = -DBL_MAX, last1 = -DBL_MAX;
        int winding[2] = {0, 0}, crossed[2] = {0, 0};
        BOOL inside = FALSE, now;

        for (i = 0, n = 0; i < o->count; ++i)
        {
            const struct line *l = &o->lines[i];

            if (l->y0 <= y0 && l->y1 >= y1)
            {
                c[n].line = l;
                c[n++].x = line_x(l, middle);
            }
        }
        qsort(c, n, sizeof(*c), compare_crossing);

        below_count = bottom_count = 0;
        for (i = 0; i < n; ++i)
        {
            const struct line *l = c[i].line;
            double x0 = max(on_grid(o, line_x(l, y0)), last0), x1 = max(on_grid(o, line_x(l, y1)), last1);

            last0 = x0;
            last1 = x1;
            winding[l->shape] += l->down;
            ++crossed[l->shape];
            now = belongs(mode, o->fill, winding, crossed);
            if (now == inside)
                continue;
            inside = now;
            if (now)
                borders_add(borders, x1, y1, x0, y0);
            else
                borders_add(borders, x0, y0, x1, y1);
            /* An end that is the beginning of the next piece as well is none. */
            if (now && below_count && below[below_count - 1] == x0) --below_count;
            else below[below_count++] = x0;
            if (now && bottom_count && bottom[bottom_count - 1] == x1) --bottom_count;
            else bottom[bottom_count++] = x1;
        }
        add_cut(borders, y0, above, above_count, below, below_count);
        swap = above, above = bottom, bottom = swap;
        above_count = bottom_count;
    }
    if (level_count)
        add_cut(borders, levels[level_count - 1], above, above_count, NULL, 0);
    ret = !borders->failed;

done:
    free(c);
    free(above);
    free(below);
    free(bottom);
    return ret;
}

struct point { double x, y; };

/* Points between two others on (nearly) the same line are left out. */
static size_t straighten(struct point *p, size_t n, double most)
{
    size_t from = 0, i, k, m = 0;

    if (n < 4)
        return n;
    /* Begin at a corner: the point furthest to the left (the lowest of them). */
    for (i = 1; i < n; ++i)
        if (p[i].x < p[from].x || (p[i].x == p[from].x && p[i].y < p[from].y))
            from = i;
    if (from)
    {
        struct point *t = malloc(n * sizeof(*t));

        if (!t)
            return n;
        for (i = 0; i < n; ++i)
            t[i] = p[(from + i) % n];
        memcpy(p, t, n * sizeof(*t));
        free(t);
    }

    from = 0;
    m = 1;
    while (from < n)
    {
        size_t last = from + 1;

        for (i = from + 2; i <= n; ++i)
        {
            const struct point *a = &p[from], *b = i < n ? &p[i] : &p[0];
            double dx = b->x - a->x, dy = b->y - a->y, length = sqrt(dx * dx + dy * dy);

            if (length == 0.0)
                break;
            for (k = from + 1; k < i; ++k)
            {
                double along = ((p[k].x - a->x) * dx + (p[k].y - a->y) * dy) / length;

                if (fabs((p[k].x - a->x) * dy - (p[k].y - a->y) * dx) / length > most || along < 0.0 || along > length)
                    break;
            }
            if (k < i)
                break;
            last = i;
        }
        if (last >= n)
            break;
        /* (p[m - 1] is a copy of p[from]; what is written lies in front of what is read) */
        p[m++] = p[last];
        from = last;
    }
    return m;
}

static BOOL give_figures(struct borders *borders, double grid, ID2D1SimplifiedGeometrySink *sink)
{
    size_t i, buckets, count = borders->count;
    struct point *p = NULL;
    D2D1_POINT_2F *out = NULL;
    size_t size = 0, out_size = 0, n;
    BOOL ret = FALSE;
    int *first;

#define BUCKET(x, y) ((((UINT64)(INT64)((x) * grid) * 0x9e3779b97f4a7c15ull) ^ ((UINT64)(INT64)((y) * grid) * 0xc2b2ae3d27d4eb4full)) >> 20) % buckets
    buckets = count | 1;
    if (!(first = malloc(buckets * sizeof(*first))))
        return FALSE;
    memset(first, 0xff, buckets * sizeof(*first));
    for (i = count; i--;)
    {
        size_t h = BUCKET(borders->b[i].x0, borders->b[i].y0);

        borders->b[i].next = first[h];
        first[h] = i;
    }

    for (i = 0; i < count; ++i)
    {
        struct border *b = &borders->b[i];
        double x = b->x0, y = b->y0;

        if (b->used)
            continue;
        n = 0;
        for (;;)
        {
            struct border *best = NULL;
            double turn = -DBL_MAX, dx, dy;
            int k;

            if (!d2d_array_reserve((void **)&p, &size, n + 1, sizeof(*p)))
                goto done;
            p[n].x = b->x0;
            p[n++].y = b->y0;
            b->used = TRUE;
            if (b->x1 == x && b->y1 == y)
                break;
            /* Where two figures touch in a point the way goes on with the sharpest turn to the right: each keeps to itself. */
            dx = b->x1 - b->x0;
            dy = b->y1 - b->y0;
            for (k = first[BUCKET(b->x1, b->y1)]; k != -1; k = borders->b[k].next)
            {
                struct border *q = &borders->b[k];
                double qx = q->x1 - q->x0, qy = q->y1 - q->y0, a;

                if (q->used || q->x0 != b->x1 || q->y0 != b->y1)
                    continue;
                a = atan2(dx * qy - dy * qx, dx * qx + dy * qy);
                if (!best || a > turn)
                {
                    best = q;
                    turn = a;
                }
            }
            if (!best)
            {
                ERR("An outline is not closed.\n");
                break;
            }
            b = best;
        }

        n = straighten(p, n, 1.5 / grid);
        if (n < 3)
            continue;
        if (!d2d_array_reserve((void **)&out, &out_size, n, sizeof(*out)))
            goto done;
        for (size_t k = 0; k < n; ++k)
        {
            out[k].x = p[k].x;
            out[k].y = p[k].y;
        }
        ID2D1SimplifiedGeometrySink_BeginFigure(sink, out[0], D2D1_FIGURE_BEGIN_FILLED);
        ID2D1SimplifiedGeometrySink_AddLines(sink, out + 1, n - 1);
        ID2D1SimplifiedGeometrySink_EndFigure(sink, D2D1_FIGURE_END_CLOSED);
    }
#undef BUCKET
    ret = TRUE;

done:
    free(first);
    free(p);
    free(out);
    return ret;
}

/* "second" may be missing: the first shape alone, without lines inside of it. */
HRESULT d2d_geometry_combine(D2D1_COMBINE_MODE mode, ID2D1Geometry *first, const D2D1_MATRIX_3X2_F *first_transform,
        ID2D1Geometry *second, const D2D1_MATRIX_3X2_F *second_transform, float tolerance, ID2D1SimplifiedGeometrySink *sink)
{
    struct outline_sink o = {{&outline_sink_vtbl}};
    struct borders borders = {0};
    size_t i, level_count = 0;
    double *levels, most = 0.0;
    HRESULT hr = S_OK;

    if (tolerance <= 0.0f)
        tolerance = D2D1_DEFAULT_FLATTENING_TOLERANCE;

    o.refcount = 1;
    o.grid = GRID;
    for (o.shape = 0; o.shape < 2 && SUCCEEDED(hr); ++o.shape)
    {
        ID2D1Geometry *geometry = o.shape ? second : first;

        if (geometry)
            hr = ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_LINES,
                    o.shape ? second_transform : first_transform, tolerance, &o.ID2D1SimplifiedGeometrySink_iface);
    }
    if (SUCCEEDED(hr) && o.failed)
        hr = E_OUTOFMEMORY;
    if (FAILED(hr))
    {
        free(o.lines);
        return hr;
    }

    /* Shapes without an end ("everything") have places no grid that fine can hold. */
    for (i = 0; i < o.count; ++i)
        most = max(most, max(max(fabs(o.lines[i].x0), fabs(o.lines[i].x1)), max(fabs(o.lines[i].y0), fabs(o.lines[i].y1))));
    while (most * o.grid > 1e13)
        o.grid /= 2.0;
    if (o.grid != GRID)
    {
        for (i = 0; i < o.count; ++i)
        {
            struct line *l = &o.lines[i];

            l->x0 = on_grid(&o, l->x0), l->y0 = on_grid(&o, l->y0), l->x1 = on_grid(&o, l->x1), l->y1 = on_grid(&o, l->y1);
        }
    }

    if (!(levels = find_levels(&o, &level_count)) || !find_borders(&o, mode, levels, level_count, &borders)
            || !give_figures(&borders, o.grid, sink))
        hr = E_OUTOFMEMORY;

    free(levels);
    free(borders.b);
    free(o.lines);
    return hr;
}
