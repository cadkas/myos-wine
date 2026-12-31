/* Windows.UI.Composition: colours and pictures a program puts behind or beside what it draws itself
 *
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

/* The tree itself is that of tree.c; here are the classes of the Windows Runtime around it, as far as the menus and windows of
 * WinUI 3 need them: a compositor, visuals with places and sizes, brushes with one colour, targets (a window, or a tree somebody
 * shows through its handle), and cross-fades that are over at once.
 *
 * Pictures as brushes since 0285: surfaces a program draws into with Direct2D or Direct3D.
 *
 * Not here: effects (a program is told that they are not fast, and takes a plain colour), clips, properties that depend on each
 * other. */

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "objidl.h"
#include "winstring.h"
#include "roapi.h"
#include "activation.h"
#include "d2d1_1.h"
#include "dcomp.h"
#include "wine/debug.h"
#include "wine/list.h"

#define WIDL_using_Windows_Foundation
#include "windows.foundation.h"
#define WIDL_using_Windows_System
#include "windows.system.h"

#include "dcomp_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(dcomp);

static const GUID iid_inspectable       = {0xaf86e2e0, 0xb12d, 0x4c6a, {0x9c, 0x5a, 0xd7, 0xaa, 0x65, 0x10, 0x1e, 0x90}};
static const GUID iid_activation        = {0x00000035, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
static const GUID iid_queue_handler     = {0xdfa2dc9c, 0x1a2d, 0x4917, {0x98, 0xf2, 0x93, 0x9a, 0xf1, 0xd6, 0xe0, 0xc8}};
static const GUID iid_closable          = {0x30d5a829, 0x7fa4, 0x4026, {0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e}};
static const GUID iid_compositor        = {0xb403ca50, 0x7f8c, 0x4e83, {0x98, 0x5f, 0xcc, 0x45, 0x06, 0x00, 0x36, 0xd8}};
static const GUID iid_compositor7       = {0xd3483fad, 0x9a12, 0x53ba, {0xbf, 0xc8, 0x88, 0xb7, 0xff, 0x79, 0x77, 0xc6}};
static const GUID iid_compositor_partner = {0x9cbd9312, 0x070d, 0x4588, {0x9b, 0xf3, 0xbb, 0xf5, 0x28, 0xcf, 0x3e, 0x84}};
static const GUID iid_compositor_desktop = {0x29e691fa, 0x4567, 0x4dca, {0xb3, 0x19, 0xd0, 0xf2, 0x07, 0xeb, 0x68, 0x07}};
static const GUID iid_object            = {0xbcb4ad45, 0x7609, 0x4550, {0x93, 0x4f, 0x16, 0x00, 0x2a, 0x68, 0xfd, 0xed}};
static const GUID iid_object2           = {0xef874ea1, 0x5cff, 0x4b68, {0x9e, 0x30, 0xa1, 0x51, 0x9d, 0x08, 0xba, 0x03}};
static const GUID iid_brush             = {0xab0d7608, 0x30c0, 0x40e9, {0xb5, 0x68, 0xb6, 0x0a, 0x6b, 0xd1, 0xfb, 0x46}};
static const GUID iid_color_brush       = {0x2b264c5e, 0xbf35, 0x4831, {0x86, 0x42, 0xcf, 0x70, 0xc2, 0x0f, 0xff, 0x2f}};
static const GUID iid_effect_brush      = {0xbf7f795e, 0x83cc, 0x44bf, {0xa4, 0x47, 0x3e, 0x3c, 0x07, 0x17, 0x89, 0xec}};
static const GUID iid_effect_factory    = {0xbe5624af, 0xba7e, 0x4510, {0x98, 0x50, 0x41, 0xc0, 0xb4, 0xff, 0x74, 0xdf}};
static const GUID iid_visual            = {0x117e202d, 0xa859, 0x4c89, {0x87, 0x3b, 0xc2, 0xaa, 0x56, 0x67, 0x88, 0xe3}};
static const GUID iid_visual2           = {0x3052b611, 0x56c3, 0x4c3e, {0x8b, 0xf3, 0xf6, 0xe1, 0xad, 0x47, 0x3f, 0x06}};
static const GUID iid_container         = {0x02f6bc74, 0xed20, 0x4773, {0xaf, 0xe6, 0xd4, 0x9b, 0x4a, 0x93, 0xdb, 0x32}};
static const GUID iid_sprite            = {0x08e05581, 0x1ad1, 0x4f97, {0x97, 0x57, 0x40, 0x2d, 0x76, 0xe4, 0x23, 0x3b}};
static const GUID iid_collection        = {0x8b745505, 0xfd3e, 0x4a98, {0x84, 0xa8, 0xe9, 0x49, 0x46, 0x8c, 0x6b, 0xcb}};
static const GUID iid_animation         = {0x464c4c2c, 0x1caa, 0x4061, {0x9b, 0x40, 0xe1, 0x3f, 0xde, 0x15, 0x03, 0xca}};
static const GUID iid_animation_base    = {0x1c2c2999, 0xe818, 0x48d3, {0xa6, 0xdd, 0xd7, 0x8c, 0x82, 0xf8, 0xac, 0xe9}};
static const GUID iid_key_frames        = {0x126e7f22, 0x3ae9, 0x4540, {0x9a, 0x8a, 0xde, 0xae, 0x8a, 0x4a, 0x4a, 0x84}};
static const GUID iid_scalar_animation  = {0xae288fa9, 0x252c, 0x4b95, {0xa7, 0x25, 0xbf, 0x85, 0xe3, 0x80, 0x00, 0xa1}};
static const GUID iid_color_animation   = {0x93adb5e9, 0x8e05, 0x4593, {0x84, 0xa3, 0xdc, 0xa1, 0x52, 0x78, 0x1e, 0x56}};
static const GUID iid_easing            = {0x5145e356, 0xbf79, 0x4ea8, {0x8c, 0xc2, 0x6b, 0x5b, 0x47, 0x2e, 0x6c, 0x9a}};
static const GUID iid_easing_cubic      = {0x32350666, 0xc1e8, 0x44f9, {0x96, 0xb8, 0xc9, 0x8a, 0xcf, 0x0a, 0xe6, 0x98}};
static const GUID iid_easing_linear     = {0x9400975a, 0xc7a6, 0x46b3, {0xac, 0xf7, 0x1a, 0x26, 0x8a, 0x0a, 0x11, 0x7d}};
static const GUID iid_batch             = {0x0d00dad0, 0xfb07, 0x46fd, {0x8c, 0x72, 0x62, 0x80, 0xd1, 0xa3, 0xd1, 0xdd}};
static const GUID iid_target            = {0xa1bea8ba, 0xd726, 0x4663, {0x81, 0x29, 0x6b, 0x5e, 0x79, 0x27, 0xff, 0xa6}};
static const GUID iid_window_target     = {0x6329d6ca, 0x3366, 0x490e, {0x9d, 0xb3, 0x25, 0x31, 0x29, 0x29, 0xac, 0x51}};
static const GUID iid_capabilities      = {0x8253353e, 0xb517, 0x48bc, {0xb1, 0xe8, 0x4b, 0x35, 0x61, 0xa2, 0xe1, 0x81}};
static const GUID iid_capabilities_statics = {0xf7b7a86e, 0x6416, 0x49e5, {0x8d, 0xdf, 0xaf, 0xe9, 0x49, 0xe2, 0x05, 0x62}};
static const GUID iid_source_factory    = {0xb3d9f276, 0xaba3, 0x4724, {0xac, 0xf3, 0xd0, 0x39, 0x74, 0x64, 0xdb, 0x1c}};
static const GUID iid_source            = {0x858ab13a, 0x3292, 0x4e4e, {0xb3, 0xbb, 0x2b, 0x6c, 0x65, 0x44, 0xa6, 0xee}};
static const GUID iid_graphics_source   = {0x2d8f9ddc, 0x4339, 0x4eb9, {0x92, 0x16, 0xf9, 0xde, 0xb7, 0x56, 0x58, 0xa2}};
static const GUID iid_compositor_interop   = {0x25297d5c, 0x3ad4, 0x4c9c, {0xb5, 0xcf, 0xe3, 0x6a, 0x38, 0x51, 0x23, 0x30}};
static const GUID iid_graphics_device      = {0xfb22c6e1, 0x80a2, 0x4667, {0x99, 0x36, 0xdb, 0xea, 0xf6, 0xee, 0xfe, 0x95}};
static const GUID iid_graphics_device2     = {0x0fb8bdf6, 0xc0f0, 0x4bcc, {0x9f, 0xb8, 0x08, 0x49, 0x82, 0x49, 0x0d, 0x7d}};
static const GUID iid_graphics_device3     = {0x37f67514, 0xd3ef, 0x49d1, {0xb6, 0x9d, 0x0d, 0x8e, 0xab, 0xeb, 0x36, 0x26}};
static const GUID iid_graphics_interop     = {0xa116ff71, 0xf8bf, 0x4c8a, {0x9c, 0x98, 0x70, 0x77, 0x9a, 0x32, 0xa9, 0xc8}};
static const GUID iid_drawing_surface      = {0xa166c300, 0xfad0, 0x4d11, {0x9e, 0x67, 0xe4, 0x33, 0x16, 0x2f, 0xf4, 0x9e}};
static const GUID iid_drawing_surface2     = {0xfad0e88b, 0xe354, 0x44e8, {0x8e, 0x3d, 0xc4, 0x88, 0x0d, 0x5a, 0x21, 0x3f}};
static const GUID iid_drawing_interop      = {0xfd04e6e3, 0xfe0c, 0x4c3c, {0xab, 0x19, 0xa0, 0x76, 0x01, 0xa5, 0x76, 0xee}};
static const GUID iid_surface              = {0x1527540d, 0x42c7, 0x47a6, {0xa4, 0x08, 0x66, 0x8f, 0x79, 0xa9, 0x0d, 0xfb}};
static const GUID iid_surface_brush        = {0xad016d79, 0x1e4c, 0x4c0d, {0x9c, 0x29, 0x83, 0x33, 0x8c, 0x87, 0xc1, 0x62}};
static const GUID iid_surface_brush2       = {0xd27174d5, 0x64f5, 0x4692, {0x9d, 0xc7, 0x71, 0xb6, 0x1d, 0x7e, 0x58, 0x80}};
static const GUID iid_surface_brush3       = {0x550bb289, 0x1fe0, 0x42e5, {0x81, 0x95, 0x1e, 0xef, 0xa8, 0x7f, 0xf0, 0x8e}};
static const GUID iid_controller           = {0x2d75f35a, 0x70a7, 0x4395, {0xba, 0x2d, 0xce, 0xf0, 0xb1, 0x83, 0x99, 0xf9}};
static const GUID iid_compositor2          = {0x735081dc, 0x5e24, 0x45da, {0xa3, 0x8f, 0xe3, 0x2c, 0xc3, 0x49, 0xa9, 0xa0}};
static const GUID iid_mask_brush           = {0x522cf09e, 0xbe6b, 0x4f41, {0xbe, 0x49, 0xf9, 0x22, 0x6d, 0x47, 0x1b, 0x4a}};

struct color { BYTE a, r, g, b; };
struct vector2 { float x, y; };
struct vector3 { float x, y, z; };
struct vector4 { float x, y, z, w; };
struct matrix4 { float m[16]; };

enum kind { COMPOSITOR, COLOR_BRUSH, EFFECT_BRUSH, EFFECT_FACTORY, CONTAINER, SPRITE, COLLECTION, SCALAR_ANIMATION, COLOR_ANIMATION,
            EASING_CUBIC, EASING_LINEAR, BATCH, WINDOW_TARGET, SHARED_TARGET, CAPABILITIES, SOURCE,
            SURFACE_BRUSH, GRAPHICS_DEVICE, DRAWING_SURFACE, SURFACE, CONTROLLER, MASK_BRUSH };

struct thing;

/* one interface of a thing */
struct side
{
    const void *vtbl;
    struct thing *thing;
};

struct face_of_kind
{
    const GUID *iid;
    const void *vtbl;
};

#define MAX_SIDES 7

struct kind_of_thing
{
    const WCHAR *name;
    struct face_of_kind sides[MAX_SIDES];
};

struct thing
{
    struct side sides[MAX_SIDES];
    enum kind kind;
    LONG ref;
    struct thing *compositor;               /* referenced; none for the compositor itself */
    HSTRING comment;

    /* COMPOSITOR */
    IDCompositionDevice2 *device;
    IDispatcherQueue *queue;
    struct list sprites;
    /* COLOR_BRUSH, COLOR_ANIMATION (its end) */
    struct color color;
    /* EFFECT_BRUSH: what fades into what */
    HSTRING names[2];
    struct thing *sources[2];
    UINT source_count;
    /* visuals */
    IUnknown *visual;
    struct thing *parent;                   /* not referenced */
    struct thing *brush;
    struct list entry, children;            /* children are referenced */
    struct list sprite_entry;
    struct vector3 offset, center, scale, rotation_axis, relative_offset;
    struct vector2 size, relative_size, anchor, control[2];
    struct vector4 orientation;
    struct matrix4 matrix;
    float opacity, angle;
    int backface, border, composite;
    BOOL hidden;
    /* COLLECTION: of this container (referenced) */
    struct thing *container;
    /* SCALAR_ANIMATION: its end */
    float value;
    INT64 delay, duration;
    INT32 frames, iterations;
    int iteration_behavior, stop_behavior, color_space;
    /* BATCH */
    struct list handlers;
    BOOL ended;
    /* targets */
    IUnknown *target;
    struct thing *root;
    BOOL topmost;
    /* SOURCE */
    HSTRING name;
    /* SURFACE_BRUSH; its center and offset are in "control", its scale in "size" */
    struct thing *surface;
    struct vector2 align;
    D2D1_MATRIX_3X2_F turn;
    int stretch, interpolation;
    boolean snap;
    /* GRAPHICS_DEVICE */
    IUnknown *rendering;
    IDCompositionSurfaceFactory *factory;
    /* DRAWING_SURFACE (its device is the "container"), SURFACE: what is shown */
    IUnknown *content;
    SIZE pixels;
    int format, alpha;
    BOOL drawn;
};

static CRITICAL_SECTION compositor_cs;
static CRITICAL_SECTION_DEBUG compositor_cs_debug =
{
    0, 0, &compositor_cs,
    { &compositor_cs_debug.ProcessLocksList, &compositor_cs_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": compositor_cs") }
};
static CRITICAL_SECTION compositor_cs = { &compositor_cs_debug, -1, 0, 0, 0, 0 };

static const struct kind_of_thing kinds[];

static struct thing *thing_of(void *iface)
{
    return ((struct side *)iface)->thing;
}

static void thing_use(struct thing *t)
{
    InterlockedIncrement(&t->ref);
}

static void thing_free(struct thing *t);

static void thing_unuse(struct thing *t)
{
    if (t && !InterlockedDecrement(&t->ref))
        thing_free(t);
}

static HRESULT WINAPI side_QueryInterface(void *iface, REFIID iid, void **out)
{
    struct thing *t = thing_of(iface);
    const struct kind_of_thing *k = &kinds[t->kind];
    UINT i;

    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &iid_inspectable) || IsEqualGUID(iid, &IID_IAgileObject))
    {
        thing_use(t);
        *out = &t->sides[0];
        return S_OK;
    }
    for (i = 0; i < MAX_SIDES && k->sides[i].iid; ++i)
    {
        if (!IsEqualGUID(iid, k->sides[i].iid))
            continue;
        thing_use(t);
        *out = &t->sides[i];
        return S_OK;
    }
    WARN("%s has no interface %s.\n", debugstr_w(k->name), debugstr_guid(iid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI side_AddRef(void *iface)
{
    return InterlockedIncrement(&thing_of(iface)->ref);
}

static ULONG WINAPI side_Release(void *iface)
{
    struct thing *t = thing_of(iface);
    ULONG ref = InterlockedDecrement(&t->ref);

    if (!ref)
        thing_free(t);
    return ref;
}

static HRESULT WINAPI side_GetIids(void *iface, ULONG *count, IID **iids)
{
    FIXME("iface %p, count %p, iids %p stub!\n", iface, count, iids);
    return E_NOTIMPL;
}

static HRESULT WINAPI side_GetRuntimeClassName(void *iface, HSTRING *name)
{
    const WCHAR *s = kinds[thing_of(iface)->kind].name;

    return WindowsCreateString(s, wcslen(s), name);
}

static HRESULT WINAPI side_GetTrustLevel(void *iface, TrustLevel *level)
{
    *level = BaseTrust;
    return S_OK;
}

#define UNKNOWN     side_QueryInterface, side_AddRef, side_Release
#define INSPECTABLE UNKNOWN, side_GetIids, side_GetRuntimeClassName, side_GetTrustLevel

/* What is not here says so.  The number counts the arguments in pieces of four bytes (32-bit programs). */
#define NOT_HERE(function, args) \
static HRESULT WINAPI function args \
{ \
    FIXME("%s: " #function " is not implemented.\n", debugstr_w(kinds[thing_of(iface)->kind].name)); \
    return E_NOTIMPL; \
}
#define N1 (void *iface, void *a)
#define N2 (void *iface, void *a, void *b)
#define N3 (void *iface, void *a, void *b, void *c)
#define N5 (void *iface, void *a, void *b, void *c, void *d, void *e)
NOT_HERE(nothing_1, N1)
NOT_HERE(nothing_2, N2)
NOT_HERE(nothing_5, N5)

static struct thing *thing_create(enum kind kind, struct thing *compositor)
{
    const struct kind_of_thing *k = &kinds[kind];
    struct thing *t;
    UINT i;

    if (!(t = calloc(1, sizeof(*t))))
        return NULL;
    t->kind = kind;
    t->ref = 1;
    for (i = 0; i < MAX_SIDES && k->sides[i].iid; ++i)
    {
        t->sides[i].vtbl = k->sides[i].vtbl;
        t->sides[i].thing = t;
    }
    list_init(&t->sprites);
    list_init(&t->children);
    list_init(&t->handlers);
    t->opacity = 1.0f;
    t->scale.x = t->scale.y = t->scale.z = 1.0f;
    t->orientation.w = t->rotation_axis.z = 1.0f;
    t->matrix.m[0] = t->matrix.m[5] = t->matrix.m[10] = t->matrix.m[15] = 1.0f;
    t->iterations = 1;
    t->duration = 2500000;
    if ((t->compositor = compositor))
        thing_use(compositor);
    return t;
}

static HRESULT thing_give(struct thing *t, void **out)
{
    if (!t)
    {
        *out = NULL;
        return E_OUTOFMEMORY;
    }
    TRACE("-> %s %p.\n", debugstr_w(kinds[t->kind].name), &t->sides[0]);
    *out = &t->sides[0];
    return S_OK;
}

/* an object somebody hands in: one of ours of this kind (or one that is as good), else NULL */
static struct thing *known(void *iface, enum kind a, enum kind b)
{
    struct thing *t;

    if (!iface || *(void **)((*(void ***)iface)) != side_QueryInterface)
        return NULL;
    t = thing_of(iface);
    return t->kind == a || t->kind == b ? t : NULL;
}

/* What has been changed is shown at once.  (Windows waits until the thread is done with its message.) */
static void commit(struct thing *t)
{
    struct thing *c = t->compositor ? t->compositor : t;

    if (c->device)
        IDCompositionDevice2_Commit(c->device);
}

/* ---- every object of a compositor ---- */

static HRESULT WINAPI object_get_Compositor(void *iface, void **value)
{
    struct thing *t = thing_of(iface);

    thing_use(t->compositor);
    *value = &t->compositor->sides[0];
    return S_OK;
}

static HRESULT WINAPI object_get_Dispatcher(void *iface, void **value)
{
    *value = NULL;
    return S_OK;
}

static void visual_show(struct thing *v);
static void brush_changed(struct thing *brush);
static void picture_describe(const struct thing *t, struct tree_brush *b);
static const struct thing *brush_picture(const struct thing *brush);

/* An animation is over at once: the property gets the value it ends with. */
static HRESULT WINAPI object_StartAnimation(void *iface, HSTRING name, void *animation)
{
    struct thing *t = thing_of(iface), *a = known(animation, SCALAR_ANIMATION, COLOR_ANIMATION);
    const WCHAR *property = WindowsGetStringRawBuffer(name, NULL);

    TRACE("%p, %s, animation %p.\n", t, debugstr_w(property), animation);

    if (!a)
        return S_OK;
    if (a->kind == COLOR_ANIMATION && t->kind == COLOR_BRUSH && !wcscmp(property, L"Color"))
    {
        t->color = a->color;
        brush_changed(t);
    }
    else if (a->kind == SCALAR_ANIMATION && (t->kind == SPRITE || t->kind == CONTAINER))
    {
        if (!wcscmp(property, L"Opacity"))
            t->opacity = a->value;
        else if (!wcscmp(property, L"Offset.X"))
            t->offset.x = a->value;
        else if (!wcscmp(property, L"Offset.Y"))
            t->offset.y = a->value;
        else if (!wcscmp(property, L"Size.X"))
            t->size.x = a->value;
        else if (!wcscmp(property, L"Size.Y"))
            t->size.y = a->value;
        else
            return S_OK;
        visual_show(t);
    }
    return S_OK;
}

static HRESULT WINAPI object_StopAnimation(void *iface, HSTRING name)
{
    return S_OK;
}

static const void *object_vtbl[] =
{
    INSPECTABLE, object_get_Compositor, object_get_Dispatcher, nothing_1 /* get_Properties */, object_StartAnimation,
    object_StopAnimation,
};

static HRESULT WINAPI object_get_Comment(void *iface, HSTRING *value)
{
    return WindowsDuplicateString(thing_of(iface)->comment, value);
}

static HRESULT WINAPI object_put_Comment(void *iface, HSTRING value)
{
    struct thing *t = thing_of(iface);
    HSTRING copy;
    HRESULT hr;

    if (FAILED(hr = WindowsDuplicateString(value, &copy)))
        return hr;
    WindowsDeleteString(t->comment);
    t->comment = copy;
    return S_OK;
}

static HRESULT WINAPI object_get_ImplicitAnimations(void *iface, void **value)
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI object_put_ImplicitAnimations(void *iface, void *value)
{
    return S_OK;
}

static const void *object2_vtbl[] =
{
    INSPECTABLE, object_get_Comment, object_put_Comment, object_get_ImplicitAnimations, object_put_ImplicitAnimations,
};

/* ---- brushes ---- */

static const void *brush_vtbl[] = { INSPECTABLE };

static HRESULT WINAPI color_brush_get_Color(void *iface, struct color *value)
{
    *value = thing_of(iface)->color;
    return S_OK;
}

static HRESULT WINAPI color_brush_put_Color(void *iface, struct color value)
{
    struct thing *t = thing_of(iface);

    TRACE("%p, %02x%02x%02x%02x.\n", t, value.a, value.r, value.g, value.b);
    t->color = value;
    brush_changed(t);
    return S_OK;
}

static const void *color_brush_vtbl[] = { INSPECTABLE, color_brush_get_Color, color_brush_put_Color };

static HRESULT WINAPI effect_brush_GetSourceParameter(void *iface, HSTRING name, void **result)
{
    struct thing *t = thing_of(iface);
    INT32 order;
    UINT i;

    *result = NULL;
    for (i = 0; i < t->source_count; ++i)
    {
        if (FAILED(WindowsCompareStringOrdinal(t->names[i], name, &order)) || order || !t->sources[i])
            continue;
        thing_use(t->sources[i]);
        *result = &t->sources[i]->sides[0];
    }
    return S_OK;
}

static HRESULT WINAPI effect_brush_SetSourceParameter(void *iface, HSTRING name, void *source)
{
    struct thing *t = thing_of(iface), *s = known(source, COLOR_BRUSH, EFFECT_BRUSH), *old;
    INT32 order;
    UINT i;

    TRACE("%p, %s, %p.\n", t, debugstr_w(WindowsGetStringRawBuffer(name, NULL)), source);
    for (i = 0; i < t->source_count; ++i)
        if (SUCCEEDED(WindowsCompareStringOrdinal(t->names[i], name, &order)) && !order)
            break;
    if (i == ARRAY_SIZE(t->sources))
        return E_INVALIDARG;
    if (i == t->source_count)
    {
        HRESULT hr = WindowsDuplicateString(name, &t->names[i]);

        if (FAILED(hr))
            return hr;
        ++t->source_count;
    }
    if (s)
        thing_use(s);
    old = t->sources[i];
    t->sources[i] = s;
    thing_unuse(old);
    brush_changed(t);
    return S_OK;
}

static const void *effect_brush_vtbl[] = { INSPECTABLE, effect_brush_GetSourceParameter, effect_brush_SetSourceParameter };

static HRESULT WINAPI effect_factory_CreateBrush(void *iface, void **result)
{
    return thing_give(thing_create(EFFECT_BRUSH, thing_of(iface)->compositor), result);
}

static HRESULT WINAPI effect_factory_get_ExtendedError(void *iface, HRESULT *value)
{
    *value = S_OK;
    return S_OK;
}

static HRESULT WINAPI effect_factory_get_LoadStatus(void *iface, int *value)
{
    *value = 0;     /* Success */
    return S_OK;
}

static const void *effect_factory_vtbl[] =
{
    INSPECTABLE, effect_factory_CreateBrush, effect_factory_get_ExtendedError, effect_factory_get_LoadStatus,
};

/* the colour a brush shows; of a fade that is over the one it ends with */
static const struct thing *brush_color(const struct thing *brush)
{
    UINT depth = 0;

    while (brush && (brush->kind == EFFECT_BRUSH || brush->kind == MASK_BRUSH) && depth++ < 8)
    {
        if (brush->kind == MASK_BRUSH)          /* (0285) a colour as a mask does not count */
            brush = brush->sources[0] && brush->sources[0]->kind == SURFACE_BRUSH ? NULL : brush->sources[1];
        else
            brush = brush->source_count ? brush->sources[brush->source_count - 1] : NULL;
    }
    return brush && brush->kind == COLOR_BRUSH ? brush : NULL;
}

/* ---- visuals ---- */

static void visual_show(struct thing *v)
{
    const struct thing *brush;
    D2D1_COLOR_F fill;

    if (!v->visual)
        return;
    tree_visual_place(v->visual, v->offset.x - v->anchor.x * v->size.x, v->offset.y - v->anchor.y * v->size.y, v->size.x, v->size.y,
             v->relative_offset.x, v->relative_offset.y, v->relative_size.x, v->relative_size.y,
            v->opacity, v->hidden);
    if ((brush = brush_color(v->brush)))
    {
        fill.r = brush->color.r / 255.0f;
        fill.g = brush->color.g / 255.0f;
        fill.b = brush->color.b / 255.0f;
        fill.a = brush->color.a / 255.0f;
    }
    tree_visual_fill(v->visual, brush ? &fill : NULL);
    {
        IUnknown *content = NULL;
        struct tree_brush b;

        const struct thing *p, *c;

        EnterCriticalSection(&compositor_cs);
        if ((p = brush_picture(v->brush)) && p->surface && (content = p->surface->content))
        {
            IUnknown_AddRef(content);
            memset(&b, 0, sizeof(b));
            picture_describe(p, &b);
            b.strength = 1.0f;
            if (v->brush->kind == MASK_BRUSH)
            {
                c = brush_color(v->brush->sources[1]);
                if (p != v->brush->sources[0])
                    b.strength = 1.0f;
                else if ((b.tinted = !!c))
                {
                    b.tint.r = c->color.r / 255.0f;
                    b.tint.g = c->color.g / 255.0f;
                    b.tint.b = c->color.b / 255.0f;
                    b.tint.a = c->color.a / 255.0f;
                }
                else
                    FIXME("A picture through a picture is shown as the mask alone.\n");
            }
        }
        LeaveCriticalSection(&compositor_cs);
        tree_visual_picture(v->visual, content, &b);
        if (content)
            IUnknown_Release(content);
    }
    commit(v);
}

/* all that show this brush, or a fade with it */
static void brush_changed(struct thing *brush)
{
    struct thing *c = brush->compositor, *v, *shown[64];
    UINT count = 0, i;

    EnterCriticalSection(&compositor_cs);
    LIST_FOR_EACH_ENTRY(v, &c->sprites, struct thing, sprite_entry)
    {
        const struct thing *b = v->brush;

        if (!b || (b != brush && b->kind != EFFECT_BRUSH && b->kind != MASK_BRUSH) || count == ARRAY_SIZE(shown))
            continue;
        thing_use(v);
        shown[count++] = v;
    }
    LeaveCriticalSection(&compositor_cs);
    for (i = 0; i < count; ++i)
    {
        visual_show(shown[i]);
        thing_unuse(shown[i]);
    }
}

#define VISUAL_VALUE(name, type, field) \
static HRESULT WINAPI visual_get_##name(void *iface, type *value) \
{ \
    *value = thing_of(iface)->field; \
    return S_OK; \
} \
static HRESULT WINAPI visual_put_##name(void *iface, type value) \
{ \
    struct thing *t = thing_of(iface); \
\
    TRACE("%p.\n", t); \
    t->field = value; \
    visual_show(t); \
    return S_OK; \
}
VISUAL_VALUE(AnchorPoint, struct vector2, anchor)
VISUAL_VALUE(BackfaceVisibility, int, backface)
VISUAL_VALUE(BorderMode, int, border)
VISUAL_VALUE(CenterPoint, struct vector3, center)
VISUAL_VALUE(CompositeMode, int, composite)
VISUAL_VALUE(Offset, struct vector3, offset)
VISUAL_VALUE(Orientation, struct vector4, orientation)
VISUAL_VALUE(RotationAngle, float, angle)
VISUAL_VALUE(RotationAxis, struct vector3, rotation_axis)
VISUAL_VALUE(Scale, struct vector3, scale)
VISUAL_VALUE(Size, struct vector2, size)
VISUAL_VALUE(TransformMatrix, struct matrix4, matrix)
VISUAL_VALUE(RelativeOffsetAdjustment, struct vector3, relative_offset)
VISUAL_VALUE(RelativeSizeAdjustment, struct vector2, relative_size)

static HRESULT WINAPI visual_get_Opacity(void *iface, float *value)
{
    *value = thing_of(iface)->opacity;
    return S_OK;
}

static HRESULT WINAPI visual_put_Opacity(void *iface, float value)
{
    struct thing *t = thing_of(iface);

    t->opacity = max(0.0f, min(1.0f, value));
    visual_show(t);
    return S_OK;
}

static HRESULT WINAPI visual_get_Clip(void *iface, void **value)
{
    *value = NULL;
    return S_OK;
}

static HRESULT WINAPI visual_put_Clip(void *iface, void *value)
{
    if (value)
        FIXME("%p: a clip is left out.\n", thing_of(iface));
    return S_OK;
}

static HRESULT WINAPI visual_get_IsVisible(void *iface, boolean *value)
{
    *value = !thing_of(iface)->hidden;
    return S_OK;
}

static HRESULT WINAPI visual_put_IsVisible(void *iface, boolean value)
{
    struct thing *t = thing_of(iface);

    t->hidden = !value;
    visual_show(t);
    return S_OK;
}

static HRESULT WINAPI visual_get_Parent(void *iface, void **value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    *value = NULL;
    if (t->parent)
    {
        thing_use(t->parent);
        *value = &t->parent->sides[3];      /* IContainerVisual */
    }
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT WINAPI visual_get_RotationAngleInDegrees(void *iface, float *value)
{
    *value = thing_of(iface)->angle * (180.0f / 3.14159265f);
    return S_OK;
}

static HRESULT WINAPI visual_put_RotationAngleInDegrees(void *iface, float value)
{
    thing_of(iface)->angle = value * (3.14159265f / 180.0f);
    return S_OK;
}

static const void *visual_vtbl[] =
{
    INSPECTABLE, visual_get_AnchorPoint, visual_put_AnchorPoint, visual_get_BackfaceVisibility, visual_put_BackfaceVisibility,
    visual_get_BorderMode, visual_put_BorderMode, visual_get_CenterPoint, visual_put_CenterPoint, visual_get_Clip, visual_put_Clip,
    visual_get_CompositeMode, visual_put_CompositeMode, visual_get_IsVisible, visual_put_IsVisible, visual_get_Offset,
    visual_put_Offset, visual_get_Opacity, visual_put_Opacity, visual_get_Orientation, visual_put_Orientation, visual_get_Parent,
    visual_get_RotationAngle, visual_put_RotationAngle, visual_get_RotationAngleInDegrees, visual_put_RotationAngleInDegrees,
    visual_get_RotationAxis, visual_put_RotationAxis, visual_get_Scale, visual_put_Scale, visual_get_Size, visual_put_Size,
    visual_get_TransformMatrix, visual_put_TransformMatrix,
};

static HRESULT WINAPI visual_get_ParentForTransform(void *iface, void **value)
{
    *value = NULL;
    return S_OK;
}

static const void *visual2_vtbl[] =
{
    INSPECTABLE, visual_get_ParentForTransform, nothing_1 /* put_ParentForTransform */, visual_get_RelativeOffsetAdjustment,
    visual_put_RelativeOffsetAdjustment, visual_get_RelativeSizeAdjustment, visual_put_RelativeSizeAdjustment,
};

static HRESULT WINAPI container_get_Children(void *iface, void **value)
{
    struct thing *t = thing_of(iface), *c = thing_create(COLLECTION, t->compositor);

    if (c)
        thing_use(c->container = t);
    return thing_give(c, value);
}

static const void *container_vtbl[] = { INSPECTABLE, container_get_Children };

static HRESULT WINAPI sprite_get_Brush(void *iface, void **value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    *value = NULL;
    if (t->brush)
    {
        thing_use(t->brush);
        *value = &t->brush->sides[1];       /* ICompositionBrush */
    }
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT WINAPI sprite_put_Brush(void *iface, void *value)
{
    struct thing *t = thing_of(iface), *brush = known(value, COLOR_BRUSH, EFFECT_BRUSH), *old;

    if (!brush)
        brush = known(value, SURFACE_BRUSH, MASK_BRUSH);

    TRACE("%p, brush %p.\n", t, value);
    if (value && !brush)
        FIXME("Brush %p is not ours.\n", value);
    EnterCriticalSection(&compositor_cs);
    if (brush)
        thing_use(brush);
    old = t->brush;
    t->brush = brush;
    LeaveCriticalSection(&compositor_cs);
    thing_unuse(old);
    visual_show(t);
    return S_OK;
}

static const void *sprite_vtbl[] = { INSPECTABLE, sprite_get_Brush, sprite_put_Brush };

static HRESULT visual_make(enum kind kind, struct thing *compositor, void **out)
{
    struct thing *t = thing_create(kind, compositor);
    HRESULT hr;

    *out = NULL;
    if (!t)
        return E_OUTOFMEMORY;
    if (FAILED(hr = tree_visual_create(&t->visual)))
    {
        thing_unuse(t);
        return hr;
    }
    EnterCriticalSection(&compositor_cs);
    list_add_tail(&compositor->sprites, &t->sprite_entry);
    LeaveCriticalSection(&compositor_cs);
    return thing_give(t, out);
}

/* cs held */
static void visual_detach(struct thing *v)
{
    if (!v->parent)
        return;
    tree_visual_remove(v->parent->visual, v->visual);
    list_remove(&v->entry);
    v->parent = NULL;
}

static HRESULT WINAPI collection_get_Count(void *iface, INT32 *value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    *value = list_count(&t->container->children);
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT collection_insert(struct thing *collection, void *child, void *sibling, BOOL above)
{
    struct thing *c = known(child, SPRITE, CONTAINER), *s = known(sibling, SPRITE, CONTAINER), *parent = collection->container, *p;
    HRESULT hr = S_OK;

    TRACE("%p, child %p, sibling %p, above %d.\n", parent, child, sibling, above);
    if (!c || (sibling && (!s || s->parent != parent)))
        return E_INVALIDARG;
    EnterCriticalSection(&compositor_cs);
    for (p = parent; p && p != c; p = p->parent) ;
    if (p || c->parent)
        hr = E_INVALIDARG;
    else if (SUCCEEDED(hr = tree_visual_add(parent->visual, c->visual, s ? s->visual : NULL, above)))
    {
        /* the list goes from the bottom to the top */
        if (s && above)
            list_add_after(&s->entry, &c->entry);
        else if (s)
            list_add_before(&s->entry, &c->entry);
        else if (above)
            list_add_tail(&parent->children, &c->entry);
        else
            list_add_head(&parent->children, &c->entry);
        c->parent = parent;
        thing_use(c);
    }
    LeaveCriticalSection(&compositor_cs);
    if (SUCCEEDED(hr))
        commit(parent);
    return hr;
}

static HRESULT WINAPI collection_InsertAbove(void *iface, void *child, void *sibling)
{
    return collection_insert(thing_of(iface), child, sibling, TRUE);
}

static HRESULT WINAPI collection_InsertAtBottom(void *iface, void *child)
{
    return collection_insert(thing_of(iface), child, NULL, FALSE);
}

static HRESULT WINAPI collection_InsertAtTop(void *iface, void *child)
{
    return collection_insert(thing_of(iface), child, NULL, TRUE);
}

static HRESULT WINAPI collection_InsertBelow(void *iface, void *child, void *sibling)
{
    return collection_insert(thing_of(iface), child, sibling, FALSE);
}

static HRESULT WINAPI collection_Remove(void *iface, void *child)
{
    struct thing *t = thing_of(iface)->container, *c = known(child, SPRITE, CONTAINER);
    BOOL found;

    if (!c)
        return E_INVALIDARG;
    EnterCriticalSection(&compositor_cs);
    if ((found = c->parent == t))
        visual_detach(c);
    LeaveCriticalSection(&compositor_cs);
    if (!found)
        return E_INVALIDARG;
    thing_unuse(c);
    commit(t);
    return S_OK;
}

static HRESULT WINAPI collection_RemoveAll(void *iface)
{
    struct thing *t = thing_of(iface)->container, *c;

    for (;;)
    {
        EnterCriticalSection(&compositor_cs);
        c = list_empty(&t->children) ? NULL : LIST_ENTRY(list_head(&t->children), struct thing, entry);
        if (c)
            visual_detach(c);
        LeaveCriticalSection(&compositor_cs);
        if (!c)
            break;
        thing_unuse(c);
    }
    commit(t);
    return S_OK;
}

static const void *collection_vtbl[] =
{
    INSPECTABLE, collection_get_Count, collection_InsertAbove, collection_InsertAtBottom, collection_InsertAtTop,
    collection_InsertBelow, collection_Remove, collection_RemoveAll,
};

/* ---- animations: only how they end counts ---- */

static HRESULT WINAPI animation_ClearAllParameters(void *iface) { return S_OK; }
static HRESULT WINAPI animation_ClearParameter(void *iface, HSTRING key) { return S_OK; }
static HRESULT WINAPI animation_SetColorParameter(void *iface, HSTRING key, struct color v) { return S_OK; }
static HRESULT WINAPI animation_SetMatrix3x2Parameter(void *iface, HSTRING key, D2D1_MATRIX_3X2_F v) { return S_OK; }
static HRESULT WINAPI animation_SetMatrix4x4Parameter(void *iface, HSTRING key, struct matrix4 v) { return S_OK; }
static HRESULT WINAPI animation_SetQuaternionParameter(void *iface, HSTRING key, struct vector4 v) { return S_OK; }
static HRESULT WINAPI animation_SetReferenceParameter(void *iface, HSTRING key, void *v) { return S_OK; }
static HRESULT WINAPI animation_SetScalarParameter(void *iface, HSTRING key, float v) { return S_OK; }
static HRESULT WINAPI animation_SetVector2Parameter(void *iface, HSTRING key, struct vector2 v) { return S_OK; }
static HRESULT WINAPI animation_SetVector3Parameter(void *iface, HSTRING key, struct vector3 v) { return S_OK; }

static const void *animation_vtbl[] =
{
    INSPECTABLE, animation_ClearAllParameters, animation_ClearParameter, animation_SetColorParameter, animation_SetMatrix3x2Parameter,
    animation_SetMatrix4x4Parameter, animation_SetQuaternionParameter, animation_SetReferenceParameter, animation_SetScalarParameter,
    animation_SetVector2Parameter, animation_SetVector3Parameter, animation_SetQuaternionParameter /* SetVector4Parameter */,
};

static const void *animation_base_vtbl[] = { INSPECTABLE };

#define ANIMATION_VALUE(name, type, field) \
static HRESULT WINAPI animation_get_##name(void *iface, type *value) \
{ \
    *value = thing_of(iface)->field; \
    return S_OK; \
} \
static HRESULT WINAPI animation_put_##name(void *iface, type value) \
{ \
    thing_of(iface)->field = value; \
    return S_OK; \
}
ANIMATION_VALUE(DelayTime, INT64, delay)
ANIMATION_VALUE(Duration, INT64, duration)
ANIMATION_VALUE(IterationBehavior, int, iteration_behavior)
ANIMATION_VALUE(IterationCount, INT32, iterations)
ANIMATION_VALUE(StopBehavior, int, stop_behavior)
ANIMATION_VALUE(InterpolationColorSpace, int, color_space)

static HRESULT WINAPI animation_get_KeyFrameCount(void *iface, INT32 *value)
{
    *value = thing_of(iface)->frames;
    return S_OK;
}

static HRESULT WINAPI animation_InsertExpressionKeyFrame(void *iface, float key, HSTRING expression)
{
    ++thing_of(iface)->frames;
    return S_OK;
}

static HRESULT WINAPI animation_InsertExpressionKeyFrameWithEasingFunction(void *iface, float key, HSTRING expression, void *easing)
{
    ++thing_of(iface)->frames;
    return S_OK;
}

static const void *key_frames_vtbl[] =
{
    INSPECTABLE, animation_get_DelayTime, animation_put_DelayTime, animation_get_Duration, animation_put_Duration,
    animation_get_IterationBehavior, animation_put_IterationBehavior, animation_get_IterationCount, animation_put_IterationCount,
    animation_get_KeyFrameCount, animation_get_StopBehavior, animation_put_StopBehavior, animation_InsertExpressionKeyFrame,
    animation_InsertExpressionKeyFrameWithEasingFunction,
};

static HRESULT WINAPI scalar_animation_InsertKeyFrameWithEasingFunction(void *iface, float key, float value, void *easing)
{
    struct thing *t = thing_of(iface);

    TRACE("%p, %.3f: %.3f.\n", t, key, value);
    if (key < 0.0f || key > 1.0f)
        return E_INVALIDARG;
    ++t->frames;
    if (key >= t->control[0].x)
    {
        t->control[0].x = key;
        t->value = value;
    }
    return S_OK;
}

static HRESULT WINAPI scalar_animation_InsertKeyFrame(void *iface, float key, float value)
{
    return scalar_animation_InsertKeyFrameWithEasingFunction(iface, key, value, NULL);
}

static const void *scalar_animation_vtbl[] =
{
    INSPECTABLE, scalar_animation_InsertKeyFrame, scalar_animation_InsertKeyFrameWithEasingFunction,
};

static HRESULT WINAPI color_animation_InsertKeyFrameWithEasingFunction(void *iface, float key, struct color value, void *easing)
{
    struct thing *t = thing_of(iface);

    if (key < 0.0f || key > 1.0f)
        return E_INVALIDARG;
    ++t->frames;
    if (key >= t->control[0].x)
    {
        t->control[0].x = key;
        t->color = value;
    }
    return S_OK;
}

static HRESULT WINAPI color_animation_InsertKeyFrame(void *iface, float key, struct color value)
{
    return color_animation_InsertKeyFrameWithEasingFunction(iface, key, value, NULL);
}

static const void *color_animation_vtbl[] =
{
    INSPECTABLE, animation_get_InterpolationColorSpace, animation_put_InterpolationColorSpace, color_animation_InsertKeyFrame,
    color_animation_InsertKeyFrameWithEasingFunction,
};

static const void *easing_vtbl[] = { INSPECTABLE };

static HRESULT WINAPI easing_cubic_get_ControlPoint1(void *iface, struct vector2 *value)
{
    *value = thing_of(iface)->control[0];
    return S_OK;
}

static HRESULT WINAPI easing_cubic_get_ControlPoint2(void *iface, struct vector2 *value)
{
    *value = thing_of(iface)->control[1];
    return S_OK;
}

static const void *easing_cubic_vtbl[] = { INSPECTABLE, easing_cubic_get_ControlPoint1, easing_cubic_get_ControlPoint2 };

/* ---- batches: tell when the animations made in them are over ---- */

struct delegate
{
    const struct
    {
        HRESULT (WINAPI *QueryInterface)(struct delegate *, REFIID, void **);
        ULONG (WINAPI *AddRef)(struct delegate *);
        ULONG (WINAPI *Release)(struct delegate *);
        HRESULT (WINAPI *Invoke)(struct delegate *, void *sender, void *args);
    } *vtbl;
};

struct batch_handler
{
    struct list entry;
    INT64 token;
    struct delegate *delegate;
};

static void batch_completed(struct thing *batch)
{
    struct delegate *delegates[8];
    struct batch_handler *h;
    UINT count = 0, i;

    EnterCriticalSection(&compositor_cs);
    LIST_FOR_EACH_ENTRY(h, &batch->handlers, struct batch_handler, entry)
    {
        if (count == ARRAY_SIZE(delegates))
            break;
        h->delegate->vtbl->AddRef(h->delegate);
        delegates[count++] = h->delegate;
    }
    LeaveCriticalSection(&compositor_cs);
    for (i = 0; i < count; ++i)
    {
        delegates[i]->vtbl->Invoke(delegates[i], &batch->sides[0], NULL);
        delegates[i]->vtbl->Release(delegates[i]);
    }
}

/* work for the compositor's thread */
struct batch_work
{
    IDispatcherQueueHandler IDispatcherQueueHandler_iface;
    LONG ref;
    struct thing *batch;
};

static HRESULT WINAPI batch_work_QueryInterface(IDispatcherQueueHandler *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IAgileObject) || IsEqualGUID(iid, &iid_queue_handler))
    {
        IDispatcherQueueHandler_AddRef(iface);
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI batch_work_AddRef(IDispatcherQueueHandler *iface)
{
    return InterlockedIncrement(&CONTAINING_RECORD(iface, struct batch_work, IDispatcherQueueHandler_iface)->ref);
}

static ULONG WINAPI batch_work_Release(IDispatcherQueueHandler *iface)
{
    struct batch_work *w = CONTAINING_RECORD(iface, struct batch_work, IDispatcherQueueHandler_iface);
    ULONG ref = InterlockedDecrement(&w->ref);

    if (!ref)
    {
        thing_unuse(w->batch);
        free(w);
    }
    return ref;
}

static HRESULT WINAPI batch_work_Invoke(IDispatcherQueueHandler *iface)
{
    batch_completed(CONTAINING_RECORD(iface, struct batch_work, IDispatcherQueueHandler_iface)->batch);
    return S_OK;
}

static const IDispatcherQueueHandlerVtbl batch_work_vtbl =
{
    batch_work_QueryInterface, batch_work_AddRef, batch_work_Release, batch_work_Invoke,
};

static HRESULT WINAPI batch_get_IsActive(void *iface, boolean *value)
{
    *value = !thing_of(iface)->ended;
    return S_OK;
}

static HRESULT WINAPI batch_get_IsEnded(void *iface, boolean *value)
{
    *value = thing_of(iface)->ended;
    return S_OK;
}

static HRESULT WINAPI batch_End(void *iface)
{
    struct thing *t = thing_of(iface);
    IDispatcherQueue *queue = t->compositor->queue;
    struct batch_work *w;
    boolean done = FALSE;

    TRACE("%p.\n", t);
    if (InterlockedExchange((LONG *)&t->ended, TRUE))
        return S_OK;
    if (queue && (w = calloc(1, sizeof(*w))))
    {
        w->IDispatcherQueueHandler_iface.lpVtbl = &batch_work_vtbl;
        w->ref = 1;
        thing_use(w->batch = t);
        IDispatcherQueue_TryEnqueue(queue, &w->IDispatcherQueueHandler_iface, &done);
        IDispatcherQueueHandler_Release(&w->IDispatcherQueueHandler_iface);
    }
    if (!done)
        batch_completed(t);
    return S_OK;
}

static HRESULT WINAPI batch_Resume(void *iface)
{
    return S_OK;
}

static HRESULT WINAPI batch_add_Completed(void *iface, struct delegate *handler, EventRegistrationToken *token)
{
    struct thing *t = thing_of(iface);
    struct batch_handler *h;
    static LONG last;

    if (!handler || !token)
        return E_POINTER;
    if (!(h = calloc(1, sizeof(*h))))
        return E_OUTOFMEMORY;
    handler->vtbl->AddRef(handler);
    h->delegate = handler;
    h->token = token->value = InterlockedIncrement(&last);
    EnterCriticalSection(&compositor_cs);
    list_add_tail(&t->handlers, &h->entry);
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT WINAPI batch_remove_Completed(void *iface, EventRegistrationToken token)
{
    struct thing *t = thing_of(iface);
    struct batch_handler *h, *found = NULL;

    EnterCriticalSection(&compositor_cs);
    LIST_FOR_EACH_ENTRY(h, &t->handlers, struct batch_handler, entry)
    {
        if (h->token != token.value)
            continue;
        found = h;
        list_remove(&h->entry);
        break;
    }
    LeaveCriticalSection(&compositor_cs);
    if (found)
    {
        found->delegate->vtbl->Release(found->delegate);
        free(found);
    }
    return S_OK;
}

static const void *batch_vtbl[] =
{
    INSPECTABLE, batch_get_IsActive, batch_get_IsEnded, batch_End, batch_Resume, batch_Resume /* Suspend */, batch_add_Completed,
    batch_remove_Completed,
};

/* ---- targets ---- */

static HRESULT WINAPI target_get_Root(void *iface, void **value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    *value = NULL;
    if (t->root)
    {
        thing_use(t->root);
        *value = &t->root->sides[1];        /* IVisual */
    }
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT WINAPI target_put_Root(void *iface, void *value)
{
    struct thing *t = thing_of(iface), *root = known(value, SPRITE, CONTAINER), *old;
    HRESULT hr;

    TRACE("%p, root %p.\n", t, value);
    if (value && !root)
        return E_INVALIDARG;
    if (FAILED(hr = IDCompositionTarget_SetRoot((IDCompositionTarget *)t->target, root ? (IDCompositionVisual *)root->visual : NULL)))
        return hr;
    EnterCriticalSection(&compositor_cs);
    if (root)
        thing_use(root);
    old = t->root;
    t->root = root;
    LeaveCriticalSection(&compositor_cs);
    thing_unuse(old);
    commit(t);
    return S_OK;
}

static const void *target_vtbl[] = { INSPECTABLE, target_get_Root, target_put_Root };
static const void *shared_target_vtbl[] = { UNKNOWN, target_get_Root, target_put_Root };

static HRESULT WINAPI window_target_get_IsTopmost(void *iface, boolean *value)
{
    *value = thing_of(iface)->topmost;
    return S_OK;
}

static const void *window_target_vtbl[] = { INSPECTABLE, window_target_get_IsTopmost };

static HRESULT WINAPI closable_Close(void *iface)
{
    struct thing *t = thing_of(iface);

    TRACE("%p.\n", t);
    if (t->kind == WINDOW_TARGET)
        target_put_Root(&t->sides[0], NULL);
    return S_OK;
}

static const void *closable_vtbl[] = { INSPECTABLE, closable_Close };

/* ---- MyOS (0285): pictures: a graphics device, surfaces to draw into, brushes that show them (measured on Windows 11: build/apptest/apps/compopic.cpp) ---- */

/* the brush with the picture: this one, or what a mask brush has as its mask (else its source) */
static const struct thing *brush_picture(const struct thing *brush)
{
    if (brush && brush->kind == MASK_BRUSH)
        brush = brush->sources[0] && brush->sources[0]->kind == SURFACE_BRUSH ? brush->sources[0] : brush->sources[1];
    return brush && brush->kind == SURFACE_BRUSH ? brush : NULL;
}

/* all sprites whose brush shows this surface */
static void surface_changed(struct thing *surface)
{
    struct thing *c = surface->compositor, *v, *shown[64];
    UINT count = 0, i;

    EnterCriticalSection(&compositor_cs);
    LIST_FOR_EACH_ENTRY(v, &c->sprites, struct thing, sprite_entry)
    {
        const struct thing *b = brush_picture(v->brush);

        if (!b || b->surface != surface || count == ARRAY_SIZE(shown))
            continue;
        thing_use(v);
        shown[count++] = v;
    }
    LeaveCriticalSection(&compositor_cs);
    for (i = 0; i < count; ++i)
    {
        visual_show(shown[i]);
        thing_unuse(shown[i]);
    }
}

static HRESULT surface_make_content(struct thing *t)
{
    IDCompositionSurface *content = NULL;
    struct thing *device = t->container;
    IUnknown *old;
    HRESULT hr;

    if (t->pixels.cx > 0 && t->pixels.cy > 0 && FAILED(hr = IDCompositionSurfaceFactory_CreateSurface(device->factory, t->pixels.cx,
            t->pixels.cy, t->format, t->alpha, &content)))
        return hr;
    EnterCriticalSection(&compositor_cs);
    old = t->content;
    t->content = (IUnknown *)content;
    t->drawn = FALSE;
    LeaveCriticalSection(&compositor_cs);
    if (old)
        IUnknown_Release(old);
    return S_OK;
}

static HRESULT WINAPI graphics_CreateDrawingSurface2(void *iface, SIZE size, int format, int alpha, void **result)
{
    struct thing *device = thing_of(iface), *t;
    HRESULT hr;

    TRACE("%p, %ld x %ld, format %d, alpha %d.\n", device, size.cx, size.cy, format, alpha);
    *result = NULL;
    if (size.cx < 0 || size.cy < 0 || alpha == DXGI_ALPHA_MODE_STRAIGHT)
        return E_INVALIDARG;
    if (!(t = thing_create(DRAWING_SURFACE, device->compositor)))
        return E_OUTOFMEMORY;
    thing_use(t->container = device);
    t->pixels = size;
    t->format = format;
    t->alpha = alpha;
    if (FAILED(hr = surface_make_content(t)))
    {
        thing_unuse(t);
        return hr;
    }
    return thing_give(t, result);
}

static HRESULT WINAPI graphics_CreateDrawingSurface(void *iface, struct vector2 size, int format, int alpha, void **result)
{
    SIZE pixels = {floorf(size.x + 0.5f), floorf(size.y + 0.5f)};

    return graphics_CreateDrawingSurface2(iface, pixels, format, alpha, result);
}

static HRESULT WINAPI graphics_add_RenderingDeviceReplaced(void *iface, void *handler, EventRegistrationToken *token)
{
    token->value = 1;                       /* it is replaced by the program alone, and that knows */
    return S_OK;
}

static HRESULT WINAPI graphics_remove_RenderingDeviceReplaced(void *iface, EventRegistrationToken token)
{
    return S_OK;
}

static const void *graphics_vtbl[] =
{
    INSPECTABLE, graphics_CreateDrawingSurface, graphics_add_RenderingDeviceReplaced, graphics_remove_RenderingDeviceReplaced,
};

/* a virtual one takes the memory for all of it here */
static const void *graphics2_vtbl[] = { INSPECTABLE, graphics_CreateDrawingSurface2, graphics_CreateDrawingSurface2 };

static HRESULT WINAPI graphics_CreateMipmapSurface(void *iface, SIZE size, int format, int alpha, void **result)
{
    FIXME("%ld x %ld: no surfaces of several sizes.\n", size.cx, size.cy);
    *result = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI graphics_Trim(void *iface)
{
    return S_OK;
}

static const void *graphics3_vtbl[] = { INSPECTABLE, graphics_CreateMipmapSurface, graphics_Trim };

static HRESULT WINAPI graphics_GetRenderingDevice(void *iface, IUnknown **value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    IUnknown_AddRef(*value = t->rendering);
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT graphics_set_device(struct thing *t, IUnknown *device)
{
    static const GUID *const kinds_of_device[] = {&IID_ID2D1Device, &IID_IDXGIDevice};
    IDCompositionSurfaceFactory *factory = NULL, *old_factory;
    IUnknown *known = NULL, *old;
    HRESULT hr;
    UINT i;

    for (i = 0; device && !known && i < ARRAY_SIZE(kinds_of_device); ++i)
        IUnknown_QueryInterface(device, kinds_of_device[i], (void **)&known);
    if (!known)
        return E_INVALIDARG;
    hr = IDCompositionDevice2_CreateSurfaceFactory(t->compositor->device, known, &factory);
    IUnknown_Release(known);
    if (FAILED(hr))
        return hr;
    EnterCriticalSection(&compositor_cs);
    old = t->rendering;
    old_factory = t->factory;
    IUnknown_AddRef(t->rendering = device);
    t->factory = factory;
    LeaveCriticalSection(&compositor_cs);
    if (old)
        IUnknown_Release(old);
    if (old_factory)
        IDCompositionSurfaceFactory_Release(old_factory);
    return S_OK;
}

static HRESULT WINAPI graphics_SetRenderingDevice(void *iface, IUnknown *device)
{
    TRACE("%p, device %p.\n", thing_of(iface), device);
    return graphics_set_device(thing_of(iface), device);
}

static const void *graphics_interop_vtbl[] = { UNKNOWN, graphics_GetRenderingDevice, graphics_SetRenderingDevice };

static HRESULT WINAPI drawing_get_AlphaMode(void *iface, int *value)
{
    *value = thing_of(iface)->alpha;
    return S_OK;
}

static HRESULT WINAPI drawing_get_PixelFormat(void *iface, int *value)
{
    *value = thing_of(iface)->format;
    return S_OK;
}

static HRESULT WINAPI drawing_get_Size(void *iface, struct vector2 *value)
{
    struct thing *t = thing_of(iface);

    value->x = t->pixels.cx;
    value->y = t->pixels.cy;
    return S_OK;
}

static const void *drawing_vtbl[] = { INSPECTABLE, drawing_get_AlphaMode, drawing_get_PixelFormat, drawing_get_Size };

static HRESULT WINAPI drawing_get_SizeInt32(void *iface, SIZE *value)
{
    *value = thing_of(iface)->pixels;
    return S_OK;
}

static HRESULT WINAPI drawing_Resize(void *iface, SIZE size)
{
    struct thing *t = thing_of(iface);
    SIZE before = t->pixels;
    HRESULT hr;

    TRACE("%p, %ld x %ld.\n", t, size.cx, size.cy);
    if (size.cx < 0 || size.cy < 0)
        return E_INVALIDARG;
    if (size.cx == before.cx && size.cy == before.cy)
        return S_OK;
    t->pixels = size;
    if (FAILED(hr = surface_make_content(t)))
        t->pixels = before;
    else
        surface_changed(t);
    return hr;
}

static HRESULT WINAPI drawing_Scroll(void *iface, POINT offset)
{
    FIXME("%p, %ld %ld.\n", thing_of(iface), offset.x, offset.y);
    return E_NOTIMPL;
}

static HRESULT WINAPI drawing_ScrollRect(void *iface, POINT offset, RECT rect)
{
    FIXME("%p, %ld %ld.\n", thing_of(iface), offset.x, offset.y);
    return E_NOTIMPL;
}

static HRESULT WINAPI drawing_ScrollRectWithClip(void *iface, POINT offset, RECT clip, RECT rect)
{
    FIXME("%p, %ld %ld.\n", thing_of(iface), offset.x, offset.y);
    return E_NOTIMPL;
}

static const void *drawing2_vtbl[] =
{
    INSPECTABLE, drawing_get_SizeInt32, drawing_Resize, drawing_Scroll, drawing_ScrollRect, drawing_ScrollRect, drawing_ScrollRectWithClip,
};

static const void *surface_vtbl[] = { INSPECTABLE };

/* COR_E_INVALIDOPERATION: what this layer says instead of DirectComposition's own errors about the order */
#define WRONG_ORDER ((HRESULT)0x80131509)
static HRESULT drawing_result(HRESULT hr)
{
    return hr == DCOMPOSITION_ERROR_SURFACE_NOT_BEING_RENDERED || hr == DCOMPOSITION_ERROR_SURFACE_BEING_RENDERED ? WRONG_ORDER : hr;
}

static HRESULT WINAPI drawing_BeginDraw(void *iface, const RECT *rect, REFIID iid, void **out, POINT *offset)
{
    struct thing *t = thing_of(iface);

    TRACE("%p, %s, %s.\n", t, wine_dbgstr_rect(rect), debugstr_guid(iid));
    *out = NULL;
    if (!t->content)
        return E_INVALIDARG;
    if (!t->drawn && rect && (rect->left > 0 || rect->top > 0 || rect->right < t->pixels.cx || rect->bottom < t->pixels.cy))
        return E_INVALIDARG;                /* nothing is in it yet: all of it has to be drawn first */
    t->drawn = TRUE;
    return drawing_result(IDCompositionSurface_BeginDraw((IDCompositionSurface *)t->content, rect, iid, out, offset));
}

static HRESULT WINAPI drawing_EndDraw(void *iface)
{
    struct thing *t = thing_of(iface);
    HRESULT hr;

    if (!t->content)
        return WRONG_ORDER;
    if (SUCCEEDED(hr = drawing_result(IDCompositionSurface_EndDraw((IDCompositionSurface *)t->content))))
        commit(t);
    return hr;
}

static HRESULT WINAPI drawing_ResumeDraw(void *iface)
{
    struct thing *t = thing_of(iface);

    return t->content ? drawing_result(IDCompositionSurface_ResumeDraw((IDCompositionSurface *)t->content)) : WRONG_ORDER;
}

static HRESULT WINAPI drawing_SuspendDraw(void *iface)
{
    struct thing *t = thing_of(iface);

    return t->content ? drawing_result(IDCompositionSurface_SuspendDraw((IDCompositionSurface *)t->content)) : WRONG_ORDER;
}

static HRESULT WINAPI drawing_ScrollPart(void *iface, const RECT *scroll, const RECT *clip, int x, int y)
{
    struct thing *t = thing_of(iface);

    return t->content ? drawing_result(IDCompositionSurface_Scroll((IDCompositionSurface *)t->content, scroll, clip, x, y)) : E_INVALIDARG;
}

static const void *drawing_interop_vtbl[] =
{
    UNKNOWN, drawing_BeginDraw, drawing_EndDraw, drawing_Resize, drawing_ScrollPart, drawing_ResumeDraw, drawing_SuspendDraw,
};

/* the brush */

#define PICTURE_VALUE(name, type, field) \
static HRESULT WINAPI picture_get_##name(void *iface, type *value) \
{ \
    *value = thing_of(iface)->field; \
    return S_OK; \
} \
static HRESULT WINAPI picture_put_##name(void *iface, type value) \
{ \
    struct thing *t = thing_of(iface); \
    if (memcmp(&t->field, &value, sizeof(value))) \
    { \
        t->field = value; \
        brush_changed(t); \
    } \
    return S_OK; \
}
PICTURE_VALUE(BitmapInterpolationMode, int, interpolation)
PICTURE_VALUE(HorizontalAlignmentRatio, float, align.x)
PICTURE_VALUE(Stretch, int, stretch)
PICTURE_VALUE(VerticalAlignmentRatio, float, align.y)
PICTURE_VALUE(AnchorPoint, struct vector2, anchor)
PICTURE_VALUE(CenterPoint, struct vector2, control[0])
PICTURE_VALUE(Offset, struct vector2, control[1])
PICTURE_VALUE(RotationAngle, float, angle)
PICTURE_VALUE(Scale, struct vector2, size)
PICTURE_VALUE(TransformMatrix, D2D1_MATRIX_3X2_F, turn)
PICTURE_VALUE(SnapToPixels, boolean, snap)

static HRESULT WINAPI picture_get_RotationAngleInDegrees(void *iface, float *value)
{
    *value = thing_of(iface)->angle * 180.0f / M_PI;
    return S_OK;
}

static HRESULT WINAPI picture_put_RotationAngleInDegrees(void *iface, float value)
{
    return picture_put_RotationAngle(iface, value * M_PI / 180.0f);
}

static HRESULT WINAPI picture_get_Surface(void *iface, void **value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    *value = NULL;
    if (t->surface)
    {
        thing_use(t->surface);
        *value = &t->surface->sides[t->surface->kind == DRAWING_SURFACE ? 1 : 0];       /* ICompositionSurface */
    }
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT WINAPI picture_put_Surface(void *iface, void *value)
{
    struct thing *t = thing_of(iface), *surface = known(value, DRAWING_SURFACE, SURFACE), *old;

    TRACE("%p, surface %p.\n", t, value);
    if (value && !surface)
        FIXME("Surface %p is not ours.\n", value);
    EnterCriticalSection(&compositor_cs);
    if (surface)
        thing_use(surface);
    old = t->surface;
    t->surface = surface;
    LeaveCriticalSection(&compositor_cs);
    thing_unuse(old);
    brush_changed(t);
    return S_OK;
}

static const void *picture_brush_vtbl[] =
{
    INSPECTABLE, picture_get_BitmapInterpolationMode, picture_put_BitmapInterpolationMode, picture_get_HorizontalAlignmentRatio,
    picture_put_HorizontalAlignmentRatio, picture_get_Stretch, picture_put_Stretch, picture_get_Surface, picture_put_Surface,
    picture_get_VerticalAlignmentRatio, picture_put_VerticalAlignmentRatio,
};

static const void *picture_brush2_vtbl[] =
{
    INSPECTABLE, picture_get_AnchorPoint, picture_put_AnchorPoint, picture_get_CenterPoint, picture_put_CenterPoint, picture_get_Offset,
    picture_put_Offset, picture_get_RotationAngle, picture_put_RotationAngle, picture_get_RotationAngleInDegrees,
    picture_put_RotationAngleInDegrees, picture_get_Scale, picture_put_Scale, picture_get_TransformMatrix, picture_put_TransformMatrix,
};

static const void *picture_brush3_vtbl[] = { INSPECTABLE, picture_get_SnapToPixels, picture_put_SnapToPixels };

/* what the tree needs to know of a brush: around the center scaled and turned, then the matrix, then moved */
static void picture_describe(const struct thing *t, struct tree_brush *b)
{
    float c = cosf(t->angle), s = sinf(t->angle), x = t->control[0].x, y = t->control[0].y;
    const D2D1_MATRIX_3X2_F *o = &t->turn;
    D2D1_MATRIX_3X2_F m;

    m._11 = t->size.x * c;
    m._12 = t->size.x * s;
    m._21 = -t->size.y * s;
    m._22 = t->size.y * c;
    m._31 = x - x * m._11 - y * m._21;
    m._32 = y - x * m._12 - y * m._22;
    b->matrix._11 = m._11 * o->_11 + m._12 * o->_21;
    b->matrix._12 = m._11 * o->_12 + m._12 * o->_22;
    b->matrix._21 = m._21 * o->_11 + m._22 * o->_21;
    b->matrix._22 = m._21 * o->_12 + m._22 * o->_22;
    b->matrix._31 = m._31 * o->_11 + m._32 * o->_21 + o->_31 + t->control[1].x;
    b->matrix._32 = m._31 * o->_12 + m._32 * o->_22 + o->_32 + t->control[1].y;
    if (t->surface)
    {
        b->matrix._31 -= t->anchor.x * t->surface->pixels.cx;
        b->matrix._32 -= t->anchor.y * t->surface->pixels.cy;
    }
    b->stretch = t->stretch;
    b->align[0] = t->align.x;
    b->align[1] = t->align.y;
    b->interpolation = t->interpolation;
}

static HRESULT WINAPI compositor_CreateSurfaceBrushWithSurface(void *iface, void *surface, void **result)
{
    struct thing *t = thing_create(SURFACE_BRUSH, thing_of(iface));

    if (!t)
        return E_OUTOFMEMORY;
    t->interpolation = 1;                   /* Linear */
    t->stretch = 2;                         /* Uniform */
    t->align.x = t->align.y = 0.5f;
    t->size.x = t->size.y = 1.0f;
    t->turn._11 = t->turn._22 = 1.0f;
    if (surface)
        picture_put_Surface(&t->sides[2], surface);
    *result = &t->sides[2];                 /* ICompositionSurfaceBrush */
    return S_OK;
}

static HRESULT WINAPI compositor_CreateSurfaceBrush(void *iface, void **result)
{
    return compositor_CreateSurfaceBrushWithSurface(iface, NULL, result);
}

/* ICompositorInterop */

static HRESULT compositor_surface_of(struct thing *compositor, IUnknown *content, void **result)
{
    struct thing *t = thing_create(SURFACE, compositor);

    if (!t)
        return E_OUTOFMEMORY;
    IUnknown_AddRef(t->content = content);
    return thing_give(t, result);
}

static HRESULT WINAPI compositor_CreateCompositionSurfaceForHandle(void *iface, HANDLE handle, void **result)
{
    struct thing *c = thing_of(iface);
    IUnknown *content = NULL;
    HRESULT hr;

    TRACE("%p, handle %p.\n", c, handle);
    *result = NULL;
    if (FAILED(hr = tree_surface_from_handle((IUnknown *)c->device, handle, &content)))
        return hr;
    hr = compositor_surface_of(c, content, result);
    IUnknown_Release(content);
    return hr;
}

static HRESULT WINAPI compositor_CreateCompositionSurfaceForSwapChain(void *iface, IUnknown *swapchain, void **result)
{
    TRACE("%p, swap chain %p.\n", thing_of(iface), swapchain);
    *result = NULL;
    return swapchain ? compositor_surface_of(thing_of(iface), swapchain, result) : E_INVALIDARG;
}

static HRESULT WINAPI compositor_CreateGraphicsDevice(void *iface, IUnknown *device, void **result)
{
    struct thing *t;
    HRESULT hr;

    TRACE("%p, device %p.\n", thing_of(iface), device);
    *result = NULL;
    if (!(t = thing_create(GRAPHICS_DEVICE, thing_of(iface))))
        return E_OUTOFMEMORY;
    if (FAILED(hr = graphics_set_device(t, device)))
    {
        thing_unuse(t);
        return hr;
    }
    return thing_give(t, result);
}

static const void *compositor_interop_vtbl[] =
{
    UNKNOWN, compositor_CreateCompositionSurfaceForHandle, compositor_CreateCompositionSurfaceForSwapChain, compositor_CreateGraphicsDevice,
};

/* ---- CompositorController: a compositor whose changes are shown when the program says so (here: at once, too) ---- */

static HRESULT compositor_create(void **out);

static HRESULT controller_create(void **out)
{
    struct thing *t;
    void *compositor;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = compositor_create(&compositor)))
        return hr;
    t = thing_create(CONTROLLER, thing_of(compositor));
    thing_unuse(thing_of(compositor));
    return thing_give(t, out);
}

static HRESULT WINAPI controller_Commit(void *iface)
{
    commit(thing_of(iface));
    return S_OK;
}

static HRESULT WINAPI controller_EnsurePreviousCommitCompletedAsync(void *iface, void **result)
{
    FIXME("%p.\n", thing_of(iface));
    *result = NULL;
    return E_NOTIMPL;
}

static const void *controller_vtbl[] =
{
    INSPECTABLE, object_get_Compositor, controller_Commit, controller_EnsurePreviousCommitCompletedAsync,
    graphics_add_RenderingDeviceReplaced /* add_CommitNeeded */, graphics_remove_RenderingDeviceReplaced,
};

/* ---- the compositor ---- */

#define SIMPLE(name, kind) \
static HRESULT WINAPI compositor_##name(void *iface, void **result) \
{ \
    return thing_give(thing_create(kind, thing_of(iface)), result); \
}
SIMPLE(CreateColorKeyFrameAnimation, COLOR_ANIMATION)
SIMPLE(CreateLinearEasingFunction, EASING_LINEAR)
SIMPLE(CreateScalarKeyFrameAnimation, SCALAR_ANIMATION)

static HRESULT WINAPI compositor_CreateColorBrushWithColor(void *iface, struct color color, void **result)
{
    struct thing *t = thing_create(COLOR_BRUSH, thing_of(iface));
    HRESULT hr;

    TRACE("%p, %02x%02x%02x%02x.\n", thing_of(iface), color.a, color.r, color.g, color.b);
    if (SUCCEEDED(hr = thing_give(t, result)))
    {
        t->color = color;
        *result = &t->sides[2];             /* ICompositionColorBrush */
    }
    return hr;
}

static HRESULT WINAPI compositor_CreateColorBrush(void *iface, void **result)
{
    static const struct color transparent;

    return compositor_CreateColorBrushWithColor(iface, transparent, result);
}

static HRESULT WINAPI compositor_CreateContainerVisual(void *iface, void **result)
{
    struct thing *t;
    HRESULT hr = visual_make(CONTAINER, thing_of(iface), result);

    if (SUCCEEDED(hr))
    {
        t = thing_of(*result);
        *result = &t->sides[3];             /* IContainerVisual */
    }
    return hr;
}

static HRESULT WINAPI compositor_CreateSpriteVisual(void *iface, void **result)
{
    struct thing *t;
    HRESULT hr = visual_make(SPRITE, thing_of(iface), result);

    if (SUCCEEDED(hr))
    {
        t = thing_of(*result);
        *result = &t->sides[4];             /* ISpriteVisual */
    }
    return hr;
}

static HRESULT WINAPI compositor_CreateCubicBezierEasingFunction(void *iface, struct vector2 a, struct vector2 b, void **result)
{
    struct thing *t = thing_create(EASING_CUBIC, thing_of(iface));

    if (t)
    {
        t->control[0] = a;
        t->control[1] = b;
    }
    return thing_give(t, result);
}

/* Only a fade between two brushes is asked for by those who know that effects are not fast here. */
static HRESULT WINAPI compositor_CreateEffectFactoryWithProperties(void *iface, void *effect, void *animatable, void **result)
{
    TRACE("%p, effect %p, animatable %p.\n", thing_of(iface), effect, animatable);
    return thing_give(thing_create(EFFECT_FACTORY, thing_of(iface)), result);
}

static HRESULT WINAPI compositor_CreateEffectFactory(void *iface, void *effect, void **result)
{
    return compositor_CreateEffectFactoryWithProperties(iface, effect, NULL, result);
}

static HRESULT WINAPI compositor_CreateScopedBatch(void *iface, UINT type, void **result)
{
    return thing_give(thing_create(BATCH, thing_of(iface)), result);
}

static const void *compositor_vtbl[] =
{
    INSPECTABLE, compositor_CreateColorKeyFrameAnimation, compositor_CreateColorBrush, compositor_CreateColorBrushWithColor,
    compositor_CreateContainerVisual, compositor_CreateCubicBezierEasingFunction, compositor_CreateEffectFactory,
    compositor_CreateEffectFactoryWithProperties, nothing_1 /* CreateExpressionAnimation */,
    nothing_2 /* CreateExpressionAnimationWithExpression */, nothing_1 /* CreateInsetClip */, nothing_5 /* CreateInsetClipWithInsets */,
    compositor_CreateLinearEasingFunction, nothing_1 /* CreatePropertySet */, nothing_1 /* CreateQuaternionKeyFrameAnimation */,
    compositor_CreateScalarKeyFrameAnimation, compositor_CreateScopedBatch, compositor_CreateSpriteVisual,
    compositor_CreateSurfaceBrush, compositor_CreateSurfaceBrushWithSurface, nothing_1 /* CreateTargetForCurrentView */,
    nothing_1 /* CreateVector2KeyFrameAnimation */, nothing_1 /* CreateVector3KeyFrameAnimation */,
    nothing_1 /* CreateVector4KeyFrameAnimation */, nothing_2 /* GetCommitBatch */,
};

/* ICompositor2: the objects that need no effects */
#define NOT_YET(name) \
static HRESULT WINAPI compositor2_##name(void *iface, void **result) \
{ \
    FIXME(#name " is not here.\n"); \
    *result = NULL; \
    return E_NOTIMPL; \
}
NOT_YET(CreateAmbientLight)
NOT_YET(CreateAnimationGroup)
NOT_YET(CreateDistantLight)
NOT_YET(CreateDropShadow)
NOT_YET(CreateImplicitAnimationCollection)
NOT_YET(CreateNineGridBrush)
NOT_YET(CreatePointLight)
NOT_YET(CreateSpotLight)
NOT_YET(CreateStepEasingFunction)

/* CompositionMaskBrush: a brush seen through another one.  Here: a colour through a picture (symbols of one colour); a picture through a colour is that
 * picture, weaker. */
static HRESULT mask_get(void *iface, UINT which, void **value)
{
    struct thing *t = thing_of(iface);

    EnterCriticalSection(&compositor_cs);
    *value = NULL;
    if (t->sources[which])
    {
        thing_use(t->sources[which]);
        *value = &t->sources[which]->sides[1];      /* ICompositionBrush */
    }
    LeaveCriticalSection(&compositor_cs);
    return S_OK;
}

static HRESULT mask_put(void *iface, UINT which, void *value)
{
    struct thing *t = thing_of(iface), *brush = known(value, COLOR_BRUSH, EFFECT_BRUSH), *old;

    if (!brush)
        brush = known(value, SURFACE_BRUSH, SURFACE_BRUSH);
    TRACE("%p, %s %p.\n", t, which ? "source" : "mask", value);
    if (value && !brush)
        return E_INVALIDARG;
    EnterCriticalSection(&compositor_cs);
    if (brush)
        thing_use(brush);
    old = t->sources[which];
    t->sources[which] = brush;
    LeaveCriticalSection(&compositor_cs);
    thing_unuse(old);
    brush_changed(t);
    return S_OK;
}

static HRESULT WINAPI mask_get_Mask(void *iface, void **value) { return mask_get(iface, 0, value); }
static HRESULT WINAPI mask_put_Mask(void *iface, void *value) { return mask_put(iface, 0, value); }
static HRESULT WINAPI mask_get_Source(void *iface, void **value) { return mask_get(iface, 1, value); }
static HRESULT WINAPI mask_put_Source(void *iface, void *value) { return mask_put(iface, 1, value); }

static const void *mask_brush_vtbl[] = { INSPECTABLE, mask_get_Mask, mask_put_Mask, mask_get_Source, mask_put_Source };

static HRESULT WINAPI compositor2_CreateMaskBrush(void *iface, void **result)
{
    return thing_give(thing_create(MASK_BRUSH, thing_of(iface)), result);
}

/* what lies behind, with nothing done to it: nothing has to be drawn */
static HRESULT WINAPI compositor2_CreateBackdropBrush(void *iface, void **result)
{
    HRESULT hr = compositor_CreateColorBrush(iface, result);

    if (SUCCEEDED(hr))
        *result = &thing_of(*result)->sides[1];     /* ICompositionBrush */
    return hr;
}

static HRESULT WINAPI compositor2_CreateStepEasingFunctionWithStepCount(void *iface, INT32 count, void **result)
{
    return compositor2_CreateStepEasingFunction(iface, result);
}

static const void *compositor2_vtbl[] =
{
    INSPECTABLE, compositor2_CreateAmbientLight, compositor2_CreateAnimationGroup, compositor2_CreateBackdropBrush,
    compositor2_CreateDistantLight, compositor2_CreateDropShadow, compositor2_CreateImplicitAnimationCollection,
    compositor_CreateContainerVisual /* CreateLayerVisual: one without an effect */, compositor2_CreateMaskBrush,
    compositor2_CreateNineGridBrush, compositor2_CreatePointLight, compositor2_CreateSpotLight, compositor2_CreateStepEasingFunction,
    compositor2_CreateStepEasingFunctionWithStepCount,
};

static HRESULT WINAPI compositor_get_DispatcherQueue(void *iface, IDispatcherQueue **value)
{
    struct thing *t = thing_of(iface);

    if ((*value = t->queue))
        IDispatcherQueue_AddRef(t->queue);
    return S_OK;
}

static const void *compositor7_vtbl[] =
{
    INSPECTABLE, compositor_get_DispatcherQueue, nothing_1 /* CreateAnimationPropertyInfo */, nothing_1 /* CreateRectangleClip */,
    nothing_5 /* CreateRectangleClipWithSides */, nothing_5 /* CreateRectangleClipWithSidesAndRadius: nobody asks for it */,
};

/* What Microsoft's own libraries ask for: a target for the tree somebody shows through its handle. */
static HRESULT WINAPI compositor_OpenSharedTargetFromHandle(void *iface, HANDLE handle, void **result)
{
    struct thing *t = thing_create(SHARED_TARGET, thing_of(iface));
    HRESULT hr;

    TRACE("%p, handle %p.\n", thing_of(iface), handle);
    *result = NULL;
    if (!t)
        return E_OUTOFMEMORY;
    if (FAILED(hr = tree_open_shared_target((IUnknown *)t->compositor->device, handle, &t->target)))
    {
        ERR("No target for the tree behind %p, hr %#lx.\n", handle, hr);
        thing_unuse(t);
        return hr;
    }
    return thing_give(t, result);
}

static const void *compositor_partner_vtbl[] =
{
    UNKNOWN, nothing_1, nothing_1, nothing_1 /* CreateSharedVisual */, nothing_1, nothing_1, nothing_2 /* OpenSharedResourceHandle */,
    compositor_OpenSharedTargetFromHandle,
};

static HRESULT WINAPI compositor_CreateDesktopWindowTarget(void *iface, HWND window, BOOL topmost, void **result)
{
    struct thing *t = thing_create(WINDOW_TARGET, thing_of(iface));
    HRESULT hr;

    TRACE("%p, window %p, topmost %d.\n", thing_of(iface), window, topmost);
    *result = NULL;
    if (!t)
        return E_OUTOFMEMORY;
    t->topmost = topmost;
    if (FAILED(hr = IDCompositionDesktopDevice_CreateTargetForHwnd((IDCompositionDesktopDevice *)t->compositor->device, window, topmost,
            (IDCompositionTarget **)&t->target)))
    {
        thing_unuse(t);
        return hr;
    }
    thing_give(t, result);
    *result = &t->sides[1];                 /* IDesktopWindowTarget */
    return S_OK;
}

static HRESULT WINAPI compositor_EnsureOnThread(void *iface, DWORD thread)
{
    return S_OK;
}

static const void *compositor_desktop_vtbl[] = { UNKNOWN, compositor_CreateDesktopWindowTarget, compositor_EnsureOnThread };

/* ---- what the machine can do ---- */

static HRESULT WINAPI capabilities_no(void *iface, boolean *value)
{
    *value = FALSE;
    return S_OK;
}

static HRESULT WINAPI capabilities_add_Changed(void *iface, void *handler, EventRegistrationToken *token)
{
    token->value = 1;
    return S_OK;
}

static HRESULT WINAPI capabilities_remove_Changed(void *iface, EventRegistrationToken token)
{
    return S_OK;
}

static const void *capabilities_vtbl[] =
{
    INSPECTABLE, capabilities_no /* AreEffectsSupported */, capabilities_no /* AreEffectsFast */, capabilities_add_Changed,
    capabilities_remove_Changed,
};

static HRESULT WINAPI source_get_Name(void *iface, HSTRING *value)
{
    return WindowsDuplicateString(thing_of(iface)->name, value);
}

static const void *source_vtbl[] = { INSPECTABLE, source_get_Name };
static const void *graphics_source_vtbl[] = { INSPECTABLE };

/* ---- which thing has which sides (the order counts: some are handed out by their number) ---- */

#define OBJECT {&iid_object, object_vtbl}, {&iid_object2, object2_vtbl}
static const struct kind_of_thing kinds[] =
{
    [COMPOSITOR] = {L"Windows.UI.Composition.Compositor", {{&iid_compositor, compositor_vtbl}, {&iid_compositor7, compositor7_vtbl},
            {&iid_compositor_partner, compositor_partner_vtbl}, {&iid_compositor_desktop, compositor_desktop_vtbl},
            {&iid_compositor_interop, compositor_interop_vtbl}, {&iid_compositor2, compositor2_vtbl},
            {&iid_closable, closable_vtbl}}},
    [COLOR_BRUSH] = {L"Windows.UI.Composition.CompositionColorBrush", {{&iid_object, object_vtbl}, {&iid_brush, brush_vtbl},
            {&iid_color_brush, color_brush_vtbl}, {&iid_object2, object2_vtbl}, {&iid_closable, closable_vtbl}}},
    [EFFECT_BRUSH] = {L"Windows.UI.Composition.CompositionEffectBrush", {{&iid_effect_brush, effect_brush_vtbl}, {&iid_brush, brush_vtbl},
            OBJECT, {&iid_closable, closable_vtbl}}},
    [EFFECT_FACTORY] = {L"Windows.UI.Composition.CompositionEffectFactory", {{&iid_effect_factory, effect_factory_vtbl}, OBJECT,
            {&iid_closable, closable_vtbl}}},
    [CONTAINER] = {L"Windows.UI.Composition.ContainerVisual", {{&iid_object, object_vtbl}, {&iid_visual, visual_vtbl},
            {&iid_visual2, visual2_vtbl}, {&iid_container, container_vtbl}, {&iid_object2, object2_vtbl}, {&iid_closable, closable_vtbl}}},
    [SPRITE] = {L"Windows.UI.Composition.SpriteVisual", {{&iid_object, object_vtbl}, {&iid_visual, visual_vtbl},
            {&iid_visual2, visual2_vtbl}, {&iid_container, container_vtbl}, {&iid_sprite, sprite_vtbl}, {&iid_object2, object2_vtbl},
            {&iid_closable, closable_vtbl}}},
    [COLLECTION] = {L"Windows.UI.Composition.VisualCollection", {{&iid_collection, collection_vtbl}, OBJECT,
            {&iid_closable, closable_vtbl}}},
    [SCALAR_ANIMATION] = {L"Windows.UI.Composition.ScalarKeyFrameAnimation", {{&iid_scalar_animation, scalar_animation_vtbl},
            {&iid_key_frames, key_frames_vtbl}, {&iid_animation, animation_vtbl}, {&iid_animation_base, animation_base_vtbl}, OBJECT}},
    [COLOR_ANIMATION] = {L"Windows.UI.Composition.ColorKeyFrameAnimation", {{&iid_color_animation, color_animation_vtbl},
            {&iid_key_frames, key_frames_vtbl}, {&iid_animation, animation_vtbl}, {&iid_animation_base, animation_base_vtbl}, OBJECT}},
    [EASING_CUBIC] = {L"Windows.UI.Composition.CubicBezierEasingFunction", {{&iid_easing_cubic, easing_cubic_vtbl},
            {&iid_easing, easing_vtbl}, OBJECT, {&iid_closable, closable_vtbl}}},
    [EASING_LINEAR] = {L"Windows.UI.Composition.LinearEasingFunction", {{&iid_easing_linear, easing_vtbl},
            {&iid_easing, easing_vtbl}, OBJECT, {&iid_closable, closable_vtbl}}},
    [BATCH] = {L"Windows.UI.Composition.CompositionScopedBatch", {{&iid_batch, batch_vtbl}, OBJECT, {&iid_closable, closable_vtbl}}},
    [WINDOW_TARGET] = {L"Windows.UI.Composition.Desktop.DesktopWindowTarget", {{&iid_target, target_vtbl},
            {&iid_window_target, window_target_vtbl}, OBJECT, {&iid_closable, closable_vtbl}}},
    [SHARED_TARGET] = {L"Windows.UI.Composition.CompositionTarget", {{&IID_IUnknown, shared_target_vtbl}}},
    [CAPABILITIES] = {L"Windows.UI.Composition.CompositionCapabilities", {{&iid_capabilities, capabilities_vtbl}}},
    [SOURCE] = {L"Windows.UI.Composition.CompositionEffectSourceParameter", {{&iid_source, source_vtbl},
            {&iid_graphics_source, graphics_source_vtbl}}},
    [SURFACE_BRUSH] = {L"Windows.UI.Composition.CompositionSurfaceBrush", {{&iid_object, object_vtbl}, {&iid_brush, brush_vtbl},
            {&iid_surface_brush, picture_brush_vtbl}, {&iid_surface_brush2, picture_brush2_vtbl}, {&iid_surface_brush3, picture_brush3_vtbl},
            {&iid_object2, object2_vtbl}, {&iid_closable, closable_vtbl}}},
    [GRAPHICS_DEVICE] = {L"Windows.UI.Composition.CompositionGraphicsDevice", {{&iid_graphics_device, graphics_vtbl},
            {&iid_graphics_device2, graphics2_vtbl}, {&iid_graphics_device3, graphics3_vtbl}, {&iid_graphics_interop, graphics_interop_vtbl},
            {&iid_object, object_vtbl}, {&iid_object2, object2_vtbl}, {&iid_closable, closable_vtbl}}},
    [DRAWING_SURFACE] = {L"Windows.UI.Composition.CompositionDrawingSurface", {{&iid_drawing_surface, drawing_vtbl},
            {&iid_surface, surface_vtbl}, {&iid_drawing_surface2, drawing2_vtbl}, {&iid_drawing_interop, drawing_interop_vtbl},
            {&iid_object, object_vtbl}, {&iid_object2, object2_vtbl}, {&iid_closable, closable_vtbl}}},
    [SURFACE] = {L"?", {{&iid_surface, surface_vtbl}, OBJECT, {&iid_closable, closable_vtbl}}},
    [MASK_BRUSH] = {L"Windows.UI.Composition.CompositionMaskBrush", {{&iid_mask_brush, mask_brush_vtbl}, {&iid_brush, brush_vtbl}, OBJECT,
            {&iid_closable, closable_vtbl}}},
    [CONTROLLER] = {L"Windows.UI.Composition.Core.CompositorController", {{&iid_controller, controller_vtbl}, {&iid_closable, closable_vtbl}}},
};

static void thing_free(struct thing *t)
{
    struct batch_handler *h, *next;
    struct thing *c;
    UINT i;

    TRACE("%s %p.\n", debugstr_w(kinds[t->kind].name), t);
    for (;;)
    {
        EnterCriticalSection(&compositor_cs);
        c = list_empty(&t->children) ? NULL : LIST_ENTRY(list_head(&t->children), struct thing, entry);
        if (c)
            visual_detach(c);
        LeaveCriticalSection(&compositor_cs);
        if (!c)
            break;
        thing_unuse(c);
    }
    if (t->sprite_entry.next)
    {
        EnterCriticalSection(&compositor_cs);
        list_remove(&t->sprite_entry);
        LeaveCriticalSection(&compositor_cs);
    }
    LIST_FOR_EACH_ENTRY_SAFE(h, next, &t->handlers, struct batch_handler, entry)
    {
        h->delegate->vtbl->Release(h->delegate);
        free(h);
    }
    if (t->target)
    {
        if (t->root)
            IDCompositionTarget_SetRoot((IDCompositionTarget *)t->target, NULL);
        IUnknown_Release(t->target);
        commit(t);
    }
    thing_unuse(t->root);
    if (t->visual)
        IUnknown_Release(t->visual);
    thing_unuse(t->brush);
    thing_unuse(t->surface);
    if (t->content)
        IUnknown_Release(t->content);
    if (t->factory)
        IDCompositionSurfaceFactory_Release(t->factory);
    if (t->rendering)
        IUnknown_Release(t->rendering);
    thing_unuse(t->container);
    for (i = 0; i < ARRAY_SIZE(t->sources); ++i)
    {
        thing_unuse(t->sources[i]);
        WindowsDeleteString(t->names[i]);
    }
    WindowsDeleteString(t->comment);
    WindowsDeleteString(t->name);
    if (t->queue)
        IDispatcherQueue_Release(t->queue);
    if (t->device)
        IDCompositionDevice2_Release(t->device);
    thing_unuse(t->compositor);
    free(t);
}

/* A compositor belongs to a thread with a queue for work (Windows says E_ACCESSDENIED without one). */
static HRESULT compositor_create(void **out)
{
    HRESULT (WINAPI *queue_of_thread)(IDispatcherQueue **) = (void *)GetProcAddress(LoadLibraryW(L"coremessaging.dll"),
            "GetDispatcherQueueForCurrentThread");
    struct thing *t;
    HRESULT hr;

    *out = NULL;
    if (!(t = thing_create(COMPOSITOR, NULL)))
        return E_OUTOFMEMORY;
    if (queue_of_thread)
        queue_of_thread(&t->queue);
    if (!t->queue)
        hr = E_ACCESSDENIED;
    else
        hr = tree_device_create(NULL, 3, &IID_IDCompositionDesktopDevice, (void **)&t->device);
    if (FAILED(hr))
    {
        WARN("no compositor, hr %#lx.\n", hr);
        thing_unuse(t);
        return hr;
    }
    return thing_give(t, out);
}

/* ---- the classes ---- */

struct factory
{
    const void *vtbl;
    const void *statics_vtbl;
    const WCHAR *name;
    const GUID *statics_iid;
};

static struct factory factories[];

static struct factory *factory_of(void *iface)
{
    UINT i;

    for (i = 0; ; ++i)
        if (iface == &factories[i].vtbl || iface == &factories[i].statics_vtbl)
            return &factories[i];
}

static HRESULT WINAPI factory_QueryInterface(void *iface, REFIID iid, void **out)
{
    struct factory *f = factory_of(iface);

    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &iid_inspectable) || IsEqualGUID(iid, &IID_IAgileObject)
            || IsEqualGUID(iid, &iid_activation))
        *out = &f->vtbl;
    else if (f->statics_iid && IsEqualGUID(iid, f->statics_iid))
        *out = &f->statics_vtbl;
    else
    {
        FIXME("%s: %s not implemented.\n", debugstr_w(f->name), debugstr_guid(iid));
        *out = NULL;
        return E_NOINTERFACE;
    }
    return S_OK;
}

static ULONG WINAPI factory_AddRef(void *iface)
{
    return 2;
}

static ULONG WINAPI factory_Release(void *iface)
{
    return 1;
}

static HRESULT WINAPI factory_GetIids(void *iface, ULONG *count, IID **iids)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI factory_GetRuntimeClassName(void *iface, HSTRING *name)
{
    const WCHAR *s = factory_of(iface)->name;

    return WindowsCreateString(s, wcslen(s), name);
}

static HRESULT WINAPI factory_GetTrustLevel(void *iface, TrustLevel *level)
{
    *level = BaseTrust;
    return S_OK;
}

static HRESULT WINAPI factory_ActivateInstance(void *iface, void **instance)
{
    struct factory *f = factory_of(iface);

    TRACE("%s, %p.\n", debugstr_w(f->name), instance);
    *instance = NULL;
    return f == &factories[0] ? compositor_create(instance) : f == &factories[3] ? controller_create(instance) : E_NOTIMPL;
}

#define FACTORY factory_QueryInterface, factory_AddRef, factory_Release, factory_GetIids, factory_GetRuntimeClassName, factory_GetTrustLevel
static const void *factory_vtbl[] = { FACTORY, factory_ActivateInstance };

static HRESULT WINAPI capabilities_statics_GetForCurrentView(void *iface, void **value)
{
    return thing_give(thing_create(CAPABILITIES, NULL), value);
}

static const void *capabilities_statics_vtbl[] = { FACTORY, capabilities_statics_GetForCurrentView };

static HRESULT WINAPI source_factory_Create(void *iface, HSTRING name, void **result)
{
    struct thing *t = thing_create(SOURCE, NULL);

    if (t)
        WindowsDuplicateString(name, &t->name);
    return thing_give(t, result);
}

static const void *source_factory_vtbl[] = { FACTORY, source_factory_Create };

static struct factory factories[] =
{
    {factory_vtbl, NULL, L"Windows.UI.Composition.Compositor", NULL},
    {factory_vtbl, capabilities_statics_vtbl, L"Windows.UI.Composition.CompositionCapabilities", &iid_capabilities_statics},
    {factory_vtbl, source_factory_vtbl, L"Windows.UI.Composition.CompositionEffectSourceParameter", &iid_source_factory},
    {factory_vtbl, NULL, L"Windows.UI.Composition.Core.CompositorController", NULL},
};

HRESULT WINAPI DllGetActivationFactory(HSTRING classid, IActivationFactory **factory)
{
    const WCHAR *name = WindowsGetStringRawBuffer(classid, NULL);
    UINT i;

    TRACE("classid %s, factory %p.\n", debugstr_w(name), factory);
    *factory = NULL;
    for (i = 0; i < ARRAY_SIZE(factories); ++i)
        if (!wcscmp(name, factories[i].name))
        {
            *factory = (IActivationFactory *)&factories[i].vtbl;
            return S_OK;
        }
    return CLASS_E_CLASSNOTAVAILABLE;
}
