/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_sync.c — Synchronization: Nt* sync → MyOS syscalls
 *
 * Maps NT synchronization to MyOS sync primitives:
 *   NtCreateEvent         → myos_event_create
 *   NtCreateMutant        → myos_mutex_create
 *   NtCreateSemaphore     → myos_sem_create
 *   NtWaitForSingleObject → myos_wait_single
 *   NtWaitForMultipleObjects → myos_wait_multiple
 *   Critical sections     → myos_mutex_*
 *   SRW locks             → myos_mutex_* (simplified)
 *   Condition variables   → myos_condvar_*
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_arch.h"
#include "ntdll_myos_win32srv.h"
#include "ntdll_myos_wineserver.h"
#include "dll_debug.h"
#ifndef STATUS_INVALID_PARAMETER_MIX
#define STATUS_INVALID_PARAMETER_MIX ((NTSTATUS)0xC0000030L)
#endif
extern const char *myos_dbgenv(const char *key);   /* environment, else C:\\MYOS\\DEBUG.ENV */
extern uint64_t ntdll_monotonic_us(void);   /* TSC based, no syscall (ntdll_myos_misc.c) */
/* TEB.ClientId.UniqueThread (gs:0x48), filled by ntdll at thread start; 0 if not yet */
static inline uintptr_t sync_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    return v;
}
#define myos_timer_get_monotonic_us ntdll_monotonic_us

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
extern int ntdll_myos_current_process_id(void);
extern NTSTATUS __attribute__((cdecl)) DbgPrint(const char *fmt, ...);

#ifndef MYOS_WINE_SLOW_WAIT_DEBUG
#define MYOS_WINE_SLOW_WAIT_DEBUG 0
#endif
#ifndef MYOS_WINE_WAIT_BEGIN_DEBUG
#define MYOS_WINE_WAIT_BEGIN_DEBUG 0
#endif
#ifndef MYOS_WINE_WAIT_PROBE_DEBUG
#define MYOS_WINE_WAIT_PROBE_DEBUG 0
#endif

#ifndef MYOS_WINE_SLOW_WAIT_US
#define MYOS_WINE_SLOW_WAIT_US 1000000ULL
#endif
#ifndef MYOS_WINE_SLOW_TIMEOUT_US
#define MYOS_WINE_SLOW_TIMEOUT_US 3000000ULL
#endif
#define MYOS_WSR_TIMEOUT_REPLY_GRACE_MS 10
#define MYOS_MIXED_WAITANY_LOCAL_GRACE_MS 10
#define MYOS_MIXED_WINESERVER_SLICE_MS 50
#define MYOS_WINESERVER_RAW_HANDLE_MIN 0x0c

/* Kernel named-object registry (Phase 4). Syscall prototypes come in via
 * userland/myos.h (included from ntdll_myos_helpers.h). */
#define NAMED_OBJ_EVENT  1
#define NAMED_OBJ_MUTEX  2
#define NAMED_OBJ_SEM    3
#define NAMED_OBJ_KEYEDEVENT 5
#define NAMED_OBJ_IOCP   6
#define NAMED_OBJ_WAIT_PACKET 7
#define NAMED_OBJ_TIMER  8
/* a flag on myos_named_obj_create's type: the id is a WIN32SRV server handle, not a kernel object id
 * (kernel/named_obj.h - the numbers overlap) */
#define NAMED_OBJ_SRV_ID 0x100

extern void ntdll_myos_deliver_pending_apcs(void);
extern int  ntdll_myos_has_pending_apc(void);
extern int  ntdll_myos_resolve_thread_handle(HANDLE handle, int *tid_out);
extern int  ntdll_myos_get_apc_wait_handle(void);
NTSTATUS __stdcall NtWaitForSingleObject(HANDLE Handle, UCHAR Alertable, PLARGE_INTEGER Timeout);
NTSTATUS __stdcall NtWaitForMultipleObjects(ULONG Count, HANDLE *Handles, ULONG WaitType,
                                            UCHAR Alertable, PLARGE_INTEGER Timeout);
NTSTATUS __stdcall NtSetIoCompletion(HANDLE IoCompletionHandle, ULONG_PTR KeyContext,
                                     ULONG_PTR ApcContext, NTSTATUS IoStatus, ULONG IoStatusInformation);

static NTSTATUS maybe_deliver_pending_apc(UCHAR alertable)
{
    if (alertable && ntdll_myos_has_pending_apc()) {
        ntdll_myos_deliver_pending_apcs();
        return STATUS_USER_APC;
    }
    return (NTSTATUS)0x7fffffff;
}

static int timeout_deadline_us(PLARGE_INTEGER Timeout, uint64_t *deadline_us);
static int deadline_remaining_ms(uint64_t deadline_us);
static NTSTATUS wait_single_mapped_handle(HANDLE Handle, UCHAR Alertable, PLARGE_INTEGER Timeout);
static void sync_copy_name(char *dst, size_t dst_len, const char *src);

#ifndef STATUS_DATATYPE_MISALIGNMENT
#define STATUS_DATATYPE_MISALIGNMENT ((NTSTATUS)0x80000002L)
#endif
#ifndef STATUS_TIMER_RESUME_IGNORED
#define STATUS_TIMER_RESUME_IGNORED ((NTSTATUS)0x40000025L)
#endif

#define MYOS_NOTIFICATION_TIMER    0
#define MYOS_SYNCHRONIZATION_TIMER 1
#define MYOS_TIMER_BASIC_INFORMATION_CLASS 0

typedef struct _TIMER_BASIC_INFORMATION_NPF {
    LARGE_INTEGER RemainingTime;
    UCHAR TimerState;
} TIMER_BASIC_INFORMATION_NPF;

typedef struct _sync_named_handle_track {
    int used;
    HANDLE handle;
    int type;
    ULONG refs;
    char name[260];
} sync_named_handle_track_t;

#define SYNC_NAMED_HANDLE_INITIAL_SLOTS 128

static ntdll_myos_slot_table_t sync_named_handles;

static size_t sync_slot_capacity(const ntdll_myos_slot_table_t *table);
static sync_named_handle_track_t *sync_named_handle_slot(int slot);
static int sync_named_handle_ensure(int slot);

static char sync_ascii_tolower(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static int sync_ascii_ieq(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b) return 0;
    for (;;)
    {
        char ca = sync_ascii_tolower(a[i]);
        char cb = sync_ascii_tolower(b[i]);
        if (ca != cb) return 0;
        if (!ca) return 1;
        ++i;
    }
}

static int sync_same_name(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }     /* capitals count, as on Windows */

static int sync_ascii_icontains(const char *str, const char *needle)
{
    size_t i, j;
    if (!str || !needle || !needle[0]) return 0;
    for (i = 0; str[i]; ++i)
    {
        for (j = 0; needle[j]; ++j)
            if (sync_ascii_tolower(str[i + j]) != sync_ascii_tolower(needle[j]))
                break;
        if (!needle[j]) return 1;
    }
    return 0;
}

static void sync_debug_salmon_name(const char *op, const char *name, int a, int b)
{
    static int trace = -1;   /* `set MYOS_SYNC_TRACE=1`: every named event / mutex create and open (first 200) */
    static int traced;
    if (trace < 0) { const char *v = myos_getenv("MYOS_SYNC_TRACE"); trace = (v && v[0] == '1') ? 1 : 0; }
    if (trace && traced < 200) {
        char line[360];
        traced++;
        snprintf(line, sizeof(line), "[SYNCNAME] pid %u tid %u %s name='%s' a=%d b=%d\n",
                 (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), op ? op : "?",
                 name ? name : "", a, b);
        myos_print(line);
        return;
    }
    if (MYOS_WINE_DEBUG && sync_ascii_icontains(name, "salmon"))
        DbgPrint("[SALMON-SYNC] %s name='%s' a=%d b=%d\n",
                 op ? op : "?", name ? name : "", a, b);
}

static void sync_extract_object_name(const OBJECT_ATTRIBUTES *oa, char *out, size_t out_len)
{
    if (!out || !out_len) return;
    out[0] = '\0';
    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer) return;
    myos_object_leaf(oa->ObjectName->Buffer, oa->ObjectName->Length / sizeof(WCHAR), out, out_len < 256 ? (int)out_len : 256);   /* (kernel/named_obj.c NAME_MAX) */
}

static NTSTATUS sync_prepare_name(const OBJECT_ATTRIBUTES *oa, int for_open,
                                  char *name, size_t name_len, int *has_name_out)
{
    const UNICODE_STRING *us;

    if (name && name_len) name[0] = '\0';
    if (has_name_out) *has_name_out = 0;

    if (!oa) return for_open ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
    if (oa->Length != sizeof(*oa)) return STATUS_INVALID_PARAMETER;
    if (!oa->ObjectName)
    {
        if (oa->RootDirectory) return STATUS_OBJECT_NAME_INVALID;
        return for_open ? STATUS_OBJECT_PATH_SYNTAX_BAD : STATUS_SUCCESS;
    }

    us = oa->ObjectName;
    if ((us->Length & 1) != 0 || us->Length > 65532) return STATUS_OBJECT_NAME_INVALID;
    if (us->Length && !us->Buffer) return STATUS_ACCESS_VIOLATION;
    if (us->Length && ((uintptr_t)us->Buffer & (sizeof(WCHAR) - 1)))
        return STATUS_DATATYPE_MISALIGNMENT;
    if (!us->Length)
    {
        if (oa->RootDirectory) return for_open ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_SUCCESS;
        return for_open ? STATUS_OBJECT_PATH_SYNTAX_BAD : STATUS_SUCCESS;
    }

    sync_extract_object_name(oa, name, name_len);
    if (has_name_out) *has_name_out = name && name[0];
    return STATUS_SUCCESS;
}

/* one thread at a time changes the list: two that looked for a free place at the same moment took the same
 * one, and a name was never released (2026-12-23) */
static volatile long sync_named_lock;
static void sync_named_lock_take(void) { while (__sync_lock_test_and_set(&sync_named_lock, 1)) myos_task_yield(); }
static void sync_named_lock_drop(void) { __sync_lock_release(&sync_named_lock); }

static sync_named_handle_track_t *sync_named_handle_find(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    size_t capacity = sync_slot_capacity(&sync_named_handles);

    for (size_t i = 0; i < capacity; ++i)
    {
        sync_named_handle_track_t *track = sync_named_handle_slot((int)i);
        if (track && track->used && track->handle == handle)
            return track;
    }
    return NULL;
}

static int nsync_on(void);
static void nsync_handle(const char *op, HANDLE h, long long a, long long b);
static void nsync_log(const char *op, HANDLE h, const char *name, long long a, long long b);
static void sync_named_handle_register(HANDLE handle, int type, const char *name)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    sync_named_handle_track_t *track;

    if (!name || !name[0]) return;
    if (nsync_on()) nsync_log(type == NAMED_OBJ_EVENT ? "open-event" : type == NAMED_OBJ_MUTEX ? "open-mutex" : "open-sem", handle, name, type, 0);

    sync_named_lock_take();
    track = sync_named_handle_find(handle);
    if (track)
    {
        track->refs++;
        track->type = type;
        sync_copy_name(track->name, sizeof(track->name), name);
        sync_named_lock_drop();
        return;
    }

    for (size_t i = 0;; ++i)
    {
        track = sync_named_handle_slot((int)i);
        if (!track)
        {
            if (!sync_named_handle_ensure((int)i)) break;
            track = sync_named_handle_slot((int)i);
            if (!track) break;
        }
        if (track->used) continue;
        memset(track, 0, sizeof(*track));
        track->handle = handle;
        track->type = type;
        track->refs = 1;
        sync_copy_name(track->name, sizeof(track->name), name);
        __sync_synchronize();
        track->used = 1;
        break;
    }
    sync_named_lock_drop();
}

static int sync_named_name_conflicts(const char *name, int expected_type);
int ntdll_sync_close_named_handle(HANDLE handle);
int ntdll_sync_duplicate_named_handle(HANDLE source, HANDLE target);

static void maybe_mark_handle_inheritable(POBJECT_ATTRIBUTES oa, int handle)
{
    if (!oa || handle < 0) return;
    if (oa->Attributes & OBJ_INHERIT)
        myos_handle_set_inheritable(handle, 1);
    if (oa->SecurityDescriptor)
    {   /* the creator's descriptor (SECURITY_ATTRIBUTES.lpSecurityDescriptor) stays with the handle */
        extern void ntdll_myos_apply_creation_security(HANDLE handle, void *security_descriptor);
        ntdll_myos_apply_creation_security((HANDLE)(intptr_t)handle, oa->SecurityDescriptor);
    }
}

/* Server-handle tagging: top bit of the uintptr_t discriminates a handle
 * that lives in WIN32SRV.EXE from a legacy in-process kevent handle. */
static inline int is_srv_handle(HANDLE h) {
    return wsr_is_client_handle(h);
}
static inline uint32_t srv_from_handle(HANDLE h) {
    return wsr_srv_from_handle(h);
}
static inline HANDLE handle_from_srv(uint32_t s) {
    return wsr_handle_from_srv(s);
}

static int is_wineserver_raw_handle(HANDLE h)
{
    uintptr_t value = (uintptr_t)h;
    int local_handle;

    if (!myos_wineserver_transport_backend_enabled())
        return 0;
    if (!value || is_srv_handle(h))
        return 0;
    if (value < MYOS_WINESERVER_RAW_HANDLE_MIN ||
        value > 0xffffffffULL ||
        (value & 3u) != 0)
        return 0;

    local_handle = (int)(intptr_t)h;
    if (local_handle <= 0)
        return 0;
    return myos_handle_get_type(local_handle) == 0;
}

static void sync_debug_event_handle(const char *op, HANDLE handle, const char *name,
                                    int manual_reset, int state)
{
    static int log_count;
    if (!MYOS_WINE_DEBUG || log_count >= 96) return;
    log_count++;
    DbgPrint("[SYNC-EVENT] %s h=%p srv=%u pid=%d tid=%d manual=%d state=%d name='%s'\n",
             op ? op : "?", handle,
             is_srv_handle(handle) ? srv_from_handle(handle) : 0,
             ntdll_myos_current_process_id(), myos_thread_self(),
             manual_reset, state, name ? name : "");
}

#define TRACKED_SRV_HANDLE_INITIAL_SLOTS 128

typedef struct _tracked_srv_handle {
    uint32_t handle;
    unsigned char used;
    unsigned char inherit;
    ULONG refs;
} tracked_srv_handle_t;

#define MYOS_NT_KEYEDEVENT_HANDLE_BASE  0x26000000
#define KEYED_EVENT_HANDLE_INITIAL_SLOTS 64
#define KEYED_EVENT_OBJECT_INITIAL_SLOTS 64
#define MYOS_NT_IOCP_HANDLE_BASE        0x27000000
#define IOCP_HANDLE_INITIAL_SLOTS       64
#define IOCP_OBJECT_INITIAL_SLOTS       64
#define MYOS_NT_WAIT_PACKET_HANDLE_BASE 0x28000000
#define WAIT_PACKET_OBJECT_INITIAL_SLOTS 32
#define WAIT_PACKET_HANDLE_INITIAL_SLOTS 64
#define MYOS_IOCP_MSG_TYPE_PACKET       1
#define TIMER_OBJECT_INITIAL_SLOTS      64
#define TIMER_HANDLE_INITIAL_SLOTS      128
#define NTDLL_TIME_EPOCH_100NS          116444736000000000LL

static ntdll_myos_slot_table_t tracked_srv_handles;

static tracked_srv_handle_t *tracked_srv_handle_slot(int slot);
static int tracked_srv_handle_ensure(int slot);

_Static_assert(MYOS_NTH_WINOBJ_BASE == WSR_WINOBJ_HANDLE_BASE && MYOS_NTH_WINOBJ_SLOTS == WSR_WINOBJ_HANDLE_SLOTS,
               "ntdll_myos_handles.h and win32srv_proto.h disagree on the window-object range");

static int tracked_srv_handle_find(uint32_t handle)
{
    size_t capacity = sync_slot_capacity(&tracked_srv_handles);

    if (WSR_WINOBJ_HANDLE_IN_RANGE(handle)) handle &= ~3u;   /* window objects: tag bits (A4 step 4) */

    for (size_t i = 0; i < capacity; i++) {
        tracked_srv_handle_t *slot = tracked_srv_handle_slot((int)i);
        if (slot && slot->used && slot->handle == handle)
            return (int)i;
    }
    return -1;
}

static int raw_srv_handle_in_range(uint32_t handle)
{
    return handle >= WSR_SERVER_HANDLE_FIRST && handle <= WSR_SERVER_HANDLE_MAX;
}

static int retain_existing_srv_event_handle(uint32_t handle)
{
    if (!raw_srv_handle_in_range(handle)) return 0;
    if (tracked_srv_handle_find(handle) >= 0) return 0;
    return win32srv_addref_handle(handle);
}

static void tracked_srv_handle_register(uint32_t handle, int inherit)
{
    int slot = tracked_srv_handle_find(handle);
    tracked_srv_handle_t *entry;

    if (slot < 0) {
        for (int i = 0;; i++) {
            entry = tracked_srv_handle_slot(i);
            if (!entry) {
                if (!tracked_srv_handle_ensure(i)) return;
                entry = tracked_srv_handle_slot(i);
                if (!entry) return;
            }
            if (!entry->used) {
                slot = i;
                break;
            }
        }
    }
    if (slot < 0) return;

    entry = tracked_srv_handle_slot(slot);
    if (!entry) return;
    if (!entry->used) {
        entry->used = 1;
        entry->handle = handle;
        entry->refs = 0;
    }
    entry->inherit = inherit ? 1 : 0;
    entry->refs++;
}

int ntdll_win32srv_handle_track_raw(uint32_t handle, int inherit)
{
    if (!handle) return -1;
    tracked_srv_handle_register(handle, inherit);
    return 0;
}

static int tracked_srv_handle_get_raw(uint32_t handle, int *inherit_out)
{
    int slot;

    if (!handle) return -1;
    slot = tracked_srv_handle_find(handle);
    if (slot < 0) return -1;

    {
        tracked_srv_handle_t *entry = tracked_srv_handle_slot(slot);
        if (!entry || !entry->used) return -1;
        if (inherit_out) *inherit_out = entry->inherit ? 1 : 0;
    }
    return 0;
}

int ntdll_win32srv_raw_handle_get_inherit(uint32_t handle, int *inherit_out)
{
    return tracked_srv_handle_get_raw(handle, inherit_out);
}

int ntdll_win32srv_handle_get_inherit(HANDLE handle, int *inherit_out)
{
    if (!is_srv_handle(handle)) return -1;
    return tracked_srv_handle_get_raw(srv_from_handle(handle), inherit_out);
}

/* SetHandleInformation(HANDLE_FLAG_INHERIT) of a raw server number (window station / desktop) */
int ntdll_win32srv_raw_handle_set_inherit(uint32_t handle, int inherit)
{
    int slot = tracked_srv_handle_find(handle);
    tracked_srv_handle_t *entry;

    if (slot < 0) return -1;
    entry = tracked_srv_handle_slot(slot);
    if (!entry || !entry->used) return -1;
    entry->inherit = inherit ? 1 : 0;
    return 0;
}

int ntdll_win32srv_handle_set_inherit(HANDLE handle, int inherit)
{
    int slot;

    if (!is_srv_handle(handle)) return -1;
    slot = tracked_srv_handle_find(srv_from_handle(handle));
    if (slot < 0) return -1;

    {
        tracked_srv_handle_t *entry = tracked_srv_handle_slot(slot);
        if (!entry || !entry->used) return -1;
        entry->inherit = inherit ? 1 : 0;
    }
    return 0;
}

NTSTATUS ntdll_win32srv_duplicate_handle(HANDLE handle, HANDLE *out_handle)
{
    int slot;

    if (!out_handle) return STATUS_INVALID_PARAMETER;
    if (!is_srv_handle(handle)) return STATUS_INVALID_HANDLE;
    slot = tracked_srv_handle_find(srv_from_handle(handle));
    if (slot < 0) return STATUS_INVALID_HANDLE;

    {
        tracked_srv_handle_t *entry = tracked_srv_handle_slot(slot);
        if (!entry || !entry->used) return STATUS_INVALID_HANDLE;
        entry->refs++;
    }
    *out_handle = handle;
    return STATUS_SUCCESS;
}

static int tracked_srv_handle_release_raw(uint32_t handle)
{
    int slot;

    if (!handle) return -1;
    slot = tracked_srv_handle_find(handle);
    if (slot < 0) return -1;

    {
        tracked_srv_handle_t *entry = tracked_srv_handle_slot(slot);
        if (!entry || !entry->used) return -1;
        if (entry->refs > 0) entry->refs--;
        if (entry->refs > 0) return 0;
        memset(entry, 0, sizeof(*entry));
    }
    return 1;
}

int ntdll_win32srv_raw_handle_release(uint32_t handle)
{
    return tracked_srv_handle_release_raw(handle);
}

int ntdll_win32srv_handle_release(HANDLE handle)
{
    if (!is_srv_handle(handle)) return -1;
    return tracked_srv_handle_release_raw(srv_from_handle(handle));
}

static int retain_server_handle_ref(uint32_t handle, uint32_t *retained,
                                    int *retained_count, int retained_cap)
{
    for (int i = 0; i < *retained_count; i++)
        if (retained[i] == handle) return 0;

    if (*retained_count >= retained_cap) return -1;
    if (win32srv_addref_handle(handle) < 0) return -1;
    retained[(*retained_count)++] = handle;
    return 0;
}

int ntdll_win32srv_retain_inherited_handles(const HANDLE *handles,
                                            int count, int inherit_all)
{
    uint32_t retained[512];
    int retained_count = 0;

    if (inherit_all) {
        size_t capacity = sync_slot_capacity(&tracked_srv_handles);
        for (size_t i = 0; i < capacity; i++) {
            tracked_srv_handle_t *entry = tracked_srv_handle_slot((int)i);
            if (!entry || !entry->used || !entry->inherit) continue;
            if (retain_server_handle_ref(entry->handle, retained,
                                         &retained_count,
                                         (int)(sizeof(retained) / sizeof(retained[0]))) < 0)
                goto fail;
        }
        return 0;
    }

    if (!handles || count < 0) return -1;
    for (int i = 0; i < count; i++) {
        HANDLE handle = handles[i];
        if (!is_srv_handle(handle)) continue;
        if (retain_server_handle_ref(srv_from_handle(handle), retained,
                                     &retained_count,
                                     (int)(sizeof(retained) / sizeof(retained[0]))) < 0)
            goto fail;
    }
    return 0;

fail:
    for (int i = 0; i < retained_count; i++)
        win32srv_close_handle(retained[i]);
    return -1;
}

void ntdll_win32srv_handle_forget(HANDLE handle)
{
    int slot;

    if (!is_srv_handle(handle)) return;
    slot = tracked_srv_handle_find(srv_from_handle(handle));
    if (slot < 0) return;

    {
        tracked_srv_handle_t *entry = tracked_srv_handle_slot(slot);
        if (entry) memset(entry, 0, sizeof(*entry));
    }
}

#ifndef STATUS_INVALID_DEVICE_STATE
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#endif

typedef struct _myos_keyed_event_object {
    int used;
    int refcount;
    int event_id;
    char name[260];
} myos_keyed_event_object_t;

typedef struct _myos_keyed_event_handle {
    int used;
    int object_slot;
} myos_keyed_event_handle_t;

typedef struct _myos_iocp_packet {
    ULONG_PTR key;
    ULONG_PTR value;
    NTSTATUS status;
    ULONG bytes;
} myos_iocp_packet_t;

/* Ring log of completion-port posts ('P') and dequeues ('D'); dumped by the
 * second-chance exception path together with the pipe read log. */
typedef struct { uint32_t seq; char op; uint32_t tid; uintptr_t port; uintptr_t key; uintptr_t value; int status; uint32_t bytes; int rc; } iocp_rlog_t;
#define IOCP_RLOG_N 1024
static iocp_rlog_t iocp_rlog[IOCP_RLOG_N];
static volatile uint32_t iocp_rlog_seq;
static void iocp_rlog_add(char op, uintptr_t port, uintptr_t key, uintptr_t value, int status, uint32_t bytes, int rc)
{
    uint32_t s = __sync_fetch_and_add(&iocp_rlog_seq, 1);
    iocp_rlog_t *e = &iocp_rlog[s % IOCP_RLOG_N];
    e->seq = s; e->op = op; e->tid = (uint32_t)sync_fast_tid(); e->port = port; e->key = key;
    e->value = value; e->status = status; e->bytes = bytes; e->rc = rc;
}
void ntdll_iocp_dump_rlog(void)
{
    extern void myos_print(const char *s);
    uint32_t total = iocp_rlog_seq;
    uint32_t first = total > 64 ? total - 64 : 0;          /* the last 64 events (log size) */
    char line[200];
    snprintf(line, sizeof(line), "[IOCP-RLOG] pid=%d events=%u (showing %u..%u)\n", myos_get_pid(), total, first, total);
    myos_print(line);
    for (uint32_t s = first; s < total; s++) {
        iocp_rlog_t *e = &iocp_rlog[s % IOCP_RLOG_N];
        if (e->seq != s) continue;
        snprintf(line, sizeof(line), "[IOCP-RLOG] %u %c tid=%u port=%lx key=%lx value=%lx status=%x bytes=%u rc=%d\n",
                 e->seq, e->op, e->tid, (unsigned long)e->port, (unsigned long)e->key, (unsigned long)e->value,
                 (unsigned)e->status, e->bytes, e->rc);
        myos_print(line);
    }
}

typedef struct _myos_iocp_object {
    int used;
    int refcount;
    int qid;
    int wait_handle_plus1;      /* kernel handle of the queue for waits on the port (made on demand) */
    char object_name[260];
    char queue_name[32];
} myos_iocp_object_t;

typedef struct _myos_iocp_handle {
    int used;
    int object_slot;
    int inherit;                /* HANDLE_FLAG_INHERIT; children do not get ports */
} myos_iocp_handle_t;

typedef struct _myos_wait_packet_object {
    int used;
    int refcount;
    int worker_tid;
    volatile LONG lock;
    int arm_event_id;
    int cancel_event_id;
    int idle_event_id;
    int shutdown_event_id;
    ULONG generation;
    int state;
    int last_result;
    int direct_target;
    int number;                 /* the packet in the kernel (kernel/waitpacket.c), -1 = none */
    int own_way;                /* the last association went by our own thread (below) */
    char name[260];
    HANDLE iocp_handle;
    HANDLE target_handle;
    ULONG_PTR key_context;
    ULONG_PTR apc_context;
    NTSTATUS io_status;
    ULONG_PTR io_information;
} myos_wait_packet_object_t;

typedef struct _myos_wait_packet_handle {
    int used;
    int object_slot;
    unsigned char inherit;
} myos_wait_packet_handle_t;

typedef struct _myos_timer_object {
    int used;
    int refcount;
    int manual_reset;
    int event_id;
    int arm_event_id;
    int cancel_event_id;
    int shutdown_event_id;
    int arm_wait_handle;
    int cancel_wait_handle;
    int shutdown_wait_handle;
    int worker_tid;
    int armed;
    int signaled;
    ULONG period_ms;
    uint64_t due_us;
    volatile LONG lock;
    char name[260];
    WCHAR nt_name[272];
} myos_timer_object_t;

typedef struct _myos_timer_handle {
    int used;
    int object_slot;
    HANDLE handle;
} myos_timer_handle_t;

enum {
    MYOS_WAIT_PACKET_STATE_IDLE = 0,
    MYOS_WAIT_PACKET_STATE_ACTIVE = 1,
    MYOS_WAIT_PACKET_STATE_COMPLETING = 2
};

enum {
    MYOS_WAIT_PACKET_RESULT_NONE = 0,
    MYOS_WAIT_PACKET_RESULT_COMPLETED = 1,
    MYOS_WAIT_PACKET_RESULT_CANCELLED = 2
};

static ntdll_myos_slot_table_t myos_keyed_events;
static ntdll_myos_slot_table_t myos_keyed_event_objects;
static ntdll_myos_slot_table_t myos_iocp_ports;
static ntdll_myos_slot_table_t myos_iocp_objects;
static ntdll_myos_slot_table_t myos_wait_packet_objects;
static ntdll_myos_slot_table_t myos_wait_packet_handles;
static ntdll_myos_slot_table_t myos_timer_objects;
static ntdll_myos_slot_table_t myos_timer_handles;
static ULONG myos_iocp_unique_counter = 1;

static void *sync_slot_get(ntdll_myos_slot_table_t *table, int slot)
{
    if (slot < 0) return NULL;
    return ntdll_myos_slot_table_get(table, (size_t)slot);
}

static int sync_slot_ensure(ntdll_myos_slot_table_t *table, int slot,
                            size_t initial_slots, size_t elem_size)
{
    if (slot < 0) return 0;
    return ntdll_myos_slot_table_ensure(table, (size_t)slot, initial_slots, elem_size);
}

static size_t sync_slot_capacity(const ntdll_myos_slot_table_t *table)
{
    return ntdll_myos_slot_table_capacity(table);
}

static sync_named_handle_track_t *sync_named_handle_slot(int slot)
{
    return (sync_named_handle_track_t *)sync_slot_get(&sync_named_handles, slot);
}

static int sync_named_handle_ensure(int slot)
{
    return sync_slot_ensure(&sync_named_handles, slot, SYNC_NAMED_HANDLE_INITIAL_SLOTS,
                            sizeof(sync_named_handle_track_t));
}

static tracked_srv_handle_t *tracked_srv_handle_slot(int slot)
{
    return (tracked_srv_handle_t *)sync_slot_get(&tracked_srv_handles, slot);
}

static int tracked_srv_handle_ensure(int slot)
{
    return sync_slot_ensure(&tracked_srv_handles, slot, TRACKED_SRV_HANDLE_INITIAL_SLOTS,
                            sizeof(tracked_srv_handle_t));
}

static myos_keyed_event_handle_t *keyed_event_handle_slot(int slot)
{
    return (myos_keyed_event_handle_t *)sync_slot_get(&myos_keyed_events, slot);
}

static int keyed_event_handle_ensure(int slot)
{
    return sync_slot_ensure(&myos_keyed_events, slot, KEYED_EVENT_HANDLE_INITIAL_SLOTS,
                            sizeof(myos_keyed_event_handle_t));
}

static myos_keyed_event_object_t *keyed_event_object_slot(int slot)
{
    return (myos_keyed_event_object_t *)sync_slot_get(&myos_keyed_event_objects, slot);
}

static int keyed_event_object_ensure(int slot)
{
    return sync_slot_ensure(&myos_keyed_event_objects, slot, KEYED_EVENT_OBJECT_INITIAL_SLOTS,
                            sizeof(myos_keyed_event_object_t));
}

static myos_iocp_handle_t *iocp_handle_slot(int slot)
{
    return (myos_iocp_handle_t *)sync_slot_get(&myos_iocp_ports, slot);
}

static int iocp_handle_ensure(int slot)
{
    return sync_slot_ensure(&myos_iocp_ports, slot, IOCP_HANDLE_INITIAL_SLOTS,
                            sizeof(myos_iocp_handle_t));
}

static myos_iocp_object_t *iocp_object_slot(int slot)
{
    return (myos_iocp_object_t *)sync_slot_get(&myos_iocp_objects, slot);
}

static int iocp_object_ensure(int slot)
{
    return sync_slot_ensure(&myos_iocp_objects, slot, IOCP_OBJECT_INITIAL_SLOTS,
                            sizeof(myos_iocp_object_t));
}

static myos_wait_packet_handle_t *wait_packet_handle_slot(int slot)
{
    return (myos_wait_packet_handle_t *)sync_slot_get(&myos_wait_packet_handles, slot);
}

static int wait_packet_handle_ensure(int slot)
{
    return sync_slot_ensure(&myos_wait_packet_handles, slot, WAIT_PACKET_HANDLE_INITIAL_SLOTS,
                            sizeof(myos_wait_packet_handle_t));
}

static myos_wait_packet_object_t *wait_packet_object_slot(int slot)
{
    return (myos_wait_packet_object_t *)sync_slot_get(&myos_wait_packet_objects, slot);
}

static int wait_packet_object_ensure(int slot)
{
    return sync_slot_ensure(&myos_wait_packet_objects, slot, WAIT_PACKET_OBJECT_INITIAL_SLOTS,
                            sizeof(myos_wait_packet_object_t));
}

static myos_timer_handle_t *timer_handle_slot(int slot)
{
    return (myos_timer_handle_t *)sync_slot_get(&myos_timer_handles, slot);
}

static int timer_handle_ensure(int slot)
{
    return sync_slot_ensure(&myos_timer_handles, slot, TIMER_HANDLE_INITIAL_SLOTS,
                            sizeof(myos_timer_handle_t));
}

static myos_timer_object_t *timer_object_slot(int slot)
{
    return (myos_timer_object_t *)sync_slot_get(&myos_timer_objects, slot);
}

static int timer_object_ensure(int slot)
{
    return sync_slot_ensure(&myos_timer_objects, slot, TIMER_OBJECT_INITIAL_SLOTS,
                            sizeof(myos_timer_object_t));
}

static void sync_copy_name(char *dst, size_t dst_len, const char *src)
{
    if (!dst || !dst_len) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    strncpy(dst, src, dst_len - 1);
    dst[dst_len - 1] = '\0';
}

static int sync_fill_named_object_nt_name(const char *name, WCHAR *out, size_t out_chars)
{
    static const char prefix[] = "\\BaseNamedObjects\\";
    size_t pos = 0;

    if (!out || out_chars == 0) return -1;
    out[0] = 0;
    if (!name || !name[0]) return 0;

    for (size_t i = 0; prefix[i] && pos + 1 < out_chars; i++)
        out[pos++] = (WCHAR)(unsigned char)prefix[i];
    for (size_t i = 0; name[i] && pos + 1 < out_chars; i++)
        out[pos++] = (WCHAR)(unsigned char)name[i];
    out[pos] = 0;
    return 0;
}

static int keyed_event_handle_to_slot(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NT_KEYEDEVENT_HANDLE_BASE, MYOS_NTH_BIG_STRIDE >> 2);   /* + (slot << 2), tag bits ignored */
}

static HANDLE keyed_event_slot_to_handle(int slot)
{
    if (slot < 0) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_make(MYOS_NT_KEYEDEVENT_HANDLE_BASE, (uint32_t)slot);
}

static myos_keyed_event_handle_t *get_keyed_event_track(HANDLE handle)
{
    int slot = keyed_event_handle_to_slot(handle);
    myos_keyed_event_handle_t *track = keyed_event_handle_slot(slot);
    if (slot < 0 || !track || !track->used) return NULL;
    return track;
}

static myos_keyed_event_object_t *get_keyed_event_object_from_handle(HANDLE handle, int *object_slot_out)
{
    myos_keyed_event_handle_t *track = get_keyed_event_track(handle);
    int object_slot;

    if (!track) return NULL;
    object_slot = track->object_slot;
    {
        myos_keyed_event_object_t *object = keyed_event_object_slot(object_slot);
        if (object_slot < 0 || !object || !object->used)
            return NULL;
        if (object_slot_out) *object_slot_out = object_slot;
        return object;
    }
}

static int keyed_event_find_named_object(const char *name)
{
    size_t capacity = sync_slot_capacity(&myos_keyed_event_objects);

    for (size_t i = 0; i < capacity; ++i) {
        myos_keyed_event_object_t *object = keyed_event_object_slot((int)i);
        if (!object || !object->used) continue;
        if (!name || !name[0]) continue;
        if (strcmp(object->name, name) == 0)
            return (int)i;
    }
    return -1;
}

static int allocate_keyed_event_object(int event_id, const char *name)
{
    for (int i = 0;; ++i) {
        myos_keyed_event_object_t *object = keyed_event_object_slot(i);
        if (!object) {
            if (!keyed_event_object_ensure(i)) return -1;
            object = keyed_event_object_slot(i);
            if (!object) return -1;
        }
        if (!object->used) {
            object->used = 1;
            object->refcount = 1;
            object->event_id = event_id;
            sync_copy_name(object->name, sizeof(object->name), name);
            return i;
        }
    }
}

static void keyed_event_release_object(int object_slot)
{
    myos_keyed_event_object_t *object = keyed_event_object_slot(object_slot);
    if (!object || !object->used) return;

    if (--object->refcount <= 0) {
        myos_event_close(object->event_id);
        memset(object, 0, sizeof(*object));
    }
}

static HANDLE allocate_keyed_event_handle(int object_slot)
{
    for (int i = 0;; i++) {
        myos_keyed_event_handle_t *track = keyed_event_handle_slot(i);
        if (!track) {
            if (!keyed_event_handle_ensure(i)) return INVALID_HANDLE_VALUE;
            track = keyed_event_handle_slot(i);
            if (!track) return INVALID_HANDLE_VALUE;
        }
        if (!track->used) {
            track->used = 1;
            track->object_slot = object_slot;
            return keyed_event_slot_to_handle(i);
        }
    }
}

int ntdll_keyed_event_handle_in_range(HANDLE handle)
{
    return get_keyed_event_track(handle) != NULL;
}

int ntdll_keyed_event_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars)
{
    myos_keyed_event_object_t *object = get_keyed_event_object_from_handle(handle, NULL);
    if (!object) return -1;
    return sync_fill_named_object_nt_name(object->name, out, out_chars);
}

NTSTATUS ntdll_keyed_event_make_temporary(HANDLE handle)
{
    myos_keyed_event_object_t *object = get_keyed_event_object_from_handle(handle, NULL);
    if (!object) return STATUS_INVALID_HANDLE;
    object->name[0] = '\0';
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_keyed_event_close_handle(HANDLE handle)
{
    myos_keyed_event_handle_t *track = get_keyed_event_track(handle);
    int object_slot;

    if (!track) return STATUS_INVALID_HANDLE;
    object_slot = track->object_slot;

    memset(track, 0, sizeof(*track));
    keyed_event_release_object(object_slot);
    return STATUS_SUCCESS;
}

static uint64_t sync_hash_name64(const char *name)
{
    uint64_t hash = 1469598103934665603ULL;

    while (name && *name) {
        hash ^= (unsigned char)*name++;
        hash *= 1099511628211ULL;
    }
    return hash ? hash : 1ULL;
}

static void build_named_iocp_queue_name(const char *object_name, char *out, size_t out_len)
{
    uint64_t hash = sync_hash_name64(object_name ? object_name : "");
    snprintf(out, out_len, "iocp_%08x_%08x",
             (unsigned int)(hash >> 32), (unsigned int)hash);
}

static void build_private_iocp_queue_name(char *out, size_t out_len)
{
    unsigned int pid = (unsigned int)myos_get_pid();
    unsigned int seq = (unsigned int)myos_iocp_unique_counter++;
    snprintf(out, out_len, "iocp_p%05x_%04x", pid & 0xfffffU, seq & 0xffffU);
}

static int iocp_handle_to_slot(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NT_IOCP_HANDLE_BASE, MYOS_NTH_BIG_STRIDE >> 2);   /* + (slot << 2), tag bits ignored */
}

static HANDLE iocp_slot_to_handle(int slot)
{
    if (slot < 0) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_make(MYOS_NT_IOCP_HANDLE_BASE, (uint32_t)slot);
}

static myos_iocp_handle_t *get_iocp_track(HANDLE handle)
{
    int slot = iocp_handle_to_slot(handle);
    myos_iocp_handle_t *track = iocp_handle_slot(slot);
    if (slot < 0 || !track || !track->used) return NULL;
    return track;
}

static myos_iocp_object_t *get_iocp_object_from_handle(HANDLE handle, int *object_slot_out)
{
    myos_iocp_handle_t *track = get_iocp_track(handle);
    int object_slot;

    if (!track) return NULL;
    object_slot = track->object_slot;
    {
        myos_iocp_object_t *object = iocp_object_slot(object_slot);
        if (object_slot < 0 || !object || !object->used)
            return NULL;
        if (object_slot_out) *object_slot_out = object_slot;
        return object;
    }
}

static int iocp_find_named_object(const char *object_name)
{
    size_t capacity = sync_slot_capacity(&myos_iocp_objects);

    for (size_t i = 0; i < capacity; ++i) {
        myos_iocp_object_t *object = iocp_object_slot((int)i);
        if (!object || !object->used) continue;
        if (!object_name || !object_name[0]) continue;
        if (strcmp(object->object_name, object_name) == 0)
            return (int)i;
    }
    return -1;
}

static int allocate_iocp_object(int qid, const char *queue_name, const char *object_name)
{
    for (int i = 0;; ++i) {
        myos_iocp_object_t *object = iocp_object_slot(i);
        if (!object) {
            if (!iocp_object_ensure(i)) return -1;
            object = iocp_object_slot(i);
            if (!object) return -1;
        }
        if (!object->used) {
            object->used = 1;
            object->refcount = 1;
            object->qid = qid;
            /* A kernel handle on the port's queue from the start.  The kernel closes a thread's own
             * message queues when the thread ends (its per-thread reply queues); without a handle the
             * port died with the thread that had CREATED it while other threads still waited on it.
             * Firefox's content process creates its audio connection's port on a media pool thread
             * that ends after a few idle seconds: the audio threads' GetQueuedCompletionStatus then
             * failed, they shut the connection down and the sound stopped for good after ~6 s. */
            {
                int wh = myos_handle_wrap(MYOS_HANDLE_TYPE_MSGQ, qid);
                object->wait_handle_plus1 = wh >= 0 ? wh + 1 : 0;
            }
            sync_copy_name(object->queue_name, sizeof(object->queue_name), queue_name);
            sync_copy_name(object->object_name, sizeof(object->object_name), object_name);
            return i;
        }
    }
}

static void iocp_release_object(int object_slot)
{
    myos_iocp_object_t *object = iocp_object_slot(object_slot);
    if (!object || !object->used) return;

    if (__sync_sub_and_fetch(&object->refcount, 1) <= 0) {
        if (object->wait_handle_plus1) myos_handle_close(object->wait_handle_plus1 - 1);
        myos_msgq_close(object->qid);
        memset(object, 0, sizeof(*object));
    }
}

static HANDLE allocate_iocp_handle(int object_slot)
{
    for (int i = 0;; i++) {
        myos_iocp_handle_t *track = iocp_handle_slot(i);
        if (!track) {
            if (!iocp_handle_ensure(i)) return INVALID_HANDLE_VALUE;
            track = iocp_handle_slot(i);
            if (!track) return INVALID_HANDLE_VALUE;
        }
        if (__sync_bool_compare_and_swap(&track->used, 0, 1)) {
            track->object_slot = object_slot;
            return iocp_slot_to_handle(i);
        }
    }
}

/* A completion port in WaitForSingleObject / WaitForMultipleObjects: signalled while a packet is
 * queued (Windows: the port is a dispatcher object).  Wine's schedsvc waits on its job port together
 * with three other objects; with the port unknown to the wait the call failed at once and the
 * service's loop spun, creating a thread per turn.  The port is a message queue here, and the kernel
 * waits on a queue handle while it holds a message. */
int ntdll_iocp_get_wait_handle(HANDLE handle, HANDLE *mapped_handle)
{
    myos_iocp_object_t *object = get_iocp_object_from_handle(handle, NULL);
    if (!object || !mapped_handle) return 0;
    if (!object->wait_handle_plus1) {
        int h = myos_handle_wrap(MYOS_HANDLE_TYPE_MSGQ, object->qid);
        if (h < 0) return 0;
        object->wait_handle_plus1 = h + 1;
    }
    *mapped_handle = (HANDLE)(intptr_t)(object->wait_handle_plus1 - 1);
    return 1;
}

int ntdll_iocp_handle_in_range(HANDLE handle)
{
    return get_iocp_track(handle) != NULL;
}

/* DuplicateHandle of a completion port: 1 = it was one (*out NULL: no memory) */
int ntdll_iocp_duplicate_handle(HANDLE handle, HANDLE *out)
{
    int slot;
    myos_iocp_object_t *object = get_iocp_object_from_handle(handle, &slot);

    if (!object) return 0;
    __sync_fetch_and_add(&object->refcount, 1);
    *out = allocate_iocp_handle(slot);
    if (*out == INVALID_HANDLE_VALUE) { *out = NULL; iocp_release_object(slot); }
    return 1;
}

/* HANDLE_FLAG_INHERIT: set 0 / 1, -1 = only ask.  -1 = no port */
int ntdll_iocp_inherit_flag(HANDLE handle, int set)
{
    myos_iocp_handle_t *track = get_iocp_track(handle);

    if (!track) return -1;
    if (set >= 0) track->inherit = set;
    return track->inherit;
}

int ntdll_iocp_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars)
{
    myos_iocp_object_t *object = get_iocp_object_from_handle(handle, NULL);
    if (!object) return -1;
    return sync_fill_named_object_nt_name(object->object_name, out, out_chars);
}

NTSTATUS ntdll_iocp_make_temporary(HANDLE handle)
{
    myos_iocp_object_t *object = get_iocp_object_from_handle(handle, NULL);
    if (!object) return STATUS_INVALID_HANDLE;
    object->object_name[0] = '\0';
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_iocp_close_handle(HANDLE handle)
{
    myos_iocp_handle_t *track = get_iocp_track(handle);
    int object_slot;
    if (!track) return STATUS_INVALID_HANDLE;
    object_slot = track->object_slot;
    memset(track, 0, sizeof(*track));
    iocp_release_object(object_slot);
    return STATUS_SUCCESS;
}

static NTSTATUS wait_iocp_packet(HANDLE IoCompletionHandle, myos_iocp_packet_t *packet,
                                 PULONG out_size, UCHAR Alertable, PLARGE_INTEGER Timeout)
{
    myos_iocp_object_t *object = get_iocp_object_from_handle(IoCompletionHandle, NULL);
    uint64_t deadline_us = 0;
    int has_deadline;

    if (out_size) *out_size = 0;
    if (!object || !packet) return STATUS_INVALID_HANDLE;

    has_deadline = timeout_deadline_us(Timeout, &deadline_us);
    for (;;) {
        int recv_rc;
        int wait_ms = -1;

        recv_rc = myos_msgq_try_recv(object->qid, MYOS_IOCP_MSG_TYPE_PACKET,
                                     packet, sizeof(*packet), NULL, NULL);
        if (recv_rc > 0) {
            if (recv_rc < (int)sizeof(*packet)) return STATUS_UNSUCCESSFUL;
            if (out_size) *out_size = (ULONG)recv_rc;
            iocp_rlog_add('D', (uintptr_t)IoCompletionHandle, packet->key, packet->value, (int)packet->status, packet->bytes, recv_rc);
            return STATUS_SUCCESS;
        }
        if (recv_rc < 0) return STATUS_INVALID_HANDLE;

        if (Timeout && Timeout->QuadPart == 0) return STATUS_TIMEOUT;

        if (Alertable) {
            int wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_MSGQ, object->qid);
            int apc_wait = ntdll_myos_get_apc_wait_handle();
            int rc;
            int wait_handles[2];

            if (wait_handle < 0 || apc_wait < 0) {
                if (wait_handle >= 0) myos_handle_close(wait_handle);
                return STATUS_UNSUCCESSFUL;
            }

            wait_ms = has_deadline ? deadline_remaining_ms(deadline_us) : -1;
            wait_handles[0] = wait_handle;
            wait_handles[1] = apc_wait;
            rc = myos_wait_multiple(wait_handles, 2, 0, wait_ms);
            myos_handle_close(wait_handle);

            if (rc == 0) continue;
            if (rc == 1) {
                ntdll_myos_deliver_pending_apcs();
                return STATUS_USER_APC;
            }
            if (rc == -1) return STATUS_TIMEOUT;
            return STATUS_UNSUCCESSFUL;
        }

        {
            int wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_MSGQ, object->qid);
            int rc;

            if (wait_handle < 0) return STATUS_UNSUCCESSFUL;
            wait_ms = has_deadline ? deadline_remaining_ms(deadline_us) : -1;
            rc = myos_wait_single(wait_handle, wait_ms);
            myos_handle_close(wait_handle);

            if (rc == 0) continue;
            if (rc == -1) return STATUS_TIMEOUT;
            return STATUS_UNSUCCESSFUL;
        }
    }
}

static void wait_packet_lock(myos_wait_packet_object_t *object)
{
    if (!object) return;
    while (__sync_lock_test_and_set(&object->lock, 1))
        myos_task_yield();
}

static void wait_packet_unlock(myos_wait_packet_object_t *object)
{
    if (!object) return;
    __sync_lock_release(&object->lock);
}

static int wait_packet_handle_to_slot(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NT_WAIT_PACKET_HANDLE_BASE, MYOS_NTH_BIG_STRIDE >> 2);   /* + (slot << 2), tag bits ignored */
}

static HANDLE wait_packet_slot_to_handle(int slot)
{
    if (slot < 0) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_make(MYOS_NT_WAIT_PACKET_HANDLE_BASE, (uint32_t)slot);
}

static myos_wait_packet_handle_t *get_wait_packet_handle_track(HANDLE handle)
{
    int slot = wait_packet_handle_to_slot(handle);
    myos_wait_packet_handle_t *track = wait_packet_handle_slot(slot);
    if (slot < 0 || !track || !track->used) return NULL;
    return track;
}

static myos_wait_packet_object_t *get_wait_packet_object_from_handle(HANDLE handle, int *object_slot_out)
{
    myos_wait_packet_handle_t *track = get_wait_packet_handle_track(handle);
    int object_slot;

    if (!track) return NULL;
    object_slot = track->object_slot;
    {
        myos_wait_packet_object_t *object = wait_packet_object_slot(object_slot);
        if (object_slot < 0 || !object || !object->used)
            return NULL;
        if (object_slot_out) *object_slot_out = object_slot;
        return object;
    }
}

#ifndef STATUS_INVALID_PARAMETER_1
#define STATUS_INVALID_PARAMETER_1 ((NTSTATUS)0xC00000EF)
#endif
#ifndef STATUS_INVALID_PARAMETER_3
#define STATUS_INVALID_PARAMETER_3 ((NTSTATUS)0xC00000F1)
#endif

/* Packets live in the kernel since 2026-12-28 (kernel/waitpacket.c): who signals the object puts the message into the port himself.  What is left here are the
 * handles - and the old way, a thread per packet that looks every millisecond, for objects the kernel does not know (those of WIN32SRV) and for the kernel
 * before this one. */
static HANDLE allocate_wait_packet_handle(int object_slot, int inherit)
{
    for (int i = 0;; i++) {
        myos_wait_packet_handle_t *track = wait_packet_handle_slot(i);
        if (!track) {
            if (!wait_packet_handle_ensure(i)) return INVALID_HANDLE_VALUE;
            track = wait_packet_handle_slot(i);
            if (!track) return INVALID_HANDLE_VALUE;
        }
        if (__sync_bool_compare_and_swap(&track->used, 0, 1)) {
            track->object_slot = object_slot;
            track->inherit = inherit ? 1 : 0;
            return wait_packet_slot_to_handle(i);
        }
    }
}

static void wait_packet_release_handle_slot(HANDLE handle)
{
    int slot = wait_packet_handle_to_slot(handle);
    myos_wait_packet_handle_t *track;

    if (slot < 0) return;
    track = wait_packet_handle_slot(slot);
    if (track) memset(track, 0, sizeof(*track));
}

static HANDLE wait_packet_prepare_target(HANDLE target, int *close_temp_handle)
{
    intptr_t value = (intptr_t)target;

    if (close_temp_handle) *close_temp_handle = 0;

    {
        extern int ntdll_map_wait_handle(HANDLE, HANDLE *);
        HANDLE mapped = NULL;
        if (ntdll_map_wait_handle(target, &mapped))
            target = mapped;
    }

    value = (intptr_t)target;
    if (value == -1) {
        int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, ntdll_myos_current_process_id());
        if (wrapped < 0) return INVALID_HANDLE_VALUE;
        if (close_temp_handle) *close_temp_handle = 1;
        return (HANDLE)(intptr_t)wrapped;
    }
    if (value == -2) {
        int tid = 0;
        int wrapped;

        if (!ntdll_myos_resolve_thread_handle(target, &tid))
            return INVALID_HANDLE_VALUE;
        wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, tid);
        if (wrapped < 0) return INVALID_HANDLE_VALUE;
        if (close_temp_handle) *close_temp_handle = 1;
        return (HANDLE)(intptr_t)wrapped;
    }
    return target;
}

static NTSTATUS wait_packet_poll_target(HANDLE target)
{
    LARGE_INTEGER zero = {{0}};
    HANDLE prepared;
    int close_temp = 0;
    NTSTATUS status;

    prepared = wait_packet_prepare_target(target, &close_temp);
    if (prepared == INVALID_HANDLE_VALUE) return STATUS_INVALID_HANDLE;

    status = wait_single_mapped_handle(prepared, 0, &zero);
    if (close_temp) myos_handle_close((int)(intptr_t)prepared);
    return status;
}

static int wait_packet_wait_for_signal_or_cancel(HANDLE target, int cancel_event_id, int shutdown_event_id)
{
    for (;;) {
        NTSTATUS status = wait_packet_poll_target(target);

        if (status == STATUS_SUCCESS) return 0;
        if (status != STATUS_TIMEOUT) return -1;

        if (myos_event_wait(shutdown_event_id, 0) == 0) return 2;
        if (myos_event_wait(cancel_event_id, 0) == 0) return 1;
        myos_sleep(1);
    }
}

static void wait_packet_finish(myos_wait_packet_object_t *object, ULONG generation, int result)
{
    wait_packet_lock(object);
    if (object->used &&
        (object->state == MYOS_WAIT_PACKET_STATE_ACTIVE ||
         (result == MYOS_WAIT_PACKET_RESULT_COMPLETED &&
          object->state == MYOS_WAIT_PACKET_STATE_COMPLETING)) &&
        object->generation == generation) {
        object->state = MYOS_WAIT_PACKET_STATE_IDLE;
        object->last_result = result;
        object->direct_target = 0;
        myos_event_set(object->idle_event_id);
    }
    wait_packet_unlock(object);
}

static int wait_packet_target_is_direct(HANDLE target)
{
    if (!target || is_srv_handle(target)) return 0;
    return myos_handle_get_type((int)(intptr_t)target) == MYOS_HANDLE_TYPE_SEM;
}

static int wait_packet_targets_match(HANDLE left, HANDLE right)
{
    left = (HANDLE)myos_nth_canon(left);   /* tag bits (A4 step 3) */
    right = (HANDLE)myos_nth_canon(right);   /* tag bits (A4 step 3) */
    int left_handle = (int)(intptr_t)left;
    int right_handle = (int)(intptr_t)right;
    int left_type, right_type;

    if (left == right) return 1;
    if (!left || !right || is_srv_handle(left) || is_srv_handle(right)) return 0;

    left_type = myos_handle_get_type(left_handle);
    right_type = myos_handle_get_type(right_handle);
    if (left_type <= 0 || left_type != right_type) return 0;
    return myos_handle_get_id(left_handle) == myos_handle_get_id(right_handle);
}

static volatile int wait_packets_own_way;

static void wait_packet_complete_direct_target(HANDLE target)
{
    size_t capacity = sync_slot_capacity(&myos_wait_packet_objects);

    if (!wait_packets_own_way) return;
    for (size_t i = 0; i < capacity; i++) {
        myos_wait_packet_object_t *object = wait_packet_object_slot((int)i);
        HANDLE iocp_handle;
        ULONG generation;
        ULONG_PTR key_context;
        ULONG_PTR apc_context;
        NTSTATUS io_status;
        ULONG_PTR io_information;
        NTSTATUS wait_status;

        if (!object || !object->used) continue;

        wait_packet_lock(object);
        if (!object->direct_target ||
            object->state != MYOS_WAIT_PACKET_STATE_ACTIVE ||
            !wait_packet_targets_match(object->target_handle, target)) {
            wait_packet_unlock(object);
            continue;
        }

        object->state = MYOS_WAIT_PACKET_STATE_COMPLETING;
        generation = object->generation;
        iocp_handle = object->iocp_handle;
        key_context = object->key_context;
        apc_context = object->apc_context;
        io_status = object->io_status;
        io_information = object->io_information;
        wait_packet_unlock(object);

        wait_status = wait_packet_poll_target(target);
        if (wait_status == STATUS_SUCCESS) {
            NtSetIoCompletion(iocp_handle, key_context, apc_context,
                              io_status, (ULONG)io_information);
            wait_packet_finish(object, generation,
                               MYOS_WAIT_PACKET_RESULT_COMPLETED);
        } else {
            wait_packet_lock(object);
            if (object->used &&
                object->state == MYOS_WAIT_PACKET_STATE_COMPLETING &&
                object->generation == generation) {
                object->state = MYOS_WAIT_PACKET_STATE_ACTIVE;
            }
            wait_packet_unlock(object);
        }
    }
}

static void wait_packet_worker(void *arg)
{
    int slot = (int)(intptr_t)arg;

    if (slot < 0) {
        myos_thread_exit(0);
        return;
    }

    for (;;) {
        myos_wait_packet_object_t *object = wait_packet_object_slot(slot);
        HANDLE iocp_handle;
        HANDLE target_handle;
        ULONG generation;
        ULONG_PTR key_context;
        ULONG_PTR apc_context;
        NTSTATUS io_status;
        ULONG_PTR io_information;
        int rc;

        if (!object || !object->used) break;

        if (myos_event_wait(object->shutdown_event_id, 0) == 0) break;
        if (myos_event_wait(object->arm_event_id, 1) != 0) continue;
        if (myos_event_wait(object->shutdown_event_id, 0) == 0) break;

        myos_event_reset(object->arm_event_id);

        wait_packet_lock(object);
        if (!object->used) {
            wait_packet_unlock(object);
            break;
        }
        if (object->state != MYOS_WAIT_PACKET_STATE_ACTIVE) {
            wait_packet_unlock(object);
            continue;
        }

        generation = object->generation;
        iocp_handle = object->iocp_handle;
        target_handle = object->target_handle;
        key_context = object->key_context;
        apc_context = object->apc_context;
        io_status = object->io_status;
        io_information = object->io_information;
        wait_packet_unlock(object);

        rc = wait_packet_wait_for_signal_or_cancel(target_handle,
                                                   object->cancel_event_id,
                                                   object->shutdown_event_id);
        if (rc == 0) {
            NtSetIoCompletion(iocp_handle, key_context, apc_context,
                              io_status, (ULONG)io_information);
            wait_packet_finish(object, generation, MYOS_WAIT_PACKET_RESULT_COMPLETED);
        } else if (rc == 1) {
            myos_event_reset(object->cancel_event_id);
            wait_packet_finish(object, generation, MYOS_WAIT_PACKET_RESULT_CANCELLED);
        } else if (rc == 2) {
            break;
        } else {
            wait_packet_finish(object, generation, MYOS_WAIT_PACKET_RESULT_CANCELLED);
        }
    }

    myos_thread_exit(0);
}

/* the entry is the caller's (used = 1, wait_packet_claim_slot) */
static void wait_packet_init_object_slot(int slot, const char *name)
{
    myos_wait_packet_object_t *object = wait_packet_object_slot(slot);

    object->arm_event_id = -1;
    object->cancel_event_id = -1;
    object->idle_event_id = -1;
    object->shutdown_event_id = -1;
    object->worker_tid = -1;
    object->own_way = 0;
    object->refcount = 0;
    object->state = MYOS_WAIT_PACKET_STATE_IDLE;
    object->last_result = MYOS_WAIT_PACKET_RESULT_CANCELLED;
    sync_copy_name(object->name, sizeof(object->name), name);
    object->number = myos_wait_packet(MYOS_WAIT_PACKET_CREATE, 0, NULL, 0);
}

/* what the old way needs: only when it is taken */
static int wait_packet_start_worker(myos_wait_packet_object_t *object, int slot)
{
    if (object->worker_tid >= 0) return 0;
    object->arm_event_id = myos_event_create(1, 0);
    if (object->arm_event_id < 0) goto fail;
    object->cancel_event_id = myos_event_create(1, 0);
    if (object->cancel_event_id < 0) goto fail;
    object->idle_event_id = myos_event_create(1, 1);
    if (object->idle_event_id < 0) goto fail;
    object->shutdown_event_id = myos_event_create(1, 0);
    if (object->shutdown_event_id < 0) goto fail;

    object->worker_tid = myos_thread_create(wait_packet_worker, (void *)(intptr_t)slot, 0);
    if (object->worker_tid < 0) goto fail;
    __sync_fetch_and_add(&wait_packets_own_way, 1);
    return 0;

fail:
    if (object->arm_event_id >= 0) myos_event_close(object->arm_event_id);
    if (object->cancel_event_id >= 0) myos_event_close(object->cancel_event_id);
    if (object->idle_event_id >= 0) myos_event_close(object->idle_event_id);
    if (object->shutdown_event_id >= 0) myos_event_close(object->shutdown_event_id);
    object->arm_event_id = object->cancel_event_id = object->idle_event_id = object->shutdown_event_id = object->worker_tid = -1;
    return -1;
}

static int wait_packet_claim_slot(void)
{
    for (int i = 0;; i++) {
        myos_wait_packet_object_t *object = wait_packet_object_slot(i);
        if (!object && (!wait_packet_object_ensure(i) || !(object = wait_packet_object_slot(i)))) return -1;
        if (__sync_bool_compare_and_swap(&object->used, 0, 1)) return i;
    }
}

static void wait_packet_destroy_object_slot(int slot)
{
    myos_wait_packet_object_t *object;

    if (slot < 0) return;
    object = wait_packet_object_slot(slot);
    if (!object || !object->used) return;

    if (object->number >= 0) myos_wait_packet(MYOS_WAIT_PACKET_CLOSE, object->number, NULL, 0);
    if (object->worker_tid >= 0) {
        myos_event_set(object->shutdown_event_id);
        myos_event_set(object->arm_event_id);
        myos_event_set(object->cancel_event_id);
        if (object->worker_tid > 0) myos_thread_join(object->worker_tid, NULL);
        myos_event_close(object->arm_event_id);
        myos_event_close(object->cancel_event_id);
        myos_event_close(object->idle_event_id);
        myos_event_close(object->shutdown_event_id);
        __sync_fetch_and_sub(&wait_packets_own_way, 1);
    }
    object->name[0] = '\0';
    object->number = object->worker_tid = -1;
    __sync_synchronize();
    object->used = 0;
}

int ntdll_wait_packet_handle_in_range(HANDLE handle)
{
    return get_wait_packet_handle_track(handle) != NULL;
}

int ntdll_wait_packet_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars)
{
    myos_wait_packet_object_t *object = get_wait_packet_object_from_handle(handle, NULL);
    if (!object) return -1;
    return sync_fill_named_object_nt_name(object->name, out, out_chars);
}

int ntdll_wait_packet_get_handle_inherit(HANDLE handle, int *inherit_out)
{
    myos_wait_packet_handle_t *track = get_wait_packet_handle_track(handle);
    if (!track) return -1;
    if (inherit_out) *inherit_out = track->inherit ? 1 : 0;
    return 0;
}

NTSTATUS ntdll_wait_packet_set_handle_inherit(HANDLE handle, int inherit)
{
    myos_wait_packet_handle_t *track = get_wait_packet_handle_track(handle);
    if (!track) return STATUS_INVALID_HANDLE;
    track->inherit = inherit ? 1 : 0;
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_wait_packet_duplicate_handle(HANDLE handle, HANDLE *out_handle)
{
    int object_slot = -1;
    myos_wait_packet_object_t *object = get_wait_packet_object_from_handle(handle, &object_slot);
    myos_wait_packet_handle_t *track = get_wait_packet_handle_track(handle);
    HANDLE duplicate;

    if (!out_handle || !object || !track) return STATUS_INVALID_HANDLE;

    duplicate = allocate_wait_packet_handle(object_slot, track->inherit ? 1 : 0);
    if (duplicate == INVALID_HANDLE_VALUE) return STATUS_INSUFFICIENT_RESOURCES;

    object->refcount++;
    *out_handle = duplicate;
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_wait_packet_close_handle(HANDLE handle)
{
    int object_slot = -1;
    myos_wait_packet_object_t *object = get_wait_packet_object_from_handle(handle, &object_slot);
    int destroy = 0;

    if (!object) return STATUS_INVALID_HANDLE;

    wait_packet_release_handle_slot(handle);
    if (object->refcount > 0) object->refcount--;
    if (object->refcount == 0) destroy = 1;

    if (destroy) wait_packet_destroy_object_slot(object_slot);
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_wait_packet_make_temporary(HANDLE handle)
{
    myos_wait_packet_object_t *object = get_wait_packet_object_from_handle(handle, NULL);

    if (!object) return STATUS_INVALID_HANDLE;
    wait_packet_lock(object);
    object->name[0] = '\0';
    wait_packet_unlock(object);
    return STATUS_SUCCESS;
}

static void timer_lock(myos_timer_object_t *object)
{
    if (!object) return;
    while (__sync_lock_test_and_set(&object->lock, 1))
        myos_task_yield();
}

static void timer_unlock(myos_timer_object_t *object)
{
    if (!object) return;
    __sync_lock_release(&object->lock);
}

static int timer_handle_find(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    size_t capacity = sync_slot_capacity(&myos_timer_handles);

    for (size_t i = 0; i < capacity; ++i)
    {
        myos_timer_handle_t *track = timer_handle_slot((int)i);
        if (track && track->used && track->handle == handle)
            return (int)i;
    }
    return -1;
}

static myos_timer_object_t *get_timer_object_from_handle(HANDLE handle, int *handle_slot_out)
{
    int handle_slot = timer_handle_find(handle);
    int object_slot;

    if (handle_slot_out) *handle_slot_out = handle_slot;
    if (handle_slot < 0) return NULL;

    {
        myos_timer_handle_t *track = timer_handle_slot(handle_slot);
        myos_timer_object_t *object;
        if (!track || !track->used) return NULL;
        object_slot = track->object_slot;
        object = timer_object_slot(object_slot);
        if (object_slot < 0 || !object || !object->used)
            return NULL;
        return object;
    }
}

static int timer_find_object_by_name(const char *name)
{
    if (!name || !name[0]) return -1;

    size_t capacity = sync_slot_capacity(&myos_timer_objects);

    for (size_t i = 0; i < capacity; ++i)
    {
        myos_timer_object_t *object = timer_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (!strcmp(object->name, name)) return (int)i;
    }
    return -1;
}

static void timer_capture_nt_name(const OBJECT_ATTRIBUTES *oa, WCHAR *out, size_t out_chars)
{
    const UNICODE_STRING *us;
    size_t wlen;

    if (!out || !out_chars) return;
    out[0] = 0;

    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer || !oa->ObjectName->Length)
        return;

    us = oa->ObjectName;
    wlen = us->Length / sizeof(WCHAR);
    if (wlen >= out_chars) wlen = out_chars - 1;
    memcpy(out, us->Buffer, wlen * sizeof(WCHAR));
    out[wlen] = 0;
}

static int timer_register_handle(int object_slot, HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    for (int i = 0;; ++i)
    {
        myos_timer_handle_t *track = timer_handle_slot(i);
        if (!track)
        {
            if (!timer_handle_ensure(i)) return -1;
            track = timer_handle_slot(i);
            if (!track) return -1;
        }
        if (track->used) continue;
        track->used = 1;
        track->object_slot = object_slot;
        track->handle = handle;
        return 0;
    }
}

static void timer_unregister_handles_for_object(int object_slot)
{
    size_t capacity = sync_slot_capacity(&myos_timer_handles);

    for (size_t i = 0; i < capacity; ++i)
    {
        myos_timer_handle_t *track = timer_handle_slot((int)i);
        if (!track || !track->used) continue;
        if (track->object_slot != object_slot) continue;
        memset(track, 0, sizeof(*track));
    }
}

static int timer_wait_timeout_ms(uint64_t due_us)
{
    uint64_t now_us = myos_timer_get_monotonic_us();
    uint64_t rem_us;
    uint64_t rem_ms;

    if (due_us <= now_us) return 0;
    rem_us = due_us - now_us;
    rem_ms = rem_us / 1000u;
    if ((rem_us % 1000u) != 0) rem_ms++;
    if (rem_ms > 0x7fffffffULL) rem_ms = 0x7fffffffULL;
    return (int)rem_ms;
}

static void timer_worker_thread(void *arg)
{
    int object_slot = (int)(intptr_t)arg;
    myos_timer_object_t *object;

    if (object_slot < 0)
    {
        myos_thread_exit(0);
        return;
    }

    object = timer_object_slot(object_slot);
    if (!object)
    {
        myos_thread_exit(0);
        return;
    }
    for (;;)
    {
        int wait_handles[2] = { object->arm_wait_handle, object->shutdown_wait_handle };
        int rc = myos_wait_multiple(wait_handles, 2, 0, -1);

        if (rc == 1) break;
        if (rc != 0) continue;
        myos_event_reset(object->arm_event_id);
        /* NtSetTimer signals BOTH cancel and arm.  If the worker was idle here
         * (not in the timed wait below), the cancel event stayed signalled, the
         * first timed wait returned at once as "cancelled", the worker went
         * back to waiting for arm (already consumed) and the timer never fired.
         * Firefox's TimerThread (WaitForMultipleObjects on {waitable timer,
         * wake event}) then only ran when the main thread added a timer, so
         * every setTimeout fired in batches 10-30 s late and worker timers
         * never.  due_us is already updated, so dropping the stale cancel is safe. */
        myos_event_reset(object->cancel_event_id);

        for (;;)
        {
            int timer_wait_handles[2] = { object->cancel_wait_handle, object->shutdown_wait_handle };
            int wait_ms;

            timer_lock(object);
            if (!object->used || !object->armed)
            {
                timer_unlock(object);
                break;
            }
            wait_ms = timer_wait_timeout_ms(object->due_us);
            timer_unlock(object);

            rc = myos_wait_multiple(timer_wait_handles, 2, 0, wait_ms);
            if (rc == 0)
            {
                myos_event_reset(object->cancel_event_id);
                break;
            }
            if (rc == 1) goto done;
            if (rc != -1) break;

            timer_lock(object);
            if (!object->used || !object->armed)
            {
                timer_unlock(object);
                break;
            }
            if (timer_wait_timeout_ms(object->due_us) != 0)
            {
                timer_unlock(object);
                continue;
            }

            object->signaled = 1;
            myos_event_set(object->event_id);

            if (object->period_ms)
            {
                uint64_t now_us = myos_timer_get_monotonic_us();
                uint64_t next_due = object->due_us + (uint64_t)object->period_ms * 1000ULL;
                if (next_due <= now_us)
                    next_due = now_us + (uint64_t)object->period_ms * 1000ULL;
                object->due_us = next_due;
                timer_unlock(object);
                continue;
            }

            object->armed = 0;
            timer_unlock(object);
            break;
        }
    }

done:
    myos_thread_exit(0);
}

static void timer_destroy_object_slot(int object_slot)
{
    myos_timer_object_t *object;
    int exit_code = 0;

    if (object_slot < 0) return;
    object = timer_object_slot(object_slot);
    if (!object || !object->used) return;

    if (object->shutdown_event_id >= 0) myos_event_set(object->shutdown_event_id);
    if (object->cancel_event_id >= 0) myos_event_set(object->cancel_event_id);
    if (object->arm_event_id >= 0) myos_event_set(object->arm_event_id);
    if (object->worker_tid >= 0) myos_thread_join(object->worker_tid, &exit_code);

    timer_unregister_handles_for_object(object_slot);

    if (object->arm_wait_handle >= 0) myos_handle_close(object->arm_wait_handle);
    if (object->cancel_wait_handle >= 0) myos_handle_close(object->cancel_wait_handle);
    if (object->shutdown_wait_handle >= 0) myos_handle_close(object->shutdown_wait_handle);

    if (object->event_id >= 0) myos_event_close(object->event_id);
    if (object->arm_event_id >= 0) myos_event_close(object->arm_event_id);
    if (object->cancel_event_id >= 0) myos_event_close(object->cancel_event_id);
    if (object->shutdown_event_id >= 0) myos_event_close(object->shutdown_event_id);

    memset(object, 0, sizeof(*object));
}

static int timer_create_object_slot(int manual_reset, const char *name,
                                    const OBJECT_ATTRIBUTES *oa)
{
    for (int i = 0;; ++i)
    {
        myos_timer_object_t *object = timer_object_slot(i);

        if (!object)
        {
            if (!timer_object_ensure(i)) return -1;
            object = timer_object_slot(i);
            if (!object) return -1;
        }

        if (object->used) continue;
        memset(object, 0, sizeof(*object));
        object->used = 1;
        object->event_id = -1;
        object->arm_event_id = -1;
        object->cancel_event_id = -1;
        object->shutdown_event_id = -1;
        object->arm_wait_handle = -1;
        object->cancel_wait_handle = -1;
        object->shutdown_wait_handle = -1;
        object->worker_tid = -1;
        object->manual_reset = manual_reset ? 1 : 0;

        object->event_id = myos_event_create(manual_reset ? 1 : 0, 0);
        if (object->event_id < 0) goto fail;
        object->arm_event_id = myos_event_create(1, 0);
        if (object->arm_event_id < 0) goto fail;
        object->cancel_event_id = myos_event_create(1, 0);
        if (object->cancel_event_id < 0) goto fail;
        object->shutdown_event_id = myos_event_create(1, 0);
        if (object->shutdown_event_id < 0) goto fail;

        object->arm_wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, object->arm_event_id);
        if (object->arm_wait_handle < 0) goto fail;
        object->cancel_wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, object->cancel_event_id);
        if (object->cancel_wait_handle < 0) goto fail;
        object->shutdown_wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, object->shutdown_event_id);
        if (object->shutdown_wait_handle < 0) goto fail;

        object->worker_tid = myos_thread_create(timer_worker_thread, (void *)(intptr_t)i, 0);
        if (object->worker_tid < 0) goto fail;

        sync_copy_name(object->name, sizeof(object->name), name ? name : "");
        timer_capture_nt_name(oa, object->nt_name, sizeof(object->nt_name) / sizeof(object->nt_name[0]));
        return i;

fail:
        timer_destroy_object_slot(i);
        return -1;
    }

    return -1;
}

static NTSTATUS timer_open_object_handle(int object_slot, POBJECT_ATTRIBUTES ObjectAttributes,
                                         HANDLE *TimerHandle)
{
    myos_timer_object_t *object;
    int wrapped;

    if (!TimerHandle) return STATUS_INVALID_PARAMETER;
    if (object_slot < 0) return STATUS_INVALID_HANDLE;

    object = timer_object_slot(object_slot);
    if (!object || !object->used) return STATUS_INVALID_HANDLE;

    wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, object->event_id);
    if (wrapped < 0) return STATUS_NO_MEMORY;
    maybe_mark_handle_inheritable(ObjectAttributes, wrapped);

    if (timer_register_handle(object_slot, (HANDLE)(intptr_t)wrapped) < 0)
    {
        myos_handle_close(wrapped);
        return STATUS_NO_MEMORY;
    }

    object->refcount++;
    *TimerHandle = (HANDLE)(intptr_t)wrapped;
    return STATUS_SUCCESS;
}

int ntdll_timer_is_handle(HANDLE handle)
{
    return timer_handle_find(handle) >= 0;
}

int ntdll_timer_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars)
{
    myos_timer_object_t *object = get_timer_object_from_handle(handle, NULL);
    size_t i;

    if (!out || !out_chars) return -1;
    out[0] = 0;
    if (!object) return -1;

    for (i = 0; i + 1 < out_chars && object->nt_name[i]; ++i)
        out[i] = object->nt_name[i];
    out[i] = 0;
    return 0;
}

ULONG ntdll_timer_get_handle_count(HANDLE handle)
{
    myos_timer_object_t *object = get_timer_object_from_handle(handle, NULL);
    if (!object) return 0;
    return (object->refcount > 0) ? (ULONG)object->refcount : 0;
}

NTSTATUS ntdll_timer_make_temporary(HANDLE handle)
{
    myos_timer_object_t *object = get_timer_object_from_handle(handle, NULL);

    if (!object) return STATUS_INVALID_HANDLE;

    timer_lock(object);
    object->name[0] = '\0';
    object->nt_name[0] = 0;
    timer_unlock(object);
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_timer_duplicate_handle(HANDLE handle, HANDLE *out_handle)
{
    myos_timer_object_t *object;
    myos_timer_handle_t *track;
    int handle_slot;
    int dup;

    if (!out_handle) return STATUS_INVALID_PARAMETER;
    object = get_timer_object_from_handle(handle, &handle_slot);
    if (!object) return STATUS_INVALID_HANDLE;
    track = timer_handle_slot(handle_slot);
    if (!track || !track->used) return STATUS_INVALID_HANDLE;

    dup = myos_handle_dup((int)(intptr_t)handle);
    if (dup < 0) return STATUS_INVALID_HANDLE;
    if (timer_register_handle(track->object_slot, (HANDLE)(intptr_t)dup) < 0)
    {
        myos_handle_close(dup);
        return STATUS_NO_MEMORY;
    }

    object->refcount++;
    *out_handle = (HANDLE)(intptr_t)dup;
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_timer_close_handle(HANDLE handle)
{
    myos_timer_object_t *object;
    int handle_slot;
    int object_slot;
    int destroy = 0;
    int raw_handle = (int)(intptr_t)handle;
    myos_timer_handle_t *track;

    object = get_timer_object_from_handle(handle, &handle_slot);
    if (!object || handle_slot < 0) return STATUS_INVALID_HANDLE;

    track = timer_handle_slot(handle_slot);
    if (!track || !track->used) return STATUS_INVALID_HANDLE;
    object_slot = track->object_slot;
    memset(track, 0, sizeof(*track));

    if (object->refcount > 0) object->refcount--;
    if (object->refcount <= 0) destroy = 1;

    if (myos_handle_close(raw_handle) < 0) return STATUS_INVALID_HANDLE;
    if (destroy) timer_destroy_object_slot(object_slot);
    return STATUS_SUCCESS;
}

void ntdll_timer_notify_wait_consumed(HANDLE handle)
{
    myos_timer_object_t *object = get_timer_object_from_handle(handle, NULL);

    if (!object) return;
    if (object->manual_reset) return;

    timer_lock(object);
    object->signaled = 0;
    timer_unlock(object);
}

static NTSTATUS timer_due_time_to_absolute_us(const LARGE_INTEGER *DueTime, uint64_t *due_us_out)
{
    LONGLONG due = DueTime->QuadPart;
    uint64_t now_us = myos_timer_get_monotonic_us();

    if (!due_us_out) return STATUS_INVALID_PARAMETER;
    if (due < 0)
    {
        uint64_t delay_100ns = (uint64_t)(-due);
        uint64_t delay_us = delay_100ns / 10ULL;
        if ((delay_100ns % 10ULL) != 0) delay_us++;
        *due_us_out = now_us + delay_us;
        return STATUS_SUCCESS;
    }

    {
        /* Absolute due time: measure against the wall clock NtQuerySystemTime
         * reports (KUSER_SHARED_DATA.SystemTime, 100ns since 1601). */
        extern NTSTATUS __stdcall NtQuerySystemTime(PLARGE_INTEGER);
        LARGE_INTEGER now;
        now.QuadPart = 0;
        NtQuerySystemTime(&now);
        if (due <= now.QuadPart) *due_us_out = now_us;
        else *due_us_out = now_us + (uint64_t)(due - now.QuadPart) / 10ULL;
    }
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateTimer(HANDLE *TimerHandle, ACCESS_MASK DesiredAccess,
                                 POBJECT_ATTRIBUTES ObjectAttributes, ULONG TimerType)
{
    if (TimerHandle) *TimerHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;
    int object_slot;
    int manual_reset;

    DBG_ENTER("NTDLL", "NtCreateTimer");
    DBG_ARG_HEX("TimerHandle", TimerHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("TimerType", TimerType);
    DBG_END_ARGS();

    if (!TimerHandle) return STATUS_INVALID_PARAMETER;
    if (TimerType != MYOS_NOTIFICATION_TIMER && TimerType != MYOS_SYNCHRONIZATION_TIMER)
        return STATUS_INVALID_PARAMETER;

    manual_reset = (TimerType == MYOS_NOTIFICATION_TIMER) ? 1 : 0;
    status = sync_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (has_name && sync_named_name_conflicts(name, NAMED_OBJ_TIMER))
        return STATUS_OBJECT_TYPE_MISMATCH;

    if (has_name)
    {
        object_slot = timer_find_object_by_name(name);
        if (object_slot >= 0)
        {
            status = timer_open_object_handle(object_slot, ObjectAttributes, TimerHandle);
            return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
        }
    }

    object_slot = timer_create_object_slot(manual_reset, has_name ? name : "", ObjectAttributes);
    if (object_slot < 0) return STATUS_NO_MEMORY;
    return timer_open_object_handle(object_slot, ObjectAttributes, TimerHandle);
}

NTSTATUS __stdcall NtOpenTimer(HANDLE *TimerHandle, ACCESS_MASK DesiredAccess,
                               POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (TimerHandle) *TimerHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;
    int object_slot;

    DBG_ENTER("NTDLL", "NtOpenTimer");
    DBG_ARG_HEX("TimerHandle", TimerHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();

    if (!TimerHandle) return STATUS_INVALID_PARAMETER;

    status = sync_prepare_name(ObjectAttributes, 1, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (sync_named_name_conflicts(name, NAMED_OBJ_TIMER)) return STATUS_OBJECT_TYPE_MISMATCH;

    object_slot = timer_find_object_by_name(name);
    if (object_slot < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    return timer_open_object_handle(object_slot, ObjectAttributes, TimerHandle);
}

NTSTATUS __stdcall NtSetTimer(HANDLE TimerHandle, PLARGE_INTEGER DueTime,
                              PVOID TimerApcRoutine, PVOID TimerContext,
                              UCHAR ResumeTimer, LONG Period, UCHAR *PreviousState)
{
    myos_timer_object_t *object;
    uint64_t due_us = 0;

    DBG_ENTER("NTDLL", "NtSetTimer");
    DBG_ARG_HEX("TimerHandle", TimerHandle);
    DBG_SEP(); DBG_ARG_HEX("DueTime", DueTime);
    DBG_SEP(); DBG_ARG_HEX("TimerApcRoutine", TimerApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("TimerContext", TimerContext);
    DBG_SEP(); DBG_ARG_UINT("ResumeTimer", ResumeTimer);
    DBG_SEP(); DBG_ARG_INT("Period", Period);
    DBG_SEP(); DBG_ARG_HEX("PreviousState", PreviousState);
    DBG_END_ARGS();

    (void)TimerApcRoutine;
    (void)TimerContext;

    object = get_timer_object_from_handle(TimerHandle, NULL);
    if (!object) return STATUS_INVALID_HANDLE;
    if (!DueTime) return STATUS_INVALID_PARAMETER;
    if (Period < 0) return STATUS_INVALID_PARAMETER;

    timer_due_time_to_absolute_us(DueTime, &due_us);

    timer_lock(object);
    if (PreviousState) *PreviousState = object->signaled ? 1 : 0;
    object->due_us = due_us;
    object->period_ms = (ULONG)Period;
    object->armed = 1;
    object->signaled = 0;
    timer_unlock(object);

    myos_event_reset(object->event_id);
    myos_event_set(object->cancel_event_id);
    myos_event_set(object->arm_event_id);
    return ResumeTimer ? STATUS_TIMER_RESUME_IGNORED : STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCancelTimer(HANDLE TimerHandle, UCHAR *CurrentState)
{
    myos_timer_object_t *object;

    DBG_ENTER("NTDLL", "NtCancelTimer");
    DBG_ARG_HEX("TimerHandle", TimerHandle);
    DBG_SEP(); DBG_ARG_HEX("CurrentState", CurrentState);
    DBG_END_ARGS();

    object = get_timer_object_from_handle(TimerHandle, NULL);
    if (!object) return STATUS_INVALID_HANDLE;

    timer_lock(object);
    if (CurrentState) *CurrentState = object->signaled ? 1 : 0;
    object->armed = 0;
    timer_unlock(object);

    myos_event_set(object->cancel_event_id);
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtQueryTimer(HANDLE h, ULONG cls, PVOID buf, ULONG len, ULONG *rlen)
{
    myos_timer_object_t *object;
    TIMER_BASIC_INFORMATION_NPF *info = (TIMER_BASIC_INFORMATION_NPF *)buf;
    uint64_t now_us = myos_timer_get_monotonic_us();

    DBG_ENTER("NTDLL", "NtQueryTimer");
    DBG_ARG_HEX("h", h);
    DBG_SEP(); DBG_ARG_UINT("cls", cls);
    DBG_SEP(); DBG_ARG_HEX("buf", buf);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("rlen", rlen);
    DBG_END_ARGS();

    object = get_timer_object_from_handle(h, NULL);
    if (!object) return STATUS_INVALID_HANDLE;
    if (cls != MYOS_TIMER_BASIC_INFORMATION_CLASS)
    {
        if (rlen) *rlen = 0;
        return STATUS_INVALID_INFO_CLASS;
    }
    if (!info) return STATUS_INVALID_PARAMETER;
    if (len < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;

    timer_lock(object);
    info->TimerState = object->signaled ? 1 : 0;
    if (object->armed && object->due_us > now_us)
        info->RemainingTime.QuadPart = (LONGLONG)((object->due_us - now_us) * 10ULL);
    else
        info->RemainingTime.QuadPart = 0;
    timer_unlock(object);

    if (rlen) *rlen = sizeof(*info);
    return STATUS_SUCCESS;
}

static int sync_named_name_conflicts(const char *name, int expected_type)
{
    if (!name || !name[0]) return 0;

    for (size_t i = 0; i < sync_slot_capacity(&sync_named_handles); ++i)
    {
        sync_named_handle_track_t *track = sync_named_handle_slot((int)i);
        if (!track || !track->used || !track->refs) continue;
        if (!sync_same_name(track->name, name)) continue;
        if (track->type != expected_type) return 1;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_keyed_event_objects); ++i)
    {
        myos_keyed_event_object_t *object = keyed_event_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (sync_same_name(object->name, name))
            return expected_type != NAMED_OBJ_KEYEDEVENT;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_iocp_objects); ++i)
    {
        myos_iocp_object_t *object = iocp_object_slot((int)i);
        if (!object || !object->used || !object->object_name[0]) continue;
        if (sync_same_name(object->object_name, name))
            return expected_type != NAMED_OBJ_IOCP;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_wait_packet_objects); ++i)
    {
        myos_wait_packet_object_t *object = wait_packet_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (sync_same_name(object->name, name))
            return expected_type != NAMED_OBJ_WAIT_PACKET;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_timer_objects); ++i)
    {
        myos_timer_object_t *object = timer_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (sync_same_name(object->name, name))
            return expected_type != NAMED_OBJ_TIMER;
    }

    return 0;
}

static const char *sync_named_object_type_name(int type)
{
    switch (type)
    {
    case NAMED_OBJ_EVENT: return "Event";
    case NAMED_OBJ_MUTEX: return "Mutant";
    case NAMED_OBJ_SEM: return "Semaphore";
    case NAMED_OBJ_KEYEDEVENT: return "KeyedEvent";
    case NAMED_OBJ_IOCP: return "IoCompletion";
    case NAMED_OBJ_WAIT_PACKET: return "WaitCompletionPacket";
    case NAMED_OBJ_TIMER: return "Timer";
    default: return NULL;
    }
}

static int sync_named_object_matches_dir(const char *dir_name)
{
    return dir_name &&
           (sync_ascii_ieq(dir_name, "\\BaseNamedObjects") ||
            sync_ascii_ieq(dir_name, "BaseNamedObjects"));
}

static int sync_named_handle_seen_before(int limit, const char *name, int type)
{
    for (int i = 0; i < limit; ++i)
    {
        sync_named_handle_track_t *track = sync_named_handle_slot(i);

        if (!track || !track->used || !track->refs || !track->name[0]) continue;
        if (track->type != type) continue;
        if (sync_same_name(track->name, name)) return 1;
    }
    return 0;
}

static int sync_named_object_take(const char *name, int type, unsigned int wanted_index,
                                  unsigned int *seen, const char **name_out, const char **type_out)
{
    const char *type_name;

    if (!name || !name[0] || !seen) return 0;
    type_name = sync_named_object_type_name(type);
    if (!type_name) return 0;
    if ((*seen)++ != wanted_index) return 0;
    if (name_out) *name_out = name;
    if (type_out) *type_out = type_name;
    return 1;
}

int ntdll_sync_nth_named_object(const char *dir_name, unsigned int wanted_index,
                                const char **name_out, const char **type_out)
{
    unsigned int seen = 0;

    if (name_out) *name_out = NULL;
    if (type_out) *type_out = NULL;
    if (!sync_named_object_matches_dir(dir_name)) return 0;

    for (size_t i = 0; i < sync_slot_capacity(&sync_named_handles); ++i)
    {
        sync_named_handle_track_t *track = sync_named_handle_slot((int)i);

        if (!track || !track->used || !track->refs || !track->name[0]) continue;
        if (sync_named_handle_seen_before((int)i, track->name, track->type)) continue;
        if (sync_named_object_take(track->name, track->type, wanted_index, &seen, name_out, type_out))
            return 1;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_keyed_event_objects); ++i)
    {
        myos_keyed_event_object_t *object = keyed_event_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (sync_named_object_take(object->name, NAMED_OBJ_KEYEDEVENT,
                                   wanted_index, &seen, name_out, type_out))
            return 1;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_iocp_objects); ++i)
    {
        myos_iocp_object_t *object = iocp_object_slot((int)i);
        if (!object || !object->used || !object->object_name[0]) continue;
        if (sync_named_object_take(object->object_name, NAMED_OBJ_IOCP,
                                   wanted_index, &seen, name_out, type_out))
            return 1;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_wait_packet_objects); ++i)
    {
        myos_wait_packet_object_t *object = wait_packet_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (sync_named_object_take(object->name, NAMED_OBJ_WAIT_PACKET,
                                   wanted_index, &seen, name_out, type_out))
            return 1;
    }

    for (size_t i = 0; i < sync_slot_capacity(&myos_timer_objects); ++i)
    {
        myos_timer_object_t *object = timer_object_slot((int)i);
        if (!object || !object->used || !object->name[0]) continue;
        if (sync_named_object_take(object->name, NAMED_OBJ_TIMER,
                                   wanted_index, &seen, name_out, type_out))
            return 1;
    }

    return 0;
}

int ntdll_sync_close_named_handle(HANDLE handle)
{
    sync_named_handle_track_t *track;
    char name[sizeof(track->name)];
    int type;

    if (!sync_named_handle_find(handle)) return 0;      /* most handles have no name */
    sync_named_lock_take();
    track = sync_named_handle_find(handle);
    if (!track) { sync_named_lock_drop(); return 0; }
    memcpy(name, track->name, sizeof(name));
    name[sizeof(name) - 1] = 0;
    type = track->type;
    if (track->refs > 0) track->refs--;
    if (track->refs <= 0) memset(track, 0, sizeof(*track));
    sync_named_lock_drop();
    if (name[0] && (type == NAMED_OBJ_EVENT || type == NAMED_OBJ_MUTEX || type == NAMED_OBJ_SEM))
        myos_named_obj_release(name, type);
    return 1;
}

int ntdll_sync_duplicate_named_handle(HANDLE source, HANDLE target)
{
    sync_named_handle_track_t *track = sync_named_handle_find(source);

    if (!track) return 0;

    if (track->name[0] &&
        (track->type == NAMED_OBJ_EVENT || track->type == NAMED_OBJ_MUTEX || track->type == NAMED_OBJ_SEM) &&
        myos_named_obj_open(track->name, track->type) < 0)
        return -1;

    sync_named_handle_register(target, track->type, track->name);
    return 1;
}

int ntdll_sync_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars)
{
    static const WCHAR prefix[] = L"\\BaseNamedObjects\\";
    sync_named_handle_track_t *track = sync_named_handle_find(handle);
    size_t pos = 0;

    if (!out || !out_chars) return -1;
    out[0] = 0;
    if (!track || !track->name[0]) return -1;

    while (prefix[pos] && pos + 1 < out_chars)
    {
        out[pos] = prefix[pos];
        ++pos;
    }

    for (size_t i = 0; track->name[i] && pos + 1 < out_chars; ++i, ++pos)
        out[pos] = (WCHAR)(unsigned char)track->name[i];
    out[pos] = 0;
    return 0;
}

NTSTATUS ntdll_sync_make_temporary(HANDLE handle)
{
    sync_named_handle_track_t *track = sync_named_handle_find(handle);

    if (track && track->name[0] &&
        (track->type == NAMED_OBJ_EVENT || track->type == NAMED_OBJ_MUTEX || track->type == NAMED_OBJ_SEM))
    {
        char detached_name[260];
        int detached_type = track->type;

        sync_copy_name(detached_name, sizeof(detached_name), track->name);
        for (;;)
        {
            int prev = myos_named_obj_release(detached_name, detached_type);
            if (prev <= 1) break;
        }

        for (size_t i = 0; i < sync_slot_capacity(&sync_named_handles); ++i)
        {
            sync_named_handle_track_t *other = sync_named_handle_slot((int)i);
            if (!other || !other->used || !other->refs) continue;
            if (other->type != detached_type) continue;
            if (!sync_same_name(other->name, detached_name)) continue;
            other->name[0] = '\0';
        }
        return STATUS_SUCCESS;
    }

    if (is_srv_handle(handle))
        return (ntdll_win32srv_handle_get_inherit(handle, NULL) < 0) ? STATUS_INVALID_HANDLE : STATUS_SUCCESS;

    switch (myos_handle_get_type((int)(intptr_t)handle))
    {
    case MYOS_HANDLE_TYPE_EVENT:
    case MYOS_HANDLE_TYPE_MUTEX:
    case MYOS_HANDLE_TYPE_SEM:
        return STATUS_SUCCESS;
    default:
        break;
    }

    return STATUS_INVALID_HANDLE;
}

/* Convert an NT timeout to a relative 100ns delay. Positive values are
 * absolute system times (win32u's wait_message converts every timeout into
 * one); they are measured against NtQuerySystemTime, which reads the same
 * wall clock. Returns 0 for infinite (NULL / TIMEOUT_INFINITE). */
static int ntdll_timeout_to_relative_100ns(PLARGE_INTEGER Timeout, uint64_t *rel_100ns)
{
    extern NTSTATUS __stdcall NtQuerySystemTime(PLARGE_INTEGER);
    *rel_100ns = 0;
    if (!Timeout || Timeout->QuadPart == 0x7fffffffffffffffLL) return 0;
    if (Timeout->QuadPart < 0) {
        *rel_100ns = (Timeout->QuadPart == (-0x7fffffffffffffffLL - 1))
                   ? (uint64_t)0x7fffffffffffffffULL : (uint64_t)(-Timeout->QuadPart);
        return 1;
    }
    if (Timeout->QuadPart == 0) return 1;
    {
        LARGE_INTEGER now;
        now.QuadPart = 0;
        NtQuerySystemTime(&now);
        if (Timeout->QuadPart > now.QuadPart)
            *rel_100ns = (uint64_t)(Timeout->QuadPart - now.QuadPart);
        return 1;
    }
}

static void decode_wait_timeout(PLARGE_INTEGER Timeout, int *wait_ms, int32_t *srv_timeout_ms)
{
    uint64_t rel_100ns = 0;
    uint64_t m;

    if (wait_ms) *wait_ms = -1;
    if (srv_timeout_ms) *srv_timeout_ms = -1;
    if (!ntdll_timeout_to_relative_100ns(Timeout, &rel_100ns)) return;

    m = rel_100ns / 10000ULL;
    if (m > 0x7ffffffeULL) return; /* effectively infinite */
    if (wait_ms) *wait_ms = (int)m;
    if (srv_timeout_ms) *srv_timeout_ms = (int32_t)m;
}

static void describe_wait_handle(HANDLE handle, int *type, int *id)
{
    int h = (int)(intptr_t)handle;

    if (type) *type = 0;
    if (id) *id = h;
    if (!handle || is_srv_handle(handle) || h <= 0) return;

    if (type) *type = myos_handle_get_type(h);
    if (id && type && *type > 0) *id = myos_handle_get_id(h);
}

static void log_mutex_probe(const char *phase, HANDLE handle, int mutex_id,
                            int wait_ms, NTSTATUS status, unsigned int initial_owner,
                            const char *name, void *caller)
{
#if MYOS_WINE_SLOW_WAIT_DEBUG
    static volatile unsigned long mutex_log_count;
    unsigned long n;
    int h_type = 0;
    int h_id = -1;
    int mid = mutex_id;
    char line[520];

    if (handle && !is_srv_handle(handle))
        describe_wait_handle(handle, &h_type, &h_id);
    if (mid < 0) mid = h_id;
    if (h_type > 0 && h_type != MYOS_HANDLE_TYPE_MUTEX && mutex_id < 0)
        return;
    if (mid > 8 && (!name || !name[0]))
        return;

    n = __sync_add_and_fetch(&mutex_log_count, 1);
    if (n > 512) return;

    snprintf(line, sizeof(line),
             "[MUTEX-PROBE] %s pid=%u tid=%u h=%p type=%d id=%d mid=%d "
             "wait_ms=%d status=0x%lx initial=%u caller=%p name='%s'\n",
             phase ? phase : "?",
             (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             handle, h_type, h_id, mid, wait_ms, (unsigned long)status,
             initial_owner, caller, name ? name : "");
    myos_wine_debug_print(line);
#else
    (void)phase;
    (void)handle;
    (void)mutex_id;
    (void)wait_ms;
    (void)status;
    (void)initial_owner;
    (void)name;
    (void)caller;
#endif
}

static void log_slow_wait(const char *name, ULONG count, int wait_ms,
                          NTSTATUS status, uint64_t start_us,
                          UCHAR alertable, ULONG wait_type,
                          HANDLE handle0, HANDLE handle1, void *caller)
{
#if MYOS_WINE_SLOW_WAIT_DEBUG
    uint64_t now_us = myos_timer_get_monotonic_us();
    uint64_t dt_us = now_us - start_us;
    char line[360];
    int h0_type, h0_id, h1_type, h1_id;
    uint32_t h0_srv = is_srv_handle(handle0) ? srv_from_handle(handle0) : 0;
    uint32_t h1_srv = is_srv_handle(handle1) ? srv_from_handle(handle1) : 0;

    if (dt_us < MYOS_WINE_SLOW_WAIT_US) return;
    if (status == STATUS_TIMEOUT && wait_ms >= 0 && dt_us < MYOS_WINE_SLOW_TIMEOUT_US)
        return;
    if (wait_ms < 0 && status >= 0 && (ULONG)status < count)
        return;
    describe_wait_handle(handle0, &h0_type, &h0_id);
    describe_wait_handle(handle1, &h1_type, &h1_id);
    snprintf(line, sizeof(line),
             "[NTDLL-WAIT-SLOW] %s count=%lu wait_ms=%d status=0x%lx dt=%llu.%03llu "
             "pid=%u tid=%u alert=%u type=%lu h0=%p(%d/%d srv=%x) h1=%p(%d/%d srv=%x) caller=%p\n",
             name, (unsigned long)count, wait_ms, status,
             dt_us / 1000000ULL, (dt_us / 1000ULL) % 1000ULL,
             (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             (unsigned)alertable, (unsigned long)wait_type,
             handle0, h0_type, h0_id, h0_srv, handle1, h1_type, h1_id,
             h1_srv, caller);
    myos_wine_debug_print(line);
#else
    (void)name;
    (void)count;
    (void)wait_ms;
    (void)status;
    (void)start_us;
    (void)alertable;
    (void)wait_type;
    (void)handle0;
    (void)handle1;
    (void)caller;
#endif
}

static void describe_wait_handle_for_log(HANDLE handle, int *type, int *id, uint32_t *srv)
{
    if (srv) *srv = is_srv_handle(handle) ? srv_from_handle(handle) : 0;
    describe_wait_handle(handle, type, id);
}

static void log_blocking_wait_begin_ex(const char *name, ULONG count, int wait_ms,
                                       UCHAR alertable, ULONG wait_type,
                                       const HANDLE *handles, void *caller)
{
#if MYOS_WINE_SLOW_WAIT_DEBUG && MYOS_WINE_WAIT_BEGIN_DEBUG
    static volatile unsigned long begin_log_count;
    unsigned long n;
    char line[760];
    HANDLE h0 = (handles && count > 0) ? handles[0] : NULL;
    HANDLE h1 = (handles && count > 1) ? handles[1] : NULL;
    HANDLE h2 = (handles && count > 2) ? handles[2] : NULL;
    HANDLE h3 = (handles && count > 3) ? handles[3] : NULL;
    HANDLE h4 = (handles && count > 4) ? handles[4] : NULL;
    int h0_type, h0_id, h1_type, h1_id, h2_type, h2_id, h3_type, h3_id, h4_type, h4_id;
    uint32_t h0_srv, h1_srv, h2_srv, h3_srv, h4_srv;

    if (wait_ms >= 0) return;
    n = __sync_add_and_fetch(&begin_log_count, 1);
    if (n > 256) return;

    describe_wait_handle_for_log(h0, &h0_type, &h0_id, &h0_srv);
    describe_wait_handle_for_log(h1, &h1_type, &h1_id, &h1_srv);
    describe_wait_handle_for_log(h2, &h2_type, &h2_id, &h2_srv);
    describe_wait_handle_for_log(h3, &h3_type, &h3_id, &h3_srv);
    describe_wait_handle_for_log(h4, &h4_type, &h4_id, &h4_srv);
    snprintf(line, sizeof(line),
             "[NTDLL-WAIT-BEGIN] %s count=%lu wait_ms=%d pid=%u tid=%u "
             "alert=%u type=%lu h0=%p(%d/%d srv=%x) h1=%p(%d/%d srv=%x) "
             "h2=%p(%d/%d srv=%x) h3=%p(%d/%d srv=%x) h4=%p(%d/%d srv=%x) "
             "caller=%p\n",
             name, (unsigned long)count, wait_ms,
             (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             (unsigned)alertable, (unsigned long)wait_type,
             h0, h0_type, h0_id, h0_srv, h1, h1_type, h1_id, h1_srv,
             h2, h2_type, h2_id, h2_srv, h3, h3_type, h3_id, h3_srv,
             h4, h4_type, h4_id, h4_srv, caller);
    myos_wine_debug_print(line);
#else
    (void)name;
    (void)count;
    (void)wait_ms;
    (void)alertable;
    (void)wait_type;
    (void)handles;
    (void)caller;
#endif
}

static void log_blocking_wait_begin(const char *name, ULONG count, int wait_ms,
                                    UCHAR alertable, ULONG wait_type,
                                    HANDLE handle0, HANDLE handle1, void *caller)
{
    HANDLE handles[2];
    handles[0] = handle0;
    handles[1] = handle1;
    log_blocking_wait_begin_ex(name, count, wait_ms, alertable, wait_type,
                               handles, caller);
}

static void log_wait_probe(const char *name, ULONG count, int wait_ms,
                           NTSTATUS status, HANDLE handle0, HANDLE handle1,
                           void *caller0)
{
#if MYOS_WINE_SLOW_WAIT_DEBUG && MYOS_WINE_WAIT_PROBE_DEBUG
    static volatile unsigned long probe_log_count;
    unsigned long n;
    int h0_type, h0_id, h1_type, h1_id;
    char line[420];

    if (myos_get_pid() != myos_thread_self())
        return;
    if (wait_ms >= 0)
        return;
    if (count < 2 && handle0 != (HANDLE)(intptr_t)0x10 && !is_srv_handle(handle0))
        return;

    n = __sync_add_and_fetch(&probe_log_count, 1);
    if (n > 192) return;

    describe_wait_handle(handle0, &h0_type, &h0_id);
    describe_wait_handle(handle1, &h1_type, &h1_id);
    snprintf(line, sizeof(line),
             "[WAIT-PROBE] %s count=%lu wait_ms=%d status=0x%lx pid=%u tid=%u "
             "h0=%p(%d/%d) h1=%p(%d/%d) caller=%p\n",
             name, (unsigned long)count, wait_ms, status,
             (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             handle0, h0_type, h0_id, handle1, h1_type, h1_id,
             caller0);
    myos_wine_debug_print(line);
#else
    (void)name;
    (void)count;
    (void)wait_ms;
    (void)status;
    (void)handle0;
    (void)handle1;
    (void)caller0;
#endif
}

static int poll_server_wait_reply_with_grace(uint32_t req_id, int reply_wait, int *out_status)
{
    int rc = win32srv_wait_async_poll(req_id, out_status);
    if (rc != 0) return rc;
    if (reply_wait >= 0 && myos_wait_single(reply_wait, MYOS_WSR_TIMEOUT_REPLY_GRACE_MS) == 0)
        return win32srv_wait_async_poll(req_id, out_status);
    return 0;
}

static int timeout_deadline_us(PLARGE_INTEGER Timeout, uint64_t *deadline_us)
{
    uint64_t rel_100ns = 0;

    if (deadline_us) *deadline_us = 0;
    if (!ntdll_timeout_to_relative_100ns(Timeout, &rel_100ns)) return 0;
    if (rel_100ns / 10000ULL > 0x7ffffffeULL) return 0; /* effectively infinite */

    if (deadline_us) {
        uint64_t rel_us = (rel_100ns + 9u) / 10u;
        *deadline_us = myos_timer_get_monotonic_us() + rel_us;
    }
    return 1;
}

static int deadline_remaining_ms(uint64_t deadline_us)
{
    uint64_t now_us = myos_timer_get_monotonic_us();
    if (now_us >= deadline_us) return 0;

    {
        uint64_t rem_us = deadline_us - now_us;
        uint64_t rem_ms = rem_us / 1000u;
        if ((rem_us % 1000u) != 0) rem_ms++;
        if (rem_ms > 0x7fffffffULL) rem_ms = 0x7fffffffULL;
        return (int)rem_ms;
    }
}

static NTSTATUS wait_wineserver_raw_single(HANDLE Handle, UCHAR Alertable, int wait_ms)
{
    unsigned int server_handle = (unsigned int)(uintptr_t)Handle;
    uint64_t deadline_us = 0;

    if (wait_ms > 0)
        deadline_us = myos_timer_get_monotonic_us() + (uint64_t)wait_ms * 1000ULL;

    for (;;) {
        int signaled = -1;
        unsigned int status;

        {
            NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
            if (apc != (NTSTATUS)0x7fffffff) return apc;
        }

        status = myos_wineserver_transport_wait(&server_handle, 1, 0,
                                                Alertable ? 1 : 0,
                                                0, &signaled);
        if (status == STATUS_SUCCESS)
            return STATUS_SUCCESS;
        if (status != STATUS_TIMEOUT)
            return (NTSTATUS)status;
        if (wait_ms == 0)
            return STATUS_TIMEOUT;
        if (wait_ms > 0 && myos_timer_get_monotonic_us() >= deadline_us)
            return STATUS_TIMEOUT;

        myos_task_sleep(1);
    }
}

static NTSTATUS wait_wineserver_raw_multiple_polling(uint32_t *handles,
                                                     int count,
                                                     int wait_all,
                                                     UCHAR Alertable,
                                                     int wait_ms,
                                                     int *out_signaled)
{
    uint64_t deadline_us = 0;

    if (out_signaled) *out_signaled = -1;
    if (!handles || count <= 0) return STATUS_INVALID_PARAMETER;
    if (wait_ms > 0)
        deadline_us = myos_timer_get_monotonic_us() + (uint64_t)wait_ms * 1000ULL;

    for (;;) {
        int signaled = -1;
        unsigned int status;

        {
            NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
            if (apc != (NTSTATUS)0x7fffffff) return apc;
        }

        status = myos_wineserver_transport_wait(handles, (unsigned int)count,
                                                wait_all ? 1 : 0,
                                                Alertable ? 1 : 0,
                                                0, &signaled);
        if (status == STATUS_SUCCESS) {
            if (out_signaled) *out_signaled = signaled;
            return STATUS_SUCCESS;
        }
        if (status != STATUS_TIMEOUT)
            return (NTSTATUS)status;
        if (wait_ms == 0)
            return STATUS_TIMEOUT;
        if (wait_ms > 0 && myos_timer_get_monotonic_us() >= deadline_us)
            return STATUS_TIMEOUT;

        myos_task_sleep(1);
    }
}

static NTSTATUS wait_single_mapped_handle(HANDLE Handle, UCHAR Alertable, PLARGE_INTEGER Timeout)
{
    int wait_ms = -1;
    int32_t srv_timeout_ms = -1;
    uint64_t deadline_us = 0;
    int has_deadline = timeout_deadline_us(Timeout, &deadline_us);

    decode_wait_timeout(Timeout, &wait_ms, &srv_timeout_ms);

    if (!Handle) return STATUS_INVALID_HANDLE;

    {
        NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
        if (apc != (NTSTATUS)0x7fffffff) return apc;
    }

    if (is_wineserver_raw_handle(Handle))
        return wait_wineserver_raw_single(Handle, Alertable, wait_ms);

    if (is_srv_handle(Handle)) {
        uint32_t sh = srv_from_handle(Handle);

        if (!Alertable) {
            int rc = win32srv_wait(1, &sh, 0, srv_timeout_ms);
            if (rc >= 0)                   return STATUS_SUCCESS;
            if (rc == WSR_WAIT_TIMEOUT_RC) return STATUS_TIMEOUT;
            return STATUS_UNSUCCESSFUL;
        }

        {
            uint32_t req_id = 0;
            int reply_wait = -1;
            int apc_wait = ntdll_myos_get_apc_wait_handle();

            if (apc_wait < 0) return STATUS_UNSUCCESSFUL;
            if (win32srv_wait_async_begin(1, &sh, 0, srv_timeout_ms, &req_id) < 0)
                return STATUS_UNSUCCESSFUL;

            reply_wait = win32srv_get_reply_wait_handle();
            if (reply_wait < 0) {
                win32srv_wait_async_cancel(req_id);
                return STATUS_UNSUCCESSFUL;
            }

            for (;;) {
                int status = 0;
                int current_wait_ms = has_deadline ? deadline_remaining_ms(deadline_us) : wait_ms;
                int wait_handles[2] = { reply_wait, apc_wait };
                int rc;

                {
                    NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
                    if (apc != (NTSTATUS)0x7fffffff) {
                        win32srv_wait_async_cancel(req_id);
                        return apc;
                    }
                }

                rc = myos_wait_multiple(wait_handles, 2, 0, current_wait_ms);
                if (rc == 0) {
                    rc = win32srv_wait_async_poll(req_id, &status);
                    if (rc < 0) {
                        win32srv_wait_async_cancel(req_id);
                        return STATUS_UNSUCCESSFUL;
                    }
                    if (rc == 0) continue;
                    if (status == (int)WSR_STATUS_TIMEOUT) return STATUS_TIMEOUT;
                    if (status == (int)WSR_STATUS_FAILED || status == (int)WSR_STATUS_INVALID)
                        return STATUS_UNSUCCESSFUL;
                    return STATUS_SUCCESS;
                }
                if (rc == 1) {
                    win32srv_wait_async_cancel(req_id);
                    ntdll_myos_deliver_pending_apcs();
                    return STATUS_USER_APC;
                }
                if (rc == -1) {
                    win32srv_wait_async_cancel(req_id);
                    return STATUS_TIMEOUT;
                }

                win32srv_wait_async_cancel(req_id);
                return STATUS_UNSUCCESSFUL;
            }
        }
    }

    {
        int tid = 0;
        int local_handle = -1;
        int close_local_handle = 0;
        int rc;

        if (ntdll_myos_resolve_thread_handle(Handle, &tid)) {
            local_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, tid);
            if (local_handle < 0) return STATUS_UNSUCCESSFUL;
            close_local_handle = 1;
        } else {
            local_handle = (int)(intptr_t)Handle;
        }

        if (!Alertable) {
            rc = myos_wait_single(local_handle, wait_ms);
            if (close_local_handle) myos_handle_close(local_handle);
            if (rc == 0) {
                ntdll_timer_notify_wait_consumed(Handle);
                return STATUS_SUCCESS;
            }
            if (rc == MYOS_WAIT_LEFT) return STATUS_ABANDONED_WAIT_0;
            if (rc == -1) return STATUS_TIMEOUT;
            return STATUS_UNSUCCESSFUL;
        }

        {
            int apc_wait = ntdll_myos_get_apc_wait_handle();
            int wait_handles[2];

            if (apc_wait < 0) {
                if (close_local_handle) myos_handle_close(local_handle);
                return STATUS_UNSUCCESSFUL;
            }

            wait_handles[0] = local_handle;
            wait_handles[1] = apc_wait;
            rc = myos_wait_multiple(wait_handles, 2, 0, wait_ms);
            if (close_local_handle) myos_handle_close(local_handle);

            if (rc == 0) {
                ntdll_timer_notify_wait_consumed(Handle);
                return STATUS_SUCCESS;
            }
            if (rc == MYOS_WAIT_LEFT) return STATUS_ABANDONED_WAIT_0;
            if (rc == 1) {
                ntdll_myos_deliver_pending_apcs();
                return STATUS_USER_APC;
            }
            if (rc == -1) return STATUS_TIMEOUT;
            return STATUS_UNSUCCESSFUL;
        }
    }
}

static void close_owned_wait_handles(int *handles, unsigned char *owned, int count)
{
    for (int i = 0; i < count; i++) {
        if (owned[i] && handles[i] >= 0) myos_handle_close(handles[i]);
    }
}

static void rollback_local_waitall_acquired(int *handles, unsigned char *acquired, int count)
{
    for (int i = 0; i < count; i++) {
        int id;

        if (!acquired[i] || handles[i] < 0) continue;

        id = myos_handle_get_id(handles[i]);
        switch (myos_handle_get_type(handles[i])) {
        case MYOS_HANDLE_TYPE_EVENT:
            if (id >= 0) myos_event_set(id);
            break;
        case MYOS_HANDLE_TYPE_MUTEX:
            if (id >= 0) myos_mutex_unlock(id);
            break;
        case MYOS_HANDLE_TYPE_SEM:
            if (id >= 0) myos_sem_post(id);
            break;
        default:
            break;
        }
        acquired[i] = 0;
    }
}

static int try_mixed_waitany_immediate(ULONG Count, HANDLE *Handles,
                                       int *local_handles,
                                       int *local_orig_index,
                                       int local_count,
                                       uint32_t *wine_handles,
                                       int *wine_orig_index,
                                       int wine_count,
                                       UCHAR Alertable,
                                       NTSTATUS *out_status)
{
    for (ULONG i = 0; i < Count; i++) {
        if (is_srv_handle(Handles[i])) {
            uint32_t server_handle = srv_from_handle(Handles[i]);
            int rc = win32srv_wait(1, &server_handle, 0, 0);

            if (rc >= 0) {
                if (out_status) *out_status = STATUS_SUCCESS + i;
                return 1;
            }
            if (rc == WSR_WAIT_TIMEOUT_RC)
                continue;
            if (out_status) *out_status = STATUS_UNSUCCESSFUL;
            return -1;
        }

        for (int j = 0; j < wine_count; j++) {
            unsigned int status;
            int signaled = -1;

            if (wine_orig_index[j] != (int)i)
                continue;

            status = myos_wineserver_transport_wait(&wine_handles[j], 1, 0,
                                                    Alertable ? 1 : 0,
                                                    0, &signaled);
            if (status == STATUS_SUCCESS) {
                if (out_status) *out_status = STATUS_SUCCESS + i;
                return 1;
            }
            if (status == STATUS_TIMEOUT)
                break;
            if (out_status) *out_status = (NTSTATUS)status;
            return -1;
        }

        for (int j = 0; j < local_count; j++) {
            int rc;

            if (local_orig_index[j] != (int)i)
                continue;
            rc = myos_wait_single(local_handles[j], 0);
            if (rc == 0 || rc == MYOS_WAIT_LEFT) {
                ntdll_timer_notify_wait_consumed(Handles[i]);
                if (out_status) *out_status = STATUS_SUCCESS + rc + i;      /* STATUS_ABANDONED_WAIT_0 = 0x80 = MYOS_WAIT_LEFT */
                return 1;
            }
            if (rc == -1)
                break;
            if (out_status) *out_status = STATUS_UNSUCCESSFUL;
            return -1;
        }
    }

    return 0;
}

static NTSTATUS wait_any_with_wineserver_raw_handles(ULONG Count,
                                                     HANDLE *Handles,
                                                     UCHAR Alertable,
                                                     PLARGE_INTEGER Timeout,
                                                     int *local_handles,
                                                     int *local_orig_index,
                                                     int local_count,
                                                     uint32_t *wine_handles,
                                                     int *wine_orig_index,
                                                     int wine_count)
{
    uint64_t deadline_us = 0;
    int has_deadline = timeout_deadline_us(Timeout, &deadline_us);

    for (;;) {
        NTSTATUS ret = STATUS_UNSUCCESSFUL;
        int immediate;
        {
            NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
            if (apc != (NTSTATUS)0x7fffffff) return apc;
        }

        immediate = try_mixed_waitany_immediate(Count, Handles,
                                                local_handles,
                                                local_orig_index,
                                                local_count,
                                                wine_handles,
                                                wine_orig_index,
                                                wine_count,
                                                Alertable,
                                                &ret);
        if (immediate != 0)
            return ret;

        if (Timeout && Timeout->QuadPart == 0)
            return STATUS_TIMEOUT;

        if (has_deadline) {
            if (deadline_remaining_ms(deadline_us) <= 0)
                return STATUS_TIMEOUT;
        }

        myos_task_sleep(1);
    }
}

static int try_lower_local_waitany_after_server(ULONG Count, HANDLE *Handles,
                                                int *local_handles,
                                                int *local_orig_index,
                                                int local_count,
                                                int server_orig_index,
                                                NTSTATUS *out_status)
{
    int wait_handles[64];
    int wait_orig[64];
    int wait_count = 0;
    int rc;

    if (server_orig_index <= 0)
        return 0;

    for (ULONG i = 0; i < Count && (int)i < server_orig_index; i++) {
        for (int j = 0; j < local_count; j++) {
            if (local_orig_index[j] != (int)i)
                continue;
            wait_handles[wait_count] = local_handles[j];
            wait_orig[wait_count] = (int)i;
            wait_count++;
            break;
        }
    }

    if (!wait_count)
        return 0;

    rc = myos_wait_multiple(wait_handles, wait_count, 0,
                            MYOS_MIXED_WAITANY_LOCAL_GRACE_MS);
    if (rc >= 0 && (rc & ~MYOS_WAIT_LEFT) < wait_count) {
        int which = wait_orig[rc & ~MYOS_WAIT_LEFT];
        ntdll_timer_notify_wait_consumed(Handles[which]);
        if (out_status) *out_status = STATUS_SUCCESS + (rc & MYOS_WAIT_LEFT) + which;
        return 1;
    }
    if (rc == -1)
        return 0;

    if (out_status) *out_status = STATUS_UNSUCCESSFUL;
    return -1;
}

static NTSTATUS finish_mixed_waitany_server_reply(int status,
                                                  ULONG Count,
                                                  HANDLE *Handles,
                                                  int *local_handles,
                                                  int *local_orig_index,
                                                  int local_count,
                                                  uint32_t *srv_handles,
                                                  int *srv_orig_index,
                                                  int srv_count)
{
    NTSTATUS ret;
    int lower;

    if (status == (int)WSR_STATUS_TIMEOUT)
        return STATUS_TIMEOUT;
    if (status == (int)WSR_STATUS_FAILED ||
        status == (int)WSR_STATUS_INVALID ||
        status < 0 || status >= srv_count)
        return STATUS_UNSUCCESSFUL;

    lower = try_lower_local_waitany_after_server(Count, Handles,
                                                 local_handles,
                                                 local_orig_index,
                                                 local_count,
                                                 srv_orig_index[status],
                                                 &ret);
    if (lower > 0) {
        /* The server may have consumed an auto-reset event to produce this
         * reply. Since the lower-index local handle wins, restore it. */
        (void)win32srv_set_event(srv_handles[status]);
        return ret;
    }
    if (lower < 0) {
        (void)win32srv_set_event(srv_handles[status]);
        return ret;
    }

    return STATUS_SUCCESS + srv_orig_index[status];
}

static NTSTATUS wait_mixed_handles(
    ULONG Count,
    HANDLE *Handles,
    ULONG WaitType,
    UCHAR Alertable,
    PLARGE_INTEGER Timeout)
{
    int wait_ms = -1;
    int32_t srv_timeout_ms = -1;
    uint64_t deadline_us = 0;
    int has_deadline = timeout_deadline_us(Timeout, &deadline_us);
    int local_handles[64];
    unsigned char local_owned[64];
    int local_orig_index[64];
    uint32_t srv_handles[64];
    int srv_orig_index[64];
    uint32_t wine_handles[64];
    int wine_orig_index[64];
    int local_count = 0;
    int srv_count = 0;
    int wine_count = 0;
    NTSTATUS ret = STATUS_UNSUCCESSFUL;

    if (Count == 1)
        return wait_single_mapped_handle(Handles[0], Alertable, Timeout);

    decode_wait_timeout(Timeout, &wait_ms, &srv_timeout_ms);

    {
        NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
        if (apc != (NTSTATUS)0x7fffffff) return apc;
    }

    for (ULONG i = 0; i < Count; i++) {
        int tid = 0;

        if (!Handles[i]) {
            ret = STATUS_INVALID_HANDLE;
            goto cleanup;
        }

        if (is_srv_handle(Handles[i])) {
            srv_handles[srv_count] = srv_from_handle(Handles[i]);
            srv_orig_index[srv_count] = (int)i;
            srv_count++;
            continue;
        }

        if (is_wineserver_raw_handle(Handles[i])) {
            wine_handles[wine_count] = (uint32_t)(uintptr_t)Handles[i];
            wine_orig_index[wine_count] = (int)i;
            wine_count++;
            continue;
        }

        if (ntdll_myos_resolve_thread_handle(Handles[i], &tid)) {
            int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, tid);
            if (wrapped < 0) {
                ret = STATUS_UNSUCCESSFUL;
                goto cleanup;
            }
            local_handles[local_count] = wrapped;
            local_owned[local_count] = 1;
        } else {
            local_handles[local_count] = (int)(intptr_t)Handles[i];
            local_owned[local_count] = 0;
        }

        local_orig_index[local_count] = (int)i;
        local_count++;
    }

    if (WaitType != 0) {
        if (wine_count > 0) {
            ret = wait_any_with_wineserver_raw_handles(Count, Handles, Alertable, Timeout,
                                                       local_handles,
                                                       local_orig_index,
                                                       local_count,
                                                       wine_handles,
                                                       wine_orig_index,
                                                       wine_count);
            goto cleanup;
        }

        if (srv_count > 0) {
            int immediate = try_mixed_waitany_immediate(Count, Handles,
                                                        local_handles,
                                                        local_orig_index,
                                                        local_count,
                                                        NULL,
                                                        NULL,
                                                        0,
                                                        Alertable,
                                                        &ret);
            if (immediate)
                goto cleanup;
        }

        if (srv_count == 0) {
            int apc_wait = -1;
            int wait_handles[65];
            int wait_orig[65];
            int wait_count = 0;
            int rc;

            for (int i = 0; i < local_count; i++) {
                wait_handles[wait_count] = local_handles[i];
                wait_orig[wait_count] = local_orig_index[i];
                wait_count++;
            }

            if (Alertable) {
                apc_wait = ntdll_myos_get_apc_wait_handle();
                if (apc_wait < 0) {
                    ret = STATUS_UNSUCCESSFUL;
                    goto cleanup;
                }
                wait_handles[wait_count] = apc_wait;
                wait_orig[wait_count] = -2;
                wait_count++;
            }

            rc = myos_wait_multiple(wait_handles, wait_count, 0, wait_ms);
            if (rc >= 0) {
                int which = wait_orig[rc & ~MYOS_WAIT_LEFT];
                if (which == -2) {
                    ntdll_myos_deliver_pending_apcs();
                    ret = STATUS_USER_APC;
                } else {
                    ntdll_timer_notify_wait_consumed(Handles[which]);
                    ret = STATUS_SUCCESS + (rc & MYOS_WAIT_LEFT) + which;
                }
            } else if (rc == -1) {
                ret = STATUS_TIMEOUT;
            } else {
                ret = STATUS_UNSUCCESSFUL;
            }
            goto cleanup;
        }

        if (Timeout && Timeout->QuadPart == 0) {
            ret = STATUS_TIMEOUT;
            goto cleanup;
        }

        {
            uint32_t req_id = 0;
            int reply_wait = -1;
            int apc_wait = -1;

            if (win32srv_wait_async_begin(srv_count, srv_handles, 0, srv_timeout_ms, &req_id) < 0) {
                ret = STATUS_UNSUCCESSFUL;
                goto cleanup;
            }
            reply_wait = win32srv_get_reply_wait_handle();
            if (reply_wait < 0) {
                win32srv_wait_async_cancel(req_id);
                ret = STATUS_UNSUCCESSFUL;
                goto cleanup;
            }

            if (Alertable) {
                apc_wait = ntdll_myos_get_apc_wait_handle();
                if (apc_wait < 0) {
                    win32srv_wait_async_cancel(req_id);
                    ret = STATUS_UNSUCCESSFUL;
                    goto cleanup;
                }
            }

            for (;;) {
                int wait_handles[66];
                int wait_orig[66];
                int wait_count = 0;
                int current_wait_ms = has_deadline ? deadline_remaining_ms(deadline_us) : wait_ms;
                int rc;

                {
                    NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
                    if (apc != (NTSTATUS)0x7fffffff) {
                        win32srv_wait_async_cancel(req_id);
                        ret = apc;
                        goto cleanup;
                    }
                }

                for (int i = 0; i < local_count; i++) {
                    wait_handles[wait_count] = local_handles[i];
                    wait_orig[wait_count] = local_orig_index[i];
                    wait_count++;
                }
                wait_handles[wait_count] = reply_wait;
                wait_orig[wait_count] = -1;
                wait_count++;
                if (Alertable) {
                    wait_handles[wait_count] = apc_wait;
                    wait_orig[wait_count] = -2;
                    wait_count++;
                }

                if (!local_count && Alertable && current_wait_ms >= 0 && current_wait_ms < 0x7ffffff0)
                    current_wait_ms += 10;

                rc = myos_wait_multiple(wait_handles, wait_count, 0, current_wait_ms);
                if (rc >= 0) {
                    int which = wait_orig[rc & ~MYOS_WAIT_LEFT];
                    if (which >= 0) {
                        win32srv_wait_async_cancel(req_id);
                        ntdll_timer_notify_wait_consumed(Handles[which]);
                        ret = STATUS_SUCCESS + (rc & MYOS_WAIT_LEFT) + which;
                        goto cleanup;
                    }
                    if (which == -2) {
                        win32srv_wait_async_cancel(req_id);
                        ntdll_myos_deliver_pending_apcs();
                        ret = STATUS_USER_APC;
                        goto cleanup;
                    }

                    {
                        int status = 0;
                        rc = win32srv_wait_async_poll(req_id, &status);
                        if (rc < 0) {
                            win32srv_wait_async_cancel(req_id);
                            ret = STATUS_UNSUCCESSFUL;
                            goto cleanup;
                        }
                        if (rc == 0) continue;
                        ret = finish_mixed_waitany_server_reply(status, Count,
                                                                Handles,
                                                                local_handles,
                                                                local_orig_index,
                                                                local_count,
                                                                srv_handles,
                                                                srv_orig_index,
                                                                srv_count);
                        goto cleanup;
                    }
                }

                if (rc == -1) {
                    int status = 0;
                    int prc = poll_server_wait_reply_with_grace(req_id, reply_wait, &status);
                    if (prc < 0) {
                        win32srv_wait_async_cancel(req_id);
                        ret = STATUS_UNSUCCESSFUL;
                        goto cleanup;
                    }
                    if (prc > 0) {
                        ret = finish_mixed_waitany_server_reply(status, Count,
                                                                Handles,
                                                                local_handles,
                                                                local_orig_index,
                                                                local_count,
                                                                srv_handles,
                                                                srv_orig_index,
                                                                srv_count);
                        goto cleanup;
                    }
                    win32srv_wait_async_cancel(req_id);
                    ret = STATUS_TIMEOUT;
                    goto cleanup;
                }

                win32srv_wait_async_cancel(req_id);
                ret = STATUS_UNSUCCESSFUL;
                goto cleanup;
            }
        }
    }

    if (wine_count > 0) {
        if (local_count == 0 && srv_count == 0) {
            int signaled = -1;

            ret = wait_wineserver_raw_multiple_polling(wine_handles,
                                                       wine_count,
                                                       1,
                                                       Alertable,
                                                       wait_ms,
                                                       &signaled);
        } else {
            ret = STATUS_NOT_IMPLEMENTED;
        }
        goto cleanup;
    }

    if (srv_count == 0) {
        int rc = myos_wait_multiple(local_handles, local_count, 1, wait_ms);
        if (rc >= 0) {
            for (ULONG i = 0; i < Count; ++i) ntdll_timer_notify_wait_consumed(Handles[i]);
            ret = STATUS_SUCCESS + rc;         /* MYOS_WAIT_LEFT: a mutex among them had lost its owner */
        }
        else if (rc == MYOS_WAIT_TWICE) ret = STATUS_INVALID_PARAMETER_MIX;
        else if (rc == -1) ret = STATUS_TIMEOUT;
        else ret = STATUS_UNSUCCESSFUL;
        goto cleanup;
    }

    if (Timeout && Timeout->QuadPart == 0) {
        unsigned char local_acquired[64];
        int rc;

        memset(local_acquired, 0, sizeof(local_acquired));
        if (local_count == 0) {
            rc = win32srv_wait(srv_count, srv_handles, 1, 0);
            if (rc >= 0) ret = STATUS_SUCCESS;
            else if (rc == WSR_WAIT_TIMEOUT_RC) ret = STATUS_TIMEOUT;
            else ret = STATUS_UNSUCCESSFUL;
            goto cleanup;
        }

        rc = myos_wait_multiple(local_handles, local_count, 1, 0);
        if (rc < 0) {
            ret = (rc == -1) ? STATUS_TIMEOUT : STATUS_UNSUCCESSFUL;
            goto cleanup;
        }

        for (int i = 0; i < local_count; ++i)
            local_acquired[i] = 1;
        for (ULONG i = 0; i < Count; ++i)
            ntdll_timer_notify_wait_consumed(Handles[i]);

        rc = win32srv_wait(srv_count, srv_handles, 1, 0);
        if (rc >= 0) ret = STATUS_SUCCESS;
        else {
            rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
            if (rc == WSR_WAIT_TIMEOUT_RC) ret = STATUS_TIMEOUT;
            else ret = STATUS_UNSUCCESSFUL;
        }
        goto cleanup;
    }

    {
        uint32_t req_id = 0;
        int reply_wait = -1;
        int apc_wait = -1;
        unsigned char local_acquired[64];
        int rc;

        memset(local_acquired, 0, sizeof(local_acquired));

        if (local_count > 0) {
            if (local_count == 1) {
                LARGE_INTEGER remaining_timeout;
                PLARGE_INTEGER current_timeout = NULL;

                if (has_deadline) {
                    remaining_timeout.QuadPart =
                        -((int64_t)deadline_remaining_ms(deadline_us) * 10000);
                    current_timeout = &remaining_timeout;
                } else if (Timeout && Timeout->QuadPart == 0) {
                    remaining_timeout.QuadPart = 0;
                    current_timeout = &remaining_timeout;
                } else {
                    current_timeout = Timeout;
                }

                ret = wait_single_mapped_handle(Handles[local_orig_index[0]], Alertable, current_timeout);
                if (ret != STATUS_SUCCESS) {
                    goto cleanup;
                }
                local_acquired[0] = 1;
            } else {
                rc = myos_wait_multiple(local_handles, local_count, 1,
                                        has_deadline ? deadline_remaining_ms(deadline_us) : wait_ms);
                if (rc < 0) {
                    ret = (rc == -1) ? STATUS_TIMEOUT : STATUS_UNSUCCESSFUL;
                    goto cleanup;
                }
                for (int i = 0; i < local_count; ++i)
                    ntdll_timer_notify_wait_consumed(Handles[local_orig_index[i]]);
                for (int i = 0; i < local_count; ++i)
                    local_acquired[i] = 1;
            }
        }

        if (win32srv_wait_async_begin(srv_count, srv_handles, 1, srv_timeout_ms, &req_id) < 0) {
            rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
            ret = STATUS_UNSUCCESSFUL;
            goto cleanup;
        }

        reply_wait = win32srv_get_reply_wait_handle();
        if (reply_wait < 0) {
            win32srv_wait_async_cancel(req_id);
            rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
            ret = STATUS_UNSUCCESSFUL;
            goto cleanup;
        }

        if (Alertable) {
            apc_wait = ntdll_myos_get_apc_wait_handle();
            if (apc_wait < 0) {
                win32srv_wait_async_cancel(req_id);
                rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                ret = STATUS_UNSUCCESSFUL;
                goto cleanup;
            }
        }

        for (;;) {
            int wait_handles[2];
            int wait_count = 1;
            int current_wait_ms = has_deadline ? deadline_remaining_ms(deadline_us) : wait_ms;

            {
                NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
                if (apc != (NTSTATUS)0x7fffffff) {
                    win32srv_wait_async_cancel(req_id);
                    rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                    ret = apc;
                    goto cleanup;
                }
            }

            wait_handles[0] = reply_wait;
            if (Alertable) {
                wait_handles[1] = apc_wait;
                wait_count = 2;
            }

            rc = myos_wait_multiple(wait_handles, wait_count, 0, current_wait_ms);
            if (rc == 0) {
                int status = 0;
                rc = win32srv_wait_async_poll(req_id, &status);
                if (rc < 0) {
                    win32srv_wait_async_cancel(req_id);
                    rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                    ret = STATUS_UNSUCCESSFUL;
                    goto cleanup;
                }
                if (rc == 0) continue;
                if (status == (int)WSR_STATUS_TIMEOUT) {
                    rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                    ret = STATUS_TIMEOUT;
                }
                else if (status == (int)WSR_STATUS_FAILED || status == (int)WSR_STATUS_INVALID) {
                    rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                    ret = STATUS_UNSUCCESSFUL;
                }
                else ret = STATUS_SUCCESS;
                goto cleanup;
            }
            if (rc == 1) {
                win32srv_wait_async_cancel(req_id);
                rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                ntdll_myos_deliver_pending_apcs();
                ret = STATUS_USER_APC;
                goto cleanup;
            }
            if (rc == -1) {
                int status = 0;
                int prc = poll_server_wait_reply_with_grace(req_id, reply_wait, &status);
                if (prc < 0) {
                    win32srv_wait_async_cancel(req_id);
                    rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                    ret = STATUS_UNSUCCESSFUL;
                    goto cleanup;
                }
                if (prc > 0) {
                    if (status == (int)WSR_STATUS_TIMEOUT) {
                        rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                        ret = STATUS_TIMEOUT;
                    }
                    else if (status == (int)WSR_STATUS_FAILED || status == (int)WSR_STATUS_INVALID) {
                        rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                        ret = STATUS_UNSUCCESSFUL;
                    }
                    else ret = STATUS_SUCCESS;
                    goto cleanup;
                }
                win32srv_wait_async_cancel(req_id);
                rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
                ret = STATUS_TIMEOUT;
                goto cleanup;
            }

            win32srv_wait_async_cancel(req_id);
            rollback_local_waitall_acquired(local_handles, local_acquired, local_count);
            ret = STATUS_UNSUCCESSFUL;
            goto cleanup;
        }
    }

cleanup:
    close_owned_wait_handles(local_handles, local_owned, local_count);
    return ret;
}

static int sync_handle_subsystem_id(HANDLE Handle, int expected_type)
{
    int h = (int)(intptr_t)Handle;
    int type = myos_handle_get_type(h);

    /* A number that is no handle of the caller names nothing (A4 step 3): it was taken for the kernel
     * object id itself, so ReleaseSemaphore / ReleaseMutex on a stray number acted on the semaphore or
     * mutex with that id - of any process (handleprobe case 6). */
    if (type == expected_type) return myos_handle_get_id(h);
    return -1;
}

static NTSTATUS signal_object_handle(HANDLE Handle)
{
    extern NTSTATUS __stdcall NtSetEvent(HANDLE, PLONG);
    extern NTSTATUS __stdcall NtReleaseMutant(HANDLE, PLONG);
    extern NTSTATUS __stdcall NtReleaseSemaphore(HANDLE, LONG, PLONG);

    if (is_srv_handle(Handle)) return NtSetEvent(Handle, NULL);

    switch (myos_handle_get_type((int)(intptr_t)Handle)) {
    case MYOS_HANDLE_TYPE_MUTEX:
        return NtReleaseMutant(Handle, NULL);
    case MYOS_HANDLE_TYPE_SEM:
        return NtReleaseSemaphore(Handle, 1, NULL);
    default:
        break;
    }

    {
        NTSTATUS status = NtSetEvent(Handle, NULL);
        if (NT_SUCCESS(status)) return status;
    }
    {
        NTSTATUS status = NtReleaseMutant(Handle, NULL);
        if (NT_SUCCESS(status)) return status;
    }
    return NtReleaseSemaphore(Handle, 1, NULL);
}

/* --------------------------------------------------------------------------
 * Critical section structure (matches Wine/NT layout)
 * -------------------------------------------------------------------------- */
typedef struct _RTL_CRITICAL_SECTION_DEBUG {
    USHORT Type;
    USHORT CreatorBackTraceIndex;
    struct _RTL_CRITICAL_SECTION *CriticalSection;
    /* ... simplified ... */
} RTL_CRITICAL_SECTION_DEBUG;

typedef struct _RTL_CRITICAL_SECTION {
    RTL_CRITICAL_SECTION_DEBUG *DebugInfo;
    LONG   LockCount;
    LONG   RecursionCount;
    HANDLE OwningThread;
    HANDLE LockSemaphore;
    uintptr_t SpinCount;
} RTL_CRITICAL_SECTION;

static void log_critical_section_probe(const char *phase, RTL_CRITICAL_SECTION *crit, void *caller)
{
#if MYOS_WINE_SLOW_WAIT_DEBUG
    static volatile unsigned long cs_log_count;
    uint64_t now_us;
    unsigned long n;

    if (!crit) return;
    if (myos_get_pid() != 6 || myos_thread_self() != 6) return;
    now_us = myos_timer_get_monotonic_us();
    if (now_us < 7200000ULL) return;
    n = __sync_add_and_fetch(&cs_log_count, 1);
    if (n > 256) return;

    DbgPrint("[CS-PROBE] %s pid=%u tid=%u crit=%p sem=%p lock=%ld rec=%ld owner=%p caller=%p\n",
             phase, (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             crit, crit->LockSemaphore, (long)crit->LockCount,
             (long)crit->RecursionCount, crit->OwningThread, caller);
#else
    (void)phase;
    (void)crit;
    (void)caller;
#endif
}

/* SRW lock — simplified as a single lock value */
typedef struct _RTL_SRWLOCK {
    PVOID Ptr;
} RTL_SRWLOCK;

/* Condition variable */
typedef struct _RTL_CONDITION_VARIABLE {
    PVOID Ptr;
} RTL_CONDITION_VARIABLE;

/* Init-once structure */
typedef struct _RTL_RUN_ONCE {
    PVOID Ptr;
} RTL_RUN_ONCE;

#define RTL_RUN_ONCE_INIT {0}

typedef struct _SINGLE_LIST_ENTRY {
    struct _SINGLE_LIST_ENTRY *Next;
} SINGLE_LIST_ENTRY, *PSLIST_ENTRY;

typedef struct _SLIST_HEADER {
    PSLIST_ENTRY Next;
    USHORT Depth;
    USHORT Sequence;
} SLIST_HEADER, *PSLIST_HEADER;

typedef struct _RTL_RWLOCK {
    HANDLE mutex;
    LONG owners;
} RTL_RWLOCK, *LPRTL_RWLOCK;

typedef struct _RTL_BARRIER {
    LONG total_thread_count;
    LONG reached_thread_count;
    LONG reserved;
} RTL_BARRIER;

/* --------------------------------------------------------------------------
 * NtCreateEvent — Create an event object
 * -------------------------------------------------------------------------- */
#ifndef MYOS_LOCAL_UNNAMED_EVENTS
#define MYOS_LOCAL_UNNAMED_EVENTS 1
#endif

/* Handles that ntdll created as wrapped kernel sync objects (unified handle
 * table index).  Unnamed mutexes/semaphores and legacy events are RAW kernel
 * ids whose numbers collide with handle-table indices, so a value alone cannot
 * be classified: NtClose closing "the EVENT handle with this index" for a raw
 * mutex id closed ntdll's own internal event handles (named-pipe poller, alert
 * slots) and broke Firefox IPC.  Only handles registered here are closed as
 * unified handles. */
/* one bit per possible kernel handle index: the per-process tables grow to
 * MAX_HANDLES_PER_TASK (16384).  With 1024 bits an unnamed event created once
 * a process held >1024 handles was not recognised here, NtClose fell through
 * to the file path and failed (ERROR_INVALID_HANDLE) -- Firefox release-asserts
 * on that (MOZ_CRASH in MessageChannel::Close). */
#define WRAPPED_SYNC_HANDLE_MAX 16384
static unsigned char g_wrapped_sync_handle_bits[WRAPPED_SYNC_HANDLE_MAX / 8];

/* indexed by the kernel table index (value >> 2, A4): the tag bits do not matter, and all 16384
 * entries of a full table fit (indexed by the value, entries from 4096 up were never marked) */
int ntdll_sync_is_wrapped_handle(int h)
{
    int i = h >> 2;
    if (h <= 0 || i >= WRAPPED_SYNC_HANDLE_MAX) return 0;
    return (g_wrapped_sync_handle_bits[i >> 3] >> (i & 7)) & 1;
}

void ntdll_sync_mark_wrapped_handle(int h, int on)
{
    int i = h >> 2;
    if (h <= 0 || i >= WRAPPED_SYNC_HANDLE_MAX) return;
    /* atomic: eight handles share a byte, and their threads do not know of each other */
    if (on) __sync_fetch_and_or(&g_wrapped_sync_handle_bits[i >> 3], (unsigned char)(1u << (i & 7)));
    else    __sync_fetch_and_and(&g_wrapped_sync_handle_bits[i >> 3], (unsigned char)~(1u << (i & 7)));
}

/* Kernel event id behind an unnamed-event handle (wrapped unified handle),
 * or the value itself for the legacy raw-id fallback. */
#ifndef MYOS_LOCAL_EVENTS_SCOPE
#define MYOS_LOCAL_EVENTS_SCOPE 3  /* bisect: 1 = content processes (-contentproc) only, 2 = parent only, 3 = all */
#endif
/* Is this process a Firefox/Chromium content process (-contentproc on its command line)? */
static int local_events_scope_allows(void)
{
    static int cached = -1;
    if (cached < 0) {
        char cl[1024];
        int is_child = 0;
        memset(cl, 0, sizeof(cl));
        myos_get_cmdline(cl, sizeof(cl) - 1);
        for (int i = 0; cl[i]; i++) {
            if (cl[i] == '-' && !memcmp(cl + i, "-contentproc", 12)) { is_child = 1; break; }
        }
        cached = is_child;
    }
    if (MYOS_LOCAL_EVENTS_SCOPE == 3) return 1;
    return (MYOS_LOCAL_EVENTS_SCOPE == 1) ? cached : !cached;
}

static int kernel_event_id_from_handle(HANDLE EventHandle)
{
    int h = (int)(intptr_t)EventHandle;
    if (ntdll_sync_is_wrapped_handle(h) ||
        myos_handle_get_type(h) == MYOS_HANDLE_TYPE_EVENT)   /* received via DuplicateHandle/inheritance */
        return myos_handle_get_id(h);
    /* A number that is no event handle of this process names no event (A4 step 3): it was taken for the
     * kernel event id itself, so SetEvent on a stray number signalled the event with that id - of any
     * process (handleprobe case 6).  ntdll hands out no raw event id any more (sync_wrap_kernel_event). */
    return -1;
}

/* A kernel event as a handle of this process (A4 step 3: never the raw id). */
static int sync_wrap_kernel_event(int id, int inherit)
{
    int h = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, id);
    if (h < 0) return -1;
    ntdll_sync_mark_wrapped_handle(h, 1);
    if (inherit) myos_handle_set_inheritable(h, 1);
    return h;
}

NTSTATUS __stdcall NtCreateEvent(
    HANDLE *EventHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG EventType,    /* 0 = NotificationEvent (manual), 1 = SynchronizationEvent (auto) */
    UCHAR InitialState)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateEvent");
    DBG_ARG_HEX("EventHandle", EventHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("EventType", EventType);
    DBG_SEP(); DBG_ARG_UINT("InitialState", InitialState);
    DBG_END_ARGS();
    NTSTATUS status;
    int inherit = (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0;

    if (!EventHandle) return STATUS_INVALID_PARAMETER;
    if (EventType > 1) return STATUS_INVALID_PARAMETER;

    int manual_reset = (EventType == 0) ? 1 : 0;

    /* Named event? First check the registry for an existing object. */
    char name[260];
    int has_name = 0;
    status = sync_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (has_name) sync_debug_salmon_name("NtCreateEvent", name, manual_reset, (int)InitialState);
    if (has_name && sync_named_name_conflicts(name, NAMED_OBJ_EVENT)) {
        sync_debug_salmon_name("NtCreateEvent type conflict", name, 0, 0);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
again:
    if (has_name) {
        int existing_id = myos_named_obj_open(name, NAMED_OBJ_EVENT);
        if (existing_id >= 0) {
            sync_debug_salmon_name("NtCreateEvent existing", name, existing_id, 0);
            if (!DesiredAccess) {
                myos_named_obj_release(name, NAMED_OBJ_EVENT);
                return STATUS_ACCESS_DENIED;
            }
            /* Re-attach to existing event. */
            if (!MYOS_LOCAL_UNNAMED_EVENTS && raw_srv_handle_in_range((uint32_t)existing_id)) {   /* the numbers overlap: names stand for kernel events */
                uint32_t srv_existing = (uint32_t)existing_id;
                if (retain_existing_srv_event_handle(srv_existing) < 0) {
                    myos_named_obj_release(name, NAMED_OBJ_EVENT);
                    return STATUS_OBJECT_NAME_NOT_FOUND;
                }
                tracked_srv_handle_register(srv_existing, inherit);
                *EventHandle = handle_from_srv(srv_existing);
            } else {
                /* a kernel event of the fallback below: a handle of its own, never the raw id */
                int w = sync_wrap_kernel_event(existing_id, inherit);
                if (w < 0) {
                    myos_named_obj_release(name, NAMED_OBJ_EVENT);
                    return STATUS_OBJECT_NAME_NOT_FOUND;
                }
                *EventHandle = (HANDLE)(intptr_t)w;
            }
            sync_named_handle_register(*EventHandle, NAMED_OBJ_EVENT, name);
            sync_debug_event_handle("NtCreateEvent existing", *EventHandle, name,
                                    manual_reset, (int)InitialState);
            return STATUS_OBJECT_NAME_EXISTS;  /* NT-success (FACILITY_NULL, bit 30 set). */
        }
    }

    /* Events are kernel events wrapped in a unified handle: a
     * kernel event signal/wait costs ~50 us, the win32srv round trip 1-5 ms,
     * and Firefox/Chromium IPC does tens of thousands of them per page load.
     * The kernel reference-counts wrapped events, so DuplicateHandle and
     * inheritance into child processes keep working.  Named ones too since
     * 2026-12-25 (kernel/named_obj.c keeps the name as long as anybody has a
     * handle; a WIN32SRV event's name went with the process that had made it,
     * and a sandboxed job's own server had numbers of its own). */
#ifndef MYOS_LOCAL_EVENT_KINDS
#define MYOS_LOCAL_EVENT_KINDS 3   /* bisect: 1 = auto-reset events in the kernel, 2 = manual-reset, 3 = both */
#endif
#ifndef MYOS_LOCAL_EVENTS_SCOPE
#define MYOS_LOCAL_EVENTS_SCOPE 3  /* bisect: 1 = content processes (-contentproc) only, 2 = parent only, 3 = all */
#endif
    if (MYOS_LOCAL_UNNAMED_EVENTS && local_events_scope_allows() &&
        ((manual_reset && (MYOS_LOCAL_EVENT_KINDS & 2)) || (!manual_reset && (MYOS_LOCAL_EVENT_KINDS & 1)))) {
        int id = myos_event_create(manual_reset, (int)InitialState);
        int h;
#ifndef MYOS_WATCH_ADDR
#define MYOS_WATCH_ADDR 0ULL   /* debugging aid: arm a kernel HW write watchpoint (myos_debug_watch_write) in content processes; 0 = off */
#endif
        if (MYOS_WATCH_ADDR) {
            static int watch_armed;
            if (!watch_armed) { watch_armed = 1; myos_debug_watch_write(MYOS_WATCH_ADDR); }
        }
        if (id < 0) return STATUS_NO_MEMORY;
        if (has_name) {
            int named_rc = myos_named_obj_create(name, NAMED_OBJ_EVENT, id);
            sync_debug_salmon_name("NtCreateEvent kernel create", name, id, named_rc);
            if (named_rc) myos_event_close(id);
            if (named_rc == 1) { myos_named_obj_release(name, NAMED_OBJ_EVENT); goto again; }    /* somebody else was quicker: his event */
            if (named_rc) return named_rc == -2 ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_NO_MEMORY;
        }
        h = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, id);
        if (h < 0) {
            if (has_name) myos_named_obj_release(name, NAMED_OBJ_EVENT);
            myos_event_close(id);
            return STATUS_NO_MEMORY;
        }
        myos_event_close(id);               /* handle owns the event now (creator ref dropped) */
        { extern volatile LONG ntdll_evstat_created; __sync_fetch_and_add(&ntdll_evstat_created, 1); }
        ntdll_sync_mark_wrapped_handle(h, 1);
        if (inherit) myos_handle_set_inheritable(h, 1);
        *EventHandle = (HANDLE)(intptr_t)h;
        if (has_name) sync_named_handle_register(*EventHandle, NAMED_OBJ_EVENT, name);
        sync_debug_event_handle("NtCreateEvent kernel", *EventHandle, has_name ? name : "", manual_reset, (int)InitialState);
        return STATUS_SUCCESS;
    }

    /* Prefer the server so the event supports cross-task signaling with
     * proper NT wait semantics. Fall back to local kevent if the server
     * isn't running (e.g. early boot, or when win32srv itself crashed). */
    uint32_t srv_h = 0;
    if (win32srv_create_event(manual_reset, (int)InitialState, &srv_h) == 0) {
        if (has_name) {
            int named_rc = myos_named_obj_create(name, NAMED_OBJ_EVENT | NAMED_OBJ_SRV_ID, (int)srv_h);
            sync_debug_salmon_name("NtCreateEvent server create", name, (int)srv_h, named_rc);
            if (named_rc == -2) {
                win32srv_close_handle(srv_h);
                return STATUS_OBJECT_TYPE_MISMATCH;
            }
            if (named_rc < 0) {
                win32srv_close_handle(srv_h);
                return STATUS_NO_MEMORY;
            }
        }
        tracked_srv_handle_register(srv_h, inherit);
        *EventHandle = handle_from_srv(srv_h);
        if (has_name) sync_named_handle_register(*EventHandle, NAMED_OBJ_EVENT, name);
        sync_debug_event_handle("NtCreateEvent server", *EventHandle,
                                has_name ? name : "", manual_reset, (int)InitialState);
        return STATUS_SUCCESS;
    }

    int h = myos_event_create(manual_reset, (int)InitialState);
    if (h < 0) return STATUS_NO_MEMORY;
    if (has_name) {
        int named_rc = myos_named_obj_create(name, NAMED_OBJ_EVENT, h);
        sync_debug_salmon_name("NtCreateEvent local create", name, h, named_rc);
        if (named_rc == -2) {
            myos_event_close(h);
            return STATUS_OBJECT_TYPE_MISMATCH;
        }
        if (named_rc < 0) {
            myos_event_close(h);
            return STATUS_NO_MEMORY;
        }
    }
    {   /* a handle of its own, never the raw id (A4 step 3) */
        int w = sync_wrap_kernel_event(h, inherit);
        myos_event_close(h);                 /* the handle owns the event now (creator reference dropped) */
        if (w < 0) {
            if (has_name) myos_named_obj_release(name, NAMED_OBJ_EVENT);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        *EventHandle = (HANDLE)(intptr_t)w;
    }
    if (has_name) sync_named_handle_register(*EventHandle, NAMED_OBJ_EVENT, name);
    sync_debug_event_handle("NtCreateEvent local", *EventHandle,
                            has_name ? name : "", manual_reset, (int)InitialState);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtOpenEvent — open an existing named event.
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtOpenEvent(HANDLE *EventHandle, ACCESS_MASK DesiredAccess,
                                POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (EventHandle) *EventHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;

    DBG_ENTER("NTDLL", "NtOpenEvent");
    DBG_ARG_HEX("EventHandle", EventHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    if (!EventHandle) return STATUS_INVALID_PARAMETER;

    status = sync_prepare_name(ObjectAttributes, 1, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_NOT_FOUND;
    sync_debug_salmon_name("NtOpenEvent", name, (int)DesiredAccess, 0);
    if (sync_named_name_conflicts(name, NAMED_OBJ_EVENT)) return STATUS_OBJECT_TYPE_MISMATCH;

    int id = myos_named_obj_open(name, NAMED_OBJ_EVENT);
    sync_debug_salmon_name("NtOpenEvent result", name, id, 0);
    if (id < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (!DesiredAccess) {
        myos_named_obj_release(name, NAMED_OBJ_EVENT);
        return STATUS_ACCESS_DENIED;
    }
    if (!MYOS_LOCAL_UNNAMED_EVENTS && raw_srv_handle_in_range((uint32_t)id)) {
        uint32_t srv_id = (uint32_t)id;
        if (retain_existing_srv_event_handle(srv_id) < 0) {
            myos_named_obj_release(name, NAMED_OBJ_EVENT);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        tracked_srv_handle_register(srv_id,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0);
        *EventHandle = handle_from_srv(srv_id);
    } else {
        /* a kernel event: a handle of its own, never the raw id (A4 step 3) */
        int w = sync_wrap_kernel_event(id, (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0);
        if (w < 0) {
            myos_named_obj_release(name, NAMED_OBJ_EVENT);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        *EventHandle = (HANDLE)(intptr_t)w;
    }
    sync_named_handle_register(*EventHandle, NAMED_OBJ_EVENT, name);
    sync_debug_event_handle("NtOpenEvent", *EventHandle, name, -1, -1);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtSetEvent / NtResetEvent / NtClearEvent / NtPulseEvent
 * -------------------------------------------------------------------------- */
static int wait_trace_on(void);

/* one system call with the handle; the state before the call only when it succeeded */
static NTSTATUS event_op(int op, HANDLE handle, PLONG before)
{
    long long was = myos_sync_ctl(op, (int)(intptr_t)handle, 0);
    if (was < 0) return was == -3 ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_INVALID_HANDLE;
    if (before) *before = (LONG)was;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetEvent(HANDLE EventHandle, PLONG PreviousState)
{
    nsync_handle("set", EventHandle, 0, 0);
    if (wait_trace_on()) {
        static LONG n_set;
        if (__sync_add_and_fetch(&n_set, 1) <= 60) {
            char line[160];
            int n = snprintf(line, sizeof(line), "[SETEVT] pid %u tid %u handle %p (type %d id %d) caller %p",
                             (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), EventHandle,
                             myos_handle_get_type((int)(intptr_t)EventHandle), myos_handle_get_id((int)(intptr_t)EventHandle),
                             __builtin_return_address(0));
            if (n > 0 && n < (int)sizeof(line) - 2) { line[n++] = 10; line[n] = 0; }
            myos_print(line);
        }
    }
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetEvent"); DBG_ARG_HEX("EventHandle", EventHandle); DBG_SEP(); DBG_ARG_HEX("PreviousState", PreviousState); DBG_END_ARGS();
    sync_debug_event_handle("NtSetEvent", EventHandle, "", -1, -1);
    if (is_srv_handle(EventHandle)) {
        int rc = win32srv_set_event(srv_from_handle(EventHandle));
        if (PreviousState) *PreviousState = 0;
        return (rc == 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    }
    return event_op(MYOS_SYNC_EVENT_SET, EventHandle, PreviousState);
}

NTSTATUS __stdcall NtResetEvent(HANDLE EventHandle, PLONG PreviousState)
{
    nsync_handle("reset", EventHandle, 0, 0);
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtResetEvent"); DBG_ARG_HEX("EventHandle", EventHandle); DBG_SEP(); DBG_ARG_HEX("PreviousState", PreviousState); DBG_END_ARGS();
    if (is_srv_handle(EventHandle)) {
        int rc = win32srv_reset_event(srv_from_handle(EventHandle));
        if (PreviousState) *PreviousState = 0;
        return (rc == 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    }
    return event_op(MYOS_SYNC_EVENT_RESET, EventHandle, PreviousState);
}

NTSTATUS __stdcall NtClearEvent(HANDLE EventHandle)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtClearEvent"); DBG_ARG_HEX("EventHandle", EventHandle); DBG_END_ARGS();
    return NtResetEvent(EventHandle, NULL);
}

NTSTATUS __stdcall NtPulseEvent(HANDLE EventHandle, PLONG PreviousState)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtPulseEvent"); DBG_ARG_HEX("EventHandle", EventHandle); DBG_SEP(); DBG_ARG_HEX("PreviousState", PreviousState); DBG_END_ARGS();
    if (is_srv_handle(EventHandle)) {
        if (PreviousState) *PreviousState = 0;
        win32srv_pulse_event(srv_from_handle(EventHandle));
        return STATUS_SUCCESS;
    }
    return event_op(MYOS_SYNC_EVENT_PULSE, EventHandle, PreviousState);
}

NTSTATUS __stdcall NtSetEventBoostPriority(HANDLE EventHandle)
{
    return NtSetEvent(EventHandle, NULL);
}

/* NtQueryEvent / NtQueryMutant / NtQuerySemaphore: class 0, 8 bytes each */
static NTSTATUS query_sync(int op, HANDLE handle, ULONG cls, void *buf, ULONG len, ULONG *rlen, long long *state)
{
    if (cls != 0) return STATUS_INVALID_INFO_CLASS;
    if (len != 8) return STATUS_INFO_LENGTH_MISMATCH;
    if (!buf) return STATUS_ACCESS_VIOLATION;
    *state = myos_sync_ctl(op, (int)(intptr_t)handle, 0);
    if (*state < 0) return *state == -3 ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_INVALID_HANDLE;
    if (rlen) *rlen = 8;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryEvent(HANDLE EventHandle, ULONG Class, PVOID Buffer, ULONG Length, ULONG *ReturnLength)
{
    struct { int type; LONG state; } *info = Buffer;
    long long state;
    NTSTATUS status = query_sync(MYOS_SYNC_EVENT_STATE, EventHandle, Class, Buffer, Length, ReturnLength, &state);
    if (!NT_SUCCESS(status)) return status;
    info->type = !(state & 2);           /* 0 = NotificationEvent, 1 = SynchronizationEvent */
    info->state = (LONG)(state & 1);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryMutant(HANDLE MutantHandle, ULONG Class, PVOID Buffer, ULONG Length, ULONG *ReturnLength)
{
    struct { LONG count; UCHAR mine, left; } *info = Buffer;
    long long state;
    NTSTATUS status = query_sync(MYOS_SYNC_MUTEX_STATE, MutantHandle, Class, Buffer, Length, ReturnLength, &state);
    if (!NT_SUCCESS(status)) return status;
    info->count = 1 - (LONG)(state & 0xFFFF);
    info->mine = !!(state & 0x10000);
    info->left = !!(state & 0x20000);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQuerySemaphore(HANDLE SemaphoreHandle, ULONG Class, PVOID Buffer, ULONG Length, ULONG *ReturnLength)
{
    struct { LONG count, most; } *info = Buffer;
    long long state;
    NTSTATUS status = query_sync(MYOS_SYNC_SEM_STATE, SemaphoreHandle, Class, Buffer, Length, ReturnLength, &state);
    if (!NT_SUCCESS(status)) return status;
    info->count = (LONG)state;
    info->most = (LONG)(state >> 32);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtCreateMutant — Create a mutex
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtCreateMutant(
    HANDLE *MutantHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    UCHAR InitialOwner)
{
    if (MutantHandle) *MutantHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateMutant");
    DBG_ARG_HEX("MutantHandle", MutantHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("InitialOwner", InitialOwner);
    DBG_END_ARGS();
    NTSTATUS status;

    if (!MutantHandle) return STATUS_INVALID_PARAMETER;

    char name[260];
    int has_name = 0;
    status = sync_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (has_name) sync_debug_salmon_name("NtCreateMutant", name, (int)InitialOwner, 0);
    if (has_name && sync_named_name_conflicts(name, NAMED_OBJ_MUTEX)) {
        sync_debug_salmon_name("NtCreateMutant type conflict", name, 0, 0);
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
again:
    if (has_name) {
        int existing = myos_named_obj_open(name, NAMED_OBJ_MUTEX);
        if (existing >= 0) {
            sync_debug_salmon_name("NtCreateMutant existing", name, existing, 0);
            if (!DesiredAccess) {
                myos_named_obj_release(name, NAMED_OBJ_MUTEX);
                return STATUS_ACCESS_DENIED;
            }
            int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_MUTEX, existing);
            if (wrapped < 0) {               /* never the raw id as a handle (A4 step 3) */
                myos_named_obj_release(name, NAMED_OBJ_MUTEX);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            maybe_mark_handle_inheritable(ObjectAttributes, wrapped);
            *MutantHandle = (HANDLE)(intptr_t)wrapped;
            sync_named_handle_register(*MutantHandle, NAMED_OBJ_MUTEX, name);
            log_mutex_probe("create-existing", *MutantHandle, existing, -1,
                            STATUS_OBJECT_NAME_EXISTS, (unsigned)InitialOwner,
                            name, __builtin_return_address(0));
            return STATUS_OBJECT_NAME_EXISTS;
        }
    }

    int h = myos_mutex_create_ex(MYOS_MUTEX_FLAG_RECURSIVE);
    if (h < 0) {
        if (has_name) sync_debug_salmon_name("NtCreateMutant no kernel mutex", name, h, 0);
        return STATUS_NO_MEMORY;
    }
    if (InitialOwner) myos_mutex_lock(h);
    if (has_name) {
        int named_rc = myos_named_obj_create(name, NAMED_OBJ_MUTEX, h);
        sync_debug_salmon_name("NtCreateMutant create", name, h, named_rc);
        if (named_rc == 1) {                 /* somebody else was quicker: his mutex */
            myos_mutex_destroy(h);
            myos_named_obj_release(name, NAMED_OBJ_MUTEX);
            goto again;
        }
        if (named_rc == -2) {
            myos_mutex_destroy(h);           /* h is a mutex id, no handle */
            return STATUS_OBJECT_TYPE_MISMATCH;
        }
        if (named_rc < 0) {
            myos_mutex_destroy(h);
            return STATUS_NO_MEMORY;
        }
    }

    /* Wrap into a unified handle so h=0 (common first mutex) doesn't look
     * like NULL to callers — kernelbase.CreateMutexA treats NULL as failure. */
    int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_MUTEX, h);
    if (wrapped < 0) {                       /* never the raw id as a handle (A4 step 3) */
        if (has_name) myos_named_obj_release(name, NAMED_OBJ_MUTEX);
        myos_mutex_destroy(h);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    maybe_mark_handle_inheritable(ObjectAttributes, wrapped);
    *MutantHandle = (HANDLE)(intptr_t)wrapped;
    if (has_name) sync_named_handle_register(*MutantHandle, NAMED_OBJ_MUTEX, name);
    log_mutex_probe("create", *MutantHandle, h, -1, STATUS_SUCCESS,
                    (unsigned)InitialOwner, has_name ? name : NULL,
                    __builtin_return_address(0));
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtOpenMutant — open an existing named mutex.
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtOpenMutant(HANDLE *MutantHandle, ACCESS_MASK DesiredAccess,
                                 POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (MutantHandle) *MutantHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;

    DBG_ENTER("NTDLL", "NtOpenMutant"); DBG_END_ARGS();
    if (!MutantHandle) return STATUS_INVALID_PARAMETER;

    status = sync_prepare_name(ObjectAttributes, 1, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_NOT_FOUND;
    sync_debug_salmon_name("NtOpenMutant", name, (int)DesiredAccess, 0);
    if (sync_named_name_conflicts(name, NAMED_OBJ_MUTEX)) return STATUS_OBJECT_TYPE_MISMATCH;

    int id = myos_named_obj_open(name, NAMED_OBJ_MUTEX);
    sync_debug_salmon_name("NtOpenMutant result", name, id, 0);
    if (id < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (!DesiredAccess) {
        myos_named_obj_release(name, NAMED_OBJ_MUTEX);
        return STATUS_ACCESS_DENIED;
    }
    int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_MUTEX, id);
    if (wrapped < 0) {                       /* never the raw id as a handle (A4 step 3) */
        myos_named_obj_release(name, NAMED_OBJ_MUTEX);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    maybe_mark_handle_inheritable(ObjectAttributes, wrapped);
    *MutantHandle = (HANDLE)(intptr_t)wrapped;
    sync_named_handle_register(*MutantHandle, NAMED_OBJ_MUTEX, name);
    log_mutex_probe("open", *MutantHandle, id, -1, STATUS_SUCCESS, 0,
                    name, __builtin_return_address(0));
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtReleaseMutant — Release a mutex
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtReleaseMutant(HANDLE MutantHandle, PLONG PreviousCount)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtReleaseMutant"); DBG_ARG_HEX("MutantHandle", MutantHandle); DBG_SEP(); DBG_ARG_HEX("PreviousCount", PreviousCount); DBG_END_ARGS();
    int depth = (int)myos_sync_ctl(MYOS_SYNC_MUTEX_RELEASE, (int)(intptr_t)MutantHandle, 0);      /* how often the caller had taken it */
    int mid = depth == -1 || depth == -3 ? -1 : 0;
    nsync_handle("release", MutantHandle, depth, 0);
    NTSTATUS status = depth == -3 ? STATUS_OBJECT_TYPE_MISMATCH : depth == -1 ? STATUS_INVALID_HANDLE : depth < 0 ? STATUS_MUTANT_NOT_OWNED : STATUS_SUCCESS;
    if (PreviousCount && depth > 0) *PreviousCount = 1 - depth;
    if (mid < 0) {
        /* A release through a handle that is no mutex of this process: programs treat that as fatal
         * (Office's Click-to-Run throws "::ReleaseMutex failed").  Name the handle and who closed it. */
        extern void ntdll_close_history_dump(HANDLE handle);
        static int logged;
        if (__sync_add_and_fetch(&logged, 1) <= 12) {
            char line[200];
            _snprintf(line, sizeof(line) - 1, "[NTRELEASE] pid %d tid %d: ReleaseMutex on handle %p, which is no mutex (kernel type %d, id %d; caller %p)\n",
                      (int)myos_get_pid(), (int)myos_thread_self(), MutantHandle,
                      myos_handle_get_type((int)(intptr_t)MutantHandle),
                      myos_handle_get_id((int)(intptr_t)MutantHandle), __builtin_return_address(0));
            line[sizeof(line) - 1] = 0;
            myos_print(line);
            ntdll_close_history_dump(MutantHandle);
        }
    }
    log_mutex_probe("release", MutantHandle, mid, -1, status, 0, NULL,
                    __builtin_return_address(0));
    return status;
}

/* --------------------------------------------------------------------------
 * NtCreateSemaphore — Create a semaphore
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtCreateSemaphore(
    HANDLE *SemaphoreHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    LONG InitialCount,
    LONG MaximumCount)
{
    if (SemaphoreHandle) *SemaphoreHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateSemaphore");
    DBG_ARG_HEX("SemaphoreHandle", SemaphoreHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_INT("InitialCount", InitialCount);
    DBG_SEP(); DBG_ARG_INT("MaximumCount", MaximumCount);
    DBG_END_ARGS();
    NTSTATUS status;

    if (!SemaphoreHandle) return STATUS_INVALID_PARAMETER;
    if (InitialCount < 0 || MaximumCount <= 0 || InitialCount > MaximumCount)
        return STATUS_INVALID_PARAMETER;

    char name[260];
    int has_name = 0;
    status = sync_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (has_name && sync_named_name_conflicts(name, NAMED_OBJ_SEM))
        return STATUS_OBJECT_TYPE_MISMATCH;
again:
    if (has_name) {
        int existing = myos_named_obj_open(name, NAMED_OBJ_SEM);
        if (existing >= 0) {
            if (!DesiredAccess) {
                myos_named_obj_release(name, NAMED_OBJ_SEM);
                return STATUS_ACCESS_DENIED;
            }
            int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_SEM, existing);
            if (wrapped < 0) {               /* never the raw id as a handle (A4 step 3) */
                myos_named_obj_release(name, NAMED_OBJ_SEM);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            maybe_mark_handle_inheritable(ObjectAttributes, wrapped);
            *SemaphoreHandle = (HANDLE)(intptr_t)wrapped;
            sync_named_handle_register(*SemaphoreHandle, NAMED_OBJ_SEM, name);
            return STATUS_OBJECT_NAME_EXISTS;
        }
    }

    int h = myos_sem_create(InitialCount);
    if (h < 0) return STATUS_NO_MEMORY;
    if (has_name) {
        int named_rc = myos_named_obj_create(name, NAMED_OBJ_SEM, h);
        if (named_rc == 1) {                 /* somebody else was quicker: his semaphore */
            myos_sem_destroy(h);
            myos_named_obj_release(name, NAMED_OBJ_SEM);
            goto again;
        }
        if (named_rc == -2) {
            myos_sem_destroy(h);             /* h is a semaphore id, no handle */
            return STATUS_OBJECT_TYPE_MISMATCH;
        }
        if (named_rc < 0) {
            myos_sem_destroy(h);
            return STATUS_NO_MEMORY;
        }
    }

    int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_SEM, h);
    if (wrapped < 0) {                       /* never the raw id as a handle (A4 step 3) */
        if (has_name) myos_named_obj_release(name, NAMED_OBJ_SEM);
        myos_sem_destroy(h);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    maybe_mark_handle_inheritable(ObjectAttributes, wrapped);
    myos_sync_ctl(MYOS_SYNC_SEM_LIMIT, wrapped, MaximumCount);
    *SemaphoreHandle = (HANDLE)(intptr_t)wrapped;
    if (has_name) sync_named_handle_register(*SemaphoreHandle, NAMED_OBJ_SEM, name);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtOpenSemaphore — open an existing named semaphore.
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtOpenSemaphore(HANDLE *SemaphoreHandle, ACCESS_MASK DesiredAccess,
                                    POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (SemaphoreHandle) *SemaphoreHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;

    DBG_ENTER("NTDLL", "NtOpenSemaphore"); DBG_END_ARGS();
    if (!SemaphoreHandle) return STATUS_INVALID_PARAMETER;

    status = sync_prepare_name(ObjectAttributes, 1, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (sync_named_name_conflicts(name, NAMED_OBJ_SEM)) return STATUS_OBJECT_TYPE_MISMATCH;

    int id = myos_named_obj_open(name, NAMED_OBJ_SEM);
    if (id < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (!DesiredAccess) {
        myos_named_obj_release(name, NAMED_OBJ_SEM);
        return STATUS_ACCESS_DENIED;
    }
    int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_SEM, id);
    if (wrapped < 0) {                       /* never the raw id as a handle (A4 step 3) */
        myos_named_obj_release(name, NAMED_OBJ_SEM);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    maybe_mark_handle_inheritable(ObjectAttributes, wrapped);
    *SemaphoreHandle = (HANDLE)(intptr_t)wrapped;
    sync_named_handle_register(*SemaphoreHandle, NAMED_OBJ_SEM, name);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtReleaseSemaphore — Release/signal a semaphore
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtReleaseSemaphore(
    HANDLE SemaphoreHandle,
    LONG ReleaseCount,
    PLONG PreviousCount)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtReleaseSemaphore");
    DBG_ARG_HEX("SemaphoreHandle", SemaphoreHandle);
    DBG_SEP(); DBG_ARG_INT("ReleaseCount", ReleaseCount);
    DBG_SEP(); DBG_ARG_HEX("PreviousCount", PreviousCount);
    DBG_END_ARGS();
    long long before;

    if (ReleaseCount <= 0) return STATUS_INVALID_PARAMETER;
    before = myos_sync_ctl(MYOS_SYNC_SEM_RELEASE, (int)(intptr_t)SemaphoreHandle, ReleaseCount);
    if (before < 0) return before == -2 ? STATUS_SEMAPHORE_LIMIT_EXCEEDED : before == -3 ? STATUS_OBJECT_TYPE_MISMATCH : STATUS_INVALID_HANDLE;
    if (PreviousCount) *PreviousCount = (LONG)before;
    for (LONG i = 0; i < ReleaseCount && i < 64; i++) wait_packet_complete_direct_target(SemaphoreHandle);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtWaitForSingleObject — Wait on a handle
 * -------------------------------------------------------------------------- */
/* [LONGWAIT] diagnostic: report waits that took longer than
 * MYOS_LONGWAIT_MS (default 2 s) with the handle, timeout, result and the
 * caller's return address, to find lost wakeups that only recover through a
 * timeout.  Compile-time switch; costs one monotonic clock read per wait. */
#ifndef MYOS_LONGWAIT_MS
#define MYOS_LONGWAIT_MS 0x7fffffff   /* diagnostic off; e.g. 2000 to log waits > 2 s */
#endif
static void longwait_report(const char *what, int n, HANDLE h0, PLARGE_INTEGER Timeout,
                            NTSTATUS st, uint64_t t0, void *ra)
{
    uint64_t dt = (myos_timer_get_monotonic_us() - t0) / 1000;
    static int logged;
    if (dt < MYOS_LONGWAIT_MS || logged >= 400) return;
    logged++;
    char line[420];
    int len;
    long long tmo = Timeout ? (long long)Timeout->QuadPart : 0;
    len = _snprintf(line, sizeof(line), "[LONGWAIT] %s pid=%d tid=%d n=%d h0=%p ms=%llu timeout=%s%lld status=0x%x ra=%p st=",
              what, myos_get_pid(), myos_thread_self(), n, h0, (unsigned long long)dt,
              Timeout ? "" : "INFINITE", Timeout ? -tmo / 10000 : 0LL, (unsigned)st, ra);
    /* crude backtrace: code-looking qwords on the caller's stack (PE images
     * live at 0x10000000..0x4fffffff), bounded by the TEB stack base */
    {
        uint8_t *teb = NULL;
        uintptr_t *sp = (uintptr_t *)__builtin_frame_address(0);
        uintptr_t *top;
        int found = 0;
        teb = (uint8_t *)myos_arch_teb_self();
        top = teb ? *(uintptr_t **)(teb + 0x08) : NULL;
        if (top && top > sp && (uintptr_t)(top - sp) > 1024) top = sp + 1024;
        if (len > 0 && top)
            for (; sp < top && found < 12 && len < (int)sizeof(line) - 16; sp++) {
                uintptr_t v = *sp;
                if (v >= 0x10000000 && v < 0x50000000) {
                    len += _snprintf(line + len, sizeof(line) - len, "%lx,", (unsigned long)v);
                    found++;
                }
            }
        if (len > 0 && len < (int)sizeof(line) - 2) { line[len++] = '\n'; line[len] = 0; }
        line[sizeof(line) - 1] = 0;
    }
    myos_print(line);
}

static NTSTATUS NtWaitForSingleObject_impl(HANDLE Handle, UCHAR Alertable, PLARGE_INTEGER Timeout);
/* Named-object trace: `set MYOS_NSYNC_TRACE=1`, or the file C:\MYOS\NSYNC.TRACE for processes that
 * inherit no environment (services).  One line per create / open of a named event, mutex or
 * semaphore, per SetEvent / ResetEvent / ReleaseMutex on one, and per wait that includes one
 * (begin with the timeout, end with the status and the time it took):
 *   [NSYNC] t=<ms> pid P tid T <op> 'name' ...
 * For protocols between processes that only show as "nothing happens" (Office's Click-to-Run
 * client and service). */
static sync_named_handle_track_t *sync_named_handle_find(HANDLE handle);
static int nsync_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = myos_dbgenv("MYOS_NSYNC_TRACE");
        on = (v && v[0] == '1') || myos_file_size("C:\\MYOS\\NSYNC.TRACE") >= 0;
    }
    return on;
}
static void nsync_log(const char *op, HANDLE h, const char *name, long long a, long long b)
{
    char line[300];
    int n = snprintf(line, sizeof(line), "[NSYNC] t=%llu pid %u tid %u %s '%s' h=%p a=%lld b=%lld",
                     (unsigned long long)(myos_timer_get_monotonic_us() / 1000ULL), (unsigned)myos_get_pid(),
                     (unsigned)myos_thread_self(), op, name ? name : "", h, a, b);
    if (n > 0 && n < (int)sizeof(line) - 2) { line[n++] = 10; line[n] = 0; myos_print(line); }
}
static void nsync_handle(const char *op, HANDLE h, long long a, long long b)
{
    sync_named_handle_track_t *t;
    if (!nsync_on()) return;
    t = sync_named_handle_find(h);
    if (t) nsync_log(op, h, t->name, a, b);
}
static long long nsync_timeout_ms(PLARGE_INTEGER Timeout)
{
    if (!Timeout) return -1;
    return Timeout->QuadPart < 0 ? -Timeout->QuadPart / 10000 : -2;      /* -2: an absolute time */
}

/* `set MYOS_WAIT_TRACE=1`: every wait without a time limit is named when it begins (handle,
 * kernel type, caller) - for a program that sits in WaitForSingleObject for ever */
static int wait_trace_on(void)
{
    static int on = -1;
    if (on < 0) { const char *v = myos_dbgenv("MYOS_WAIT_TRACE"); on = (v && v[0] == '1') ? 1 : 0; }
    return on;
}
static void wait_trace(const char *kind, ULONG count, HANDLE *handles, void *caller)
{
    char line[260];
    int n = snprintf(line, sizeof(line), "[WAITINF] pid %u tid %u %s count %u caller %p:",
                     (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), kind, (unsigned)count, caller);
    for (ULONG i = 0; i < count && i < 6 && n < (int)sizeof(line) - 40; i++)
        n += snprintf(line + n, sizeof(line) - n, " %p(type %d id %d)", handles[i], myos_handle_get_type((int)(intptr_t)handles[i]),
                      myos_handle_get_id((int)(intptr_t)handles[i]));
    if (n < (int)sizeof(line) - 2) { line[n++] = 10; line[n] = 0; }
    myos_print(line);
}

NTSTATUS __stdcall NtWaitForSingleObject(
    HANDLE Handle,
    UCHAR Alertable,
    PLARGE_INTEGER Timeout)
{
    uint64_t t0 = myos_timer_get_monotonic_us();
    if (!Timeout && wait_trace_on()) wait_trace("single", 1, &Handle, __builtin_return_address(0));
    nsync_handle("wait-begin", Handle, nsync_timeout_ms(Timeout), 0);
    NTSTATUS st = NtWaitForSingleObject_impl(Handle, Alertable, Timeout);
    nsync_handle("wait-end", Handle, (long long)(unsigned)st, (long long)((myos_timer_get_monotonic_us() - t0) / 1000ULL));
    longwait_report("single", 1, Handle, Timeout, st, t0, __builtin_return_address(0));
    if (st != STATUS_SUCCESS && st != STATUS_TIMEOUT && st != STATUS_USER_APC && st != STATUS_ALERTED &&
        st != STATUS_ABANDONED_WAIT_0) {
        /* a wait that fails outright (WAIT_FAILED) is usually fatal for the caller: name it */
        static LONG logged;
        if (__sync_add_and_fetch(&logged, 1) <= 12) {
            char line[200];
            intptr_t v = (intptr_t)Handle;
            _snprintf(line, sizeof(line) - 1, "[NTWAIT] pid %d tid %d handle %p (kernel type %d) -> status 0x%08lx (caller %p)\n",
                      (int)myos_get_pid(), (int)myos_thread_self(), Handle,
                      (v > 0 && v < 0x10000) ? myos_handle_get_type((int)v) : -1, (unsigned long)st, __builtin_return_address(0));
            line[sizeof(line) - 1] = 0;
            myos_print(line);
            { extern void ntdll_close_history_dump(HANDLE); ntdll_close_history_dump(Handle); }
        }
    }
    return st;
}

static NTSTATUS NtWaitForSingleObject_impl(
    HANDLE Handle,
    UCHAR Alertable,
    PLARGE_INTEGER Timeout)
{
    uint64_t wait_start_us = myos_timer_get_monotonic_us();
    void *caller = __builtin_return_address(0);
    HANDLE original_handle = Handle;
    int wait_ms = -1;
    int32_t srv_timeout_ms = -1;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWaitForSingleObject");
    DBG_ARG_HEX("Handle", Handle);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();

    decode_wait_timeout(Timeout, &wait_ms, &srv_timeout_ms);
    (void)srv_timeout_ms;

    {
        extern int ntdll_map_wait_handle(HANDLE, HANDLE *);
        HANDLE mapped = NULL;
        if (ntdll_map_wait_handle(Handle, &mapped))
            Handle = mapped;
    }

    log_blocking_wait_begin("NtWaitForSingleObject", 1, wait_ms,
                            Alertable, 1, original_handle, Handle, caller);
    log_mutex_probe("wait-begin", Handle, -1, wait_ms, STATUS_SUCCESS, 0,
                    NULL, caller);
    status = wait_single_mapped_handle(Handle, Alertable, Timeout);
    log_mutex_probe(NT_SUCCESS(status) ? "wait-acquired" : "wait-done",
                    Handle, -1, wait_ms, status, 0, NULL, caller);
    log_wait_probe("NtWaitForSingleObject", 1, wait_ms, status,
                   original_handle, Handle, caller);
    log_slow_wait("NtWaitForSingleObject", 1, wait_ms, status, wait_start_us,
                  Alertable, 1, original_handle, Handle, caller);
    return status;
}

/* --------------------------------------------------------------------------
 * NtWaitForMultipleObjects — Wait on multiple handles
 * -------------------------------------------------------------------------- */
static NTSTATUS NtWaitForMultipleObjects_impl(ULONG Count, HANDLE *Handles, ULONG WaitType,
                                              UCHAR Alertable, PLARGE_INTEGER Timeout);
NTSTATUS __stdcall NtWaitForMultipleObjects(
    ULONG Count,
    HANDLE *Handles,
    ULONG WaitType,
    UCHAR Alertable,
    PLARGE_INTEGER Timeout)
{
    if (!Timeout && Handles && wait_trace_on()) wait_trace("multi", Count, Handles, __builtin_return_address(0));
    uint64_t t0 = myos_timer_get_monotonic_us();
    if (Handles && nsync_on()) for (ULONG i = 0; i < Count && i < 16; i++) nsync_handle("mwait-begin", Handles[i], nsync_timeout_ms(Timeout), (long long)i);
    NTSTATUS st = NtWaitForMultipleObjects_impl(Count, Handles, WaitType, Alertable, Timeout);
    if (Handles && nsync_on()) for (ULONG i = 0; i < Count && i < 16; i++) nsync_handle("mwait-end", Handles[i], (long long)(unsigned)st, (long long)((myos_timer_get_monotonic_us() - t0) / 1000ULL));
    longwait_report("multi", (int)Count, (Handles && Count) ? Handles[0] : NULL, Timeout, st, t0,
                    __builtin_return_address(0));
    if (((ULONG)st >= Count && st != STATUS_TIMEOUT && st != STATUS_USER_APC && st != STATUS_ALERTED &&
         !((ULONG)st >= 0x80 && (ULONG)st < 0x80 + Count)) && Handles && Count) {
        /* a wait on several objects that fails outright: name the handles (first 12 per process) */
        static LONG logged;
        if (__sync_add_and_fetch(&logged, 1) <= 12) {
            char line[240];
            int n = _snprintf(line, sizeof(line) - 1, "[NTWAIT] pid %d tid %d multi count %u -> status 0x%08lx handles",
                              (int)myos_get_pid(), (int)myos_thread_self(), (unsigned)Count, (unsigned long)st);
            for (ULONG i = 0; i < Count && i < 8 && n > 0 && n < (int)sizeof(line) - 24; i++)
                n += _snprintf(line + n, sizeof(line) - 1 - n, " %p", Handles[i]);
            if (n > 0 && n < (int)sizeof(line) - 2) { line[n++] = 10; line[n] = 0; }
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    return st;
}

static NTSTATUS NtWaitForMultipleObjects_impl(
    ULONG Count,
    HANDLE *Handles,
    ULONG WaitType,   /* 0 = WaitAll, 1 = WaitAny */
    UCHAR Alertable,
    PLARGE_INTEGER Timeout)
{
    uint64_t wait_start_us = myos_timer_get_monotonic_us();
    void *caller = __builtin_return_address(0);
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWaitForMultipleObjects");
    DBG_ARG_UINT("Count", Count);
    DBG_SEP(); DBG_ARG_HEX("Handles", Handles);
    DBG_SEP(); DBG_ARG_UINT("WaitType", WaitType);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();

    if (!Handles || Count == 0 || Count > 64)
        return STATUS_INVALID_PARAMETER;

    int wait_ms = -1;
    int32_t srv_timeout_ms = -1;
    decode_wait_timeout(Timeout, &wait_ms, &srv_timeout_ms);

    {
        NTSTATUS apc = maybe_deliver_pending_apc(Alertable);
        if (apc != (NTSTATUS)0x7fffffff) return apc;
    }

    HANDLE mapped_handles[64];
    for (ULONG i = 0; i < Count; i++) {
        extern int ntdll_map_wait_handle(HANDLE, HANDLE *);
        HANDLE mapped = NULL;
        mapped_handles[i] = Handles[i];
        if (ntdll_map_wait_handle(Handles[i], &mapped))
            mapped_handles[i] = mapped;
        if (!mapped_handles[i]) {
            status = STATUS_INVALID_HANDLE;
            goto done;
        }
    }

    log_blocking_wait_begin_ex("NtWaitForMultipleObjects", Count, wait_ms,
                               Alertable, WaitType, Handles, caller);

    /* Detect an all-server-handles wait and dispatch it to the dispatcher
     * task. The server owns the wait queue and wakes us via our private
     * reply msgq, which supports real cross-task wake. */
    int all_srv = 1;
    int any_srv = 0;
    int any_wineserver_raw = 0;
    int any_thread_handle = 0;
    for (ULONG i = 0; i < Count; i++) {
        if (is_srv_handle(mapped_handles[i])) any_srv = 1;
        else if (is_wineserver_raw_handle(mapped_handles[i])) {
            any_wineserver_raw = 1;
            all_srv = 0;
        }
        else {
            all_srv = 0;
            if (ntdll_myos_resolve_thread_handle(mapped_handles[i], NULL))
                any_thread_handle = 1;
        }
    }
    if (all_srv && any_srv && !Alertable) {
        uint32_t srv_h[64];
        for (ULONG i = 0; i < Count; i++) srv_h[i] = srv_from_handle(mapped_handles[i]);
        int wait_all = (WaitType == 0) ? 1 : 0;
        int rc = win32srv_wait((int)Count, srv_h, wait_all, srv_timeout_ms);
        if (rc >= 0) {
            status = (NTSTATUS)rc;  /* WAIT_OBJECT_0 + idx */
            goto done;
        }
        if (rc == WSR_WAIT_TIMEOUT_RC) {
            status = STATUS_TIMEOUT;
            goto done;
        }
        status = STATUS_UNSUCCESSFUL;
        goto done;
    }
    /* Alertable waits must wake on a queued user APC, so route them through
     * the mixed-handle path that also waits on the per-thread APC handle. */
    if (any_srv || any_thread_handle || any_wineserver_raw || Alertable) {
        status = wait_mixed_handles(Count, mapped_handles, WaitType, Alertable, Timeout);
        goto done;
    }

    /* Convert HANDLE array to int array */
    int int_handles[64];
    for (ULONG i = 0; i < Count; i++)
        int_handles[i] = (int)(intptr_t)mapped_handles[i];

    int wait_all = (WaitType == 0) ? 1 : 0;
    int rc = myos_wait_multiple(int_handles, (int)Count, wait_all, wait_ms);

    if (rc >= 0) status = STATUS_SUCCESS + rc; /* WAIT_OBJECT_0 + index, STATUS_ABANDONED_WAIT_0 + index */
    else if (rc == -1) status = STATUS_TIMEOUT;
    else if (rc == MYOS_WAIT_TWICE) status = STATUS_INVALID_PARAMETER_MIX;
    else status = STATUS_UNSUCCESSFUL;

done:
    log_wait_probe("NtWaitForMultipleObjects", Count, wait_ms, status,
                   Handles[0], Count > 1 ? Handles[1] : NULL,
                   caller);
    log_slow_wait("NtWaitForMultipleObjects", Count, wait_ms, status, wait_start_us,
                  Alertable, WaitType, Handles[0], Count > 1 ? Handles[1] : NULL,
                  caller);
    return status;
}

/* --------------------------------------------------------------------------
 * NtSignalAndWaitForSingleObject
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtSignalAndWaitForSingleObject(
    HANDLE SignalHandle,
    HANDLE WaitHandle,
    UCHAR Alertable,
    PLARGE_INTEGER Timeout)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSignalAndWaitForSingleObject");
    DBG_ARG_HEX("SignalHandle", SignalHandle);
    DBG_SEP(); DBG_ARG_HEX("WaitHandle", WaitHandle);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();
    {
        NTSTATUS status = signal_object_handle(SignalHandle);
        if (!NT_SUCCESS(status)) return status;
    }
    return NtWaitForSingleObject(WaitHandle, Alertable, Timeout);
}

/* --------------------------------------------------------------------------
 * Keyed events — simplified stubs (used by Wine for SRW/condvar)
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtCreateKeyedEvent(
    HANDLE *KeyedEventHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG Flags)
{
    if (KeyedEventHandle) *KeyedEventHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateKeyedEvent");
    DBG_ARG_HEX("KeyedEventHandle", KeyedEventHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_END_ARGS();
    NTSTATUS status;
    if (!KeyedEventHandle) return STATUS_INVALID_PARAMETER;
    (void)Flags;

    {
        char name[260];
        int has_name = 0;
        int object_slot = -1;
        status = sync_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
        if (!NT_SUCCESS(status)) return status;
        if (has_name && sync_named_name_conflicts(name, NAMED_OBJ_KEYEDEVENT))
            return STATUS_OBJECT_TYPE_MISMATCH;

        if (has_name) {
            object_slot = keyed_event_find_named_object(name);
            if (object_slot >= 0) {
                myos_keyed_event_object_t *object = keyed_event_object_slot(object_slot);
                HANDLE handle;
                if (!object || !object->used) return STATUS_OBJECT_NAME_NOT_FOUND;
                object->refcount++;
                handle = allocate_keyed_event_handle(object_slot);
                if (handle == INVALID_HANDLE_VALUE) {
                    keyed_event_release_object(object_slot);
                    return STATUS_INSUFFICIENT_RESOURCES;
                }
                *KeyedEventHandle = handle;
                return STATUS_OBJECT_NAME_EXISTS;
            }
        }

        {
            int event_id = myos_event_create(0, 0);
            HANDLE handle;

            if (event_id < 0) return STATUS_NO_MEMORY;
            object_slot = allocate_keyed_event_object(event_id, has_name ? name : NULL);
            if (object_slot < 0) {
                myos_event_close(event_id);
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            handle = allocate_keyed_event_handle(object_slot);
            if (handle == INVALID_HANDLE_VALUE) {
                keyed_event_release_object(object_slot);
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            *KeyedEventHandle = handle;
            return STATUS_SUCCESS;
        }
    }
}

NTSTATUS __stdcall NtOpenKeyedEvent(
    HANDLE *KeyedEventHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (KeyedEventHandle) *KeyedEventHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;
    int object_slot;
    HANDLE handle;

    DBG_ENTER("NTDLL", "NtOpenKeyedEvent");
    DBG_ARG_HEX("KeyedEventHandle", KeyedEventHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();

    if (!KeyedEventHandle) return STATUS_INVALID_PARAMETER;
    status = sync_prepare_name(ObjectAttributes, 1, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (sync_named_name_conflicts(name, NAMED_OBJ_KEYEDEVENT)) return STATUS_OBJECT_TYPE_MISMATCH;

    object_slot = keyed_event_find_named_object(name);
    if (object_slot < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    {
        myos_keyed_event_object_t *object = keyed_event_object_slot(object_slot);
        if (!object || !object->used) return STATUS_OBJECT_NAME_NOT_FOUND;
        object->refcount++;
    }

    handle = allocate_keyed_event_handle(object_slot);
    if (handle == INVALID_HANDLE_VALUE) {
        keyed_event_release_object(object_slot);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *KeyedEventHandle = handle;
    return STATUS_SUCCESS;
}

/* Keyed events are a rendezvous between one waiter and one releaser that use
 * the same (object, key) pair. Handle 0 means the process-wide keyed event
 * that Wine's RtlRunOnce*, condition variables and critical sections use.
 * Each pending side parks in this table with a private event; the opposite
 * side removes the entry (under the lock) and signals that event. */
typedef struct _myos_keyed_rendezvous {
    int used;
    int is_waiter;          /* 1 = parked NtWaitForKeyedEvent, 0 = parked NtReleaseKeyedEvent */
    const void *object;     /* keyed event object, or MYOS_KEYED_GLOBAL for handle 0 */
    const void *key;
    int event_id;
} myos_keyed_rendezvous_t;

#define MYOS_KEYED_RENDEZVOUS_MAX 512
#define MYOS_KEYED_GLOBAL ((const void *)(uintptr_t)1)
static myos_keyed_rendezvous_t myos_keyed_rendezvous[MYOS_KEYED_RENDEZVOUS_MAX];
static volatile int myos_keyed_lock;

static void keyed_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&myos_keyed_lock, 1)) myos_task_yield();
}

static void keyed_lock_release(void)
{
    __sync_lock_release(&myos_keyed_lock);
}

static const void *keyed_event_resolve_object(HANDLE handle, NTSTATUS *status)
{
    myos_keyed_event_object_t *object;

    *status = STATUS_SUCCESS;
    if (!handle) return MYOS_KEYED_GLOBAL;
    object = get_keyed_event_object_from_handle(handle, NULL);
    if (!object) { *status = STATUS_INVALID_HANDLE; return NULL; }
    return object;
}

/* Common rendezvous: try to pair with a parked entry of the opposite side;
 * otherwise park ourselves and wait for the partner (or a timeout). */
static NTSTATUS keyed_event_rendezvous(const void *object, const void *key, int is_waiter,
                                       PLARGE_INTEGER Timeout)
{
    int wait_ms = -1;
    int32_t srv_ms = -1;
    int slot = -1;
    int event_id;
    int rc;

    decode_wait_timeout(Timeout, &wait_ms, &srv_ms);

    keyed_lock_acquire();
    for (int i = 0; i < MYOS_KEYED_RENDEZVOUS_MAX; i++) {
        myos_keyed_rendezvous_t *e = &myos_keyed_rendezvous[i];
        if (e->used && e->object == object && e->key == key && e->is_waiter != is_waiter) {
            int partner_event = e->event_id;
            memset(e, 0, sizeof(*e));
            keyed_lock_release();
            myos_event_set(partner_event);
            return STATUS_SUCCESS;
        }
    }
    if (wait_ms == 0) {
        keyed_lock_release();
        return STATUS_TIMEOUT;
    }
    event_id = myos_event_create(0, 0);
    if (event_id < 0) {
        keyed_lock_release();
        return STATUS_NO_MEMORY;
    }
    for (int i = 0; i < MYOS_KEYED_RENDEZVOUS_MAX; i++) {
        if (!myos_keyed_rendezvous[i].used) {
            myos_keyed_rendezvous[i].used = 1;
            myos_keyed_rendezvous[i].is_waiter = is_waiter;
            myos_keyed_rendezvous[i].object = object;
            myos_keyed_rendezvous[i].key = key;
            myos_keyed_rendezvous[i].event_id = event_id;
            slot = i;
            break;
        }
    }
    keyed_lock_release();
    if (slot < 0) {
        myos_event_close(event_id);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    rc = myos_event_wait(event_id, wait_ms);
    if (rc != 0) {
        /* Timed out: withdraw the entry unless a partner consumed it meanwhile. */
        int consumed;
        keyed_lock_acquire();
        consumed = !myos_keyed_rendezvous[slot].used ||
                   myos_keyed_rendezvous[slot].event_id != event_id;
        if (!consumed) memset(&myos_keyed_rendezvous[slot], 0, sizeof(myos_keyed_rendezvous[slot]));
        keyed_lock_release();
        if (consumed) myos_event_wait(event_id, -1);
        myos_event_close(event_id);
        return consumed ? STATUS_SUCCESS : STATUS_TIMEOUT;
    }
    myos_event_close(event_id);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReleaseKeyedEvent(
    HANDLE KeyedEventHandle, PVOID Key, UCHAR Alertable, PLARGE_INTEGER Timeout)
{
    NTSTATUS status;
    const void *object;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtReleaseKeyedEvent");
    DBG_ARG_HEX("KeyedEventHandle", KeyedEventHandle);
    DBG_SEP(); DBG_ARG_HEX("Key", Key);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();
    (void)Alertable;
    if ((uintptr_t)Key & 1) return STATUS_INVALID_PARAMETER;
    object = keyed_event_resolve_object(KeyedEventHandle, &status);
    if (!object) return status;
    return keyed_event_rendezvous(object, Key, 0, Timeout);
}

NTSTATUS __stdcall NtWaitForKeyedEvent(
    HANDLE KeyedEventHandle, PVOID Key, UCHAR Alertable, PLARGE_INTEGER Timeout)
{
    NTSTATUS status;
    const void *object;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWaitForKeyedEvent");
    DBG_ARG_HEX("KeyedEventHandle", KeyedEventHandle);
    DBG_SEP(); DBG_ARG_HEX("Key", Key);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();
    (void)Alertable;
    if ((uintptr_t)Key & 1) return STATUS_INVALID_PARAMETER;
    object = keyed_event_resolve_object(KeyedEventHandle, &status);
    if (!object) return status;
    return keyed_event_rendezvous(object, Key, 1, Timeout);
}

/* --------------------------------------------------------------------------
 * Critical Sections — Use MyOS mutexes underneath
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall RtlInitializeCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitializeCriticalSection"); DBG_ARG_HEX("crit", crit); DBG_END_ARGS();
    if (!crit) return STATUS_INVALID_PARAMETER;
    memset(crit, 0, sizeof(*crit));
    crit->LockCount = -1;
    crit->RecursionCount = 0;
    crit->OwningThread = NULL;
    /* Create a MyOS mutex and store handle in LockSemaphore */
    int h = myos_mutex_create();
    crit->LockSemaphore = (HANDLE)(intptr_t)h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlInitializeCriticalSectionEx(
    RTL_CRITICAL_SECTION *crit, ULONG spincount, ULONG flags)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitializeCriticalSectionEx");
    DBG_ARG_HEX("crit", crit);
    DBG_SEP(); DBG_ARG_UINT("spincount", spincount);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_END_ARGS();
    (void)spincount; (void)flags;
    return RtlInitializeCriticalSection(crit);
}

NTSTATUS __stdcall RtlInitializeCriticalSectionAndSpinCount(
    RTL_CRITICAL_SECTION *crit, ULONG spincount)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitializeCriticalSectionAndSpinCount"); DBG_ARG_HEX("crit", crit); DBG_SEP(); DBG_ARG_UINT("spincount", spincount); DBG_END_ARGS();
    (void)spincount;
    return RtlInitializeCriticalSection(crit);
}

NTSTATUS __stdcall RtlDeleteCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlDeleteCriticalSection"); DBG_ARG_HEX("crit", crit); DBG_END_ARGS();
    if (!crit) return STATUS_INVALID_PARAMETER;
    int h = (int)(intptr_t)crit->LockSemaphore;
    if (h > 0) myos_handle_close(h);
    memset(crit, 0, sizeof(*crit));
    crit->LockCount = -1;
    return STATUS_SUCCESS;
}

static HANDLE rtl_current_thread_id(void)
{
    /* TEB first: critical sections are taken constantly; myos_thread_self is a syscall */
    uintptr_t fast = sync_fast_tid();
    int tid;
    if (fast) return (HANDLE)fast;
    tid = myos_thread_self();
    if (tid > 0) { uintptr_t v = (uintptr_t)tid; myos_arch_set_fast_tid(v); }
    if (tid > 0) return (HANDLE)(ULONG_PTR)tid;
    return (HANDLE)(ULONG_PTR)myos_get_pid();
}

NTSTATUS __stdcall RtlEnterCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlEnterCriticalSection"); DBG_ARG_HEX("crit", crit); DBG_END_ARGS();
    if (!crit) return STATUS_INVALID_PARAMETER;

    HANDLE tid = rtl_current_thread_id();

    /* Recursive entry: same thread already owns this section */
    if (crit->OwningThread == tid) {
        crit->RecursionCount++;
        crit->LockCount++;
        return STATUS_SUCCESS;
    }

    /* First entry: acquire the underlying mutex */
    int h = (int)(intptr_t)crit->LockSemaphore;
    log_critical_section_probe("enter-wait", crit, __builtin_return_address(0));
    if (h > 0) myos_mutex_lock(h);
    crit->OwningThread = tid;
    crit->RecursionCount = 1;
    crit->LockCount++;
    log_critical_section_probe("enter-done", crit, __builtin_return_address(0));
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlLeaveCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlLeaveCriticalSection"); DBG_ARG_HEX("crit", crit); DBG_END_ARGS();
    if (!crit) return STATUS_INVALID_PARAMETER;

    crit->RecursionCount--;
    if (crit->RecursionCount <= 0) {
        /* Fully released — unlock the mutex */
        crit->RecursionCount = 0;
        crit->OwningThread = NULL;
        crit->LockCount--;
        int h = (int)(intptr_t)crit->LockSemaphore;
        if (h > 0) myos_mutex_unlock(h);
    } else {
        crit->LockCount--;
    }
    return STATUS_SUCCESS;
}

UCHAR __stdcall RtlTryEnterCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlTryEnterCriticalSection"); DBG_ARG_HEX("crit", crit); DBG_END_ARGS();
    if (!crit) return 0;

    HANDLE tid = rtl_current_thread_id();

    /* Already owned by this thread — recursive entry */
    if (crit->OwningThread == tid) {
        crit->RecursionCount++;
        crit->LockCount++;
        return 1;
    }

    int h = (int)(intptr_t)crit->LockSemaphore;
    if (h > 0) {
        int rc = myos_mutex_trylock(h);
        if (rc == 0) {
            crit->OwningThread = tid;
            crit->RecursionCount = 1;
            crit->LockCount++;
            return 1;
        }
    }
    return 0;
}

/* --------------------------------------------------------------------------
 * SRW Locks — Simplified using MyOS mutexes
 * -------------------------------------------------------------------------- */
void __stdcall RtlInitializeSRWLock(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitializeSRWLock"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    if (lock) {
        int h = myos_mutex_create();
        lock->Ptr = (PVOID)(intptr_t)h;
    }
}

void __stdcall RtlAcquireSRWLockExclusive(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAcquireSRWLockExclusive"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    if (lock) {
        int h = (int)(intptr_t)lock->Ptr;
        if (h > 0) myos_mutex_lock(h);
    }
}

void __stdcall RtlReleaseSRWLockExclusive(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlReleaseSRWLockExclusive"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    if (lock) {
        int h = (int)(intptr_t)lock->Ptr;
        if (h > 0) myos_mutex_unlock(h);
    }
}

void __stdcall RtlAcquireSRWLockShared(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAcquireSRWLockShared"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    /* No reader/writer distinction — use exclusive */
    RtlAcquireSRWLockExclusive(lock);
}

void __stdcall RtlReleaseSRWLockShared(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlReleaseSRWLockShared"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    RtlReleaseSRWLockExclusive(lock);
}

UCHAR __stdcall RtlTryAcquireSRWLockExclusive(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlTryAcquireSRWLockExclusive"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    if (lock) {
        int h = (int)(intptr_t)lock->Ptr;
        if (h > 0) return (myos_mutex_trylock(h) == 0) ? 1 : 0;
    }
    return 0;
}

UCHAR __stdcall RtlTryAcquireSRWLockShared(RTL_SRWLOCK *lock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlTryAcquireSRWLockShared"); DBG_ARG_HEX("lock", lock); DBG_END_ARGS();
    return RtlTryAcquireSRWLockExclusive(lock);
}

/* --------------------------------------------------------------------------
 * Condition Variables — Using MyOS condvar support
 * -------------------------------------------------------------------------- */
void __stdcall RtlInitializeConditionVariable(RTL_CONDITION_VARIABLE *cv)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitializeConditionVariable"); DBG_ARG_HEX("cv", cv); DBG_END_ARGS();
    if (cv) {
        int h = myos_cond_create();
        cv->Ptr = (PVOID)(intptr_t)h;
    }
}

NTSTATUS __stdcall RtlSleepConditionVariableCS(
    RTL_CONDITION_VARIABLE *cv,
    RTL_CRITICAL_SECTION *crit,
    PLARGE_INTEGER Timeout)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSleepConditionVariableCS");
    DBG_ARG_HEX("cv", cv);
    DBG_SEP(); DBG_ARG_HEX("crit", crit);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();
    if (!cv || !crit) return STATUS_INVALID_PARAMETER;

    uint32_t ms = INFINITE;
    if (Timeout) {
        int64_t interval = Timeout->QuadPart;
        if (interval < 0) ms = (uint32_t)((-interval) / 10000);
        else if (interval == 0) ms = 0;
    }

    int cv_h = (int)(intptr_t)cv->Ptr;
    int mtx_h = (int)(intptr_t)crit->LockSemaphore;

    int rc = myos_cond_wait_timeout(cv_h, mtx_h, ms);
    if (rc == -2) return STATUS_TIMEOUT;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlSleepConditionVariableSRW(
    RTL_CONDITION_VARIABLE *cv,
    RTL_SRWLOCK *lock,
    PLARGE_INTEGER Timeout,
    ULONG Flags)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSleepConditionVariableSRW");
    DBG_ARG_HEX("cv", cv);
    DBG_SEP(); DBG_ARG_HEX("lock", lock);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_END_ARGS();
    (void)Flags;
    if (!cv || !lock) return STATUS_INVALID_PARAMETER;

    uint32_t ms = INFINITE;
    if (Timeout) {
        int64_t interval = Timeout->QuadPart;
        if (interval < 0) ms = (uint32_t)((-interval) / 10000);
        else if (interval == 0) ms = 0;
    }

    int cv_h = (int)(intptr_t)cv->Ptr;
    int mtx_h = (int)(intptr_t)lock->Ptr;

    int rc = myos_cond_wait_timeout(cv_h, mtx_h, ms);
    if (rc == -2) return STATUS_TIMEOUT;
    return STATUS_SUCCESS;
}

void __stdcall RtlWakeConditionVariable(RTL_CONDITION_VARIABLE *cv)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlWakeConditionVariable"); DBG_ARG_HEX("cv", cv); DBG_END_ARGS();
    if (cv) {
        int h = (int)(intptr_t)cv->Ptr;
        if (h > 0) myos_cond_signal(h);
    }
}

void __stdcall RtlWakeAllConditionVariable(RTL_CONDITION_VARIABLE *cv)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlWakeAllConditionVariable"); DBG_ARG_HEX("cv", cv); DBG_END_ARGS();
    if (cv) {
        int h = (int)(intptr_t)cv->Ptr;
        if (h > 0) myos_cond_broadcast(h);
    }
}

/* --------------------------------------------------------------------------
 * Init-once — Simple compare-and-swap based implementation
 * -------------------------------------------------------------------------- */
void __stdcall RtlInitOnceInitialize(RTL_RUN_ONCE *once)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitOnceInitialize"); DBG_ARG_HEX("once", once); DBG_END_ARGS();
    if (once) once->Ptr = NULL;
}

#define INIT_ONCE_DONE     ((PVOID)(intptr_t)2)
#define INIT_ONCE_PENDING  ((PVOID)(intptr_t)1)

NTSTATUS __stdcall RtlInitOnceBeginInitialize(
    RTL_RUN_ONCE *once, ULONG flags, UCHAR *pending, PVOID *context)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitOnceBeginInitialize");
    DBG_ARG_HEX("once", once);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("pending", pending);
    DBG_SEP(); DBG_ARG_HEX("context", context);
    DBG_END_ARGS();
    (void)flags; (void)context;
    if (!once || !pending) return STATUS_INVALID_PARAMETER;

    if (once->Ptr == INIT_ONCE_DONE) {
        *pending = 0;
        return STATUS_SUCCESS;
    }
    if (once->Ptr == NULL) {
        once->Ptr = INIT_ONCE_PENDING;
        *pending = 1;
        return STATUS_PENDING;
    }
    /* Another thread is initializing — spin-wait */
    while (once->Ptr == INIT_ONCE_PENDING) {
        myos_task_yield();
    }
    *pending = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlInitOnceComplete(RTL_RUN_ONCE *once, ULONG flags, PVOID context)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitOnceComplete");
    DBG_ARG_HEX("once", once);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("context", context);
    DBG_END_ARGS();
    (void)flags; (void)context;
    if (!once) return STATUS_INVALID_PARAMETER;
    once->Ptr = INIT_ONCE_DONE;
    return STATUS_SUCCESS;
}

typedef UCHAR (__stdcall *PRTL_RUN_ONCE_INIT_FN)(RTL_RUN_ONCE *, PVOID, PVOID *);

NTSTATUS __stdcall RtlInitOnceExecuteOnce(
    RTL_RUN_ONCE *once, PRTL_RUN_ONCE_INIT_FN func, PVOID parameter, PVOID *context)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitOnceExecuteOnce");
    DBG_ARG_HEX("once", once);
    DBG_SEP(); DBG_ARG_HEX("func", func);
    DBG_SEP(); DBG_ARG_HEX("parameter", parameter);
    DBG_SEP(); DBG_ARG_HEX("context", context);
    DBG_END_ARGS();
    if (!once || !func) return STATUS_INVALID_PARAMETER;

    if (once->Ptr == INIT_ONCE_DONE) return STATUS_SUCCESS;

    UCHAR pending = 0;
    NTSTATUS status = RtlInitOnceBeginInitialize(once, 0, &pending, context);
    if (pending) {
        if (func(once, parameter, context)) {
            RtlInitOnceComplete(once, 0, context ? *context : NULL);
        } else {
            once->Ptr = NULL; /* Failed — allow retry */
            return STATUS_UNSUCCESSFUL;
        }
    }
    return STATUS_SUCCESS;
}

void __stdcall RtlRunOnceInitialize(RTL_RUN_ONCE *once)
{
    RtlInitOnceInitialize(once);
}

ULONG __stdcall RtlRunOnceBeginInitialize(RTL_RUN_ONCE *once, ULONG flags, PVOID *context)
{
    UCHAR pending = 0;
    NTSTATUS status = RtlInitOnceBeginInitialize(once, flags, &pending, context);
    if (status == STATUS_PENDING) return STATUS_PENDING;
    return status;
}

ULONG __stdcall RtlRunOnceComplete(RTL_RUN_ONCE *once, ULONG flags, PVOID context)
{
    return RtlInitOnceComplete(once, flags, context);
}

ULONG __stdcall RtlRunOnceExecuteOnce(
    RTL_RUN_ONCE *once, PRTL_RUN_ONCE_INIT_FN func, PVOID parameter, PVOID *context)
{
    return RtlInitOnceExecuteOnce(once, func, parameter, context);
}

void __stdcall RtlInitializeSListHead(PSLIST_HEADER list)
{
    if (!list) return;
    list->Next = NULL;
    list->Depth = 0;
    list->Sequence = 0;
}

USHORT __stdcall RtlQueryDepthSList(PSLIST_HEADER list)
{
    return list ? list->Depth : 0;
}

PSLIST_ENTRY __stdcall RtlFirstEntrySList(const SLIST_HEADER *list)
{
    return list ? list->Next : NULL;
}

PSLIST_ENTRY __stdcall RtlInterlockedFlushSList(PSLIST_HEADER list)
{
    PSLIST_ENTRY first;
    if (!list) return NULL;
    first = list->Next;
    list->Next = NULL;
    list->Depth = 0;
    list->Sequence++;
    return first;
}

PSLIST_ENTRY __stdcall RtlInterlockedPushEntrySList(PSLIST_HEADER list, PSLIST_ENTRY entry)
{
    PSLIST_ENTRY old;
    if (!list || !entry) return NULL;
    old = list->Next;
    entry->Next = old;
    list->Next = entry;
    list->Depth++;
    list->Sequence++;
    return old;
}

PSLIST_ENTRY __stdcall RtlInterlockedPopEntrySList(PSLIST_HEADER list)
{
    PSLIST_ENTRY first;
    if (!list) return NULL;
    first = list->Next;
    if (first) {
        list->Next = first->Next;
        if (list->Depth) list->Depth--;
        list->Sequence++;
    }
    return first;
}

PSLIST_ENTRY __stdcall RtlInterlockedPushListSListEx(
    PSLIST_HEADER list, PSLIST_ENTRY first, PSLIST_ENTRY last, ULONG count)
{
    PSLIST_ENTRY old;
    if (!list || !first || !last) return NULL;
    old = list->Next;
    last->Next = old;
    list->Next = first;
    list->Depth = (USHORT)(list->Depth + count);
    list->Sequence++;
    return old;
}

PSLIST_ENTRY __attribute__((fastcall)) RtlInterlockedPushListSList(
    PSLIST_HEADER list, PSLIST_ENTRY first, PSLIST_ENTRY last, ULONG count)
{
    return RtlInterlockedPushListSListEx(list, first, last, count);
}

ULONG __stdcall RtlSetCriticalSectionSpinCount(RTL_CRITICAL_SECTION *crit, ULONG spincount)
{
    ULONG old = 0;
    if (!crit) return 0;
    old = (ULONG)crit->SpinCount;
    crit->SpinCount = spincount;
    return old;
}

BOOL __stdcall RtlIsCriticalSectionLocked(RTL_CRITICAL_SECTION *crit)
{
    return crit && crit->RecursionCount > 0;
}

BOOL __stdcall RtlIsCriticalSectionLockedByThread(RTL_CRITICAL_SECTION *crit)
{
    return crit && crit->RecursionCount > 0;
}

NTSTATUS __stdcall RtlpWaitForCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    return RtlEnterCriticalSection(crit);
}

NTSTATUS __stdcall RtlpUnWaitCriticalSection(RTL_CRITICAL_SECTION *crit)
{
    return RtlLeaveCriticalSection(crit);
}

#ifdef MYOS_USE_BACKEND_WAITONADDRESS
NTSTATUS __stdcall RtlWaitOnAddress(const void *addr, const void *cmp, SIZE_T size,
    const LARGE_INTEGER *timeout)
{
    uint32_t ms = INFINITE;
    if (!addr || !cmp) return STATUS_INVALID_PARAMETER;
    if (timeout) {
        int64_t interval = timeout->QuadPart;
        if (interval < 0) ms = (uint32_t)((-interval) / 10000);
        else if (interval == 0) ms = 0;
    }
    while (memcmp(addr, cmp, size) == 0) {
        if (ms == 0) return STATUS_TIMEOUT;
        myos_task_yield();
        if (ms != INFINITE && ms > 0) ms--;
    }
    return STATUS_SUCCESS;
}

void __stdcall RtlWakeAddressSingle(const void *addr)
{
    (void)addr;
}

void __stdcall RtlWakeAddressAll(const void *addr)
{
    (void)addr;
}
#endif

void __stdcall RtlInitializeResource(LPRTL_RWLOCK rwl)
{
    if (!rwl) return;
    rwl->mutex = (HANDLE)(intptr_t)myos_mutex_create();
    rwl->owners = 0;
}

void __stdcall RtlDeleteResource(LPRTL_RWLOCK rwl)
{
    if (!rwl) return;
    if ((int)(intptr_t)rwl->mutex > 0) myos_handle_close((int)(intptr_t)rwl->mutex);
    rwl->mutex = NULL;
    rwl->owners = 0;
}

UCHAR __stdcall RtlAcquireResourceExclusive(LPRTL_RWLOCK rwl, UCHAR fWait)
{
    int h;
    (void)fWait;
    if (!rwl) return 0;
    h = (int)(intptr_t)rwl->mutex;
    if (h > 0) myos_mutex_lock(h);
    rwl->owners = 1;
    return 1;
}

UCHAR __stdcall RtlAcquireResourceShared(LPRTL_RWLOCK rwl, UCHAR fWait)
{
    return RtlAcquireResourceExclusive(rwl, fWait);
}

void __stdcall RtlReleaseResource(LPRTL_RWLOCK rwl)
{
    int h;
    if (!rwl) return;
    h = (int)(intptr_t)rwl->mutex;
    rwl->owners = 0;
    if (h > 0) myos_mutex_unlock(h);
}

void __stdcall RtlDumpResource(LPRTL_RWLOCK rwl)
{
    (void)rwl;
}

NTSTATUS __stdcall RtlInitBarrier(RTL_BARRIER *barrier, LONG thread_count, LONG spin_count)
{
    (void)spin_count;
    if (!barrier || thread_count <= 0) return STATUS_INVALID_PARAMETER;
    barrier->total_thread_count = thread_count;
    barrier->reached_thread_count = 0;
    barrier->reserved = 0;
    return STATUS_SUCCESS;
}

void __stdcall RtlDeleteBarrier(RTL_BARRIER *barrier)
{
    if (!barrier) return;
    barrier->total_thread_count = 0;
    barrier->reached_thread_count = 0;
}

UCHAR __stdcall RtlBarrier(RTL_BARRIER *barrier, ULONG flags)
{
    (void)flags;
    if (!barrier || barrier->total_thread_count <= 0) return 0;
    barrier->reached_thread_count++;
    while (barrier->reached_thread_count < barrier->total_thread_count) myos_task_yield();
    return 1;
}

/* --------------------------------------------------------------------------
 * I/O Completion Ports — in-process implementation for threadpool support
 * --------------------------------------------------------------------------
 * MyOS kernel has IOCP (iocp.h) but it's not exposed via userland syscalls.
 * Wine's threadpool.c uses NtCreateIoCompletion/NtSetIoCompletion/NtRemoveIoCompletion
 * for its internal work queue. We implement a simple in-process queue using
 * MyOS events and mutexes.
 * -------------------------------------------------------------------------- */

/* Forward declarations for IOCP functions */
NTSTATUS __stdcall NtRemoveIoCompletion(HANDLE, PULONG_PTR, PULONG_PTR, void *, PLARGE_INTEGER);

NTSTATUS __stdcall NtCreateIoCompletion(
    HANDLE *IoCompletionHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG NumberOfConcurrentThreads)
{
    if (IoCompletionHandle) *IoCompletionHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateIoCompletion");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("NumberOfConcurrentThreads", NumberOfConcurrentThreads);
    DBG_END_ARGS();
    NTSTATUS status;
    (void)NumberOfConcurrentThreads;

    if (!IoCompletionHandle) return STATUS_INVALID_PARAMETER;

    {
        char object_name[260];
        char queue_name[32];
        int has_name = 0;
        int qid = -1;
        int object_slot = -1;
        HANDLE handle;
        status = sync_prepare_name(ObjectAttributes, 0, object_name, sizeof(object_name), &has_name);
        if (!NT_SUCCESS(status)) return status;
        if (has_name && sync_named_name_conflicts(object_name, NAMED_OBJ_IOCP))
            return STATUS_OBJECT_TYPE_MISMATCH;

        if (has_name) {
            object_slot = iocp_find_named_object(object_name);
            if (object_slot >= 0) {
                myos_iocp_object_t *object = iocp_object_slot(object_slot);
                if (!object || !object->used) return STATUS_OBJECT_NAME_NOT_FOUND;
                object->refcount++;
                handle = allocate_iocp_handle(object_slot);
                if (handle == INVALID_HANDLE_VALUE) {
                    iocp_release_object(object_slot);
                    return STATUS_INSUFFICIENT_RESOURCES;
                }
                *IoCompletionHandle = handle;
                return STATUS_OBJECT_NAME_EXISTS;
            }
        }

        if (!has_name) object_name[0] = '\0';
        build_private_iocp_queue_name(queue_name, sizeof(queue_name));
        qid = myos_msgq_create_ex(queue_name, MYOS_MSGQ_PORT);
        if (qid < 0) return STATUS_INSUFFICIENT_RESOURCES;

        object_slot = allocate_iocp_object(qid, queue_name, has_name ? object_name : NULL);
        if (object_slot < 0) {
            myos_msgq_close(qid);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        handle = allocate_iocp_handle(object_slot);
        if (handle == INVALID_HANDLE_VALUE) {
            iocp_release_object(object_slot);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        *IoCompletionHandle = handle;
        return STATUS_SUCCESS;
    }
}

NTSTATUS __stdcall NtOpenIoCompletion(
    HANDLE *IoCompletionHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (IoCompletionHandle) *IoCompletionHandle = 0;
    NTSTATUS status;
    char object_name[260];
    int has_name = 0;
    int object_slot;
    HANDLE handle;

    DBG_ENTER("NTDLL", "NtOpenIoCompletion");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();

    if (!IoCompletionHandle) return STATUS_INVALID_PARAMETER;
    status = sync_prepare_name(ObjectAttributes, 1, object_name, sizeof(object_name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_NOT_FOUND;
    if (sync_named_name_conflicts(object_name, NAMED_OBJ_IOCP)) return STATUS_OBJECT_TYPE_MISMATCH;

    object_slot = iocp_find_named_object(object_name);
    if (object_slot < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    {
        myos_iocp_object_t *object = iocp_object_slot(object_slot);
        if (!object || !object->used) return STATUS_OBJECT_NAME_NOT_FOUND;
        object->refcount++;
    }

    handle = allocate_iocp_handle(object_slot);
    if (handle == INVALID_HANDLE_VALUE) {
        iocp_release_object(object_slot);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *IoCompletionHandle = handle;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetIoCompletion(
    HANDLE IoCompletionHandle,
    ULONG_PTR Key,
    ULONG_PTR Value,
    NTSTATUS Status,
    ULONG BytesTransferred)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetIoCompletion");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_UINT("Key", Key);
    DBG_SEP(); DBG_ARG_UINT("Value", Value);
    DBG_SEP(); DBG_ARG_INT("Status", Status);
    DBG_SEP(); DBG_ARG_UINT("BytesTransferred", BytesTransferred);
    DBG_END_ARGS();
    {
        myos_iocp_object_t *object = get_iocp_object_from_handle(IoCompletionHandle, NULL);
        myos_iocp_packet_t packet;
        int rc;

        if (!object) return STATUS_INVALID_HANDLE;

        packet.key = Key;
        packet.value = Value;
        packet.status = Status;
        packet.bytes = BytesTransferred;

        rc = myos_msgq_try_send(object->qid, MYOS_IOCP_MSG_TYPE_PACKET, &packet, sizeof(packet));
        iocp_rlog_add('P', (uintptr_t)IoCompletionHandle, Key, Value, (int)Status, BytesTransferred, rc);
        return (rc >= 0) ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    }
}

NTSTATUS __stdcall NtRemoveIoCompletion(
    HANDLE IoCompletionHandle,
    PULONG_PTR KeyContext,
    PULONG_PTR ApcContext,
    void *IoStatusBlock,  /* PIO_STATUS_BLOCK */
    PLARGE_INTEGER Timeout)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtRemoveIoCompletion");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_HEX("KeyContext", KeyContext);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();
    {
        myos_iocp_packet_t packet;
        NTSTATUS status = wait_iocp_packet(IoCompletionHandle, &packet, NULL, 0, Timeout);

        if (status != STATUS_SUCCESS) return status;
        if (KeyContext) *KeyContext = packet.key;
        if (ApcContext) *ApcContext = packet.value;
        if (IoStatusBlock) {
            IO_STATUS_BLOCK *iosb = (IO_STATUS_BLOCK *)IoStatusBlock;
            iosb->Status = packet.status;
            iosb->Information = packet.bytes;
        }
        return STATUS_SUCCESS;
    }
}

#if 0
static NTSTATUS __stdcall NtRemoveIoCompletionEx_legacy_unused(
    HANDLE IoCompletionHandle,
    void *IoCompletionInformation, /* FILE_IO_COMPLETION_INFORMATION[] */
    ULONG Count,
    PULONG NumEntriesRemoved,
    PLARGE_INTEGER Timeout,
    UCHAR Alertable)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtRemoveIoCompletionEx");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_HEX("IoCompletionInformation", IoCompletionInformation);
    DBG_SEP(); DBG_ARG_UINT("Count", Count);
    DBG_SEP(); DBG_ARG_HEX("NumEntriesRemoved", NumEntriesRemoved);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_END_ARGS();
    (void)Alertable;

    if (!NumEntriesRemoved || Count == 0)
        return STATUS_INVALID_PARAMETER;

    /* Dequeue at least one entry, then drain remaining without blocking */
    NTSTATUS status;
    ULONG_PTR key, value;
    /* Use a local IO_STATUS_BLOCK-like struct */
    struct { NTSTATUS Status; ULONG_PTR Information; } iosb;

    status = NtRemoveIoCompletion(IoCompletionHandle, &key, &value, &iosb, Timeout);
    if (status != STATUS_SUCCESS) {
        *NumEntriesRemoved = 0;
        return status;
    }

    /* Store first entry — FILE_IO_COMPLETION_INFORMATION layout:
     * { ULONG_PTR KeyContext; ULONG_PTR ApcContext; IO_STATUS_BLOCK IoStatusBlock; } */
    typedef struct {
        ULONG_PTR KeyContext;
        ULONG_PTR ApcContext;
        NTSTATUS  Status;
        ULONG_PTR Information;
    } FICI;
    FICI *entries = (FICI *)IoCompletionInformation;
    entries[0].KeyContext = key;
    entries[0].ApcContext = value;
    entries[0].Status = iosb.Status;
    entries[0].Information = iosb.Information;
    ULONG got = 1;

    /* Try to get more without blocking */
    LARGE_INTEGER zero = {0};
    while (got < Count) {
        status = NtRemoveIoCompletion(IoCompletionHandle, &key, &value, &iosb, &zero);
        if (status != STATUS_SUCCESS) break;
        entries[got].KeyContext = key;
        entries[got].ApcContext = value;
        entries[got].Status = iosb.Status;
        entries[got].Information = iosb.Information;
        got++;
    }

    *NumEntriesRemoved = got;
    return STATUS_SUCCESS;
}

static NTSTATUS __stdcall NtQueryIoCompletion_legacy_unused(
    HANDLE IoCompletionHandle,
    ULONG IoCompletionInformationClass,
    PVOID IoCompletionInformation,
    ULONG Length,
    PULONG ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryIoCompletion");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_UINT("IoCompletionInformationClass", IoCompletionInformationClass);
    DBG_SEP(); DBG_ARG_HEX("IoCompletionInformation", IoCompletionInformation);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    (void)IoCompletionInformationClass;

    int idx = iocp_handle_to_slot(IoCompletionHandle);   /* was "- 0x10000": no completion port matched */
    if (idx < 0 || idx >= IOCP_MAX_PORTS || !iocp_ports[idx].used)
        return STATUS_INVALID_HANDLE;

    if (IoCompletionInformation && Length >= sizeof(ULONG)) {
        *(ULONG *)IoCompletionInformation = (ULONG)iocp_ports[idx].count;
    }
    if (ReturnLength) *ReturnLength = sizeof(ULONG);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * Pointer encoding/decoding — Identity on MyOS
 * -------------------------------------------------------------------------- */
#endif
NTSTATUS __stdcall NtRemoveIoCompletionEx(
    HANDLE IoCompletionHandle,
    void *IoCompletionInformation, /* FILE_IO_COMPLETION_INFORMATION[] */
    ULONG Count,
    PULONG NumEntriesRemoved,
    PLARGE_INTEGER Timeout,
    UCHAR Alertable)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtRemoveIoCompletionEx");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_HEX("IoCompletionInformation", IoCompletionInformation);
    DBG_SEP(); DBG_ARG_UINT("Count", Count);
    DBG_SEP(); DBG_ARG_HEX("NumEntriesRemoved", NumEntriesRemoved);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_END_ARGS();

    if (!NumEntriesRemoved || Count == 0)
        return STATUS_INVALID_PARAMETER;

    {
        NTSTATUS status;
        ULONG got = 0;
        LARGE_INTEGER zero = {0};
        myos_iocp_packet_t packet;
        typedef struct {
            ULONG_PTR KeyContext;
            ULONG_PTR ApcContext;
            NTSTATUS  Status;
            ULONG_PTR Information;
        } FICI;
        FICI *entries = (FICI *)IoCompletionInformation;

        status = wait_iocp_packet(IoCompletionHandle, &packet, NULL, Alertable, Timeout);
        if (status != STATUS_SUCCESS) {
            *NumEntriesRemoved = 0;
            return status;
        }
        entries[0].KeyContext = packet.key;
        entries[0].ApcContext = packet.value;
        entries[0].Status = packet.status;
        entries[0].Information = packet.bytes;
        got = 1;

        while (got < Count) {
            status = wait_iocp_packet(IoCompletionHandle, &packet, NULL, 0, &zero);
            if (status != STATUS_SUCCESS) break;
            entries[got].KeyContext = packet.key;
            entries[got].ApcContext = packet.value;
            entries[got].Status = packet.status;
            entries[got].Information = packet.bytes;
            got++;
        }

        *NumEntriesRemoved = got;
        return STATUS_SUCCESS;
    }
}

NTSTATUS __stdcall NtQueryIoCompletion(
    HANDLE IoCompletionHandle,
    ULONG IoCompletionInformationClass,
    PVOID IoCompletionInformation,
    ULONG Length,
    PULONG ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryIoCompletion");
    DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_UINT("IoCompletionInformationClass", IoCompletionInformationClass);
    DBG_SEP(); DBG_ARG_HEX("IoCompletionInformation", IoCompletionInformation);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    (void)IoCompletionInformationClass;

    myos_iocp_object_t *object = get_iocp_object_from_handle(IoCompletionHandle, NULL);
    long long depth = 0;

    if (!object)
        return STATUS_INVALID_HANDLE;
    if (object->wait_handle_plus1) depth = myos_sync_ctl(MYOS_SYNC_QUEUE_DEPTH, object->wait_handle_plus1 - 1, 0);
    if (depth < 0) depth = 0;       /* a kernel from before 2026-12-28 cannot say it */

    if (IoCompletionInformation && Length >= sizeof(ULONG))
        *(ULONG *)IoCompletionInformation = (ULONG)depth;
    if (ReturnLength) *ReturnLength = sizeof(ULONG);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateWaitCompletionPacket(
    HANDLE *WaitCompletionPacketHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (WaitCompletionPacketHandle) *WaitCompletionPacketHandle = 0;
    NTSTATUS status;
    char name[260];
    int has_name = 0;
    int inherit;
    int object_slot = -1;
    HANDLE handle = INVALID_HANDLE_VALUE;

    DBG_ENTER("NTDLL", "NtCreateWaitCompletionPacket");
    DBG_ARG_HEX("WaitCompletionPacketHandle", WaitCompletionPacketHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();

    if (!WaitCompletionPacketHandle) return STATUS_INVALID_PARAMETER;

    status = sync_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    inherit = (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0;
    if (has_name && sync_named_name_conflicts(name, NAMED_OBJ_WAIT_PACKET))
        return STATUS_OBJECT_TYPE_MISMATCH;

    if (has_name) {
        for (size_t i = 0; i < sync_slot_capacity(&myos_wait_packet_objects); i++) {
            myos_wait_packet_object_t *object = wait_packet_object_slot((int)i);
            if (!object || !object->used) continue;
            if (!sync_same_name(object->name, name)) continue;

            handle = allocate_wait_packet_handle((int)i, inherit);
            if (handle == INVALID_HANDLE_VALUE) return STATUS_INSUFFICIENT_RESOURCES;

            object->refcount++;
            *WaitCompletionPacketHandle = handle;
            return STATUS_OBJECT_NAME_EXISTS;
        }
    }

    object_slot = wait_packet_claim_slot();
    if (object_slot < 0) return STATUS_INSUFFICIENT_RESOURCES;
    wait_packet_init_object_slot(object_slot, has_name ? name : NULL);

    handle = allocate_wait_packet_handle(object_slot, inherit);
    if (handle == INVALID_HANDLE_VALUE) {
        wait_packet_destroy_object_slot(object_slot);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    {
        myos_wait_packet_object_t *object = wait_packet_object_slot(object_slot);
        if (!object) {
            wait_packet_destroy_object_slot(object_slot);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        object->refcount = 1;
    }
    *WaitCompletionPacketHandle = handle;
    return STATUS_SUCCESS;
}

/* a handle that should have been something else */
static NTSTATUS wait_packet_wrong_handle(HANDLE handle)
{
    if (get_wait_packet_handle_track(handle) || get_iocp_track(handle) || myos_handle_get_type((int)(intptr_t)handle) > 0) return STATUS_OBJECT_TYPE_MISMATCH;
    return STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtAssociateWaitCompletionPacket(
    HANDLE WaitCompletionPacketHandle,
    HANDLE IoCompletionHandle,
    HANDLE TargetObjectHandle,
    PVOID KeyContext,
    PVOID ApcContext,
    NTSTATUS IoStatus,
    ULONG_PTR IoStatusInformation,
    UCHAR *AlreadySignaled)
{
    myos_wait_packet_object_t *object;
    myos_iocp_object_t *port;
    NTSTATUS status;
    int direct_target, object_slot = -1;

    DBG_ENTER("NTDLL", "NtAssociateWaitCompletionPacket");
    DBG_ARG_HEX("WaitCompletionPacketHandle", WaitCompletionPacketHandle);
    DBG_SEP(); DBG_ARG_HEX("IoCompletionHandle", IoCompletionHandle);
    DBG_SEP(); DBG_ARG_HEX("TargetObjectHandle", TargetObjectHandle);
    DBG_SEP(); DBG_ARG_HEX("KeyContext", KeyContext);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatus", (void *)(uintptr_t)(ULONG)IoStatus);
    DBG_SEP(); DBG_ARG_HEX("IoStatusInformation", (void *)(uintptr_t)IoStatusInformation);
    DBG_SEP(); DBG_ARG_HEX("AlreadySignaled", AlreadySignaled);
    DBG_END_ARGS();

    object = get_wait_packet_object_from_handle(WaitCompletionPacketHandle, &object_slot);
    if (!object) return wait_packet_wrong_handle(WaitCompletionPacketHandle);
    port = get_iocp_object_from_handle(IoCompletionHandle, NULL);
    if (!port) return wait_packet_wrong_handle(IoCompletionHandle);
    if (get_wait_packet_handle_track(TargetObjectHandle)) return STATUS_ACCESS_DENIED;
    if (get_iocp_track(TargetObjectHandle)) return STATUS_INVALID_PARAMETER_3;

    if (object->number >= 0 && port->wait_handle_plus1) {
        myos_iocp_packet_t message = { (ULONG_PTR)KeyContext, (ULONG_PTR)ApcContext, IoStatus, (ULONG)IoStatusInformation };
        myos_wait_packet_t rq;
        int close_temp = 0, type;
        HANDLE target = wait_packet_prepare_target(TargetObjectHandle, &close_temp);

        if (target == INVALID_HANDLE_VALUE) return STATUS_INVALID_HANDLE;
        if (!is_srv_handle(target)) {
            wait_packet_lock(object);
            if (object->own_way && object->state != MYOS_WAIT_PACKET_STATE_IDLE) {
                wait_packet_unlock(object);
                if (close_temp) myos_handle_close((int)(intptr_t)target);
                return STATUS_INVALID_PARAMETER_1;
            }
            object->own_way = 0;
            wait_packet_unlock(object);
            memset(&rq, 0, sizeof(rq));
            rq.port = port->wait_handle_plus1 - 1;
            rq.object = (int)(intptr_t)target;
            memcpy(rq.message, &message, sizeof(message));
            rq.size = sizeof(message);
            rq.type = MYOS_IOCP_MSG_TYPE_PACKET;
            type = myos_wait_packet(MYOS_WAIT_PACKET_ASSOCIATE, object->number, &rq, 0);
            status = type == -5 ? (myos_handle_get_type((int)(intptr_t)target) == MYOS_HANDLE_TYPE_MUTEX ? STATUS_INVALID_PARAMETER_3 : STATUS_TIMEOUT)
                   : type == -2 ? STATUS_INVALID_PARAMETER_1 : type < 0 ? STATUS_INVALID_HANDLE : STATUS_SUCCESS;
            if (close_temp) myos_handle_close((int)(intptr_t)target);
            if (status != STATUS_TIMEOUT) {                         /* else: something else that can be waited for, see below */
                if (type >= 0 && AlreadySignaled) *AlreadySignaled = type;
                return status;
            }
        } else if (close_temp) myos_handle_close((int)(intptr_t)target);
    }

    wait_packet_lock(object);
    if (object->own_way && object->state == MYOS_WAIT_PACKET_STATE_ACTIVE) {
        wait_packet_unlock(object);
        return STATUS_INVALID_PARAMETER_1;
    }
    if (wait_packet_start_worker(object, object_slot) < 0) {
        wait_packet_unlock(object);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    object->own_way = 1;
    wait_packet_unlock(object);

    status = wait_packet_poll_target(TargetObjectHandle);
    if (status != STATUS_SUCCESS && status != STATUS_TIMEOUT)
        return status;
    direct_target = wait_packet_target_is_direct(TargetObjectHandle);

    wait_packet_lock(object);
    object->iocp_handle = IoCompletionHandle;
    object->target_handle = TargetObjectHandle;
    object->key_context = (ULONG_PTR)KeyContext;
    object->apc_context = (ULONG_PTR)ApcContext;
    object->io_status = IoStatus;
    object->io_information = IoStatusInformation;
    object->direct_target = direct_target;
    object->generation++;
    object->last_result = MYOS_WAIT_PACKET_RESULT_NONE;
    if (status == STATUS_SUCCESS) {
        object->state = MYOS_WAIT_PACKET_STATE_IDLE;
        object->last_result = MYOS_WAIT_PACKET_RESULT_COMPLETED;
        myos_event_reset(object->cancel_event_id);
        myos_event_set(object->idle_event_id);
        wait_packet_unlock(object);

        NtSetIoCompletion(IoCompletionHandle, (ULONG_PTR)KeyContext, (ULONG_PTR)ApcContext,
                          IoStatus, (ULONG)IoStatusInformation);
        if (AlreadySignaled) *AlreadySignaled = 1;
        return STATUS_SUCCESS;
    }

    object->state = MYOS_WAIT_PACKET_STATE_ACTIVE;
    myos_event_reset(object->idle_event_id);
    myos_event_reset(object->cancel_event_id);
    wait_packet_unlock(object);

    if (!direct_target) myos_event_set(object->arm_event_id);
    if (AlreadySignaled) *AlreadySignaled = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCancelWaitCompletionPacket(
    HANDLE WaitCompletionPacketHandle,
    UCHAR RemoveSignaledPacket)
{
    myos_wait_packet_object_t *object;
    int wait_rc;
    int result;

    DBG_ENTER("NTDLL", "NtCancelWaitCompletionPacket");
    DBG_ARG_HEX("WaitCompletionPacketHandle", WaitCompletionPacketHandle);
    DBG_SEP(); DBG_ARG_UINT("RemoveSignaledPacket", RemoveSignaledPacket);
    DBG_END_ARGS();

    object = get_wait_packet_object_from_handle(WaitCompletionPacketHandle, NULL);
    if (!object) return wait_packet_wrong_handle(WaitCompletionPacketHandle);
    if (object->number >= 0 && !object->own_way) {
        int rc = myos_wait_packet(MYOS_WAIT_PACKET_CANCEL, object->number, NULL, RemoveSignaledPacket != 0);
        return rc == 0 ? STATUS_SUCCESS : rc == 2 ? STATUS_PENDING : STATUS_CANCELLED;
    }

    wait_packet_lock(object);
    if (object->state != MYOS_WAIT_PACKET_STATE_ACTIVE) {
        wait_packet_unlock(object);
        return STATUS_CANCELLED;
    }
    if (object->direct_target) {
        object->state = MYOS_WAIT_PACKET_STATE_IDLE;
        object->last_result = MYOS_WAIT_PACKET_RESULT_CANCELLED;
        object->direct_target = 0;
        myos_event_set(object->idle_event_id);
        wait_packet_unlock(object);
        return STATUS_SUCCESS;
    }
    myos_event_set(object->cancel_event_id);
    wait_packet_unlock(object);

    wait_rc = myos_event_wait(object->idle_event_id, 2000);
    if (wait_rc < 0) return STATUS_PENDING;

    wait_packet_lock(object);
    result = object->last_result;
    wait_packet_unlock(object);

    if (result == MYOS_WAIT_PACKET_RESULT_CANCELLED) return STATUS_SUCCESS;
    if (result == MYOS_WAIT_PACKET_RESULT_COMPLETED) return STATUS_CANCELLED;
    return STATUS_PENDING;
}

PVOID __stdcall RtlEncodePointer(PVOID ptr)  { return ptr; }
PVOID __stdcall RtlDecodePointer(PVOID ptr)  { return ptr; }
