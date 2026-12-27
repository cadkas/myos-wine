/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* MyOS: the text of programs that know nothing of high resolutions, in the resolution of the screen.
 *
 * Such a program draws for 96 dots per inch and its picture is enlarged (dce.c scaled_surface): letters look washed out.
 * So a bitmap that text is written into gets a twin in the screen's resolution.  The text is drawn there once more with a
 * font of that size (dibdrv/graphics.c), copies from bitmap to bitmap take it along (dibdrv/bitblt.c), and what is shown
 * is the enlarged picture with the twin's pixels wherever those count.
 *
 * The bitmap stays what is true.  For each of its pixels the twin knows whether its own ones count there and what the
 * bitmap looked like when they were drawn (seen).  A program may draw whatever it likes, or write into the memory
 * itself: where a pixel has changed, the twin's pixels around it count no longer and the enlarged picture shows.
 *
 * This file is only the arithmetic, it knows nothing of Wine.  Host test: build/sharptext_host/run.sh. */
#ifndef MYOS_SHARPTEXT_H
#define MYOS_SHARPTEXT_H

#include "stretch32.h"

struct sharp
{
    const unsigned char *lines;         /* first line of the bitmap */
    int width, height, stride;          /* of the bitmap; the stride is negative when its last line comes first */
    int bytes;                          /* 4 or 3 for each of its pixels */
    int from, to;                       /* the twin is to / from times as large */
    int hi_width, hi_height;
    unsigned int *hi;                   /* the twin: hi_width * hi_height pixels */
    unsigned int *seen;                 /* width * height: the bitmap's pixels when the twin's were drawn */
    unsigned char *counts;              /* width * height: 1 = the twin's pixels count here */
    int left, top, right, bottom;       /* outside of this none counts */
};

#define SH_REACH_X 2                    /* a letter of the twin may lie this far beside the bitmap's */
#define SH_REACH_Y 1
#define SH_MARGIN  2                    /* room around a text: so far the enlarged picture mixes its pixels */

/* The twin's pixels [sh_at( p ), sh_at( p + 1 )) belong to pixel p of the bitmap, sh_from is the way back. */
static inline int sh_at( const struct sharp *s, int p )
{
    return (int)((2LL * s->to * p + s->from - 1) / (2LL * s->from));
}

static inline int sh_from( const struct sharp *s, int q )
{
    return (int)((2LL * q + 1) * s->from / (2LL * s->to));
}

static inline const unsigned char *sh_line( const struct sharp *s, int y )
{
    return s->lines + (long long)y * s->stride;
}

static inline unsigned int sh_pixel( const struct sharp *s, const unsigned char *line, int x )
{
    if (s->bytes == 4) return ((const unsigned int *)line)[x] & 0xffffff;
    line += 3 * x;
    return line[0] | line[1] << 8 | line[2] << 16;
}

/* bytes of memory for a twin (zeroed), which sh_init lays out */
static inline unsigned long long sh_size( int width, int height, int from, int to )
{
    struct sharp s;
    s.from = from; s.to = to;
    return (unsigned long long)sh_at( &s, width ) * sh_at( &s, height ) * 4 + (unsigned long long)width * height * 5;
}

static inline void sh_init( struct sharp *s, void *memory, const void *lines, int width, int height, int stride, int bytes,
                            int from, int to )
{
    s->lines = lines;
    s->width = width;
    s->height = height;
    s->stride = stride;
    s->bytes = bytes;
    s->from = from;
    s->to = to;
    s->hi_width = sh_at( s, width );
    s->hi_height = sh_at( s, height );
    s->hi = memory;
    s->seen = s->hi + (unsigned long long)s->hi_width * s->hi_height;
    s->counts = (unsigned char *)(s->seen + (unsigned long long)width * height);
    s->left = s->top = s->right = s->bottom = 0;
}

/* what of a rectangle may have pixels that count */
static inline int sh_clip( const struct sharp *s, int *left, int *top, int *right, int *bottom )
{
    if (*left < s->left) *left = s->left;
    if (*top < s->top) *top = s->top;
    if (*right > s->right) *right = s->right;
    if (*bottom > s->bottom) *bottom = s->bottom;
    return *left < *right && *top < *bottom;
}

static inline int sh_any( const struct sharp *s, int left, int top, int right, int bottom )
{
    int y;
    if (!sh_clip( s, &left, &top, &right, &bottom )) return 0;
    for (y = top; y < bottom; y++)
        if (memchr( s->counts + (long long)y * s->width + left, 1, right - left )) return 1;
    return 0;
}

static inline void sh_grow( struct sharp *s, int left, int top, int right, int bottom )
{
    if (s->left >= s->right) { s->left = left; s->top = top; s->right = right; s->bottom = bottom; return; }
    if (left < s->left) s->left = left;
    if (top < s->top) s->top = top;
    if (right > s->right) s->right = right;
    if (bottom > s->bottom) s->bottom = bottom;
}

/* Where the bitmap has changed since, the twin's pixels around it count no longer.  Before anything else is done with a
 * part of the twin; the rectangle may reach over the edges. */
static void sh_refresh( struct sharp *s, int left, int top, int right, int bottom )
{
    int x, y, i, j, changed = 0;

    left -= SH_REACH_X; right += SH_REACH_X;
    top -= SH_REACH_Y; bottom += SH_REACH_Y;
    if (!sh_clip( s, &left, &top, &right, &bottom )) return;
    for (y = top; y < bottom; y++)
    {
        unsigned char *counts = s->counts + (long long)y * s->width;
        const unsigned int *seen = s->seen + (long long)y * s->width;
        const unsigned char *line = sh_line( s, y );
        for (x = left; x < right; x++)
            if (counts[x] && sh_pixel( s, line, x ) != seen[x]) counts[x] = 2, changed = 1;
    }
    if (!changed) return;
    for (y = top; y < bottom; y++)
    {
        unsigned char *counts = s->counts + (long long)y * s->width;
        for (x = left; x < right; x++)
        {
            if (counts[x] != 2) continue;
            for (j = y > SH_REACH_Y ? y - SH_REACH_Y : 0; j <= y + SH_REACH_Y && j < s->height; j++)
                for (i = x > SH_REACH_X ? x - SH_REACH_X : 0; i <= x + SH_REACH_X && i < s->width; i++)
                    if (s->counts[(long long)j * s->width + i] == 1) s->counts[(long long)j * s->width + i] = 0;
            counts[x] = 0;
        }
    }
}

/* The enlarged picture as ground for a text: into the twin's pixels that do not count.  The rectangle lies in the bitmap;
 * memory for the work is the caller's (sh_ground_size). */
static inline unsigned int sh_ground_size( const struct sharp *s, int left, int top, int right, int bottom )
{
    int w = sh_at( s, right ) - sh_at( s, left ), h = sh_at( s, bottom ) - sh_at( s, top );
    return (unsigned int)((right - left + 2 * SH_MARGIN + 2) * (bottom - top + 2 * SH_MARGIN + 2) + w * h) * 4 +
           st32_sharp_work_size( 0, w );
}

static void sh_ground( struct sharp *s, int left, int top, int right, int bottom, void *memory )
{
    int l = left > SH_MARGIN ? left - SH_MARGIN : 0, t = top > SH_MARGIN ? top - SH_MARGIN : 0;
    int r = right + SH_MARGIN < s->width ? right + SH_MARGIN : s->width;
    int b = bottom + SH_MARGIN < s->height ? bottom + SH_MARGIN : s->height;
    int w = r - l, h = b - t, x0 = sh_at( s, left ), y0 = sh_at( s, top ), hw = sh_at( s, right ) - x0, hh = sh_at( s, bottom ) - y0;
    unsigned int *lo = memory, *hi = lo + (long long)w * h, first = 0, differ = 0;
    int x, y, i, j;

    for (y = 0; y < h; y++)
    {
        const unsigned char *line = sh_line( s, t + y );
        for (x = 0; x < w; x++)
        {
            unsigned int p = lo[(long long)y * w + x] = sh_pixel( s, line, l + x );
            if (!x && !y) first = p;
            differ |= p ^ first;
        }
    }
    if (differ && w >= 2 && h >= 2)
    {
        struct st32_axis ax, ay;
        ax.inc = ay.inc = ((long long)s->from << 16) / s->to;
        ax.start = ax.inc / 2 - 32768 - ((long long)l << 16);
        ay.start = ay.inc / 2 - 32768 - ((long long)t << 16);
        ax.lo = ay.lo = 0;
        ax.hi = w;
        ay.hi = h;
        myos_stretch32_sharp( hi, hw, x0, x0 + hw, y0, y0 + hh, lo, w, &ax, &ay, hi + (long long)hw * hh );
    }
    else differ = 0;

    for (y = top; y < bottom; y++)
    {
        const unsigned char *counts = s->counts + (long long)y * s->width;
        for (j = sh_at( s, y ); j < sh_at( s, y + 1 ); j++)
        {
            unsigned int *out = s->hi + (long long)j * s->hi_width;
            const unsigned int *in = hi + (long long)(j - y0) * hw;
            for (x = left; x < right; x++)
            {
                if (counts[x]) continue;
                for (i = sh_at( s, x ); i < sh_at( s, x + 1 ); i++) out[i] = differ ? in[i - x0] : first;
            }
        }
    }
}

/* The text is drawn, in the bitmap and in the twin: here the twin counts. */
static void sh_count( struct sharp *s, int left, int top, int right, int bottom )
{
    int x, y;

    if (left >= right || top >= bottom) return;
    for (y = top; y < bottom; y++)
    {
        const unsigned char *line = sh_line( s, y );
        unsigned int *seen = s->seen + (long long)y * s->width;
        for (x = left; x < right; x++) seen[x] = sh_pixel( s, line, x );
        memset( s->counts + (long long)y * s->width + left, 1, right - left );
    }
    sh_grow( s, left, top, right, bottom );
}

/* This rectangle of the bitmap has got other contents, whatever there was. */
static void sh_drop( struct sharp *s, int left, int top, int right, int bottom )
{
    int y;

    if (!sh_clip( s, &left, &top, &right, &bottom )) return;
    for (y = top; y < bottom; y++) memset( s->counts + (long long)y * s->width + left, 0, right - left );
    if (left == s->left && top == s->top && right == s->right && bottom == s->bottom) s->right = s->left;
}

/* Bits of the pixels have been turned round (a caret, a selection, a dotted frame): so they are in the twin.  The
 * rectangle was refreshed before that. */
static void sh_invert( struct sharp *s, int left, int top, int right, int bottom )
{
    int x, y, i, j;

    if (!sh_clip( s, &left, &top, &right, &bottom )) return;
    for (y = top; y < bottom; y++)
    {
        const unsigned char *line = sh_line( s, y ), *counts = s->counts + (long long)y * s->width;
        unsigned int *seen = s->seen + (long long)y * s->width;
        for (x = left; x < right; x++)
        {
            unsigned int bits = counts[x] ? sh_pixel( s, line, x ) ^ seen[x] : 0;
            if (!bits) continue;
            seen[x] ^= bits;
            for (j = sh_at( s, y ); j < sh_at( s, y + 1 ); j++)
                for (i = sh_at( s, x ); i < sh_at( s, x + 1 ); i++) s->hi[(long long)j * s->hi_width + i] ^= bits;
        }
    }
}

/* w x h pixels were copied from (sx, sy) of one bitmap to (dx, dy) of another or the same one (then the parts may
 * overlap); both rectangles lie in their bitmaps.  The source's twin was refreshed before the copy.  line: room for
 * sh_at( d, w ) + 2 pixels. */
static void sh_copy( struct sharp *d, int dx, int dy, const struct sharp *s, int sx, int sy, int w, int h, unsigned int *line )
{
    int back = d == s && dy > sy, whole = s->to % s->from ? 0 : s->to / s->from, first = w, last = 0, i, j, x;
    int ox = (int)((2LL * s->to * ((long long)sx - dx) + (sx >= dx ? s->from : -s->from)) / (2 * s->from));    /* to the nearest pixel */
    int oy = (int)((2LL * s->to * ((long long)sy - dy) + (sy >= dy ? s->from : -s->from)) / (2 * s->from));

    for (i = 0; i < h; i++)
    {
        int row = back ? h - 1 - i : i, a, b, n;
        unsigned char *dc = d->counts + (long long)(dy + row) * d->width + dx;
        const unsigned char *sc = s->counts + (long long)(sy + row) * s->width + sx, *pixels;
        unsigned int *seen;

        for (a = 0; a < w && !sc[a]; a++) ;
        for (b = w; b > a && !sc[b - 1]; b--) ;
        if (a >= b) { memset( dc, 0, w ); continue; }
        if (a < first) first = a;
        if (b > last) last = b;

        n = sh_at( d, dy + row + 1 ) - sh_at( d, dy + row );
        for (j = 0; j < n; j++)
        {
            int to = sh_at( d, dy + row ) + (back ? n - 1 - j : j);
            unsigned int *out = d->hi + (long long)to * d->hi_width;

            if (whole)
            {
                memmove( out + (dx + a) * whole, s->hi + (long long)(to + (sy - dy) * whole) * s->hi_width + (sx + a) * whole,
                         (size_t)(b - a) * whole * 4 );
                continue;
            }
            /* the twin's pixels do not lie the same way to the bitmap's at both places: they move by whole ones, and
             * at the rim of what counts none is taken that does not */
            for (x = a; x < b; x++)
            {
                int k, from = to + oy, y1 = sh_at( s, sy + row ), y2 = sh_at( s, sy + row + 1 );
                if (!sc[x]) continue;
                for (k = sh_at( d, dx + x ); k < sh_at( d, dx + x + 1 ); k++)
                {
                    int q = k + ox, r = from, px, py;
                    px = q < 0 ? -1 : sh_from( s, q );
                    py = r < 0 ? -1 : sh_from( s, r );
                    if ((px != sx + x || py != sy + row) &&
                        (px < 0 || px >= s->width || py < 0 || py >= s->height || !s->counts[(long long)py * s->width + px]))
                    {
                        int x1 = sh_at( s, sx + x ), x2 = sh_at( s, sx + x + 1 );
                        q = q < x1 ? x1 : q >= x2 ? x2 - 1 : q;
                        r = r < y1 ? y1 : r >= y2 ? y2 - 1 : r;
                    }
                    line[k - sh_at( d, dx )] = s->hi[(long long)r * s->hi_width + q];
                }
            }
            for (x = a; x < b; x++)
                if (sc[x])
                    memcpy( out + sh_at( d, dx + x ), line + sh_at( d, dx + x ) - sh_at( d, dx ),
                            (size_t)(sh_at( d, dx + x + 1 ) - sh_at( d, dx + x )) * 4 );
        }
        memmove( dc, sc, w );
        pixels = sh_line( d, dy + row );
        seen = d->seen + (long long)(dy + row) * d->width + dx;
        for (x = a; x < b; x++) if (dc[x]) seen[x] = sh_pixel( d, pixels, dx + x );
    }
    if (first < last) sh_grow( d, dx + first, dy, dx + last, dy + h );
}

/* The enlarged picture gets the twin's pixels where those count: out is its pixel (left, top), all in its pixels. */
static void sh_show( const struct sharp *s, unsigned int *out, int out_stride, int left, int top, int right, int bottom )
{
    int i, j;

    if (s->left >= s->right) return;
    if (right > s->hi_width) right = s->hi_width;
    if (bottom > s->hi_height) bottom = s->hi_height;
    for (j = top; j < bottom; j++)
    {
        int y = sh_from( s, j ), x;
        const unsigned char *counts = s->counts + (long long)y * s->width;
        const unsigned int *hi = s->hi + (long long)j * s->hi_width;
        unsigned int *line = out + (long long)(j - top) * out_stride;

        if (y < s->top || y >= s->bottom) continue;
        for (x = s->left; x < s->right; )
        {
            const unsigned char *p = memchr( counts + x, 1, s->right - x );
            int a, b;
            if (!p) break;
            x = a = (int)(p - counts);
            while (x < s->right && counts[x]) x++;
            b = sh_at( s, x );
            a = sh_at( s, a );
            if (a < left) a = left;
            if (b > right) b = right;
            for (i = a; i < b; i++) line[i - left] = (line[i - left] & 0xff000000) | (hi[i] & 0xffffff);
        }
    }
}

#endif
