/*
 * UI Animation Manager, second version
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

/* MyOS (0337): UIAnimationManager2 and UIAnimationTransitionLibrary2.  WinUI 3 moves what it scrolls with them, after a flick with a finger and when a program scrolls "with animation";
 * without them nothing moved, and it asked for the class again with every frame.  Every curve, every message and their order are measured on Windows 11 with
 * build/apptest/apps/uianim2.cpp.
 *
 * A variable has one or more values.  A storyboard has transitions for variables, one after the other or bound to keyframes; it is worked out when it is scheduled (what a transition starts
 * from and how fast comes from what was before it).  The manager's Update() goes through the time that has passed: storyboards begin (and take their variables from others) and end one after
 * the other, then everything that still plays gets its new values. */

#define COBJMACROS

#include <stdarg.h>
#include <math.h>
#include <stdlib.h>

#include "windef.h"
#include "winbase.h"
#include "objbase.h"

#include "uianimation.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(uianimation);

#define PI 3.14159265358979323846
#define ANY_DIMENSION (~0u)

struct variable;
struct storyboard;

struct manager
{
    IUIAnimationManager2 IUIAnimationManager2_iface;
    LONG refcount;              /* of the program */
    LONG users;                 /* variables and storyboards, and one for the program's references together */
    BOOL shut_down, paused, resumed, disabled, busy;
    double now, pause_start, pauses;            /* the time of the program and how much of it does not count */
    IUIAnimationManagerEventHandler2 *handler;
    struct variable **variables;
    size_t variable_size, variable_count;
    struct storyboard **boards; /* scheduled or playing, in the order of their scheduling, with a reference */
    size_t board_size, board_count;
    struct storyboard **all;    /* every storyboard there is */
    size_t all_size, all_count;
};

struct variable
{
    IUIAnimationVariable2 IUIAnimationVariable2_iface;
    LONG refcount;
    struct manager *manager;
    unsigned int dimension;
    double *value, *previous, *next, *lower, *upper;
    double *inside;             /* the value without its bounds: the next transition begins there */
    BOOL changed;
    struct storyboard *board;   /* that moves it */
    struct storyboard *waiting; /* that will take it over */
    IUnknown *tag;
    UINT32 id;
    BOOL tagged;
    UI_ANIMATION_ROUNDING_MODE rounding;
    IUIAnimationVariableChangeHandler2 *handler;
    IUIAnimationVariableIntegerChangeHandler2 *integer_handler;
};

enum curve
{
    CURVE_INSTANT, CURVE_CONSTANT, CURVE_JUMP, CURVE_LINEAR, CURVE_SPEED, CURVE_SINE, CURVE_RANGE, CURVE_TRAPEZE, CURVE_REVERSAL, CURVE_CUBIC, CURVE_STOP, CURVE_PARABOLA, CURVE_BEZIER,
};

struct transition
{
    IUIAnimationTransition2 IUIAnimationTransition2_iface;
    LONG refcount;
    enum curve curve;
    unsigned int dimension;
    double length;              /* what the program said */
    BOOL known;                 /* ... and that is it */
    double p[4];
    double *last, *last_velocity;
    double *first, *velocity;   /* set by the program, may be missing */
    struct storyboard *board;
};

struct keyframe
{
    int base;                   /* another one, or the beginning (-1) */
    const struct transition *after;
    double offset;
};

struct item
{
    struct variable *variable;
    struct transition *transition;
    int from, to;               /* keyframes, NOWHERE: after the one before */
    BOOL ready, resolving;
    double begin, end;          /* seconds after the storyboard's begin */
    double *v0, *u0;            /* value and velocity at the beginning */
    double *lengths;            /* of the parts of a parabola: up to its highest speed, and that speed */
    BOOL arc;                   /* CURVE_STOP: a parabola */
};
#define NOWHERE (-2)

struct storyboard
{
    IUIAnimationStoryboard2 IUIAnimationStoryboard2_iface;
    LONG refcount;
    struct manager *manager;
    UI_ANIMATION_STORYBOARD_STATUS status;
    BOOL sealed;
    struct item *items;
    size_t item_size, item_count;
    struct keyframe *keyframes;
    size_t keyframe_size, keyframe_count;
    double begin, length;       /* in the manager's time without pauses; seconds */
    double from, from_time, rate;               /* Finish(): how far it was then, and how much faster it goes since */
    IUnknown *tag;
    UINT32 id;
    BOOL tagged;
    IUIAnimationStoryboardEventHandler2 *handler;
};

static const IUIAnimationManager2Vtbl manager2_vtbl;
static const IUIAnimationVariable2Vtbl variable2_vtbl;
static const IUIAnimationStoryboard2Vtbl storyboard2_vtbl;
static const IUIAnimationTransition2Vtbl transition2_vtbl;

static struct variable *variable_from_iface(IUIAnimationVariable2 *iface)
{
    return iface && iface->lpVtbl == &variable2_vtbl ? CONTAINING_RECORD(iface, struct variable, IUIAnimationVariable2_iface) : NULL;
}

static struct transition *transition_from_iface(IUIAnimationTransition2 *iface)
{
    return iface && iface->lpVtbl == &transition2_vtbl ? CONTAINING_RECORD(iface, struct transition, IUIAnimationTransition2_iface) : NULL;
}

static struct storyboard *storyboard_from_iface(IUIAnimationStoryboard2 *iface)
{
    return CONTAINING_RECORD(iface, struct storyboard, IUIAnimationStoryboard2_iface);
}

static struct manager *manager_from_iface(IUIAnimationManager2 *iface)
{
    return CONTAINING_RECORD(iface, struct manager, IUIAnimationManager2_iface);
}

static BOOL reserve(void *array, size_t *size, size_t count, size_t element)
{
    size_t n = max(*size * 2, 8);
    void *p;

    if (count <= *size) return TRUE;
    n = max(n, count);
    if (!(p = realloc(*(void **)array, n * element))) return FALSE;
    *(void **)array = p;
    *size = n;
    return TRUE;
}

static void take_out(void *array, size_t *count, const void *what)
{
    void **p = array;
    size_t i;

    for (i = 0; i < *count && p[i] != what; ++i) ;
    if (i == *count) return;
    memmove(&p[i], &p[i + 1], (--*count - i) * sizeof(*p));
}

static double *copy_values(const double *values, unsigned int count)
{
    double *p = malloc(max(count, 1) * sizeof(*p));

    if (p) memcpy(p, values, count * sizeof(*p));
    return p;
}

static void manager_leave(struct manager *manager)
{
    if (InterlockedDecrement(&manager->users)) return;
    free(manager->variables);
    free(manager->boards);
    free(manager->all);
    free(manager);
}

/* ---- curves */

/* CSS' "cubic-bezier": the height of the curve above the place X */
static double bezier_height(const double p[4], double x)
{
    double low = 0.0, high = 1.0, t = x, u, v;
    unsigned int i;

    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    for (i = 0; i < 60; ++i)
    {
        u = 1.0 - t;
        v = 3.0 * u * u * t * p[0] + 3.0 * u * t * t * p[2] + t * t * t;
        if (fabs(v - x) < 1e-12) break;
        if (v < x) low = t; else high = t;
        /* Newton's step where it stays inside */
        v = t - (v - x) / max(3.0 * u * u * p[0] + 6.0 * u * t * (p[2] - p[0]) + 3.0 * t * t * (1.0 - p[2]), 1e-9);
        t = v > low && v < high ? v : (low + high) / 2.0;
    }
    u = 1.0 - t;
    return 3.0 * u * u * t * p[1] + 3.0 * u * t * t * p[3] + t * t * t;
}

static void hermite(double a, double ua, double b, double ub, double length, double x, double *value, double *velocity)
{
    double t = length > 0.0 ? x / length : 1.0, t2 = t * t, t3 = t2 * t;

    *value = (2.0 * t3 - 3.0 * t2 + 1.0) * a + (t3 - 2.0 * t2 + t) * length * ua + (3.0 * t2 - 2.0 * t3) * b + (t3 - t2) * length * ub;
    *velocity = length > 0.0 ? ((6.0 * t2 - 6.0 * t) * (a - b)) / length + (3.0 * t2 - 4.0 * t + 1.0) * ua + (3.0 * t2 - 2.0 * t) * ub : 0.0;
}

/* Value number I of the transition X seconds after its beginning */
static void item_at(const struct item *item, unsigned int i, double x, double *value, double *velocity)
{
    const struct transition *t = item->transition;
    double length = item->end - item->begin, a = item->v0[i], u = item->u0[i], b = t->last ? t->last[i] : a;

    x = min(max(x, 0.0), length);
    *velocity = 0.0;
    switch (t->curve)
    {
        case CURVE_INSTANT:
            *value = b;
            break;

        case CURVE_CONSTANT:
            *value = a;
            break;

        case CURVE_JUMP:
            *value = x < t->p[0] ? a : b;
            break;

        case CURVE_LINEAR:
        case CURVE_SPEED:
            *value = length > 0.0 ? a + (b - a) * x / length : b;
            if (length > 0.0) *velocity = (b - a) / length;
            break;

        case CURVE_SINE:
        {
            double w = 2.0 * PI / t->p[0];

            *value = a + u / w * sin(w * x);
            *velocity = u * cos(w * x);
            break;
        }

        case CURVE_RANGE:
        {
            double w = 2.0 * PI / t->p[2], middle = (t->p[0] + t->p[1]) / 2.0, height = (t->p[1] - t->p[0]) / 2.0, phase;

            phase = height ? asin(min(max((a - middle) / height, -1.0), 1.0)) : 0.0;
            if (t->p[3]) phase = PI - phase;
            *value = middle + height * sin(w * x + phase);
            *velocity = height * w * cos(w * x + phase);
            break;
        }

        case CURVE_TRAPEZE:
        {
            double up = t->p[0] * length, down = t->p[1] * length, rest = length - x, most = length - (up + down) / 2.0;

            if (!(most > 0.0)) { *value = b; break; }
            most = (b - a) / most;
            if (x < up) *value = a + most * x * x / (2.0 * up), *velocity = most * x / up;
            else if (rest >= down) *value = a + most * (x - up / 2.0), *velocity = most;
            else *value = b - most * rest * rest / (2.0 * down), *velocity = most * rest / down;
            break;
        }

        case CURVE_REVERSAL:
            *value = length > 0.0 ? a + u * x * (1.0 - x / length) : a;
            *velocity = length > 0.0 ? u * (1.0 - 2.0 * x / length) : 0.0;
            break;

        case CURVE_CUBIC:
            hermite(a, u, b, t->last_velocity[i], length, x, value, velocity);
            break;

        case CURVE_STOP:
            if (item->arc && x < length)
            {
                *value = a + u * x - u * u * x * x / (4.0 * (b - a));
                *velocity = u - u * u * x / (2.0 * (b - a));
            }
            else hermite(a, u, b, 0.0, length, x, value, velocity);
            break;

        case CURVE_PARABOLA:
        {
            double way = item->lengths[0], most = item->lengths[1], rest = length - x, ub = t->last_velocity[i];

            if (x < way) *value = a + u * x + (most - u) * x * x / (2.0 * way), *velocity = u + (most - u) * x / way;
            else if (rest > 0.0) *value = b - ub * rest - (most - ub) * rest * rest / (2.0 * (length - way)), *velocity = ub + (most - ub) * rest / (length - way);
            else *value = b, *velocity = ub;
            break;
        }

        case CURVE_BEZIER:
        {
            const double h = 1e-4;

            *value = length > 0.0 ? a + (b - a) * bezier_height(t->p, x / length) : b;
            if (length > 0.0) *velocity = (b - a) * (bezier_height(t->p, min(x / length + h, 1.0)) - bezier_height(t->p, max(x / length - h, 0.0))) / (2.0 * h * length);
            break;
        }
    }
}

/* How long a transition takes from here */
static HRESULT item_length(struct item *item, double *length)
{
    const struct transition *t = item->transition;
    unsigned int i, n = item->variable->dimension;
    double way, square = 0.0;

    *length = t->length;
    switch (t->curve)
    {
        case CURVE_INSTANT:
            *length = 0.0;
            break;

        case CURVE_SPEED:
            for (i = 0; i < n; ++i) square += (t->last[i] - item->v0[i]) * (t->last[i] - item->v0[i]);
            *length = square ? sqrt(square) / fabs(t->p[0]) : 0.0;
            break;

        case CURVE_STOP:            /* one parabola when the velocity suits, not longer than allowed */
            way = t->last[0] - item->v0[0];
            item->arc = way * item->u0[0] > 0.0 && 2.0 * way / item->u0[0] <= t->length;
            if (item->arc) *length = 2.0 * way / item->u0[0];
            break;

        case CURVE_PARABOLA:        /* faster with this acceleration, then slower with it, so that place and velocity fit in the end */
        {
            double a = fabs(t->p[0]), u = item->u0[0], ub = t->last_velocity[0], sign, most, up, down;

            way = t->last[0] - item->v0[0];
            for (sign = 1.0; ; sign = -1.0)
            {
                most = (2.0 * a * sign * way + u * u + ub * ub) / 2.0;
                most = most >= 0.0 ? sign * sqrt(most) : 0.0;
                up = (most - u) / (sign * a);
                down = (most - ub) / (sign * a);
                if ((up >= -1e-12 && down >= -1e-12) || sign < 0.0) break;
            }
            if (!(a > 0.0) || !isfinite(up + down) || up < -1e-9 || down < -1e-9) return UI_E_VALUE_NOT_DETERMINED;
            if (!item->lengths && !(item->lengths = malloc(2 * sizeof(double)))) return E_OUTOFMEMORY;
            item->lengths[0] = max(up, 0.0);
            item->lengths[1] = most;
            *length = max(up, 0.0) + max(down, 0.0);
            break;
        }

        default:
            break;
    }
    return *length < 0.0 ? UI_E_INVALID_OUTPUT : S_OK;
}

/* ---- transitions */

static HRESULT WINAPI transition2_QueryInterface(IUIAnimationTransition2 *iface, REFIID iid, void **out)
{
    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(iid), out);

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IUIAnimationTransition2))
    {
        IUIAnimationTransition2_AddRef((*out = iface));
        return S_OK;
    }
    WARN("interface %s not implemented\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI transition2_AddRef(IUIAnimationTransition2 *iface)
{
    return InterlockedIncrement(&transition_from_iface(iface)->refcount);
}

static ULONG WINAPI transition2_Release(IUIAnimationTransition2 *iface)
{
    struct transition *t = transition_from_iface(iface);
    ULONG refcount = InterlockedDecrement(&t->refcount);

    if (!refcount)
    {
        free(t->last);
        free(t->last_velocity);
        free(t->first);
        free(t->velocity);
        free(t);
    }
    return refcount;
}

static HRESULT WINAPI transition2_GetDimension(IUIAnimationTransition2 *iface, UINT *dimension)
{
    if (!dimension) return E_POINTER;
    *dimension = transition_from_iface(iface)->dimension;
    return S_OK;
}

static HRESULT transition_set(struct transition *t, double **where, const double *values, unsigned int count)
{
    double *p;

    if (!values) return E_POINTER;
    if (t->dimension != ANY_DIMENSION && t->dimension != count) return UI_E_INVALID_DIMENSION;
    if (!(p = copy_values(values, count))) return E_OUTOFMEMORY;
    t->dimension = count;
    free(*where);
    *where = p;
    return S_OK;
}

static HRESULT WINAPI transition2_SetInitialValue(IUIAnimationTransition2 *iface, double value)
{
    struct transition *t = transition_from_iface(iface);

    return transition_set(t, &t->first, &value, 1);
}

static HRESULT WINAPI transition2_SetInitialVectorValue(IUIAnimationTransition2 *iface, double *value, UINT count)
{
    struct transition *t = transition_from_iface(iface);

    return transition_set(t, &t->first, value, count);
}

static HRESULT WINAPI transition2_SetInitialVelocity(IUIAnimationTransition2 *iface, double velocity)
{
    struct transition *t = transition_from_iface(iface);

    return transition_set(t, &t->velocity, &velocity, 1);
}

static HRESULT WINAPI transition2_SetInitialVectorVelocity(IUIAnimationTransition2 *iface, double *velocity, UINT count)
{
    struct transition *t = transition_from_iface(iface);

    return transition_set(t, &t->velocity, velocity, count);
}

static BOOL is_active(const struct storyboard *board)
{
    return board && (board->status == UI_ANIMATION_STORYBOARD_SCHEDULED || board->status == UI_ANIMATION_STORYBOARD_PLAYING);
}

static HRESULT WINAPI transition2_IsDurationKnown(IUIAnimationTransition2 *iface)
{
    const struct transition *t = transition_from_iface(iface);

    if (is_active(t->board)) return UI_E_STORYBOARD_ACTIVE;
    if (!t->known) return S_FALSE;
    return t->length < 0.0 ? UI_E_INVALID_OUTPUT : S_OK;
}

static HRESULT WINAPI transition2_GetDuration(IUIAnimationTransition2 *iface, double *duration)
{
    const struct transition *t = transition_from_iface(iface);

    if (!duration) return E_POINTER;
    *duration = 0.0;
    if (is_active(t->board)) return UI_E_STORYBOARD_ACTIVE;
    if (!t->known) return UI_E_VALUE_NOT_DETERMINED;
    *duration = max(t->length, 0.0);
    return S_OK;
}

static const IUIAnimationTransition2Vtbl transition2_vtbl =
{
    transition2_QueryInterface,
    transition2_AddRef,
    transition2_Release,
    transition2_GetDimension,
    transition2_SetInitialValue,
    transition2_SetInitialVectorValue,
    transition2_SetInitialVelocity,
    transition2_SetInitialVectorVelocity,
    transition2_IsDurationKnown,
    transition2_GetDuration,
};

static HRESULT transition2_create(enum curve curve, double length, const double *last, const double *last_velocity, unsigned int dimension, IUIAnimationTransition2 **out)
{
    struct transition *t;

    if (!out) return E_POINTER;
    *out = NULL;
    if (!dimension) return E_INVALIDARG;
    if (!(t = calloc(1, sizeof(*t)))) return E_OUTOFMEMORY;
    t->IUIAnimationTransition2_iface.lpVtbl = &transition2_vtbl;
    t->refcount = 1;
    t->curve = curve;
    t->length = length;
    t->known = TRUE;
    t->dimension = dimension;
    if ((last && !(t->last = copy_values(last, dimension))) || (last_velocity && !(t->last_velocity = copy_values(last_velocity, dimension))))
    {
        IUIAnimationTransition2_Release(&t->IUIAnimationTransition2_iface);
        return E_OUTOFMEMORY;
    }
    *out = &t->IUIAnimationTransition2_iface;
    return S_OK;
}

/* ---- storyboards */

static void item_cleanup(struct item *item)
{
    free(item->v0);
    free(item->u0);
    free(item->lengths);
    item->v0 = item->u0 = item->lengths = NULL;
    item->ready = item->resolving = FALSE;
}

/* What the storyboard makes of number I of a variable X seconds after its begin.  FALSE: nothing (yet). */
static BOOL board_value(const struct storyboard *board, const struct variable *variable, unsigned int i, double x, double *value, double *velocity)
{
    const struct item *best = NULL;
    size_t k;

    for (k = 0; k < board->item_count; ++k)
    {
        const struct item *item = &board->items[k];

        if (item->variable == variable && item->ready && (item->begin <= x || !best)) best = item;
    }
    if (!best) return FALSE;
    if (x < best->begin)
    {
        *value = best->v0[i];
        *velocity = 0.0;
        return TRUE;
    }
    item_at(best, i, x - best->begin, value, velocity);
    if (x > best->end) *velocity = 0.0;
    return TRUE;
}

static double board_elapsed(const struct storyboard *board, double time)
{
    return max(board->from + (time - board->from_time) * board->rate, 0.0);
}

static HRESULT resolve_item(struct storyboard *board, size_t index, double time);

static HRESULT keyframe_time(struct storyboard *board, int keyframe, double time, double *seconds)
{
    const struct keyframe *k;
    HRESULT hr;
    size_t i;

    *seconds = 0.0;
    if (keyframe < 0) return S_OK;
    k = &board->keyframes[keyframe];
    if (!k->after)
    {
        hr = keyframe_time(board, k->base, time, seconds);
        *seconds += k->offset;
        return hr;
    }
    for (i = 0; i < board->item_count && board->items[i].transition != k->after; ++i) ;
    if (i == board->item_count) return UI_E_TRANSITION_NOT_IN_STORYBOARD;
    if (SUCCEEDED(hr = resolve_item(board, i, time))) *seconds = board->items[i].end;
    return hr;
}

/* When a transition begins and ends, and from where it goes.  TIME: when the storyboard begins. */
static HRESULT resolve_item(struct storyboard *board, size_t index, double time)
{
    struct item *item = &board->items[index], *before = NULL;
    struct variable *variable = item->variable;
    const struct transition *t = item->transition;
    double length, end;
    unsigned int i;
    HRESULT hr;
    size_t k;

    if (item->ready) return S_OK;
    if (item->resolving) return UI_E_START_KEYFRAME_AFTER_END;
    item->resolving = TRUE;

    for (k = 0; k < index; ++k)
        if (board->items[k].variable == variable) before = &board->items[k];
    if (before && FAILED(hr = resolve_item(board, before - board->items, time))) return hr;
    if (item->from == NOWHERE) item->begin = before ? before->end : 0.0;
    else if (FAILED(hr = keyframe_time(board, item->from, time, &item->begin))) return hr;

    if (!(item->v0 = calloc(2 * variable->dimension, sizeof(double)))) return E_OUTOFMEMORY;
    if (!(item->u0 = calloc(variable->dimension, sizeof(double)))) return E_OUTOFMEMORY;
    for (i = 0; i < variable->dimension; ++i)
    {
        item->v0[i] = variable->inside[i];
        if (before) item_at(before, i, item->begin - before->begin, &item->v0[i], &item->u0[i]);
        else if (is_active(variable->board) && variable->board != board)
            board_value(variable->board, variable, i, board_elapsed(variable->board, time), &item->v0[i], &item->u0[i]);
        if (t->first) item->v0[i] = t->first[i];
        if (t->velocity) item->u0[i] = t->velocity[i];
    }
    if (FAILED(hr = item_length(item, &length))) return hr;
    item->end = item->begin + length;
    if (item->to != NOWHERE)
    {
        if (FAILED(hr = keyframe_time(board, item->to, time, &end))) return hr;
        if (end < item->begin) return UI_E_START_KEYFRAME_AFTER_END;
        item->end = end;
    }
    item->ready = TRUE;
    return S_OK;
}

static void set_status(struct storyboard *board, UI_ANIMATION_STORYBOARD_STATUS status)
{
    UI_ANIMATION_STORYBOARD_STATUS previous = board->status;

    board->status = status;
    if (board->handler)
        IUIAnimationStoryboardEventHandler2_OnStoryboardStatusChanged(board->handler, &board->IUIAnimationStoryboard2_iface, status, previous);
}

static void manager_tell(struct manager *manager)
{
    BOOL busy = !!manager->board_count;

    if (manager->busy == busy) return;
    manager->busy = busy;
    if (manager->handler)
        IUIAnimationManagerEventHandler2_OnManagerStatusChanged(manager->handler, busy ? UI_ANIMATION_MANAGER_BUSY : UI_ANIMATION_MANAGER_IDLE,
                busy ? UI_ANIMATION_MANAGER_IDLE : UI_ANIMATION_MANAGER_BUSY);
}

/* It does not play any more: its variables are free, and it may be scheduled again. */
static void board_over(struct storyboard *board, UI_ANIMATION_STORYBOARD_STATUS how)
{
    struct manager *manager = board->manager;
    size_t i;

    for (i = 0; i < manager->variable_count; ++i)
    {
        if (manager->variables[i]->board == board) manager->variables[i]->board = NULL;
        if (manager->variables[i]->waiting == board) manager->variables[i]->waiting = NULL;
    }
    take_out(manager->boards, &manager->board_count, board);
    set_status(board, how);
    set_status(board, UI_ANIMATION_STORYBOARD_READY);
    IUIAnimationStoryboard2_Release(&board->IUIAnimationStoryboard2_iface);
}

static HRESULT WINAPI storyboard2_QueryInterface(IUIAnimationStoryboard2 *iface, REFIID iid, void **out)
{
    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(iid), out);

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IUIAnimationStoryboard2))
    {
        IUIAnimationStoryboard2_AddRef((*out = iface));
        return S_OK;
    }
    WARN("interface %s not implemented\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI storyboard2_AddRef(IUIAnimationStoryboard2 *iface)
{
    return InterlockedIncrement(&storyboard_from_iface(iface)->refcount);
}

static ULONG WINAPI storyboard2_Release(IUIAnimationStoryboard2 *iface)
{
    struct storyboard *board = storyboard_from_iface(iface);
    ULONG refcount = InterlockedDecrement(&board->refcount);
    size_t i;

    if (!refcount)
    {
        for (i = 0; i < board->item_count; ++i)
        {
            item_cleanup(&board->items[i]);
            board->items[i].transition->board = NULL;
            IUIAnimationTransition2_Release(&board->items[i].transition->IUIAnimationTransition2_iface);
            IUIAnimationVariable2_Release(&board->items[i].variable->IUIAnimationVariable2_iface);
        }
        free(board->items);
        free(board->keyframes);
        if (board->tag) IUnknown_Release(board->tag);
        if (board->handler) IUIAnimationStoryboardEventHandler2_Release(board->handler);
        take_out(board->manager->all, &board->manager->all_count, board);
        manager_leave(board->manager);
        free(board);
    }
    return refcount;
}

static HRESULT storyboard_add(struct storyboard *board, IUIAnimationVariable2 *variable_iface, IUIAnimationTransition2 *transition_iface, int from, int to)
{
    struct transition *transition = transition_from_iface(transition_iface);
    struct variable *variable = variable_from_iface(variable_iface);
    struct item *item;

    if (!variable_iface || !transition_iface) return E_POINTER;
    if (board->manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (!variable || !transition) return E_INVALIDARG;
    if (variable->manager != board->manager) return UI_E_DIFFERENT_OWNER;
    if (board->sealed) return UI_E_OBJECT_SEALED;
    if (transition->board) return UI_E_TRANSITION_ALREADY_USED;
    if (transition->dimension != ANY_DIMENSION && transition->dimension != variable->dimension) return UI_E_INVALID_DIMENSION;
    if (from != NOWHERE && (from < -1 || from >= (int)board->keyframe_count)) return E_INVALIDARG;
    if (to != NOWHERE && (to < -1 || to >= (int)board->keyframe_count)) return E_INVALIDARG;
    if (!reserve(&board->items, &board->item_size, board->item_count + 1, sizeof(*board->items))) return E_OUTOFMEMORY;

    item = &board->items[board->item_count++];
    memset(item, 0, sizeof(*item));
    item->variable = variable;
    item->transition = transition;
    item->from = from;
    item->to = to;
    transition->board = board;
    IUIAnimationVariable2_AddRef(variable_iface);
    IUIAnimationTransition2_AddRef(transition_iface);
    return S_OK;
}

static HRESULT WINAPI storyboard2_AddTransition(IUIAnimationStoryboard2 *iface, IUIAnimationVariable2 *variable, IUIAnimationTransition2 *transition)
{
    TRACE("(%p, %p, %p)\n", iface, variable, transition);

    return storyboard_add(storyboard_from_iface(iface), variable, transition, NOWHERE, NOWHERE);
}

/* (a keyframe is its number, one more than here; the beginning is -1) */
static int keyframe_in(UI_ANIMATION_KEYFRAME keyframe)
{
    return (INT_PTR)keyframe == -1 ? -1 : (INT_PTR)keyframe - 1;
}

static HRESULT add_keyframe(struct storyboard *board, int base, double offset, const struct transition *after, UI_ANIMATION_KEYFRAME *out)
{
    struct keyframe *k;

    if (!out) return E_POINTER;
    *out = NULL;
    if (board->manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (board->sealed) return UI_E_OBJECT_SEALED;
    if (base < -1 || base >= (int)board->keyframe_count || offset < 0.0) return E_INVALIDARG;
    if (!reserve(&board->keyframes, &board->keyframe_size, board->keyframe_count + 1, sizeof(*board->keyframes))) return E_OUTOFMEMORY;
    k = &board->keyframes[board->keyframe_count++];
    k->base = base;
    k->offset = offset;
    k->after = after;
    *out = (UI_ANIMATION_KEYFRAME)(INT_PTR)board->keyframe_count;
    return S_OK;
}

static HRESULT WINAPI storyboard2_AddKeyframeAtOffset(IUIAnimationStoryboard2 *iface, UI_ANIMATION_KEYFRAME existing, double offset, UI_ANIMATION_KEYFRAME *keyframe)
{
    TRACE("(%p, %p, %f, %p)\n", iface, existing, offset, keyframe);

    return add_keyframe(storyboard_from_iface(iface), keyframe_in(existing), offset, NULL, keyframe);
}

static HRESULT WINAPI storyboard2_AddKeyframeAfterTransition(IUIAnimationStoryboard2 *iface, IUIAnimationTransition2 *transition_iface, UI_ANIMATION_KEYFRAME *keyframe)
{
    struct transition *transition = transition_from_iface(transition_iface);
    struct storyboard *board = storyboard_from_iface(iface);

    TRACE("(%p, %p, %p)\n", iface, transition_iface, keyframe);

    if (!transition_iface) return E_POINTER;
    if (!transition || transition->board != board) return UI_E_TRANSITION_NOT_IN_STORYBOARD;
    return add_keyframe(board, -1, 0.0, transition, keyframe);
}

static HRESULT WINAPI storyboard2_AddTransitionAtKeyframe(IUIAnimationStoryboard2 *iface, IUIAnimationVariable2 *variable, IUIAnimationTransition2 *transition,
        UI_ANIMATION_KEYFRAME start)
{
    TRACE("(%p, %p, %p, %p)\n", iface, variable, transition, start);

    return storyboard_add(storyboard_from_iface(iface), variable, transition, keyframe_in(start), NOWHERE);
}

static HRESULT WINAPI storyboard2_AddTransitionBetweenKeyframes(IUIAnimationStoryboard2 *iface, IUIAnimationVariable2 *variable, IUIAnimationTransition2 *transition,
        UI_ANIMATION_KEYFRAME start, UI_ANIMATION_KEYFRAME end)
{
    TRACE("(%p, %p, %p, %p, %p)\n", iface, variable, transition, start, end);

    return storyboard_add(storyboard_from_iface(iface), variable, transition, keyframe_in(start), keyframe_in(end));
}

static HRESULT WINAPI storyboard2_RepeatBetweenKeyframes(IUIAnimationStoryboard2 *iface, UI_ANIMATION_KEYFRAME start, UI_ANIMATION_KEYFRAME end, double count,
        UI_ANIMATION_REPEAT_MODE mode, IUIAnimationLoopIterationChangeHandler2 *handler, UINT_PTR id, BOOL next)
{
    FIXME("(%p, %p, %p, %f, %u, %p, %#Ix, %d): stub\n", iface, start, end, count, mode, handler, id, next);
    return E_NOTIMPL;
}

static HRESULT WINAPI storyboard2_HoldVariable(IUIAnimationStoryboard2 *iface, IUIAnimationVariable2 *variable)
{
    FIXME("(%p, %p): stub\n", iface, variable);
    return E_NOTIMPL;
}

static HRESULT WINAPI storyboard2_SetLongestAcceptableDelay(IUIAnimationStoryboard2 *iface, double delay)
{
    TRACE("(%p, %f): a storyboard never waits for another one\n", iface, delay);
    return S_OK;
}

static HRESULT WINAPI storyboard2_SetSkipDuration(IUIAnimationStoryboard2 *iface, double duration)
{
    FIXME("(%p, %f): stub\n", iface, duration);
    return E_NOTIMPL;
}

static double manager_time(const struct manager *manager, double now)
{
    return (manager->paused || manager->resumed ? manager->pause_start : now) - manager->pauses;
}

static HRESULT WINAPI storyboard2_Schedule(IUIAnimationStoryboard2 *iface, double now, UI_ANIMATION_SCHEDULING_RESULT *result)
{
    struct storyboard *board = storyboard_from_iface(iface);
    struct manager *manager = board->manager;
    double time = manager_time(manager, now);
    HRESULT hr = S_OK;
    size_t i;

    TRACE("(%p, %f, %p)\n", iface, now, result);

    if (result) *result = UI_ANIMATION_SCHEDULING_UNEXPECTED_FAILURE;
    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (is_active(board))
    {
        if (result) *result = UI_ANIMATION_SCHEDULING_ALREADY_SCHEDULED;
        return S_OK;
    }
    if (!reserve(&manager->boards, &manager->board_size, manager->board_count + 1, sizeof(*manager->boards))) return E_OUTOFMEMORY;

    board->sealed = TRUE;
    board->length = 0.0;
    for (i = 0; i < board->item_count; ++i) item_cleanup(&board->items[i]);
    for (i = 0; i < board->item_count && SUCCEEDED(hr); ++i)
    {
        hr = resolve_item(board, i, time);
        board->length = max(board->length, board->items[i].end);
    }
    if (FAILED(hr))
    {
        board->status = UI_ANIMATION_STORYBOARD_READY;
        return hr;
    }
    if (manager->disabled) board->length = 0.0;
    board->begin = board->from_time = time;
    board->from = 0.0;
    board->rate = 1.0;
    for (i = 0; i < board->item_count; ++i)
    {
        struct variable *variable = board->items[i].variable;

        if (variable->board && variable->board != board) variable->waiting = board;
        else variable->board = board;
    }
    manager->boards[manager->board_count++] = board;
    IUIAnimationStoryboard2_AddRef(iface);
    set_status(board, UI_ANIMATION_STORYBOARD_SCHEDULED);
    manager_tell(manager);
    if (result) *result = UI_ANIMATION_SCHEDULING_SUCCEEDED;
    return S_OK;
}

static HRESULT WINAPI storyboard2_Conclude(IUIAnimationStoryboard2 *iface)
{
    TRACE("(%p): there are no loops it could leave\n", iface);
    return S_OK;
}

static void storyboard_finish(struct storyboard *board, double deadline)
{
    double time = manager_time(board->manager, board->manager->now), elapsed = board_elapsed(board, time), rest = board->length - elapsed;

    if (!is_active(board) || rest <= 0.0) return;
    board->from = elapsed;
    board->from_time = time;
    if (deadline <= 0.0) board->from = board->length;
    else board->rate = max(board->rate, rest / deadline);
}

static HRESULT WINAPI storyboard2_Finish(IUIAnimationStoryboard2 *iface, double deadline)
{
    TRACE("(%p, %f)\n", iface, deadline);

    storyboard_finish(storyboard_from_iface(iface), deadline);
    return S_OK;
}

static HRESULT WINAPI storyboard2_Abandon(IUIAnimationStoryboard2 *iface)
{
    struct storyboard *board = storyboard_from_iface(iface);

    TRACE("(%p)\n", iface);

    if (is_active(board))
        board_over(board, board->status == UI_ANIMATION_STORYBOARD_PLAYING ? UI_ANIMATION_STORYBOARD_TRUNCATED : UI_ANIMATION_STORYBOARD_CANCELLED);
    return S_OK;
}

static void set_tag(IUnknown **tag, UINT32 *id, BOOL *tagged, IUnknown *object, UINT32 number)
{
    if (object) IUnknown_AddRef(object);
    if (*tag) IUnknown_Release(*tag);
    *tag = object;
    *id = number;
    *tagged = TRUE;
}

static HRESULT get_tag(IUnknown *tag, UINT32 id, BOOL tagged, IUnknown **object, UINT32 *number)
{
    if (!object && !number) return E_POINTER;
    if (!tagged) return UI_E_VALUE_NOT_SET;
    if (object && (*object = tag)) IUnknown_AddRef(tag);
    if (number) *number = id;
    return S_OK;
}

static HRESULT WINAPI storyboard2_SetTag(IUIAnimationStoryboard2 *iface, IUnknown *object, UINT32 id)
{
    struct storyboard *board = storyboard_from_iface(iface);

    set_tag(&board->tag, &board->id, &board->tagged, object, id);
    return S_OK;
}

static HRESULT WINAPI storyboard2_GetTag(IUIAnimationStoryboard2 *iface, IUnknown **object, UINT32 *id)
{
    struct storyboard *board = storyboard_from_iface(iface);

    return get_tag(board->tag, board->id, board->tagged, object, id);
}

static HRESULT WINAPI storyboard2_GetStatus(IUIAnimationStoryboard2 *iface, UI_ANIMATION_STORYBOARD_STATUS *status)
{
    if (!status) return E_POINTER;
    *status = storyboard_from_iface(iface)->status;
    return S_OK;
}

static HRESULT WINAPI storyboard2_GetElapsedTime(IUIAnimationStoryboard2 *iface, double *elapsed)
{
    struct storyboard *board = storyboard_from_iface(iface);

    if (!elapsed) return E_POINTER;
    *elapsed = 0.0;
    if (board->status != UI_ANIMATION_STORYBOARD_PLAYING) return UI_E_STORYBOARD_NOT_PLAYING;
    *elapsed = board_elapsed(board, manager_time(board->manager, board->manager->now));
    return S_OK;
}

static HRESULT WINAPI storyboard2_SetStoryboardEventHandler(IUIAnimationStoryboard2 *iface, IUIAnimationStoryboardEventHandler2 *handler, BOOL next_status, BOOL next_update)
{
    struct storyboard *board = storyboard_from_iface(iface);

    TRACE("(%p, %p, %d, %d)\n", iface, handler, next_status, next_update);

    if (handler) IUIAnimationStoryboardEventHandler2_AddRef(handler);
    if (board->handler) IUIAnimationStoryboardEventHandler2_Release(board->handler);
    board->handler = handler;
    return S_OK;
}

static const IUIAnimationStoryboard2Vtbl storyboard2_vtbl =
{
    storyboard2_QueryInterface,
    storyboard2_AddRef,
    storyboard2_Release,
    storyboard2_AddTransition,
    storyboard2_AddKeyframeAtOffset,
    storyboard2_AddKeyframeAfterTransition,
    storyboard2_AddTransitionAtKeyframe,
    storyboard2_AddTransitionBetweenKeyframes,
    storyboard2_RepeatBetweenKeyframes,
    storyboard2_HoldVariable,
    storyboard2_SetLongestAcceptableDelay,
    storyboard2_SetSkipDuration,
    storyboard2_Schedule,
    storyboard2_Conclude,
    storyboard2_Finish,
    storyboard2_Abandon,
    storyboard2_SetTag,
    storyboard2_GetTag,
    storyboard2_GetStatus,
    storyboard2_GetElapsedTime,
    storyboard2_SetStoryboardEventHandler,
};

/* ---- variables */

static HRESULT WINAPI variable2_QueryInterface(IUIAnimationVariable2 *iface, REFIID iid, void **out)
{
    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(iid), out);

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IUIAnimationVariable2))
    {
        IUIAnimationVariable2_AddRef((*out = iface));
        return S_OK;
    }
    WARN("interface %s not implemented\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI variable2_AddRef(IUIAnimationVariable2 *iface)
{
    return InterlockedIncrement(&variable_from_iface(iface)->refcount);
}

static ULONG WINAPI variable2_Release(IUIAnimationVariable2 *iface)
{
    struct variable *variable = variable_from_iface(iface);
    ULONG refcount = InterlockedDecrement(&variable->refcount);

    if (!refcount)
    {
        take_out(variable->manager->variables, &variable->manager->variable_count, variable);
        if (variable->tag) IUnknown_Release(variable->tag);
        if (variable->handler) IUIAnimationVariableChangeHandler2_Release(variable->handler);
        if (variable->integer_handler) IUIAnimationVariableIntegerChangeHandler2_Release(variable->integer_handler);
        manager_leave(variable->manager);
        free(variable->value);
        free(variable->lower);
        free(variable->upper);
        free(variable);
    }
    return refcount;
}

static HRESULT WINAPI variable2_GetDimension(IUIAnimationVariable2 *iface, UINT *dimension)
{
    if (!dimension) return E_POINTER;
    *dimension = variable_from_iface(iface)->dimension;
    return S_OK;
}

static HRESULT give_values(const struct variable *variable, const double *from, double *out, unsigned int count)
{
    if (!out) return E_POINTER;
    if (variable->manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (count != variable->dimension) return UI_E_INVALID_DIMENSION;
    memcpy(out, from, count * sizeof(*out));
    return S_OK;
}

static int whole(const struct variable *variable, double value)
{
    switch (variable->rounding)
    {
        case UI_ANIMATION_ROUNDING_FLOOR: return floor(value);
        case UI_ANIMATION_ROUNDING_CEILING: return ceil(value);
        default: return floor(value + 0.5);
    }
}

static HRESULT give_integers(const struct variable *variable, const double *from, int *out, unsigned int count)
{
    unsigned int i;

    if (!out) return E_POINTER;
    if (variable->manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (count != variable->dimension) return UI_E_INVALID_DIMENSION;
    for (i = 0; i < count; ++i) out[i] = whole(variable, from[i]);
    return S_OK;
}

static void keep_inside(const struct variable *variable, unsigned int i, double *value)
{
    if (variable->lower) *value = max(*value, variable->lower[i]);
    if (variable->upper) *value = min(*value, variable->upper[i]);
}

/* where it will be when everything that is scheduled is over */
static const double *final_values(struct variable *variable, double *room)
{
    const struct storyboard *board = variable->waiting ? variable->waiting : variable->board;
    double velocity;
    unsigned int i;

    for (i = 0; i < variable->dimension; ++i)
    {
        room[i] = variable->value[i];
        if (is_active(board) && board_value(board, variable, i, INFINITY, &room[i], &velocity)) keep_inside(variable, i, &room[i]);
    }
    return room;
}

static HRESULT WINAPI variable2_GetValue(IUIAnimationVariable2 *iface, double *value)
{
    struct variable *variable = variable_from_iface(iface);

    return give_values(variable, variable->value, value, 1);
}

static HRESULT WINAPI variable2_GetVectorValue(IUIAnimationVariable2 *iface, double *value, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return give_values(variable, variable->value, value, count);
}

static HRESULT WINAPI variable2_GetCurve(IUIAnimationVariable2 *iface, IDCompositionAnimation *animation)
{
    FIXME("(%p, %p): stub\n", iface, animation);
    return E_NOTIMPL;
}

static HRESULT WINAPI variable2_GetVectorCurve(IUIAnimationVariable2 *iface, IDCompositionAnimation **animation, UINT count)
{
    FIXME("(%p, %p, %u): stub\n", iface, animation, count);
    return E_NOTIMPL;
}

static HRESULT WINAPI variable2_GetFinalVectorValue(IUIAnimationVariable2 *iface, double *value, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return give_values(variable, final_values(variable, variable->next), value, count);
}

static HRESULT WINAPI variable2_GetFinalValue(IUIAnimationVariable2 *iface, double *value)
{
    return variable2_GetFinalVectorValue(iface, value, 1);
}

static HRESULT WINAPI variable2_GetPreviousValue(IUIAnimationVariable2 *iface, double *value)
{
    struct variable *variable = variable_from_iface(iface);

    return give_values(variable, variable->previous, value, 1);
}

static HRESULT WINAPI variable2_GetPreviousVectorValue(IUIAnimationVariable2 *iface, double *value, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return give_values(variable, variable->previous, value, count);
}

static HRESULT WINAPI variable2_GetIntegerValue(IUIAnimationVariable2 *iface, int *value)
{
    struct variable *variable = variable_from_iface(iface);

    return give_integers(variable, variable->value, value, 1);
}

static HRESULT WINAPI variable2_GetIntegerVectorValue(IUIAnimationVariable2 *iface, int *value, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return give_integers(variable, variable->value, value, count);
}

static HRESULT WINAPI variable2_GetFinalIntegerVectorValue(IUIAnimationVariable2 *iface, int *value, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return give_integers(variable, final_values(variable, variable->next), value, count);
}

static HRESULT WINAPI variable2_GetFinalIntegerValue(IUIAnimationVariable2 *iface, int *value)
{
    return variable2_GetFinalIntegerVectorValue(iface, value, 1);
}

static HRESULT WINAPI variable2_GetPreviousIntegerValue(IUIAnimationVariable2 *iface, int *value)
{
    struct variable *variable = variable_from_iface(iface);

    return give_integers(variable, variable->previous, value, 1);
}

static HRESULT WINAPI variable2_GetPreviousIntegerVectorValue(IUIAnimationVariable2 *iface, int *value, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return give_integers(variable, variable->previous, value, count);
}

static HRESULT WINAPI variable2_GetCurrentStoryboard(IUIAnimationVariable2 *iface, IUIAnimationStoryboard2 **out)
{
    struct variable *variable = variable_from_iface(iface);

    if (!out) return E_POINTER;
    *out = NULL;
    if (variable->manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (variable->board) IUIAnimationStoryboard2_AddRef((*out = &variable->board->IUIAnimationStoryboard2_iface));
    return S_OK;
}

static HRESULT set_bound(struct variable *variable, double **where, const double *bound, unsigned int count)
{
    double *p;

    if (!bound) return E_POINTER;
    if (count != variable->dimension) return UI_E_INVALID_DIMENSION;
    if (!(p = copy_values(bound, count))) return E_OUTOFMEMORY;
    free(*where);
    *where = p;
    return S_OK;
}

static HRESULT WINAPI variable2_SetLowerBound(IUIAnimationVariable2 *iface, double bound)
{
    struct variable *variable = variable_from_iface(iface);

    return set_bound(variable, &variable->lower, &bound, 1);
}

static HRESULT WINAPI variable2_SetLowerBoundVector(IUIAnimationVariable2 *iface, double *bound, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return set_bound(variable, &variable->lower, bound, count);
}

static HRESULT WINAPI variable2_SetUpperBound(IUIAnimationVariable2 *iface, double bound)
{
    struct variable *variable = variable_from_iface(iface);

    return set_bound(variable, &variable->upper, &bound, 1);
}

static HRESULT WINAPI variable2_SetUpperBoundVector(IUIAnimationVariable2 *iface, double *bound, UINT count)
{
    struct variable *variable = variable_from_iface(iface);

    return set_bound(variable, &variable->upper, bound, count);
}

static HRESULT WINAPI variable2_SetRoundingMode(IUIAnimationVariable2 *iface, UI_ANIMATION_ROUNDING_MODE mode)
{
    if (mode > UI_ANIMATION_ROUNDING_CEILING) return E_INVALIDARG;
    variable_from_iface(iface)->rounding = mode;
    return S_OK;
}

static HRESULT WINAPI variable2_SetTag(IUIAnimationVariable2 *iface, IUnknown *object, UINT32 id)
{
    struct variable *variable = variable_from_iface(iface);

    set_tag(&variable->tag, &variable->id, &variable->tagged, object, id);
    return S_OK;
}

static HRESULT WINAPI variable2_GetTag(IUIAnimationVariable2 *iface, IUnknown **object, UINT32 *id)
{
    struct variable *variable = variable_from_iface(iface);

    return get_tag(variable->tag, variable->id, variable->tagged, object, id);
}

static HRESULT WINAPI variable2_SetVariableChangeHandler(IUIAnimationVariable2 *iface, IUIAnimationVariableChangeHandler2 *handler, BOOL next)
{
    struct variable *variable = variable_from_iface(iface);

    TRACE("(%p, %p, %d)\n", iface, handler, next);

    if (handler) IUIAnimationVariableChangeHandler2_AddRef(handler);
    if (variable->handler) IUIAnimationVariableChangeHandler2_Release(variable->handler);
    variable->handler = handler;
    return S_OK;
}

static HRESULT WINAPI variable2_SetVariableIntegerChangeHandler(IUIAnimationVariable2 *iface, IUIAnimationVariableIntegerChangeHandler2 *handler, BOOL next)
{
    struct variable *variable = variable_from_iface(iface);

    TRACE("(%p, %p, %d)\n", iface, handler, next);

    if (handler) IUIAnimationVariableIntegerChangeHandler2_AddRef(handler);
    if (variable->integer_handler) IUIAnimationVariableIntegerChangeHandler2_Release(variable->integer_handler);
    variable->integer_handler = handler;
    return S_OK;
}

static HRESULT WINAPI variable2_SetVariableCurveChangeHandler(IUIAnimationVariable2 *iface, IUIAnimationVariableCurveChangeHandler2 *handler)
{
    FIXME("(%p, %p): stub\n", iface, handler);
    return E_NOTIMPL;
}

static const IUIAnimationVariable2Vtbl variable2_vtbl =
{
    variable2_QueryInterface,
    variable2_AddRef,
    variable2_Release,
    variable2_GetDimension,
    variable2_GetValue,
    variable2_GetVectorValue,
    variable2_GetCurve,
    variable2_GetVectorCurve,
    variable2_GetFinalValue,
    variable2_GetFinalVectorValue,
    variable2_GetPreviousValue,
    variable2_GetPreviousVectorValue,
    variable2_GetIntegerValue,
    variable2_GetIntegerVectorValue,
    variable2_GetFinalIntegerValue,
    variable2_GetFinalIntegerVectorValue,
    variable2_GetPreviousIntegerValue,
    variable2_GetPreviousIntegerVectorValue,
    variable2_GetCurrentStoryboard,
    variable2_SetLowerBound,
    variable2_SetLowerBoundVector,
    variable2_SetUpperBound,
    variable2_SetUpperBoundVector,
    variable2_SetRoundingMode,
    variable2_SetTag,
    variable2_GetTag,
    variable2_SetVariableChangeHandler,
    variable2_SetVariableIntegerChangeHandler,
    variable2_SetVariableCurveChangeHandler,
};

/* ---- the manager */

static HRESULT WINAPI manager2_QueryInterface(IUIAnimationManager2 *iface, REFIID iid, void **out)
{
    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(iid), out);

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IUIAnimationManager2))
    {
        IUIAnimationManager2_AddRef((*out = iface));
        return S_OK;
    }
    WARN("interface %s not implemented\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI manager2_AddRef(IUIAnimationManager2 *iface)
{
    return InterlockedIncrement(&manager_from_iface(iface)->refcount);
}

static HRESULT WINAPI manager2_Shutdown(IUIAnimationManager2 *iface)
{
    struct manager *manager = manager_from_iface(iface);
    size_t i;

    TRACE("(%p)\n", iface);

    if (manager->shut_down) return S_OK;
    manager->shut_down = TRUE;
    if (manager->handler) IUIAnimationManagerEventHandler2_Release(manager->handler);
    manager->handler = NULL;
    for (i = 0; i < manager->variable_count; ++i)
        manager->variables[i]->board = manager->variables[i]->waiting = NULL;
    while (manager->board_count)
    {
        struct storyboard *board = manager->boards[--manager->board_count];

        board->status = UI_ANIMATION_STORYBOARD_READY;
        IUIAnimationStoryboard2_Release(&board->IUIAnimationStoryboard2_iface);
    }
    return S_OK;
}

static ULONG WINAPI manager2_Release(IUIAnimationManager2 *iface)
{
    struct manager *manager = manager_from_iface(iface);
    ULONG refcount = InterlockedDecrement(&manager->refcount);

    if (!refcount)
    {
        manager2_Shutdown(iface);
        manager_leave(manager);
    }
    return refcount;
}

static HRESULT WINAPI manager2_CreateAnimationVectorVariable(IUIAnimationManager2 *iface, double *initial, UINT count, IUIAnimationVariable2 **out)
{
    struct manager *manager = manager_from_iface(iface);
    struct variable *variable;

    TRACE("(%p, %p, %u, %p)\n", iface, initial, count, out);

    if (!out || !initial) return E_POINTER;
    *out = NULL;
    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (!count) return E_INVALIDARG;
    if (!reserve(&manager->variables, &manager->variable_size, manager->variable_count + 1, sizeof(*manager->variables))) return E_OUTOFMEMORY;
    if (!(variable = calloc(1, sizeof(*variable)))) return E_OUTOFMEMORY;
    if (!(variable->value = calloc(4 * (size_t)count, sizeof(double))))
    {
        free(variable);
        return E_OUTOFMEMORY;
    }
    variable->previous = variable->value + count;
    variable->next = variable->previous + count;
    variable->inside = variable->next + count;
    memcpy(variable->inside, initial, count * sizeof(double));
    memcpy(variable->value, initial, count * sizeof(double));
    memcpy(variable->previous, initial, count * sizeof(double));
    variable->IUIAnimationVariable2_iface.lpVtbl = &variable2_vtbl;
    variable->refcount = 1;
    variable->dimension = count;
    variable->manager = manager;
    InterlockedIncrement(&manager->users);
    manager->variables[manager->variable_count++] = variable;
    *out = &variable->IUIAnimationVariable2_iface;
    return S_OK;
}

static HRESULT WINAPI manager2_CreateAnimationVariable(IUIAnimationManager2 *iface, double initial, IUIAnimationVariable2 **out)
{
    return manager2_CreateAnimationVectorVariable(iface, &initial, 1, out);
}

static HRESULT WINAPI manager2_CreateStoryboard(IUIAnimationManager2 *iface, IUIAnimationStoryboard2 **out)
{
    struct manager *manager = manager_from_iface(iface);
    struct storyboard *board;

    TRACE("(%p, %p)\n", iface, out);

    if (!out) return E_POINTER;
    *out = NULL;
    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (!reserve(&manager->all, &manager->all_size, manager->all_count + 1, sizeof(*manager->all))) return E_OUTOFMEMORY;
    if (!(board = calloc(1, sizeof(*board)))) return E_OUTOFMEMORY;
    board->IUIAnimationStoryboard2_iface.lpVtbl = &storyboard2_vtbl;
    board->refcount = 1;
    board->manager = manager;
    board->status = UI_ANIMATION_STORYBOARD_BUILDING;
    InterlockedIncrement(&manager->users);
    manager->all[manager->all_count++] = board;
    *out = &board->IUIAnimationStoryboard2_iface;
    return S_OK;
}

static HRESULT WINAPI manager2_ScheduleTransition(IUIAnimationManager2 *iface, IUIAnimationVariable2 *variable, IUIAnimationTransition2 *transition, double now)
{
    IUIAnimationStoryboard2 *board;
    HRESULT hr;

    TRACE("(%p, %p, %p, %f)\n", iface, variable, transition, now);

    if (FAILED(hr = manager2_CreateStoryboard(iface, &board))) return hr;
    if (SUCCEEDED(hr = IUIAnimationStoryboard2_AddTransition(board, variable, transition)))
        hr = IUIAnimationStoryboard2_Schedule(board, now, NULL);
    IUIAnimationStoryboard2_Release(board);
    return hr;
}

static HRESULT WINAPI manager2_FinishAllStoryboards(IUIAnimationManager2 *iface, double deadline)
{
    struct manager *manager = manager_from_iface(iface);
    size_t i;

    TRACE("(%p, %f)\n", iface, deadline);

    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    for (i = 0; i < manager->board_count; ++i) storyboard_finish(manager->boards[i], deadline);
    return S_OK;
}

static HRESULT WINAPI manager2_AbandonAllStoryboards(IUIAnimationManager2 *iface)
{
    struct manager *manager = manager_from_iface(iface);

    TRACE("(%p)\n", iface);

    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    while (manager->board_count) storyboard2_Abandon(&manager->boards[0]->IUIAnimationStoryboard2_iface);
    return S_OK;
}

/* The variables this storyboard moves (NULL: all that are moved) get the value of this time; TRUE: one has another one than before. */
static BOOL find_values(struct manager *manager, const struct storyboard *only, double time)
{
    BOOL changed = FALSE;
    unsigned int i;
    size_t k;

    for (k = 0; k < manager->variable_count; ++k)
    {
        struct variable *variable = manager->variables[k];
        double velocity;

        if (!variable->board || variable->board->status == UI_ANIMATION_STORYBOARD_READY || (only && variable->board != only)) continue;
        if (!only && variable->board->status != UI_ANIMATION_STORYBOARD_PLAYING) continue;
        variable->changed = FALSE;
        for (i = 0; i < variable->dimension; ++i)
        {
            board_value(variable->board, variable, i, manager->disabled && only ? INFINITY : board_elapsed(variable->board, time), &variable->inside[i], &velocity);
            variable->next[i] = variable->inside[i];
            keep_inside(variable, i, &variable->next[i]);
            if (variable->next[i] != variable->value[i]) variable->changed = TRUE;
        }
        memcpy(variable->previous, variable->value, variable->dimension * sizeof(double));
        memcpy(variable->value, variable->next, variable->dimension * sizeof(double));
        changed |= variable->changed;
    }
    return changed;
}

static void tell_values(struct manager *manager, const struct storyboard *only)
{
    size_t k, i;

    for (k = 0; k < manager->board_count; ++k)
    {
        struct storyboard *board = manager->boards[k];

        if (!board->handler || (only && board != only)) continue;
        for (i = 0; i < manager->variable_count; ++i)
            if (manager->variables[i]->changed && manager->variables[i]->board == board) break;
        if (i < manager->variable_count)
            IUIAnimationStoryboardEventHandler2_OnStoryboardUpdated(board->handler, &board->IUIAnimationStoryboard2_iface);
    }
    for (k = 0; k < manager->variable_count; ++k)
    {
        struct variable *variable = manager->variables[k];
        struct storyboard *board = variable->board;

        if (!variable->changed || !board || (only && board != only)) continue;
        variable->changed = FALSE;
        IUIAnimationVariable2_AddRef(&variable->IUIAnimationVariable2_iface);
        IUIAnimationStoryboard2_AddRef(&board->IUIAnimationStoryboard2_iface);
        if (variable->handler)
            IUIAnimationVariableChangeHandler2_OnValueChanged(variable->handler, &board->IUIAnimationStoryboard2_iface, &variable->IUIAnimationVariable2_iface,
                    variable->value, variable->previous, variable->dimension);
        if (variable->integer_handler)
        {
            int *numbers = malloc(2 * variable->dimension * sizeof(*numbers));
            BOOL other = FALSE;

            for (i = 0; numbers && i < variable->dimension; ++i)
            {
                numbers[i] = whole(variable, variable->value[i]);
                numbers[variable->dimension + i] = whole(variable, variable->previous[i]);
                other |= numbers[i] != numbers[variable->dimension + i];
            }
            if (other)
                IUIAnimationVariableIntegerChangeHandler2_OnIntegerValueChanged(variable->integer_handler, &board->IUIAnimationStoryboard2_iface,
                        &variable->IUIAnimationVariable2_iface, numbers, numbers + variable->dimension, variable->dimension);
            free(numbers);
        }
        IUIAnimationStoryboard2_Release(&board->IUIAnimationStoryboard2_iface);
        IUIAnimationVariable2_Release(&variable->IUIAnimationVariable2_iface);
    }
}

/* Does a storyboard still move anything?  LATER: what others will take over at this time does not count. */
static BOOL has_variables(const struct manager *manager, const struct storyboard *board, BOOL later, double time)
{
    size_t i;

    for (i = 0; i < manager->variable_count; ++i)
    {
        const struct variable *variable = manager->variables[i];

        if (variable->board == board && !(later && variable->waiting && variable->waiting->begin <= time)) return TRUE;
    }
    return FALSE;
}

static HRESULT WINAPI manager2_Update(IUIAnimationManager2 *iface, double now, UI_ANIMATION_UPDATE_RESULT *result)
{
    struct manager *manager = manager_from_iface(iface);
    BOOL changed = FALSE;
    double time;
    size_t i, k;

    TRACE("(%p, %f, %p)\n", iface, now, result);

    if (result) *result = UI_ANIMATION_UPDATE_NO_CHANGE;
    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (now < manager->now) return UI_E_TIME_BEFORE_LAST_UPDATE;
    manager->now = now;
    if (manager->paused) return S_OK;
    if (manager->resumed)       /* the time goes on from here */
    {
        manager->pauses += now - manager->pause_start;
        manager->resumed = FALSE;
    }
    time = now - manager->pauses;

    IUIAnimationManager2_AddRef(iface);
    for (;;)                    /* what began or ended since the last time, in this order */
    {
        struct storyboard *next = NULL;
        double at = time, when;
        BOOL starts = FALSE;

        for (i = 0; i < manager->board_count; ++i)
        {
            struct storyboard *board = manager->boards[i];
            BOOL start = board->status == UI_ANIMATION_STORYBOARD_SCHEDULED;

            if (start) when = board->begin;
            else if (board_elapsed(board, time) < board->length) continue;
            else when = board->from_time + (board->length - board->from) / board->rate;
            if (when > time || (next && (when > at || (when == at && (starts || !start) )))) continue;
            next = board;
            at = when;
            starts = start;
        }
        if (!next) break;
        IUIAnimationStoryboard2_AddRef(&next->IUIAnimationStoryboard2_iface);
        if (starts)
        {
            for (i = 0; i < next->item_count; ++i)
            {
                struct variable *variable = next->items[i].variable;
                struct storyboard *before = variable->board;

                if (variable->waiting != next) continue;
                variable->waiting = NULL;
                variable->board = next;
                if (before && before != next && !has_variables(manager, before, FALSE, 0.0)) board_over(before, UI_ANIMATION_STORYBOARD_TRUNCATED);
            }
            if (next->item_count && !has_variables(manager, next, TRUE, next->begin)) board_over(next, UI_ANIMATION_STORYBOARD_TRUNCATED);
            else if (next->length > 0.0) set_status(next, UI_ANIMATION_STORYBOARD_PLAYING);
        }
        if (is_active(next) && board_elapsed(next, time) >= next->length)
        {
            for (k = 0; k < manager->variable_count; ++k) manager->variables[k]->changed = FALSE;
            if (find_values(manager, next, time))
            {
                changed = TRUE;
                tell_values(manager, next);
            }
            if (is_active(next)) board_over(next, UI_ANIMATION_STORYBOARD_FINISHED);
        }
        IUIAnimationStoryboard2_Release(&next->IUIAnimationStoryboard2_iface);
    }
    for (k = 0; k < manager->variable_count; ++k) manager->variables[k]->changed = FALSE;
    if (find_values(manager, NULL, time))
    {
        changed = TRUE;
        tell_values(manager, NULL);
    }
    manager_tell(manager);
    IUIAnimationManager2_Release(iface);

    if (result && changed) *result = UI_ANIMATION_UPDATE_VARIABLES_CHANGED;
    return S_OK;
}

static HRESULT WINAPI manager2_GetVariableFromTag(IUIAnimationManager2 *iface, IUnknown *object, UINT32 id, IUIAnimationVariable2 **out)
{
    struct manager *manager = manager_from_iface(iface);
    size_t i;

    if (!out) return E_POINTER;
    *out = NULL;
    for (i = 0; i < manager->variable_count; ++i)
    {
        struct variable *variable = manager->variables[i];

        if (!variable->tagged || variable->tag != object || variable->id != id) continue;
        IUIAnimationVariable2_AddRef((*out = &variable->IUIAnimationVariable2_iface));
        break;
    }
    return S_OK;
}

static HRESULT WINAPI manager2_GetStoryboardFromTag(IUIAnimationManager2 *iface, IUnknown *object, UINT32 id, IUIAnimationStoryboard2 **out)
{
    struct manager *manager = manager_from_iface(iface);
    size_t i;

    if (!out) return E_POINTER;
    *out = NULL;
    for (i = 0; i < manager->all_count; ++i)
    {
        struct storyboard *board = manager->all[i];

        if (!board->tagged || board->tag != object || board->id != id) continue;
        IUIAnimationStoryboard2_AddRef((*out = &board->IUIAnimationStoryboard2_iface));
        break;
    }
    return S_OK;
}

static HRESULT WINAPI manager2_EstimateNextEventTime(IUIAnimationManager2 *iface, double *seconds)
{
    if (!seconds) return E_POINTER;
    *seconds = UI_ANIMATION_SECONDS_EVENTUALLY;
    return S_OK;
}

static HRESULT WINAPI manager2_GetStatus(IUIAnimationManager2 *iface, UI_ANIMATION_MANAGER_STATUS *status)
{
    struct manager *manager = manager_from_iface(iface);

    if (!status) return E_POINTER;
    *status = manager->board_count && !manager->paused ? UI_ANIMATION_MANAGER_BUSY : UI_ANIMATION_MANAGER_IDLE;
    return S_OK;
}

static HRESULT WINAPI manager2_SetAnimationMode(IUIAnimationManager2 *iface, UI_ANIMATION_MODE mode)
{
    TRACE("(%p, %u)\n", iface, mode);

    if (mode > UI_ANIMATION_MODE_ENABLED) return E_INVALIDARG;
    manager_from_iface(iface)->disabled = mode == UI_ANIMATION_MODE_DISABLED;
    return S_OK;
}

static HRESULT WINAPI manager2_Pause(IUIAnimationManager2 *iface)
{
    struct manager *manager = manager_from_iface(iface);

    TRACE("(%p)\n", iface);

    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (!manager->paused && !manager->resumed) manager->pause_start = manager->now;
    manager->paused = TRUE;
    manager->resumed = FALSE;
    return S_OK;
}

static HRESULT WINAPI manager2_Resume(IUIAnimationManager2 *iface)
{
    struct manager *manager = manager_from_iface(iface);

    TRACE("(%p)\n", iface);

    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (manager->paused) manager->resumed = TRUE;
    manager->paused = FALSE;
    return S_OK;
}

static HRESULT WINAPI manager2_SetManagerEventHandler(IUIAnimationManager2 *iface, IUIAnimationManagerEventHandler2 *handler, BOOL next)
{
    struct manager *manager = manager_from_iface(iface);

    TRACE("(%p, %p, %d)\n", iface, handler, next);

    if (manager->shut_down) return UI_E_SHUTDOWN_CALLED;
    if (handler) IUIAnimationManagerEventHandler2_AddRef(handler);
    if (manager->handler) IUIAnimationManagerEventHandler2_Release(manager->handler);
    manager->handler = handler;
    return S_OK;
}

/* A new storyboard always takes what it needs, as without such an object on Windows. */
static HRESULT WINAPI manager2_SetCancelPriorityComparison(IUIAnimationManager2 *iface, IUIAnimationPriorityComparison2 *comparison)
{
    FIXME("(%p, %p): stub\n", iface, comparison);
    return S_OK;
}

static HRESULT WINAPI manager2_SetTrimPriorityComparison(IUIAnimationManager2 *iface, IUIAnimationPriorityComparison2 *comparison)
{
    FIXME("(%p, %p): stub\n", iface, comparison);
    return S_OK;
}

static HRESULT WINAPI manager2_SetCompressPriorityComparison(IUIAnimationManager2 *iface, IUIAnimationPriorityComparison2 *comparison)
{
    FIXME("(%p, %p): stub\n", iface, comparison);
    return S_OK;
}

static HRESULT WINAPI manager2_SetConcludePriorityComparison(IUIAnimationManager2 *iface, IUIAnimationPriorityComparison2 *comparison)
{
    FIXME("(%p, %p): stub\n", iface, comparison);
    return S_OK;
}

static HRESULT WINAPI manager2_SetDefaultLongestAcceptableDelay(IUIAnimationManager2 *iface, double delay)
{
    TRACE("(%p, %f): a storyboard never waits for another one\n", iface, delay);
    return S_OK;
}

static const IUIAnimationManager2Vtbl manager2_vtbl =
{
    manager2_QueryInterface,
    manager2_AddRef,
    manager2_Release,
    manager2_CreateAnimationVectorVariable,
    manager2_CreateAnimationVariable,
    manager2_ScheduleTransition,
    manager2_CreateStoryboard,
    manager2_FinishAllStoryboards,
    manager2_AbandonAllStoryboards,
    manager2_Update,
    manager2_GetVariableFromTag,
    manager2_GetStoryboardFromTag,
    manager2_EstimateNextEventTime,
    manager2_GetStatus,
    manager2_SetAnimationMode,
    manager2_Pause,
    manager2_Resume,
    manager2_SetManagerEventHandler,
    manager2_SetCancelPriorityComparison,
    manager2_SetTrimPriorityComparison,
    manager2_SetCompressPriorityComparison,
    manager2_SetConcludePriorityComparison,
    manager2_SetDefaultLongestAcceptableDelay,
    manager2_Shutdown,
};

HRESULT manager2_create(IUnknown *outer, REFIID iid, void **out)
{
    struct manager *manager;
    HRESULT hr;

    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!(manager = calloc(1, sizeof(*manager)))) return E_OUTOFMEMORY;
    manager->IUIAnimationManager2_iface.lpVtbl = &manager2_vtbl;
    manager->refcount = manager->users = 1;
    manager->now = -INFINITY;
    hr = IUIAnimationManager2_QueryInterface(&manager->IUIAnimationManager2_iface, iid, out);
    IUIAnimationManager2_Release(&manager->IUIAnimationManager2_iface);
    return hr;
}

/* ---- the library of transitions; one for all, it knows nothing */

static HRESULT WINAPI library2_QueryInterface(IUIAnimationTransitionLibrary2 *iface, REFIID iid, void **out)
{
    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(iid), out);

    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IUIAnimationTransitionLibrary2))
    {
        *out = iface;
        return S_OK;
    }
    WARN("interface %s not implemented\n", debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI library2_AddRef(IUIAnimationTransitionLibrary2 *iface)
{
    return 2;
}

static ULONG WINAPI library2_Release(IUIAnimationTransitionLibrary2 *iface)
{
    return 1;
}

static HRESULT with_parameters(HRESULT hr, IUIAnimationTransition2 **out, double a, double b, double c, double d)
{
    struct transition *t;

    if (FAILED(hr)) return hr;
    t = transition_from_iface(*out);
    t->p[0] = a;
    t->p[1] = b;
    t->p[2] = c;
    t->p[3] = d;
    return hr;
}

/* the length follows from where it begins */
static HRESULT not_known(HRESULT hr, IUIAnimationTransition2 **out)
{
    if (SUCCEEDED(hr)) transition_from_iface(*out)->known = FALSE;
    return hr;
}

static HRESULT WINAPI library2_CreateInstantaneousVectorTransition(IUIAnimationTransitionLibrary2 *iface, double *last, UINT count, IUIAnimationTransition2 **out)
{
    return last ? transition2_create(CURVE_INSTANT, 0.0, last, NULL, count, out) : E_POINTER;
}

static HRESULT WINAPI library2_CreateInstantaneousTransition(IUIAnimationTransitionLibrary2 *iface, double last, IUIAnimationTransition2 **out)
{
    return transition2_create(CURVE_INSTANT, 0.0, &last, NULL, 1, out);
}

static HRESULT WINAPI library2_CreateConstantTransition(IUIAnimationTransitionLibrary2 *iface, double length, IUIAnimationTransition2 **out)
{
    return transition2_create(CURVE_CONSTANT, length, NULL, NULL, ANY_DIMENSION, out);
}

static HRESULT WINAPI library2_CreateDiscreteVectorTransition(IUIAnimationTransitionLibrary2 *iface, double delay, double *last, UINT count, double hold,
        IUIAnimationTransition2 **out)
{
    if (!last) return E_POINTER;
    return with_parameters(transition2_create(CURVE_JUMP, delay + hold, last, NULL, count, out), out, delay, hold, 0.0, 0.0);
}

static HRESULT WINAPI library2_CreateDiscreteTransition(IUIAnimationTransitionLibrary2 *iface, double delay, double last, double hold, IUIAnimationTransition2 **out)
{
    return library2_CreateDiscreteVectorTransition(iface, delay, &last, 1, hold, out);
}

static HRESULT WINAPI library2_CreateLinearVectorTransition(IUIAnimationTransitionLibrary2 *iface, double length, double *last, UINT count, IUIAnimationTransition2 **out)
{
    return last ? transition2_create(CURVE_LINEAR, length, last, NULL, count, out) : E_POINTER;
}

static HRESULT WINAPI library2_CreateLinearTransition(IUIAnimationTransitionLibrary2 *iface, double length, double last, IUIAnimationTransition2 **out)
{
    return transition2_create(CURVE_LINEAR, length, &last, NULL, 1, out);
}

static HRESULT WINAPI library2_CreateLinearVectorTransitionFromSpeed(IUIAnimationTransitionLibrary2 *iface, double speed, double *last, UINT count,
        IUIAnimationTransition2 **out)
{
    if (!last) return E_POINTER;
    if (!(speed > 0.0)) return E_INVALIDARG;
    return not_known(with_parameters(transition2_create(CURVE_SPEED, 0.0, last, NULL, count, out), out, speed, 0.0, 0.0, 0.0), out);
}

static HRESULT WINAPI library2_CreateLinearTransitionFromSpeed(IUIAnimationTransitionLibrary2 *iface, double speed, double last, IUIAnimationTransition2 **out)
{
    return library2_CreateLinearVectorTransitionFromSpeed(iface, speed, &last, 1, out);
}

static HRESULT WINAPI library2_CreateSinusoidalTransitionFromVelocity(IUIAnimationTransitionLibrary2 *iface, double length, double period, IUIAnimationTransition2 **out)
{
    if (!(period > 0.0)) return E_INVALIDARG;
    return with_parameters(transition2_create(CURVE_SINE, length, NULL, NULL, 1, out), out, period, 0.0, 0.0, 0.0);
}

static HRESULT WINAPI library2_CreateSinusoidalTransitionFromRange(IUIAnimationTransitionLibrary2 *iface, double length, double low, double high, double period,
        UI_ANIMATION_SLOPE slope, IUIAnimationTransition2 **out)
{
    if (!(period > 0.0) || low > high || slope > UI_ANIMATION_SLOPE_DECREASING) return E_INVALIDARG;
    return with_parameters(transition2_create(CURVE_RANGE, length, NULL, NULL, 1, out), out, low, high, period, slope == UI_ANIMATION_SLOPE_DECREASING);
}

static HRESULT WINAPI library2_CreateAccelerateDecelerateTransition(IUIAnimationTransitionLibrary2 *iface, double length, double last, double up, double down,
        IUIAnimationTransition2 **out)
{
    if (!(up >= 0.0) || !(down >= 0.0) || up + down > 1.0) return E_INVALIDARG;
    return not_known(with_parameters(transition2_create(CURVE_TRAPEZE, length, &last, NULL, 1, out), out, up, down, 0.0, 0.0), out);
}

static HRESULT WINAPI library2_CreateReversalTransition(IUIAnimationTransitionLibrary2 *iface, double length, IUIAnimationTransition2 **out)
{
    return transition2_create(CURVE_REVERSAL, length, NULL, NULL, ANY_DIMENSION, out);
}

static HRESULT WINAPI library2_CreateCubicVectorTransition(IUIAnimationTransitionLibrary2 *iface, double length, double *last, double *velocity, UINT count,
        IUIAnimationTransition2 **out)
{
    return last && velocity ? transition2_create(CURVE_CUBIC, length, last, velocity, count, out) : E_POINTER;
}

static HRESULT WINAPI library2_CreateCubicTransition(IUIAnimationTransitionLibrary2 *iface, double length, double last, double velocity, IUIAnimationTransition2 **out)
{
    return transition2_create(CURVE_CUBIC, length, &last, &velocity, 1, out);
}

static HRESULT WINAPI library2_CreateSmoothStopTransition(IUIAnimationTransitionLibrary2 *iface, double most, double last, IUIAnimationTransition2 **out)
{
    return not_known(transition2_create(CURVE_STOP, most, &last, NULL, 1, out), out);
}

static HRESULT WINAPI library2_CreateParabolicTransitionFromAcceleration(IUIAnimationTransitionLibrary2 *iface, double last, double velocity, double acceleration,
        IUIAnimationTransition2 **out)
{
    return not_known(with_parameters(transition2_create(CURVE_PARABOLA, 0.0, &last, &velocity, 1, out), out, acceleration, 0.0, 0.0, 0.0), out);
}

static HRESULT WINAPI library2_CreateCubicBezierLinearVectorTransition(IUIAnimationTransitionLibrary2 *iface, double length, double *last, UINT count,
        double x1, double y1, double x2, double y2, IUIAnimationTransition2 **out)
{
    if (!last) return E_POINTER;
    if (!(length >= 0.0) || !(x1 >= 0.0 && x1 <= 1.0) || !(x2 >= 0.0 && x2 <= 1.0)) return E_INVALIDARG;
    return with_parameters(transition2_create(CURVE_BEZIER, length, last, NULL, count, out), out, x1, y1, x2, y2);
}

static HRESULT WINAPI library2_CreateCubicBezierLinearTransition(IUIAnimationTransitionLibrary2 *iface, double length, double last,
        double x1, double y1, double x2, double y2, IUIAnimationTransition2 **out)
{
    return library2_CreateCubicBezierLinearVectorTransition(iface, length, &last, 1, x1, y1, x2, y2, out);
}

static const IUIAnimationTransitionLibrary2Vtbl library2_vtbl =
{
    library2_QueryInterface,
    library2_AddRef,
    library2_Release,
    library2_CreateInstantaneousTransition,
    library2_CreateInstantaneousVectorTransition,
    library2_CreateConstantTransition,
    library2_CreateDiscreteTransition,
    library2_CreateDiscreteVectorTransition,
    library2_CreateLinearTransition,
    library2_CreateLinearVectorTransition,
    library2_CreateLinearTransitionFromSpeed,
    library2_CreateLinearVectorTransitionFromSpeed,
    library2_CreateSinusoidalTransitionFromVelocity,
    library2_CreateSinusoidalTransitionFromRange,
    library2_CreateAccelerateDecelerateTransition,
    library2_CreateReversalTransition,
    library2_CreateCubicTransition,
    library2_CreateCubicVectorTransition,
    library2_CreateSmoothStopTransition,
    library2_CreateParabolicTransitionFromAcceleration,
    library2_CreateCubicBezierLinearTransition,
    library2_CreateCubicBezierLinearVectorTransition,
};

HRESULT library2_create(IUnknown *outer, REFIID iid, void **out)
{
    static IUIAnimationTransitionLibrary2 library = {&library2_vtbl};

    *out = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    return IUIAnimationTransitionLibrary2_QueryInterface(&library, iid, out);
}
