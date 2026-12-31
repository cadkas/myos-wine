/*
 * What fingers, a pen, the mouse and its wheel mean: taps, holds, pulls, pinches, inertia
 *
 * Copyright 2018 Andrey Gusev
 * Copyright 2026 Christian Kassler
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

/* MyOS (0255).  The rules and numbers were measured on Windows 11 with made-up pointers (MyOS: build/apptest/apps/gestures.c).
 * Everything is counted in himetric units (1/100 mm) and milliseconds; only what goes in and out is in pixels when the
 * program wants it so.  WinUI 3 scrolls its lists with this library (wheel and fingers), rich text fields and
 * Microsoft's gesture recognizer use it, too. */

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "winreg.h"
#include "wine/debug.h"

#include "interactioncontext.h"

WINE_DEFAULT_DEBUG_CHANNEL(ninput);

#ifndef POINTER_MOD_SHIFT
#define POINTER_MOD_SHIFT 0x0004
#define POINTER_MOD_CTRL  0x0008
#endif

#define MAX_CONTACTS 10
#define MAX_SAMPLES 16

#define INPUT_E_REENTRANCY_ ((HRESULT)0x80400001)
#define INPUT_E_HISTORY_ ((HRESULT)0x80400005)
#define INPUT_E_OUT_OF_ORDER_ ((HRESULT)0x80400000)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* how far a contact may move before it is no tap any more */
#define FAR_FINGER 270.0        /* 2.7 mm */
#define FAR_PEN    500.0
#define TWICE_FINGER 460.0      /* the second tap of a double tap, at most this far from the first one */
#define TWICE_TIME 300.0
#define HOLD_FINGER 500.0
#define HOLD_MOUSE 1000.0
#define AHEAD 8.0               /* a single finger is reported where it will be so many ms later (less when its pull began early) */
#define WHEEL_TIME 125.0        /* a turn of the wheel counts as a movement of this length */
#define WHEEL_RUN 250.0         /* with inertia it runs out in this time */
#define BRAKE 0.07              /* inertia: units per ms^2 */
#define BRAKE_TURN 0.000015     /* radians per ms^2 */

struct contact
{
    UINT32 id;
    POINTER_INPUT_TYPE type;
    BOOL second;                /* the right mouse button, the button of a pen */
    BOOL restart;               /* StopInteractionContext(): it begins anew where it is seen next */
    BOOL gone;
    double x, y;
};

/* what the contacts have done together since the first one came: moved, apart, turned */
struct sample
{
    double t, x, y, e, a;
};

struct interaction_context
{
    BOOL filter_pointers;
    BOOL ui_feedback;
    BOOL himetric;
    UINT32 config[INTERACTION_ID_CROSS_SLIDE + 1];
    INTERACTION_CONTEXT_OUTPUT_CALLBACK callback;
    void *callback_data;
    BOOL busy, dead;                    /* the callback is being called; it has destroyed the context */

    double wheel[MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_Y + 1];
    double inertia[INERTIA_PARAMETER_EXPANSION_EXPANSION + 1];
    double slide[CROSS_SLIDE_THRESHOLD_COUNT];
    BOOL pivot;
    double pivot_x, pivot_y, pivot_radius;

    UINT32 *wanted, wanted_count;       /* AddPointerInteractionContext() */
    POINTER_INFO *packets;
    UINT32 packet_count;

    struct contact contacts[MAX_CONTACTS];
    UINT32 ignored[MAX_CONTACTS];           /* pointers that were down at a reset: until they are lifted */
    unsigned int ignored_count;
    unsigned int count;
    POINTER_INPUT_TYPE type;
    double now;

    /* the first contact */
    double x0, y0, t0;
    BOOL alone, still, held, tap_done;
    unsigned int moves;                 /* so often has it moved */
    double ahead;
    BOOL holding, dragging, sliding;
    /* the last tap */
    BOOL tapped;
    double tap_x, tap_y, tap_t;
    POINTER_INPUT_TYPE tap_type;

    /* the manipulation */
    BOOL moving, coasting;
    MANIPULATION_RAILS_STATE rails;
    BOOL rail_x, rail_y;
    double cx, cy, radius;              /* the contacts' centre and their distance from it, seen last */
    double angles[MAX_CONTACTS];
    struct sample raw, out, sum;        /* raw: as the contacts say; out: what was reported last; sum: what the program has got */
    double scale, out_x, out_y;         /* out_x, out_y: where it was reported last */
    struct sample samples[MAX_SAMPLES];
    unsigned int sample_count;
    BOOL wheeling, begin_again;         /* it goes on: after a turn of the wheel; the next step says when it begins */
    double coast_t, coast_done;         /* the beginning; how long it has been going when it was reported last */
    double end_way, end_turn, end_spread;       /* a throw: when every part rests */
    struct sample coast_v, coast, speed;        /* the speed at the beginning; reported since; the speed reported last */
    struct sample goal;                 /* the wheel: the whole way */
    double notches;                     /* the wheel, scaling */
    UINT64 last_time;                   /* ProcessInertiaWithTimeInteractionContext() */
};

static struct interaction_context *context_from_handle(HINTERACTIONCONTEXT handle)
{
    return (struct interaction_context *)handle;
}

static double counter_ms(UINT64 counter)
{
    static double per_ms;
    if (!per_ms)
    {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        per_ms = f.QuadPart / 1000.0;
    }
    return counter / per_ms;
}

static double now_ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return counter_ms(t.QuadPart);
}

/* MyOS (0366): in pixels of the system's dpi as the calling thread sees them; it was 96 always, and on a screen at 150 % the menu of a right click opened at two thirds
 * of its place.  Measured on Windows 11 (build/apptest/apps/gestunit.c). */
static double unit(const struct interaction_context *context)
{
    return context->himetric ? 1.0 : GetDpiForSystem() / 2540.0;
}

/* pixels of the system's settings (drag, double click) */
static double pixels(int count)
{
    return count * 2540.0 / GetDpiForSystem();
}

static double far_away(POINTER_INPUT_TYPE type)
{
    if (type == PT_MOUSE || type == PT_TOUCHPAD)
        return floor(pixels(GetSystemMetrics(SM_CXDRAG)));
    return type == PT_PEN ? FAR_PEN : FAR_FINGER;
}

static void send_output(struct interaction_context *context, INTERACTION_CONTEXT_OUTPUT *output, INTERACTION_ID id, UINT32 flags,
        double x, double y)
{
    output->interactionId = id;
    output->interactionFlags = flags;
    output->inputType = context->type;
    output->x = x * unit(context);
    output->y = y * unit(context);
    TRACE("%u, flags %#x at %.1f,%.1f.\n", id, flags, output->x, output->y);
    if (context->callback)
        context->callback(context->callback_data, output);
}

static void send_simple(struct interaction_context *context, INTERACTION_ID id, UINT32 flags, UINT32 value, double x, double y)
{
    INTERACTION_CONTEXT_OUTPUT output;

    memset(&output, 0, sizeof(output));
    if (id == INTERACTION_ID_TAP)
        output.arguments.tap.count = value;
    else if (id == INTERACTION_ID_CROSS_SLIDE)
        output.arguments.crossSlide.flags = value;
    send_output(context, &output, id, flags, x, y);
}

static BOOL wants(const struct interaction_context *context, INTERACTION_ID id, UINT32 flags)
{
    return (context->config[id] & flags) == flags;
}

static BOOL wants_manipulation(const struct interaction_context *context)
{
    return (context->config[INTERACTION_ID_MANIPULATION] & INTERACTION_CONFIGURATION_FLAG_MANIPULATION) != 0;
}

/* -------------------------------------------------------------------------------------------------------------------------
 * manipulation */

/* the straight line through the last samples; the last one counts as reported, not as measured */
static void speeds(const struct interaction_context *context, struct sample *speed, const struct sample *last)
{
    unsigned int n = context->sample_count, i;
    double mean = 0.0, all = 0.0;

    memset(speed, 0, sizeof(*speed));
    if (n == 1 && context->samples[0].t > context->t0)
    {
        const struct sample *s = last ? last : &context->samples[0];
        double t = context->samples[0].t - context->t0;

        speed->x = s->x / t;
        speed->y = s->y / t;
        speed->e = s->e / t;
        speed->a = s->a / t;
    }
    if (n < 2)
        return;
    for (i = 0; i < n; ++i)
        mean += context->samples[i].t;
    mean /= n;
    for (i = 0; i < n; ++i)
    {
        const struct sample *s = i == n - 1 && last ? last : &context->samples[i];
        double d = context->samples[i].t - mean;

        all += d * d;
        speed->x += d * s->x;
        speed->y += d * s->y;
        speed->e += d * s->e;
        speed->a += d * s->a;
    }
    if (all <= 0.0)
    {
        memset(speed, 0, sizeof(*speed));
        return;
    }
    speed->x /= all;
    speed->y /= all;
    speed->e /= all;
    speed->a /= all;
}

static void add_sample(struct interaction_context *context)
{
    if (context->sample_count == MAX_SAMPLES)
        memmove(context->samples, context->samples + 1, --context->sample_count * sizeof(*context->samples));
    context->samples[context->sample_count] = context->raw;
    context->samples[context->sample_count++].t = context->now;
}

/* only what the program has asked for */
static void mask(const struct interaction_context *context, struct sample *s)
{
    if (!wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_X) || context->rail_y)
        s->x = 0.0;
    if (!wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_Y) || context->rail_x)
        s->y = 0.0;
    if (!wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_SCALING))
        s->e = 0.0;
    if (!wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_ROTATION))
        s->a = 0.0;
}

static void send_manipulation(struct interaction_context *context, UINT32 flags, const struct sample *delta, double scale,
        const struct sample *speed, double x, double y)
{
    INTERACTION_CONTEXT_OUTPUT output;
    INTERACTION_ARGUMENTS_MANIPULATION *m = &output.arguments.manipulation;
    double u = unit(context);

    memset(&output, 0, sizeof(output));
    context->sum.x += delta->x;
    context->sum.y += delta->y;
    context->sum.e += delta->e;
    context->sum.a += delta->a;
    context->scale *= scale;
    m->delta.translationX = delta->x * u;
    m->delta.translationY = delta->y * u;
    m->delta.scale = scale;
    m->delta.expansion = delta->e * u;
    m->delta.rotation = delta->a;
    m->cumulative.translationX = context->sum.x * u;
    m->cumulative.translationY = context->sum.y * u;
    m->cumulative.scale = context->scale;
    m->cumulative.expansion = context->sum.e * u;
    m->cumulative.rotation = context->sum.a;
    m->veolcity.velocityX = speed->x * u;
    m->veolcity.velocityY = speed->y * u;
    m->veolcity.velocityExpansion = speed->e * u;
    m->veolcity.velocityAngular = speed->a;
    m->railsState = context->rails;
    send_output(context, &output, INTERACTION_ID_MANIPULATION, flags, x, y);
}

static void begin_sum(struct interaction_context *context)
{
    memset(&context->sum, 0, sizeof(context->sum));
    context->scale = 1.0;
}

/* centre, distance and directions of the contacts that are down */
static void measure(struct interaction_context *context, double *cx, double *cy, double *radius, double *angles)
{
    unsigned int i;

    *cx = *cy = *radius = 0.0;
    for (i = 0; i < context->count; ++i)
    {
        *cx += context->contacts[i].x / context->count;
        *cy += context->contacts[i].y / context->count;
    }
    if (context->count == 1)
    {
        if (context->pivot)
            angles[0] = atan2(*cy - context->pivot_y, *cx - context->pivot_x);
        return;
    }
    for (i = 0; i < context->count; ++i)
    {
        double dx = context->contacts[i].x - *cx, dy = context->contacts[i].y - *cy;

        *radius += sqrt(dx * dx + dy * dy) / context->count;
        angles[i] = atan2(dy, dx);
    }
}

/* the contacts are others now: from here on their movement counts, the change itself does not */
static void settle(struct interaction_context *context)
{
    if (context->count)
        measure(context, &context->cx, &context->cy, &context->radius, context->angles);
    context->out = context->raw;
    context->out_x = context->cx;
    context->out_y = context->cy;
}

static void begin_manipulation(struct interaction_context *context, double dx, double dy)
{
    struct sample delta = {0}, speed;
    double d, limit = context->type == PT_PEN ? 100.0 : far_away(context->type);        /* MyOS (0366): a pen may move 5 mm, but only one is lost */

    context->moving = TRUE;
    context->ahead = context->moves > 1 ? AHEAD * (1.0 - 1.0 / context->moves) : 0.0;
    begin_sum(context);
    context->rails = MANIPULATION_RAILS_STATE_FREE;
    context->rail_x = context->rail_y = FALSE;
    if (context->count == 1)
    {
        /* up to 22.5 degrees off an axis the movement stays on it */
        if (wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_RAILS_X)
                && fabs(dy) <= fabs(dx) * 0.41421356)
            context->rail_x = TRUE;
        else if (wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_RAILS_Y)
                && fabs(dx) <= fabs(dy) * 0.41421356)
            context->rail_y = TRUE;
        if (context->rail_x || context->rail_y)
            context->rails = MANIPULATION_RAILS_STATE_RAILED;
        if (context->rail_y || !wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_X))
            dx = 0.0;
        if (context->rail_x || !wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_Y))
            dy = 0.0;
        d = sqrt(dx * dx + dy * dy);
        if (d > limit)
        {
            delta.x = dx * (1.0 - limit / d);
            delta.y = dy * (1.0 - limit / d);
        }
        delta.a = context->raw.a;
    }
    mask(context, &delta);
    speeds(context, &speed, NULL);
    mask(context, &speed);
    context->out = context->raw;
    context->out_x = context->rail_y ? context->x0 : context->cx;
    context->out_y = context->rail_x ? context->y0 : context->cy;
    send_manipulation(context, INTERACTION_FLAG_BEGIN, &delta, 1.0, &speed, context->count == 1 ? context->x0 : context->cx,
            context->count == 1 ? context->y0 : context->cy);
}

static void go_on(struct interaction_context *context, double scale)
{
    struct sample delta, speed, here = context->raw;
    double x = context->out_x, y = context->out_y;

    if (context->alone && context->type == PT_TOUCH && context->ahead)
    {
        speeds(context, &speed, NULL);
        here.x = rint(here.x + speed.x * context->ahead + (speed.x > 0.0 ? 1.0 : speed.x < 0.0 ? -1.0 : 0.0));
        here.y = rint(here.y + speed.y * context->ahead + (speed.y > 0.0 ? 1.0 : speed.y < 0.0 ? -1.0 : 0.0));
        if (context->pivot)
        {
            here.a = atan2(context->y0 + here.y - context->pivot_y, context->x0 + here.x - context->pivot_x)
                    - atan2(context->y0 - context->pivot_y, context->x0 - context->pivot_x);
            while (here.a - context->out.a > M_PI) here.a -= 2.0 * M_PI;
            while (here.a - context->out.a < -M_PI) here.a += 2.0 * M_PI;
        }
    }
    delta.t = 0.0;
    delta.x = here.x - context->out.x;
    delta.y = here.y - context->out.y;
    delta.e = here.e - context->out.e;
    delta.a = here.a - context->out.a;
    mask(context, &delta);
    if (!wants(context, INTERACTION_ID_MANIPULATION, INTERACTION_CONFIGURATION_FLAG_MANIPULATION_SCALING))
        scale = 1.0;
    if (!context->rail_y)
        context->out_x += here.x - context->out.x;
    if (!context->rail_x)
        context->out_y += here.y - context->out.y;
    context->out = here;
    if (!delta.x && !delta.y && !delta.e && !delta.a && scale == 1.0)
        return;
    speeds(context, &speed, &here);
    mask(context, &speed);
    send_manipulation(context, 0, &delta, scale, &speed, x, y);
}

static void end_manipulation(struct interaction_context *context, UINT32 flags)
{
    static const struct sample nothing;
    struct sample speed;

    if (context->coasting)
    {
        speed = context->speed;
        context->coasting = context->moving = FALSE;
        if (context->wheeling)
        {
            send_manipulation(context, INTERACTION_FLAG_INERTIA | flags, &nothing, 1.0, &speed, context->out_x, context->out_y);
            speed = nothing;
        }
        send_manipulation(context, INTERACTION_FLAG_END | INTERACTION_FLAG_INERTIA | flags, &nothing, 1.0, &speed,
                context->out_x, context->out_y);
        return;
    }
    if (!context->moving)
        return;
    context->moving = FALSE;
    speeds(context, &speed, NULL);
    mask(context, &speed);
    send_manipulation(context, INTERACTION_FLAG_END | flags, &nothing, 1.0, &speed, context->out_x, context->out_y);
}

/* MyOS (0337): what goes on by itself, measured on Windows 11 (build/apptest/apps/gestend.c).  After a throw the way, the turn and the spreading
 * lose their speed evenly, each with its own brake.  A turn of the wheel runs along a Bezier curve over 250 ms: its points lie at a
 * quarter of the time (with the speed at the beginning) and at the half (at the goal already); one more turn on the way
 * adds to what is left and begins with the speed there is.  DirectManipulation asks GetInertiaEndInteractionContext() where it will rest
 * and moves the content of WinUI's scroll viewers itself. */

/* DirectManipulation animates with the second version of the animation manager as soon as it knows where a movement will rest.  An
 * installation that does not have this class in its registry yet would stand still: there the wheel moves everything at once. */
static BOOL animations_known(void)
{
    static int known;
    HKEY key;

    if (!known)
    {
        known = -1;
        if (!RegOpenKeyExW(HKEY_CLASSES_ROOT, L"CLSID\\{D25D8842-8884-4A4A-B321-091314379BDD}\\InprocServer32", 0, KEY_READ, &key))
        {
            RegCloseKey(key);
            known = 1;
        }
    }
    return known > 0;
}

static double coasting_time(const struct interaction_context *context)
{
    return context->wheeling ? WHEEL_RUN : max(max(context->end_way, context->end_turn), context->end_spread);
}

static double on_the_brake(double t, double speed, double end, double *now)
{
    if (t >= end)
    {
        *now = 0.0;
        return speed * end / 2.0;
    }
    *now = speed * (1.0 - t / end);
    return speed * (t - t * t / (2.0 * end));
}

static double on_the_curve(double t, double speed, double goal, double *now)
{
    double s, r, first;

    if (t >= WHEEL_RUN)
    {
        *now = 0.0;
        return goal;
    }
    /* the time of a point is (3 s + s^3) / 4 */
    s = 2.0 * sinh(asinh(2.0 * t / WHEEL_RUN) / 3.0);
    r = 1.0 - s;
    first = speed * WHEEL_RUN / 4.0;
    *now = 4.0 * (r * r * first + 2.0 * s * r * (goal - first)) / (WHEEL_RUN * (1.0 + s * s));
    return 3.0 * s * r * r * first + (3.0 * s * s * r + s * s * s) * goal;
}

/* the way after this time; way->t: the part of the wheel's scaling that is done */
static void coasted(const struct interaction_context *context, double t, struct sample *way, struct sample *speed)
{
    double dummy;

    speed->t = way->t = 0.0;
    if (context->wheeling)
    {
        way->x = on_the_curve(t, context->coast_v.x, context->goal.x, &speed->x);
        way->y = on_the_curve(t, context->coast_v.y, context->goal.y, &speed->y);
        way->e = on_the_curve(t, context->coast_v.e, context->goal.e, &speed->e);
        way->a = on_the_curve(t, context->coast_v.a, context->goal.a, &speed->a);
        way->t = context->goal.e ? way->e / context->goal.e : on_the_curve(t, 2.0 / WHEEL_RUN, 1.0, &dummy);
        return;
    }
    way->x = on_the_brake(t, context->coast_v.x, context->end_way, &speed->x);
    way->y = on_the_brake(t, context->coast_v.y, context->end_way, &speed->y);
    way->e = on_the_brake(t, context->coast_v.e, context->end_spread, &speed->e);
    way->a = on_the_brake(t, context->coast_v.a, context->end_turn, &speed->a);
}

static double coasted_scale(const struct interaction_context *context, const struct sample *way)
{
    double radius = max(context->radius, 1.0);

    if (context->wheeling)
        return context->notches ? 1.0 + (pow(context->wheel[MOUSE_WHEEL_PARAMETER_DELTA_SCALE], context->notches) - 1.0) * way->t : 1.0;
    return way->e ? max((radius + way->e) / radius, 0.01) : 1.0;
}

static void set_brakes(struct interaction_context *context)
{
    const double *p = context->inertia;
    double way = sqrt(context->coast_v.x * context->coast_v.x + context->coast_v.y * context->coast_v.y);
    double turn = fabs(context->coast_v.a), spread = fabs(context->coast_v.e);

#define TIME(v, brake, distance, usual) (!(v) ? 0.0 : p[distance] ? 2.0 * p[distance] / (v) : (v) / (p[brake] ? p[brake] : (usual)))
    context->end_way = TIME(way, INERTIA_PARAMETER_TRANSLATION_DECELERATION, INERTIA_PARAMETER_TRANSLATION_DISPLACEMENT, BRAKE);
    context->end_turn = TIME(turn, INERTIA_PARAMETER_ROTATION_DECELERATION, INERTIA_PARAMETER_ROTATION_ANGLE, BRAKE_TURN);
    context->end_spread = TIME(spread, INERTIA_PARAMETER_EXPANSION_DECELERATION, INERTIA_PARAMETER_EXPANSION_EXPANSION, BRAKE);
#undef TIME
}

/* the last contact has left: does it go on by itself? */
static BOOL begin_coasting(struct interaction_context *context)
{
    static const struct sample nothing;
    UINT32 config = context->config[INTERACTION_ID_MANIPULATION];
    struct sample speed;

    speeds(context, &speed, NULL);
    mask(context, &speed);
    if (!(config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_INERTIA))
        speed.x = speed.y = 0.0;
    if (!(config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_SCALING_INERTIA))
        speed.e = 0.0;
    if (!(config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_ROTATION_INERTIA))
        speed.a = 0.0;
    /* a contact that stood still before it left leaves nothing behind */
    if (!context->sample_count || context->now - context->samples[context->sample_count - 1].t > 100.0)
        return FALSE;
    context->wheeling = context->begin_again = FALSE;
    context->coast_v = context->speed = speed;
    set_brakes(context);
    if (coasting_time(context) < 1.0)
        return FALSE;
    context->coasting = TRUE;
    context->coast_t = now_ms();
    context->coast_done = 0.0;
    memset(&context->coast, 0, sizeof(context->coast));
    send_manipulation(context, INTERACTION_FLAG_INERTIA, &nothing, 1.0, &speed, context->out_x, context->out_y);
    return TRUE;
}

/* another brake on the way: from here on it counts, and the time of the next step is the beginning */
static void brake_again(struct interaction_context *context)
{
    context->radius += context->coast.e;
    context->coast_v = context->speed;
    context->coast_done = 0.0;
    memset(&context->coast, 0, sizeof(context->coast));
    set_brakes(context);
    context->begin_again = TRUE;
}

/* the step up to this time */
static void coast_to(struct interaction_context *context, double t, struct sample *delta, double *scale)
{
    struct sample way;

    coasted(context, t, &way, &context->speed);
    *scale = coasted_scale(context, &way) / coasted_scale(context, &context->coast);
    delta->t = 0.0;
    delta->x = way.x - context->coast.x;
    delta->y = way.y - context->coast.y;
    delta->e = way.e - context->coast.e;
    delta->a = way.a - context->coast.a;
    context->coast = way;
    context->coast_done = t;
    context->out_x += delta->x;
    context->out_y += delta->y;
}

static void coast(struct interaction_context *context, double now)
{
    static const struct sample nothing;
    struct sample delta;
    double t, scale;

    if (!context->coasting)
        return;
    if (context->begin_again)
    {
        context->coast_t = now;
        context->begin_again = FALSE;
    }
    t = now - context->coast_t;
    if (t < 0.0)            /* a time before the beginning is far away in Windows' numbers */
        t = t > -1.0 ? 0.0 : coasting_time(context);
    coast_to(context, t, &delta, &scale);
    if (t < coasting_time(context))
    {
        send_manipulation(context, INTERACTION_FLAG_INERTIA, &delta, scale, &context->speed, context->out_x, context->out_y);
        return;
    }
    context->coasting = context->moving = FALSE;
    if (context->wheeling)
    {
        send_manipulation(context, INTERACTION_FLAG_INERTIA, &delta, scale, &nothing, context->out_x, context->out_y);
    }
    else
    {
        /* the last step of a throw stands in the sums only */
        context->sum.x += delta.x;
        context->sum.y += delta.y;
        context->sum.e += delta.e;
        context->sum.a += delta.a;
        context->scale *= scale;
    }
    send_manipulation(context, INTERACTION_FLAG_END | INTERACTION_FLAG_INERTIA, &nothing, 1.0, &nothing, context->out_x, context->out_y);
}

/* a turn of the wheel that runs out by itself */
static void begin_wheeling(struct interaction_context *context, const struct sample *more, double notches, double x, double y)
{
    static const struct sample nothing;
    struct sample goal = *more, speed = {0}, delta, old_speed;
    double t, scale;
    BOOL running;

    if (context->coasting && !context->wheeling)
        end_manipulation(context, 0);
    if (context->dead)
        return;
    if ((running = context->coasting))
    {
        t = max(context->now - context->coast_t, context->coast_done);
        coast_to(context, t, &delta, &scale);
        old_speed = context->speed;
#define GO_ON(c) if (goal.c && context->goal.c) { goal.c += context->goal.c - context->coast.c; if (goal.c * old_speed.c > 0.0) speed.c = old_speed.c; }
        GO_ON(x) GO_ON(y) GO_ON(e) GO_ON(a)
#undef GO_ON
        if (notches && context->notches)
            notches += context->notches * (1.0 - context->coast.t);
    }
#define BEGIN(c) if (!speed.c) speed.c = 2.0 * goal.c / WHEEL_RUN;
    BEGIN(x) BEGIN(y) BEGIN(e) BEGIN(a)
#undef BEGIN
    /* whoever is told about the end of the old movement and asks sees the new one */
    context->coasting = context->wheeling = TRUE;
    context->begin_again = FALSE;
    context->goal = goal;
    context->notches = notches;
    context->coast_v = context->speed = speed;
    context->coast_t = context->now;
    context->coast_done = 0.0;
    memset(&context->coast, 0, sizeof(context->coast));
    if (running)
    {
        send_manipulation(context, INTERACTION_FLAG_INERTIA, &delta, scale, &old_speed, context->out_x, context->out_y);
        if (!context->dead && context->coasting)
            send_manipulation(context, INTERACTION_FLAG_END | INTERACTION_FLAG_INERTIA, &nothing, 1.0, &nothing, context->out_x, context->out_y);
        if (context->dead || !context->coasting)
            return;
    }
    begin_sum(context);
    context->rails = MANIPULATION_RAILS_STATE_FREE;
    context->out_x = x;
    context->out_y = y;
    send_manipulation(context, INTERACTION_FLAG_BEGIN | INTERACTION_FLAG_INERTIA, &nothing, 1.0, &speed, x, y);
}

static void turn_wheel(struct interaction_context *context, const POINTER_INFO *info)
{
    static const struct sample nothing;
    double notches = (INT32)info->InputData / (double)WHEEL_DELTA, x = info->ptHimetricLocation.x, y = info->ptHimetricLocation.y, scale = 1.0;
    BOOL side = (info->pointerFlags & POINTER_FLAG_HWHEEL) != 0;
    UINT32 config = context->config[INTERACTION_ID_MANIPULATION], flags = 0;
    struct sample delta = {0}, speed = {0}, sum = context->sum;
    MANIPULATION_RAILS_STATE rails = context->rails;
    double before = context->scale;
    UINT lines = 3;

    if (!(config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION) || !notches)
        return;
    context->type = info->pointerType;
    if (!side && (info->dwKeyStates & POINTER_MOD_CTRL) && (info->dwKeyStates & POINTER_MOD_SHIFT))
    {
        if (!(config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_ROTATION))
            return;
        delta.a = notches * context->wheel[MOUSE_WHEEL_PARAMETER_DELTA_ROTATION];
        if (config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_ROTATION_INERTIA)
            flags = INTERACTION_FLAG_INERTIA;
    }
    else if (!side && (info->dwKeyStates & POINTER_MOD_CTRL))
    {
        if (!(config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_SCALING))
            return;
        scale = pow(context->wheel[MOUSE_WHEEL_PARAMETER_DELTA_SCALE], notches);
        delta.e = notches * context->wheel[MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_Y];
        if (config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_SCALING_INERTIA)
            flags = INTERACTION_FLAG_INERTIA;
    }
    else
    {
        SystemParametersInfoW(side ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        if (side)
            delta.x = -notches * (lines == WHEEL_PAGESCROLL ? context->wheel[MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_X]
                    : lines * context->wheel[MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_X]);
        else
            delta.y = notches * (lines == WHEEL_PAGESCROLL ? context->wheel[MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_Y]
                    : lines * context->wheel[MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_Y]);
        if (!(config & (side ? INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_X : INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_Y)))
            return;
        if (config & INTERACTION_CONFIGURATION_FLAG_MANIPULATION_TRANSLATION_INERTIA)
            flags = INTERACTION_FLAG_INERTIA;
    }
    if (flags && (context->coasting || !context->moving) && animations_known())
    {
        begin_wheeling(context, &delta, scale == 1.0 ? 0.0 : notches, x, y);
        return;
    }
    if (context->coasting)
        end_manipulation(context, 0);
    speed.x = delta.x / WHEEL_TIME;
    speed.y = delta.y / WHEEL_TIME;
    speed.e = delta.e / WHEEL_TIME;
    speed.a = delta.a / WHEEL_TIME;
    begin_sum(context);
    context->rails = MANIPULATION_RAILS_STATE_FREE;
    send_manipulation(context, INTERACTION_FLAG_BEGIN | flags, &nothing, 1.0, &speed, x, y);
    send_manipulation(context, flags, &delta, scale, &nothing, x + delta.x, y + delta.y);
    send_manipulation(context, INTERACTION_FLAG_END | flags, &nothing, 1.0, &nothing, x + delta.x, y + delta.y);
    if (context->moving)        /* a button is down meanwhile */
    {
        context->sum = sum;
        context->scale = before;
        context->rails = rails;
    }
}

/* -------------------------------------------------------------------------------------------------------------------------
 * contacts */

static struct contact *find_contact(struct interaction_context *context, UINT32 id)
{
    unsigned int i;

    for (i = 0; i < context->count; ++i)
        if (context->contacts[i].id == id)
            return &context->contacts[i];
    return NULL;
}

static BOOL is_wanted(const struct interaction_context *context, UINT32 id)
{
    unsigned int i;

    if (!context->filter_pointers)
        return TRUE;
    for (i = 0; i < context->wanted_count; ++i)
        if (context->wanted[i] == id)
            return TRUE;
    return FALSE;
}

static void first_contact(struct interaction_context *context, const struct contact *c)
{
    double limit = c->type == PT_MOUSE ? pixels(GetSystemMetrics(SM_CXDOUBLECLK)) / 2.0 : TWICE_FINGER;

    end_manipulation(context, 0);
    context->type = c->type;
    context->x0 = context->cx = c->x;
    context->y0 = context->cy = c->y;
    context->t0 = context->now;
    context->alone = context->still = TRUE;
    context->moves = 0;
    context->held = context->tap_done = context->holding = context->dragging = context->sliding = FALSE;
    context->sample_count = 0;
    context->rails = MANIPULATION_RAILS_STATE_UNDECIDED;
    context->rail_x = context->rail_y = FALSE;
    memset(&context->raw, 0, sizeof(context->raw));
    settle(context);
    if (context->tapped && !c->second && wants(context, INTERACTION_ID_TAP, INTERACTION_CONFIGURATION_FLAG_TAP_DOUBLE)
            && context->tap_type == c->type && context->now - context->tap_t <= TWICE_TIME
            && fabs(c->x - context->tap_x) < limit && fabs(c->y - context->tap_y) < limit)
    {
        context->tap_done = TRUE;
        send_simple(context, INTERACTION_ID_TAP, INTERACTION_FLAG_BEGIN | INTERACTION_FLAG_END, 2, context->tap_x, context->tap_y);
    }
    context->tapped = FALSE;
}

static void stop_holding(struct interaction_context *context, UINT32 flags)
{
    if (!context->holding)
        return;
    context->holding = FALSE;
    send_simple(context, INTERACTION_ID_HOLD, INTERACTION_FLAG_END | flags, 0, context->x0, context->y0);
}

static void look_for_hold(struct interaction_context *context, const struct contact *c)
{
    BOOL mouse = c->type == PT_MOUSE;

    if (!context->alone || !context->still || c->second || context->tap_done
            || context->now - context->t0 < (mouse ? HOLD_MOUSE : HOLD_FINGER))
        return;
    if (!context->held)
    {
        context->held = TRUE;
        if (wants(context, INTERACTION_ID_HOLD, INTERACTION_CONFIGURATION_FLAG_HOLD)
                && (!mouse || wants(context, INTERACTION_ID_HOLD, INTERACTION_CONFIGURATION_FLAG_HOLD_MOUSE)))
        {
            context->holding = TRUE;
            send_simple(context, INTERACTION_ID_HOLD, INTERACTION_FLAG_BEGIN, 0, context->x0, context->y0);
        }
    }
}

/* selecting by a short pull across the direction a list scrolls in (Windows 8) */
static void slide(struct interaction_context *context, double dx, double dy)
{
    UINT32 config = context->config[INTERACTION_ID_CROSS_SLIDE], flags = 0;
    BOOL side = (config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE_HORIZONTAL) != 0;
    double d = side ? dx : dy, over;

    if (!(config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE) || context->type != PT_TOUCH)
        return;
    if (!context->sliding)
    {
        if (context->still || fabs(side ? dy : dx) > fabs(d))
            return;
        context->sliding = TRUE;
        flags = INTERACTION_FLAG_BEGIN;
    }
    over = max(fabs(d) - FAR_FINGER, 0.0);
    if (!flags && over > context->slide[CROSS_SLIDE_THRESHOLD_SPEED_BUMP_START]
            && (config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE_SPEED_BUMP))
        over = context->slide[CROSS_SLIDE_THRESHOLD_SPEED_BUMP_START]
                + (over - context->slide[CROSS_SLIDE_THRESHOLD_SPEED_BUMP_START]) * 0.15;
    if (d < 0.0)
        over = -over;
    context->out_x = context->x0 + (side ? over : 0.0);
    context->out_y = context->y0 + (side ? 0.0 : over);
    send_simple(context, INTERACTION_ID_CROSS_SLIDE, flags, flags ? 0
            : (config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE_SELECT ? CROSS_SLIDE_FLAGS_SELECT : 0)
            | (config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE_SPEED_BUMP ? CROSS_SLIDE_FLAGS_SPEED_BUMP : 0),
            context->out_x, context->out_y);
}

static void contacts_moved(struct interaction_context *context)
{
    double cx, cy, radius, angles[MAX_CONTACTS] = {0}, dx, dy, turned = 0.0, scale = 1.0;
    unsigned int i;

    ++context->moves;
    measure(context, &cx, &cy, &radius, angles);
    if (context->count > 1 || context->pivot)
    {
        for (i = 0; i < context->count; ++i)
        {
            double a = angles[i] - context->angles[i];

            while (a > M_PI) a -= 2.0 * M_PI;
            while (a < -M_PI) a += 2.0 * M_PI;
            turned += a / context->count;
        }
    }
    if (context->count > 1 && context->radius > 1.0 && radius > 1.0)
    {
        scale = radius / context->radius;
        context->raw.e += radius - context->radius;
    }
    context->raw.x += cx - context->cx;
    context->raw.y += cy - context->cy;
    context->raw.a += turned;
    context->cx = cx;
    context->cy = cy;
    context->radius = radius;
    memcpy(context->angles, angles, sizeof(angles));
    add_sample(context);

    dx = cx - context->x0;
    dy = cy - context->y0;
    if (context->still && context->alone)
    {
        double limit = far_away(context->type);

        if (context->type == PT_MOUSE ? fabs(dx) >= limit || fabs(dy) >= limit : dx * dx + dy * dy >= limit * limit)
        {
            context->still = FALSE;
            stop_holding(context, INTERACTION_FLAG_CANCEL);
        }
    }
    if (context->still && context->alone)
        return;

    if (context->alone && context->type == PT_MOUSE && !context->contacts[0].second
            && wants(context, INTERACTION_ID_DRAG, INTERACTION_CONFIGURATION_FLAG_DRAG))
    {
        send_simple(context, INTERACTION_ID_DRAG, context->dragging ? 0 : INTERACTION_FLAG_BEGIN, 0, cx, cy);
        context->dragging = TRUE;
    }
    if (context->alone)
        slide(context, dx, dy);
    if (context->sliding || !wants_manipulation(context) || context->contacts[0].second)
        return;
    if (!context->moving)
        begin_manipulation(context, dx, dy);
    else
        go_on(context, scale);
}

static void last_contact_left(struct interaction_context *context, const struct contact *c)
{
    BOOL held = context->held, hold = context->holding;

    if (context->dragging)
    {
        context->dragging = FALSE;
        send_simple(context, INTERACTION_ID_DRAG, INTERACTION_FLAG_END, 0, context->cx, context->cy);
    }
    if (context->sliding)
    {
        UINT32 config = context->config[INTERACTION_ID_CROSS_SLIDE];

        context->sliding = FALSE;
        send_simple(context, INTERACTION_ID_CROSS_SLIDE, INTERACTION_FLAG_END,
                (config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE_SELECT ? CROSS_SLIDE_FLAGS_SELECT : 0)
                | (config & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE_SPEED_BUMP ? CROSS_SLIDE_FLAGS_SPEED_BUMP : 0),
                context->out_x, context->out_y);
    }
    if (context->moving)
    {
        if (!begin_coasting(context))
            end_manipulation(context, 0);
        return;
    }
    stop_holding(context, 0);
    if (!context->still || !context->alone || context->tap_done)
        return;
    if (c->second || (held && c->type != PT_MOUSE && wants(context, INTERACTION_ID_SECONDARY_TAP, INTERACTION_CONFIGURATION_FLAG_SECONDARY_TAP)))
    {
        if (wants(context, INTERACTION_ID_SECONDARY_TAP, INTERACTION_CONFIGURATION_FLAG_SECONDARY_TAP))
            send_simple(context, INTERACTION_ID_SECONDARY_TAP, INTERACTION_FLAG_BEGIN | INTERACTION_FLAG_END, 0, context->x0, context->y0);
    }
    else if (!hold && wants(context, INTERACTION_ID_TAP, INTERACTION_CONFIGURATION_FLAG_TAP))
    {
        context->tapped = TRUE;
        context->tap_x = context->x0;
        context->tap_y = context->y0;
        context->tap_t = context->now;
        context->tap_type = c->type;
        send_simple(context, INTERACTION_ID_TAP, INTERACTION_FLAG_BEGIN | INTERACTION_FLAG_END, 1, context->x0, context->y0);
    }
}

/* all pointers of one moment */
static void process_frame(struct interaction_context *context, UINT32 count, const POINTER_INFO *info)
{
    unsigned int before = context->count, i;
    BOOL moved = FALSE, joined = FALSE, left = FALSE;

    context->now = info->PerformanceCount ? counter_ms(info->PerformanceCount) : info->dwTime;
    for (i = 0; i < count; ++i, ++info)
    {
        double x = info->ptHimetricLocation.x, y = info->ptHimetricLocation.y;
        struct contact *c;

        if (!is_wanted(context, info->pointerId))
            continue;
        if (info->pointerFlags & (POINTER_FLAG_WHEEL | POINTER_FLAG_HWHEEL))
        {
            turn_wheel(context, info);
            continue;
        }
        if (!(c = find_contact(context, info->pointerId)))
        {
            unsigned int k;

            for (k = 0; k < context->ignored_count && context->ignored[k] != info->pointerId; ++k) ;
            if (k < context->ignored_count)
            {
                if ((info->pointerFlags & POINTER_FLAG_INCONTACT) && !(info->pointerFlags & POINTER_FLAG_DOWN))
                    continue;
                context->ignored[k] = context->ignored[--context->ignored_count];
            }
            if (!(info->pointerFlags & POINTER_FLAG_INCONTACT) || context->count == MAX_CONTACTS)      /* WinUI 3 says no more than that */
                continue;
            c = &context->contacts[context->count++];
            memset(c, 0, sizeof(*c));
            c->id = info->pointerId;
            c->type = info->pointerType;
            c->second = (info->pointerFlags & POINTER_FLAG_SECONDBUTTON) && !(info->pointerFlags & POINTER_FLAG_FIRSTBUTTON);
            c->x = x;
            c->y = y;
            joined = TRUE;
        }
        else if (info->pointerFlags & POINTER_FLAG_INCONTACT)
        {
            if (c->restart || c->x != x || c->y != y)
                moved = TRUE;
            c->x = x;
            c->y = y;
        }
        else
        {
            c->gone = left = TRUE;
            if (info->pointerFlags & POINTER_FLAG_CANCELED)
                context->tap_done = TRUE;
        }
    }
    if (joined)
    {
        if (!before)
            first_contact(context, &context->contacts[0]);
        if (context->count > 1)
        {
            context->alone = FALSE;
            stop_holding(context, INTERACTION_FLAG_CANCEL);
            settle(context);
            if (!context->moving && !context->dragging && !context->sliding && wants_manipulation(context))
                begin_manipulation(context, 0.0, 0.0);
        }
        return;
    }
    if (context->count && context->contacts[0].restart)
    {
        context->contacts[0].restart = FALSE;
        if (!left)
        {
            first_contact(context, &context->contacts[0]);
            return;
        }
    }
    if (moved)
        contacts_moved(context);
    if (context->count == 1 && !left)
        look_for_hold(context, &context->contacts[0]);
    if (left)
    {
        struct contact last = context->contacts[0];
        unsigned int n = 0;

        for (i = 0; i < context->count; ++i)
            if (!context->contacts[i].gone)
                context->contacts[n++] = context->contacts[i];
        context->count = n;
        if (n)
            settle(context);
        else if (before)
            last_contact_left(context, &last);
    }
}

static void forget_contacts(struct interaction_context *context)
{
    context->count = context->sample_count = 0;
    context->moving = context->coasting = context->holding = context->dragging = context->sliding = context->tapped = FALSE;
}

static void free_context(struct interaction_context *context)
{
    free(context->wanted);
    free(context->packets);
    free(context);
}

/* the program may destroy the context while it is told something */
static HRESULT leave(struct interaction_context *context)
{
    context->busy = FALSE;
    if (context->dead)
        free_context(context);
    return S_OK;
}

static HRESULT process_frames(struct interaction_context *context, UINT32 entries, UINT32 pointers, const POINTER_INFO *info)
{
    if (context->busy)
        return INPUT_E_REENTRANCY_;
    context->busy = TRUE;
    /* the newest moment comes first */
    while (entries-- && !context->dead)
        process_frame(context, pointers, info + entries * pointers);
    return leave(context);
}

/* ------------------------------------------------------------------------------------------------------------------------- */

static void set_defaults(struct interaction_context *context)
{
    context->wheel[MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_X] = context->wheel[MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_Y] = pixels(16);
    context->wheel[MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_X] = context->wheel[MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_Y] = pixels(16);
    context->wheel[MOUSE_WHEEL_PARAMETER_DELTA_SCALE] = 1.1;
    context->wheel[MOUSE_WHEEL_PARAMETER_DELTA_ROTATION] = M_PI / 12.0;
    context->slide[CROSS_SLIDE_THRESHOLD_SELECT_START] = pixels(3);
    context->slide[CROSS_SLIDE_THRESHOLD_SPEED_BUMP_START] = pixels(12) + 17.0;
    context->slide[CROSS_SLIDE_THRESHOLD_SPEED_BUMP_END] = pixels(100);
    context->slide[CROSS_SLIDE_THRESHOLD_REARRANGE_START] = pixels(120);
}

HRESULT WINAPI CreateInteractionContext(HINTERACTIONCONTEXT *handle)
{
    struct interaction_context *context;

    TRACE("handle %p.\n", handle);

    if (!handle)
        return E_POINTER;
    if (!(context = calloc(1, sizeof(*context))))
        return E_OUTOFMEMORY;

    context->filter_pointers = TRUE;
    context->ui_feedback = TRUE;
    set_defaults(context);
    context->scale = 1.0;

    *handle = (HINTERACTIONCONTEXT)context;
    TRACE("Created context %p.\n", context);
    return S_OK;
}

HRESULT WINAPI DestroyInteractionContext(HINTERACTIONCONTEXT handle)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p.\n", context);

    if (!context)
        return E_HANDLE;
    context->callback = NULL;
    if (context->busy)
        context->dead = TRUE;
    else
        free_context(context);
    return S_OK;
}

HRESULT WINAPI RegisterOutputCallbackInteractionContext(HINTERACTIONCONTEXT handle,
        INTERACTION_CONTEXT_OUTPUT_CALLBACK callback, void *data)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, callback %p, data %p.\n", context, callback, data);

    if (!context)
        return E_HANDLE;
    context->callback = callback;
    context->callback_data = data;
    return S_OK;
}

HRESULT WINAPI SetInteractionConfigurationInteractionContext(HINTERACTIONCONTEXT handle,
        UINT32 count, const INTERACTION_CONTEXT_CONFIGURATION *configuration)
{
    struct interaction_context *context = context_from_handle(handle);
    unsigned int i;

    TRACE("context %p, count %u, configuration %p.\n", context, count, configuration);

    if (!context)
        return E_HANDLE;
    if (!count)
        return E_INVALIDARG;
    if (!configuration)
        return E_POINTER;
    for (i = 0; i < count; i++)
        if (configuration[i].interactionId == INTERACTION_ID_NONE || configuration[i].interactionId > INTERACTION_ID_CROSS_SLIDE)
            return E_INVALIDARG;
    for (i = 0; i < count; i++)
    {
        TRACE("  interaction %u: %#x.\n", configuration[i].interactionId, configuration[i].enable);
        context->config[configuration[i].interactionId] = configuration[i].enable;
    }
    return S_OK;
}

HRESULT WINAPI GetInteractionConfigurationInteractionContext(HINTERACTIONCONTEXT handle,
        UINT32 count, INTERACTION_CONTEXT_CONFIGURATION *configuration)
{
    struct interaction_context *context = context_from_handle(handle);
    unsigned int i;

    TRACE("context %p, count %u, configuration %p.\n", context, count, configuration);

    if (!context)
        return E_HANDLE;
    if (!count)
        return S_OK;
    if (!configuration)
        return E_POINTER;
    for (i = 0; i < count; i++)
        if (configuration[i].interactionId == INTERACTION_ID_NONE || configuration[i].interactionId > INTERACTION_ID_CROSS_SLIDE)
            return E_INVALIDARG;
    for (i = 0; i < count; i++)
        configuration[i].enable = context->config[configuration[i].interactionId];
    return S_OK;
}

HRESULT WINAPI GetPropertyInteractionContext(HINTERACTIONCONTEXT handle, INTERACTION_CONTEXT_PROPERTY property, UINT32 *value)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, property %#x, value %p.\n", context, property, value);

    if (!context)
        return E_HANDLE;
    if (!value)
        return E_POINTER;
    switch (property)
    {
        case INTERACTION_CONTEXT_PROPERTY_MEASUREMENT_UNITS:
            *value = !context->himetric;
            return S_OK;
        case INTERACTION_CONTEXT_PROPERTY_INTERACTION_UI_FEEDBACK:
            *value = context->ui_feedback;
            return S_OK;
        case INTERACTION_CONTEXT_PROPERTY_FILTER_POINTERS:
            *value = context->filter_pointers;
            return S_OK;
        default:
            WARN("Invalid property %#x.\n", property);
            return E_INVALIDARG;
    }
}

HRESULT WINAPI SetPropertyInteractionContext(HINTERACTIONCONTEXT handle, INTERACTION_CONTEXT_PROPERTY property, UINT32 value)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, property %#x, value %#x.\n", context, property, value);

    if (!context)
        return E_HANDLE;
    if (value != FALSE && value != TRUE)
        return E_INVALIDARG;
    switch (property)
    {
        case INTERACTION_CONTEXT_PROPERTY_MEASUREMENT_UNITS:        /* 0: 1/100 mm, 1: pixels */
            context->himetric = !value;
            return S_OK;
        case INTERACTION_CONTEXT_PROPERTY_INTERACTION_UI_FEEDBACK:
            context->ui_feedback = value;
            return S_OK;
        case INTERACTION_CONTEXT_PROPERTY_FILTER_POINTERS:
            context->filter_pointers = value;
            return S_OK;
        default:
            WARN("Invalid property %#x.\n", property);
            return E_INVALIDARG;
    }
}

HRESULT WINAPI SetMouseWheelParameterInteractionContext(HINTERACTIONCONTEXT handle, MOUSE_WHEEL_PARAMETER parameter, float value)
{
    struct interaction_context *context = context_from_handle(handle);
    BOOL plain = parameter == MOUSE_WHEEL_PARAMETER_DELTA_SCALE || parameter == MOUSE_WHEEL_PARAMETER_DELTA_ROTATION;

    TRACE("context %p, parameter %u, value %.8e.\n", context, parameter, value);

    if (!context)
        return E_HANDLE;
    if (parameter < MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_X || parameter > MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_Y || !(value > 0.0f))
        return E_INVALIDARG;
    context->wheel[parameter] = plain ? value : value / unit(context);
    return S_OK;
}

HRESULT WINAPI GetMouseWheelParameterInteractionContext(HINTERACTIONCONTEXT handle, MOUSE_WHEEL_PARAMETER parameter, float *value)
{
    struct interaction_context *context = context_from_handle(handle);
    BOOL plain = parameter == MOUSE_WHEEL_PARAMETER_DELTA_SCALE || parameter == MOUSE_WHEEL_PARAMETER_DELTA_ROTATION;

    TRACE("context %p, parameter %u, value %p.\n", context, parameter, value);

    if (!context)
        return E_HANDLE;
    if (!value)
        return E_POINTER;
    if (parameter < MOUSE_WHEEL_PARAMETER_CHAR_TRANSLATION_X || parameter > MOUSE_WHEEL_PARAMETER_PAGE_TRANSLATION_Y)
        return E_INVALIDARG;
    *value = plain ? context->wheel[parameter] : context->wheel[parameter] * unit(context);
    return S_OK;
}

HRESULT WINAPI SetInertiaParameterInteractionContext(HINTERACTIONCONTEXT handle, INERTIA_PARAMETER parameter, float value)
{
    struct interaction_context *context = context_from_handle(handle);
    BOOL angle = parameter == INERTIA_PARAMETER_ROTATION_DECELERATION || parameter == INERTIA_PARAMETER_ROTATION_ANGLE;

    TRACE("context %p, parameter %u, value %.8e.\n", context, parameter, value);

    if (!context)
        return E_HANDLE;
    if (parameter < INERTIA_PARAMETER_TRANSLATION_DECELERATION || parameter > INERTIA_PARAMETER_EXPANSION_EXPANSION || !(value > 0.0f))
        return E_INVALIDARG;
    context->inertia[parameter] = angle ? value : value / unit(context);
    /* a brake and a distance exclude each other: the one set last counts */
    context->inertia[((parameter - 1) ^ 1) + 1] = 0.0;
    if (context->coasting && !context->wheeling)
        brake_again(context);
    return S_OK;
}

HRESULT WINAPI GetInertiaParameterInteractionContext(HINTERACTIONCONTEXT handle, INERTIA_PARAMETER parameter, float *value)
{
    struct interaction_context *context = context_from_handle(handle);
    BOOL angle = parameter == INERTIA_PARAMETER_ROTATION_DECELERATION || parameter == INERTIA_PARAMETER_ROTATION_ANGLE;

    TRACE("context %p, parameter %u, value %p.\n", context, parameter, value);

    if (!context)
        return E_HANDLE;
    if (!value)
        return E_POINTER;
    if (parameter < INERTIA_PARAMETER_TRANSLATION_DECELERATION || parameter > INERTIA_PARAMETER_EXPANSION_EXPANSION
            || !context->inertia[parameter])
        return E_ILLEGAL_METHOD_CALL;
    *value = angle ? context->inertia[parameter] : context->inertia[parameter] * unit(context);
    return S_OK;
}

HRESULT WINAPI SetCrossSlideParametersInteractionContext(HINTERACTIONCONTEXT handle, UINT32 count,
        const CROSS_SLIDE_PARAMETER *parameters)
{
    struct interaction_context *context = context_from_handle(handle);
    unsigned int i;

    TRACE("context %p, count %u, parameters %p.\n", context, count, parameters);

    if (!context)
        return E_HANDLE;
    if (!count)
        return E_INVALIDARG;
    if (!parameters)
        return E_POINTER;
    for (i = 0; i < count; ++i)
        if (parameters[i].threshold >= CROSS_SLIDE_THRESHOLD_COUNT || parameters[i].distance < 0.0f)
            return E_INVALIDARG;
    for (i = 0; i < count; ++i)
        context->slide[parameters[i].threshold] = parameters[i].distance / unit(context);
    return S_OK;
}

HRESULT WINAPI GetCrossSlideParameterInteractionContext(HINTERACTIONCONTEXT handle, CROSS_SLIDE_THRESHOLD threshold, float *distance)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, threshold %u, distance %p.\n", context, threshold, distance);

    if (!context)
        return E_HANDLE;
    if (!distance)
        return E_POINTER;
    if (threshold >= CROSS_SLIDE_THRESHOLD_COUNT || !(context->config[INTERACTION_ID_CROSS_SLIDE] & INTERACTION_CONFIGURATION_FLAG_CROSS_SLIDE))
        return E_ILLEGAL_METHOD_CALL;
    *distance = context->slide[threshold] * unit(context);
    return S_OK;
}

HRESULT WINAPI SetPivotInteractionContext(HINTERACTIONCONTEXT handle, float x, float y, float radius)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, %.8e,%.8e, radius %.8e.\n", context, x, y, radius);

    if (!context)
        return E_HANDLE;
    context->pivot = radius >= 0.0f;
    context->pivot_x = x / unit(context);
    context->pivot_y = y / unit(context);
    context->pivot_radius = radius / unit(context);
    return S_OK;
}

HRESULT WINAPI AddPointerInteractionContext(HINTERACTIONCONTEXT handle, UINT32 id)
{
    struct interaction_context *context = context_from_handle(handle);
    unsigned int i;
    UINT32 *more;

    TRACE("context %p, id %u.\n", context, id);

    if (!context)
        return E_HANDLE;
    for (i = 0; i < context->wanted_count; ++i)
        if (context->wanted[i] == id)
            return E_INVALIDARG;
    if (!(more = realloc(context->wanted, (context->wanted_count + 1) * sizeof(*more))))
        return E_OUTOFMEMORY;
    context->wanted = more;
    context->wanted[context->wanted_count++] = id;
    return S_OK;
}

HRESULT WINAPI RemovePointerInteractionContext(HINTERACTIONCONTEXT handle, UINT32 id)
{
    struct interaction_context *context = context_from_handle(handle);
    unsigned int i;

    TRACE("context %p, id %u.\n", context, id);

    if (!context)
        return E_HANDLE;
    for (i = 0; i < context->wanted_count; ++i)
    {
        if (context->wanted[i] != id)
            continue;
        context->wanted[i] = context->wanted[--context->wanted_count];
        return S_OK;
    }
    return E_INVALIDARG;
}

HRESULT WINAPI ProcessPointerFramesInteractionContext(HINTERACTIONCONTEXT handle, UINT32 entries, UINT32 pointers, const POINTER_INFO *info)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, entries %u, pointers %u, info %p.\n", context, entries, pointers, info);

    if (!context)
        return E_HANDLE;
    if (!entries || !pointers || !info)
        return E_INVALIDARG;
    return process_frames(context, entries, pointers, info);
}

HRESULT WINAPI BufferPointerPacketsInteractionContext(HINTERACTIONCONTEXT handle, UINT32 count, const POINTER_INFO *info)
{
    struct interaction_context *context = context_from_handle(handle);
    POINTER_INFO *more;
    unsigned int i;

    TRACE("context %p, count %u, info %p.\n", context, count, info);

    if (!context)
        return E_HANDLE;
    if (!count)
        return E_INVALIDARG;
    if (!info)
        return E_POINTER;
    for (i = 1; i < count; ++i)
        if (info[i].PerformanceCount > info[i - 1].PerformanceCount)
            return INPUT_E_HISTORY_;
    if (!(more = realloc(context->packets, (context->packet_count + count) * sizeof(*more))))
        return E_OUTOFMEMORY;
    context->packets = more;
    /* kept in the order they happened */
    for (i = 0; i < count; ++i)
    {
        const POINTER_INFO *p = &info[count - 1 - i];
        TRACE("  pointer %u, type %lu, flags %#x, change %u at %ld,%ld (%ld,%ld), time %lu, counter %s.\n", p->pointerId, p->pointerType, p->pointerFlags,
                p->ButtonChangeType, p->ptPixelLocation.x, p->ptPixelLocation.y, p->ptHimetricLocation.x, p->ptHimetricLocation.y, p->dwTime, wine_dbgstr_longlong(p->PerformanceCount));
        context->packets[context->packet_count++] = *p;
    }
    return S_OK;
}

HRESULT WINAPI ProcessBufferedPacketsInteractionContext(HINTERACTIONCONTEXT handle)
{
    struct interaction_context *context = context_from_handle(handle);
    POINTER_INFO *packets;
    UINT32 count, i, n;

    TRACE("context %p.\n", context);

    if (!context)
        return E_HANDLE;
    if (context->busy)
        return INPUT_E_REENTRANCY_;
    context->busy = TRUE;
    /* the callback may bring new ones */
    packets = context->packets;
    count = context->packet_count;
    context->packets = NULL;
    context->packet_count = 0;
    /* the pointers of one moment come one after the other */
    for (i = 0; i < count && !context->dead; i += n)
    {
        for (n = 1; i + n < count && packets[i + n].frameId == packets[i].frameId && packets[i + n].pointerId != packets[i].pointerId; ++n)
            ;
        process_frame(context, n, packets + i);
    }
    free(packets);
    return leave(context);
}

HRESULT WINAPI ProcessInertiaInteractionContext(HINTERACTIONCONTEXT handle)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p.\n", context);

    if (!context)
        return E_HANDLE;
    if (context->busy)
        return INPUT_E_REENTRANCY_;
    context->busy = TRUE;
    coast(context, now_ms());
    return leave(context);
}

/***********************************************************************
 *           GetInertiaEndInteractionContext    (NINPUT.2500)
 *
 * What is left of a movement that goes on by itself, and how many milliseconds the way, the turn and the spreading take yet.
 */
HRESULT WINAPI GetInertiaEndInteractionContext(HINTERACTIONCONTEXT handle, MANIPULATION_TRANSFORM *rest,
        UINT32 *way_time, UINT32 *turn_time, UINT32 *spread_time)
{
    struct interaction_context *context = context_from_handle(handle);
    double way_end, turn_end, spread_end;
    struct sample all, speed;

    TRACE("context %p, rest %p, times %p, %p, %p.\n", context, rest, way_time, turn_time, spread_time);

    if (!context)
        return E_HANDLE;
    if (!context->coasting)
        return E_ILLEGAL_METHOD_CALL;
    if (!animations_known())
        return E_NOTIMPL;

    if (rest)
    {
        coasted(context, coasting_time(context), &all, &speed);
        rest->translationX = (all.x - context->coast.x) * unit(context);
        rest->translationY = (all.y - context->coast.y) * unit(context);
        rest->scale = coasted_scale(context, &all) / coasted_scale(context, &context->coast);
        rest->expansion = (all.e - context->coast.e) * unit(context);
        rest->rotation = all.a - context->coast.a;
    }
    way_end = context->end_way;
    turn_end = context->end_turn;
    spread_end = context->end_spread;
    if (context->wheeling)
    {
        way_end = context->goal.x || context->goal.y ? WHEEL_RUN : 0.0;
        turn_end = context->goal.a ? WHEEL_RUN : 0.0;
        spread_end = context->goal.e || context->notches ? WHEEL_RUN : 0.0;
    }
#define LEFT(end) ceil(max((end) - context->coast_done, 0.0) - 0.001)
    if (way_time)
        *way_time = LEFT(way_end);
    if (turn_time)
        *turn_time = LEFT(turn_end);
    if (spread_time)
        *spread_time = LEFT(spread_end);
#undef LEFT
    return S_OK;
}

/***********************************************************************
 *           OutputPredictionInteractionContext    (NINPUT.2505)
 *
 * Where the contacts will be. Windows answers only when a prediction was ordered, nobody gets one here.
 */
HRESULT WINAPI OutputPredictionInteractionContext(HINTERACTIONCONTEXT handle, UINT64 frequency, UINT64 sample, UINT64 now,
        UINT64 then, MANIPULATION_TRANSFORM *way)
{
    TRACE("context %p, frequency %s, times %s, %s, %s, way %p.\n", handle, wine_dbgstr_longlong(frequency), wine_dbgstr_longlong(sample),
            wine_dbgstr_longlong(now), wine_dbgstr_longlong(then), way);

    if (!handle)
        return E_HANDLE;
    if (!way)
        return E_POINTER;
    if (!frequency || then < sample || then < now)
        return E_INVALIDARG;
    return E_ILLEGAL_METHOD_CALL;
}

/***********************************************************************
 *           ProcessInertiaWithTimeInteractionContext    (NINPUT.2501)
 */
HRESULT WINAPI ProcessInertiaWithTimeInteractionContext(HINTERACTIONCONTEXT handle, UINT64 time)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, time %s.\n", context, wine_dbgstr_longlong(time));

    if (!context)
        return E_HANDLE;
    if (context->busy)
        return INPUT_E_REENTRANCY_;
    if (time < context->last_time)
        return INPUT_E_OUT_OF_ORDER_;
    context->last_time = time;
    context->busy = TRUE;
    coast(context, time / 1000.0);
    return leave(context);
}

static HRESULT stop(struct interaction_context *context)
{
    unsigned int i;

    if (context->coasting && context->wheeling)
    {
        struct sample way;
        coasted(context, max(context->now - context->coast_t, context->coast_done), &way, &context->speed);
    }
    end_manipulation(context, 0);
    stop_holding(context, INTERACTION_FLAG_CANCEL);
    if (context->dragging)
        send_simple(context, INTERACTION_ID_DRAG, INTERACTION_FLAG_END, 0, context->cx, context->cy);
    if (context->sliding)
        send_simple(context, INTERACTION_ID_CROSS_SLIDE, INTERACTION_FLAG_END, 0, context->out_x, context->out_y);
    context->dragging = context->sliding = context->tapped = FALSE;
    context->sample_count = 0;
    for (i = 0; i < context->count; ++i)
        context->contacts[i].restart = TRUE;
    return S_OK;
}

HRESULT WINAPI StopInteractionContext(HINTERACTIONCONTEXT handle)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p.\n", context);

    if (!context)
        return E_HANDLE;
    if (context->coasting)
        context->now = now_ms();
    return stop(context);
}

/***********************************************************************
 *           StopWithTimeInteractionContext    (NINPUT.2502)
 */
HRESULT WINAPI StopWithTimeInteractionContext(HINTERACTIONCONTEXT handle, UINT64 time)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, time %s.\n", context, wine_dbgstr_longlong(time));

    if (!context)
        return E_HANDLE;
    context->now = time / 1000.0;
    return stop(context);
}

/***********************************************************************
 *           SetInertiaInitialTimeInteractionContext    (NINPUT.2504)
 */
HRESULT WINAPI SetInertiaInitialTimeInteractionContext(HINTERACTIONCONTEXT handle, UINT64 time)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, time %s.\n", context, wine_dbgstr_longlong(time));

    if (!context)
        return E_HANDLE;
    if (context->coasting && context->wheeling)
        return S_OK;
    /* only the callback that hears of the inertia may say when it begins */
    if (!context->coasting || !context->busy)
        return E_ILLEGAL_METHOD_CALL;
    context->coast_t = time / 1000.0;
    return S_OK;
}

HRESULT WINAPI ResetInteractionContext(HINTERACTIONCONTEXT handle)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p.\n", context);

    if (!context)
        return E_HANDLE;
    for (context->ignored_count = 0; context->ignored_count < context->count; ++context->ignored_count)
        context->ignored[context->ignored_count] = context->contacts[context->ignored_count].id;
    forget_contacts(context);
    /* everything that was set is gone, too: without a new configuration nothing is reported any more */
    memset(context->config, 0, sizeof(context->config));
    memset(context->inertia, 0, sizeof(context->inertia));
    context->pivot = FALSE;
    set_defaults(context);
    return S_OK;
}

HRESULT WINAPI GetStateInteractionContext(HINTERACTIONCONTEXT handle, const POINTER_INFO *info, INTERACTION_STATE *state)
{
    struct interaction_context *context = context_from_handle(handle);

    TRACE("context %p, info %p, state %p.\n", context, info, state);

    if (!context)
        return E_HANDLE;
    if (!state)
        return E_POINTER;
    *state = INTERACTION_STATE_IDLE;
    if (context->count || context->moving)
        *state = INTERACTION_STATE_IN_INTERACTION;
    else if (context->tapped && wants(context, INTERACTION_ID_TAP, INTERACTION_CONFIGURATION_FLAG_TAP_DOUBLE)
            && (!info || !info->PerformanceCount || counter_ms(info->PerformanceCount) - context->tap_t <= TWICE_TIME))
        *state = INTERACTION_STATE_POSSIBLE_DOUBLE_TAP;
    return S_OK;
}
