/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* MyOS: the text of programs that know nothing of high resolutions, in the resolution of the screen (sharptext.h) - the
 * part that knows Wine's bitmaps and fonts.  Included by dibdrv/graphics.c.
 *
 * Works only in a program with windows that are enlarged (dce.c tells the scale), and only for text of outline fonts that
 * stands upright, in bitmaps of 24 or 32 bits.  MYOS_SHARP_TEXT=0 switches it off.
 *
 * The locks: sharp_font_lock is held while a font of the twin's size is looked for and its letters are made (that calls
 * GDI), twin_lock only while pixels are read and written.  Neither is held when the other is taken. */

#include "sharptext.h"

/* ---- twins ---- */

struct twin
{
    struct list  entry;
    struct sharp s;
    const BYTE  *memory, *end;          /* the bitmap's */
    SIZE_T       size;
};

#define MAX_TWINS 64

static struct list twins = LIST_INIT( twins );          /* the one used last comes first */
static pthread_mutex_t twin_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile LONG twin_count;
static SIZE_T twin_bytes;
static void *twin_work;                                 /* room for the ground of a text, kept */
static SIZE_T twin_work_size;
static int sharp_scale_from, sharp_scale_to;            /* 0 = no window of this program is enlarged */

extern const char *myos_getenv( const char * );

/* a window of this program is enlarged from one DPI to another */
void dibdrv_sharp_scale( UINT from, UINT to )
{
    static int off = -1;

    if (off < 0)
    {
        const char *value = myos_getenv( "MYOS_SHARP_TEXT" );
        off = value && value[0] == '0';
    }
    if (off || !from || to <= from) return;
    sharp_scale_from = from;
    sharp_scale_to = to;
}

static void delete_twin( struct twin *twin )
{
    void *memory = twin->s.hi;
    SIZE_T size = 0;

    list_remove( &twin->entry );
    twin_bytes -= twin->size;
    twin_count--;
    NtFreeVirtualMemory( GetCurrentProcess(), &memory, &size, MEM_RELEASE );
    free( twin );
}

/* The bitmap at this address goes away. */
void dibdrv_sharp_forget( const void *bits )
{
    struct twin *twin, *next;

    if (!twin_count || !bits) return;
    pthread_mutex_lock( &twin_lock );
    LIST_FOR_EACH_ENTRY_SAFE( twin, next, &twins, struct twin, entry )
        if ((const BYTE *)bits >= twin->memory && (const BYTE *)bits < twin->end) delete_twin( twin );
    pthread_mutex_unlock( &twin_lock );
}

/* the twin of a bitmap and the place of the dib's first pixel in it; twin_lock is held */
static struct twin *find_twin( const dib_info *dib, int *x, int *y )
{
    const BYTE *bits = dib->bits.ptr;
    struct twin *twin;
    ptrdiff_t diff;

    if (!bits) return NULL;
    LIST_FOR_EACH_ENTRY( twin, &twins, struct twin, entry )
    {
        if (bits < twin->memory || bits >= twin->end) continue;
        if (dib->stride != twin->s.stride || dib->bit_count != twin->s.bytes * 8) return NULL;  /* seen with other eyes */
        diff = bits - twin->s.lines;
        *y = diff / dib->stride;
        diff -= (ptrdiff_t)*y * dib->stride;
        if (*y < 0 || diff < 0) return NULL;
        *x = diff / twin->s.bytes;
        if (twins.next != &twin->entry)
        {
            list_remove( &twin->entry );
            list_add_head( &twins, &twin->entry );
        }
        return twin;
    }
    return NULL;
}

static BOOL can_have_twin( const dib_info *dib )
{
    return sharp_scale_to && dib->bits.ptr && (dib->funcs == &funcs_8888 || dib->funcs == &funcs_24) &&
           dib->width >= 8 && dib->height >= 8 && dib->width <= 16384 && dib->height <= 16384;
}

static struct twin *add_twin( const dib_info *dib )
{
    const SIZE_T limit = NtCurrentTeb()->WowTebOffset ? 0x10000000 : 0x40000000;
    struct twin *twin;
    void *memory = NULL;
    SIZE_T size;

    if (!can_have_twin( dib )) return NULL;
    size = sh_size( dib->width, dib->height, sharp_scale_from, sharp_scale_to );
    if (size > limit / 2) return NULL;
    while (twin_count && (twin_count >= MAX_TWINS || twin_bytes + size > limit))
        delete_twin( LIST_ENTRY( list_tail( &twins ), struct twin, entry ));

    if (!(twin = malloc( sizeof(*twin) ))) return NULL;
    /* fresh pages are zero and become real only where something is drawn */
    if (NtAllocateVirtualMemory( GetCurrentProcess(), &memory, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE ))
    {
        free( twin );
        return NULL;
    }
    sh_init( &twin->s, memory, dib->bits.ptr, dib->width, dib->height, dib->stride, dib->bit_count / 8,
             sharp_scale_from, sharp_scale_to );
    twin->memory = dib->stride > 0 ? dib->bits.ptr : (BYTE *)dib->bits.ptr + (ptrdiff_t)(dib->height - 1) * dib->stride;
    twin->end = twin->memory + (SIZE_T)dib->height * abs( dib->stride );
    twin->size = size;
    twin_bytes += size;
    twin_count++;
    list_add_head( &twins, &twin->entry );
    return twin;
}

/* a rectangle of a dib as one of its bitmap, given the place of the dib's first pixel there */
static BOOL twin_rect( const struct twin *twin, const dib_info *dib, int x, int y, const RECT *rect, RECT *out )
{
    out->left   = max( rect->left + dib->rect.left + x, 0 );
    out->top    = max( rect->top + dib->rect.top + y, 0 );
    out->right  = min( rect->right + dib->rect.left + x, twin->s.width );
    out->bottom = min( rect->bottom + dib->rect.top + y, twin->s.height );
    return out->left < out->right && out->top < out->bottom;
}

enum twin_event { TWIN_LOOK, TWIN_FILLED, TWIN_TURNED };

/* TWIN_LOOK: something is about to be drawn there whose exact effect the twin is told afterwards.
 * TWIN_FILLED: these rectangles have other contents now.  TWIN_TURNED: bits of their pixels were turned round. */
static void tell_twin( const dib_info *dib, int count, const RECT *rects, enum twin_event event )
{
    struct twin *twin;
    int i, x, y;
    RECT rc;

    if (!twin_count) return;
    pthread_mutex_lock( &twin_lock );
    if ((twin = find_twin( dib, &x, &y )))
    {
        for (i = 0; i < count; i++)
        {
            if (!twin_rect( twin, dib, x, y, &rects[i], &rc )) continue;
            if (event == TWIN_LOOK) sh_refresh( &twin->s, rc.left, rc.top, rc.right, rc.bottom );
            else if (event == TWIN_FILLED) sh_drop( &twin->s, rc.left, rc.top, rc.right, rc.bottom );
            else sh_invert( &twin->s, rc.left, rc.top, rc.right, rc.bottom );
        }
    }
    pthread_mutex_unlock( &twin_lock );
}

static inline BOOL turns_bits( int rop2 )
{
    return rop2 == R2_XORPEN || rop2 == R2_NOT || rop2 == R2_NOTXORPEN;
}

/* around everything that draws with an operation which turns bits (a caret, a selection, a dotted frame) */
void dibdrv_sharp_before( const dib_info *dib, int count, const RECT *rects, int rop2 )
{
    if (twin_count && turns_bits( rop2 )) tell_twin( dib, count, rects, TWIN_LOOK );
}

void dibdrv_sharp_after( const dib_info *dib, int count, const RECT *rects, int rop2, BOOL all )
{
    if (!twin_count) return;
    if (turns_bits( rop2 )) tell_twin( dib, count, rects, TWIN_TURNED );
    else if (all && (rop2 == R2_COPYPEN || rop2 == R2_BLACK || rop2 == R2_WHITE)) tell_twin( dib, count, rects, TWIN_FILLED );
}

/* A picture is copied from bitmap to bitmap, pixel by pixel: before and after that. */
void dibdrv_sharp_copy_from( const dib_info *src, const RECT *src_rect )
{
    if (twin_count) tell_twin( src, 1, src_rect, TWIN_LOOK );
}

void dibdrv_sharp_copied( const dib_info *dst, const RECT *dst_rect, const dib_info *src, const RECT *src_rect,
                          const struct clipped_rects *clipped )
{
    int sx, sy, dx, dy, i, step, offset_x, offset_y;
    struct twin *from, *to;
    unsigned int *line = NULL;
    RECT rc, part;

    if (!twin_count) return;
    pthread_mutex_lock( &twin_lock );
    from = find_twin( src, &sx, &sy );
    if (from && (!twin_rect( from, src, sx, sy, src_rect, &rc ) || !sh_any( &from->s, rc.left, rc.top, rc.right, rc.bottom )))
        from = NULL;
    to = find_twin( dst, &dx, &dy );
    if (!to && from && dst->width > 0)
    {
        /* making room may have taken the source's */
        if ((to = add_twin( dst )) && !(from = find_twin( src, &sx, &sy ))) goto done;
        dx = dy = 0;
    }
    if (!to) goto done;
    if (from && (from->s.from != to->s.from || from->s.to != to->s.to)) from = NULL;
    if (from) line = malloc( (sh_at( &to->s, to->s.width ) + 2) * sizeof(*line) );

    /* from a place in the target's bitmap to that in the source's */
    offset_x = src->rect.left + sx + src_rect->left - (dst->rect.left + dx + dst_rect->left);
    offset_y = src->rect.top + sy + src_rect->top - (dst->rect.top + dy + dst_rect->top);

    /* within one bitmap in the order the pixels were copied (bitblt.c copy_rect) */
    i = 0;
    step = 1;
    if (from == to && (offset_y < 0 || (!offset_y && offset_x < 0))) i = clipped->count - 1, step = -1;
    for (; i >= 0 && i < clipped->count; i += step)
    {
        if (!twin_rect( to, dst, dx, dy, &clipped->rects[i], &rc )) continue;
        part = rc;
        if (from)
        {
            part.left   = max( part.left, -offset_x );
            part.top    = max( part.top, -offset_y );
            part.right  = min( part.right, from->s.width - offset_x );
            part.bottom = min( part.bottom, from->s.height - offset_y );
        }
        if (!line || !EqualRect( &part, &rc ) || (from == to && clipped->count > 1 && offset_x && offset_y))
        {
            sh_drop( &to->s, rc.left, rc.top, rc.right, rc.bottom );
            continue;
        }
        sh_copy( &to->s, rc.left, rc.top, &from->s, rc.left + offset_x, rc.top + offset_y,
                 rc.right - rc.left, rc.bottom - rc.top, line );
    }
done:
    pthread_mutex_unlock( &twin_lock );
    free( line );
}

/* A part of a picture was copied into one of its size and another format: what is copied from there goes on with its text. */
void dibdrv_sharp_converted( const BITMAPINFO *src_info, const void *src_bits, const RECT *rect,
                             const BITMAPINFO *dst_info, const void *dst_bits )
{
    struct clipped_rects all;
    dib_info src, dst;
    RECT rc;

    if (!twin_count || !src_bits) return;
    init_dib_info_from_bitmapinfo( &src, src_info, (void *)src_bits );
    init_dib_info_from_bitmapinfo( &dst, dst_info, (void *)dst_bits );
    SetRect( &rc, 0, 0, dst.width, dst.height );
    all.count = 1;
    all.rects = &rc;
    dibdrv_sharp_copy_from( &src, rect );
    dibdrv_sharp_copied( &dst, &rc, &src, rect, &all );
}

/* The picture of a window was enlarged into out, whose first pixel is the pixel (dst->left, dst->top) of the whole. */
void dibdrv_sharp_show( const void *bits, UINT from, UINT to, DWORD *out, int out_stride, const RECT *dst )
{
    struct twin *twin;

    if (!twin_count) return;
    pthread_mutex_lock( &twin_lock );
    LIST_FOR_EACH_ENTRY( twin, &twins, struct twin, entry )
    {
        if ((const BYTE *)bits < twin->memory || (const BYTE *)bits >= twin->end) continue;
        if (twin->s.from == from && twin->s.to == to)
        {
            sh_refresh( &twin->s, sh_from( &twin->s, dst->left ), sh_from( &twin->s, dst->top ),
                        sh_from( &twin->s, dst->right ) + 1, sh_from( &twin->s, dst->bottom ) + 1 );
            sh_show( &twin->s, (unsigned int *)out, out_stride, dst->left, dst->top, dst->right, dst->bottom );
        }
        break;
    }
    pthread_mutex_unlock( &twin_lock );
}

/* ---- fonts of the twin's size ---- */

struct sharp_font
{
    struct list         entry;
    LOGFONTW            lf;             /* the program's */
    XFORM               xform;
    UINT                aa_flags;
    INT                 mode;
    int                 from, to;
    HDC                 hdc;
    HFONT               hfont;
    struct cached_font *font;           /* NULL: its text stays as it is */
};

#define MAX_SHARP_FONTS 48

static struct list sharp_fonts = LIST_INIT( sharp_fonts );
static pthread_mutex_t sharp_font_lock = PTHREAD_MUTEX_INITIALIZER;
static int sharp_font_count;

static void make_sharp_font( DC *dc, const struct cached_font *font, struct sharp_font *sharp )
{
    static const WCHAR sansW[]  = {'L','i','b','e','r','a','t','i','o','n',' ','S','a','n','s',0};
    static const WCHAR serifW[] = {'L','i','b','e','r','a','t','i','o','n',' ','S','e','r','i','f',0};
    static const WCHAR monoW[]  = {'L','i','b','e','r','a','t','i','o','n',' ','M','o','n','o',0};
    double scale = fabs( sharp->xform.eM22 ) * sharp->to / sharp->from;
    LOGFONTW lf = sharp->lf;
    UINT aa_flags = sharp->aa_flags;
    TEXTMETRICW tm;
    DC *hi;

    if (lf.lfEscapement || lf.lfOrientation || sharp->xform.eM12 || sharp->xform.eM21 ||
        sharp->xform.eM11 <= 0 || sharp->xform.eM22 <= 0) return;
    if (sharp->mode == GM_ADVANCED && fabs( sharp->xform.eM11 - sharp->xform.eM22 ) > 0.001 * sharp->xform.eM22) return;
    if (!NtGdiGetTextMetricsW( dc->hSelf, &tm, 0 )) return;

    if (!(tm.tmPitchAndFamily & TMPF_TRUETYPE))
    {
        /* a font of fixed pictures ("MS Sans Serif" ...): letters of an outline font of its kind */
        const WCHAR *face = !(tm.tmPitchAndFamily & TMPF_FIXED_PITCH) ? monoW : (tm.tmPitchAndFamily & 0xf0) == FF_ROMAN ? serifW : sansW;
        if (tm.tmCharSet == SYMBOL_CHARSET || tm.tmCharSet == OEM_CHARSET) return;
        wcscpy( lf.lfFaceName, face );
        lf.lfHeight = -(tm.tmHeight - tm.tmInternalLeading);
        lf.lfWidth = 0;
        lf.lfWeight = tm.tmWeight;
        lf.lfItalic = tm.tmItalic;
        lf.lfOutPrecision = OUT_TT_ONLY_PRECIS;
        lf.lfQuality = DEFAULT_QUALITY;
        if (aa_flags == GGO_BITMAP) aa_flags = GGO_GRAY4_BITMAP;
    }
    else if (!lf.lfHeight) lf.lfHeight = -(tm.tmHeight - tm.tmInternalLeading);

    lf.lfHeight = GDI_ROUND( lf.lfHeight * scale );
    lf.lfWidth = GDI_ROUND( lf.lfWidth * scale );
    if (!lf.lfHeight || abs( lf.lfHeight ) > 2000) return;

    if (!(sharp->hdc = NtGdiCreateCompatibleDC( 0 ))) return;
    if (!(sharp->hfont = NtGdiHfontCreate( &lf, sizeof(lf), 0, 0, NULL ))) return;
    NtGdiSelectFont( sharp->hdc, sharp->hfont );
    if (!NtGdiGetTextMetricsW( sharp->hdc, &tm, 0 ) || !(tm.tmPitchAndFamily & TMPF_TRUETYPE)) return;
    if (!(hi = get_dc_ptr( sharp->hdc ))) return;
    sharp->font = add_cached_font( hi, sharp->hfont, aa_flags );
    release_dc_ptr( hi );
}

static void delete_sharp_font( struct sharp_font *sharp )
{
    list_remove( &sharp->entry );
    sharp_font_count--;
    if (sharp->font) release_cached_font( sharp->font );
    if (sharp->hdc) NtGdiDeleteObjectApp( sharp->hdc );
    if (sharp->hfont) NtGdiDeleteObjectApp( sharp->hfont );
    free( sharp );
}

/* sharp_font_lock is held */
static struct sharp_font *get_sharp_font( DC *dc, const struct cached_font *font )
{
    struct sharp_font *sharp;

    LIST_FOR_EACH_ENTRY( sharp, &sharp_fonts, struct sharp_font, entry )
    {
        if (sharp->aa_flags != font->aa_flags || sharp->from != sharp_scale_from || sharp->to != sharp_scale_to ||
            sharp->mode != dc->attr->graphics_mode || memcmp( &sharp->xform, &font->xform, sizeof(sharp->xform) ) ||
            memcmp( &sharp->lf, &font->lf, FIELD_OFFSET( LOGFONTW, lfFaceName )) ||
            wcsicmp( sharp->lf.lfFaceName, font->lf.lfFaceName )) continue;
        list_remove( &sharp->entry );
        list_add_head( &sharp_fonts, &sharp->entry );
        return sharp;
    }
    while (sharp_font_count >= MAX_SHARP_FONTS)
        delete_sharp_font( LIST_ENTRY( list_tail( &sharp_fonts ), struct sharp_font, entry ));

    if (!(sharp = calloc( 1, sizeof(*sharp) ))) return NULL;
    sharp->lf       = font->lf;
    sharp->xform    = font->xform;
    sharp->aa_flags = font->aa_flags;
    sharp->mode     = dc->attr->graphics_mode;
    sharp->from     = sharp_scale_from;
    sharp->to       = sharp_scale_to;
    list_add_head( &sharp_fonts, &sharp->entry );
    sharp_font_count++;
    make_sharp_font( dc, font, sharp );
    return sharp;
}

/* ---- text ---- */

struct sharp_glyph
{
    struct cached_glyph *glyph;         /* of the twin's font */
    int    start;                       /* where the program put it */
    double x;                           /* where it goes: in the program's pixels, with fractions */
};

struct sharp_text
{
    struct cached_font *font;           /* the twin's */
    UINT count;
    int  y;                             /* base line */
    RECT rect;                          /* what the letters cover, with room around them */
    struct sharp_glyph *glyphs, buffer[100];
};

/* The program puts its letters on whole pixels of its own, each up to half a pixel beside the right place: at the
 * screen's resolution that would show.  So the letters of a word follow each other as the font wants it, and only the word
 * begins and ends where the program's does - unless it spaces the letters itself. */
static void place_letters( struct sharp_text *text, int end, double scale )
{
    UINT first, last, i;

    for (first = 0; first < text->count; first = last)
    {
        double width = 0, room, extra, x, furthest = 0;
        struct sharp_glyph *g = text->glyphs + first;

        for (last = first; last < text->count; last++)
        {
            struct cached_glyph *glyph = text->glyphs[last].glyph;
            BOOL blank = !glyph || !glyph->metrics.gmBlackBoxX;
            if (blank && last > first) break;
            width += glyph ? glyph->metrics.gmCellIncX : 0;
            if (blank) { last++; break; }
        }
        room = (last < text->count ? text->glyphs[last].start : end) - g->start;
        extra = (room * scale - width) / (last - first);

        x = g->start * scale + extra / 2;
        for (i = 0; i < last - first; i++)
        {
            g[i].x = x / scale;
            furthest = max( furthest, fabs( g[i].x - g[i].start ));
            x += (g[i].glyph ? g[i].glyph->metrics.gmCellIncX : 0) + extra;
        }
        if (furthest <= 1.6) continue;
        for (i = 0; i < last - first; i++)
        {
            int next = first + i + 1 < text->count ? g[i + 1].start : end;
            width = g[i].glyph ? g[i].glyph->metrics.gmCellIncX : 0;
            g[i].x = g[i].start + (next - g[i].start - width / scale) / 2;
        }
    }
}

/* What is needed to draw this text in the twin; FALSE when it cannot be. */
static BOOL prepare_sharp_text( DC *dc, dibdrv_physdev *pdev, int x, int y, UINT flags, const WCHAR *str, UINT count,
                                const INT *dx, struct sharp_text *text )
{
    struct sharp_font *sharp;
    struct cached_glyph *glyph;
    BOOL ret = FALSE;
    RECT box;
    UINT i;

    text->glyphs = text->buffer;
    if (!count || count > 4096 || !can_have_twin( &pdev->dib )) return FALSE;
    if (count > ARRAY_SIZE( text->buffer ) && !(text->glyphs = malloc( count * sizeof(*text->glyphs) ))) return FALSE;

    /* where render_string puts the letters */
    text->count = count;
    text->y = y;
    reset_bounds( &text->rect );
    for (i = 0; i < count; i++)
    {
        text->glyphs[i].start = x;
        if (!(glyph = get_cached_glyph( pdev->font, str[i], flags )) &&
            !(glyph = cache_glyph_bitmap( dc->hSelf, pdev->font, str[i], flags ))) continue;
        if (glyph->metrics.gmBlackBoxX && glyph->metrics.gmBlackBoxY)
        {
            box.left   = x + glyph->metrics.gmptGlyphOrigin.x;
            box.top    = y - glyph->metrics.gmptGlyphOrigin.y;
            box.right  = box.left + glyph->metrics.gmBlackBoxX;
            box.bottom = box.top + glyph->metrics.gmBlackBoxY;
            add_bounds_rect( &text->rect, &box );
        }
        if (!dx)
        {
            if (glyph->metrics.gmCellIncY) goto done;
            x += glyph->metrics.gmCellIncX;
        }
        else if (flags & ETO_PDY)
        {
            if (dx[i * 2 + 1]) goto done;
            x += dx[i * 2];
        }
        else x += dx[i];
    }
    if (IsRectEmpty( &text->rect )) goto done;
    text->rect.left   -= SH_MARGIN + 1;
    text->rect.right  += SH_MARGIN + 1;
    text->rect.top    -= SH_MARGIN;
    text->rect.bottom += SH_MARGIN;

    pthread_mutex_lock( &sharp_font_lock );
    if ((sharp = get_sharp_font( dc, pdev->font )) && sharp->font)
    {
        text->font = sharp->font;
        InterlockedIncrement( &text->font->ref );
        for (i = 0; i < count; i++)
            if (!(text->glyphs[i].glyph = get_cached_glyph( sharp->font, str[i], flags )))
                text->glyphs[i].glyph = cache_glyph_bitmap( sharp->hdc, sharp->font, str[i], flags );
        ret = TRUE;
    }
    pthread_mutex_unlock( &sharp_font_lock );
    if (ret) place_letters( text, x, (double)sharp_scale_to / sharp_scale_from );

done:
    if (!ret && text->glyphs != text->buffer) free( text->glyphs );
    return ret;
}

/* before the program's text is drawn: the ground for it */
static void begin_sharp_text( const dib_info *dib, const struct clipped_rects *clipped, const struct sharp_text *text )
{
    struct twin *twin;
    SIZE_T size;
    int i, x, y;
    RECT rc;

    pthread_mutex_lock( &twin_lock );
    if (!(twin = find_twin( dib, &x, &y )))
    {
        twin = add_twin( dib );
        x = y = 0;
    }
    for (i = 0; twin && i < clipped->count; i++)
    {
        if (!intersect_rect( &rc, &clipped->rects[i], &text->rect )) continue;
        if (!twin_rect( twin, dib, x, y, &rc, &rc )) continue;
        sh_refresh( &twin->s, rc.left, rc.top, rc.right, rc.bottom );
        if ((size = sh_ground_size( &twin->s, rc.left, rc.top, rc.right, rc.bottom )) > twin_work_size)
        {
            free( twin_work );
            twin_work_size = (twin_work = malloc( size )) ? size : 0;
            if (!twin_work) continue;
        }
        sh_ground( &twin->s, rc.left, rc.top, rc.right, rc.bottom, twin_work );
    }
    pthread_mutex_unlock( &twin_lock );
}

/* after it: the text once more, in the twin */
static void end_sharp_text( DC *dc, const dib_info *dib, const struct clipped_rects *clipped, struct sharp_text *text )
{
    BITMAPINFO info = {{ sizeof(info.bmiHeader), 1, -1, 1, 32, BI_RGB }};
    dib_info hi, glyph_dib = {0};
    struct font_intensities intensity;
    struct clipped_rects part;
    struct twin *twin;
    DWORD color;
    RECT rc, hi_rc;
    int i, x, y;
    UINT k;

    init_dib_info_from_bitmapinfo( &hi, &info, &info );
    color = get_pixel_color( dc, &hi, dc->attr->text_color, TRUE );
    glyph_dib.bit_count = get_glyph_depth( text->font->aa_flags );
    if (glyph_dib.bit_count == 32) intensity.gamma_ramp = dc->font_gamma_ramp;
    else get_aa_ranges( hi.funcs->pixel_to_colorref( &hi, color ), intensity.ranges );

    pthread_mutex_lock( &twin_lock );
    twin = find_twin( dib, &x, &y );
    for (i = 0; twin && i < clipped->count; i++)
    {
        const double scale = (double)twin->s.to / twin->s.from;

        if (!intersect_rect( &rc, &clipped->rects[i], &text->rect )) continue;
        if (!twin_rect( twin, dib, x, y, &rc, &rc )) continue;
        hi_rc.left   = sh_at( &twin->s, rc.left );
        hi_rc.top    = sh_at( &twin->s, rc.top );
        hi_rc.right  = sh_at( &twin->s, rc.right );
        hi_rc.bottom = sh_at( &twin->s, rc.bottom );
        part.count = 1;
        part.rects = &hi_rc;
        hi.width       = hi.rect.right = twin->s.hi_width;
        hi.height      = hi.rect.bottom = twin->s.hi_height;
        hi.stride      = twin->s.hi_width * 4;
        hi.bits.ptr    = twin->s.hi;

        for (k = 0; k < text->count; k++)
        {
            struct cached_glyph *glyph = text->glyphs[k].glyph;
            if (!glyph || !glyph->metrics.gmBlackBoxX) continue;
            glyph_dib.width       = glyph_dib.rect.right = glyph->metrics.gmBlackBoxX;
            glyph_dib.height      = glyph_dib.rect.bottom = glyph->metrics.gmBlackBoxY;
            glyph_dib.stride      = get_dib_stride( glyph->metrics.gmBlackBoxX, glyph_dib.bit_count );
            glyph_dib.bits.ptr    = glyph->bits;
            draw_glyph( &hi, (int)floor( (text->glyphs[k].x + dib->rect.left + x) * scale + 0.5 ),
                        (int)floor( (text->y + dib->rect.top + y) * scale + 0.5 ),
                        &glyph->metrics, &glyph_dib, color, &intensity, &part, NULL );
        }
        sh_count( &twin->s, rc.left, rc.top, rc.right, rc.bottom );
    }
    pthread_mutex_unlock( &twin_lock );
    release_cached_font( text->font );
    if (text->glyphs != text->buffer) free( text->glyphs );
}
