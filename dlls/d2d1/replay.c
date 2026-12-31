/*
 * What a command list recorded, drawn into a device context or measured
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

/* MyOS (0263) */

#include "d2d1_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(d2d);

struct d2d_replay
{
    ID2D1CommandSink ID2D1CommandSink_iface;
    struct d2d_device_context *context;
    ID2D1DeviceContext *dc;
    D2D1_MATRIX_3X2_F world;            /* where the list lies */
    D2D1_MATRIX_3X2_F place, own;       /* MyOS (0296): the same for the units of the list; its own transform */
    D2D1_UNIT_MODE outer, unit;         /* the units around it and its own */

    /* Only for measuring. */
    BOOL measure, any;
    D2D1_RECT_F bounds;
    D2D1_MATRIX_3X2_F transform;
    D2D1_RECT_F *clips;
    size_t clips_size, clip_count;
};

static const D2D1_MATRIX_3X2_F identity = {{{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}}};

static inline struct d2d_replay *impl_from_ID2D1CommandSink(ID2D1CommandSink *iface)
{
    return CONTAINING_RECORD(iface, struct d2d_replay, ID2D1CommandSink_iface);
}

static void d2d_replay_get_box(const D2D1_MATRIX_3X2_F *m, const D2D1_RECT_F *r, D2D1_RECT_F *box)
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
            d2d_rect_expand(box, &p);
    }
}

static void d2d_replay_cut(D2D1_RECT_F *r, const D2D1_RECT_F *by)
{
    r->left = max(r->left, by->left);
    r->top = max(r->top, by->top);
    r->right = min(r->right, by->right);
    r->bottom = min(r->bottom, by->bottom);
}

/* something was drawn there (pixels of the target) */
static void d2d_replay_add_box(struct d2d_replay *replay, const D2D1_RECT_F *box)
{
    D2D1_RECT_F r = *box;

    if (replay->clip_count)
        d2d_replay_cut(&r, &replay->clips[replay->clip_count - 1]);
    if (!(r.left <= r.right) || !(r.top <= r.bottom))
        return;
    if (!replay->any)
    {
        replay->bounds = r;
        replay->any = TRUE;
        return;
    }
    replay->bounds.left = min(replay->bounds.left, r.left);
    replay->bounds.top = min(replay->bounds.top, r.top);
    replay->bounds.right = max(replay->bounds.right, r.right);
    replay->bounds.bottom = max(replay->bounds.bottom, r.bottom);
}

static HRESULT d2d_replay_add_rect(struct d2d_replay *replay, const D2D1_RECT_F *rect, float border)
{
    D2D1_RECT_F r, box;

    r.left = min(rect->left, rect->right) - border;
    r.top = min(rect->top, rect->bottom) - border;
    r.right = max(rect->left, rect->right) + border;
    r.bottom = max(rect->top, rect->bottom) + border;
    d2d_replay_get_box(&replay->transform, &r, &box);
    d2d_replay_add_box(replay, &box);
    return S_OK;
}

static HRESULT d2d_replay_push_clip(struct d2d_replay *replay, const D2D1_RECT_F *rect)
{
    D2D1_RECT_F r = *rect, box;

    if (!d2d_array_reserve((void **)&replay->clips, &replay->clips_size, replay->clip_count + 1, sizeof(*replay->clips)))
        return E_OUTOFMEMORY;
    /* The bounds of a layer may be "everything". */
    r.left = max(r.left, -4194304.0f);
    r.top = max(r.top, -4194304.0f);
    r.right = min(r.right, 4194304.0f);
    r.bottom = min(r.bottom, 4194304.0f);
    d2d_replay_get_box(&replay->transform, &r, &box);
    if (rect->left <= -FLT_MAX && rect->right >= FLT_MAX)
    {
        box.left = box.top = -FLT_MAX;
        box.right = box.bottom = FLT_MAX;
    }
    if (replay->clip_count)
        d2d_replay_cut(&box, &replay->clips[replay->clip_count - 1]);
    replay->clips[replay->clip_count++] = box;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_QueryInterface(ID2D1CommandSink *iface, REFIID iid, void **out)
{
    if (IsEqualGUID(iid, &IID_ID2D1CommandSink) || IsEqualGUID(iid, &IID_IUnknown))
    {
        *out = iface;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

/* it lives on the stack of its only user */
static ULONG STDMETHODCALLTYPE d2d_replay_AddRef(ID2D1CommandSink *iface)
{
    return 2;
}

static ULONG STDMETHODCALLTYPE d2d_replay_Release(ID2D1CommandSink *iface)
{
    return 1;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_BeginDraw(ID2D1CommandSink *iface)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_EndDraw(ID2D1CommandSink *iface)
{
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetAntialiasMode(ID2D1CommandSink *iface, D2D1_ANTIALIAS_MODE mode)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_SetAntialiasMode(replay->dc, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetTags(ID2D1CommandSink *iface, D2D1_TAG tag1, D2D1_TAG tag2)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_SetTags(replay->dc, tag1, tag2);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetTextAntialiasMode(ID2D1CommandSink *iface, D2D1_TEXT_ANTIALIAS_MODE mode)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_SetTextAntialiasMode(replay->dc, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetTextRenderingParams(ID2D1CommandSink *iface, IDWriteRenderingParams *params)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_SetTextRenderingParams(replay->dc, params);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetTransform(ID2D1CommandSink *iface, const D2D1_MATRIX_3X2_F *transform)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    replay->own = *transform;
    replay->transform = *transform;
    d2d_matrix_multiply(&replay->transform, &replay->place);
    if (!replay->measure)
        ID2D1DeviceContext_SetTransform(replay->dc, &replay->transform);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetPrimitiveBlend(ID2D1CommandSink *iface, D2D1_PRIMITIVE_BLEND blend)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure && ID2D1DeviceContext_GetPrimitiveBlend(replay->dc) != blend)
        ID2D1DeviceContext_SetPrimitiveBlend(replay->dc, blend);
    return S_OK;
}

/* MyOS (0331): this one takes every primitive blend; others have a newer interface for those that came later. */
BOOL d2d_command_sink_is_own(ID2D1CommandSink *sink)
{
    return sink->lpVtbl->SetPrimitiveBlend == d2d_replay_SetPrimitiveBlend;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_SetUnitMode(ID2D1CommandSink *iface, D2D1_UNIT_MODE mode)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    D2D1_MATRIX_3X2_F own = replay->own;
    float x, y;

    if (!replay->measure && ID2D1DeviceContext_GetUnitMode(replay->dc) != mode)
        ID2D1DeviceContext_SetUnitMode(replay->dc, mode);
    if (mode == replay->unit)
        return S_OK;
    /* how many of the units around it one of the list's is */
    replay->unit = mode;
    replay->place = replay->world;
    x = mode == replay->outer ? 1.0f : mode == D2D1_UNIT_MODE_PIXELS ? 96.0f / replay->context->dots_x : replay->context->dots_x / 96.0f;
    y = mode == replay->outer ? 1.0f : mode == D2D1_UNIT_MODE_PIXELS ? 96.0f / replay->context->dots_y : replay->context->dots_y / 96.0f;
    if (replay->measure)
    {
        D2D1_MATRIX_3X2_F scale = {{{x, 0.0f, 0.0f, y, 0.0f, 0.0f}}};

        replay->place = scale;
        d2d_matrix_multiply(&replay->place, &replay->world);
    }
    else
    {
        replay->place._31 /= x;
        replay->place._32 /= y;
    }
    return d2d_replay_SetTransform(iface, &own);
}

static HRESULT STDMETHODCALLTYPE d2d_replay_Clear(ID2D1CommandSink *iface, const D2D1_COLOR_F *color)
{
    static const D2D1_RECT_F everything = {-FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX};
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
        d2d_replay_add_box(replay, &everything);
    else
        ID2D1DeviceContext_Clear(replay->dc, color);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawGlyphRun(ID2D1CommandSink *iface, D2D1_POINT_2F origin,
        const DWRITE_GLYPH_RUN *run, const DWRITE_GLYPH_RUN_DESCRIPTION *run_desc, ID2D1Brush *brush,
        DWRITE_MEASURING_MODE mode)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
    {
        D2D1_MATRIX_3X2_F old;
        D2D1_RECT_F box;
        HRESULT hr;

        ID2D1DeviceContext_GetTransform(replay->dc, &old);
        ID2D1DeviceContext_SetTransform(replay->dc, &replay->transform);
        hr = ID2D1DeviceContext_GetGlyphRunWorldBounds(replay->dc, origin, run, mode, &box);
        ID2D1DeviceContext_SetTransform(replay->dc, &old);
        if (SUCCEEDED(hr) && box.left < box.right && box.top < box.bottom)
            d2d_replay_add_box(replay, &box);
        return S_OK;
    }
    replay->dc->lpVtbl->ID2D1DeviceContext_DrawGlyphRun(replay->dc, origin, run, run_desc, brush, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawLine(ID2D1CommandSink *iface, D2D1_POINT_2F p0, D2D1_POINT_2F p1,
        ID2D1Brush *brush, float width, ID2D1StrokeStyle *style)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
    {
        float dx = p1.x - p0.x, dy = p1.y - p0.y, l = sqrtf(dx * dx + dy * dy), x, y;
        D2D1_RECT_F box;
        D2D1_POINT_2F p;
        unsigned int i;

        x = l ? -dy / l * width / 2.0f : 0.0f;
        y = l ? dx / l * width / 2.0f : 0.0f;
        for (i = 0; i < 4; ++i)
        {
            d2d_point_transform(&p, &replay->transform, (i & 1 ? p1.x : p0.x) + (i & 2 ? x : -x),
                    (i & 1 ? p1.y : p0.y) + (i & 2 ? y : -y));
            if (!i)
            {
                box.left = box.right = p.x;
                box.top = box.bottom = p.y;
            }
            else
                d2d_rect_expand(&box, &p);
        }
        d2d_replay_add_box(replay, &box);
        return S_OK;
    }
    ID2D1DeviceContext_DrawLine(replay->dc, p0, p1, brush, width, style);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawGeometry(ID2D1CommandSink *iface, ID2D1Geometry *geometry,
        ID2D1Brush *brush, float width, ID2D1StrokeStyle *style)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);
    D2D1_RECT_F box;

    if (replay->measure)
    {
        if (SUCCEEDED(ID2D1Geometry_GetWidenedBounds(geometry, width, style, &replay->transform,
                D2D1_DEFAULT_FLATTENING_TOLERANCE, &box)))
            d2d_replay_add_box(replay, &box);
        else if (SUCCEEDED(ID2D1Geometry_GetBounds(geometry, NULL, &box)))
            d2d_replay_add_rect(replay, &box, width / 2.0f);
        return S_OK;
    }
    ID2D1DeviceContext_DrawGeometry(replay->dc, geometry, brush, width, style);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawRectangle(ID2D1CommandSink *iface, const D2D1_RECT_F *rect,
        ID2D1Brush *brush, float width, ID2D1StrokeStyle *style)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
        return d2d_replay_add_rect(replay, rect, width / 2.0f);
    ID2D1DeviceContext_DrawRectangle(replay->dc, rect, brush, width, style);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawBitmap(ID2D1CommandSink *iface, ID2D1Bitmap *bitmap,
        const D2D1_RECT_F *dst_rect, float opacity, D2D1_INTERPOLATION_MODE mode, const D2D1_RECT_F *src_rect,
        const D2D1_MATRIX_4X4_F *perspective)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
    {
        D2D1_SIZE_F size = d2d_bitmap_get_units(bitmap, replay->unit);
        D2D1_RECT_F r = {0.0f, 0.0f, size.width, size.height};

        return d2d_replay_add_rect(replay, dst_rect ? dst_rect : src_rect ? src_rect : &r, 0.0f);
    }
    replay->dc->lpVtbl->ID2D1DeviceContext_DrawBitmap(replay->dc, bitmap, dst_rect, opacity, mode, src_rect, perspective);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawImage(ID2D1CommandSink *iface, ID2D1Image *image,
        const D2D1_POINT_2F *offset, const D2D1_RECT_F *rect, D2D1_INTERPOLATION_MODE mode, D2D1_COMPOSITE_MODE composite)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
    {
        D2D1_RECT_F r;

        if (FAILED(ID2D1DeviceContext_GetImageLocalBounds(replay->dc, image, &r)) || !(r.left < r.right))
            return S_OK;
        if (rect)
        {
            d2d_replay_cut(&r, rect);
            r.right -= rect->left;
            r.bottom -= rect->top;
            r.left -= rect->left;
            r.top -= rect->top;
        }
        if (offset)
        {
            r.left += offset->x;
            r.top += offset->y;
            r.right += offset->x;
            r.bottom += offset->y;
        }
        return d2d_replay_add_rect(replay, &r, 0.0f);
    }
    ID2D1DeviceContext_DrawImage(replay->dc, image, offset, rect, mode, composite);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_DrawGdiMetafile(ID2D1CommandSink *iface, ID2D1GdiMetafile *metafile,
        const D2D1_POINT_2F *offset)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_DrawGdiMetafile(replay->dc, metafile, offset);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_FillMesh(ID2D1CommandSink *iface, ID2D1Mesh *mesh, ID2D1Brush *brush)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
        FIXME("The size of a mesh is not known.\n");
    else
        ID2D1DeviceContext_FillMesh(replay->dc, mesh, brush);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_FillOpacityMask(ID2D1CommandSink *iface, ID2D1Bitmap *bitmap,
        ID2D1Brush *brush, const D2D1_RECT_F *dst_rect, const D2D1_RECT_F *src_rect)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
    {
        D2D1_SIZE_F size = d2d_bitmap_get_units(bitmap, replay->unit);
        D2D1_RECT_F r = {0.0f, 0.0f, size.width, size.height};

        return d2d_replay_add_rect(replay, dst_rect ? dst_rect : &r, 0.0f);
    }
    replay->dc->lpVtbl->ID2D1DeviceContext_FillOpacityMask(replay->dc, bitmap, brush, dst_rect, src_rect);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_FillGeometry(ID2D1CommandSink *iface, ID2D1Geometry *geometry,
        ID2D1Brush *brush, ID2D1Brush *opacity_brush)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);
    D2D1_RECT_F box;

    if (replay->measure)
    {
        if (SUCCEEDED(ID2D1Geometry_GetBounds(geometry, &replay->transform, &box)))
            d2d_replay_add_box(replay, &box);
        return S_OK;
    }
    ID2D1DeviceContext_FillGeometry(replay->dc, geometry, brush, opacity_brush);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_FillRectangle(ID2D1CommandSink *iface, const D2D1_RECT_F *rect,
        ID2D1Brush *brush)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
        return d2d_replay_add_rect(replay, rect, 0.0f);
    ID2D1DeviceContext_FillRectangle(replay->dc, rect, brush);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_PushAxisAlignedClip(ID2D1CommandSink *iface, const D2D1_RECT_F *rect,
        D2D1_ANTIALIAS_MODE mode)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
        return d2d_replay_push_clip(replay, rect);
    ID2D1DeviceContext_PushAxisAlignedClip(replay->dc, rect, mode);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_PushLayer(ID2D1CommandSink *iface, const D2D1_LAYER_PARAMETERS1 *parameters,
        ID2D1Layer *layer)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (replay->measure)
        return d2d_replay_push_clip(replay, &parameters->contentBounds);
    replay->dc->lpVtbl->ID2D1DeviceContext_PushLayer(replay->dc, parameters, layer);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_PopAxisAlignedClip(ID2D1CommandSink *iface)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_PopAxisAlignedClip(replay->dc);
    else if (replay->clip_count)
        --replay->clip_count;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE d2d_replay_PopLayer(ID2D1CommandSink *iface)
{
    struct d2d_replay *replay = impl_from_ID2D1CommandSink(iface);

    if (!replay->measure)
        ID2D1DeviceContext_PopLayer(replay->dc);
    else if (replay->clip_count)
        --replay->clip_count;
    return S_OK;
}

static const ID2D1CommandSinkVtbl d2d_replay_vtbl =
{
    d2d_replay_QueryInterface,
    d2d_replay_AddRef,
    d2d_replay_Release,
    d2d_replay_BeginDraw,
    d2d_replay_EndDraw,
    d2d_replay_SetAntialiasMode,
    d2d_replay_SetTags,
    d2d_replay_SetTextAntialiasMode,
    d2d_replay_SetTextRenderingParams,
    d2d_replay_SetTransform,
    d2d_replay_SetPrimitiveBlend,
    d2d_replay_SetUnitMode,
    d2d_replay_Clear,
    d2d_replay_DrawGlyphRun,
    d2d_replay_DrawLine,
    d2d_replay_DrawGeometry,
    d2d_replay_DrawRectangle,
    d2d_replay_DrawBitmap,
    d2d_replay_DrawImage,
    d2d_replay_DrawGdiMetafile,
    d2d_replay_FillMesh,
    d2d_replay_FillOpacityMask,
    d2d_replay_FillGeometry,
    d2d_replay_FillRectangle,
    d2d_replay_PushAxisAlignedClip,
    d2d_replay_PushLayer,
    d2d_replay_PopAxisAlignedClip,
    d2d_replay_PopLayer,
};

static void d2d_replay_init(struct d2d_replay *replay, struct d2d_device_context *context, const D2D1_MATRIX_3X2_F *world)
{
    memset(replay, 0, sizeof(*replay));
    replay->ID2D1CommandSink_iface.lpVtbl = &d2d_replay_vtbl;
    replay->context = context;
    replay->dc = (ID2D1DeviceContext *)&context->ID2D1DeviceContext6_iface;
    replay->world = replay->place = *world;
    replay->transform = *world;
    replay->own = identity;
    replay->outer = replay->unit = context->drawing_state.unitMode;
}

/* the list comes to lie where the transform WORLD says; the caller saves and restores the drawing state */
HRESULT d2d_command_list_play(struct d2d_command_list *command_list, struct d2d_device_context *context,
        const D2D1_MATRIX_3X2_F *world)
{
    struct d2d_replay replay;

    d2d_replay_init(&replay, context, world);
    return ID2D1CommandList_Stream(&command_list->ID2D1CommandList_iface, &replay.ID2D1CommandSink_iface);
}

HRESULT d2d_command_list_get_bounds(struct d2d_command_list *command_list, struct d2d_device_context *context,
        const D2D1_MATRIX_3X2_F *world, D2D1_RECT_F *bounds)
{
    struct d2d_replay replay;
    HRESULT hr;

    d2d_replay_init(&replay, context, world ? world : &identity);
    replay.measure = TRUE;
    hr = ID2D1CommandList_Stream(&command_list->ID2D1CommandList_iface, &replay.ID2D1CommandSink_iface);
    free(replay.clips);
    if (replay.any)
    {
        *bounds = replay.bounds;
    }
    else    /* that is how Windows says "nothing" */
    {
        bounds->left = bounds->top = INFINITY;
        bounds->right = bounds->bottom = FLT_MAX;
    }
    return hr;
}
