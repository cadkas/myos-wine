/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * winemyos.drv — Wine mmdevapi audio driver for MyOS
 *
 * mmdevapi.dll (upstream Wine 11.6 PE build) loads its audio backend as a
 * "unix library": it calls __wine_load_unix_lib(L"wine<name>.drv") and then
 * __wine_unix_call(handle, code, args) with the codes/structs from
 * dlls/mmdevapi/unixlib.h.  On MyOS this DLL is an ordinary PE DLL that
 * exports the __wine_unix_call_funcs[] table; ntdll_myos registers the
 * table when the module is loaded (ntdll_myos_virtual.c) and the dispatcher
 * in ntdll_myos_clib.c indexes it.
 *
 * Backend: the kernel's single Intel HDA PCM stream (myos_audio_* syscalls,
 * drivers/hda.c): 16-bit PCM, a 4 x 16 KB DMA ring.  The driver opens it
 * once per process at a fixed 48 kHz / stereo / 16-bit format and MIXES all
 * started render streams into it: every stream is converted from its client
 * format (float, 8/16/24/32-bit PCM, 1-2 channels, any supported rate; linear
 * resampling to 48 kHz, mono duplicated to both channels) with its software
 * volume, summed in float and clipped.  Shared-mode mix format reported to
 * clients is 48 kHz stereo float32 (what Windows reports).  If the kernel
 * device is busy (another process holds it) the streams run "virtually":
 * their data is consumed on the clock and nothing is heard.
 *
 * The periodic work runs on the timer thread mmdevapi creates per stream
 * (timer_loop): each tick mixes whatever fits into the kernel ring and
 * signals the stream's event, like winealsa.drv does.
 */

#include <stdint.h>
#include <stddef.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winternl.h"
#include "mmreg.h"

#include "myos.h"
#include "winemyos_unixlib.h"

/* ---- small runtime -------------------------------------------------------- */

extern void *memcpy(void *, const void *, size_t);
extern void *memset(void *, int, size_t);

static void *drv_alloc(SIZE_T size)
{
    return RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, HEAP_ZERO_MEMORY, size);
}

static void drv_free(void *p)
{
    if (p) RtlFreeHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, p);
}

static void drv_log_num(const char *msg, long long v)
{
    char buf[200], num[24];
    int i = 0, n = 0, neg = v < 0;
    unsigned long long u = neg ? (unsigned long long)(-v) : (unsigned long long)v;
    const char *pre = "[WINEMYOS] ";
    while (*pre) buf[i++] = *pre++;
    while (*msg && i < 150) buf[i++] = *msg++;
    do { num[n++] = (char)('0' + u % 10); u /= 10; } while (u && n < 20);
    if (neg) buf[i++] = '-';
    while (n) buf[i++] = num[--n];
    buf[i++] = '\n';
    buf[i] = 0;
    myos_print(buf);
}

/* lifecycle trace (first 200 events): which stream calls arrive and finish - the second
 * stream of a Firefox process failed ("OpenCubeb() failed to init cubeb") without ever
 * reaching create_stream, the first one was never released */
static volatile LONG drv_trace_n;
static void drv_trace(const char *what, UINT64 stream, long long v)
{
    char msg[96];
    int i = 0;
    if (InterlockedIncrement(&drv_trace_n) > 200) return;
    while (*what && i < 60) msg[i++] = *what++;
    msg[i++] = ' ';
    {   /* stream handle in hex */
        static const char hx[] = "0123456789abcdef";
        int started = 0;
        for (int sh = 60; sh >= 0; sh -= 4) {
            int d = (int)((stream >> sh) & 15);
            if (d || started || sh == 0) { msg[i++] = hx[d]; started = 1; }
        }
    }
    msg[i++] = ' '; msg[i++] = 'v'; msg[i++] = '=';
    msg[i] = 0;
    drv_log_num(msg, v);
}

static int muldiv(long long a, long long b, long long c)
{
    return (int)(a * b / c);
}

/* ---- device / mixer ---------------------------------------------------------- */

static const WCHAR device_nameW[] = {'M','y','O','S',' ','H','D','A',' ','A','u','d','i','o',0};
static const char  device_id[]    = "hda0";

#define KERNEL_RING_BYTES   (4 * 16384)     /* drivers/hda.c: HDA_NUM_BUFFERS x HDA_BUF_SIZE */
#define KERNEL_CHUNK_BYTES  16384           /* a DMA buffer is submitted when full */

#define DEV_RATE            48000
#define DEV_CHANNELS        2
#define DEV_FRAME_BYTES     (2 * DEV_CHANNELS)
#define MIX_PERIOD_FRAMES   480             /* 10 ms at 48 kHz */
#define MIX_MAX_STREAMS     32

static const REFERENCE_TIME def_period = 100000;    /* 10 ms */
static const REFERENCE_TIME min_period = 50000;     /* 5 ms  */

struct stream;

static struct {
    RTL_CRITICAL_SECTION lock;
    int lock_init;
    int device_open;                    /* kernel HDA stream open at DEV_RATE/DEV_CHANNELS/16 */
    int device_running;
    struct stream *streams[MIX_MAX_STREAMS];
    int count;
    float accum[MIX_PERIOD_FRAMES * DEV_CHANNELS];
    INT16 out[MIX_PERIOD_FRAMES * DEV_CHANNELS];
    LONGLONG clock_ticks, clock_bytes;
    UINT64 dev_frames;                  /* frames handed to the kernel */
} mixer;

static int device_present(void)
{
    return myos_audio_get_device_count() > 0;
}

static int rate_supported(DWORD rate)
{
    switch (rate) {
    case 8000: case 11025: case 16000: case 22050: case 32000: case 44100: case 48000: case 88200: case 96000: return 1;
    default: return 0;
    }
}

static void mixer_lock_ensure(void)
{
    if (!mixer.lock_init) {
        RtlInitializeCriticalSection(&mixer.lock);
        mixer.lock_init = 1;
    }
}

static void mixer_lock(void)   { RtlEnterCriticalSection(&mixer.lock); }
static void mixer_unlock(void) { RtlLeaveCriticalSection(&mixer.lock); }

/* ---- stream ----------------------------------------------------------------- */

enum sample_kind { SK_S16, SK_FLOAT, SK_U8, SK_S32, SK_S24 };

struct stream
{
    WAVEFORMATEXTENSIBLE fmt_storage;
    WAVEFORMATEX *fmt;
    enum sample_kind kind;
    UINT32 in_frame_bytes;          /* client format frame size */
    DWORD flags;
    AUDCLNT_SHAREMODE share;
    EDataFlow flow;

    UINT32 bufsize_frames, period_frames;
    REFERENCE_TIME period_rt;

    BYTE *local_buffer;             /* client ring: bufsize_frames x in_frame_bytes */
    UINT32 lcl_offs_frames;         /* first frame not yet mixed */
    UINT32 wri_offs_frames;         /* next write position for GetBuffer */
    UINT32 held_frames;             /* frames in the ring not yet mixed */
    UINT64 written_frames;          /* frames the client released */
    UINT64 last_pos_frames;

    BYTE *tmp_buffer;               /* GetBuffer across the ring wrap */
    UINT32 tmp_buffer_frames;
    LONG getbuf_last;               /* <0: tmp_buffer in use */

    int started, please_quit, in_mixer;
    double src_frac;                /* resampler: fractional position inside the current frame */
    UINT64 consumed_frames;         /* client-rate frames consumed by the mixer */
    UINT64 consumed_at_dev_frames;  /* mixer.dev_frames when the last frame was consumed */
    UINT32 tail_wait;               /* mixer periods the last kept frames waited for a next buffer */

    LARGE_INTEGER virt_start;       /* device busy: consume on the clock */
    UINT64 virt_base_frames;

    HANDLE event;
    float vols[8];
    RTL_CRITICAL_SECTION lock;
};

static struct stream *get_stream(stream_handle h) { return (struct stream *)(UINT_PTR)h; }

static void stream_lock(struct stream *s)   { RtlEnterCriticalSection(&s->lock); }
static void stream_unlock(struct stream *s) { RtlLeaveCriticalSection(&s->lock); }

static volatile LONG res_fail_count, ev_set_count, ev_fail_count;
static volatile LONG res_fail_last;
static NTSTATUS unlock_result(struct stream *s, HRESULT *result, HRESULT value)
{
    *result = value;
    if (FAILED(value)) { InterlockedIncrement(&res_fail_count); res_fail_last = (LONG)value; }
    stream_unlock(s);
    return STATUS_SUCCESS;
}

static const GUID guid_pcm   = {0x00000001, 0x0000, 0x0010, {0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71}};
static const GUID guid_float = {0x00000003, 0x0000, 0x0010, {0x80,0x00,0x00,0xaa,0x00,0x38,0x9b,0x71}};

static int guid_equal(const GUID *a, const GUID *b)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (int i = 0; i < 16; i++) if (x[i] != y[i]) return 0;
    return 1;
}

/* Classify a client format; returns -1 when the mixer cannot take it. */
static int classify_format(const WAVEFORMATEX *fmt, enum sample_kind *kind)
{
    WORD tag = fmt->wFormatTag;
    WORD bits = fmt->wBitsPerSample;

    if (tag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE *ex = (const WAVEFORMATEXTENSIBLE *)fmt;
        if (fmt->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) return -1;
        if (guid_equal(&ex->SubFormat, &guid_float)) tag = WAVE_FORMAT_IEEE_FLOAT;
        else if (guid_equal(&ex->SubFormat, &guid_pcm)) tag = WAVE_FORMAT_PCM;
        else return -1;
    }
    if (fmt->nChannels < 1 || fmt->nChannels > 2) return -1;
    if (!rate_supported(fmt->nSamplesPerSec)) return -1;
    if (fmt->nBlockAlign != fmt->nChannels * bits / 8) return -1;

    if (tag == WAVE_FORMAT_IEEE_FLOAT) {
        if (bits != 32) return -1;
        *kind = SK_FLOAT;
        return 0;
    }
    if (tag != WAVE_FORMAT_PCM) return -1;
    switch (bits) {
    case 8:  *kind = SK_U8;  return 0;
    case 16: *kind = SK_S16; return 0;
    case 24: *kind = SK_S24; return 0;
    case 32: *kind = SK_S32; return 0;
    default: return -1;
    }
}

/* One sample of ring frame `frame`, channel `c`, as float in [-1, 1] (no volume). */
static float sample_at(const struct stream *s, UINT32 frame, UINT32 c)
{
    const BYTE *src = s->local_buffer + (size_t)frame * s->in_frame_bytes;
    switch (s->kind) {
    case SK_FLOAT: return ((const float *)src)[c];
    case SK_S16:   return ((const INT16 *)src)[c] / 32768.0f;
    case SK_U8:    return (src[c] - 128) / 128.0f;
    case SK_S32:   return ((const INT32 *)src)[c] / 2147483648.0f;
    case SK_S24: {
        const BYTE *p = src + c * 3;
        INT32 x = (INT32)((p[0] << 8) | (p[1] << 16) | ((INT32)p[2] << 24));
        return x / 2147483648.0f;
    }
    default: return 0.0f;
    }
}

static void silence_frames(const struct stream *s, BYTE *buf, UINT32 frames)
{
    if (s->kind == SK_U8) memset(buf, 128, (size_t)frames * s->in_frame_bytes);
    else memset(buf, 0, (size_t)frames * s->in_frame_bytes);
}

/* The kernel frees whole DMA descriptors. Between completions the hardware
 * keeps consuming PCM. Bound the audio clock by the last completed descriptor
 * and its successor so drift or a delayed timer can never run it past DMA.
 * All users hold mixer.lock. Positions are signed to include startup padding. */
static UINT32 device_queued_bytes(UINT32 free_bytes)
{
    const UINT32 capacity = KERNEL_RING_BYTES + KERNEL_CHUNK_BYTES;
    const UINT32 coarse = free_bytes >= capacity ? 0 : capacity - free_bytes;
    LONGLONG written = mixer.dev_frames * DEV_FRAME_BYTES;
    LONGLONG lower = written - coarse;
    LONGLONG upper = lower + KERNEL_CHUNK_BYTES - 1;
    LARGE_INTEGER now, frequency;
    LONGLONG predicted;

    if (!mixer.device_running) return coarse;
    NtQueryPerformanceCounter(&now, &frequency);
    if (!frequency.QuadPart) return coarse;
    if (!mixer.clock_ticks)
    {
        mixer.clock_ticks = now.QuadPart;
        mixer.clock_bytes = lower;
    }
    predicted = mixer.clock_bytes + (now.QuadPart - mixer.clock_ticks)
                * (DEV_RATE * DEV_FRAME_BYTES) / frequency.QuadPart;
    if (upper > written) upper = written;
    if (predicted < lower || predicted > upper)
    {
        predicted = predicted < lower ? lower : upper;
        mixer.clock_bytes = predicted;
        mixer.clock_ticks = now.QuadPart;
    }
    return (UINT32)(written - predicted);
}

/* Mix up to `frames` device frames of stream `s` into mixer.accum (stream
 * lock held).  Linear resampling from the client rate; stops early when the
 * ring runs dry (the stream underruns, its position does not advance).
 * Returns the number of device frames produced. */
static UINT32 stream_mix_into(struct stream *s, UINT32 frames)
{
    double step = (double)s->fmt->nSamplesPerSec / DEV_RATE;
    UINT32 ch = s->fmt->nChannels, produced = 0, c;
    float vol[2];

    vol[0] = s->vols[0];
    vol[1] = ch > 1 ? s->vols[1] : s->vols[0];

    while (produced < frames) {
        UINT32 f0, f1, need = 1;
        float frac, out[2];

        if (step != 1.0)
            need = step > 1.0 ? (UINT32)(s->src_frac + step) + 2 : 2;
        if (s->held_frames < need) {
            /* keep one frame for interpolation with the next buffer - but when no buffer
             * follows (the clip is over), the kept frames count as played after a few
             * periods: winmm marks a wave header done only when the position reaches
             * the last frame written */
            if (s->held_frames && !produced && ++s->tail_wait >= 4) {
                s->consumed_frames += s->held_frames;
                s->lcl_offs_frames = (s->lcl_offs_frames + s->held_frames) % s->bufsize_frames;
                s->held_frames = 0;
                s->src_frac = 0.0;
                s->tail_wait = 0;
                s->consumed_at_dev_frames = mixer.dev_frames;
            }
            break;
        }
        s->tail_wait = 0;
        f0 = s->lcl_offs_frames;
        f1 = need == 1 ? f0 : (f0 + 1) % s->bufsize_frames;
        frac = (float)s->src_frac;
        for (c = 0; c < 2; c++) {
            UINT32 sc = c < ch ? c : 0;
            float a = sample_at(s, f0, sc), b = sample_at(s, f1, sc);
            out[c] = (a + (b - a) * frac) * vol[c];
        }
        mixer.accum[produced * 2] += out[0];
        mixer.accum[produced * 2 + 1] += out[1];
        produced++;

        s->src_frac += step;
        while (s->src_frac >= 1.0 && s->held_frames) {
            s->src_frac -= 1.0;
            s->lcl_offs_frames = (s->lcl_offs_frames + 1) % s->bufsize_frames;
            s->held_frames--;
            s->consumed_frames++;
        }
    }
    if (produced) s->consumed_at_dev_frames = mixer.dev_frames + produced;
    return produced;
}

/* Called from any stream's timer thread, no stream lock held: push one or
 * more mixed periods into the kernel ring while it has room. */
/* once a second while a stream plays: what went to the HDA device (silence on the Surface while
 * Firefox delivered buffers - is it silent data, failing writes or a stalled device?) */
static UINT64 mixstat_frames, mixstat_fail, mixstat_starved, mixstat_last_ms;
static int mixstat_peak, mixstat_logs;
/* unix-call counters (defined with their wrappers below; tentative definitions) */
static volatile LONG cnt_drv_get_render_buffer, cnt_drv_release_render_buffer, cnt_drv_get_position,
                     cnt_drv_get_current_padding, cnt_drv_start, cnt_drv_stop, cnt_drv_reset,
                     cnt_drv_release_stream, cnt_drv_create_stream, cnt_drv_is_started, cnt_drv_timer_loop;
static LONG mixstat_prev[11];
static void mixer_stats(int any_started)
{
    LARGE_INTEGER now, freq;
    long long ms;
    NtQueryPerformanceCounter(&now, &freq);
    ms = freq.QuadPart ? now.QuadPart * 1000 / freq.QuadPart : 0;
    if (!mixstat_last_ms) mixstat_last_ms = ms;
    if (ms - (long long)mixstat_last_ms < 1000) return;
    if (any_started && mixstat_logs < 900) {
        char msg[160];
        int i = 0, v0 = mixer.count ? (int)(mixer.streams[0]->vols[0] * 1000.0f) : -1;
        const char *a = "mixer 1 s: frames ";
        mixstat_logs++;
        while (*a) msg[i++] = *a++;
        msg[i] = 0;
        drv_log_num(msg, (long long)mixstat_frames);
        drv_log_num("mixer 1 s: frames missing from all active streams ", (long long)mixstat_starved);
        drv_log_num("mixer 1 s: write failures ", (long long)mixstat_fail);
        drv_log_num("mixer 1 s: peak sample ", mixstat_peak);
        drv_log_num("mixer 1 s: streams ", mixer.count);
        drv_log_num("mixer 1 s: stream0 volume x1000 ", v0);
        drv_log_num("mixer 1 s: device free bytes ", (long long)myos_audio_get_free_space());
        {   /* what the clients did in that second: a stream that stays started while Firefox stops
             * calling get/release_render_buffer plays silence (peak 0) */
            volatile LONG *cs[11] = { &cnt_drv_get_render_buffer, &cnt_drv_release_render_buffer, &cnt_drv_get_position,
                                      &cnt_drv_get_current_padding, &cnt_drv_start, &cnt_drv_stop, &cnt_drv_reset,
                                      &cnt_drv_release_stream, &cnt_drv_create_stream, &cnt_drv_is_started, &cnt_drv_timer_loop };
            static const char *nm[11] = { "get_render ", "release_render ", "get_position ", "get_padding ", "start ",
                                          "stop ", "reset ", "release_stream ", "create_stream ", "is_started ", "timer_loop " };
            char line[200];
            int k, p = 0;
            const char *h = "mixer 1 s calls: ";
            while (*h) line[p++] = *h++;
            for (k = 0; k < 11; k++) {
                LONG v = *cs[k], dlt = v - mixstat_prev[k];
                char num[16]; int q = 0, neg = dlt < 0; unsigned long u = neg ? -dlt : dlt;
                mixstat_prev[k] = v;
                if (!dlt) continue;
                { const char *s = nm[k]; while (*s && p < 180) line[p++] = *s++; }
                do { num[q++] = '0' + u % 10; u /= 10; } while (u && q < 15);
                if (neg && p < 180) line[p++] = '-';
                while (q && p < 180) line[p++] = num[--q];
                if (p < 180) line[p++] = ' ';
            }
            line[p] = 0;
            drv_log_num(line, (long long)mixer.count);
            {
                static LONG prev_set, prev_fail, prev_res;
                LONG a = ev_set_count, b = ev_fail_count, c = res_fail_count;
                drv_log_num("mixer 1 s: events set ", a - prev_set);
                if (b != prev_fail) drv_log_num("mixer 1 s: event set failures ", b - prev_fail);
                if (c != prev_res) { drv_log_num("mixer 1 s: HRESULT failures ", c - prev_res); drv_log_num("mixer 1 s: last failing HRESULT ", (long long)(unsigned)res_fail_last); }
                prev_set = a; prev_fail = b; prev_res = c;
            }
        }
    }
    mixstat_frames = mixstat_fail = mixstat_starved = 0;
    mixstat_peak = 0;
    mixstat_last_ms = ms;
}

static void mixer_pump(void)
{
    mixer_lock();
    if (mixer.device_open) {
        UINT32 cap_bytes = KERNEL_CHUNK_BYTES + 2 * MIX_PERIOD_FRAMES * DEV_FRAME_BYTES;
        int rounds = 0, any_started = 0;

        while (rounds++ < 8) {
            UINT32 freeb = myos_audio_get_free_space();
            UINT32 queued = device_queued_bytes(freeb);
            UINT32 frames = MIX_PERIOD_FRAMES, mixed = 0, i;
            if (queued >= cap_bytes || freeb < MIX_PERIOD_FRAMES * DEV_FRAME_BYTES) break;

            memset(mixer.accum, 0, sizeof(mixer.accum));
            any_started = 0;
            for (i = 0; i < (UINT32)mixer.count; i++) {
                struct stream *s = mixer.streams[i];
                stream_lock(s);
                if (s->started) {
                    UINT32 produced = stream_mix_into(s, frames);
                    any_started = 1;
                    if (produced > mixed) mixed = produced;
                }
                stream_unlock(s);
            }
            /* A client can miss its timer tick while the device still holds
             * playable audio. Leave that space for its next buffer. Near the
             * hardware cursor, keep writing silence to cover a true underrun. */
            if (any_started && mixed < frames && queued >= 2 * MIX_PERIOD_FRAMES * DEV_FRAME_BYTES) {
                if (!mixed) break;
                frames = mixed;
            }
            for (i = 0; i < frames * DEV_CHANNELS; i++) {
                float v = mixer.accum[i];
                int a;
                if (v > 1.0f) v = 1.0f;
                if (v < -1.0f) v = -1.0f;
                mixer.out[i] = (INT16)(v * 32767.0f);
                a = mixer.out[i] < 0 ? -mixer.out[i] : mixer.out[i];
                if (a > mixstat_peak) mixstat_peak = a;
            }
            if (myos_audio_write(mixer.out, frames * DEV_FRAME_BYTES) < 0) { mixstat_fail++; break; }
            if (any_started) mixstat_starved += frames - mixed;
            mixstat_frames += frames;
            mixer.dev_frames += frames;
            if (!any_started && queued >= MIX_PERIOD_FRAMES * DEV_FRAME_BYTES) break;   /* idle: one period of silence is enough */
        }
        if (any_started && !mixer.device_running) { myos_audio_start(); mixer.device_running = 1; }
        mixer_stats(any_started);
    } else {
        /* no device: consume on the clock */
        int i;
        for (i = 0; i < mixer.count; i++) {
            struct stream *s = mixer.streams[i];
            stream_lock(s);
            if (s->started) {
                LARGE_INTEGER now, freq;
                UINT64 target, consume;
                NtQueryPerformanceCounter(&now, &freq);
                target = s->virt_base_frames +
                         (UINT64)((now.QuadPart - s->virt_start.QuadPart) * (INT64)s->fmt->nSamplesPerSec / freq.QuadPart);
                consume = target > s->consumed_frames ? target - s->consumed_frames : 0;
                if (consume > s->held_frames) consume = s->held_frames;
                s->lcl_offs_frames = (UINT32)((s->lcl_offs_frames + consume) % s->bufsize_frames);
                s->held_frames -= (UINT32)consume;
                s->consumed_frames += consume;
            }
            stream_unlock(s);
        }
    }
    mixer_unlock();
}

static void mixer_add(struct stream *s)
{
    mixer_lock();
    if (mixer.count < MIX_MAX_STREAMS) {
        mixer.streams[mixer.count++] = s;
        s->in_mixer = 1;
    }
    if (!mixer.device_open && device_present() &&
        myos_audio_open(DEV_RATE, 16, DEV_CHANNELS) == 0) {
        mixer.device_open = 1;
        mixer.device_running = 0;
        mixer.dev_frames = 0;
        mixer.clock_ticks = 0;
    }
    mixer_unlock();
}

static void mixer_remove(struct stream *s)
{
    int i;
    mixer_lock();
    for (i = 0; i < mixer.count; i++) {
        if (mixer.streams[i] == s) {
            mixer.streams[i] = mixer.streams[--mixer.count];
            break;
        }
    }
    s->in_mixer = 0;
    if (!mixer.count && mixer.device_open) {
        myos_audio_stop();
        myos_audio_close();
        mixer.device_open = 0;
        mixer.device_running = 0;
    }
    mixer_unlock();
}

/* ---- unix_funcs ---------------------------------------------------------------- */

/* ---- capture (microphone) ------------------------------------------------------
 * The kernel records 48 kHz / 16 bit / stereo (myos_audio_capture).  One capture
 * stream at a time owns it.  Its timer thread fetches what was recorded, converts
 * it to the client's format (linear resampling, stereo -> mono by the mean) and
 * appends it to the stream's ring; a client that does not fetch loses the oldest. */
#define AUDCLNT_S_BUFFER_EMPTY ((HRESULT)0x08890001)
static struct stream *cap_owner;
static const WCHAR cap_nameW[] = {'M','y','O','S',' ','H','D','A',0};      /* shown as "Microphone (MyOS HDA)" */
static const char  cap_id[]    = "hda0mic";

static void cap_put(struct stream *s, float l, float r)
{
    BYTE *dst;
    float v[2];
    UINT32 c, ch = s->fmt->nChannels;
    if (ch == 1) v[0] = (l + r) * 0.5f; else { v[0] = l; v[1] = r; }
    if (s->held_frames == s->bufsize_frames) {              /* the client is behind: the oldest frame goes */
        s->lcl_offs_frames = (s->lcl_offs_frames + 1) % s->bufsize_frames;
        s->held_frames--;
    }
    dst = s->local_buffer + (size_t)s->wri_offs_frames * s->in_frame_bytes;
    for (c = 0; c < ch; c++) {
        float x = v[c] > 1.0f ? 1.0f : v[c] < -1.0f ? -1.0f : v[c];
        switch (s->kind) {
        case SK_FLOAT: ((float *)dst)[c] = x; break;
        case SK_S16:   ((INT16 *)dst)[c] = (INT16)(x * 32767.0f); break;
        case SK_U8:    dst[c] = (BYTE)(128 + (int)(x * 127.0f)); break;
        case SK_S32:   ((INT32 *)dst)[c] = (INT32)(x * 2147483000.0f); break;
        case SK_S24: { INT32 q = (INT32)(x * 8388607.0f); dst[c * 3] = (BYTE)q; dst[c * 3 + 1] = (BYTE)(q >> 8); dst[c * 3 + 2] = (BYTE)(q >> 16); break; }
        }
    }
    s->wri_offs_frames = (s->wri_offs_frames + 1) % s->bufsize_frames;
    s->held_frames++;
    s->written_frames++;
}

/* Fetches recorded sound for the capture stream.  Returns 1 when frames were added. */
static int cap_pump(struct stream *s)
{
    static INT16 in[2 * 4800];
    static float prev_l, prev_r;
    double step = (double)DEV_RATE / (double)s->fmt->nSamplesPerSec;
    int n, i, any = 0;
    if (cap_owner != s || !s->started) return 0;
    n = myos_audio_capture(2, in, sizeof(in));
    if (n <= 0) return 0;
    stream_lock(s);
    for (i = 0; i + 3 < n; i += 4) {
        float l = in[i / 2] / 32768.0f, r = in[i / 2 + 1] / 32768.0f;
        while (s->src_frac < 1.0) {
            float f = (float)s->src_frac;
            cap_put(s, prev_l + (l - prev_l) * f, prev_r + (r - prev_r) * f);
            s->src_frac += step;
            any = 1;
        }
        s->src_frac -= 1.0;
        prev_l = l; prev_r = r;
    }
    stream_unlock(s);
    return any;
}

static void cap_release(struct stream *s)
{
    if (cap_owner == s) { myos_audio_capture(1, 0, 0); cap_owner = NULL; }
}

static NTSTATUS drv_not_implemented(void *args)
{
    (void)args;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_process_attach(void *args)
{
    (void)args;
    mixer_lock_ensure();
    drv_log_num("process_attach, HDA devices: ", device_present());
    return STATUS_SUCCESS;
}

static NTSTATUS drv_main_loop(void *args)
{
    struct main_loop_params *params = args;
    NtSetEvent(params->event, NULL);
    return STATUS_SUCCESS;
}

static NTSTATUS drv_test_connect(void *args)
{
    struct test_connect_params *params = args;
    params->priority = device_present() ? Priority_Preferred : Priority_Unavailable;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_get_endpoint_ids(void *args)
{
    struct get_endpoint_ids_params *params = args;
    unsigned int name_len = sizeof(device_nameW);          /* bytes incl. NUL */
    unsigned int dev_len = (sizeof(device_id) + 1) & ~1u;  /* bytes, even */
    unsigned int needed;

    params->num = 0;
    params->default_idx = 0;
    if (params->flow == eCapture && myos_audio_capture(3, 0, 0) > 0) {
        unsigned int cn = sizeof(cap_nameW), cd = (sizeof(cap_id) + 1) & ~1u;
        needed = sizeof(struct endpoint) + cn + cd;
        params->num = 1;
        if (needed > params->size) {
            params->size = needed;
            params->result = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
            return STATUS_SUCCESS;
        }
        params->endpoints[0].name = sizeof(struct endpoint);
        params->endpoints[0].device = sizeof(struct endpoint) + cn;
        memcpy((char *)params->endpoints + params->endpoints[0].name, cap_nameW, cn);
        memcpy((char *)params->endpoints + params->endpoints[0].device, cap_id, sizeof(cap_id));
        params->result = S_OK;
        return STATUS_SUCCESS;
    }
    if (params->flow != eRender || !device_present()) {
        params->result = S_OK;
        return STATUS_SUCCESS;
    }
    needed = sizeof(struct endpoint) + name_len + dev_len;
    params->num = 1;
    if (needed > params->size) {
        params->size = needed;
        params->result = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
        return STATUS_SUCCESS;
    }
    params->endpoints[0].name = sizeof(struct endpoint);
    params->endpoints[0].device = sizeof(struct endpoint) + name_len;
    memcpy((char *)params->endpoints + params->endpoints[0].name, device_nameW, name_len);
    memcpy((char *)params->endpoints + params->endpoints[0].device, device_id, sizeof(device_id));
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_create_stream(void *args)
{
    struct create_stream_params *params = args;
    struct stream *s;
    drv_trace("create_stream request, rate", 0, params->fmt ? (long long)params->fmt->nSamplesPerSec : -1);
    enum sample_kind kind;
    SIZE_T size;
    unsigned int i;

    params->result = S_OK;
    if (params->flow != eRender && !(params->flow == eCapture && myos_audio_capture(3, 0, 0) > 0)) {
        params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE;
        return STATUS_SUCCESS;
    }
    if (classify_format(params->fmt, &kind) < 0) {
        params->result = AUDCLNT_E_UNSUPPORTED_FORMAT;
        return STATUS_SUCCESS;
    }

    s = drv_alloc(sizeof(*s));
    if (!s) { params->result = E_OUTOFMEMORY; return STATUS_SUCCESS; }

    size = params->fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? sizeof(WAVEFORMATEXTENSIBLE) : sizeof(WAVEFORMATEX);
    memcpy(&s->fmt_storage, params->fmt, size);
    s->fmt = &s->fmt_storage.Format;
    s->fmt->cbSize = (WORD)(size - sizeof(WAVEFORMATEX));
    s->kind = kind;
    s->flow = params->flow;
    s->share = params->share;
    s->flags = params->flags;
    s->in_frame_bytes = s->fmt->nBlockAlign;
    s->period_rt = params->period ? params->period : def_period;
    s->period_frames = muldiv(s->fmt->nSamplesPerSec, s->period_rt, 10000000);
    if (!s->period_frames) { drv_free(s); params->result = E_INVALIDARG; return STATUS_SUCCESS; }
    s->bufsize_frames = muldiv(params->duration, s->fmt->nSamplesPerSec, 10000000);
    if (s->bufsize_frames < 4 * s->period_frames) s->bufsize_frames = 4 * s->period_frames;
    if (params->share == AUDCLNT_SHAREMODE_EXCLUSIVE)
        s->bufsize_frames -= s->bufsize_frames % s->period_frames;

    s->local_buffer = drv_alloc((SIZE_T)s->bufsize_frames * s->in_frame_bytes);
    if (!s->local_buffer) {
        drv_free(s);
        params->result = E_OUTOFMEMORY;
        return STATUS_SUCCESS;
    }
    silence_frames(s, s->local_buffer, s->bufsize_frames);
    for (i = 0; i < 8; i++) s->vols[i] = 1.0f;
    RtlInitializeCriticalSection(&s->lock);

    mixer_lock_ensure();
    if (s->flow == eCapture) {
        drv_log_num("capture stream created, rate ", s->fmt->nSamplesPerSec);
        *params->channel_count = s->fmt->nChannels;
        *params->stream = (stream_handle)(UINT_PTR)s;
        return STATUS_SUCCESS;
    }
    mixer_add(s);

    drv_log_num(mixer.device_open ? "stream created (mixed onto the HDA device), rate " : "stream created (virtual: device busy), rate ",
                s->fmt->nSamplesPerSec);
    drv_log_num("  channels ", s->fmt->nChannels);
    drv_log_num("  client bits ", s->fmt->wBitsPerSample);
    drv_log_num("  period frames ", s->period_frames);
    drv_log_num("  buffer frames ", s->bufsize_frames);
    drv_log_num("  streams in mixer ", mixer.count);

    *params->channel_count = s->fmt->nChannels;
    *params->stream = (stream_handle)(UINT_PTR)s;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_release_stream(void *args)
{
    struct release_stream_params *params = args;
    struct stream *s = get_stream(params->stream);

    drv_trace("release begin", params->stream, params->timer_thread ? 1 : 0);
    if (params->timer_thread) {
        LARGE_INTEGER to;
        NTSTATUS st;
        s->please_quit = TRUE;
        to.QuadPart = -20000000LL;                /* 2 s: a timer thread stuck in the pump must not hang the caller */
        st = NtWaitForSingleObject(params->timer_thread, FALSE, &to);
        if (st != STATUS_SUCCESS) drv_trace("release: timer thread did not end, status", params->stream, (long long)st);
        NtClose(params->timer_thread);
    }
    if (s->flow == eCapture) cap_release(s);
    else mixer_remove(s);
    drv_trace("release done, streams in mixer", params->stream, mixer.count);
    RtlDeleteCriticalSection(&s->lock);
    drv_free(s->local_buffer);
    drv_free(s->tmp_buffer);
    drv_free(s);
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_start(void *args)
{
    struct start_params *params = args;
    struct stream *s = get_stream(params->stream);

    drv_trace("start", params->stream, s->started);

    stream_lock(s);
    if ((s->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) && !s->event)
        return unlock_result(s, &params->result, AUDCLNT_E_EVENTHANDLE_NOT_SET);
    if (s->started)
        return unlock_result(s, &params->result, AUDCLNT_E_NOT_STOPPED);
    if (s->flow == eCapture) {
        if (cap_owner && cap_owner != s) return unlock_result(s, &params->result, AUDCLNT_E_DEVICE_IN_USE);
        if (cap_owner != s) {
            if (myos_audio_capture(0, 0, 0) < 0) return unlock_result(s, &params->result, AUDCLNT_E_DEVICE_IN_USE);
            cap_owner = s;
        }
        s->src_frac = 0;
        s->started = TRUE;
        return unlock_result(s, &params->result, S_OK);
    }
    {
        LARGE_INTEGER freq;
        NtQueryPerformanceCounter(&s->virt_start, &freq);
        s->virt_base_frames = s->consumed_frames;
    }
    s->started = TRUE;
    stream_unlock(s);
    mixer_pump();
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_stop(void *args)
{
    struct stop_params *params = args;
    struct stream *s = get_stream(params->stream);

    drv_trace("stop", params->stream, s->started);

    stream_lock(s);
    if (!s->started)
        return unlock_result(s, &params->result, S_FALSE);
    s->started = FALSE;
    if (s->flow == eCapture) cap_release(s);
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_reset(void *args)
{
    struct reset_params *params = args;
    struct stream *s = get_stream(params->stream);

    stream_lock(s);
    if (s->started)
        return unlock_result(s, &params->result, AUDCLNT_E_NOT_STOPPED);
    if (s->getbuf_last)
        return unlock_result(s, &params->result, AUDCLNT_E_BUFFER_OPERATION_PENDING);
    s->written_frames = 0;
    s->last_pos_frames = 0;
    s->held_frames = 0;
    s->lcl_offs_frames = 0;
    s->wri_offs_frames = 0;
    s->consumed_frames = 0;
    s->src_frac = 0;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_timer_loop(void *args)
{
    struct timer_loop_params *params = args;
    struct stream *s = get_stream(params->stream);
    LARGE_INTEGER delay;

    delay.QuadPart = -s->period_rt;
    drv_trace("timer thread start", params->stream, 0);
    while (!s->please_quit) {
        if (s->flow == eCapture) (void)cap_pump(s);
        else mixer_pump();
        stream_lock(s);
        if (s->event && s->started) {
            NTSTATUS est = NtSetEvent(s->event, NULL);
            InterlockedIncrement(&ev_set_count);
            if (est) InterlockedIncrement(&ev_fail_count);
        }
        stream_unlock(s);
        NtDelayExecution(FALSE, &delay);
    }
    drv_trace("timer thread end", params->stream, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS drv_get_render_buffer(void *args)
{
    struct get_render_buffer_params *params = args;
    struct stream *s = get_stream(params->stream);
    UINT32 write_pos, frames = params->frames;

    stream_lock(s);
    if (s->getbuf_last)
        return unlock_result(s, &params->result, AUDCLNT_E_OUT_OF_ORDER);
    if (!frames)
        return unlock_result(s, &params->result, S_OK);
    if (s->held_frames + frames > s->bufsize_frames)
        return unlock_result(s, &params->result, AUDCLNT_E_BUFFER_TOO_LARGE);

    write_pos = s->wri_offs_frames;
    if (write_pos + frames > s->bufsize_frames) {
        if (s->tmp_buffer_frames < frames) {
            drv_free(s->tmp_buffer);
            s->tmp_buffer = drv_alloc((SIZE_T)frames * s->in_frame_bytes);
            if (!s->tmp_buffer) {
                s->tmp_buffer_frames = 0;
                return unlock_result(s, &params->result, E_OUTOFMEMORY);
            }
            s->tmp_buffer_frames = frames;
        }
        *params->data = s->tmp_buffer;
        s->getbuf_last = -(LONG)frames;
    } else {
        *params->data = s->local_buffer + (size_t)write_pos * s->in_frame_bytes;
        s->getbuf_last = (LONG)frames;
    }
    silence_frames(s, *params->data, frames);
    return unlock_result(s, &params->result, S_OK);
}

static void wrap_buffer(struct stream *s, const BYTE *buffer, UINT32 written_frames)
{
    UINT32 write_offs_bytes = s->wri_offs_frames * s->in_frame_bytes;
    UINT32 chunk_bytes = (s->bufsize_frames - s->wri_offs_frames) * s->in_frame_bytes;
    UINT32 written_bytes = written_frames * s->in_frame_bytes;

    if (written_bytes <= chunk_bytes) {
        memcpy(s->local_buffer + write_offs_bytes, buffer, written_bytes);
    } else {
        memcpy(s->local_buffer + write_offs_bytes, buffer, chunk_bytes);
        memcpy(s->local_buffer, buffer + chunk_bytes, written_bytes - chunk_bytes);
    }
}

static NTSTATUS drv_release_render_buffer(void *args)
{
    struct release_render_buffer_params *params = args;
    struct stream *s = get_stream(params->stream);
    UINT32 written_frames = params->written_frames;
    BYTE *buffer;

    stream_lock(s);
    if (!written_frames) {
        s->getbuf_last = 0;
        return unlock_result(s, &params->result, S_OK);
    }
    if (!s->getbuf_last)
        return unlock_result(s, &params->result, AUDCLNT_E_OUT_OF_ORDER);
    if (written_frames > (UINT32)(s->getbuf_last >= 0 ? s->getbuf_last : -s->getbuf_last))
        return unlock_result(s, &params->result, AUDCLNT_E_INVALID_SIZE);

    buffer = s->getbuf_last >= 0 ? s->local_buffer + (size_t)s->wri_offs_frames * s->in_frame_bytes
                                 : s->tmp_buffer;
    if (params->flags & AUDCLNT_BUFFERFLAGS_SILENT)
        silence_frames(s, buffer, written_frames);
    if (s->getbuf_last < 0)
        wrap_buffer(s, buffer, written_frames);

    s->wri_offs_frames = (s->wri_offs_frames + written_frames) % s->bufsize_frames;
    s->held_frames += written_frames;
    s->written_frames += written_frames;
    s->getbuf_last = 0;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_get_capture_buffer(void *args)
{
    struct get_capture_buffer_params *params = args;
    struct stream *s = get_stream(params->stream);
    UINT32 first;

    if (s->flow != eCapture) { params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }
    stream_lock(s);
    if (!params->data || !params->frames || !params->flags) return unlock_result(s, &params->result, E_POINTER);
    if (s->getbuf_last) return unlock_result(s, &params->result, AUDCLNT_E_OUT_OF_ORDER);
    if (s->held_frames < s->period_frames) {
        *params->frames = 0;
        return unlock_result(s, &params->result, AUDCLNT_S_BUFFER_EMPTY);
    }
    *params->flags = 0;
    first = s->bufsize_frames - s->lcl_offs_frames;
    if (first < s->period_frames) {                          /* across the ring's end: through a copy */
        if (s->tmp_buffer_frames < s->period_frames) {
            drv_free(s->tmp_buffer);
            s->tmp_buffer = drv_alloc((SIZE_T)s->period_frames * s->in_frame_bytes);
            if (!s->tmp_buffer) { s->tmp_buffer_frames = 0; return unlock_result(s, &params->result, E_OUTOFMEMORY); }
            s->tmp_buffer_frames = s->period_frames;
        }
        memcpy(s->tmp_buffer, s->local_buffer + (size_t)s->lcl_offs_frames * s->in_frame_bytes, (size_t)first * s->in_frame_bytes);
        memcpy(s->tmp_buffer + (size_t)first * s->in_frame_bytes, s->local_buffer, (size_t)(s->period_frames - first) * s->in_frame_bytes);
        *params->data = s->tmp_buffer;
    } else *params->data = s->local_buffer + (size_t)s->lcl_offs_frames * s->in_frame_bytes;
    s->getbuf_last = *params->frames = s->period_frames;
    if (params->devpos) *params->devpos = s->written_frames - s->held_frames;
    if (params->qpcpos) {
        LARGE_INTEGER now, freq;
        NtQueryPerformanceCounter(&now, &freq);
        *params->qpcpos = freq.QuadPart ? (UINT64)(now.QuadPart * 10000000 / freq.QuadPart) : 0;
    }
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_release_capture_buffer(void *args)
{
    struct release_capture_buffer_params *params = args;
    struct stream *s = get_stream(params->stream);

    if (s->flow != eCapture) { params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }
    stream_lock(s);
    if (!params->done) { s->getbuf_last = 0; return unlock_result(s, &params->result, S_OK); }
    if (!s->getbuf_last) return unlock_result(s, &params->result, AUDCLNT_E_OUT_OF_ORDER);
    if ((UINT32)s->getbuf_last != params->done) return unlock_result(s, &params->result, AUDCLNT_E_INVALID_SIZE);
    s->lcl_offs_frames = (s->lcl_offs_frames + params->done) % s->bufsize_frames;
    s->held_frames = s->held_frames > params->done ? s->held_frames - params->done : 0;
    s->getbuf_last = 0;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_is_format_supported(void *args)
{
    struct is_format_supported_params *params = args;
    enum sample_kind kind;
    drv_trace("is_format_supported, rate", 0, params->fmt_in ? (long long)params->fmt_in->nSamplesPerSec : -1);

    if (params->flow != eRender && params->flow != eCapture) { params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }
    if (!params->fmt_in) { params->result = E_POINTER; return STATUS_SUCCESS; }
    if (params->fmt_in->nChannels > 2) { params->result = S_FALSE; return STATUS_SUCCESS; }
    params->result = classify_format(params->fmt_in, &kind) == 0 ? S_OK : AUDCLNT_E_UNSUPPORTED_FORMAT;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_get_mix_format(void *args)
{
    struct get_mix_format_params *params = args;
    WAVEFORMATEXTENSIBLE *fmt = params->fmt;
    drv_trace("get_mix_format", 0, 0);

    if (params->flow != eRender && params->flow != eCapture) { params->result = AUDCLNT_E_WRONG_ENDPOINT_TYPE; return STATUS_SUCCESS; }
    memset(fmt, 0, sizeof(*fmt));
    fmt->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt->Format.nChannels = DEV_CHANNELS;
    fmt->Format.nSamplesPerSec = DEV_RATE;
    fmt->Format.wBitsPerSample = 32;
    fmt->Format.nBlockAlign = (WORD)(fmt->Format.wBitsPerSample * fmt->Format.nChannels / 8);
    fmt->Format.nAvgBytesPerSec = fmt->Format.nSamplesPerSec * fmt->Format.nBlockAlign;
    fmt->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    fmt->Samples.wValidBitsPerSample = 32;
    fmt->dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    fmt->SubFormat = guid_float;
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_get_device_period(void *args)
{
    struct get_device_period_params *params = args;
    if (params->def_period) *params->def_period = def_period;
    if (params->min_period) *params->min_period = min_period;
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_get_buffer_size(void *args)
{
    struct get_buffer_size_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    *params->frames = s->bufsize_frames;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_get_latency(void *args)
{
    struct get_latency_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    /* one mixer period + one 16 KB DMA chunk in the kernel */
    *params->latency = s->period_rt +
        muldiv(KERNEL_CHUNK_BYTES / DEV_FRAME_BYTES, 10000000, DEV_RATE);
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_get_current_padding(void *args)
{
    struct get_current_padding_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    *params->padding = s->held_frames;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_get_next_packet_size(void *args)
{
    struct get_next_packet_size_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    *params->frames = s->flow == eCapture && s->held_frames >= s->period_frames ? s->period_frames : 0;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_get_frequency(void *args)
{
    struct get_frequency_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    if (s->share == AUDCLNT_SHAREMODE_SHARED)
        *params->freq = (UINT64)s->fmt->nSamplesPerSec * s->fmt->nBlockAlign;
    else
        *params->freq = s->fmt->nSamplesPerSec;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_get_position(void *args)
{
    struct get_position_params *params = args;
    struct stream *s = get_stream(params->stream);
    UINT64 position;

    if (params->device) { params->result = E_NOTIMPL; return STATUS_SUCCESS; }
    if (s->flow == eCapture) {
        stream_lock(s);
        *params->pos = s->share == AUDCLNT_SHAREMODE_SHARED ? s->written_frames * s->fmt->nBlockAlign : s->written_frames;
        if (params->qpctime) { LARGE_INTEGER now, freq; NtQueryPerformanceCounter(&now, &freq); *params->qpctime = freq.QuadPart ? (UINT64)(now.QuadPart * 10000000 / freq.QuadPart) : 0; }
        return unlock_result(s, &params->result, S_OK);
    }

    mixer_lock();
    stream_lock(s);
    position = s->consumed_frames;
    if (mixer.device_open) {
        /* frames consumed by the mixer but still queued in the kernel ring */
        UINT64 queued_dev = device_queued_bytes(myos_audio_get_free_space()) / DEV_FRAME_BYTES;
        /* what the mixer wrote after this stream's last frame (silence, other streams)
         * is queued behind it and does not hold its position back */
        UINT64 after = mixer.dev_frames - s->consumed_at_dev_frames;
        queued_dev = queued_dev > after ? queued_dev - after : 0;
        UINT64 queued_client = queued_dev * s->fmt->nSamplesPerSec / DEV_RATE;
        position = position > queued_client ? position - queued_client : 0;
    }
    if (position > s->written_frames) position = s->written_frames;
    if (position < s->last_pos_frames) position = s->last_pos_frames;
    else s->last_pos_frames = position;

    if (s->share == AUDCLNT_SHAREMODE_SHARED)
        *params->pos = position * s->fmt->nBlockAlign;
    else
        *params->pos = position;
    if (params->qpctime) {
        LARGE_INTEGER stamp, freq;
        NtQueryPerformanceCounter(&stamp, &freq);
        *params->qpctime = (stamp.QuadPart * (INT64)10000000) / freq.QuadPart;
    }
    stream_unlock(s);
    mixer_unlock();
    params->result = S_OK;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_set_volumes(void *args)
{
    struct set_volumes_params *params = args;
    struct stream *s = get_stream(params->stream);
    unsigned int i;
    stream_lock(s);
    for (i = 0; i < s->fmt->nChannels && i < 8; i++)
        s->vols[i] = params->volumes[i] * params->session_volumes[i] * params->master_volume;
    stream_unlock(s);
    drv_trace("set_volumes ch0 x1000 (volume*session*master)", params->stream, (long long)(s->vols[0] * 1000.0f));
    return STATUS_SUCCESS;
}

static NTSTATUS drv_set_event_handle(void *args)
{
    struct set_event_handle_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    if (!(s->flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK))
        return unlock_result(s, &params->result, AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED);
    if (s->event)
        return unlock_result(s, &params->result, HRESULT_FROM_WIN32(ERROR_INVALID_NAME));
    s->event = params->event;
    return unlock_result(s, &params->result, S_OK);
}

static NTSTATUS drv_is_started(void *args)
{
    struct is_started_params *params = args;
    struct stream *s = get_stream(params->stream);
    stream_lock(s);
    return unlock_result(s, &params->result, s->started ? S_OK : S_FALSE);
}

static NTSTATUS drv_get_prop_value(void *args)
{
    struct get_prop_value_params *params = args;
    static const MYOS_PROPERTYKEY devicepath_key = {
        {0xb3f8fa53, 0x0004, 0x438e, {0x90, 0x03, 0x51, 0xa4, 0x6e, 0x13, 0x9b, 0xfc}}, 2 };
    static const MYOS_PROPERTYKEY physical_speakers_key = {
        {0x1da5d803, 0xd492, 0x4edd, {0x8c, 0x23, 0xe0, 0xc0, 0xff, 0xee, 0x7f, 0x0e}}, 3 };

    if (guid_equal(&params->prop->fmtid, &devicepath_key.fmtid) && params->prop->pid == devicepath_key.pid) {
        static const WCHAR path[] = {'{','1','}','.','R','O','O','T','\\','M','E','D','I','A','\\','0','0','0','0',0};
        if (*params->buffer_size < sizeof(path)) {
            params->result = E_NOT_SUFFICIENT_BUFFER;
            *params->buffer_size = sizeof(path);
            return STATUS_SUCCESS;
        }
        memcpy(params->buffer, path, sizeof(path));
        params->value->vt = VT_LPWSTR;
        params->value->pwszVal = params->buffer;
        params->result = S_OK;
        return STATUS_SUCCESS;
    }
    if (params->flow == eRender &&
        guid_equal(&params->prop->fmtid, &physical_speakers_key.fmtid) && params->prop->pid == physical_speakers_key.pid) {
        params->value->vt = VT_UI4;
        params->value->ulVal = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
        params->result = S_OK;
        return STATUS_SUCCESS;
    }
    params->result = E_NOTIMPL;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_midi_get_driver(void *args)
{
    WCHAR *name = args;
    if (name) name[0] = 0;      /* no MIDI: mmdevapi then uses this driver, whose midi_* calls fail softly */
    return STATUS_SUCCESS;
}

static NTSTATUS drv_midi_init(void *args)
{
    struct midi_init_params *params = args;
    if (params && params->err) *params->err = 3 /* MMSYSERR_NOTENABLED */;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_midi_message(void *args)
{
    struct midi_out_message_params *params = args;
    if (params && params->err) *params->err = 2 /* MMSYSERR_BADDEVICEID */;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_midi_notify_wait(void *args)
{
    struct midi_notify_wait_params *params = args;
    if (params && params->quit) *params->quit = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS drv_aux_message(void *args)
{
    struct aux_message_params *params = args;
    if (params && params->err) *params->err = 2 /* MMSYSERR_BADDEVICEID */;
    return STATUS_SUCCESS;
}

/* Order = enum unix_funcs in dlls/mmdevapi/unixlib.h (Wine 11.6). */
/* Every unix call with begin/end in the log (first 8 calls per function, timestamps in ms):
 * a call that begins and never ends is the one the AudioIPC server hangs in. */
static void drv_call_trace(const char *fn, volatile LONG *cnt, int end, NTSTATUS st)
{
    LARGE_INTEGER now, freq;
    long long ms;
    char msg[96];
    int i = 0;
    if (!end) InterlockedIncrement(cnt);                /* counted always: mixer_stats prints the per-second deltas */
    if (*cnt > 8) return;
    NtQueryPerformanceCounter(&now, &freq);
    ms = freq.QuadPart ? now.QuadPart * 1000 / freq.QuadPart : 0;
    while (*fn && i < 50) msg[i++] = *fn++;
    if (end) { const char *e = " end status "; while (*e) msg[i++] = *e++; msg[i] = 0; drv_log_num(msg, (long long)st); }
    else { const char *b = " begin at ms "; while (*b) msg[i++] = *b++; msg[i] = 0; drv_log_num(msg, ms); }
}
static volatile LONG cnt_drv_process_attach;
static NTSTATUS t_drv_process_attach(void *args)
{
    NTSTATUS st;
    drv_call_trace("process_attach", &cnt_drv_process_attach, 0, 0);
    st = drv_process_attach(args);
    drv_call_trace("process_attach", &cnt_drv_process_attach, 1, st);
    return st;
}
static volatile LONG cnt_drv_not_implemented;
static NTSTATUS t_drv_not_implemented(void *args)
{
    NTSTATUS st;
    drv_call_trace("not_implemented", &cnt_drv_not_implemented, 0, 0);
    st = drv_not_implemented(args);
    drv_call_trace("not_implemented", &cnt_drv_not_implemented, 1, st);
    return st;
}
static volatile LONG cnt_drv_main_loop;
static NTSTATUS t_drv_main_loop(void *args)
{
    NTSTATUS st;
    drv_call_trace("main_loop", &cnt_drv_main_loop, 0, 0);
    st = drv_main_loop(args);
    drv_call_trace("main_loop", &cnt_drv_main_loop, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_endpoint_ids;
static NTSTATUS t_drv_get_endpoint_ids(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_endpoint_ids", &cnt_drv_get_endpoint_ids, 0, 0);
    st = drv_get_endpoint_ids(args);
    drv_call_trace("get_endpoint_ids", &cnt_drv_get_endpoint_ids, 1, st);
    return st;
}
static volatile LONG cnt_drv_create_stream;
static NTSTATUS t_drv_create_stream(void *args)
{
    NTSTATUS st;
    drv_call_trace("create_stream", &cnt_drv_create_stream, 0, 0);
    st = drv_create_stream(args);
    drv_call_trace("create_stream", &cnt_drv_create_stream, 1, st);
    return st;
}
static volatile LONG cnt_drv_release_stream;
static NTSTATUS t_drv_release_stream(void *args)
{
    NTSTATUS st;
    drv_call_trace("release_stream", &cnt_drv_release_stream, 0, 0);
    st = drv_release_stream(args);
    drv_call_trace("release_stream", &cnt_drv_release_stream, 1, st);
    return st;
}
static volatile LONG cnt_drv_start;
static NTSTATUS t_drv_start(void *args)
{
    NTSTATUS st;
    drv_call_trace("start", &cnt_drv_start, 0, 0);
    st = drv_start(args);
    drv_call_trace("start", &cnt_drv_start, 1, st);
    return st;
}
static volatile LONG cnt_drv_stop;
static NTSTATUS t_drv_stop(void *args)
{
    NTSTATUS st;
    drv_call_trace("stop", &cnt_drv_stop, 0, 0);
    st = drv_stop(args);
    drv_call_trace("stop", &cnt_drv_stop, 1, st);
    return st;
}
static volatile LONG cnt_drv_reset;
static NTSTATUS t_drv_reset(void *args)
{
    NTSTATUS st;
    drv_call_trace("reset", &cnt_drv_reset, 0, 0);
    st = drv_reset(args);
    drv_call_trace("reset", &cnt_drv_reset, 1, st);
    return st;
}
static volatile LONG cnt_drv_timer_loop;
static NTSTATUS t_drv_timer_loop(void *args)
{
    NTSTATUS st;
    drv_call_trace("timer_loop", &cnt_drv_timer_loop, 0, 0);
    st = drv_timer_loop(args);
    drv_call_trace("timer_loop", &cnt_drv_timer_loop, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_render_buffer;
static NTSTATUS t_drv_get_render_buffer(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_render_buffer", &cnt_drv_get_render_buffer, 0, 0);
    st = drv_get_render_buffer(args);
    drv_call_trace("get_render_buffer", &cnt_drv_get_render_buffer, 1, st);
    return st;
}
static volatile LONG cnt_drv_release_render_buffer;
static NTSTATUS t_drv_release_render_buffer(void *args)
{
    NTSTATUS st;
    drv_call_trace("release_render_buffer", &cnt_drv_release_render_buffer, 0, 0);
    st = drv_release_render_buffer(args);
    drv_call_trace("release_render_buffer", &cnt_drv_release_render_buffer, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_capture_buffer;
static NTSTATUS t_drv_get_capture_buffer(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_capture_buffer", &cnt_drv_get_capture_buffer, 0, 0);
    st = drv_get_capture_buffer(args);
    drv_call_trace("get_capture_buffer", &cnt_drv_get_capture_buffer, 1, st);
    return st;
}
static volatile LONG cnt_drv_release_capture_buffer;
static NTSTATUS t_drv_release_capture_buffer(void *args)
{
    NTSTATUS st;
    drv_call_trace("release_capture_buffer", &cnt_drv_release_capture_buffer, 0, 0);
    st = drv_release_capture_buffer(args);
    drv_call_trace("release_capture_buffer", &cnt_drv_release_capture_buffer, 1, st);
    return st;
}
static volatile LONG cnt_drv_is_format_supported;
static NTSTATUS t_drv_is_format_supported(void *args)
{
    NTSTATUS st;
    drv_call_trace("is_format_supported", &cnt_drv_is_format_supported, 0, 0);
    st = drv_is_format_supported(args);
    drv_call_trace("is_format_supported", &cnt_drv_is_format_supported, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_mix_format;
static NTSTATUS t_drv_get_mix_format(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_mix_format", &cnt_drv_get_mix_format, 0, 0);
    st = drv_get_mix_format(args);
    drv_call_trace("get_mix_format", &cnt_drv_get_mix_format, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_device_period;
static NTSTATUS t_drv_get_device_period(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_device_period", &cnt_drv_get_device_period, 0, 0);
    st = drv_get_device_period(args);
    drv_call_trace("get_device_period", &cnt_drv_get_device_period, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_buffer_size;
static NTSTATUS t_drv_get_buffer_size(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_buffer_size", &cnt_drv_get_buffer_size, 0, 0);
    st = drv_get_buffer_size(args);
    drv_call_trace("get_buffer_size", &cnt_drv_get_buffer_size, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_latency;
static NTSTATUS t_drv_get_latency(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_latency", &cnt_drv_get_latency, 0, 0);
    st = drv_get_latency(args);
    drv_call_trace("get_latency", &cnt_drv_get_latency, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_current_padding;
static NTSTATUS t_drv_get_current_padding(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_current_padding", &cnt_drv_get_current_padding, 0, 0);
    st = drv_get_current_padding(args);
    drv_call_trace("get_current_padding", &cnt_drv_get_current_padding, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_next_packet_size;
static NTSTATUS t_drv_get_next_packet_size(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_next_packet_size", &cnt_drv_get_next_packet_size, 0, 0);
    st = drv_get_next_packet_size(args);
    drv_call_trace("get_next_packet_size", &cnt_drv_get_next_packet_size, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_frequency;
static NTSTATUS t_drv_get_frequency(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_frequency", &cnt_drv_get_frequency, 0, 0);
    st = drv_get_frequency(args);
    drv_call_trace("get_frequency", &cnt_drv_get_frequency, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_position;
static NTSTATUS t_drv_get_position(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_position", &cnt_drv_get_position, 0, 0);
    st = drv_get_position(args);
    drv_call_trace("get_position", &cnt_drv_get_position, 1, st);
    return st;
}
static volatile LONG cnt_drv_set_volumes;
static NTSTATUS t_drv_set_volumes(void *args)
{
    NTSTATUS st;
    drv_call_trace("set_volumes", &cnt_drv_set_volumes, 0, 0);
    st = drv_set_volumes(args);
    drv_call_trace("set_volumes", &cnt_drv_set_volumes, 1, st);
    return st;
}
static volatile LONG cnt_drv_set_event_handle;
static NTSTATUS t_drv_set_event_handle(void *args)
{
    NTSTATUS st;
    drv_call_trace("set_event_handle", &cnt_drv_set_event_handle, 0, 0);
    st = drv_set_event_handle(args);
    drv_call_trace("set_event_handle", &cnt_drv_set_event_handle, 1, st);
    return st;
}
static volatile LONG cnt_drv_test_connect;
static NTSTATUS t_drv_test_connect(void *args)
{
    NTSTATUS st;
    drv_call_trace("test_connect", &cnt_drv_test_connect, 0, 0);
    st = drv_test_connect(args);
    drv_call_trace("test_connect", &cnt_drv_test_connect, 1, st);
    return st;
}
static volatile LONG cnt_drv_is_started;
static NTSTATUS t_drv_is_started(void *args)
{
    NTSTATUS st;
    drv_call_trace("is_started", &cnt_drv_is_started, 0, 0);
    st = drv_is_started(args);
    drv_call_trace("is_started", &cnt_drv_is_started, 1, st);
    return st;
}
static volatile LONG cnt_drv_get_prop_value;
static NTSTATUS t_drv_get_prop_value(void *args)
{
    NTSTATUS st;
    drv_call_trace("get_prop_value", &cnt_drv_get_prop_value, 0, 0);
    st = drv_get_prop_value(args);
    drv_call_trace("get_prop_value", &cnt_drv_get_prop_value, 1, st);
    return st;
}
static volatile LONG cnt_drv_midi_get_driver;
static NTSTATUS t_drv_midi_get_driver(void *args)
{
    NTSTATUS st;
    drv_call_trace("midi_get_driver", &cnt_drv_midi_get_driver, 0, 0);
    st = drv_midi_get_driver(args);
    drv_call_trace("midi_get_driver", &cnt_drv_midi_get_driver, 1, st);
    return st;
}
static volatile LONG cnt_drv_midi_init;
static NTSTATUS t_drv_midi_init(void *args)
{
    NTSTATUS st;
    drv_call_trace("midi_init", &cnt_drv_midi_init, 0, 0);
    st = drv_midi_init(args);
    drv_call_trace("midi_init", &cnt_drv_midi_init, 1, st);
    return st;
}
static volatile LONG cnt_drv_midi_message;
static NTSTATUS t_drv_midi_message(void *args)
{
    NTSTATUS st;
    drv_call_trace("midi_message", &cnt_drv_midi_message, 0, 0);
    st = drv_midi_message(args);
    drv_call_trace("midi_message", &cnt_drv_midi_message, 1, st);
    return st;
}
static volatile LONG cnt_drv_midi_notify_wait;
static NTSTATUS t_drv_midi_notify_wait(void *args)
{
    NTSTATUS st;
    drv_call_trace("midi_notify_wait", &cnt_drv_midi_notify_wait, 0, 0);
    st = drv_midi_notify_wait(args);
    drv_call_trace("midi_notify_wait", &cnt_drv_midi_notify_wait, 1, st);
    return st;
}
static volatile LONG cnt_drv_aux_message;
static NTSTATUS t_drv_aux_message(void *args)
{
    NTSTATUS st;
    drv_call_trace("aux_message", &cnt_drv_aux_message, 0, 0);
    st = drv_aux_message(args);
    drv_call_trace("aux_message", &cnt_drv_aux_message, 1, st);
    return st;
}

const unixlib_entry_t __wine_unix_call_funcs[] =
{
    t_drv_process_attach,
    t_drv_not_implemented,        /* process_detach */
    t_drv_main_loop,
    t_drv_get_endpoint_ids,
    t_drv_create_stream,
    t_drv_release_stream,
    t_drv_start,
    t_drv_stop,
    t_drv_reset,
    t_drv_timer_loop,
    t_drv_get_render_buffer,
    t_drv_release_render_buffer,
    t_drv_get_capture_buffer,
    t_drv_release_capture_buffer,
    t_drv_is_format_supported,
    t_drv_not_implemented,        /* get_loopback_capture_device */
    t_drv_get_mix_format,
    t_drv_get_device_period,
    t_drv_get_buffer_size,
    t_drv_get_latency,
    t_drv_get_current_padding,
    t_drv_get_next_packet_size,
    t_drv_get_frequency,
    t_drv_get_position,
    t_drv_set_volumes,
    t_drv_set_event_handle,
    t_drv_not_implemented,        /* set_sample_rate */
    t_drv_test_connect,
    t_drv_is_started,
    t_drv_get_prop_value,
    t_drv_midi_get_driver,
    t_drv_midi_init,
    t_drv_not_implemented,        /* midi_release */
    t_drv_midi_message,           /* midi_out_message */
    t_drv_midi_message,           /* midi_in_message (same layout) */
    t_drv_midi_notify_wait,
    t_drv_aux_message,
};

#include "winemyos_wow64.h"

BOOL __stdcall DllMain(HINSTANCE inst, DWORD reason, void *reserved)
{
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) mixer_lock_ensure();
    return TRUE;
}
