/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_qcap.c - the camera for Windows programs (DirectShow).
 *
 * Wine's qcap.dll (the "VFW capture" source filter) and avicap32.dll (the list of capture
 * drivers, which devenum.dll turns into the video input device category) keep their device
 * code in a Unix library written for Video4Linux.  MyOS has none: this file is that library
 * for both, on the kernel's USB camera driver (drivers/usb_uvc.c, myos_camera_ctl):
 *
 *   avicap32: get_device_desc(index) - one device when a camera is there
 *   qcap:     create / start / destroy, the format list and negotiation, read_frame
 *
 * Each size of the camera is offered once, in its fastest mode, as RGB24 bottom-up - the one
 * format Wine's own library offers too, so the filter's users (browsers' DirectShow
 * capture, capture programs) get what they are written for.  read_frame waits for the next
 * picture of the kernel driver and converts it: uncompressed (YUY2) or, where only Motion JPEG
 * is fast enough (1280 x 720 through USB 2: 30 pictures a second instead of 10), decoded
 * (ntdll_myos_mjpeg.h).  The camera has one user at a time; the
 * stream starts with the filter's first read and stops when the device is destroyed.
 * Picture controls (brightness ...) are not there.
 */
#include "ntdll_myos_helpers.h"
#include <stddef.h>
#include <stdint.h>

extern void *RtlFindExportedRoutineByName(void *module, const char *name);

typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } qc_guid_t;
typedef struct {
    qc_guid_t majortype, subtype;
    int32_t   fixed_size, temporal;
    uint32_t  sample_size;
    qc_guid_t formattype;
    void     *unk;
    uint32_t  cb_format;
    uint8_t  *pb_format;
} qc_media_type_t;
typedef struct {
    int32_t  rc_source[4], rc_target[4];
    uint32_t bit_rate, bit_error_rate;
    int64_t  avg_time_per_frame;
    struct { uint32_t size; int32_t width, height; uint16_t planes, bit_count; uint32_t compression, size_image;
             int32_t xppm, yppm; uint32_t clr_used, clr_important; } bmi;
} qc_video_info_t;
typedef struct {
    qc_guid_t guid;
    uint32_t  video_standard;
    int32_t   input_size[2], min_crop[2], max_crop[2];
    int32_t   crop_gran_x, crop_gran_y, crop_align_x, crop_align_y;
    int32_t   min_output[2], max_output[2];
    int32_t   out_gran_x, out_gran_y, stretch_x, stretch_y, shrink_x, shrink_y;
    int64_t   min_frame_interval, max_frame_interval;
    int32_t   min_bits, max_bits;
} qc_stream_caps_t;
_Static_assert(sizeof(qc_media_type_t) == 88, "AM_MEDIA_TYPE");
_Static_assert(sizeof(qc_video_info_t) == 88, "VIDEOINFOHEADER");
_Static_assert(sizeof(qc_stream_caps_t) == 128, "VIDEO_STREAM_CONFIG_CAPS");

static const qc_guid_t MT_Video    = { 0x73646976, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const qc_guid_t ST_RGB24    = { 0xe436eb7d, 0x524f, 0x11ce, { 0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70 } };
static const qc_guid_t FMT_Video   = { 0x05589f80, 0xc356, 0x11ce, { 0xbf, 0x01, 0x00, 0xaa, 0x00, 0x55, 0x59, 0x5a } };

#define QC_S_OK 0
#define QC_E_FAIL ((NTSTATUS)0x80004005)
#define QC_E_NOTIMPL ((NTSTATUS)0x80004001)
#define QC_VFW_S_NO_MORE_ITEMS ((NTSTATUS)0x00040103)
#define QC_BUSY ((NTSTATUS)0x800705AA)          /* HRESULT_FROM_WIN32(ERROR_NO_SYSTEM_RESOURCES) */

typedef struct { int mode, mjpeg; uint32_t w, h, fps; qc_media_type_t mt; qc_video_info_t vi; qc_stream_caps_t cfg; } qc_caps_t;
typedef struct {
    qc_caps_t caps[32];
    int ncaps, cur, streaming;
    uint32_t seq;
    uint8_t *pic;                                            /* what the camera sent: YUY2 or a JPEG file */
    uint32_t pic_cap;
} qc_dev_t;

static int qc_same(const qc_guid_t *a, const qc_guid_t *b) { return memcmp(a, b, sizeof(*a)) == 0; }

/* the camera's modes: info[0] present, [1] number of modes, [2] streaming mode + 1, then width, height, fps, mjpeg each */
static int qc_modes(uint32_t *info) { memset(info, 0, 131 * sizeof(uint32_t)); return myos_camera_ctl(0, info) >= 0 && info[0] ? (int)info[1] : 0; }

static void qc_fill(qc_caps_t *c, int mode, uint32_t w, uint32_t h, uint32_t fps)
{
    int64_t interval = 10000000 / (fps ? fps : 30);
    memset(c, 0, sizeof(*c));
    c->mode = mode; c->w = w; c->h = h; c->fps = fps ? fps : 30;
    c->vi.bit_rate = w * h * 24 * c->fps;
    c->vi.avg_time_per_frame = interval;
    c->vi.bmi.size = 40; c->vi.bmi.width = (int32_t)w; c->vi.bmi.height = (int32_t)h; c->vi.bmi.planes = 1; c->vi.bmi.bit_count = 24;
    c->vi.bmi.size_image = w * h * 3;
    c->mt.majortype = MT_Video; c->mt.subtype = ST_RGB24; c->mt.fixed_size = 1; c->mt.sample_size = w * h * 3;
    c->mt.formattype = FMT_Video; c->mt.cb_format = sizeof(qc_video_info_t); c->mt.pb_format = (uint8_t *)&c->vi;
    c->cfg.guid = FMT_Video;
    c->cfg.min_output[0] = c->cfg.max_output[0] = (int32_t)w;
    c->cfg.min_output[1] = c->cfg.max_output[1] = (int32_t)h;
    c->cfg.min_frame_interval = c->cfg.max_frame_interval = interval;
    c->cfg.min_bits = c->cfg.max_bits = (int32_t)c->vi.bit_rate;
}

static int qc_find(qc_dev_t *d, const qc_media_type_t *mt)
{
    const qc_video_info_t *vi = (const qc_video_info_t *)mt->pb_format;
    if (mt->cb_format < sizeof(*vi) || !vi) return -1;
    for (int i = 0; i < d->ncaps; i++)
        if (qc_same(&mt->formattype, &FMT_Video) && qc_same(&mt->subtype, &ST_RGB24) &&
            vi->bmi.width == (int32_t)d->caps[i].w && vi->bmi.height == (int32_t)d->caps[i].h) return i;
    return -1;
}

static void qc_stop(qc_dev_t *d) { if (d->streaming) { myos_camera_ctl(2, 0); d->streaming = 0; } }

static NTSTATUS qc_create(void *args)
{
    struct { unsigned int index; uint64_t *device; } *p = args;
    static uint32_t info[131];
    int n;
    qc_dev_t *d;
    if (p->index != 0 || (n = qc_modes(info)) <= 0) return QC_E_FAIL;
    d = myos_alloc(sizeof(*d));
    if (!d) return QC_E_FAIL;
    memset(d, 0, sizeof(*d));
    for (int i = 0; i < n && i < 32; i++) {                  /* each size once: the fastest mode, of two equal ones the uncompressed (nothing to decode, nothing lost) */
        const uint32_t *m = info + 3 + i * 4;
        int k = 0;
        if (!m[0] || !m[1] || m[0] > 8192 || m[1] > 8192) continue;
        while (k < d->ncaps && (d->caps[k].w != m[0] || d->caps[k].h != m[1])) k++;
        if (k < d->ncaps && (m[2] < d->caps[k].fps || (m[2] == d->caps[k].fps && m[3] >= (uint32_t)d->caps[k].mjpeg))) continue;
        qc_fill(&d->caps[k], i, m[0], m[1], m[2]);
        d->caps[k].mjpeg = m[3] != 0;
        if (k == d->ncaps) d->ncaps++;
    }
    if (!d->ncaps) { myos_free(d); return QC_E_FAIL; }
    d->cur = 0;
    *p->device = (uint64_t)(uintptr_t)d;
    return QC_S_OK;
}

static qc_dev_t *qc_dev(void *args) { return (qc_dev_t *)(uintptr_t)*(uint64_t *)args; }

static NTSTATUS qc_start(void *args)
{
    qc_dev_t *d = qc_dev(args);
    if (d->streaming) return QC_S_OK;
    if (myos_camera_ctl(1, (void *)(uintptr_t)d->caps[d->cur].mode) < 0) return QC_BUSY;
    d->streaming = 1;
    d->seq = 0;
    return QC_S_OK;
}

static NTSTATUS qc_destroy(void *args)
{
    qc_dev_t *d = qc_dev(args);
    qc_stop(d);
    if (d->pic) myos_free(d->pic);
    myos_free(d);
    return QC_S_OK;
}

static NTSTATUS qc_check_format(void *args)
{
    struct { uint64_t device; const qc_media_type_t *mt; } *p = args;
    if (!qc_same(&p->mt->majortype, &MT_Video)) return QC_E_FAIL;
    return qc_find(qc_dev(args), p->mt) >= 0 ? QC_S_OK : QC_E_FAIL;
}

static NTSTATUS qc_set_format(void *args)
{
    struct { uint64_t device; const qc_media_type_t *mt; } *p = args;
    qc_dev_t *d = qc_dev(args);
    int i = qc_find(d, p->mt);
    if (i < 0) return QC_E_FAIL;
    if (i != d->cur) { qc_stop(d); d->cur = i; }
    return QC_S_OK;
}

static NTSTATUS qc_get_format(void *args)
{
    struct { uint64_t device; qc_media_type_t *mt; qc_video_info_t *format; } *p = args;
    qc_dev_t *d = qc_dev(args);
    *p->mt = d->caps[d->cur].mt;
    *p->format = d->caps[d->cur].vi;
    return QC_S_OK;
}

static NTSTATUS qc_get_media_type(void *args)
{
    struct { uint64_t device; unsigned int index; qc_media_type_t *mt; qc_video_info_t *format; } *p = args;
    qc_dev_t *d = qc_dev(args);
    if (p->index >= 1) return QC_VFW_S_NO_MORE_ITEMS;        /* the current format, like Wine's library */
    *p->mt = d->caps[d->cur].mt;
    *p->format = d->caps[d->cur].vi;
    return QC_S_OK;
}

static NTSTATUS qc_get_caps(void *args)
{
    struct { uint64_t device; unsigned int index; qc_media_type_t *mt; qc_video_info_t *format; qc_stream_caps_t *caps; } *p = args;
    qc_dev_t *d = qc_dev(args);
    if (p->index >= (unsigned int)d->ncaps) return QC_E_FAIL;
    *p->caps = d->caps[p->index].cfg;
    *p->mt = d->caps[p->index].mt;
    *p->format = d->caps[p->index].vi;
    return QC_S_OK;
}

static NTSTATUS qc_get_caps_count(void *args)
{
    struct { uint64_t device; int *count; } *p = args;
    *p->count = qc_dev(args)->ncaps;
    return QC_S_OK;
}

static NTSTATUS qc_get_frame_intervals(void *args)
{
    struct { uint64_t device; unsigned int caps_index, width, height; unsigned int *count; int64_t *intervals; } *p = args;
    qc_dev_t *d = qc_dev(args);
    if (p->caps_index >= (unsigned int)d->ncaps) { *p->count = 0; return QC_S_OK; }
    if (p->intervals) p->intervals[0] = 10000000 / d->caps[p->caps_index].fps;
    *p->count = 1;
    return QC_S_OK;
}

static NTSTATUS qc_no_prop(void *args) { (void)args; return QC_E_NOTIMPL; }

#include "ntdll_myos_mjpeg.h"
static void *qc_more(size_t n) { return myos_alloc((uint32_t)n); }
static void qc_less(void *p) { myos_free(p); }
static volatile int qc_decoding;                             /* one picture at a time: its memory is the library's */
static int qc_jpeg(uint8_t *pic, uint32_t n, uint8_t *to, uint32_t w, uint32_t h)
{
    int ok;
    while (__sync_lock_test_and_set(&qc_decoding, 1)) myos_task_yield();
    ok = mjpeg_picture(pic, n, to, w, h, qc_more, qc_less);
    __sync_lock_release(&qc_decoding);
    return ok;
}

static inline uint8_t qc_clip(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* Returns TRUE with the next picture as RGB24, bottom-up, FALSE when the camera delivers none. */
static NTSTATUS qc_read_frame(void *args)
{
    struct { uint64_t device; void *data; } *p = args;
    qc_dev_t *d = qc_dev(args);
    const qc_caps_t *c = &d->caps[d->cur];
    uint32_t need = c->w * c->h * 2 + (c->mjpeg ? 65536 : 0);
    struct { void *buf; uint32_t cap, seq; } f;
    int n = 0;
    if (!d->streaming && qc_start(args) != QC_S_OK) return 0;
    if (d->pic_cap < need) {
        if (d->pic) myos_free(d->pic);
        d->pic = myos_alloc(need);
        d->pic_cap = d->pic ? need : 0;
        if (!d->pic) return 0;
    }
    for (int tries = 0; tries < 200; tries++) {              /* up to 2 s for the next picture */
        f.buf = d->pic; f.cap = d->pic_cap - (c->mjpeg ? (uint32_t)sizeof(mjpeg_tables) : 0); f.seq = d->seq;
        n = myos_camera_ctl(3, &f);
        if (n < 0) break;
        if (n > 0) {
            d->seq = f.seq;
            if (!c->mjpeg || qc_jpeg(d->pic, (uint32_t)n, p->data, c->w, c->h)) break;
            n = 0;
            continue;                                        /* a damaged one: the next */
        }
        myos_sleep(1);
    }
    if (n <= 0) return 0;
    if (c->mjpeg) return 1;
    if (n < (int)(c->w * c->h * 2)) return 0;
    for (uint32_t y = 0; y < c->h; y++) {
        const uint8_t *s = d->pic + (size_t)y * c->w * 2;
        uint8_t *o = (uint8_t *)p->data + (size_t)(c->h - 1 - y) * c->w * 3;
        for (uint32_t x = 0; x + 1 < c->w; x += 2, s += 4, o += 6) {
            int u = s[1] - 128, v = s[3] - 128;
            int rr = 359 * v, gg = -88 * u - 183 * v, bb = 454 * u;
            int y0 = s[0] << 8, y1 = s[2] << 8;
            o[0] = qc_clip((y0 + bb) >> 8); o[1] = qc_clip((y0 + gg) >> 8); o[2] = qc_clip((y0 + rr) >> 8);
            o[3] = qc_clip((y1 + bb) >> 8); o[4] = qc_clip((y1 + gg) >> 8); o[5] = qc_clip((y1 + rr) >> 8);
        }
    }
    return 1;
}

typedef NTSTATUS (*qc_unix_fn)(void *args);
static const qc_unix_fn qcap_unix_funcs[14] = {
    qc_create, qc_start, qc_destroy, qc_check_format, qc_set_format, qc_get_format, qc_get_media_type,
    qc_get_caps, qc_get_caps_count, qc_get_frame_intervals, qc_no_prop, qc_no_prop, qc_no_prop, qc_read_frame,
};
void *ntdll_qcap_unix_handle(void) { return (void *)qcap_unix_funcs; }

/* qcap.dll exports only the four COM entry points every server has: it is known by the name
 * in its export directory. */
int ntdll_qcap_module_is_qcap(void *module)
{
    const uint8_t *b = module;
    if (!module || b[0] != 'M' || b[1] != 'Z') return 0;
    const uint8_t *nt = b + *(const uint32_t *)(b + 0x3C);
    uint16_t magic = *(const uint16_t *)(nt + 0x18);
    uint32_t exp = *(const uint32_t *)(nt + 0x18 + (magic == 0x20B ? 112 : 96));
    if (!exp) return 0;
    const char *name = (const char *)b + *(const uint32_t *)(b + exp + 12);
    static const char want[] = "qcap.dll";
    for (int i = 0; i < 9; i++) {
        char ch = name[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        if (ch != want[i]) return 0;
    }
    return 1;
}

/* ---- avicap32.dll: the list of capture drivers ------------------------------------------- */

static NTSTATUS av_get_device_desc(void *args)
{
    struct { uint16_t index; uint16_t name[32]; uint16_t version[32]; } *p = args;
    static uint32_t info[131];
    static const char name[] = "MyOS Kamera", version[] = "USB Video Class";
    if (p->index != 0 || qc_modes(info) <= 0) return (NTSTATUS)0xC000000E;    /* no such device */
    for (unsigned i = 0; i < sizeof(name); i++) p->name[i] = (uint16_t)name[i];
    for (unsigned i = 0; i < sizeof(version); i++) p->version[i] = (uint16_t)version[i];
    return 0;
}
static const qc_unix_fn avicap_unix_funcs[1] = { av_get_device_desc };
void *ntdll_avicap_unix_handle(void) { return (void *)avicap_unix_funcs; }
int ntdll_avicap_module_is_avicap(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "capGetDriverDescriptionW") &&
           RtlFindExportedRoutineByName(module, "capCreateCaptureWindowW");
}

/* ---- 32-bit callers (WoW64): the same calls with 32-bit pointers in the parameter blocks ---- */

typedef struct {
    qc_guid_t majortype, subtype;
    int32_t   fixed_size, temporal;
    uint32_t  sample_size;
    qc_guid_t formattype;
    uint32_t  unk, cb_format, pb_format;
} qc_media_type32_t;
_Static_assert(sizeof(qc_media_type32_t) == 72, "AM_MEDIA_TYPE (32 bit)");

static void *qc_p32(uint32_t p) { return (void *)(uintptr_t)p; }

static void qc_mt_from32(const qc_media_type32_t *a, qc_media_type_t *m)
{
    memset(m, 0, sizeof(*m));
    m->majortype = a->majortype; m->subtype = a->subtype; m->fixed_size = a->fixed_size; m->temporal = a->temporal;
    m->sample_size = a->sample_size; m->formattype = a->formattype; m->cb_format = a->cb_format; m->pb_format = qc_p32(a->pb_format);
}
static void qc_mt_to32(const qc_media_type_t *m, qc_media_type32_t *a)      /* pbFormat stays the caller's */
{
    a->majortype = m->majortype; a->subtype = m->subtype; a->fixed_size = m->fixed_size; a->temporal = m->temporal;
    a->sample_size = m->sample_size; a->formattype = m->formattype;
    a->unk = 0;        /* the caller's block is fresh from the allocator and FreeMediaType releases a non-null pUnk
                        * (Wine's own 32-bit thunk leaves it as it is) */
}

NTSTATUS ntdll_qcap_wow64_call(unsigned int code, void *args)
{
    qc_media_type_t mt;
    NTSTATUS st;
    switch (code) {
    case 0: {   /* create */
        struct { uint32_t index; uint32_t device; } *p = args;
        struct { unsigned int index; uint64_t *device; } q = { p->index, qc_p32(p->device) };
        return qc_create(&q);
    }
    case 1: return qc_start(args);
    case 2: return qc_destroy(args);
    case 3: case 4: {   /* check_format, set_format */
        struct { uint64_t device; uint32_t mt; } *p = args;
        struct { uint64_t device; const qc_media_type_t *mt; } q = { p->device, &mt };
        qc_mt_from32(qc_p32(p->mt), &mt);
        return code == 3 ? qc_check_format(&q) : qc_set_format(&q);
    }
    case 5: {   /* get_format */
        struct { uint64_t device; uint32_t mt, format; } *p = args;
        struct { uint64_t device; qc_media_type_t *mt; qc_video_info_t *format; } q = { p->device, &mt, qc_p32(p->format) };
        st = qc_get_format(&q);
        if (!st) qc_mt_to32(&mt, qc_p32(p->mt));
        return st;
    }
    case 6: {   /* get_media_type */
        struct { uint64_t device; uint32_t index, mt, format; } *p = args;
        struct { uint64_t device; unsigned int index; qc_media_type_t *mt; qc_video_info_t *format; } q = { p->device, p->index, &mt, qc_p32(p->format) };
        st = qc_get_media_type(&q);
        if (!st) qc_mt_to32(&mt, qc_p32(p->mt));
        return st;
    }
    case 7: {   /* get_caps */
        struct { uint64_t device; uint32_t index, mt, format, caps; } *p = args;
        struct { uint64_t device; unsigned int index; qc_media_type_t *mt; qc_video_info_t *format; qc_stream_caps_t *caps; } q =
            { p->device, p->index, &mt, qc_p32(p->format), qc_p32(p->caps) };
        st = qc_get_caps(&q);
        if (!st) qc_mt_to32(&mt, qc_p32(p->mt));
        return st;
    }
    case 8: {   /* get_caps_count */
        struct { uint64_t device; uint32_t count; } *p = args;
        struct { uint64_t device; int *count; } q = { p->device, qc_p32(p->count) };
        return qc_get_caps_count(&q);
    }
    case 9: {   /* get_frame_intervals */
        struct { uint64_t device; uint32_t caps_index, width, height, count, intervals; } *p = args;
        struct { uint64_t device; unsigned int caps_index, width, height; unsigned int *count; int64_t *intervals; } q =
            { p->device, p->caps_index, p->width, p->height, qc_p32(p->count), qc_p32(p->intervals) };
        return qc_get_frame_intervals(&q);
    }
    case 13: {  /* read_frame */
        struct { uint64_t device; uint32_t data; } *p = args;
        struct { uint64_t device; void *data; } q = { p->device, qc_p32(p->data) };
        return qc_read_frame(&q);
    }
    default: return QC_E_NOTIMPL;
    }
}

NTSTATUS ntdll_avicap_wow64_call(unsigned int code, void *args)
{
    return code == 0 ? av_get_device_desc(args) : (NTSTATUS)0xC0000002;
}

/* The kernel's camera for what is no Unix library: Windows.Media.Capture (wine/myosrt/mediacapture.h) and the list of devices (cfgmgr32).  0 info, 1 start a mode, 2 stop, 3 the newest
 * picture: kernel/syscall.c, sys_camera_ctl */
int __cdecl __myos_camera_ctl(int op, void *arg)
{
    return (int)myos_camera_ctl(op, arg);
}
