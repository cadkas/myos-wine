/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Mailslots of Windows programs: a part of ntdll_myos_file.c.  The kernel keeps them among the pipes (fs/named_pipe.c), so their handles are
 * pipe handles whose read_mode is MYOS_NPIPE_READ_MAILSLOT; the endpoint is even for the reader and odd for a writer.
 * What Windows 11 answers: build/apptest/apps/mailslot.c. */

static NTSTATUS mailslot_status(int64_t r)
{
    switch (r) {
    case -2: return (NTSTATUS)0xC00000B6;           /* STATUS_FILE_FORCED_CLOSED: the reader has gone */
    case -3: return STATUS_BUFFER_TOO_SMALL;        /* the message stays where it is */
    case -4: return (NTSTATUS)0xC00000B5;           /* STATUS_IO_TIMEOUT */
    case -5: return STATUS_INVALID_PARAMETER;       /* longer than the mailslot takes */
    case -6: return (NTSTATUS)0xC0000044;           /* STATUS_QUOTA_EXCEEDED */
    default: return r < 0 ? STATUS_INVALID_HANDLE : STATUS_SUCCESS;
    }
}

/* how long a read of this mailslot waits, in ms: 0 = not at all, -1 = for ever */
static int64_t mailslot_patience(int endpoint)
{
    myos_mailslot_info_t info;
    int64_t ms;
    if (myos_mailslot(MYOS_MAILSLOT_INFO, (uintptr_t)endpoint, &info, sizeof(info), 0) != 0) return 0;
    if (info.patience >= 0) return info.patience ? -1 : 0;
    ms = (9999 - info.patience) / 10000;
    return ms > 0x7FFFFFFF ? 0x7FFFFFFF : ms;
}

/* A request that fails at once leaves the status block alone, and nobody who waits for the handle hears of it. */
static NTSTATUS mailslot_failed(myos_npipe_track_t *track, int64_t r)
{
    npipe_signal(track, track->endpoint_id, 0);
    return mailslot_status(r);
}

static NTSTATUS mailslot_read(HANDLE handle, myos_npipe_track_t *track, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_ctx,
                              PIO_STATUS_BLOCK iosb, PIO_STATUS_BLOCK async_iosb, void *buffer, ULONG length)
{
    uintptr_t end = (uintptr_t)track->endpoint_id;
    int64_t r, ms;

    if (end & 1) return STATUS_INVALID_PARAMETER;                   /* a writer's end */
    r = myos_mailslot(MYOS_MAILSLOT_TAKE, end, buffer, length, 0);
    if (r == -4 && (ms = mailslot_patience(track->endpoint_id)) != 0) {
        if (npipe_wants_async(track, event, apc, apc_ctx)) {
            npipe_async_ctx_t *c = npipe_async_new(handle, track, event, apc, apc_ctx, async_iosb, buffer, length);
            if (c) {
                c->mail = 1;
                if (ms > 0) c->deadline = myos_timer_get_monotonic_us() + (uint64_t)ms * 1000;
                if (iosb) iosb->Status = STATUS_PENDING;
                if (npipe_submit_async(c, track) == 0) return STATUS_PENDING;
                myos_free(c);
            }
        }
        r = myos_mailslot(MYOS_MAILSLOT_TAKE, end, buffer, length, ms);
    }
    if (r < 0) return mailslot_failed(track, r);
    npipe_complete_io(track, event, apc, apc_ctx, iosb, STATUS_SUCCESS, (ULONG_PTR)r, 1, 0);
    return STATUS_SUCCESS;
}

static NTSTATUS mailslot_write(myos_npipe_track_t *track, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_ctx, PIO_STATUS_BLOCK iosb,
                               const void *buffer, ULONG length)
{
    int64_t r;
    if (!(track->endpoint_id & 1)) return STATUS_INVALID_PARAMETER;         /* the reader's end */
    r = myos_mailslot(MYOS_MAILSLOT_SEND, (uintptr_t)track->endpoint_id, (void *)buffer, length, 0);
    if (r < 0) return mailslot_failed(track, r);
    {   /* a read of this very program that waits for a message has it before the write returns */
        npipe_async_ctx_t *c;
        npipe_pending_lock_acquire();
        c = npipe_claim_first(0, track->endpoint_id);
        npipe_pending_lock_release();
        if (c) npipe_async_read_finish(c);
    }
    npipe_complete_io(track, event, apc, apc_ctx, iosb, STATUS_SUCCESS, (ULONG_PTR)r, 1, 0);
    return STATUS_SUCCESS;
}

/* GetMailslotInfo, SetMailslotInfo */
typedef struct { ULONG longest, quota, next, count; LARGE_INTEGER patience; } mailslot_query_t;        /* FILE_MAILSLOT_QUERY_INFORMATION */

static NTSTATUS mailslot_query(myos_npipe_track_t *track, void *buffer, ULONG length, ULONG *used)
{
    mailslot_query_t *q = (mailslot_query_t *)buffer;
    myos_mailslot_info_t info;
    int64_t r;
    if (length < sizeof(*q)) return STATUS_INFO_LENGTH_MISMATCH;
    if ((r = myos_mailslot(MYOS_MAILSLOT_INFO, (uintptr_t)track->endpoint_id, &info, sizeof(info), 0)) != 0) return mailslot_status(r);
    q->longest = info.longest;
    q->quota = 0;
    q->next = info.next;
    q->count = info.count;
    q->patience.QuadPart = info.patience;
    *used = sizeof(*q);
    return STATUS_SUCCESS;
}

static NTSTATUS mailslot_set(myos_npipe_track_t *track, const void *buffer, ULONG length)
{
    if (length < sizeof(LARGE_INTEGER)) return STATUS_INFO_LENGTH_MISMATCH;
    return myos_mailslot(MYOS_MAILSLOT_PATIENCE, (uintptr_t)track->endpoint_id, NULL, 0, ((const LARGE_INTEGER *)buffer)->QuadPart) == 0
               ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;                 /* a writer has nothing to say there */
}

/* A program that writes opens \??\mailslot\NAME like a file: 1 = this is such a name, *status is the answer. */
static int mailslot_open_file(const OBJECT_ATTRIBUTES *attr, ACCESS_MASK access, ULONG sharing, ULONG options, HANDLE *handle, NTSTATUS *status)
{
    char name[256];
    int from, n, end;
    if (attr->RootDirectory || !attr->ObjectName || !attr->ObjectName->Buffer) return 0;
    n = attr->ObjectName->Length / 2;
    if ((from = myos_device_rest(attr->ObjectName->Buffer, n, "mailslot", "\\device\\mailslot")) < 0) return 0;
    if (myos_name_text(attr->ObjectName->Buffer + from, n - from, name, sizeof(name), 1) < 1) *status = STATUS_OBJECT_NAME_INVALID;
    else if ((end = (int)myos_mailslot(MYOS_MAILSLOT_OPEN, (uintptr_t)name, NULL, 0, 0)) < 0) *status = STATUS_OBJECT_NAME_NOT_FOUND;
    else *status = npipe_handle_new(end, attr, access, sharing, options, name, handle);
    return 1;
}
