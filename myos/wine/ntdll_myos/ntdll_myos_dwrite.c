/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_dwrite.c — Unix-side backend of Wine's dwrite.dll on MyOS.
 *
 * Wine's dwrite.dll keeps font parsing, layout and shaping on the PE side and
 * delegates glyph rasterisation/outline extraction to a unix library
 * (upstream: dlls/dwrite/freetype.c on libfreetype).  Without this backend
 * every DirectWrite glyph call fails and text drawn through DirectWrite
 * (Firefox, WPF/Skia based UIs) stays blank.
 *
 * This file is a port of dlls/dwrite/freetype.c: same entry table
 * (enum font_backend_funcs in dlls/dwrite/unixlib.h), same parameter structs,
 * FreeType resolved at runtime from FREETYPE.DLL (freetype_wine.dll, the same
 * build that win32u_myos uses).
 *
 * Struct layouts mirror dlls/dwrite/unixlib.h and dwrite_private.h.
 */
#include <stdint.h>
#include <stddef.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_OUTLINE_H
#include FT_SIZES_H

typedef long NTSTATUS;
typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned int UINT;
typedef int INT32;
typedef unsigned int UINT32;
typedef unsigned long long UINT64;
typedef float FLOAT;
typedef struct { long left, top, right, bottom; } RECT;

#define TRUE 1
#define FALSE 0
#define DW_STATUS_SUCCESS          0
#define DW_STATUS_UNSUCCESSFUL     ((NTSTATUS)0xC0000001L)
#define DW_STATUS_NOT_IMPLEMENTED  ((NTSTATUS)0xC0000002L)
#define DW_STATUS_DLL_NOT_FOUND    ((NTSTATUS)0xC0000135L)

extern int   myos_dlopen(const char *filename);
extern void *myos_dlsym(int dll_handle, const char *symbol);
extern void  myos_print(const char *s);
extern int   _snprintf(char *buf, unsigned long long size, const char *fmt, ...);
extern void *memset(void *s, int c, size_t n);
extern void *__attribute__((stdcall)) RtlFindExportedRoutineByName(void *ImageBase, const char *Name);
void *memcpy(void *dst, const void *src, size_t n);
int   memcmp(const void *a, const void *b, size_t n);

/* ---- dwrite.h / dwrite_private.h mirror -------------------------------- */

typedef struct { float x, y; } D2D1_POINT_2F;
typedef struct { float m11, m12, m21, m22; } MATRIX_2X2;

typedef struct
{
    INT32  leftSideBearing;
    UINT32 advanceWidth;
    INT32  rightSideBearing;
    INT32  topSideBearing;
    UINT32 advanceHeight;
    INT32  bottomSideBearing;
    INT32  verticalOriginY;
} DWRITE_GLYPH_METRICS;

#define DWRITE_FONT_SIMULATIONS_BOLD     0x1
#define DWRITE_FONT_SIMULATIONS_OBLIQUE  0x2
#define DWRITE_MEASURING_MODE_NATURAL    0
#define DWRITE_RENDERING_MODE1_ALIASED   1

enum { OUTLINE_BEGIN_FIGURE, OUTLINE_END_FIGURE, OUTLINE_LINE, OUTLINE_BEZIER };

struct dwrite_outline
{
    struct { unsigned char *values; size_t count; size_t size; } tags;
    struct { D2D1_POINT_2F *values; size_t count; size_t size; } points;
};

struct create_font_object_params { const void *data; UINT64 size; unsigned int index; UINT64 *object; };
struct release_font_object_params { UINT64 object; };
struct get_glyph_outline_params { UINT64 object; unsigned int simulations; unsigned int glyph; float emsize; struct dwrite_outline *outline; };
struct get_glyph_count_params { UINT64 object; unsigned int *count; };
struct get_glyph_advance_params { UINT64 object; unsigned int glyph; unsigned int mode; float emsize; int *advance; unsigned int *has_contours; };
struct get_glyph_bbox_params { UINT64 object; unsigned int simulations; unsigned int glyph; float emsize; MATRIX_2X2 m; RECT *bbox; };
struct get_glyph_bitmap_params { UINT64 object; unsigned int simulations; unsigned int glyph; unsigned int mode; float emsize; MATRIX_2X2 m; RECT bbox; int pitch; BYTE *bitmap; unsigned int *is_1bpp; };
struct get_design_glyph_metrics_params { UINT64 object; unsigned int simulations; unsigned int glyph; unsigned int upem; unsigned int ascent; DWRITE_GLYPH_METRICS *metrics; };

static const MATRIX_2X2 identity_2x2 = { 1.0f, 0.0f, 0.0f, 1.0f };

static inline void SetRect(RECT *r, long l, long t, long rt, long b) { r->left = l; r->top = t; r->right = rt; r->bottom = b; }
static inline void SetRectEmpty(RECT *r) { SetRect(r, 0, 0, 0, 0); }
#define min(a, b) ((a) < (b) ? (a) : (b))

/* ---- FreeType, resolved from FREETYPE.DLL -------------------------------- */

static int ft_handle;
static FT_Library library;
static int ft_state; /* 0 = not tried, 1 = ok, -1 = failed */

#define MAKE_FUNCPTR(f) static typeof(f) * p##f
MAKE_FUNCPTR(FT_Activate_Size);
MAKE_FUNCPTR(FT_Done_Face);
MAKE_FUNCPTR(FT_Done_FreeType);
MAKE_FUNCPTR(FT_Done_Glyph);
MAKE_FUNCPTR(FT_Done_Size);
MAKE_FUNCPTR(FT_Get_Glyph);
MAKE_FUNCPTR(FT_Glyph_Get_CBox);
MAKE_FUNCPTR(FT_Glyph_Transform);
MAKE_FUNCPTR(FT_Init_FreeType);
MAKE_FUNCPTR(FT_Library_Version);
MAKE_FUNCPTR(FT_Load_Glyph);
MAKE_FUNCPTR(FT_Matrix_Multiply);
MAKE_FUNCPTR(FT_MulDiv);
MAKE_FUNCPTR(FT_New_Memory_Face);
MAKE_FUNCPTR(FT_New_Size);
MAKE_FUNCPTR(FT_Outline_Copy);
MAKE_FUNCPTR(FT_Outline_Decompose);
MAKE_FUNCPTR(FT_Outline_Done);
MAKE_FUNCPTR(FT_Outline_EmboldenXY);
MAKE_FUNCPTR(FT_Outline_Get_Bitmap);
MAKE_FUNCPTR(FT_Outline_New);
MAKE_FUNCPTR(FT_Outline_Transform);
MAKE_FUNCPTR(FT_Outline_Translate);
MAKE_FUNCPTR(FT_Set_Pixel_Sizes);
#undef MAKE_FUNCPTR

#define FaceFromObject(o) ((FT_Face)(uintptr_t)(o))

static void dw_msg(const char *a, const char *b)
{
    char buf[160];
    size_t n = 0;
    const char *s;
    for (s = "[NTDLL-DWRITE] "; *s && n < sizeof(buf) - 2; s++) buf[n++] = *s;
    for (s = a; s && *s && n < sizeof(buf) - 2; s++) buf[n++] = *s;
    for (s = b; s && *s && n < sizeof(buf) - 2; s++) buf[n++] = *s;
    buf[n++] = '\n';
    buf[n] = 0;
    myos_print(buf);
}

#ifdef MYOS_ARM64EC
extern void *myos_ec_dlopen(const char *name);
extern void *myos_ec_dlsym(void *module, const char *name);
static void *ft_module;
#define DW_FT_SYM(n) myos_ec_dlsym(ft_module, (n))
#else
#define DW_FT_SYM(n) myos_dlsym(ft_handle, (n))
#endif

static NTSTATUS process_attach(void *args)
{
    FT_Int major = 0, minor = 0, patch = 0;

    if (ft_state == 1) return DW_STATUS_SUCCESS;
    if (ft_state == -1) return DW_STATUS_UNSUCCESSFUL;
    ft_state = -1;

#ifdef MYOS_ARM64EC
    /* an ARM64EC module is loaded by ntdll's own loader (call checkers, exports behind x86-64
     * thunks: signal_arm64ec.c), not by the kernel's */
    ft_module = myos_ec_dlopen("FREETYPE.DLL");
    ft_handle = ft_module ? 1 : 0;
#else
    ft_handle = myos_dlopen("FREETYPE.DLL");
#endif
    if (ft_handle > 0) { extern void ntdll_myos_image_layout_changed(void); ntdll_myos_image_layout_changed(); }   /* VirtualQuery's image-free windows */
    if (ft_handle <= 0)
    {
        dw_msg("cannot load FREETYPE.DLL", "");
        return DW_STATUS_DLL_NOT_FOUND;
    }

#define LOAD_FUNCPTR(f) if (!(p##f = DW_FT_SYM(#f))) { dw_msg("missing FreeType export ", #f); return DW_STATUS_UNSUCCESSFUL; }
    LOAD_FUNCPTR(FT_Activate_Size)
    LOAD_FUNCPTR(FT_Done_Face)
    LOAD_FUNCPTR(FT_Done_FreeType)
    LOAD_FUNCPTR(FT_Done_Glyph)
    LOAD_FUNCPTR(FT_Done_Size)
    LOAD_FUNCPTR(FT_Get_Glyph)
    LOAD_FUNCPTR(FT_Glyph_Get_CBox)
    LOAD_FUNCPTR(FT_Glyph_Transform)
    LOAD_FUNCPTR(FT_Init_FreeType)
    LOAD_FUNCPTR(FT_Library_Version)
    LOAD_FUNCPTR(FT_Load_Glyph)
    LOAD_FUNCPTR(FT_Matrix_Multiply)
    LOAD_FUNCPTR(FT_MulDiv)
    LOAD_FUNCPTR(FT_New_Memory_Face)
    LOAD_FUNCPTR(FT_New_Size)
    LOAD_FUNCPTR(FT_Outline_Copy)
    LOAD_FUNCPTR(FT_Outline_Decompose)
    LOAD_FUNCPTR(FT_Outline_Done)
    LOAD_FUNCPTR(FT_Outline_EmboldenXY)
    LOAD_FUNCPTR(FT_Outline_Get_Bitmap)
    LOAD_FUNCPTR(FT_Outline_New)
    LOAD_FUNCPTR(FT_Outline_Transform)
    LOAD_FUNCPTR(FT_Outline_Translate)
    LOAD_FUNCPTR(FT_Set_Pixel_Sizes)
#undef LOAD_FUNCPTR

    if (pFT_Init_FreeType(&library) != 0)
    {
        dw_msg("FT_Init_FreeType failed", "");
        return DW_STATUS_UNSUCCESSFUL;
    }
    pFT_Library_Version(library, &major, &minor, &patch);
    ft_state = 1;
    return DW_STATUS_SUCCESS;
}

static NTSTATUS process_detach(void *args)
{
    if (ft_state == 1 && library) pFT_Done_FreeType(library);
    library = NULL;
    ft_state = 0;
    return DW_STATUS_SUCCESS;
}

/* FT_Load_Glyph with a fallback: some fonts (Liberation Serif Italic 2.1.5)
 * fail to load with the TrueType bytecode interpreter at certain sizes and
 * rendered as blank text; retry unhinted before giving up. */
static FT_Error load_glyph_lenient(FT_Face face, FT_UInt glyph, FT_Int32 flags)
{
    FT_Error err;
    /* Always render unhinted: with the TrueType bytecode interpreter the
     * Liberation 2.x faces produced bounding boxes but all-zero alpha
     * textures at some sizes (16 px every face, 20 px Serif Italic) ->
     * blank text in Firefox.  DirectWrite's natural modes are unhinted in
     * the vertical/horizontal sense anyway. */
    flags |= FT_LOAD_NO_HINTING;
    err = pFT_Load_Glyph(face, glyph, flags);
    if (err && !(flags & FT_LOAD_NO_HINTING))
    {
        FT_Error err2 = pFT_Load_Glyph(face, glyph, flags | FT_LOAD_NO_HINTING);
        static int logged;
        if (logged < 8)
        {
            char buf[160];
            logged++;
            _snprintf(buf, sizeof(buf) - 1, "[NTDLL-DWRITE] FT_Load_Glyph(%u, flags 0x%x) err=%d, unhinted err=%d (%s)\n",
                      (unsigned)glyph, (unsigned)flags, (int)err, (int)err2,
                      face->family_name ? face->family_name : "?");
            buf[sizeof(buf) - 1] = 0;
            myos_print(buf);
        }
        err = err2;
    }
    return err;
}

static FT_Size freetype_set_face_size(FT_Face face, FT_UInt emsize)
{
    FT_Size size;

    if (pFT_New_Size(face, &size)) return NULL;
    pFT_Activate_Size(size);
    if (pFT_Set_Pixel_Sizes(face, emsize, emsize))
    {
        pFT_Done_Size(size);
        return NULL;
    }
    return size;
}

static BOOL freetype_glyph_has_contours(FT_Face face)
{
    return face->glyph->format == FT_GLYPH_FORMAT_OUTLINE && face->glyph->outline.n_contours;
}

static NTSTATUS create_font_object(void *args)
{
    struct create_font_object_params *params = args;
    FT_Face face = NULL;

    *params->object = 0;        /* dwrite looks only at this: with nothing there it went on with what lay on its stack (Tor Browser, 2026-12-24) */
    if (ft_state != 1 && process_attach(NULL)) return DW_STATUS_UNSUCCESSFUL;
    if (pFT_New_Memory_Face(library, params->data, (FT_Long)params->size, params->index, &face) != FT_Err_Ok)
        return DW_STATUS_UNSUCCESSFUL;

    *params->object = (uintptr_t)face;
    return DW_STATUS_SUCCESS;
}

static NTSTATUS release_font_object(void *args)
{
    struct release_font_object_params *params = args;
    if (params->object) pFT_Done_Face(FaceFromObject(params->object));
    return DW_STATUS_SUCCESS;
}

static NTSTATUS get_design_glyph_metrics(void *args)
{
    struct get_design_glyph_metrics_params *params = args;
    FT_Face face = FaceFromObject(params->object);
    FT_Size size;

    if (!face || !(size = freetype_set_face_size(face, params->upem)))
        return DW_STATUS_UNSUCCESSFUL;

    if (!pFT_Load_Glyph(face, params->glyph, FT_LOAD_NO_SCALE))
    {
        FT_Glyph_Metrics *metrics = &face->glyph->metrics;

        params->metrics->leftSideBearing = metrics->horiBearingX;
        params->metrics->advanceWidth = metrics->horiAdvance;
        params->metrics->rightSideBearing = metrics->horiAdvance - metrics->horiBearingX - metrics->width;

        params->metrics->advanceHeight = metrics->vertAdvance;
        params->metrics->verticalOriginY = params->ascent;
        params->metrics->topSideBearing = params->ascent - metrics->horiBearingY;
        params->metrics->bottomSideBearing = metrics->vertAdvance - metrics->height - params->metrics->topSideBearing;

        if ((params->simulations & DWRITE_FONT_SIMULATIONS_BOLD) && freetype_glyph_has_contours(face))
        {
            if (params->metrics->advanceWidth)
                params->metrics->advanceWidth += (params->upem + 49) / 50;
        }
    }

    pFT_Done_Size(size);
    return DW_STATUS_SUCCESS;
}

/* ---- outline decomposition ------------------------------------------------ */

struct decompose_context
{
    struct dwrite_outline *outline;
    BOOL figure_started;
    BOOL move_to;
    FT_Vector origin;
};

static inline void ft_vector_to_d2d_point(const FT_Vector *v, D2D1_POINT_2F *p)
{
    p->x = v->x / 64.0f;
    p->y = v->y / 64.0f;
}

static int dwrite_outline_push_tag(struct dwrite_outline *outline, unsigned char tag)
{
    if (outline->tags.size < outline->tags.count + 1) return 1;
    outline->tags.values[outline->tags.count++] = tag;
    return 0;
}

static int dwrite_outline_push_points(struct dwrite_outline *outline, const D2D1_POINT_2F *points, unsigned int count)
{
    if (outline->points.size < outline->points.count + count) return 1;
    memcpy(&outline->points.values[outline->points.count], points, sizeof(*points) * count);
    outline->points.count += count;
    return 0;
}

static int decompose_beginfigure(struct decompose_context *ctxt)
{
    D2D1_POINT_2F point;
    int ret;

    if (!ctxt->move_to) return 0;

    ft_vector_to_d2d_point(&ctxt->origin, &point);
    if ((ret = dwrite_outline_push_tag(ctxt->outline, OUTLINE_BEGIN_FIGURE))) return ret;
    if ((ret = dwrite_outline_push_points(ctxt->outline, &point, 1))) return ret;

    ctxt->figure_started = TRUE;
    ctxt->move_to = FALSE;
    return 0;
}

static int decompose_move_to(const FT_Vector *to, void *user)
{
    struct decompose_context *ctxt = user;
    int ret;

    if (ctxt->figure_started)
    {
        if ((ret = dwrite_outline_push_tag(ctxt->outline, OUTLINE_END_FIGURE))) return ret;
        ctxt->figure_started = FALSE;
    }
    ctxt->move_to = TRUE;
    ctxt->origin = *to;
    return 0;
}

static int decompose_line_to(const FT_Vector *to, void *user)
{
    struct decompose_context *ctxt = user;
    D2D1_POINT_2F point;
    int ret;

    if (ctxt->move_to && !memcmp(to, &ctxt->origin, sizeof(*to))) return 0;

    ft_vector_to_d2d_point(to, &point);
    if ((ret = decompose_beginfigure(ctxt))) return ret;
    if ((ret = dwrite_outline_push_points(ctxt->outline, &point, 1))) return ret;
    if ((ret = dwrite_outline_push_tag(ctxt->outline, OUTLINE_LINE))) return ret;

    ctxt->origin = *to;
    return 0;
}

static int decompose_conic_to(const FT_Vector *control, const FT_Vector *to, void *user)
{
    struct decompose_context *ctxt = user;
    D2D1_POINT_2F points[3];
    FT_Vector cubic[3];
    int ret;

    if ((ret = decompose_beginfigure(ctxt))) return ret;

    cubic[0].x = (2 * control->x + 1) / 3;
    cubic[0].y = (2 * control->y + 1) / 3;
    cubic[1] = cubic[0];
    cubic[0].x += (ctxt->origin.x + 1) / 3;
    cubic[0].y += (ctxt->origin.y + 1) / 3;
    cubic[1].x += (to->x + 1) / 3;
    cubic[1].y += (to->y + 1) / 3;
    cubic[2] = *to;

    ft_vector_to_d2d_point(cubic, points);
    ft_vector_to_d2d_point(cubic + 1, points + 1);
    ft_vector_to_d2d_point(cubic + 2, points + 2);
    if ((ret = dwrite_outline_push_points(ctxt->outline, points, 3))) return ret;
    if ((ret = dwrite_outline_push_tag(ctxt->outline, OUTLINE_BEZIER))) return ret;
    ctxt->origin = *to;
    return 0;
}

static int decompose_cubic_to(const FT_Vector *control1, const FT_Vector *control2, const FT_Vector *to, void *user)
{
    struct decompose_context *ctxt = user;
    D2D1_POINT_2F points[3];
    int ret;

    if ((ret = decompose_beginfigure(ctxt))) return ret;

    ft_vector_to_d2d_point(control1, points);
    ft_vector_to_d2d_point(control2, points + 1);
    ft_vector_to_d2d_point(to, points + 2);
    ctxt->origin = *to;

    if ((ret = dwrite_outline_push_points(ctxt->outline, points, 3))) return ret;
    if ((ret = dwrite_outline_push_tag(ctxt->outline, OUTLINE_BEZIER))) return ret;
    return 0;
}

static int decompose_outline(FT_Outline *ft_outline, struct dwrite_outline *outline)
{
    static const FT_Outline_Funcs decompose_funcs =
    {
        decompose_move_to, decompose_line_to, decompose_conic_to, decompose_cubic_to, 0, 0
    };
    struct decompose_context context = { 0 };
    int ret;

    context.outline = outline;
    ret = pFT_Outline_Decompose(ft_outline, &decompose_funcs, &context);
    if (!ret && context.figure_started)
        ret = dwrite_outline_push_tag(outline, OUTLINE_END_FIGURE);
    return ret;
}

static void embolden_glyph_outline(FT_Outline *outline, FLOAT emsize)
{
    FT_Pos strength = pFT_MulDiv((FT_Long)emsize, 1 << 6, 24);
    pFT_Outline_EmboldenXY(outline, strength, 0);
}

static void embolden_glyph(FT_Glyph glyph, FLOAT emsize)
{
    FT_OutlineGlyph outline_glyph = (FT_OutlineGlyph)glyph;
    if (glyph->format != FT_GLYPH_FORMAT_OUTLINE) return;
    embolden_glyph_outline(&outline_glyph->outline, emsize);
}

static NTSTATUS get_glyph_outline(void *args)
{
    struct get_glyph_outline_params *params = args;
    FT_Face face = FaceFromObject(params->object);
    FT_Size size;

    if (!face || !(size = freetype_set_face_size(face, (FT_UInt)params->emsize)))
        return DW_STATUS_UNSUCCESSFUL;

    if (!load_glyph_lenient(face, params->glyph, FT_LOAD_NO_BITMAP))
    {
        FT_Outline *ft_outline = &face->glyph->outline;
        FT_Matrix m;

        if (params->outline->points.values)
        {
            if (params->simulations & DWRITE_FONT_SIMULATIONS_BOLD)
                embolden_glyph_outline(ft_outline, params->emsize);

            m.xx = 1 << 16;
            m.xy = (params->simulations & DWRITE_FONT_SIMULATIONS_OBLIQUE) ? (1 << 16) / 3 : 0;
            m.yx = 0;
            m.yy = -(1 << 16); /* flip Y axis */
            pFT_Outline_Transform(ft_outline, &m);

            decompose_outline(ft_outline, params->outline);
        }
        else
        {
            params->outline->points.count = ft_outline->n_points * 3;
            params->outline->tags.count = ft_outline->n_points + ft_outline->n_contours * 2;
        }
    }

    pFT_Done_Size(size);
    return DW_STATUS_SUCCESS;
}

static NTSTATUS get_glyph_count(void *args)
{
    struct get_glyph_count_params *params = args;
    FT_Face face = FaceFromObject(params->object);
    *params->count = face ? face->num_glyphs : 0;
    return DW_STATUS_SUCCESS;
}

static inline void ft_matrix_from_matrix_2x2(const MATRIX_2X2 *m, FT_Matrix *ft_matrix)
{
    ft_matrix->xx =  m->m11 * 0x10000;
    ft_matrix->xy = -m->m21 * 0x10000;
    ft_matrix->yx = -m->m12 * 0x10000;
    ft_matrix->yy =  m->m22 * 0x10000;
}

static BOOL get_glyph_transform(unsigned int simulations, const MATRIX_2X2 *m, FT_Matrix *ret)
{
    FT_Matrix ftm;

    ret->xx = 1 << 16; ret->xy = 0; ret->yx = 0; ret->yy = 1 << 16;

    if (!memcmp(m, &identity_2x2, sizeof(*m)) && !simulations) return FALSE;

    if (simulations & DWRITE_FONT_SIMULATIONS_OBLIQUE)
    {
        ftm.xx = 1 << 16; ftm.xy = (1 << 16) / 3; ftm.yx = 0; ftm.yy = 1 << 16;
        pFT_Matrix_Multiply(&ftm, ret);
    }

    ft_matrix_from_matrix_2x2(m, &ftm);
    pFT_Matrix_Multiply(&ftm, ret);
    return TRUE;
}

static NTSTATUS get_glyph_bbox(void *args)
{
    struct get_glyph_bbox_params *params = args;
    FT_Face face = FaceFromObject(params->object);
    FT_Glyph glyph = NULL;
    FT_BBox bbox = { 0 };
    BOOL needs_transform;
    FT_Matrix m;
    FT_Size size;

    SetRectEmpty(params->bbox);

    if (!face || !(size = freetype_set_face_size(face, (FT_UInt)params->emsize)))
        return DW_STATUS_UNSUCCESSFUL;

    needs_transform = FT_IS_SCALABLE(face) && get_glyph_transform(params->simulations, &params->m, &m);

    if (load_glyph_lenient(face, params->glyph, needs_transform ? FT_LOAD_NO_BITMAP : 0))
    {
        pFT_Done_Size(size);
        return DW_STATUS_UNSUCCESSFUL;
    }

    if (pFT_Get_Glyph(face->glyph, &glyph) || !glyph)
    {
        pFT_Done_Size(size);
        return DW_STATUS_UNSUCCESSFUL;
    }
    if (needs_transform)
    {
        if (params->simulations & DWRITE_FONT_SIMULATIONS_BOLD)
            embolden_glyph(glyph, params->emsize);
        pFT_Glyph_Transform(glyph, &m, NULL);
    }

    pFT_Glyph_Get_CBox(glyph, FT_GLYPH_BBOX_PIXELS, &bbox);
    pFT_Done_Glyph(glyph);
    pFT_Done_Size(size);

    SetRect(params->bbox, bbox.xMin, -bbox.yMax, bbox.xMax, -bbox.yMin);
    return DW_STATUS_SUCCESS;
}

static NTSTATUS render_glyph_bitmap(struct get_glyph_bitmap_params *params, FT_Glyph glyph, int aliased)
{
    const RECT *bbox = &params->bbox;
    int width = bbox->right - bbox->left;
    int height = bbox->bottom - bbox->top;

    *params->is_1bpp = aliased ? 1 : 0;

    if (glyph->format == FT_GLYPH_FORMAT_OUTLINE)
    {
        FT_OutlineGlyph outline = (FT_OutlineGlyph)glyph;
        const FT_Outline *src = &outline->outline;
        FT_Bitmap ft_bitmap;
        FT_Outline copy;

        ft_bitmap.width = width;
        ft_bitmap.rows = height;
        ft_bitmap.pitch = params->pitch;
        ft_bitmap.pixel_mode = aliased ? FT_PIXEL_MODE_MONO : FT_PIXEL_MODE_GRAY;
        ft_bitmap.buffer = params->bitmap;
        ft_bitmap.num_grays = 256;
        ft_bitmap.palette_mode = 0;
        ft_bitmap.palette = NULL;

        if (pFT_Outline_New(library, src->n_points, src->n_contours, &copy) == 0)
        {
            pFT_Outline_Copy(src, &copy);
            pFT_Outline_Translate(&copy, -bbox->left << 6, bbox->bottom << 6);
            if (aliased)
            {
                /* DWRITE_TEXTURE_ALIASED_1x1 (Firefox uses it when a font's gasp table forbids anti-aliasing at a size): FreeType's own
                 * drawing without smoothing; FREETYPE.DLL has it since 2026-12-24 (before: grey, in one buffer for all threads) */
                pFT_Outline_Get_Bitmap(library, &copy, &ft_bitmap);
            }
            else
                pFT_Outline_Get_Bitmap(library, &copy, &ft_bitmap);
            pFT_Outline_Done(library, &copy);
        }
    }
    else if (glyph->format == FT_GLYPH_FORMAT_BITMAP)
    {
        FT_Bitmap *ft_bitmap = &((FT_BitmapGlyph)glyph)->bitmap;
        BYTE *src = ft_bitmap->buffer, *dst = params->bitmap;
        int w = min(params->pitch, (int)((ft_bitmap->width + 7) >> 3));
        int h = min(height, (int)ft_bitmap->rows);

        while (h-- > 0)
        {
            memcpy(dst, src, w);
            src += ft_bitmap->pitch;
            dst += params->pitch;
        }
        *params->is_1bpp = 1;
    }
    else
        return DW_STATUS_NOT_IMPLEMENTED;

    return DW_STATUS_SUCCESS;
}

static NTSTATUS get_glyph_bitmap(void *args)
{
    struct get_glyph_bitmap_params *params = args;
    FT_Face face = FaceFromObject(params->object);
    BOOL needs_transform;
    NTSTATUS ret = DW_STATUS_UNSUCCESSFUL;
    FT_Glyph glyph = NULL;
    FT_Size size;
    FT_Matrix m;

    *params->is_1bpp = 0;

    if (!face || !(size = freetype_set_face_size(face, (FT_UInt)params->emsize)))
        return DW_STATUS_UNSUCCESSFUL;

    needs_transform = FT_IS_SCALABLE(face) && get_glyph_transform(params->simulations, &params->m, &m);

    if (!load_glyph_lenient(face, params->glyph, needs_transform ? FT_LOAD_NO_BITMAP : 0) &&
        !pFT_Get_Glyph(face->glyph, &glyph) && glyph)
    {
        if (needs_transform)
        {
            if (params->simulations & DWRITE_FONT_SIMULATIONS_BOLD)
                embolden_glyph(glyph, params->emsize);
            pFT_Glyph_Transform(glyph, &m, NULL);
        }

        ret = render_glyph_bitmap(params, glyph, params->mode == DWRITE_RENDERING_MODE1_ALIASED);
        pFT_Done_Glyph(glyph);
    }

    pFT_Done_Size(size);
    return ret;
}

static NTSTATUS get_glyph_advance(void *args)
{
    struct get_glyph_advance_params *params = args;
    FT_Face face = FaceFromObject(params->object);
    FT_Size size;

    *params->advance = 0;
    *params->has_contours = FALSE;

    if (!face || !(size = freetype_set_face_size(face, (FT_UInt)params->emsize)))
        return DW_STATUS_UNSUCCESSFUL;

    if (!load_glyph_lenient(face, params->glyph, params->mode == DWRITE_MEASURING_MODE_NATURAL ? FT_LOAD_NO_HINTING : 0))
    {
        *params->advance = face->glyph->advance.x >> 6;
        *params->has_contours = freetype_glyph_has_contours(face);
    }

    pFT_Done_Size(size);
    return DW_STATUS_SUCCESS;
}

/* ---- unixlib entry table (order = enum font_backend_funcs) --------------- */

typedef NTSTATUS (*dwrite_unix_entry_t)(void *args);

static const dwrite_unix_entry_t dwrite_unix_funcs[] =
{
    process_attach,
    process_detach,
    create_font_object,
    release_font_object,
    get_glyph_outline,
    get_glyph_count,
    get_glyph_advance,
    get_glyph_bbox,
    get_glyph_bitmap,
    get_design_glyph_metrics,
};

void *ntdll_dwrite_unix_handle(void)
{
    return (void *)dwrite_unix_funcs;
}

extern const char *myos_getenv(const char *name);

/* MYOS_NO_DWRITE=1 leaves dwrite.dll without a backend (blank text), which
 * is useful to bisect rendering problems against the pre-backend behaviour. */
int ntdll_dwrite_module_is_dwrite(void *module)
{
    const char *off = myos_getenv("MYOS_NO_DWRITE");
    if (off && off[0] == '1') return 0;
    return module && RtlFindExportedRoutineByName(module, "DWriteCreateFactory") != NULL;
}

NTSTATUS ntdll_dwrite_unix_call(unsigned int code, void *args)
{
    if (code >= sizeof(dwrite_unix_funcs) / sizeof(dwrite_unix_funcs[0])) return DW_STATUS_NOT_IMPLEMENTED;
    return dwrite_unix_funcs[code](args);
}
