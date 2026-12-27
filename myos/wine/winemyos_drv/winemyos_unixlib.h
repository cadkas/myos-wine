/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * winemyos_unixlib.h — the mmdevapi driver interface (Wine 11.6,
 * dlls/mmdevapi/unixlib.h) plus the few COM/audio types it needs.  The
 * original header pulls in IDL-generated headers (mmdeviceapi.h,
 * audioclient.h, propidl.h) that do not exist in this tree, so the needed
 * pieces are declared here with identical layout.  Keep the function table
 * order in winemyos.c in sync with enum unix_funcs when wine_src moves.
 */
#ifndef WINEMYOS_UNIXLIB_H
#define WINEMYOS_UNIXLIB_H

typedef NTSTATUS (*unixlib_entry_t)(void *args);
typedef UINT64 stream_handle;
typedef LONGLONG REFERENCE_TIME;

typedef enum { eRender = 0, eCapture = 1, eAll = 2 } EDataFlow;
typedef enum { AUDCLNT_SHAREMODE_SHARED = 0, AUDCLNT_SHAREMODE_EXCLUSIVE = 1 } AUDCLNT_SHAREMODE;

#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK   0x00040000
#define AUDCLNT_BUFFERFLAGS_SILENT          0x2

#define AUDCLNT_ERR(n)                      ((HRESULT)(0x88890000 | (n)))
#define AUDCLNT_E_NOT_INITIALIZED           AUDCLNT_ERR(0x001)
#define AUDCLNT_E_ALREADY_INITIALIZED       AUDCLNT_ERR(0x002)
#define AUDCLNT_E_WRONG_ENDPOINT_TYPE       AUDCLNT_ERR(0x003)
#define AUDCLNT_E_DEVICE_INVALIDATED        AUDCLNT_ERR(0x004)
#define AUDCLNT_E_NOT_STOPPED               AUDCLNT_ERR(0x005)
#define AUDCLNT_E_BUFFER_TOO_LARGE          AUDCLNT_ERR(0x006)
#define AUDCLNT_E_OUT_OF_ORDER              AUDCLNT_ERR(0x007)
#define AUDCLNT_E_UNSUPPORTED_FORMAT        AUDCLNT_ERR(0x008)
#define AUDCLNT_E_INVALID_SIZE              AUDCLNT_ERR(0x009)
#define AUDCLNT_E_DEVICE_IN_USE             AUDCLNT_ERR(0x00a)
#define AUDCLNT_E_BUFFER_OPERATION_PENDING  AUDCLNT_ERR(0x00b)
#define AUDCLNT_E_ENDPOINT_CREATE_FAILED    AUDCLNT_ERR(0x00f)
#define AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED  AUDCLNT_ERR(0x012)
#define AUDCLNT_E_EVENTHANDLE_NOT_SET       AUDCLNT_ERR(0x014)

#ifndef E_NOT_SUFFICIENT_BUFFER
#define E_NOT_SUFFICIENT_BUFFER             ((HRESULT)0x8007007AL)
#endif
#ifndef SPEAKER_FRONT_LEFT
#define SPEAKER_FRONT_LEFT   0x1
#define SPEAKER_FRONT_RIGHT  0x2
#endif
#ifndef VT_UI4
#define VT_UI4     19
#define VT_LPWSTR  31
#endif

/* PROPERTYKEY (wtypes.h) */
typedef struct { GUID fmtid; DWORD pid; } MYOS_PROPERTYKEY;

/* PROPVARIANT (propidl.h): 8-byte header then the value union */
typedef struct {
    WORD vt;
    WORD wReserved1, wReserved2, wReserved3;
    union {
        ULONG ulVal;
        WCHAR *pwszVal;
        ULONGLONG uhVal;
        void *pad[2];
    };
} MYOS_PROPVARIANT;

enum driver_priority
{
    Priority_Unavailable = 0,
    Priority_Low,
    Priority_Neutral,
    Priority_Preferred
};

struct endpoint { unsigned int name; unsigned int device; };

struct main_loop_params { HANDLE event; };

struct get_endpoint_ids_params
{
    EDataFlow flow;
    struct endpoint *endpoints;
    unsigned int size;
    HRESULT result;
    unsigned int num;
    unsigned int default_idx;
};

struct create_stream_params
{
    const WCHAR *name;
    const char *device;
    EDataFlow flow;
    AUDCLNT_SHAREMODE share;
    DWORD flags;
    REFERENCE_TIME duration;
    REFERENCE_TIME period;
    const WAVEFORMATEX *fmt;
    HRESULT result;
    UINT32 *channel_count;
    stream_handle *stream;
};

struct release_stream_params { stream_handle stream; HANDLE timer_thread; HRESULT result; };
struct start_params  { stream_handle stream; HRESULT result; };
struct stop_params   { stream_handle stream; HRESULT result; };
struct reset_params  { stream_handle stream; HRESULT result; };
struct timer_loop_params { stream_handle stream; };

struct get_render_buffer_params { stream_handle stream; UINT32 frames; HRESULT result; BYTE **data; };
struct release_render_buffer_params { stream_handle stream; UINT32 written_frames; UINT flags; HRESULT result; };

struct get_capture_buffer_params
{
    stream_handle stream;
    HRESULT result;
    BYTE **data;
    UINT32 *frames;
    UINT *flags;
    UINT64 *devpos;
    UINT64 *qpcpos;
};
struct release_capture_buffer_params { stream_handle stream; UINT32 done; HRESULT result; };

struct is_format_supported_params
{
    const char *device;
    EDataFlow flow;
    AUDCLNT_SHAREMODE share;
    const WAVEFORMATEX *fmt_in;
    HRESULT result;
};

struct get_loopback_capture_device_params
{
    const WCHAR *name;
    const char *device;
    char *ret_device;
    UINT32 ret_device_len;
    HRESULT result;
};

struct get_mix_format_params { const char *device; EDataFlow flow; WAVEFORMATEXTENSIBLE *fmt; HRESULT result; };
struct get_device_period_params
{
    const char *device;
    EDataFlow flow;
    HRESULT result;
    REFERENCE_TIME *def_period;
    REFERENCE_TIME *min_period;
};
struct get_buffer_size_params { stream_handle stream; HRESULT result; UINT32 *frames; };
struct get_latency_params { stream_handle stream; HRESULT result; REFERENCE_TIME *latency; };
struct get_current_padding_params { stream_handle stream; HRESULT result; UINT32 *padding; };
struct get_next_packet_size_params { stream_handle stream; HRESULT result; UINT32 *frames; };
struct get_frequency_params { stream_handle stream; HRESULT result; UINT64 *freq; };
struct get_position_params { stream_handle stream; BOOL device; HRESULT result; UINT64 *pos; UINT64 *qpctime; };
struct set_volumes_params
{
    stream_handle stream;
    float master_volume;
    const float *volumes;
    const float *session_volumes;
};
struct set_event_handle_params { stream_handle stream; HANDLE event; HRESULT result; };
struct set_sample_rate_params { stream_handle stream; float rate; HRESULT result; };
struct test_connect_params { const WCHAR *name; enum driver_priority priority; };
struct is_started_params { stream_handle stream; HRESULT result; };

struct get_prop_value_params
{
    const char *device;
    EDataFlow flow;
    const GUID *guid;
    const MYOS_PROPERTYKEY *prop;
    HRESULT result;
    MYOS_PROPVARIANT *value;
    void *buffer;
    unsigned int *buffer_size;
};

struct midi_init_params { UINT *err; };

struct notify_context
{
    BOOL send_notify;
    WORD dev_id;
    WORD msg;
    UINT_PTR param_1;
    UINT_PTR param_2;
    UINT_PTR callback;
    UINT flags;
    HANDLE device;
    UINT_PTR instance;
};

struct midi_out_message_params
{
    UINT dev_id;
    UINT msg;
    UINT_PTR user;
    UINT_PTR param_1;
    UINT_PTR param_2;
    UINT *err;
    struct notify_context *notify;
};
struct midi_notify_wait_params { BOOL *quit; struct notify_context *notify; };
struct aux_message_params
{
    UINT dev_id;
    UINT msg;
    UINT_PTR user;
    UINT_PTR param_1;
    UINT_PTR param_2;
    UINT *err;
};

enum unix_funcs
{
    process_attach, process_detach, main_loop, get_endpoint_ids, create_stream, release_stream,
    start, stop, reset, timer_loop, get_render_buffer, release_render_buffer, get_capture_buffer,
    release_capture_buffer, is_format_supported, get_loopback_capture_device, get_mix_format,
    get_device_period, get_buffer_size, get_latency, get_current_padding, get_next_packet_size,
    get_frequency, get_position, set_volumes, set_event_handle, set_sample_rate, test_connect,
    is_started, get_prop_value, midi_get_driver, midi_init, midi_release, midi_out_message,
    midi_in_message, midi_notify_wait, aux_message, funcs_count
};

#endif /* WINEMYOS_UNIXLIB_H */
