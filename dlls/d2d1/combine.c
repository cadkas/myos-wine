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
 * points are equal to the last bit.
 *
 * MyOS (0335): curves come out as curves, the whole of them or what is left (measured on Windows 11: build/apptest/apps/d2doutl.cpp).  Every corner of the lines a
 * curve was cut into knows its curve and the place on it.  Where the new outline goes from one of them to the next one of the same curve it is a piece of that
 * curve; only close to a crossing it is a line. */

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

#define NO_CURVE (~0u)

struct corner
{
    double x, y;                    /* on the grid */
    D2D1_POINT_2F p;                /* as it came */
    double t;                       /* the place on the curve */
    unsigned int curve;             /* NO_CURVE: an end of straight lines */
    int next;                       /* another one at the same place, -1 = none */
};

struct curve
{
    D2D1_POINT_2F p[4];
    unsigned int first, count;      /* its corners: count + 1 of them, one after the other */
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
    float tolerance;
    D2D1_POINT_2F at;
    struct corner *corners;
    size_t corner_size, corner_count;
    struct curve *curves;
    size_t curve_size, curve_count;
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

static void add_corner(struct outline_sink *o, const D2D1_POINT_2F *p, double t, unsigned int curve)
{
    struct corner *c;

    if (!o->filled)
        return;
    if (!d2d_array_reserve((void **)&o->corners, &o->corner_size, o->corner_count + 1, sizeof(*o->corners)))
    {
        o->failed = TRUE;
        return;
    }
    c = &o->corners[o->corner_count++];
    c->x = on_grid(o, p->x);
    c->y = on_grid(o, p->y);
    c->p = *p;
    c->t = t;
    c->curve = curve;
    c->next = -1;
}

static void outline_curve_to(struct outline_sink *o, const D2D1_POINT_2F p[4], unsigned int curve)
{
    D2D1_POINT_2F points[D2D_BEZIER_LINES + 1];
    double places[D2D_BEZIER_LINES + 1];
    unsigned int n = d2d_bezier_flatten(p, o->tolerance, points, places), i;

    for (i = 0; i <= n; ++i)
    {
        add_corner(o, &points[i], places[i], curve);
        if (i)
            outline_line_to(o, on_grid(o, points[i].x), on_grid(o, points[i].y));
    }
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
    o->at = start;
    add_corner(o, &start, 0.0, NO_CURVE);
}

static void STDMETHODCALLTYPE outline_sink_AddLines(ID2D1SimplifiedGeometrySink *iface, const D2D1_POINT_2F *points,
        UINT32 count)
{
    struct outline_sink *o = impl_from_sink(iface);
    UINT32 i;

    for (i = 0; i < count; ++i)
    {
        outline_line_to(o, on_grid(o, points[i].x), on_grid(o, points[i].y));
        add_corner(o, &points[i], 0.0, NO_CURVE);
        o->at = points[i];
    }
}

static void STDMETHODCALLTYPE outline_sink_AddBeziers(ID2D1SimplifiedGeometrySink *iface,
        const D2D1_BEZIER_SEGMENT *beziers, UINT32 count)
{
    struct outline_sink *o = impl_from_sink(iface);
    struct curve *c;
    UINT32 i;

    for (i = 0; i < count; ++i)
    {
        if (o->filled)
        {
            if (!d2d_array_reserve((void **)&o->curves, &o->curve_size, o->curve_count + 1, sizeof(*o->curves)))
            {
                o->failed = TRUE;
                return;
            }
            c = &o->curves[o->curve_count];
            c->p[0] = o->at;
            c->p[1] = beziers[i].point1;
            c->p[2] = beziers[i].point2;
            c->p[3] = beziers[i].point3;
            c->first = o->corner_count;
            outline_curve_to(o, c->p, o->curve_count);
            if (o->failed)
                return;
            c->count = o->corner_count - c->first - 1;
            ++o->curve_count;
        }
        o->at = beziers[i].point3;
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

struct piece
{
    BOOL line;                      /* up to b.point3 */
    D2D1_BEZIER_SEGMENT b;
};

struct figure
{
    D2D1_POINT_2F start;
    size_t first, count;
};

struct pieces
{
    struct piece *p;
    size_t size, count;
    struct figure *figures;
    size_t figure_size, figure_count;
    BOOL failed;
};

struct places                       /* the corners by where they are */
{
    int *first;
    size_t buckets;
    double grid;
};

static size_t place_of(double x, double y, double grid, size_t buckets)
{
    return ((((UINT64)(INT64)(x * grid) * 0x9e3779b97f4a7c15ull) ^ ((UINT64)(INT64)(y * grid) * 0xc2b2ae3d27d4eb4full)) >> 20) % buckets;
}

static int corner_at(const struct outline_sink *o, const struct places *places, const struct point *p)
{
    int k;

    for (k = places->first[place_of(p->x, p->y, places->grid, places->buckets)]; k != -1; k = o->corners[k].next)
        if (o->corners[k].x == p->x && o->corners[k].y == p->y) break;
    return k;
}

static int next_corner_at(const struct outline_sink *o, int k)
{
    const struct corner *c = &o->corners[k];
    int i;

    for (i = c->next; i != -1; i = o->corners[i].next)
        if (o->corners[i].x == c->x && o->corners[i].y == c->y) break;
    return i;
}

/* Is p on the way from a to b?  (as far as the grid lets it) */
static BOOL on_the_way(double x, double y, double x0, double y0, double x1, double y1, double most)
{
    double dx = x1 - x0, dy = y1 - y0, length = sqrt(dx * dx + dy * dy), along;

    if (length == 0.0)
        return FALSE;
    along = ((x - x0) * dx + (y - y0) * dy) / length;
    return fabs((x - x0) * dy - (y - y0) * dx) / length <= most && along >= 0.0 && along <= length;
}

/* How far the outline p, from its corner AT on, goes along a curve: from the curve's corner INDEX in the direction DIR.  STEP: 1 or -1, the way through p, which is closed.  Gives
 * the number of steps (at most MOST) and sets INDEX to the last corner it comes to.  Where something else ended the lines have more points than the curve has corners. */
static size_t follow(const struct outline_sink *o, const struct point *p, size_t n, size_t at, int step, size_t most,
        const struct curve *c, unsigned int *index, int dir)
{
    size_t walked = 0, i, k;

    while (dir < 0 ? *index > 0 : *index < c->count)
    {
        const struct corner *a = &o->corners[c->first + *index], *b = a + dir;

        if (a->x != b->x || a->y != b->y)        /* (else cut finer than the grid is) */
        {
            for (i = 1, k = at; ; ++i)
            {
                if (walked + i > most)
                    return walked;
                k = step > 0 ? (k + 1) % n : (k + n - 1) % n;
                if (p[k].x == b->x && p[k].y == b->y)
                    break;
                if (!on_the_way(p[k].x, p[k].y, a->x, a->y, b->x, b->y, 1.5 / o->grid))
                    return walked;
            }
            walked += i;
            at = k;
        }
        *index += dir;
    }
    return walked;
}

/* The curve that takes the outline furthest from p[at] on.  Gives the steps, 0: none does. */
static size_t find_curve(const struct outline_sink *o, const struct places *places, const struct point *p, size_t n, size_t at,
        int step, size_t most, unsigned int *curve, unsigned int *from, unsigned int *to)
{
    size_t best = 0, walked;
    int k, dir;

    for (k = corner_at(o, places, &p[at]); k != -1; k = next_corner_at(o, k))
    {
        const struct corner *c = &o->corners[k];

        if (c->curve == NO_CURVE)
            continue;
        for (dir = -1; dir <= 1; dir += 2)
        {
            unsigned int index = k - o->curves[c->curve].first;

            walked = follow(o, p, n, at, step, most, &o->curves[c->curve], &index, dir);
            if (walked > best)
            {
                best = walked;
                *curve = c->curve;
                *from = k - o->curves[c->curve].first;
                *to = index;
            }
        }
    }
    return best;
}

static struct piece *add_piece(struct pieces *out)
{
    if (!d2d_array_reserve((void **)&out->p, &out->size, out->count + 1, sizeof(*out->p)))
    {
        out->failed = TRUE;
        return NULL;
    }
    return &out->p[out->count++];
}

static D2D1_POINT_2F as_it_came(const struct outline_sink *o, const struct places *places, const struct point *p)
{
    D2D1_POINT_2F q;
    int k = corner_at(o, places, p);

    if (k != -1)
        return o->corners[k].p;
    q.x = p->x;
    q.y = p->y;
    return q;
}

/* Lines from p[from] to p[to] (n = p[0] again).  Points something else left behind on them are taken out, the corners of the shapes stay. */
static void add_lines(const struct outline_sink *o, const struct places *places, const struct point *p, size_t n, size_t from,
        size_t to, struct pieces *out)
{
    size_t last, i, k;
    struct piece *piece;

    while (from < to)
    {
        const struct point *a = &p[from % n];

        for (last = from + 1; last < to && corner_at(o, places, &p[last % n]) == -1; last = i)
        {
            i = last + 1;
            for (k = from + 1; k < i; ++k)
                if (!on_the_way(p[k % n].x, p[k % n].y, a->x, a->y, p[i % n].x, p[i % n].y, 1.5 / o->grid))
                    break;
            if (k < i)
                break;
        }
        if (!(piece = add_piece(out)))
            return;
        piece->line = TRUE;
        piece->b.point3 = as_it_came(o, places, &p[last % n]);
        from = last;
    }
}

static void add_curve(const struct curve *c, double t0, double t1, struct pieces *out)
{
    const D2D1_POINT_2F *p = c->p;
    struct piece *piece;
    D2D1_POINT_2F q[4];
    unsigned int i;

    if (!(piece = add_piece(out)))
        return;
    piece->line = FALSE;
    if (t0 == 0.0 && t1 == 1.0)
        memcpy(q, p, sizeof(q));
    else if (t0 == 1.0 && t1 == 0.0)
        q[0] = p[3], q[1] = p[2], q[2] = p[1], q[3] = p[0];
    else for (i = 0; i < 4; ++i)        /* what the curve is between the two places */
    {
        double a = i < 3 ? t0 : t1, b = i < 2 ? t0 : t1, d = i < 1 ? t0 : t1;
        double w0 = (1.0 - a) * (1.0 - b) * (1.0 - d), w3 = a * b * d;
        double w1 = a * (1.0 - b) * (1.0 - d) + (1.0 - a) * b * (1.0 - d) + (1.0 - a) * (1.0 - b) * d;
        double w2 = a * b * (1.0 - d) + a * (1.0 - b) * d + (1.0 - a) * b * d;

        q[i].x = w0 * p[0].x + w1 * p[1].x + w2 * p[2].x + w3 * p[3].x;
        q[i].y = w0 * p[0].y + w1 * p[1].y + w2 * p[2].y + w3 * p[3].y;
    }
    piece->b.point1 = q[1];
    piece->b.point2 = q[2];
    piece->b.point3 = q[3];
}

/* One closed way of n points becomes a figure that begins at its highest corner (the left one of several). */
static void add_figure(const struct outline_sink *o, const struct places *places, struct point *p, size_t n, struct pieces *out)
{
    size_t first = out->count, begin = 0, i, k, from, steps;
    unsigned int curve, c0, c1;
    struct figure *figure;
    D2D1_POINT_2F at, top;
    double area = 0.0;
    struct piece *t;

    for (i = 0; i < n; ++i)
        area += (p[i].x - p[0].x) * (p[(i + 1) % n].y - p[0].y) - (p[(i + 1) % n].x - p[0].x) * (p[i].y - p[0].y);
    if (area == 0.0)                /* there and back again: nothing is in it */
        return;

    /* Where to begin: not in the middle of a curve, nor on a line. */
    for (i = 0; i < n; ++i)
    {
        if (!o->curve_count || !(steps = find_curve(o, places, p, n, i, 1, n, &curve, &c0, &c1)))
            continue;
        begin = (i + n - follow(o, p, n, i, -1, n - steps, &o->curves[curve], &c0, c1 > c0 ? -1 : 1)) % n;
        break;
    }
    if (i == n)
    {
        for (i = 0; i < n && corner_at(o, places, &p[i]) == -1; ++i) ;
        if (i < n)
            begin = i;
        else for (i = 1; i < n; ++i)                /* only crossings: the one furthest to the left */
            if (p[i].x < p[begin].x || (p[i].x == p[begin].x && p[i].y < p[begin].y))
                begin = i;
    }
    if (begin)
    {
        struct point *turned = malloc(n * sizeof(*turned));

        if (!turned)
        {
            out->failed = TRUE;
            return;
        }
        for (i = 0; i < n; ++i)
            turned[i] = p[(begin + i) % n];
        memcpy(p, turned, n * sizeof(*p));
        free(turned);
    }

    for (k = from = 0; k < n;)
    {
        if (!o->curve_count || !(steps = find_curve(o, places, p, n, k, 1, n - k, &curve, &c0, &c1)))
        {
            ++k;
            continue;
        }
        add_lines(o, places, p, n, from, k, out);
        add_curve(&o->curves[curve], o->corners[o->curves[curve].first + c0].t, o->corners[o->curves[curve].first + c1].t, out);
        from = k += steps;
    }
    add_lines(o, places, p, n, from, n, out);
    if (out->failed || !d2d_array_reserve((void **)&out->figures, &out->figure_size, out->figure_count + 1, sizeof(*out->figures)))
    {
        out->failed = TRUE;
        return;
    }
    for (i = first; i < out->count && out->p[i].line; ++i) ;
    if (i == out->count && out->count - first < 3)          /* narrower than the grid */
    {
        out->count = first;
        return;
    }

    top = at = out->p[out->count - 1].b.point3;
    for (i = first, k = first; i < out->count; at = out->p[i++].b.point3)
        if (at.y < top.y || (at.y == top.y && at.x < top.x))
            top = at, k = i;
    if (k != first && (t = malloc((out->count - first) * sizeof(*t))))
    {
        size_t count = out->count - first;

        for (i = 0; i < count; ++i)
            t[i] = out->p[first + (k - first + i) % count];
        memcpy(&out->p[first], t, count * sizeof(*t));
        free(t);
    }
    figure = &out->figures[out->figure_count++];
    figure->start = out->p[out->count - 1].b.point3;
    figure->first = first;
    figure->count = out->count - first;
}

/* The figures in the order Windows gives them: the one that begins furthest down comes first. */
static int __cdecl compare_figures(const void *a, const void *b)
{
    const struct figure *x = a, *y = b;

    if (x->start.y != y->start.y)
        return x->start.y > y->start.y ? -1 : 1;
    return x->start.x > y->start.x ? -1 : x->start.x < y->start.x;
}

static BOOL give_figures(struct outline_sink *o, struct borders *borders, ID2D1SimplifiedGeometrySink *sink)
{
    size_t i, k, buckets, count = borders->count;
    struct places places = {0};
    struct pieces out = {0};
    struct point *p = NULL;
    double grid = o->grid;
    size_t size = 0, n;
    BOOL ret = FALSE;
    int *first;

    buckets = count | 1;
    if (!(first = malloc(buckets * sizeof(*first))))
        return FALSE;
    memset(first, 0xff, buckets * sizeof(*first));
    for (i = count; i--;)
    {
        size_t h = place_of(borders->b[i].x0, borders->b[i].y0, grid, buckets);

        borders->b[i].next = first[h];
        first[h] = i;
    }
    places.grid = grid;
    places.buckets = o->corner_count | 1;
    if (!(places.first = malloc(places.buckets * sizeof(*places.first))))
        goto done;
    memset(places.first, 0xff, places.buckets * sizeof(*places.first));
    for (i = o->corner_count; i--;)
    {
        size_t h = place_of(o->corners[i].x, o->corners[i].y, grid, places.buckets);

        o->corners[i].next = places.first[h];
        places.first[h] = i;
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
            for (k = first[place_of(b->x1, b->y1, grid, buckets)]; k != -1; k = borders->b[k].next)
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
        add_figure(o, &places, p, n, &out);
        if (out.failed)
            goto done;
    }

    qsort(out.figures, out.figure_count, sizeof(*out.figures), compare_figures);
    ID2D1SimplifiedGeometrySink_SetFillMode(sink, D2D1_FILL_MODE_ALTERNATE);
    for (i = 0; i < out.figure_count; ++i)
    {
        const struct figure *f = &out.figures[i];

        ID2D1SimplifiedGeometrySink_BeginFigure(sink, f->start, D2D1_FIGURE_BEGIN_FILLED);
        for (k = f->first; k < f->first + f->count; ++k)
        {
            if (out.p[k].line)
                ID2D1SimplifiedGeometrySink_AddLines(sink, &out.p[k].b.point3, 1);
            else
                ID2D1SimplifiedGeometrySink_AddBeziers(sink, &out.p[k].b, 1);
        }
        ID2D1SimplifiedGeometrySink_EndFigure(sink, D2D1_FIGURE_END_CLOSED);
    }
    ret = TRUE;

done:
    free(first);
    free(places.first);
    free(out.p);
    free(out.figures);
    free(p);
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
    o.tolerance = tolerance;
    for (o.shape = 0; o.shape < 2 && SUCCEEDED(hr); ++o.shape)
    {
        ID2D1Geometry *geometry = o.shape ? second : first;

        if (geometry)
            hr = ID2D1Geometry_Simplify(geometry, D2D1_GEOMETRY_SIMPLIFICATION_OPTION_CUBICS_AND_LINES,
                    o.shape ? second_transform : first_transform, tolerance, &o.ID2D1SimplifiedGeometrySink_iface);
    }
    if (SUCCEEDED(hr) && o.failed)
        hr = E_OUTOFMEMORY;
    if (FAILED(hr))
    {
        free(o.lines);
        free(o.corners);
        free(o.curves);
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
        for (i = 0; i < o.corner_count; ++i)
            o.corners[i].x = on_grid(&o, o.corners[i].x), o.corners[i].y = on_grid(&o, o.corners[i].y);
    }

    if (!(levels = find_levels(&o, &level_count)) || !find_borders(&o, mode, levels, level_count, &borders)
            || !give_figures(&o, &borders, sink))
        hr = E_OUTOFMEMORY;

    free(levels);
    free(borders.b);
    free(o.lines);
    free(o.corners);
    free(o.curves);
    return hr;
}
