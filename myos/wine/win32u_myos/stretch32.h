/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* MyOS: bilinear stretch of 32-bit pictures.
 *
 * Users: StretchBlt with HALFTONE (dibdrv/primitives.c halftone_888) and the pictures of windows that are drawn at
 * another DPI than the monitor's (dce.c scaled_surface_flush: every program that knows nothing of DPI on a scaled
 * desktop).  Wine's loop mixes each colour of each pixel with floats (37 ns a pixel - 52 ms for one 1600x875 picture of
 * a 3D program).  Here a source row is stretched once and kept for the target rows that need it, and both passes work
 * in 16-bit lanes (GCC / clang vector types: SSE2 on x86-64, NEON on ARM64), about 1.5 ns a pixel.
 *
 * myos_stretch32_sharp: the same for enlarging, with four pixels per direction (cubic, parameter -1).  A window drawn for
 * 96 dpi and enlarged for a 4K monitor looked as if it lay behind a soft focus lens: a bilinear stretch by 2 makes every
 * pixel a mixture of four.  This one keeps the edges of letters and lines; plain areas stay exactly as they are.
 *
 * Host test against float versions: build/stretch_host/run.sh. */
#ifndef MYOS_STRETCH32_H
#define MYOS_STRETCH32_H

typedef unsigned char  st32_b8 __attribute__((vector_size(8)));
typedef unsigned short st32_w8 __attribute__((vector_size(16)));
typedef unsigned int   st32_d2 __attribute__((vector_size(8)));
typedef st32_b8 st32_b8u __attribute__((aligned(1), may_alias));

/* target pixel i lies at start + i * inc in the source (16.16 fixed point), kept inside [lo, hi - 1] */
struct st32_axis { long long start, inc; int lo, hi; };

struct st32_col { int x; unsigned int w; };     /* source pixels x and x + 1, share of the second in 1/256 */

static st32_w8 st32_weight[257];                /* { 256 - w four times, w four times } */
static volatile int st32_weight_ready;

static inline void st32_init( void )
{
    unsigned int w, i;

    if (st32_weight_ready) return;
    for (w = 0; w <= 256; w++)
        for (i = 0; i < 8; i++) st32_weight[w][i] = i < 4 ? 256 - w : w;
    __sync_synchronize();
    st32_weight_ready = 1;
}

/* position i of an axis with at least two source pixels: the first of the pair and the second one's share */
static inline struct st32_col st32_at( const struct st32_axis *a, int i )
{
    long long pos = a->start + i * a->inc, lo = (long long)a->lo << 16, hi = (long long)(a->hi - 1) << 16;
    struct st32_col c;

    if (pos < lo) pos = lo;
    if (pos > hi) pos = hi;
    c.x = (int)(pos >> 16);
    c.w = (unsigned int)(((pos & 0xffff) + 128) >> 8);
    if (c.x >= a->hi - 1) { c.x = a->hi - 2; c.w = 256; }
    return c;
}

static void st32_row( unsigned int *out, const unsigned int *src, const struct st32_col *col, int n )
{
    const st32_w8 half = { 128, 128, 128, 128, 128, 128, 128, 128 };
    int i;

    for (i = 0; i < n; i++)
    {
        st32_w8 p = __builtin_convertvector( *(const st32_b8u *)(src + col[i].x), st32_w8 ) * st32_weight[col[i].w];
        p = (p + __builtin_shufflevector( p, p, 4, 5, 6, 7, 4, 5, 6, 7 ) + half) >> 8;
        out[i] = ((st32_d2)__builtin_convertvector( p, st32_b8 ))[0];
    }
}

static void st32_mix( unsigned int *out, const unsigned int *a, const unsigned int *b, unsigned int w, int n )
{
    const unsigned short v = 256 - w, u = w;
    const st32_w8 wa = { v, v, v, v, v, v, v, v }, wb = { u, u, u, u, u, u, u, u };
    const st32_w8 half = { 128, 128, 128, 128, 128, 128, 128, 128 };
    const st32_b8 mask = { 255, 255, 255, 0, 255, 255, 255, 0 };
    int i;

    if (!w)
    {
        for (i = 0; i < n; i++) out[i] = a[i] & 0xffffff;
        return;
    }
    for (i = 0; i + 1 < n; i += 2)
    {
        st32_w8 p = __builtin_convertvector( *(const st32_b8u *)(a + i), st32_w8 );
        st32_w8 q = __builtin_convertvector( *(const st32_b8u *)(b + i), st32_w8 );
        *(st32_b8u *)(out + i) = __builtin_convertvector( (p * wa + q * wb + half) >> 8, st32_b8 ) & mask;
    }
    if (i < n)
    {
        unsigned int c, r = 0;
        for (c = 0; c < 24; c += 8)
            r |= ((((a[i] >> c) & 0xff) * v + ((b[i] >> c) & 0xff) * u + 128) >> 8) << c;
        out[i] = r;
    }
}

/* Writes the target pixels [i0, i1) x [j0, j1); out points at (i0, j0), src at source pixel (0, 0), strides count
 * pixels.  work: st32_work_size() bytes.  The unused byte of each pixel becomes 0.  Both axes need two source pixels. */
static inline unsigned int st32_work_size( int i0, int i1 )
{
    return (unsigned int)(i1 - i0) * (unsigned int)(sizeof(struct st32_col) + 2 * sizeof(unsigned int));
}

static void myos_stretch32( unsigned int *out, int out_stride, int i0, int i1, int j0, int j1,
                            const unsigned int *src, int src_stride, const struct st32_axis *ax,
                            const struct st32_axis *ay, void *work )
{
    struct st32_col *col = work;
    int n = i1 - i0, i, j, have[2] = { -1, -1 };
    unsigned int *row[2];

    st32_init();
    row[0] = (unsigned int *)(col + n);
    row[1] = row[0] + n;
    for (i = 0; i < n; i++) col[i] = st32_at( ax, i0 + i );

    for (j = j0; j < j1; j++, out += out_stride)
    {
        struct st32_col y = st32_at( ay, j );
        int first = y.x, second = y.x + 1, a, b;

        if (y.w == 256) { first = second; y.w = 0; }
        a = have[1] == first ? 1 : have[0] == first ? 0 : have[1] == second ? 0 : 1;    /* keep a row we need */
        if (have[a] != first) { st32_row( row[a], src + (long long)first * src_stride, col, n ); have[a] = first; }
        b = !a;
        if (y.w && have[b] != second)
        {
            st32_row( row[b], src + (long long)second * src_stride, col, n );
            have[b] = second;
        }
        st32_mix( out, row[a], row[b], y.w, n );
    }
}

/* ---- four pixels per direction ---- */

typedef short st32_s8 __attribute__((vector_size(16)));

struct st32_four { st32_s8 a, b; };             /* shares in 1/64: { first four times, second four times }, { third, fourth } */
struct st32_col4 { int x; short w, edge; };     /* the second of the four source pixels, place between it and the third in 1/256 */

static struct st32_four st32_share[257];
static volatile int st32_share_ready;

static inline void st32_init_sharp( void )
{
    int t, i;

    if (st32_share_ready) return;
    for (t = 0; t <= 256; t++)
    {
        const int u = 256 - t, half = 1 << 17;
        int w0 = -((t * u * u + half) >> 18), w3 = -((t * t * u + half) >> 18);
        int w2 = (t * 65536 + t * t * 256 - t * t * t + half) >> 18, w1 = 64 - w0 - w2 - w3;

        for (i = 0; i < 4; i++)
        {
            st32_share[t].a[i] = w0; st32_share[t].a[i + 4] = w1;
            st32_share[t].b[i] = w2; st32_share[t].b[i + 4] = w3;
        }
    }
    __sync_synchronize();
    st32_share_ready = 1;
}

static inline struct st32_col4 st32_at4( const struct st32_axis *a, int i )
{
    long long pos = a->start + i * a->inc, lo = (long long)a->lo << 16, hi = (long long)(a->hi - 1) << 16;
    struct st32_col4 c;

    if (pos < lo) pos = lo;
    if (pos > hi) pos = hi;
    c.x = (int)(pos >> 16);
    c.w = (short)(((pos & 0xffff) + 128) >> 8);
    c.edge = c.x < a->lo + 1 || c.x + 2 > a->hi - 1;
    return c;
}

static inline int st32_inside( const struct st32_axis *a, int x ) { return x < a->lo ? a->lo : x > a->hi - 1 ? a->hi - 1 : x; }

/* sums in 1/64 -> bytes */
static inline st32_b8 st32_bytes( st32_s8 p )
{
    const st32_s8 half = { 32, 32, 32, 32, 32, 32, 32, 32 }, top = { 255, 255, 255, 255, 255, 255, 255, 255 };
    st32_s8 over;

    p = (p + half) >> 6;
    p &= ~(p >> 15);
    over = p > top;
    return __builtin_convertvector( (p & ~over) | (top & over), st32_b8 );
}

static void st32_row4( unsigned int *out, const unsigned int *src, const struct st32_col4 *col, int n, const struct st32_axis *ax )
{
    unsigned int four[4];
    int i, k;

    for (i = 0; i < n; i++)
    {
        const struct st32_four *w = &st32_share[col[i].w];
        const unsigned int *s = src + col[i].x - 1;
        st32_s8 p;

        if (col[i].edge)
        {
            for (k = 0; k < 4; k++) four[k] = src[st32_inside( ax, col[i].x - 1 + k )];
            s = four;
        }
        p = __builtin_convertvector( *(const st32_b8u *)s, st32_s8 ) * w->a +
            __builtin_convertvector( *(const st32_b8u *)(s + 2), st32_s8 ) * w->b;
        p += __builtin_shufflevector( p, p, 4, 5, 6, 7, 4, 5, 6, 7 );
        out[i] = ((st32_d2)st32_bytes( p ))[0];
    }
}

static void st32_mix4( unsigned int *out, unsigned int *const r[4], const struct st32_four *w, int n )
{
#define ST32_ALL(v) { v, v, v, v, v, v, v, v }
    const short v0 = w->a[0], v1 = w->a[4], v2 = w->b[0], v3 = w->b[4];
    const st32_s8 w0 = ST32_ALL(v0), w1 = ST32_ALL(v1), w2 = ST32_ALL(v2), w3 = ST32_ALL(v3);
#undef ST32_ALL
    const st32_b8 mask = { 255, 255, 255, 0, 255, 255, 255, 0 };
    unsigned int two[4][2], last[2];
    int i, k;

    for (i = 0; i < n; i += 2)
    {
        const unsigned int *a = r[0] + i, *b = r[1] + i, *c = r[2] + i, *d = r[3] + i;
        unsigned int *o = out + i;
        st32_s8 p;

        if (i + 1 == n)                         /* the last one alone */
        {
            for (k = 0; k < 4; k++) two[k][0] = two[k][1] = r[k][i];
            a = two[0]; b = two[1]; c = two[2]; d = two[3]; o = last;
        }
        p = __builtin_convertvector( *(const st32_b8u *)a, st32_s8 ) * w0 + __builtin_convertvector( *(const st32_b8u *)b, st32_s8 ) * w1 +
            __builtin_convertvector( *(const st32_b8u *)c, st32_s8 ) * w2 + __builtin_convertvector( *(const st32_b8u *)d, st32_s8 ) * w3;
        *(st32_b8u *)o = st32_bytes( p ) & mask;
        if (o == last) out[i] = last[0];
    }
}

static inline unsigned int st32_sharp_work_size( int i0, int i1 )
{
    return (unsigned int)(i1 - i0) * (unsigned int)(sizeof(struct st32_col4) + 4 * sizeof(unsigned int));
}

/* like myos_stretch32; a source pixel reaches two pixels further on each side */
static void myos_stretch32_sharp( unsigned int *out, int out_stride, int i0, int i1, int j0, int j1,
                                  const unsigned int *src, int src_stride, const struct st32_axis *ax,
                                  const struct st32_axis *ay, void *work )
{
    struct st32_col4 *col = work;
    int n = i1 - i0, i, j, k, have[4] = { -1, -1, -1, -1 };
    unsigned int *rows = (unsigned int *)(col + n), *r[4];

    st32_init_sharp();
    for (i = 0; i < n; i++) col[i] = st32_at4( ax, i0 + i );
    for (j = j0; j < j1; j++, out += out_stride)
    {
        struct st32_col4 y = st32_at4( ay, j );

        for (k = 0; k < 4; k++)                 /* four rows in a row have four different places */
        {
            int line = st32_inside( ay, y.x - 1 + k ), slot = line & 3;

            r[k] = rows + (long long)slot * n;
            if (have[slot] != line) { st32_row4( r[k], src + (long long)line * src_stride, col, n, ax ); have[slot] = line; }
        }
        st32_mix4( out, r, &st32_share[y.w], n );
    }
}

#endif
