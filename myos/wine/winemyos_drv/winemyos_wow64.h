/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * winemyos_wow64.h - the entry points of the driver for a 32-bit mmdevapi
 * (WoW64).  Included at the end of winemyos.c.  A 32-bit mmdevapi.dll passes
 * the parameter structures of unixlib.h with 32-bit pointers and handles;
 * each thunk builds the 64-bit structure and copies the results back.
 * Modelled on dlls/winealsa.drv/alsa.c (alsa_wow64_*).  The table order is
 * enum unix_funcs.  ntdll_myos finds the table by its export name when mmdevapi loads the driver by name
 * (MemoryWineLoadUnixLibByNameWow64 in ntdll_myos_virtual.c); stream handles are 64 bit in both layouts and
 * every buffer the driver hands out lies below 2 GB in a WoW64 process.
 */
#if defined(__x86_64__)

typedef UINT W64PTR;
#define W64P(x) ((void *)(ULONG_PTR)(x))

static NTSTATUS w64_main_loop(void *args)
{
    struct { W64PTR event; } *p32 = args;
    struct main_loop_params params = { .event = (HANDLE)(ULONG_PTR)p32->event };
    return t_drv_main_loop(&params);
}

static NTSTATUS w64_get_endpoint_ids(void *args)
{
    struct { EDataFlow flow; W64PTR endpoints; unsigned int size; HRESULT result;
             unsigned int num; unsigned int default_idx; } *p32 = args;
    struct get_endpoint_ids_params params = { .flow = p32->flow, .endpoints = W64P(p32->endpoints),
                                              .size = p32->size };
    t_drv_get_endpoint_ids(&params);
    p32->size = params.size;
    p32->result = params.result;
    p32->num = params.num;
    p32->default_idx = params.default_idx;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_create_stream(void *args)
{
    struct { W64PTR name; W64PTR device; EDataFlow flow; AUDCLNT_SHAREMODE share; DWORD flags;
             REFERENCE_TIME duration; REFERENCE_TIME period; W64PTR fmt; HRESULT result;
             W64PTR channel_count; W64PTR stream; } *p32 = args;
    struct create_stream_params params = {
        .name = W64P(p32->name), .device = W64P(p32->device), .flow = p32->flow, .share = p32->share,
        .flags = p32->flags, .duration = p32->duration, .period = p32->period, .fmt = W64P(p32->fmt),
        .channel_count = W64P(p32->channel_count), .stream = W64P(p32->stream) };
    t_drv_create_stream(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_release_stream(void *args)
{
    struct { stream_handle stream; W64PTR timer_thread; HRESULT result; } *p32 = args;
    struct release_stream_params params = { .stream = p32->stream,
                                            .timer_thread = (HANDLE)(ULONG_PTR)p32->timer_thread };
    t_drv_release_stream(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_render_buffer(void *args)
{
    struct { stream_handle stream; UINT32 frames; HRESULT result; W64PTR data; } *p32 = args;
    BYTE *data = NULL;
    struct get_render_buffer_params params = { .stream = p32->stream, .frames = p32->frames, .data = &data };
    t_drv_get_render_buffer(&params);
    p32->result = params.result;
    if (p32->data) *(W64PTR *)W64P(p32->data) = (W64PTR)(ULONG_PTR)data;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_capture_buffer(void *args)
{
    struct { stream_handle stream; HRESULT result; W64PTR data; W64PTR frames; W64PTR flags;
             W64PTR devpos; W64PTR qpcpos; } *p32 = args;
    BYTE *data = NULL;
    struct get_capture_buffer_params params = {
        .stream = p32->stream, .data = &data, .frames = W64P(p32->frames), .flags = W64P(p32->flags),
        .devpos = W64P(p32->devpos), .qpcpos = W64P(p32->qpcpos) };
    t_drv_get_capture_buffer(&params);
    p32->result = params.result;
    if (p32->data) *(W64PTR *)W64P(p32->data) = (W64PTR)(ULONG_PTR)data;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_is_format_supported(void *args)
{
    struct { W64PTR device; EDataFlow flow; AUDCLNT_SHAREMODE share; W64PTR fmt_in; HRESULT result; } *p32 = args;
    struct is_format_supported_params params = { .device = W64P(p32->device), .flow = p32->flow,
                                                 .share = p32->share, .fmt_in = W64P(p32->fmt_in) };
    t_drv_is_format_supported(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_mix_format(void *args)
{
    struct { W64PTR device; EDataFlow flow; W64PTR fmt; HRESULT result; } *p32 = args;
    struct get_mix_format_params params = { .device = W64P(p32->device), .flow = p32->flow,
                                            .fmt = W64P(p32->fmt) };
    t_drv_get_mix_format(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_device_period(void *args)
{
    struct { W64PTR device; EDataFlow flow; HRESULT result; W64PTR def_period; W64PTR min_period; } *p32 = args;
    struct get_device_period_params params = { .device = W64P(p32->device), .flow = p32->flow,
        .def_period = W64P(p32->def_period), .min_period = W64P(p32->min_period) };
    t_drv_get_device_period(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

/* stream, result, one output pointer: five calls share this 32-bit layout */
struct w64_stream_out { stream_handle stream; HRESULT result; W64PTR out; };

static NTSTATUS w64_get_buffer_size(void *args)
{
    struct w64_stream_out *p32 = args;
    struct get_buffer_size_params params = { .stream = p32->stream, .frames = W64P(p32->out) };
    t_drv_get_buffer_size(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_latency(void *args)
{
    struct w64_stream_out *p32 = args;
    struct get_latency_params params = { .stream = p32->stream, .latency = W64P(p32->out) };
    t_drv_get_latency(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_current_padding(void *args)
{
    struct w64_stream_out *p32 = args;
    struct get_current_padding_params params = { .stream = p32->stream, .padding = W64P(p32->out) };
    t_drv_get_current_padding(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_next_packet_size(void *args)
{
    struct w64_stream_out *p32 = args;
    struct get_next_packet_size_params params = { .stream = p32->stream, .frames = W64P(p32->out) };
    t_drv_get_next_packet_size(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_frequency(void *args)
{
    struct w64_stream_out *p32 = args;
    struct get_frequency_params params = { .stream = p32->stream, .freq = W64P(p32->out) };
    t_drv_get_frequency(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_position(void *args)
{
    struct { stream_handle stream; BOOL device; HRESULT result; W64PTR pos; W64PTR qpctime; } *p32 = args;
    struct get_position_params params = { .stream = p32->stream, .device = p32->device,
                                          .pos = W64P(p32->pos), .qpctime = W64P(p32->qpctime) };
    t_drv_get_position(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_set_volumes(void *args)
{
    struct { stream_handle stream; float master_volume; W64PTR volumes; W64PTR session_volumes; } *p32 = args;
    struct set_volumes_params params = { .stream = p32->stream, .master_volume = p32->master_volume,
        .volumes = W64P(p32->volumes), .session_volumes = W64P(p32->session_volumes) };
    return t_drv_set_volumes(&params);
}

static NTSTATUS w64_set_event_handle(void *args)
{
    struct { stream_handle stream; W64PTR event; HRESULT result; } *p32 = args;
    struct set_event_handle_params params = { .stream = p32->stream,
                                              .event = (HANDLE)(ULONG_PTR)p32->event };
    t_drv_set_event_handle(&params);
    p32->result = params.result;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_test_connect(void *args)
{
    struct { W64PTR name; enum driver_priority priority; } *p32 = args;
    struct test_connect_params params = { .name = W64P(p32->name) };
    t_drv_test_connect(&params);
    p32->priority = params.priority;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_get_prop_value(void *args)
{
    struct propvariant32 { WORD vt; WORD pad1, pad2, pad3; union { ULONG ulVal; W64PTR ptr; ULONGLONG uhVal; }; } *value32;
    struct { W64PTR device; EDataFlow flow; W64PTR guid; W64PTR prop; HRESULT result; W64PTR value;
             W64PTR buffer; W64PTR buffer_size; } *p32 = args;
    MYOS_PROPVARIANT value;
    struct get_prop_value_params params = {
        .device = W64P(p32->device), .flow = p32->flow, .guid = W64P(p32->guid), .prop = W64P(p32->prop),
        .value = &value, .buffer = W64P(p32->buffer), .buffer_size = W64P(p32->buffer_size) };
    value.vt = 0;
    value.uhVal = 0;
    t_drv_get_prop_value(&params);
    p32->result = params.result;
    if (params.result >= 0 && p32->value)
    {
        value32 = W64P(p32->value);
        value32->vt = value.vt;
        if (value.vt == VT_UI4) value32->ulVal = value.ulVal;
        else if (value.vt == VT_LPWSTR) value32->ptr = p32->buffer;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS w64_midi_init(void *args)
{
    struct { W64PTR err; } *p32 = args;
    struct midi_init_params params = { .err = W64P(p32->err) };
    return t_drv_midi_init(&params);
}

/* midi out / midi in / aux: no device - only the error code is written */
static NTSTATUS w64_midi_message(void *args)
{
    struct { UINT dev_id; UINT msg; W64PTR user; W64PTR param_1; W64PTR param_2; W64PTR err; W64PTR notify; } *p32 = args;
    if (p32 && p32->err) *(UINT *)W64P(p32->err) = 2 /* MMSYSERR_BADDEVICEID */;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_aux_message(void *args)
{
    struct { UINT dev_id; UINT msg; W64PTR user; W64PTR param_1; W64PTR param_2; W64PTR err; } *p32 = args;
    if (p32 && p32->err) *(UINT *)W64P(p32->err) = 2 /* MMSYSERR_BADDEVICEID */;
    return STATUS_SUCCESS;
}

static NTSTATUS w64_midi_notify_wait(void *args)
{
    struct { W64PTR quit; W64PTR notify; } *p32 = args;
    if (p32 && p32->quit) *(BOOL *)W64P(p32->quit) = TRUE;
    return STATUS_SUCCESS;
}

const unixlib_entry_t __wine_unix_call_wow64_funcs[] =
{
    t_drv_process_attach,
    t_drv_not_implemented,        /* process_detach */
    w64_main_loop,
    w64_get_endpoint_ids,
    w64_create_stream,
    w64_release_stream,
    t_drv_start,                  /* stream + result: same layout */
    t_drv_stop,
    t_drv_reset,
    t_drv_timer_loop,
    w64_get_render_buffer,
    t_drv_release_render_buffer,
    w64_get_capture_buffer,
    t_drv_release_capture_buffer,
    w64_is_format_supported,
    t_drv_not_implemented,        /* get_loopback_capture_device */
    w64_get_mix_format,
    w64_get_device_period,
    w64_get_buffer_size,
    w64_get_latency,
    w64_get_current_padding,
    w64_get_next_packet_size,
    w64_get_frequency,
    w64_get_position,
    w64_set_volumes,
    w64_set_event_handle,
    t_drv_not_implemented,        /* set_sample_rate */
    w64_test_connect,
    t_drv_is_started,
    w64_get_prop_value,
    t_drv_midi_get_driver,        /* the argument is the name buffer itself */
    w64_midi_init,
    t_drv_not_implemented,        /* midi_release */
    w64_midi_message,             /* midi_out_message */
    w64_midi_message,             /* midi_in_message */
    w64_midi_notify_wait,
    w64_aux_message,
};

#endif /* __x86_64__ */
