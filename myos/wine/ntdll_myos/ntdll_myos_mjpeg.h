/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * ntdll_myos_mjpeg.h - one picture of a Motion JPEG camera as RGB24, bottom-up (for ntdll_myos_qcap.c; host test: build/camera_host).
 * Decoded with stb_image (userland/libjpeg, public domain); its planes are taken before it makes RGB of them: that is faster, and the colours come out as those of the uncompressed modes.
 * What a camera sends is not trusted: any size but the mode's is refused, a damaged picture gives 0 and the caller takes the next one.
 * The memory is one block that stays (three planes for every picture would be mapped and given back thirty times a second); one caller at a time.
 */
static struct { uint8_t *mem; size_t cap, used; int failed; } mjpeg_room;
static void *mjpeg_alloc(size_t n)
{
    void *p;
    n = (n + 63) & ~(size_t)63;
    if (n > mjpeg_room.cap - mjpeg_room.used) { mjpeg_room.failed = 1; return 0; }
    p = mjpeg_room.mem + mjpeg_room.used;
    mjpeg_room.used += n;
    return p;
}
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_JPEG
#define STBI_MINGW_ENABLE_SSE2
#define STBI_MALLOC(n)              mjpeg_alloc(n)
#define STBI_REALLOC_SIZED(p, a, n) ((void)(p), (void)(a), (void)(n), (void *)0)      /* (never asked for by what is used here) */
#define STBI_FREE(p)                ((void)(p))                                       /* all at once: mjpeg_room.used = 0 */
#define STBI_ASSERT(x)              ((void)0)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../userland/libjpeg/stb_image.h"
#pragma GCC diagnostic pop

/* the tables nearly every camera means when it leaves them out (JPEG standard, annex K.3) */
static const uint8_t mjpeg_tables[420] = { 0xff, 0xc4, 0x01, 0xa2,
    0x00, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64,
    0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
    0x01, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x11, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63,
    0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2,
    0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa };
_Static_assert(sizeof(mjpeg_tables) == 0x1a2 + 2, "the four tables");

static int mjpeg_has_tables(const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 2; i + 4 <= n; ) {
        if (p[i] != 0xff) return 0;
        if (p[i + 1] == 0xff) { i++; continue; }
        if (p[i + 1] == 0xc4) return 1;
        if (p[i + 1] == 0xda) return 0;                                                /* the picture itself begins: there are none */
        i += 2 + ((uint32_t)p[i + 2] << 8 | p[i + 3]);
    }
    return 1;
}

/* Is the end of the picture there?  Where it is cut off, stb_image paints grey and is content.  A few cameras never send the mark of the end: as long as none has come, a picture without
 * it counts when it is long enough at all (four bits for each block of 8 x 8 points is the least, half the size stored for the colours). */
static int mjpeg_complete(const uint8_t *p, uint32_t n, uint32_t w, uint32_t h)
{
    static int marked;
    for (uint32_t i = n - 1; i > 2; i--) if (p[i] == 0xd9 && p[i - 1] == 0xff) { marked = 1; return 1; }
    return !marked && n > w / 8 * (h / 8) / 4 * 3;
}

static inline uint8_t mjpeg_clip(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* pic: n bytes, with room for sizeof(mjpeg_tables) more behind them.  to: w * h * 3 bytes.  1 = the picture is there */
static int mjpeg_picture(uint8_t *pic, uint32_t n, uint8_t *to, uint32_t w, uint32_t h, void *(*more)(size_t), void (*less)(void *))
{
    const size_t need = (size_t)(w + 64) * (h + 64) * 3 + sizeof(stbi__jpeg) + sizeof(stbi__context) + 4096;
    stbi__context *s;
    stbi__jpeg *z;
    int hs, vs, k;

    if (n < 4 || pic[0] != 0xff || pic[1] != 0xd8 || !w || !h || !mjpeg_complete(pic, n, w, h)) return 0;
    if (mjpeg_room.cap < need) {
        if (mjpeg_room.mem) less(mjpeg_room.mem);
        mjpeg_room.cap = 0;
        if (!(mjpeg_room.mem = more(need))) return 0;
        mjpeg_room.cap = need;
    }
    mjpeg_room.used = 0; mjpeg_room.failed = 0;
    if (!mjpeg_has_tables(pic, n)) {
        memmove(pic + 2 + sizeof(mjpeg_tables), pic + 2, n - 2);
        memcpy(pic + 2, mjpeg_tables, sizeof(mjpeg_tables));
        n += sizeof(mjpeg_tables);
    }
    s = mjpeg_alloc(sizeof(*s)); z = mjpeg_alloc(sizeof(*z));
    if (!s || !z) return 0;
    memset(z, 0, sizeof(*z));
    stbi__start_mem(s, pic, (int)n);
    z->s = s;
    stbi__setup_jpeg(z);
    /* the size first: nothing is decoded that the caller has no room for */
    if (!stbi__decode_jpeg_header(z, STBI__SCAN_header) || s->img_x != w || s->img_y != h || (s->img_n != 1 && s->img_n != 3)) return 0;
    memset(z, 0, sizeof(*z));
    stbi__start_mem(s, pic, (int)n);
    z->s = s;
    stbi__setup_jpeg(z);
    s->img_n = 0;
    if (!stbi__decode_jpeg_image(z) || mjpeg_room.failed || s->img_x != w || s->img_y != h) return 0;
    if (s->img_n != 1 && s->img_n != 3) return 0;
    if (z->img_comp[0].h != z->img_h_max || z->img_comp[0].v != z->img_v_max) return 0;           /* (brightness in half the size: no camera does that) */
    hs = vs = 1;
    if (s->img_n == 3) {
        if (z->img_comp[1].h != z->img_comp[2].h || z->img_comp[1].v != z->img_comp[2].v) return 0;
        hs = z->img_h_max / z->img_comp[1].h; vs = z->img_v_max / z->img_comp[1].v;
        if (hs * z->img_comp[1].h != z->img_h_max || vs * z->img_comp[1].v != z->img_v_max) return 0;
    }
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *py = z->img_comp[0].data + (size_t)y * z->img_comp[0].w2, *pu = 0, *pv = 0;
        uint8_t *o = to + (size_t)(h - 1 - y) * w * 3;
        if (s->img_n == 1) { for (uint32_t x = 0; x < w; x++, o += 3) o[0] = o[1] = o[2] = py[x]; continue; }
        pu = z->img_comp[1].data + (size_t)(y / vs) * z->img_comp[1].w2; pv = z->img_comp[2].data + (size_t)(y / vs) * z->img_comp[2].w2;
        for (uint32_t x = 0; x < w; ) {
            const int u = *pu++ - 128, v = *pv++ - 128, rr = 359 * v + 128, gg = -88 * u - 183 * v + 128, bb = 454 * u + 128;
            for (k = 0; k < hs && x < w; k++, x++, o += 3) {
                const int l = py[x] << 8;
                o[0] = mjpeg_clip((l + bb) >> 8); o[1] = mjpeg_clip((l + gg) >> 8); o[2] = mjpeg_clip((l + rr) >> 8);
            }
        }
    }
    return 1;
}
