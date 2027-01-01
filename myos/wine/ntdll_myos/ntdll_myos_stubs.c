/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_stubs.c â€” Stubs for Wine-exported functions not yet implemented
 *
 * These provide fallback implementations for NT functions exported by ntdll.dll
 * but not implemented by either Wine PE source files or the ntdll_myos backend.
 *
 * IMPORTANT: Do NOT add stubs here for functions already implemented in
 * ntdll_myos backend files or Wine PE files â€” that causes duplicate symbols.
 *
 * Functions removed (now provided by Wine PE files):
 *   - Tp* (34) â†’ threadpool.c
 *   - RtlWow64* (5) â†’ process.c
 *   - NtCreateIoCompletion, NtSetIoCompletion, NtRemoveIoCompletion,
 *     NtRemoveIoCompletionEx, NtQueryIoCompletion â†’ ntdll_myos_sync.c
 *   - __wine_dbg_* (5) â†’ thread.c
 *   - NtGetContextThread, NtSetContextThread â†’ signal_x86_64.c may provide
 */

#include <stdint.h>
#include "ntdll_myos_arch.h"
#include "../../kernel/job_policy.h"
#include "../../kernel/child_vm.h"
__declspec(dllimport) int myos_job_atom(unsigned op, myos_job_atom_req_t *req);
#include <stddef.h>
#include "dll_debug.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
extern uint64_t ntdll_monotonic_us(void);   /* TSC based, no syscall (ntdll_myos_misc.c) */
#define myos_timer_get_monotonic_us ntdll_monotonic_us
/* thread id from TEB.ClientId.UniqueThread (gs:0x48) without a syscall; falls back to the syscall */
static inline int stubs_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    if (v) return (int)v;
    {
        int tid = myos_thread_self();
        if (tid > 0) { v = (uintptr_t)tid; myos_arch_set_fast_tid(v); }
        return tid;
    }
}
/* myos_task_alive() cached for 50 ms per tid (alert/wait paths call it per operation) */
static int stubs_task_alive_cached(uint32_t tid)
{
    enum { N = 128 };
    static uint32_t c_tid[N], c_tick[N]; static uint8_t c_alive[N];
    unsigned i = (tid * 2654435761u) % N;
    uint32_t now = (uint32_t)(ntdll_monotonic_us() / 10000ULL);   /* TSC clock, 10 ms units */
    if (c_tid[i] == tid && c_tick[i] && now - c_tick[i] < 5) return c_alive[i];
    c_tid[i] = tid; c_tick[i] = now ? now : 1; c_alive[i] = myos_task_alive(tid) ? 1 : 0;
    return c_alive[i];
}

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

static inline void myos_wine_debug_print(const char *str)
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && str) myos_print(str);
}

#ifndef STATUS_PENDING
#define STATUS_PENDING ((long)0x00000103L)
#endif

#ifndef NTSTATUS
typedef long NTSTATUS;
#endif
typedef unsigned long ULONG;
typedef unsigned long DWORD;
typedef unsigned long ACCESS_MASK;
typedef unsigned short USHORT;
typedef unsigned short WCHAR;
typedef unsigned char UCHAR;
typedef void *PVOID;
typedef void *HANDLE;
typedef long LONG;
typedef long long LONGLONG;
typedef int BOOL;
typedef char CHAR;
typedef unsigned char BOOLEAN;
typedef unsigned long long ULONG_PTR;
typedef unsigned long long ULONGLONG;

#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)
#endif
#define STATUS_SUCCESS          ((NTSTATUS)0)
#define STATUS_NOT_SUPPORTED    ((NTSTATUS)0xC00000BBL)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035L)
#define STATUS_OBJECT_NAME_EXISTS ((NTSTATUS)0x40000000L)
#define STATUS_NO_MORE_ENTRIES  ((NTSTATUS)0x8000001AL)
#define STATUS_NOT_SAME_OBJECT  ((NTSTATUS)0xC0000024L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_PARAMETER_MIX ((NTSTATUS)0xC0000030L)
#define STATUS_DLL_NOT_FOUND    ((NTSTATUS)0xC0000135L)
#define STATUS_UNSUCCESSFUL     ((NTSTATUS)0xC0000001L)
#define STATUS_TIMEOUT          ((NTSTATUS)0x00000102L)
#define STATUS_ALERTED          ((NTSTATUS)0x00000101L)
#define STATUS_MORE_ENTRIES     ((NTSTATUS)0x00000105L)
#define STATUS_INVALID_CID      ((NTSTATUS)0xC000000BL)
#define STATUS_ACCESS_DENIED    ((NTSTATUS)0xC0000022L)
#define STATUS_EAS_NOT_SUPPORTED ((NTSTATUS)0xC000004FL)
#define STATUS_FATAL_APP_EXIT   ((NTSTATUS)0x40000015L)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_INVALID_HANDLE   ((NTSTATUS)0xC0000008L)
#define STATUS_NO_MEMORY        ((NTSTATUS)0xC0000017L)
#define STATUS_PRIVILEGE_NOT_HELD ((NTSTATUS)0xC0000061L)
#define STATUS_INVALID_SECURITY_DESCR ((NTSTATUS)0xC0000079L)
#define STATUS_OBJECT_NAME_INVALID ((NTSTATUS)0xC0000033L)

extern NTSTATUS __attribute__((cdecl)) DbgPrint(const char *fmt, ...);
extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
#define STATUS_OBJECT_PATH_NOT_FOUND ((NTSTATUS)0xC000003AL)
#define STATUS_OBJECT_PATH_SYNTAX_BAD ((NTSTATUS)0xC000003BL)
#define STATUS_OBJECT_TYPE_MISMATCH ((NTSTATUS)0xC0000024L)
#define STATUS_INVALID_PARAMETER_2 ((NTSTATUS)0xC00000F0L)
#define STATUS_INVALID_PARAMETER_3 ((NTSTATUS)0xC00000F1L)
#define STATUS_INVALID_PARAMETER_4 ((NTSTATUS)0xC00000F2L)
#define STATUS_INVALID_PARAMETER_5 ((NTSTATUS)0xC00000F3L)
#define STATUS_INVALID_PARAMETER_6 ((NTSTATUS)0xC00000F4L)
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#define STATUS_BUFFER_OVERFLOW  ((NTSTATUS)0x80000005L)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define STATUS_PARTIAL_COPY    ((NTSTATUS)0x8000000DL)
#define STATUS_NOT_FOUND        ((NTSTATUS)0xC0000225L)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#define STATUS_ILLEGAL_FUNCTION ((NTSTATUS)0xC00000AFL)
#define STATUS_DATATYPE_MISALIGNMENT ((NTSTATUS)0x80000002L)
#define STATUS_ACCESS_VIOLATION ((NTSTATUS)0xC0000005L)
#define STATUS_INVALID_INFO_CLASS ((NTSTATUS)0xC0000003L)
#define STATUS_DEBUGGER_INACTIVE ((NTSTATUS)0xC0000354L)
#define STATUS_NO_IMPERSONATION_TOKEN ((NTSTATUS)0xC000005CL)
#define STATUS_BAD_IMPERSONATION_LEVEL ((NTSTATUS)0xC00000A5L)
#define STATUS_INVALID_PIPE_STATE ((NTSTATUS)0xC00000ADL)
#define STATUS_PIPE_DISCONNECTED ((NTSTATUS)0xC00000B0L)
#define STATUS_PIPE_CLOSING     ((NTSTATUS)0xC00000B1L)
#define STATUS_PIPE_CONNECTED   ((NTSTATUS)0xC00000B2L)
#define STATUS_PIPE_LISTENING   ((NTSTATUS)0xC00000B3L)
#define STATUS_PIPE_NOT_AVAILABLE ((NTSTATUS)0xC00000ACL)
#define STATUS_PIPE_BROKEN      ((NTSTATUS)0xC000014BL)
#define STATUS_MEMORY_NOT_ALLOCATED ((NTSTATUS)0xC00000A0L)
#define FALSE 0
#define TRUE 1

#define OBJ_INHERIT_NPF         0x00000002
#define OBJ_OPENIF_NPF          0x00000080

#define FILE_PIPE_INBOUND              0x00000000
#define FILE_PIPE_OUTBOUND             0x00000001
#define FILE_PIPE_FULL_DUPLEX          0x00000002
#define FILE_PIPE_TYPE_BYTE            0x00000000
#define FILE_PIPE_TYPE_MESSAGE         0x00000001
#define FILE_PIPE_BYTE_STREAM_MODE     0x00000000
#define FILE_PIPE_MESSAGE_MODE         0x00000001
#define FILE_PIPE_QUEUE_OPERATION      0x00000000
#define FILE_PIPE_COMPLETE_OPERATION   0x00000001
#define FILE_PIPE_SERVER_END           0x00000001
#define FILE_PIPE_CLIENT_END           0x00000000
#define FILE_PIPE_DISCONNECTED_STATE   0x00000001
#define FILE_PIPE_LISTENING_STATE      0x00000002
#define FILE_PIPE_CONNECTED_STATE      0x00000003
#define FILE_PIPE_CLOSING_STATE        0x00000004

#define FILE_CREATE                    2
#define FILE_OPEN_IF                   3
#define FILE_OVERWRITE                 4
#define FILE_OVERWRITE_IF              5
#define FILE_DIRECTORY_FILE            0x00000001

#define FILE_DEVICE_FILE_SYSTEM        0x00000009
#define FILE_DEVICE_NAMED_PIPE         0x00000011
#define METHOD_BUFFERED                0
#define METHOD_NEITHER                 3
#define FILE_ANY_ACCESS                0
#define FILE_READ_DATA                 0x0001
#define FILE_WRITE_DATA                0x0002
#define CTL_CODE(device, func, method, access) \
    (((device) << 16) | ((access) << 14) | ((func) << 2) | (method))

#define FSCTL_PIPE_DISCONNECT  CTL_CODE(FILE_DEVICE_NAMED_PIPE, 1, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FSCTL_PIPE_LISTEN      CTL_CODE(FILE_DEVICE_NAMED_PIPE, 2, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FSCTL_PIPE_PEEK        CTL_CODE(FILE_DEVICE_NAMED_PIPE, 3, METHOD_BUFFERED, FILE_READ_DATA)
#define FSCTL_PIPE_TRANSCEIVE  CTL_CODE(FILE_DEVICE_NAMED_PIPE, 5, METHOD_NEITHER, FILE_READ_DATA | FILE_WRITE_DATA)
#define FSCTL_PIPE_WAIT        CTL_CODE(FILE_DEVICE_NAMED_PIPE, 6, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FSCTL_GET_OBJECT_ID    CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 39, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IMAGE_DOS_SIGNATURE 0x5A4D
#define IMAGE_NT_SIGNATURE  0x00004550

#pragma pack(push,1)
typedef struct _MYOS_DOS_HEADER_MIN {
    USHORT e_magic;
    unsigned char reserved[58];
    LONG e_lfanew;
} MYOS_DOS_HEADER_MIN;

typedef struct _MYOS_FILE_HEADER_MIN {
    USHORT Machine;
    USHORT NumberOfSections;
    ULONG TimeDateStamp;
    ULONG PointerToSymbolTable;
    ULONG NumberOfSymbols;
    USHORT SizeOfOptionalHeader;
    USHORT Characteristics;
} MYOS_FILE_HEADER_MIN;

typedef struct _MYOS_OPTIONAL_HEADER_MIN {
    USHORT Magic;
    unsigned char reserved1[54];
    ULONG SizeOfImage;
    ULONG SizeOfHeaders;
    ULONG CheckSum;
} MYOS_OPTIONAL_HEADER_MIN;

typedef struct _MYOS_NT_HEADERS_MIN {
    ULONG Signature;
    MYOS_FILE_HEADER_MIN FileHeader;
    MYOS_OPTIONAL_HEADER_MIN OptionalHeader;
} MYOS_NT_HEADERS_MIN;
#pragma pack(pop)

/* LARGE_INTEGER for NT timeouts */
typedef struct _LARGE_INTEGER_S {
    union {
        struct { uint32_t LowPart; int32_t HighPart; };
        int64_t QuadPart;
    };
} LARGE_INTEGER_S;

typedef struct _IO_STATUS_BLOCK_NPF {
    union { NTSTATUS Status; PVOID Pointer; };
    uintptr_t Information;
} IO_STATUS_BLOCK_NPF;

typedef struct _FILE_NOTIFY_INFORMATION_NPF {
    ULONG NextEntryOffset;
    ULONG Action;
    ULONG FileNameLength;
    WCHAR FileName[1];
} FILE_NOTIFY_INFORMATION_NPF;

typedef struct _FILE_OBJECTID_BUFFER_NPF {
    unsigned char ObjectId[16];
    union {
        struct {
            unsigned char BirthVolumeId[16];
            unsigned char BirthObjectId[16];
            unsigned char DomainId[16];
        } ids;
        unsigned char ExtendedInfo[48];
    } extra;
} FILE_OBJECTID_BUFFER_NPF;

typedef enum _VIRTUAL_MEMORY_INFORMATION_CLASS_NPF {
    VmPrefetchInformation_NPF = 0,
    VmPagePriorityInformation_NPF = 1,
    VmCfgCallTargetInformation_NPF = 2,
    VmPageDirtyStateInformation_NPF = 3,
    VmImageHotPatchInformation_NPF = 4,
    VmPhysicalContiguityInformation_NPF = 5,
    VmVirtualMachinePrepopulateInformation_NPF = 6,
    VmRemoveFromWorkingSetInformation_NPF = 7
} VIRTUAL_MEMORY_INFORMATION_CLASS_NPF;

typedef struct _MEMORY_RANGE_ENTRY_NPF {
    PVOID VirtualAddress;
    ULONG_PTR NumberOfBytes;
} MEMORY_RANGE_ENTRY_NPF;

#define FILE_NOTIFY_CHANGE_FILE_NAME    0x00000001
#define FILE_NOTIFY_CHANGE_DIR_NAME     0x00000002
#define FILE_NOTIFY_CHANGE_ATTRIBUTES   0x00000004
#define FILE_NOTIFY_CHANGE_SIZE         0x00000008
#define FILE_NOTIFY_CHANGE_LAST_WRITE   0x00000010
#define FILE_NOTIFY_CHANGE_LAST_ACCESS  0x00000020
#define FILE_NOTIFY_CHANGE_CREATION     0x00000040
#define FILE_NOTIFY_CHANGE_EA           0x00000080
#define FILE_NOTIFY_CHANGE_SECURITY     0x00000100
#define FILE_NOTIFY_CHANGE_STREAM_NAME  0x00000200
#define FILE_NOTIFY_CHANGE_STREAM_SIZE  0x00000400
#define FILE_NOTIFY_CHANGE_STREAM_WRITE 0x00000800

#define FILE_ACTION_ADDED               1
#define FILE_ACTION_REMOVED             2
#define FILE_ACTION_MODIFIED            3
#define FILE_ACTION_RENAMED_OLD_NAME    4
#define FILE_ACTION_RENAMED_NEW_NAME    5

/* For memset/memcpy */
extern void *memset(void *, int, unsigned long long);
extern void *memcpy(void *, const void *, unsigned long long);

static int stubs_user_range_mapped(const void *ptr, size_t size);
static NTSTATUS stubs_probe_handle_out_ptr(HANDLE *out);
extern int nt_handle_to_myos_dir(HANDLE h);
extern HANDLE __stdcall RtlGetProcessHeap(void);
extern PVOID __stdcall RtlAllocateHeap(HANDLE, ULONG, size_t);
extern BOOLEAN __stdcall RtlFreeHeap(HANDLE, ULONG, PVOID);
extern void __stdcall RtlRaiseStatus(NTSTATUS);
extern NTSTATUS __attribute__((stdcall)) NtSetInformationProcess(HANDLE, ULONG, PVOID, ULONG);
extern NTSTATUS __attribute__((stdcall)) NtRegisterThreadTerminatePort(HANDLE);
extern NTSTATUS __attribute__((stdcall)) NtResetWriteWatch(HANDLE, PVOID, ULONG_PTR);

/* MyOS syscalls â€” myos_*() are declared as dllimport in myos.h, which is
 * pulled in transitively via dll_debug.h, so we don't redeclare them here. */

static int s_len(const char *s);

typedef struct _stubs_slot_table {
    void  **chunks;
    size_t  chunk_count;
    size_t  chunk_capacity;
    size_t  chunk_slots;
    size_t  elem_size;
} stubs_slot_table_t;

static void *stubs_zalloc(size_t size)
{
    void *ptr;

    if (!size) size = 1;
    if (size > 0xffffffffu) return NULL;
    ptr = myos_alloc((unsigned int)size);
    if (ptr) memset(ptr, 0, size);
    return ptr;
}

static int stubs_mul_overflow(size_t a, size_t b, size_t *out)
{
    if (!out) return 1;
    if (a && b > ((size_t)-1) / a) return 1;
    *out = a * b;
    return 0;
}

static int stubs_slot_table_ensure(stubs_slot_table_t *table, size_t index,
                                   size_t chunk_slots, size_t elem_size)
{
    size_t chunk_index;
    size_t bytes;

    if (!table || !chunk_slots || !elem_size) return 0;
    if (!table->chunk_slots) table->chunk_slots = chunk_slots;
    if (!table->elem_size) table->elem_size = elem_size;
    if (table->chunk_slots != chunk_slots || table->elem_size != elem_size) return 0;

    chunk_index = index / table->chunk_slots;
    if (chunk_index >= table->chunk_capacity)
    {
        size_t new_capacity = table->chunk_capacity ? table->chunk_capacity : 4;
        void **new_chunks;

        while (new_capacity <= chunk_index)
        {
            if (new_capacity > ((size_t)-1) / 2) return 0;
            new_capacity *= 2;
        }
        if (stubs_mul_overflow(new_capacity, sizeof(*new_chunks), &bytes)) return 0;
        new_chunks = (void **)stubs_zalloc(bytes);
        if (!new_chunks) return 0;
        if (table->chunks && table->chunk_capacity)
        {
            memcpy(new_chunks, table->chunks, table->chunk_capacity * sizeof(*new_chunks));
            myos_free(table->chunks);
        }
        table->chunks = new_chunks;
        table->chunk_capacity = new_capacity;
    }

    while (table->chunk_count <= chunk_index)
    {
        void *chunk;

        if (stubs_mul_overflow(table->chunk_slots, table->elem_size, &bytes)) return 0;
        chunk = stubs_zalloc(bytes);
        if (!chunk) return 0;
        table->chunks[table->chunk_count++] = chunk;
    }
    return 1;
}

static void *stubs_slot_table_get(stubs_slot_table_t *table, size_t index)
{
    size_t chunk_index;
    size_t slot_index;

    if (!table || !table->chunks || !table->chunk_slots || !table->elem_size) return NULL;
    chunk_index = index / table->chunk_slots;
    if (chunk_index >= table->chunk_count || !table->chunks[chunk_index]) return NULL;
    slot_index = index % table->chunk_slots;
    return (unsigned char *)table->chunks[chunk_index] + slot_index * table->elem_size;
}

static size_t stubs_slot_table_capacity(const stubs_slot_table_t *table)
{
    if (!table || !table->chunk_slots) return 0;
    return table->chunk_count * table->chunk_slots;
}

static char *stubs_strdup(const char *src)
{
    size_t len = s_len(src ? src : "");
    char *copy = (char *)stubs_zalloc(len + 1);
    if (!copy) return NULL;
    if (len) memcpy(copy, src, len);
    copy[len] = 0;
    return copy;
}

static WCHAR *stubs_ascii_to_wstr_alloc(const char *src, int len, USHORT *byte_len_out)
{
    WCHAR *copy;
    int i;

    if (!src) src = "";
    if (len < 0) len = s_len(src);
    if ((size_t)len > (0xffffu / sizeof(WCHAR)) - 1u) return NULL;
    copy = (WCHAR *)stubs_zalloc(((size_t)len + 1u) * sizeof(WCHAR));
    if (!copy) return NULL;
    for (i = 0; i < len; ++i) copy[i] = (WCHAR)(unsigned char)src[i];
    copy[len] = 0;
    if (byte_len_out) *byte_len_out = (USHORT)(len * sizeof(WCHAR));
    return copy;
}

/* === Simple STUB_FUNC macro for truly unneeded functions === */
#define STUB_FUNC(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { \
        DBG_ENTER("NTDLL", #name); DBG_END_ARGS(); \
        myos_wine_debug_print("[STUB-NI] " #name "\n"); \
        return STATUS_NOT_IMPLEMENTED; \
    }

/* === STATUS_SUCCESS stubs (safe no-op) === */
#define SUCCESS_FUNC(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { \
        DBG_ENTER("NTDLL", #name); DBG_END_ARGS(); \
        return STATUS_SUCCESS; \
    }

/* === WONTFIX_FUNC: deliberately not implemented (NT subsystems with no
 *     MyOS counterpart). Distinct trace tag so we can tell "real lacking
 *     stub" apart from "won't fix" in the log.
 */
#define WONTFIX_FUNC(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { \
        DBG_ENTER("NTDLL-WONTFIX", #name); DBG_END_ARGS(); \
        return STATUS_NOT_IMPLEMENTED; \
    }

/* === NOTSUP_FUNC: feature not supported on MyOS, callers must handle */
#define NOTSUP_FUNC(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { \
        DBG_ENTER("NTDLL", #name); DBG_END_ARGS(); \
        return STATUS_NOT_SUPPORTED; \
    }

/* === EAS_NOTSUP_FUNC: extended attributes not supported (FAT32) */
#define EAS_NOTSUP_FUNC(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { \
        DBG_ENTER("NTDLL", #name); DBG_END_ARGS(); \
        return STATUS_EAS_NOT_SUPPORTED; \
    }

/* =====================================================================
 * Per-TID Alert table â€” Wine-style "thread futex" used by SRW locks,
 * keyed events, and RtlWaitOnAddress (NtWaitForAlertByThreadId).
 *
 * Wine implements this as either a Linux futex, a kqueue, or (fallback)
 * an NT event handle, looked up by thread id. We use MyOS auto-reset
 * events with a sparse 256-slot table indexed by TID.
 *
 * The "alerted" flag handles the race "alert before wait" â€” Wine does
 * the same with InterlockedExchange on the futex value.
 * ===================================================================== */
#define TID_ALERT_INITIAL_SLOTS 256

typedef struct {
    volatile int tid;       /* 0 = empty slot */
    int          event_id;  /* myos auto-reset event, -1 = uninitialised */
    volatile int alerted;   /* 1 = pending alert, atomic exchange */
} tid_alert_slot_t;

static stubs_slot_table_t g_tid_alerts;
static volatile int     g_tid_alerts_lock = 0;

#ifndef MYOS_LONGWAIT_ALERT_MS
#define MYOS_LONGWAIT_ALERT_MS 0x7fffffffu   /* diagnostic OFF; set to e.g. 3000u to log alert waits > 3 s (and late timed waits) */
#endif
#ifndef MYOS_WAITADDR_TRACE
#define MYOS_WAITADDR_TRACE 0
#endif
#if MYOS_WAITADDR_TRACE
static volatile unsigned long waitaddr_wait_trace_count;
static volatile unsigned long waitaddr_alert_trace_count;

static int waitaddr_trace_should_log(unsigned long count)
{
    return count <= 160 || count == 256 || count == 512 || count == 1024 ||
           count == 2048 || count == 4096;
}
#endif

static void tid_alert_lock(void) {
    while (__sync_lock_test_and_set(&g_tid_alerts_lock, 1)) {
        myos_task_yield();
    }
}
static void tid_alert_unlock(void) {
    __sync_lock_release(&g_tid_alerts_lock);
}

/* Find or create a slot for tid. Returns NULL if table is full or
 * the underlying event creation fails. */
static tid_alert_slot_t *tid_alert_get_slot(int tid)
{
    size_t capacity;

    if (tid <= 0) return NULL;

    tid_alert_lock();
    if (!stubs_slot_table_ensure(&g_tid_alerts, TID_ALERT_INITIAL_SLOTS - 1,
                                 TID_ALERT_INITIAL_SLOTS, sizeof(tid_alert_slot_t)))
    {
        tid_alert_unlock();
        return NULL;
    }

    /* First pass: existing slot */
    capacity = stubs_slot_table_capacity(&g_tid_alerts);
    for (size_t i = 0; i < capacity; i++) {
        tid_alert_slot_t *s = (tid_alert_slot_t *)stubs_slot_table_get(&g_tid_alerts, i);
        if (s && s->tid == tid) {
            tid_alert_unlock();
            return s;
        }
    }
    /* Second pass: empty slot */
    for (size_t i = 0; i < capacity; i++) {
        tid_alert_slot_t *s = (tid_alert_slot_t *)stubs_slot_table_get(&g_tid_alerts, i);
        if (s && s->tid == 0) {
            int ev = myos_event_create(0 /* auto-reset */, 0 /* not signaled */);
            if (ev < 0) { tid_alert_unlock(); return NULL; }
            s->event_id = ev;
            s->alerted  = 0;
            s->tid      = tid;  /* publish last */
            tid_alert_unlock();
            return s;
        }
    }

    if (stubs_slot_table_ensure(&g_tid_alerts, capacity,
                                TID_ALERT_INITIAL_SLOTS, sizeof(tid_alert_slot_t)))
    {
        tid_alert_slot_t *s = (tid_alert_slot_t *)stubs_slot_table_get(&g_tid_alerts, capacity);
        int ev = myos_event_create(0 /* auto-reset */, 0 /* not signaled */);
        if (s && ev >= 0) {
            s->event_id = ev;
            s->alerted = 0;
            s->tid = tid;
            tid_alert_unlock();
            return s;
        }
        if (ev >= 0) myos_event_close(ev);
    }
    tid_alert_unlock();
    return NULL;
}

/* Thread exit: give the thread's alert slot and its kernel event back.  Without this every
 * thread that ever waited/alerted by thread id kept its auto-reset event forever (Firefox
 * content processes: +0.5 kernel events per second, [KEV-SITES] tid_alert_get_slot). */
void ntdll_tid_alert_release(int tid)
{
    size_t capacity;
    if (tid <= 0) return;
    tid_alert_lock();
    capacity = stubs_slot_table_capacity(&g_tid_alerts);
    for (size_t i = 0; i < capacity; i++) {
        tid_alert_slot_t *sl = (tid_alert_slot_t *)stubs_slot_table_get(&g_tid_alerts, i);
        if (sl && sl->tid == tid) {
            int ev = sl->event_id;
            sl->tid = 0;                 /* unpublish first */
            sl->alerted = 0;
            sl->event_id = -1;
            if (ev >= 0) myos_event_close(ev);
            break;
        }
    }
    tid_alert_unlock();
}

/* Convert NT timeout (in 100-ns units, negative = relative, positive = absolute,
 * QuadPart == 0 = poll, NULL = infinite) to a millisecond timeout for
 * myos_event_wait. Returns -1 (INFINITE) when timeout is NULL or absolute
 * (we have no real-time clock to compute the delta against). */
static int nt_timeout_to_ms(const LARGE_INTEGER_S *timeout)
{
    if (!timeout) return -1;
    int64_t qp = timeout->QuadPart;
    if (qp == 0) return 0;
    if (qp < 0) {
        int64_t ms = (-qp) / 10000;
        if (ms < 0) ms = 0;
        if (ms > 0x7fffffff) ms = 0x7fffffff;
        return (int)ms;
    }
    /* Positive == absolute system time (100ns since 1601). Convert against
     * NtQuerySystemTime, which reads the same wall clock. */
    if (qp == 0x7fffffffffffffffLL) return -1;
    {
        extern NTSTATUS __attribute__((stdcall)) NtQuerySystemTime(LARGE_INTEGER_S *);
        LARGE_INTEGER_S now;
        int64_t ms;
        now.QuadPart = 0;
        NtQuerySystemTime(&now);
        if (qp <= now.QuadPart) return 0;
        ms = (qp - now.QuadPart) / 10000;
        if (ms > 0x7ffffffe) return -1;
        return (int)ms;
    }
}

/* === CSR (Client-Server Runtime) â€” Wine server stubs ===
 * No wineserver on MyOS â€” these are deliberately not implemented. */
/* === Directory change notification (ReadDirectoryChangesW / FindFirstChangeNotification) ===
 *
 * NtNotifyChangeDirectoryFile on MyOS fsnotify.  One kernel watch per directory handle, kept from
 * its first request until the handle is closed: changes made between two requests stay queued in
 * the watch (Windows keeps a notify buffer per handle the same way; libuv re-arms after every
 * completion and must not miss what happened in between).  Every request gets a worker thread that
 * waits in the watch.  A completion writes the caller's IO_STATUS_BLOCK (a WoW64 caller's 32-bit
 * block), sets its event and the handle's own wait event (FindFirstChangeNotification waits on the
 * handle), queues its completion routine to the thread that issued the request and posts a packet
 * to the completion port the handle is bound to - libuv's fs.watch binds the directory handle with
 * CreateIoCompletionPort; while that bind failed, VS Code got "EINVAL" for every fs.watch().
 * CancelIo / CancelIoEx / CloseHandle complete pending requests at once in the calling thread
 * (STATUS_CANCELLED / STATUS_NOTIFY_CLEANUP); a worker that wakes later finds its request claimed
 * and touches nothing of the caller's - it packs into a buffer of its own and copies only after
 * claiming the request.  Open: bWatchSubtree reports the directory itself only (the kernel watch is
 * directory-local). */
#define DIR_NOTIFY_INITIAL_SLOTS 64
#define DIR_NOTIFY_MAX_PENDING   8
#define DIR_NOTIFY_SPILL         64
#ifndef STATUS_NOTIFY_CLEANUP
#define STATUS_NOTIFY_CLEANUP    ((NTSTATUS)0x0000010BL)
#endif
#ifndef STATUS_NOTIFY_ENUM_DIR
#define STATUS_NOTIFY_ENUM_DIR   ((NTSTATUS)0x0000010CL)
#endif
#ifndef STATUS_CANCELLED
#define STATUS_CANCELLED         ((NTSTATUS)0xC0000120L)
#endif
#ifndef STATUS_INSUFFICIENT_RESOURCES
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#endif

typedef struct dir_notify_req dir_notify_req_t;

/* one for each open folder somebody watches or has copied the handle of; its number stands with the handles (ntdll_dir_object in ntdll_myos_file.c) */
typedef struct {
    int           refs;              /* how many handles it has, 0 = free */
    volatile LONG generation;        /* changes when the last handle closes: late workers leave the slot alone */
    int           wait_event_plus1;  /* 0 = uninitialised, stores event_id + 1; set by a change until the next request */
    int           wait_handle_plus1; /* 0 = uninitialised, stores wrapped handle + 1 */
    int           watch_plus1;       /* the handle's kernel watch, 0 = none yet */
    HANDLE        port;              /* FileCompletionInformation of the directory handle */
    ULONG_PTR     key;
    dir_notify_req_t *pending[DIR_NOTIFY_MAX_PENDING];
    int           spill_count;       /* events a full buffer could not take: the next request gets them */
    myos_fsnotify_event_t *spill;    /* DIR_NOTIFY_SPILL entries, allocated at the first spill */
} dir_notify_slot_t;

struct dir_notify_req {
    int           dir_id;            /* number of the open folder */
    HANDLE        handle;            /* for the trace */
    LONG          generation;        /* the slot's generation when the request started */
    int           watch_id;
    volatile LONG claimed;           /* set by whoever completes the request (worker or canceller) */
    volatile LONG refs;              /* the worker + the slot's pending list */
    HANDLE        user_event;
    void         *apc_routine;
    PVOID         apc_context;
    void         *iosb;              /* myos_iosb_async_ptr(): bit 0 = a 32-bit block */
    void         *buffer;
    ULONG         buffer_size;
    uint32_t      want;              /* MYOS_FSNOTIFY_* of the request's filter */
    int           origin_tid;
    HANDLE        port;
    ULONG_PTR     key;
};

/* WoW64: wow64.dll passes a temporary 64-bit status block whose Pointer field names the 32-bit
 * caller's block; a completion that comes later writes that one, in the 32-bit layout (the same
 * rule as myos_iosb_async_ptr in ntdll_myos_helpers.h, whose types clash with this file's) */
static void *dn_iosb_ptr(void *io)
{
#if defined(MYOS_HAS_WOW64)
    extern int myos_wow64_is_process(void);
    if (io && myos_wow64_is_process())
    {
        uintptr_t io32 = *(uintptr_t *)io;
        if (io32 && !(io32 >> 32) && !(io32 & 3)) return (void *)(io32 | 1);
    }
#endif
    return io;
}
static void *dn_iosb_user(void *stored) { return (void *)((uintptr_t)stored & ~(uintptr_t)1); }
static void dn_iosb_set(void *stored, NTSTATUS status, ULONG_PTR information)
{
    if (!stored) return;
    if ((uintptr_t)stored & 1) {
        uint32_t *io32 = (uint32_t *)dn_iosb_user(stored);
        io32[0] = (uint32_t)status;
        io32[1] = (uint32_t)information;
    } else {
        ((IO_STATUS_BLOCK_NPF *)stored)->Status = status;
        ((IO_STATUS_BLOCK_NPF *)stored)->Information = information;
    }
}

static stubs_slot_table_t g_dir_notify_slots;
static volatile int      g_dir_notify_lock = 0;

static void dir_notify_lock(void)
{
    while (__sync_lock_test_and_set(&g_dir_notify_lock, 1))
        myos_task_yield();
}

static void dir_notify_unlock(void)
{
    __sync_lock_release(&g_dir_notify_lock);
}

static dir_notify_slot_t *dir_notify_slot_ensure(int dir_id)
{
    if (dir_id < 0) return NULL;
    if (!stubs_slot_table_ensure(&g_dir_notify_slots, (size_t)dir_id,
                                 DIR_NOTIFY_INITIAL_SLOTS, sizeof(dir_notify_slot_t)))
        return NULL;
    return (dir_notify_slot_t *)stubs_slot_table_get(&g_dir_notify_slots, (size_t)dir_id);
}

static dir_notify_slot_t *dir_notify_slot_get(int dir_id)
{
    if (dir_id < 0) return NULL;
    return (dir_notify_slot_t *)stubs_slot_table_get(&g_dir_notify_slots, (size_t)dir_id);
}

/* a number for an open folder: its first handle has it */
int ntdll_dir_object_new(void)
{
    int id = -1;
    dir_notify_lock();
    for (int i = 0; id < 0; i++) {
        dir_notify_slot_t *slot = dir_notify_slot_ensure(i);
        if (!slot) break;
        if (!slot->refs) { slot->refs = 1; id = i; }
    }
    dir_notify_unlock();
    return id;
}
void ntdll_dir_object_ref(int object)
{
    dir_notify_slot_t *slot;
    dir_notify_lock();
    if ((slot = dir_notify_slot_get(object)) != NULL) slot->refs++;
    dir_notify_unlock();
}
/* a handle less; 1 = it was the last one: the caller ends what is left and calls once more (then nothing is left to count) */
int ntdll_dir_object_put(int object)
{
    dir_notify_slot_t *slot;
    int last = 0;
    dir_notify_lock();
    if ((slot = dir_notify_slot_get(object)) != NULL && slot->refs) {
        if (slot->refs > 1) slot->refs--;
        else if (!slot->wait_event_plus1 && !slot->watch_plus1) { slot->refs = 0; slot->port = NULL; slot->key = 0; }
        else last = 1;
    }
    dir_notify_unlock();
    return last;
}
extern int ntdll_dir_object(HANDLE handle, int make);
extern int ntdll_dir_object_take(HANDLE handle);

static int dir_notify_get_wait_event_locked(int dir_id)
{
    int event_id, wait_handle;
    dir_notify_slot_t *slot;

    slot = dir_notify_slot_ensure(dir_id);
    if (!slot) return -1;
    if (slot->wait_event_plus1)
        return slot->wait_event_plus1 - 1;

    event_id = myos_event_create(1 /* stays set until the next request */, 0 /* nonsignaled */);
    if (event_id < 0) return -1;
    wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, event_id);
    if (wait_handle < 0) {
        myos_event_close(event_id);
        return -1;
    }
    slot->wait_event_plus1 = event_id + 1;
    slot->wait_handle_plus1 = wait_handle + 1;
    return event_id;
}

static void dir_notify_req_put(dir_notify_req_t *r)
{
    if (r && __sync_sub_and_fetch(&r->refs, 1) == 0) myos_free(r);
}

/* the one that wins this completes the request; nobody else touches the caller's memory */
static int dir_notify_claim(dir_notify_req_t *r)
{
    return __sync_bool_compare_and_swap(&r->claimed, 0, 1);
}

static void dir_notify_unlink_locked(dir_notify_slot_t *slot, dir_notify_req_t *r)
{
    int i;
    if (!slot) return;
    for (i = 0; i < DIR_NOTIFY_MAX_PENDING; i++)
        if (slot->pending[i] == r) { slot->pending[i] = NULL; dir_notify_req_put(r); return; }
}

/* a claimed request: IO_STATUS_BLOCK, event, completion routine (to the issuing thread), port.
 * rundown: the issuing thread is ending (ntdll_dir_notify_thread_rundown) - no completion routine */
static void dir_notify_finish_ex(dir_notify_req_t *r, NTSTATUS status, ULONG_PTR information, int rundown)
{
    extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
    extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
    extern NTSTATUS ntdll_myos_queue_user_apc_tid(int tid, void *routine, PVOID arg1, PVOID arg2, PVOID arg3);
    dir_notify_slot_t *slot;

    dn_iosb_set(r->iosb, status, information);
    dir_notify_lock();
    slot = dir_notify_slot_get(r->dir_id);
    if (slot && slot->generation == r->generation && slot->wait_event_plus1)
        myos_event_set(slot->wait_event_plus1 - 1);          /* WaitForSingleObject(directory handle) */
    dir_notify_unlock();
    if (r->user_event) NtSetEvent(r->user_event, NULL);
    if (r->apc_routine) {
        if (!rundown)
            ntdll_myos_queue_user_apc_tid(r->origin_tid, r->apc_routine, r->apc_context, dn_iosb_user(r->iosb), NULL);
    } else if (r->port && r->apc_context)
        NtSetIoCompletion(r->port, r->key, (ULONG_PTR)r->apc_context, status, (ULONG)information);
}
static void dir_notify_finish(dir_notify_req_t *r, NTSTATUS status, ULONG_PTR information)
{
    dir_notify_finish_ex(r, status, information, 0);
}

/* Complete the pending requests of a directory handle that match (thread / request; 0/NULL = all)
 * with `status`, in the calling thread.  The handle's watch is closed when no open request remains
 * (or always when the handle closes): that wakes the workers, which find their requests claimed.
 * Returns the number of requests completed here. */
static int dir_notify_cancel_ex(int dir_id, int tid, void *request, NTSTATUS status, int closing, int rundown);
static int dir_notify_cancel(int dir_id, int tid, void *request, NTSTATUS status, int closing)
{
    return dir_notify_cancel_ex(dir_id, tid, request, status, closing, 0);
}
/* rundown: only requests not bound to a completion port, completed without their completion routine */
static int dir_notify_cancel_ex(int dir_id, int tid, void *request, NTSTATUS status, int closing, int rundown)
{
    dir_notify_req_t *done[DIR_NOTIFY_MAX_PENDING];
    dir_notify_slot_t *slot;
    myos_fsnotify_event_t *spill = NULL;
    int n = 0, open_left = 0, watch = -1, i;

    dir_notify_lock();
    slot = dir_notify_slot_get(dir_id);
    if (!slot) { dir_notify_unlock(); return 0; }
    for (i = 0; i < DIR_NOTIFY_MAX_PENDING; i++) {
        dir_notify_req_t *r = slot->pending[i];
        if (!r) continue;
        if ((tid && r->origin_tid != tid) ||
            (request && dn_iosb_user(r->iosb) != request) ||
            (rundown && r->port) ||
            !dir_notify_claim(r)) {
            if (!r->claimed) open_left++;
            continue;
        }
        slot->pending[i] = NULL;                             /* the list's reference moves to done[] */
        done[n++] = r;
    }
    if (closing || !open_left) {
        if (slot->watch_plus1) { watch = slot->watch_plus1 - 1; slot->watch_plus1 = 0; }
        slot->spill_count = 0;
    }
    if (closing) {
        slot->generation++;
        slot->port = NULL;
        slot->key = 0;
        spill = slot->spill;
        slot->spill = NULL;
    }
    dir_notify_unlock();
    if (spill) myos_free(spill);
    for (i = 0; i < n; i++) {
        dir_notify_finish_ex(done[i], status, 0, rundown);
        dir_notify_req_put(done[i]);
    }
    if (watch >= 0) myos_fsnotify_close(watch);              /* wakes the workers */
    return n;
}

/* Thread exit (NtTerminateThread of the calling thread, 2026-11-25): the directory-change requests this
 * thread issued on handles not bound to a completion port are cancelled now, in this thread, while its
 * stack - where an OVERLAPPED and its buffer often live - is still there.  Windows does this at thread
 * rundown (IoCancelThreadIo); before, the request stayed pending and its late completion wrote a freed
 * (or reused) stack page.  A request a worker is completing right now is its own: it writes before it
 * unlinks, and this thread is still alive meanwhile. */
void ntdll_dir_notify_thread_rundown(int tid)
{
    size_t cap;
    if (tid <= 0) return;
    dir_notify_lock();
    cap = stubs_slot_table_capacity(&g_dir_notify_slots);
    dir_notify_unlock();
    for (size_t d = 0; d < cap; d++) {
        dir_notify_slot_t *slot;
        int mine = 0;
        dir_notify_lock();
        slot = dir_notify_slot_get((int)d);
        if (slot)
            for (int i = 0; i < DIR_NOTIFY_MAX_PENDING; i++) {
                dir_notify_req_t *r = slot->pending[i];
                if (r && r->origin_tid == tid && !r->port && !r->claimed) mine = 1;
            }
        dir_notify_unlock();
        if (mine) dir_notify_cancel_ex((int)d, tid, NULL, STATUS_CANCELLED, 0, 1);
    }
}

/* NtSetInformationFile(FileCompletionInformation) on a directory handle (ntdll_myos_file.c) */
int ntdll_dir_notify_set_completion(HANDLE handle, HANDLE port, ULONG_PTR key)
{
    int dir_id = ntdll_dir_object(handle, 1);
    dir_notify_slot_t *slot;
    if (dir_id < 0) return -1;
    dir_notify_lock();
    slot = dir_notify_slot_ensure(dir_id);
    if (slot) { slot->port = port; slot->key = key; }
    dir_notify_unlock();
    return slot ? 0 : -1;
}

/* NtCancelIoFile (tid = calling thread) / NtCancelIoFileEx (request, or all) on a directory handle */
int ntdll_dir_notify_cancel_io(HANDLE handle, int tid, void *request)
{
    int dir_id = ntdll_dir_object(handle, 0);
    if (dir_id < 0) return nt_handle_to_myos_dir(handle) < 0 ? -1 : 0;
    return dir_notify_cancel(dir_id, tid, request, STATUS_CANCELLED, 0);
}

/* an event of this process that is always set: what a wait on the handle of a file gets (Windows: the handle of a file is signalled while none
 * of its requests runs, and ours are over when the call returns; the wait used to FAIL) */
static int always_signalled(HANDLE *out)
{
    static volatile LONG made;
    if (!made) {
        int id = myos_event_create(1 /* manual reset */, 1 /* set */), w;
        if (id < 0) return 0;
        if ((w = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, id)) <= 0) { myos_event_close(id); return 0; }
        if (!__sync_bool_compare_and_swap(&made, 0, w)) { myos_handle_close(w); myos_event_close(id); }
    }
    *out = (HANDLE)(intptr_t)made;
    return 1;
}

int ntdll_map_wait_handle(HANDLE handle, HANDLE *mapped_handle)
{
    extern int ntdll_job_get_wait_handle(HANDLE handle, HANDLE *mapped_handle);
    int dir_id = nt_handle_to_myos_dir(handle);

    if (ntdll_job_get_wait_handle(handle, mapped_handle))
        return 1;
    {
        /* the console input handle: a kernel event set while keys wait (ntdll_myos_console.c) */
        extern int console_get_wait_handle(HANDLE handle, HANDLE *mapped_handle);
        if (console_get_wait_handle(handle, mapped_handle))
            return 1;
    }
    {
        extern int ntdll_iocp_get_wait_handle(HANDLE handle, HANDLE *mapped_handle);
        if (ntdll_iocp_get_wait_handle(handle, mapped_handle))
            return 1;
    }

    if (!mapped_handle) return 0;
    if (dir_id < 0) {
        extern int ntdll_named_pipe_wait_handle(HANDLE handle, HANDLE *mapped, int (*always)(HANDLE *));
        extern int ntdll_is_open_file_handle(HANDLE h);
        if (ntdll_named_pipe_wait_handle(handle, mapped_handle, always_signalled)) return 1;
        return ntdll_is_open_file_handle(handle) && always_signalled(mapped_handle);
    }

    dir_id = ntdll_dir_object(handle, 0);
    dir_notify_lock();
    dir_notify_slot_t *slot = dir_notify_slot_get(dir_id);
    if (!slot || !slot->wait_handle_plus1) {
        extern int ntdll_is_open_dir_handle(HANDLE h);
        dir_notify_unlock();
        return ntdll_is_open_dir_handle(handle) && always_signalled(mapped_handle);      /* nobody has asked for changes yet */
    }
    *mapped_handle = (HANDLE)(intptr_t)(slot->wait_handle_plus1 - 1);
    dir_notify_unlock();
    return 1;
}

/* the last handle of an open folder closes: its pending requests complete with STATUS_NOTIFY_CLEANUP (libuv
 * waits for that packet before it finishes closing an fs.watch handle), its watch goes */
void ntdll_cancel_dir_notify(HANDLE handle)
{
    int dir_id = ntdll_dir_object_take(handle);
    dir_notify_slot_t *slot;
    if (dir_id < 0 || !ntdll_dir_object_put(dir_id)) return;
    dir_notify_cancel(dir_id, 0, NULL, STATUS_NOTIFY_CLEANUP, 1);
    dir_notify_lock();
    slot = dir_notify_slot_get(dir_id);
    if (!slot) {
        dir_notify_unlock();
        return;
    }
    if (slot->wait_handle_plus1) {
        myos_handle_close(slot->wait_handle_plus1 - 1);
        slot->wait_handle_plus1 = 0;
    }
    if (slot->wait_event_plus1) {
        myos_event_close(slot->wait_event_plus1 - 1);
        slot->wait_event_plus1 = 0;
    }
    slot->refs = 0;                                          /* the number is free */
    dir_notify_unlock();
}

/* Process exit with every other thread of the process gone (ntdll_cleanup_tracked_handles after
 * NtTerminateProcess(NULL) succeeded): the handle's pending requests are dropped, not completed.
 * Nobody is left to see a completion, and an OVERLAPPED on the stack of a thread the kernel already
 * ended lies in freed memory - completing it there ended the process with 0xC0000005 instead of its
 * exit code (exitrace, 2026-11-25).  No lock is taken: a thread stopped while holding the
 * directory-notification lock would hold it for ever, and nothing else can run. */
void ntdll_dir_notify_drop_at_exit(HANDLE handle)
{
    int dir_id = ntdll_dir_object_take(handle), i;
    dir_notify_slot_t *slot;
    if (dir_id < 0) return;
    slot = dir_notify_slot_get(dir_id);
    if (!slot) return;
    for (i = 0; i < DIR_NOTIFY_MAX_PENDING; i++) {
        dir_notify_req_t *r = slot->pending[i];
        if (!r) continue;
        slot->pending[i] = NULL;
        if (dir_notify_claim(r)) dir_notify_req_put(r);  /* the list's reference; a claimed one is its finisher's */
    }
    slot->generation++;
    slot->port = NULL;
    slot->key = 0;
    slot->spill_count = 0;
    if (slot->spill) { myos_free(slot->spill); slot->spill = NULL; }
    if (slot->watch_plus1) { myos_fsnotify_close(slot->watch_plus1 - 1); slot->watch_plus1 = 0; }
    if (slot->wait_handle_plus1) { myos_handle_close(slot->wait_handle_plus1 - 1); slot->wait_handle_plus1 = 0; }
    if (slot->wait_event_plus1) { myos_event_close(slot->wait_event_plus1 - 1); slot->wait_event_plus1 = 0; }
}

static uint32_t dir_notify_filter_to_myos(ULONG filter)
{
    uint32_t ret = 0;

    if (filter & FILE_NOTIFY_CHANGE_FILE_NAME)
        ret |= MYOS_FSNOTIFY_CREATE | MYOS_FSNOTIFY_DELETE | MYOS_FSNOTIFY_RENAME;
    if (filter & FILE_NOTIFY_CHANGE_DIR_NAME)
        ret |= MYOS_FSNOTIFY_CREATE | MYOS_FSNOTIFY_DELETE;
    if (filter & (FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE |
                  FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_LAST_ACCESS |
                  FILE_NOTIFY_CHANGE_CREATION | FILE_NOTIFY_CHANGE_EA |
                  FILE_NOTIFY_CHANGE_SECURITY | FILE_NOTIFY_CHANGE_STREAM_NAME |
                  FILE_NOTIFY_CHANGE_STREAM_SIZE | FILE_NOTIFY_CHANGE_STREAM_WRITE))
        ret |= MYOS_FSNOTIFY_MODIFY;

    if (!ret)
        ret = MYOS_FSNOTIFY_CREATE | MYOS_FSNOTIFY_DELETE |
              MYOS_FSNOTIFY_MODIFY | MYOS_FSNOTIFY_RENAME;
    return ret;
}

static ULONG dir_notify_action_from_myos(uint32_t action)
{
    if (action & MYOS_FSNOTIFY_RENAME) return FILE_ACTION_RENAMED_NEW_NAME;
    if (action & MYOS_FSNOTIFY_CREATE) return FILE_ACTION_ADDED;
    if (action & MYOS_FSNOTIFY_DELETE) return FILE_ACTION_REMOVED;
    return FILE_ACTION_MODIFIED;
}

/* one FILE_NOTIFY_INFORMATION entry for `ev` at `buf + used` (the kernel's UTF-8 name as UTF-16);
 * returns its DWORD-aligned size, 0 when it does not fit */
static ULONG dir_notify_put_entry(unsigned char *buf, ULONG cap, ULONG used, const myos_fsnotify_event_t *ev)
{
    WCHAR name[260];
    ULONG n = 0, i = 0, size;
    FILE_NOTIFY_INFORMATION_NPF *fi;
    ULONG len = ev->name_len < sizeof(ev->filename) ? ev->name_len : (ULONG)sizeof(ev->filename) - 1;

    while (i < len && ev->filename[i] && n < 258) {
        unsigned c = (unsigned char)ev->filename[i++], cp = c;
        int extra = 0;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        while (extra-- > 0 && i < len && ((unsigned char)ev->filename[i] & 0xC0) == 0x80)
            cp = (cp << 6) | ((unsigned char)ev->filename[i++] & 0x3F);
        if (cp >= 0x10000 && cp <= 0x10FFFF) {
            cp -= 0x10000;
            name[n++] = (WCHAR)(0xD800 + (cp >> 10));
            name[n++] = (WCHAR)(0xDC00 + (cp & 0x3FF));
        } else {
            name[n++] = (WCHAR)cp;
        }
    }
    size = 12 + n * (ULONG)sizeof(WCHAR);                    /* the next one begins at a multiple of four, the last one is not filled up */
    if (!buf || used + size > cap) return 0;
    fi = (FILE_NOTIFY_INFORMATION_NPF *)(buf + used);
    fi->NextEntryOffset = 0;
    fi->Action = dir_notify_action_from_myos(ev->action);
    fi->FileNameLength = n * (ULONG)sizeof(WCHAR);
    memcpy(fi->FileName, name, n * sizeof(WCHAR));
    return size;
}

/* an event a full buffer could not take: the handle's next request reports it (a full spill makes
 * that request STATUS_NOTIFY_ENUM_DIR - "too many changes, enumerate the directory", like Windows) */
static void dir_notify_spill(dir_notify_req_t *r, const myos_fsnotify_event_t *ev)
{
    dir_notify_slot_t *slot;
    myos_fsnotify_event_t *fresh = (myos_fsnotify_event_t *)myos_alloc(DIR_NOTIFY_SPILL * sizeof(*fresh));
    dir_notify_lock();
    slot = dir_notify_slot_get(r->dir_id);
    if (slot && slot->generation == r->generation) {
        if (!slot->spill && fresh) { slot->spill = fresh; fresh = NULL; }
        if (slot->spill && slot->spill_count < DIR_NOTIFY_SPILL) slot->spill[slot->spill_count++] = *ev;
        else slot->spill_count = DIR_NOTIFY_SPILL + 1;       /* overflowed */
    }
    dir_notify_unlock();
    if (fresh) myos_free(fresh);
}

/* an event left over by an earlier request; 1 = taken, 0 = none, -1 = they overflowed */
static int dir_notify_unspill(dir_notify_req_t *r, myos_fsnotify_event_t *ev)
{
    dir_notify_slot_t *slot;
    int rc = 0, i;
    dir_notify_lock();
    slot = dir_notify_slot_get(r->dir_id);
    if (slot && slot->generation == r->generation && slot->spill_count) {
        if (slot->spill_count > DIR_NOTIFY_SPILL || !slot->spill) { slot->spill_count = 0; rc = -1; }
        else {
            *ev = slot->spill[0];
            for (i = 1; i < slot->spill_count; i++) slot->spill[i - 1] = slot->spill[i];
            slot->spill_count--;
            rc = 1;
        }
    }
    dir_notify_unlock();
    return rc;
}

extern int ntdll_dir_trace_on(void);
extern void ntdll_dir_trace(const char *op, HANDLE h, const char *path, const char *detail);
static void dir_notify_worker(void *arg)
{
    dir_notify_req_t *r = (dir_notify_req_t *)arg;
    ULONG cap = r->buffer ? r->buffer_size : 0;
    unsigned char *tmp = cap ? (unsigned char *)myos_alloc(cap) : NULL;
    NTSTATUS status = STATUS_NOTIFY_ENUM_DIR;
    ULONG used = 0, last = 0;
    int count = 0, overflow = 0, done = 0, quiet = 0;
    myos_fsnotify_event_t ev;
    dir_notify_slot_t *slot;

    while (!done && !r->claimed) {
        int got = dir_notify_unspill(r, &ev);
        if (got < 0) { overflow = 1; count = 1; break; }
        if (!got) {
            if (count) {                                     /* a burst: wait a little for the rest */
                myos_fsnotify_info_t info;
                if (myos_fsnotify_query(r->watch_id, &info) < 0 || !info.pending) {
                    if (++quiet > 2) break;
                    myos_sleep(1);
                    continue;
                }
            }
            got = myos_fsnotify_read(r->watch_id, &ev, 1);   /* blocks until a change or the watch closes */
            if (got < 0) {
                if (!count) {                                /* the watch went away under an open request */
                    if (dir_notify_claim(r)) dir_notify_finish(r, STATUS_NOTIFY_CLEANUP, 0);
                    done = 1;
                }
                break;
            }
            if (!got) continue;
        }
        if (r->claimed) { dir_notify_spill(r, &ev); break; } /* cancelled meanwhile: keep it for others */
        if (ev.action & MYOS_FSNOTIFY_OVERFLOW) { overflow = 1; count++; continue; }   /* kernel lost some */
        if (!(ev.action & r->want)) continue;
        if (overflow || !cap || !tmp) { overflow = 1; count++; continue; }
        {
            ULONG at = (used + 3) & ~3u, size = dir_notify_put_entry(tmp, cap, at, &ev);
            if (!size) {
                if (!count) overflow = 1;                    /* not even one entry fits */
                else dir_notify_spill(r, &ev);
                count++;
                break;
            }
            if (count) ((FILE_NOTIFY_INFORMATION_NPF *)(tmp + last))->NextEntryOffset = at - last;
            last = at;
            used = at + size;
            count++;
            quiet = 0;
        }
    }
    if (!done && count && dir_notify_claim(r)) {
        if (overflow) { status = STATUS_NOTIFY_ENUM_DIR; used = 0; }
        else { status = STATUS_SUCCESS; memcpy(r->buffer, tmp, used); }
        if (ntdll_dir_trace_on()) {
            char d[200];
            snprintf(d, sizeof(d), "%d change(s), the last: action 0x%lx '%.60s' -> 0x%lx bytes %lu", count, (unsigned long)ev.action, ev.filename, (unsigned long)status, (unsigned long)used);
            ntdll_dir_trace("changes", r->handle, NULL, d);
        }
        dir_notify_finish(r, status, used);
    }
    if (tmp) myos_free(tmp);
    dir_notify_lock();
    slot = dir_notify_slot_get(r->dir_id);
    if (slot && slot->generation == r->generation) dir_notify_unlink_locked(slot, r);
    dir_notify_unlock();
    dir_notify_req_put(r);                                   /* the worker's reference */
    myos_thread_exit(0);
}

typedef short CSHORT_NPF;

typedef struct _CLIENT_ID_NPF {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} CLIENT_ID_NPF;

typedef struct _STRING_NPF {
    USHORT Length;
    USHORT MaximumLength;
    CHAR *Buffer;
} STRING_NPF, *PSTRING_NPF;

typedef struct _PORT_MESSAGE_NPF {
    union {
        struct {
            CSHORT_NPF DataLength;
            CSHORT_NPF TotalLength;
        } s1;
        ULONG Length;
    } u1;
    union {
        struct {
            CSHORT_NPF Type;
            CSHORT_NPF DataInfoOffset;
        } s2;
        ULONG ZeroInit;
    } u2;
    CLIENT_ID_NPF ClientId;
    ULONG MessageId;
    union {
        ULONG_PTR ClientViewSize;
        ULONG CallbackId;
    };
} PORT_MESSAGE_NPF;

typedef ULONG CSR_API_NUMBER_NPF;

typedef struct _CSR_CAPTURE_BUFFER_NPF {
    ULONG Size;
    struct _CSR_CAPTURE_BUFFER_NPF *PreviousCaptureBuffer;
    ULONG PointerCount;
    PVOID BufferEnd;
    ULONG_PTR PointerOffsetsArray[1];
} CSR_CAPTURE_BUFFER_NPF, *PCSR_CAPTURE_BUFFER_NPF;

typedef struct _CSR_CLIENT_CONNECT_NPF {
    ULONG ServerId;
    PVOID ConnectionInfo;
    ULONG ConnectionInfoSize;
} CSR_CLIENT_CONNECT_NPF;

typedef struct _CSR_SET_PRIORITY_CLASS_NPF {
    HANDLE hProcess;
    ULONG PriorityClass;
} CSR_SET_PRIORITY_CLASS_NPF;

typedef struct _CSR_IDENTIFY_ALERTABLE_THREAD_NPF {
    CLIENT_ID_NPF Cid;
} CSR_IDENTIFY_ALERTABLE_THREAD_NPF;

typedef struct _CSR_API_MESSAGE_NPF {
    PORT_MESSAGE_NPF Header;
    PCSR_CAPTURE_BUFFER_NPF CsrCaptureData;
    CSR_API_NUMBER_NPF ApiNumber;
    NTSTATUS Status;
    ULONG Reserved;
    union {
        CSR_CLIENT_CONNECT_NPF CsrClientConnect;
        CSR_SET_PRIORITY_CLASS_NPF SetPriorityClass;
        CSR_IDENTIFY_ALERTABLE_THREAD_NPF IdentifyAlertableThread;
        ULONG_PTR ApiMessageData[39];
    } Data;
} CSR_API_MESSAGE_NPF, *PCSR_API_MESSAGE_NPF;

typedef struct _PROCESS_PRIORITY_CLASS_NPF {
    BOOLEAN Foreground;
    unsigned char PriorityClass;
} PROCESS_PRIORITY_CLASS_NPF;

#define CSRSRV_SERVERDLL_INDEX_NPF 0
#define CsrpClientConnect_NPF 0
#define CsrpThreadConnect_NPF 1
#define CsrpProfileControl_NPF 2
#define CsrpIdentifyAlertableThread_NPF 3
#define CsrpSetPriorityClass_NPF 4
#define PROCESSINFOCLASS_ProcessPriorityClass_NPF 18
#define PROCESS_PRIOCLASS_IDLE_NPF          1
#define PROCESS_PRIOCLASS_NORMAL_NPF        2
#define PROCESS_PRIOCLASS_HIGH_NPF          3
#define PROCESS_PRIOCLASS_REALTIME_NPF      4
#define PROCESS_PRIOCLASS_BELOW_NORMAL_NPF  5
#define PROCESS_PRIOCLASS_ABOVE_NORMAL_NPF  6
#define CSR_CREATE_API_NUMBER_NPF(server_id, api_id) \
    ((CSR_API_NUMBER_NPF)(((server_id) << 16) | ((api_id) & 0xffffu)))
#define CSR_API_NUMBER_TO_SERVER_ID_NPF(api_number) ((ULONG)((api_number) >> 16))
#define CSR_API_NUMBER_TO_API_ID_NPF(api_number)    ((ULONG)((api_number) & 0xffffu))
#define CSR_CAPTURE_HEADER_SIZE_NPF ((size_t)offsetof(CSR_CAPTURE_BUFFER_NPF, PointerOffsetsArray))
#define CSR_CAPTURE_INITIAL_SLOTS_NPF 32

typedef struct _csr_capture_slot_t {
    PCSR_CAPTURE_BUFFER_NPF capture;
    ULONG capacity;
    unsigned char *payload_begin;
    unsigned char *payload_cur;
    unsigned char *payload_end;
} csr_capture_slot_t;

static stubs_slot_table_t g_csr_capture_slots;
static volatile int g_csr_capture_lock = 0;
static volatile int g_csr_connected = 0;
static ULONG g_csr_server_id = 0;
static HANDLE g_csr_process_id = NULL;

static void csr_capture_lock(void)
{
    while (__sync_lock_test_and_set(&g_csr_capture_lock, 1)) myos_task_yield();
}

static void csr_capture_unlock(void)
{
    __sync_lock_release(&g_csr_capture_lock);
}

static csr_capture_slot_t *csr_capture_slot_lookup(PCSR_CAPTURE_BUFFER_NPF capture)
{
    size_t capacity = stubs_slot_table_capacity(&g_csr_capture_slots);
    size_t i;

    for (i = 0; i < capacity; ++i) {
        csr_capture_slot_t *slot = (csr_capture_slot_t *)stubs_slot_table_get(&g_csr_capture_slots, i);
        if (slot && slot->capture == capture) return slot;
    }
    return NULL;
}

static csr_capture_slot_t *csr_capture_slot_reserve(
    PCSR_CAPTURE_BUFFER_NPF capture, ULONG capacity,
    unsigned char *payload_begin, unsigned char *payload_end)
{
    size_t i;
    size_t table_capacity;

    if (!stubs_slot_table_ensure(&g_csr_capture_slots, CSR_CAPTURE_INITIAL_SLOTS_NPF - 1,
                                 CSR_CAPTURE_INITIAL_SLOTS_NPF, sizeof(csr_capture_slot_t)))
        return NULL;

    table_capacity = stubs_slot_table_capacity(&g_csr_capture_slots);
    for (i = 0; i < table_capacity; ++i) {
        csr_capture_slot_t *slot = (csr_capture_slot_t *)stubs_slot_table_get(&g_csr_capture_slots, i);
        if (slot && !slot->capture) {
            slot->capture = capture;
            slot->capacity = capacity;
            slot->payload_begin = payload_begin;
            slot->payload_cur = payload_begin;
            slot->payload_end = payload_end;
            return slot;
        }
    }
    if (stubs_slot_table_ensure(&g_csr_capture_slots, table_capacity,
                                CSR_CAPTURE_INITIAL_SLOTS_NPF, sizeof(csr_capture_slot_t))) {
        csr_capture_slot_t *slot =
            (csr_capture_slot_t *)stubs_slot_table_get(&g_csr_capture_slots, table_capacity);
        if (slot) {
            slot->capture = capture;
            slot->capacity = capacity;
            slot->payload_begin = payload_begin;
            slot->payload_cur = payload_begin;
            slot->payload_end = payload_end;
            return slot;
        }
    }
    return NULL;
}

static void csr_capture_slot_release(PCSR_CAPTURE_BUFFER_NPF capture)
{
    csr_capture_slot_t *slot;

    slot = csr_capture_slot_lookup(capture);
    if (slot) memset(slot, 0, sizeof(*slot));
}

static ULONG csr_capture_alloc_ptr(
    PCSR_CAPTURE_BUFFER_NPF capture, ULONG message_length, PVOID *captured_data)
{
    ULONG aligned_length = 0;
    csr_capture_slot_t *slot;
    uintptr_t next;

    if (!capture || !captured_data) return 0;

    csr_capture_lock();
    slot = csr_capture_slot_lookup(capture);
    if (!slot || capture->PointerCount >= slot->capacity) {
        csr_capture_unlock();
        *captured_data = NULL;
        return 0;
    }

    if (!message_length) {
        *captured_data = NULL;
        capture->PointerOffsetsArray[capture->PointerCount++] = 0;
        csr_capture_unlock();
        return 0;
    }

    aligned_length = (message_length + 3u) & ~3u;
    next = (uintptr_t)slot->payload_cur + aligned_length;
    if (next > (uintptr_t)slot->payload_end) {
        csr_capture_unlock();
        *captured_data = NULL;
        return 0;
    }

    *captured_data = slot->payload_cur;
    capture->PointerOffsetsArray[capture->PointerCount++] = (ULONG_PTR)captured_data;
    slot->payload_cur = (unsigned char *)next;
    capture->BufferEnd = slot->payload_cur;
    csr_capture_unlock();
    return aligned_length;
}

static NTSTATUS csr_set_priority_class_internal(HANDLE process, ULONG *priority_class)
{
    PROCESS_PRIORITY_CLASS_NPF info;

    if (!priority_class) return STATUS_INVALID_PARAMETER;
    switch (*priority_class) {
    case PROCESS_PRIOCLASS_IDLE_NPF:
    case PROCESS_PRIOCLASS_NORMAL_NPF:
    case PROCESS_PRIOCLASS_HIGH_NPF:
    case PROCESS_PRIOCLASS_REALTIME_NPF:
    case PROCESS_PRIOCLASS_BELOW_NORMAL_NPF:
    case PROCESS_PRIOCLASS_ABOVE_NORMAL_NPF:
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }

    memset(&info, 0, sizeof(info));
    info.Foreground = 0;
    info.PriorityClass = (unsigned char)*priority_class;
    return NtSetInformationProcess(process, PROCESSINFOCLASS_ProcessPriorityClass_NPF,
                                   &info, sizeof(info));
}

PCSR_CAPTURE_BUFFER_NPF __attribute__((stdcall)) CsrAllocateCaptureBuffer(
    ULONG ArgumentCount, ULONG BufferSize)
{
    PCSR_CAPTURE_BUFFER_NPF capture;
    csr_capture_slot_t *slot;
    HANDLE heap;
    size_t offsets_size, total_size;
    unsigned char *payload_begin, *payload_end;

    DBG_ENTER("NTDLL", "CsrAllocateCaptureBuffer");
    DBG_ARG_UINT("ArgumentCount", ArgumentCount);
    DBG_SEP(); DBG_ARG_UINT("BufferSize", BufferSize);
    DBG_END_ARGS();

    offsets_size = (size_t)ArgumentCount * sizeof(ULONG_PTR);
    total_size = CSR_CAPTURE_HEADER_SIZE_NPF + offsets_size + (size_t)BufferSize + ((size_t)ArgumentCount * 3u);
    total_size = (total_size + 3u) & ~3u;
    if (!ArgumentCount || total_size < CSR_CAPTURE_HEADER_SIZE_NPF || total_size > 0x7fffffffu) return NULL;

    heap = RtlGetProcessHeap();
    if (!heap) return NULL;
    capture = (PCSR_CAPTURE_BUFFER_NPF)RtlAllocateHeap(heap, 0, total_size);
    if (!capture) return NULL;

    memset(capture, 0, total_size);
    payload_begin = (unsigned char *)capture + CSR_CAPTURE_HEADER_SIZE_NPF + offsets_size;
    payload_end = (unsigned char *)capture + total_size;

    csr_capture_lock();
    slot = csr_capture_slot_reserve(capture, ArgumentCount, payload_begin, payload_end);
    csr_capture_unlock();
    if (!slot) {
        RtlFreeHeap(heap, 0, capture);
        return NULL;
    }

    capture->Size = (ULONG)total_size;
    capture->BufferEnd = payload_begin;
    return capture;
}

ULONG __attribute__((stdcall)) CsrAllocateCapturePointer(
    PCSR_CAPTURE_BUFFER_NPF CaptureBuffer, ULONG MessageLength, PVOID *CapturedData)
{
    DBG_ENTER("NTDLL", "CsrAllocateCapturePointer");
    DBG_ARG_HEX("CaptureBuffer", CaptureBuffer);
    DBG_SEP(); DBG_ARG_UINT("MessageLength", MessageLength);
    DBG_SEP(); DBG_ARG_HEX("CapturedData", CapturedData);
    DBG_END_ARGS();
    return csr_capture_alloc_ptr(CaptureBuffer, MessageLength, CapturedData);
}

ULONG __attribute__((stdcall)) CsrAllocateMessagePointer(
    PCSR_CAPTURE_BUFFER_NPF CaptureBuffer, ULONG MessageLength, PVOID *CapturedData)
{
    DBG_ENTER("NTDLL", "CsrAllocateMessagePointer");
    DBG_ARG_HEX("CaptureBuffer", CaptureBuffer);
    DBG_SEP(); DBG_ARG_UINT("MessageLength", MessageLength);
    DBG_SEP(); DBG_ARG_HEX("CapturedData", CapturedData);
    DBG_END_ARGS();
    return csr_capture_alloc_ptr(CaptureBuffer, MessageLength, CapturedData);
}

void __attribute__((stdcall)) CsrCaptureMessageBuffer(
    PCSR_CAPTURE_BUFFER_NPF CaptureBuffer, PVOID MessageBuffer,
    ULONG MessageLength, PVOID *CapturedData)
{
    DBG_ENTER("NTDLL", "CsrCaptureMessageBuffer");
    DBG_ARG_HEX("CaptureBuffer", CaptureBuffer);
    DBG_SEP(); DBG_ARG_HEX("MessageBuffer", MessageBuffer);
    DBG_SEP(); DBG_ARG_UINT("MessageLength", MessageLength);
    DBG_SEP(); DBG_ARG_HEX("CapturedData", CapturedData);
    DBG_END_ARGS();

    if (!CsrAllocateMessagePointer(CaptureBuffer, MessageLength, CapturedData)) return;
    if (MessageBuffer && MessageLength && CapturedData && *CapturedData)
        memcpy(*CapturedData, MessageBuffer, MessageLength);
}

void __attribute__((stdcall)) CsrCaptureMessageString(
    PCSR_CAPTURE_BUFFER_NPF CaptureBuffer, const CHAR *String,
    ULONG StringLength, ULONG MaximumLength, PSTRING_NPF CapturedString)
{
    ULONG allocated = 0;

    DBG_ENTER("NTDLL", "CsrCaptureMessageString");
    DBG_ARG_HEX("CaptureBuffer", CaptureBuffer);
    DBG_SEP(); DBG_ARG_HEX("String", String);
    DBG_SEP(); DBG_ARG_UINT("StringLength", StringLength);
    DBG_SEP(); DBG_ARG_UINT("MaximumLength", MaximumLength);
    DBG_SEP(); DBG_ARG_HEX("CapturedString", CapturedString);
    DBG_END_ARGS();

    if (!CapturedString) return;
    memset(CapturedString, 0, sizeof(*CapturedString));
    if (StringLength > MaximumLength) StringLength = MaximumLength;
    allocated = CsrAllocateMessagePointer(CaptureBuffer, MaximumLength,
                                          (PVOID *)&CapturedString->Buffer);
    CapturedString->Length = (USHORT)StringLength;
    CapturedString->MaximumLength = (USHORT)allocated;
    if (String && StringLength && CapturedString->Buffer)
        memcpy(CapturedString->Buffer, String, StringLength);
    if (CapturedString->Buffer && CapturedString->Length < CapturedString->MaximumLength)
        CapturedString->Buffer[CapturedString->Length] = '\0';
}

LARGE_INTEGER_S * __attribute__((stdcall)) CsrCaptureTimeout(
    ULONG Milliseconds, LARGE_INTEGER_S *Timeout)
{
    DBG_ENTER("NTDLL", "CsrCaptureTimeout");
    DBG_ARG_UINT("Milliseconds", Milliseconds);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();

    if (!Timeout) return NULL;
    if (Milliseconds == 0xffffffffu) return NULL;
    Timeout->QuadPart = -((int64_t)Milliseconds * 10000ll);
    return Timeout;
}

NTSTATUS __attribute__((stdcall)) CsrClientCallServer(
    PCSR_API_MESSAGE_NPF ApiMessage, PCSR_CAPTURE_BUFFER_NPF CaptureBuffer,
    CSR_API_NUMBER_NPF ApiNumber, ULONG DataLength)
{
    ULONG api_id;

    DBG_ENTER("NTDLL", "CsrClientCallServer");
    DBG_ARG_HEX("ApiMessage", ApiMessage);
    DBG_SEP(); DBG_ARG_HEX("CaptureBuffer", CaptureBuffer);
    DBG_SEP(); DBG_ARG_UINT("ApiNumber", ApiNumber);
    DBG_SEP(); DBG_ARG_UINT("DataLength", DataLength);
    DBG_END_ARGS();

    if (!ApiMessage) return STATUS_INVALID_PARAMETER;
    if (DataLength > (0x7fffu - sizeof(CSR_API_MESSAGE_NPF))) {
        ApiMessage->Status = STATUS_INVALID_PARAMETER;
        return ApiMessage->Status;
    }

    ApiMessage->Header.u2.ZeroInit = 0;
    ApiMessage->Header.u1.s1.DataLength = (CSHORT_NPF)(
        DataLength + offsetof(CSR_API_MESSAGE_NPF, Data) - sizeof(ApiMessage->Header));
    ApiMessage->Header.u1.s1.TotalLength = (CSHORT_NPF)(
        DataLength + sizeof(CSR_API_MESSAGE_NPF) - sizeof(ApiMessage->Data));
    ApiMessage->Header.ClientId.UniqueProcess = (HANDLE)(uintptr_t)myos_get_pid();
    ApiMessage->Header.ClientId.UniqueThread = (HANDLE)(uintptr_t)myos_thread_self();
    ApiMessage->ApiNumber = ApiNumber;
    ApiMessage->CsrCaptureData = CaptureBuffer;
    ApiMessage->Reserved = 0;

    if (CaptureBuffer) {
        csr_capture_lock();
        if (!csr_capture_slot_lookup(CaptureBuffer)) {
            csr_capture_unlock();
            ApiMessage->Status = STATUS_INVALID_PARAMETER;
            return ApiMessage->Status;
        }
        csr_capture_unlock();
    }

    if (CSR_API_NUMBER_TO_SERVER_ID_NPF(ApiNumber) != CSRSRV_SERVERDLL_INDEX_NPF) {
        ApiMessage->Status = STATUS_NOT_SUPPORTED;
        return ApiMessage->Status;
    }

    api_id = CSR_API_NUMBER_TO_API_ID_NPF(ApiNumber);
    switch (api_id) {
    case CsrpClientConnect_NPF:
        g_csr_connected = 1;
        ApiMessage->Status = STATUS_SUCCESS;
        break;
    case CsrpThreadConnect_NPF:
        ApiMessage->Status = NtRegisterThreadTerminatePort((HANDLE)(uintptr_t)myos_get_pid());
        break;
    case CsrpIdentifyAlertableThread_NPF:
        ApiMessage->Data.IdentifyAlertableThread.Cid.UniqueProcess = (HANDLE)(uintptr_t)myos_get_pid();
        ApiMessage->Data.IdentifyAlertableThread.Cid.UniqueThread = (HANDLE)(uintptr_t)myos_thread_self();
        ApiMessage->Status = STATUS_SUCCESS;
        break;
    case CsrpSetPriorityClass_NPF:
        ApiMessage->Status = csr_set_priority_class_internal(
            ApiMessage->Data.SetPriorityClass.hProcess,
            &ApiMessage->Data.SetPriorityClass.PriorityClass);
        break;
    default:
        ApiMessage->Status = STATUS_NOT_SUPPORTED;
        break;
    }

    return ApiMessage->Status;
}

NTSTATUS __attribute__((stdcall)) CsrClientConnectToServer(
    const WCHAR *ObjectDirectory, ULONG ServerId, PVOID ConnectionInfo,
    ULONG *ConnectionInfoSize, BOOLEAN *ServerToServerCall)
{
    DBG_ENTER("NTDLL", "CsrClientConnectToServer");
    DBG_ARG_HEX("ObjectDirectory", ObjectDirectory);
    DBG_SEP(); DBG_ARG_UINT("ServerId", ServerId);
    DBG_SEP(); DBG_ARG_HEX("ConnectionInfo", ConnectionInfo);
    DBG_SEP(); DBG_ARG_HEX("ConnectionInfoSize", ConnectionInfoSize);
    DBG_SEP(); DBG_ARG_HEX("ServerToServerCall", ServerToServerCall);
    DBG_END_ARGS();

    if (ConnectionInfo && (!ConnectionInfoSize || !*ConnectionInfoSize))
        return STATUS_INVALID_PARAMETER;

    g_csr_connected = 1;
    g_csr_server_id = ServerId;
    g_csr_process_id = (HANDLE)(uintptr_t)myos_get_pid();
    if (ServerToServerCall) *ServerToServerCall = FALSE;
    (void)ObjectDirectory;
    return STATUS_SUCCESS;
}

ULONG __attribute__((stdcall)) CsrClientMaxMessage(void)
{
    DBG_ENTER("NTDLL", "CsrClientMaxMessage");
    DBG_END_ARGS();
    return (ULONG)sizeof(CSR_API_MESSAGE_NPF);
}

NTSTATUS __attribute__((stdcall)) CsrClientSendMessage(PCSR_API_MESSAGE_NPF ApiMessage)
{
    DBG_ENTER("NTDLL", "CsrClientSendMessage");
    DBG_ARG_HEX("ApiMessage", ApiMessage);
    DBG_END_ARGS();
    if (!ApiMessage) return STATUS_INVALID_PARAMETER;
    ApiMessage->Status = STATUS_NOT_SUPPORTED;
    return ApiMessage->Status;
}

NTSTATUS __attribute__((stdcall)) CsrClientThreadConnect(void)
{
    DBG_ENTER("NTDLL", "CsrClientThreadConnect");
    DBG_END_ARGS();
    return NtRegisterThreadTerminatePort((HANDLE)(uintptr_t)myos_get_pid());
}

void __attribute__((stdcall)) CsrFreeCaptureBuffer(PCSR_CAPTURE_BUFFER_NPF CaptureBuffer)
{
    HANDLE heap;

    DBG_ENTER("NTDLL", "CsrFreeCaptureBuffer");
    DBG_ARG_HEX("CaptureBuffer", CaptureBuffer);
    DBG_END_ARGS();

    if (!CaptureBuffer) return;
    heap = RtlGetProcessHeap();
    csr_capture_lock();
    csr_capture_slot_release(CaptureBuffer);
    csr_capture_unlock();
    if (heap) RtlFreeHeap(heap, 0, CaptureBuffer);
}

HANDLE __attribute__((stdcall)) CsrGetProcessId(void)
{
    DBG_ENTER("NTDLL", "CsrGetProcessId");
    DBG_END_ARGS();
    if (g_csr_process_id) return g_csr_process_id;
    return (HANDLE)(uintptr_t)myos_get_pid();
}

NTSTATUS __attribute__((stdcall)) CsrIdentifyAlertableThread(void)
{
    DBG_ENTER("NTDLL", "CsrIdentifyAlertableThread");
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) CsrNewThread(void)
{
    DBG_ENTER("NTDLL", "CsrNewThread");
    DBG_END_ARGS();
    return NtRegisterThreadTerminatePort((HANDLE)(uintptr_t)myos_get_pid());
}

void __attribute__((stdcall)) CsrProbeForRead(PVOID Address, ULONG Length, ULONG Alignment)
{
    volatile unsigned char value;
    volatile unsigned char *ptr;

    DBG_ENTER("NTDLL", "CsrProbeForRead");
    DBG_ARG_HEX("Address", Address);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_UINT("Alignment", Alignment);
    DBG_END_ARGS();

    if (!Length) return;
    if (!Address) RtlRaiseStatus(STATUS_ACCESS_VIOLATION);
    if (Alignment > 1 && ((uintptr_t)Address & (Alignment - 1u)))
        RtlRaiseStatus(STATUS_DATATYPE_MISALIGNMENT);
    ptr = (volatile unsigned char *)Address;
    value = *ptr;
    ptr = (volatile unsigned char *)Address + Length - 1u;
    value = *ptr;
    (void)value;
}

void __attribute__((stdcall)) CsrProbeForWrite(PVOID Address, ULONG Length, ULONG Alignment)
{
    volatile unsigned char *ptr;

    DBG_ENTER("NTDLL", "CsrProbeForWrite");
    DBG_ARG_HEX("Address", Address);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_UINT("Alignment", Alignment);
    DBG_END_ARGS();

    if (!Length) return;
    if (!Address) RtlRaiseStatus(STATUS_ACCESS_VIOLATION);
    if (Alignment > 1 && ((uintptr_t)Address & (Alignment - 1u)))
        RtlRaiseStatus(STATUS_DATATYPE_MISALIGNMENT);
    ptr = (volatile unsigned char *)Address;
    *ptr = *ptr;
    ptr = (volatile unsigned char *)Address + Length - 1u;
    *ptr = *ptr;
}

NTSTATUS __attribute__((stdcall)) CsrSetPriorityClass(HANDLE Process, ULONG *PriorityClass)
{
    DBG_ENTER("NTDLL", "CsrSetPriorityClass");
    DBG_ARG_HEX("Process", Process);
    DBG_SEP(); DBG_ARG_HEX("PriorityClass", PriorityClass);
    DBG_END_ARGS();
    return csr_set_priority_class_internal(Process, PriorityClass);
}

NTSTATUS __attribute__((stdcall)) CsrpProcessCallbackRequest(PCSR_API_MESSAGE_NPF ApiMessage)
{
    DBG_ENTER("NTDLL", "CsrpProcessCallbackRequest");
    DBG_ARG_HEX("ApiMessage", ApiMessage);
    DBG_END_ARGS();
    if (!ApiMessage) return STATUS_INVALID_PARAMETER;
    ApiMessage->Status = STATUS_NOT_SUPPORTED;
    return ApiMessage->Status;
}

#ifndef NTDLL_MYOS_ALPC_TYPES_DEFINED
#define NTDLL_MYOS_ALPC_TYPES_DEFINED
typedef struct _ALPC_MESSAGE_ATTRIBUTES_NPF {
    ULONG AllocatedAttributes;
    ULONG ValidAttributes;
} ALPC_MESSAGE_ATTRIBUTES_NPF;

typedef struct _ALPC_SECURITY_ATTR_NPF {
    ULONG Flags;
    PVOID QoS;
    HANDLE ContextHandle;
} ALPC_SECURITY_ATTR_NPF;

typedef struct _ALPC_VIEW_ATTR_NPF {
    ULONG Flags;
    HANDLE SectionHandle;
    void *ViewBase;
    size_t ViewSize;
} ALPC_VIEW_ATTR_NPF;

typedef struct _ALPC_CONTEXT_ATTR_NPF {
    void *PortContext;
    void *MessageContext;
    ULONG Sequence;
    ULONG MessageId;
    ULONG CallbackId;
} ALPC_CONTEXT_ATTR_NPF;

typedef struct _ALPC_HANDLE_ATTR_NPF {
    ULONG Flags;
    HANDLE Handle;
    ULONG ObjectType;
    ACCESS_MASK DesiredAccess;
} ALPC_HANDLE_ATTR_NPF;

typedef struct _ALPC_TOKEN_ATTR_NPF {
    ULONGLONG TokenId;
    ULONGLONG AuthenticationId;
    ULONGLONG ModifiedId;
} ALPC_TOKEN_ATTR_NPF;

typedef struct _ALPC_DIRECT_ATTR_NPF {
    HANDLE Event;
} ALPC_DIRECT_ATTR_NPF;

typedef struct _ALPC_WORK_ON_BEHALF_ATTR_NPF {
    ULONGLONG Ticket;
} ALPC_WORK_ON_BEHALF_ATTR_NPF;

#define ALPC_MESSAGE_SECURITY_ATTRIBUTE_NPF       0x80000000u
#define ALPC_MESSAGE_VIEW_ATTRIBUTE_NPF           0x40000000u
#define ALPC_MESSAGE_CONTEXT_ATTRIBUTE_NPF        0x20000000u
#define ALPC_MESSAGE_HANDLE_ATTRIBUTE_NPF         0x10000000u
#define ALPC_MESSAGE_TOKEN_ATTRIBUTE_NPF          0x08000000u
#define ALPC_MESSAGE_DIRECT_ATTRIBUTE_NPF         0x04000000u
#define ALPC_MESSAGE_WORK_ON_BEHALF_ATTRIBUTE_NPF 0x02000000u
#define ALPC_MESSAGE_ATTRIBUTE_ALL_NPF            0xfe000000u
#endif

static size_t myos_alpc_header_size_internal(ULONG attributes);
static void *myos_alpc_message_attribute_ptr(ALPC_MESSAGE_ATTRIBUTES_NPF *attrs, ULONG attribute);

/* === ALPC stubs ===
 * Asynchronous Local Procedure Call â€” NT-internal IPC, no MyOS counterpart. */
size_t __attribute__((stdcall)) AlpcGetHeaderSize(ULONG attributes)
{
    DBG_ENTER("NTDLL", "AlpcGetHeaderSize");
    DBG_ARG_UINT("attributes", attributes);
    DBG_END_ARGS();
    return myos_alpc_header_size_internal(attributes);          /* bits without a meaning count nothing (Windows 11, probe alpc.c) */
}

void * __attribute__((stdcall)) AlpcGetMessageAttribute(void *attributes, ULONG attribute)
{
    DBG_ENTER("NTDLL", "AlpcGetMessageAttribute");
    DBG_ARG_HEX("attributes", attributes);
    DBG_SEP(); DBG_ARG_UINT("attribute", attribute);
    DBG_END_ARGS();
    if (!attribute || (attribute & (attribute - 1))) return NULL;
    return myos_alpc_message_attribute_ptr((ALPC_MESSAGE_ATTRIBUTES_NPF *)attributes, attribute);
}

NTSTATUS __attribute__((stdcall)) AlpcInitializeMessageAttribute(ULONG attributes, void *buffer, size_t buffer_size, size_t *required_size)
{
    size_t needed;

    DBG_ENTER("NTDLL", "AlpcInitializeMessageAttribute");
    DBG_ARG_UINT("attributes", attributes);
    DBG_SEP(); DBG_ARG_HEX("buffer", buffer);
    DBG_SEP(); DBG_ARG_UINT("buffer_size", (ULONG_PTR)buffer_size);
    DBG_SEP(); DBG_ARG_HEX("required_size", required_size);
    DBG_END_ARGS();

    needed = myos_alpc_header_size_internal(attributes);
    if (required_size) *required_size = needed;
    if (!buffer || buffer_size < needed) return STATUS_BUFFER_TOO_SMALL;

    memset(buffer, 0, needed);
    ((ALPC_MESSAGE_ATTRIBUTES_NPF *)buffer)->AllocatedAttributes = attributes;
    ((ALPC_MESSAGE_ATTRIBUTES_NPF *)buffer)->ValidAttributes = 0;
    return STATUS_SUCCESS;
}

/* === API Set stubs ===
 * Windows API set redirection â€” not used by MyOS DLL layout. */
/* ApiSetQueryApiSetPresence* implemented by vendored Wine loader.c */

/* =====================================================================
 * Nt* functions â€” upgraded to functional stubs where safe
 * ===================================================================== */

/* --- Safe STATUS_SUCCESS (no-op, no harm) --- */
/* NtFlushInstructionCache: JIT compilers (Firefox JS, .NET) write code and then call
 * FlushInstructionCache; on ARM64 hardware the I-cache really must be synced. */
NTSTATUS __attribute__((stdcall)) NtFlushInstructionCache(HANDLE ProcessHandle, const void *BaseAddress, uintptr_t Length)
{
    DBG_ENTER("NTDLL", "NtFlushInstructionCache"); DBG_END_ARGS();
    (void)ProcessHandle;
    myos_icache_sync((uint64_t)(uintptr_t)BaseAddress, BaseAddress ? (uint64_t)Length : 0);
    return STATUS_SUCCESS;
}
/* NtFlushKey â€” removed: implemented in ntdll_myos_registry.c */
/* NtFlushBuffersFile / NtFlushBuffersFileEx â€” implemented in ntdll_myos_file.c */
SUCCESS_FUNC(NtDisplayString)
/* NtSetInformationKey â€” implemented in ntdll_myos_registry.c */
/* NtSetSecurityObject — implemented in ntdll_myos_security.c */
/* NtSetVolumeInformationFile â€” implemented in ntdll_myos_file.c */
/* NtMakeTemporaryObject â€” implemented in ntdll_myos_misc.c */
SUCCESS_FUNC(NtSetLdtEntries)
SUCCESS_FUNC(NtSetIntervalProfile)
SUCCESS_FUNC(NtSetDebugFilterState)
SUCCESS_FUNC(NtCompactKeys)
SUCCESS_FUNC(NtCompressKey)

NTSTATUS __attribute__((stdcall)) NtFlushProcessWriteBuffers(void)
{
    DBG_ENTER("NTDLL", "NtFlushProcessWriteBuffers");
    DBG_END_ARGS();

    /* for every processor that runs this program, not only for this one (kernel/syscall.c sys_flush_writes; probe fpwb.c) */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    myos_flush_writes();
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtSetInformationVirtualMemory(
    HANDLE ProcessHandle, VIRTUAL_MEMORY_INFORMATION_CLASS_NPF VmInformationClass,
    ULONG_PTR NumberOfEntries, MEMORY_RANGE_ENTRY_NPF *VirtualAddresses,
    PVOID VmInformation, ULONG VmInformationLength)
{
    ULONG flags = 0;
    ULONG_PTR i;

    DBG_ENTER("NTDLL", "NtSetInformationVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("VmInformationClass", (ULONG_PTR)VmInformationClass);
    DBG_SEP(); DBG_ARG_UINT("NumberOfEntries", NumberOfEntries);
    DBG_SEP(); DBG_ARG_HEX("VirtualAddresses", VirtualAddresses);
    DBG_SEP(); DBG_ARG_HEX("VmInformation", VmInformation);
    DBG_SEP(); DBG_ARG_UINT("VmInformationLength", VmInformationLength);
    DBG_END_ARGS();

    switch (VmInformationClass)
    {
    case VmPrefetchInformation_NPF:
        if (!VmInformation) return STATUS_INVALID_PARAMETER_5;
        if (VmInformationLength != sizeof(flags)) return STATUS_INVALID_PARAMETER_6;
        if (!stubs_user_range_mapped(VmInformation, sizeof(flags))) return STATUS_ACCESS_VIOLATION;
        flags = *(const volatile ULONG *)VmInformation;
        (void)flags;

        if (!NumberOfEntries) return STATUS_INVALID_PARAMETER_3;
        if (!VirtualAddresses) return STATUS_ACCESS_VIOLATION;
        if (NumberOfEntries > (UINTPTR_MAX / sizeof(*VirtualAddresses)))
            return STATUS_ACCESS_VIOLATION;
        if (!stubs_user_range_mapped(VirtualAddresses, (size_t)NumberOfEntries * sizeof(*VirtualAddresses)))
            return STATUS_ACCESS_VIOLATION;

        for (i = 0; i < NumberOfEntries; i++)
            if (!VirtualAddresses[i].NumberOfBytes) return STATUS_INVALID_PARAMETER_4;

        /* Wine prefetches the current process and soft-succeeds otherwise.
         * MyOS has no madvise-style backend yet, so keep the validated no-op. */
        return STATUS_SUCCESS;

    case VmPageDirtyStateInformation_NPF:
        if (!VmInformation) return STATUS_INVALID_PARAMETER_5;
        if (VmInformationLength != sizeof(flags)) return STATUS_INVALID_PARAMETER_6;
        if (!stubs_user_range_mapped(VmInformation, sizeof(flags))) return STATUS_ACCESS_VIOLATION;
        flags = *(const volatile ULONG *)VmInformation;
        (void)flags;

        if (!NumberOfEntries) return STATUS_INVALID_PARAMETER_3;
        if (!VirtualAddresses) return STATUS_ACCESS_VIOLATION;
        if (NumberOfEntries > (UINTPTR_MAX / sizeof(*VirtualAddresses)))
            return STATUS_ACCESS_VIOLATION;
        if (!stubs_user_range_mapped(VirtualAddresses, (size_t)NumberOfEntries * sizeof(*VirtualAddresses)))
            return STATUS_ACCESS_VIOLATION;

        for (i = 0; i < NumberOfEntries; i++)
        {
            uintptr_t start, end, page;
            int any_mapped = 0;
            NTSTATUS status;

            if (!VirtualAddresses[i].NumberOfBytes) return STATUS_INVALID_PARAMETER_4;

            start = (uintptr_t)VirtualAddresses[i].VirtualAddress & ~(uintptr_t)0xfff;
            end = ((uintptr_t)VirtualAddresses[i].VirtualAddress +
                   (uintptr_t)VirtualAddresses[i].NumberOfBytes + 0xfffu) & ~(uintptr_t)0xfff;
            if (end <= start) return STATUS_INVALID_PARAMETER_4;

            for (page = start; page < end; page += 0x1000u)
            {
                if (myos_vmm_is_mapped((uint64_t)page))
                {
                    any_mapped = 1;
                    break;
                }
            }
            if (!any_mapped) return STATUS_MEMORY_NOT_ALLOCATED;

            status = NtResetWriteWatch(ProcessHandle, VirtualAddresses[i].VirtualAddress,
                                       VirtualAddresses[i].NumberOfBytes);
            if (status != STATUS_SUCCESS) return STATUS_NOT_SUPPORTED;
        }
        return STATUS_SUCCESS;

    default:
        return STATUS_INVALID_PARAMETER_2;
    }
}

NTSTATUS __attribute__((stdcall)) NtRegisterThreadTerminatePort(HANDLE PortHandle)
{
    DBG_ENTER("NTDLL", "NtRegisterThreadTerminatePort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

/* NtFlushVirtualMemory â€” pretend success (no separate page cache to flush) */
NTSTATUS __attribute__((stdcall)) NtFlushVirtualMemory(
    HANDLE ProcessHandle, PVOID *BaseAddress, ULONG_PTR *RegionSize, void *IoStatusBlock)
{
    DBG_ENTER("NTDLL", "NtFlushVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_END_ARGS();
    (void)ProcessHandle; (void)BaseAddress; (void)RegionSize; (void)IoStatusBlock;
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------------
 * Tier 1: Per-TID Alert / APC implementation
 * ------------------------------------------------------------------- */

/* NtAlertThreadByThreadId â€” wake the target TID via its alert event */
NTSTATUS __attribute__((stdcall)) NtAlertThreadByThreadId(HANDLE TidHandle)
{
    DBG_ENTER("NTDLL", "NtAlertThreadByThreadId");
    DBG_ARG_HEX("TidHandle", TidHandle);
    DBG_END_ARGS();
    int tid = (int)(intptr_t)TidHandle;
    tid_alert_slot_t *s = tid_alert_get_slot(tid);
    if (!s) return STATUS_INVALID_CID;
#if MYOS_WAITADDR_TRACE
    {
        unsigned long count = __sync_add_and_fetch(&waitaddr_alert_trace_count, 1);
        if (waitaddr_trace_should_log(count)) {
            char line[192];
            snprintf(line, sizeof(line),
                     "[WAITADDR] alert#%lu tid=%d ev=%d alerted=%d\n",
                     count, tid, s->event_id, s->alerted);
            myos_print(line);
        }
    }
#endif
    /* Set "alerted" flag, then signal the event. The flag handles the
     * race "alert before wait" and the event releases an in-progress wait. */
    __atomic_store_n(&s->alerted, 1, __ATOMIC_RELEASE);
    myos_event_set(s->event_id);
    return STATUS_SUCCESS;
}

/* NtAlertMultipleThreadByThreadId â€” loop over NtAlertThreadByThreadId */
NTSTATUS __attribute__((stdcall)) NtAlertMultipleThreadByThreadId(
    HANDLE *Tids, ULONG Count, void *Unk1, void *Unk2)
{
    DBG_ENTER("NTDLL", "NtAlertMultipleThreadByThreadId");
    DBG_ARG_HEX("Tids", Tids);
    DBG_SEP(); DBG_ARG_UINT("Count", Count);
    DBG_SEP(); DBG_ARG_HEX("Unk1", Unk1);
    DBG_SEP(); DBG_ARG_HEX("Unk2", Unk2);
    DBG_END_ARGS();
    (void)Unk1; (void)Unk2;
    if (!Tids || Count == 0) return STATUS_INVALID_PARAMETER;
    for (ULONG i = 0; i < Count; i++) {
        NtAlertThreadByThreadId(Tids[i]);
    }
    return STATUS_SUCCESS;
}

/* NtWaitForAlertByThreadId â€” block current thread until alerted or timeout.
 * Used by Wine's RtlWaitOnAddress / SRW lock fast-path. */
NTSTATUS __attribute__((stdcall)) NtWaitForAlertByThreadId(
    const void *Address, const LARGE_INTEGER_S *Timeout)
{
    /* Only level 0 is safe without a guaranteed frame-pointer chain.  Higher
     * levels faulted in optimized Wine code paths while this debug trace was
     * running from NtWaitForAlertByThreadId itself. */
    void *ra0 = __builtin_return_address(0);

    DBG_ENTER("NTDLL", "NtWaitForAlertByThreadId");
    DBG_ARG_HEX("Address", Address);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_SEP(); DBG_ARG_HEX("RA0", ra0);
    DBG_END_ARGS();
    (void)Address;
    int tid = stubs_fast_tid();
    if (tid <= 0) tid = (int)myos_get_pid();
    tid_alert_slot_t *s = tid_alert_get_slot(tid);
    if (!s) {
        static int noslot_log;
        if (noslot_log++ < 4) myos_print("[WAITADDR] no alert slot/event for this thread - wait lost\n");
        return STATUS_INVALID_CID;
    }
    int ms = nt_timeout_to_ms(Timeout);

#if MYOS_WAITADDR_TRACE
    {
        unsigned long count = __sync_add_and_fetch(&waitaddr_wait_trace_count, 1);
        if (waitaddr_trace_should_log(count)) {
            char line[256];
            snprintf(line, sizeof(line),
                     "[WAITADDR] wait#%lu tid=%d ev=%d ms=%d alerted=%d ra=%p\n",
                     count, tid, s->event_id, ms, s->alerted, ra0);
            myos_print(line);
        }
    }
#endif

    /* Fast path: alert was already pending. Consume it and return. */
    if (__atomic_exchange_n(&s->alerted, 0, __ATOMIC_ACQUIRE)) {
        /* Drain a stale event signal so the next wait blocks normally */
        myos_event_reset(s->event_id);
#if MYOS_WAITADDR_TRACE
        myos_print("[WAITADDR] wait fast-alert\n");
#endif
        return STATUS_ALERTED;
    }

    uint64_t lw_t0 = myos_timer_get_monotonic_us();
    int rc = myos_event_wait(s->event_id, ms);
    {
        uint64_t lw_dt = (myos_timer_get_monotonic_us() - lw_t0) / 1000;
        static int lw_logged;
        if (MYOS_LONGWAIT_ALERT_MS < 0x7fffffffu &&
            (lw_dt >= MYOS_LONGWAIT_ALERT_MS || (ms > 0 && ms < 60000 && lw_dt > 2 * (uint64_t)ms + 200)) && lw_logged < 400) {
            char lw_line[460];
            int len;
            lw_logged++;
            len = _snprintf(lw_line, sizeof(lw_line), "[LONGWAIT] alert pid=%d tid=%d ms=%llu timeout=%d rc=%d ra=%p st=",
                            (int)myos_get_pid(), tid, (unsigned long long)lw_dt, ms, rc, ra0);
            /* crude backtrace: code-looking qwords on the caller's stack, bounded by the TEB stack base */
            {
                uint8_t *teb = NULL;
                uintptr_t *sp = (uintptr_t *)__builtin_frame_address(0);
                uintptr_t *top;
                int found = 0;
                teb = (uint8_t *)myos_arch_teb_self();
                top = teb ? *(uintptr_t **)(teb + 0x08) : NULL;
                if (top && top > sp && (uintptr_t)(top - sp) > 1536) top = sp + 1536;
                if (len > 0 && top)
                    for (; sp < top && found < 14 && len < (int)sizeof(lw_line) - 16; sp++) {
                        uintptr_t v = *sp;
                        if (v >= 0x10000000 && v < 0x50000000) {
                            len += _snprintf(lw_line + len, sizeof(lw_line) - len, "%lx,", (unsigned long)v);
                            found++;
                        }
                    }
                if (len > 0 && len < (int)sizeof(lw_line) - 2) { lw_line[len++] = '\n'; lw_line[len] = 0; }
                lw_line[sizeof(lw_line) - 1] = 0;
            }
            myos_print(lw_line);
        }
    }
    if (rc == 0) {
        /* Event fired â€” clear alert flag (it must have been set by alerter). */
        __atomic_store_n(&s->alerted, 0, __ATOMIC_RELEASE);
#if MYOS_WAITADDR_TRACE
        myos_print("[WAITADDR] wait woke-alert\n");
#endif
        return STATUS_ALERTED;
    }
#if MYOS_WAITADDR_TRACE
    myos_print("[WAITADDR] wait timeout\n");
#endif
    return STATUS_TIMEOUT;
}

/* NtTestAlert â€” return STATUS_ALERTED iff this thread has a pending alert,
 * otherwise STATUS_SUCCESS. Consumes the pending alert. */
NTSTATUS __attribute__((stdcall)) NtTestAlert(void)
{
    DBG_ENTER("NTDLL", "NtTestAlert"); DBG_END_ARGS();
    int tid = stubs_fast_tid();
    if (tid <= 0) tid = (int)myos_get_pid();
    tid_alert_slot_t *s = tid_alert_get_slot(tid);
    NTSTATUS ret = STATUS_SUCCESS;
    if (s && __atomic_exchange_n(&s->alerted, 0, __ATOMIC_ACQUIRE)) {
        myos_event_reset(s->event_id);
        ret = STATUS_ALERTED;
    }
    /* Pending user APCs run here, as on Windows (NtTestAlert is how a thread lets its queued APCs
     * in without waiting).  Each runs once: the delivery takes the whole queue off first. */
    {
        extern void ntdll_myos_deliver_pending_apcs(void);
        ntdll_myos_deliver_pending_apcs();
    }
    return ret;
}

static int handle_to_tid(HANDLE h);
static int handle_to_thread_kernel_arg(HANDLE h);
static int handle_to_process_kernel_arg(HANDLE h);
extern int ntdll_myos_collect_process_threads(int pid, int *tids, int max_tids);
extern int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out);
extern void ntdll_myos_set_thread_suspend_count(int tid, ULONG suspend_count);
extern void ntdll_debug_resume_delayed_thread_events(int tid);

#define STUBS_MAX_PROCESS_THREADS 1024

/* NtAlertThread â€” alert by TID handle (alias for NtAlertThreadByThreadId
 * since on MyOS thread handles ARE TIDs). */
NTSTATUS __attribute__((stdcall)) NtAlertThread(HANDLE ThreadHandle)
{
    DBG_ENTER("NTDLL", "NtAlertThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_END_ARGS();
    {
        int tid = handle_to_tid(ThreadHandle);
        if (tid <= 0) return STATUS_INVALID_HANDLE;
        return NtAlertThreadByThreadId((HANDLE)(intptr_t)tid);
    }
}

/* NtAlertResumeThread â€” alert + resume the target thread */
NTSTATUS __attribute__((stdcall)) NtAlertResumeThread(HANDLE ThreadHandle, ULONG *PreviousSuspendCount)
{
    DBG_ENTER("NTDLL", "NtAlertResumeThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("PreviousSuspendCount", PreviousSuspendCount);
    DBG_END_ARGS();
    int tid = handle_to_tid(ThreadHandle);
    int kernel_arg = handle_to_thread_kernel_arg(ThreadHandle);
    if (tid <= 0 || kernel_arg <= 0) return STATUS_INVALID_HANDLE;
    NtAlertThreadByThreadId((HANDLE)(intptr_t)tid);
    int prev = myos_thread_resume(kernel_arg);
    if (PreviousSuspendCount) *PreviousSuspendCount = (prev >= 0) ? (ULONG)prev : 0;
    if (prev >= 0)
    {
        ULONG new_count = prev > 0 ? (ULONG)(prev - 1) : 0;
        ntdll_myos_set_thread_suspend_count(tid, new_count);
        if (!new_count) ntdll_debug_resume_delayed_thread_events(tid);
    }
    return STATUS_SUCCESS;
}

/* NtQueueApcThread â€” queue an APC routine to a thread.
 * On MyOS we have no real APC queue, so we honor only the "current thread"
 * case (call inline) â€” the same fallback as NtQueueApcThreadEx in
 * ntdll_myos_missing.c. Cross-thread APCs return SUCCESS so callers don't
 * stall, even though the routine is dropped (Wine's NtQueueApcThread is
 * mainly used by QueueUserAPC for advisory work). */
/* NtQueueApcThread â€” delegates to NtQueueApcThreadEx for real queueing
 * so alertable waits return STATUS_USER_APC. */
extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
    HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
NTSTATUS __attribute__((stdcall)) NtQueueApcThread(
    HANDLE ThreadHandle, void *ApcRoutine,
    PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3)
{
    DBG_ENTER("NTDLL", "NtQueueApcThread"); DBG_END_ARGS();
    return NtQueueApcThreadEx(ThreadHandle, NULL, ApcRoutine,
                              SystemArgument1, SystemArgument2, SystemArgument3);
}

/* ---------------------------------------------------------------------
 * Tier 2: Sync & Process â€” context, suspend/resume, tokens
 *
 * Pseudo handles used by Wine for process/thread:
 *   (HANDLE)-1 == GetCurrentProcess()
 *   (HANDLE)-2 == GetCurrentThread()
 * Real handles in MyOS are PIDs/TIDs cast to HANDLE (intptr_t).
 * ------------------------------------------------------------------- */

/* Helper: HANDLE â†’ integer thread/process id (or -1 for "current") */
static int handle_to_tid(HANDLE h)
{
    intptr_t v = (intptr_t)h;
    extern int ntdll_myos_resolve_thread_handle(HANDLE, int *);
    int tid = 0;

    if (v == -1) return (int)myos_get_pid();
    if (v == -2) {
        tid = myos_thread_self();
        return (tid > 0) ? tid : (int)myos_get_pid();
    }
    if (ntdll_myos_resolve_thread_handle(h, &tid)) return tid;
    /* no thread behind it: 0, never the raw value - the kernel's thread calls take a raw value for a
     * task id, so a stale number suspended / resumed whatever thread had that id */
    return 0;
}

static int handle_to_thread_kernel_arg(HANDLE h)
{
    intptr_t v = (intptr_t)h;

    if (v > 0 && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)
        return (int)v;
    return handle_to_tid(h);
}

static int handle_to_process_kernel_arg(HANDLE h)
{
    intptr_t v = (intptr_t)h;

    if (v == -1) return (int)myos_get_pid();
    if (v > 0 && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)
        return (int)v;
    return (int)v;
}

static int stubs_apply_thread_suspend_state(int tid, int kernel_arg, int resume)
{
    int prev = resume ? myos_thread_resume(kernel_arg) : myos_thread_suspend(kernel_arg);

    if (prev < 0) return 0;
    if (resume)
    {
        ULONG new_count = prev > 0 ? (ULONG)(prev - 1) : 0;
        ntdll_myos_set_thread_suspend_count(tid, new_count);
        if (!new_count) ntdll_debug_resume_delayed_thread_events(tid);
    }
    else
    {
        ntdll_myos_set_thread_suspend_count(tid, (ULONG)prev + 1u);
    }
    return 1;
}

static NTSTATUS stubs_set_process_suspend_state(HANDLE ProcessHandle, int resume)
{
    int pid = 0, count = 0, any = 0, leader_seen = 0;
    int *tids;

    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid) || pid <= 0)
        return STATUS_INVALID_HANDLE;

    tids = (int *)myos_alloc(STUBS_MAX_PROCESS_THREADS * sizeof(*tids));
    if (tids)
    {
        count = ntdll_myos_collect_process_threads(pid, tids, STUBS_MAX_PROCESS_THREADS);
        for (int i = 0; i < count; ++i)
        {
            if (tids[i] == pid) leader_seen = 1;
            if (stubs_apply_thread_suspend_state(tids[i], tids[i], resume)) any = 1;
        }
        myos_free(tids);
    }

    if (!leader_seen)
    {
        if (stubs_apply_thread_suspend_state(pid, handle_to_process_kernel_arg(ProcessHandle), resume))
            any = 1;
    }

    return any ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

static int stubs_token_handle_to_id(HANDLE token_handle)
{
    intptr_t h = (intptr_t)token_handle;

    if (h == (intptr_t)~(uintptr_t)3u)
        return myos_token_open_process((uint32_t)myos_get_pid());
    if (h == (intptr_t)~(uintptr_t)4u)
        return myos_token_open_thread((uint32_t)myos_get_pid());
    if (h == (intptr_t)~(uintptr_t)5u)
    {
        int token_id = myos_token_open_thread((uint32_t)myos_get_pid());
        if (token_id < 0) token_id = myos_token_open_process((uint32_t)myos_get_pid());
        return token_id;
    }
    if (h > 0 && myos_handle_get_type((int)h) == MYOS_HANDLE_TYPE_TOKEN)
        return myos_handle_get_id((int)h);
    return -1;
}

static NTSTATUS stubs_wrap_token_handle(int token_id, HANDLE *token_handle)
{
    int wrapped;

    if (!token_handle) return STATUS_INVALID_PARAMETER;
    wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TOKEN, token_id);
    if (wrapped < 0) return STATUS_INSUFFICIENT_RESOURCES;
    *token_handle = (HANDLE)(intptr_t)wrapped;
    return STATUS_SUCCESS;
}

typedef struct _STUBS_LUID {
    ULONG LowPart;
    LONG  HighPart;
} STUBS_LUID;

typedef struct _STUBS_LUID_AND_ATTRIBUTES {
    STUBS_LUID Luid;
    ULONG      Attributes;
} STUBS_LUID_AND_ATTRIBUTES;

typedef struct _STUBS_TOKEN_PRIVILEGES {
    ULONG PrivilegeCount;
    STUBS_LUID_AND_ATTRIBUTES Privileges[1];
} STUBS_TOKEN_PRIVILEGES;

typedef struct _STUBS_PRIVILEGE_SET {
    ULONG PrivilegeCount;
    ULONG Control;
    STUBS_LUID_AND_ATTRIBUTES Privilege[1];
} STUBS_PRIVILEGE_SET;

#define STUBS_PRIVILEGE_SET_ALL_NECESSARY 0x00000001u
#define STUBS_SE_PRIVILEGE_USED_FOR_ACCESS 0x80000000u

typedef struct _STUBS_FILTER_SID_NPF {
    unsigned char Revision;
    unsigned char SubAuthorityCount;
    unsigned char IdentifierAuthority[6];
    ULONG SubAuthority[1];
} STUBS_FILTER_SID_NPF;

typedef struct _STUBS_SID_AND_ATTRIBUTES_NPF {
    STUBS_FILTER_SID_NPF *Sid;
    ULONG Attributes;
} STUBS_SID_AND_ATTRIBUTES_NPF;

typedef struct _STUBS_TOKEN_GROUPS_NPF {
    ULONG GroupCount;
    STUBS_SID_AND_ATTRIBUTES_NPF Groups[1];
} STUBS_TOKEN_GROUPS_NPF;

static NTSTATUS stubs_collect_filter_groups(const STUBS_TOKEN_GROUPS_NPF *groups,
                                            uint32_t *out_groups, ULONG max_groups,
                                            ULONG *out_count)
{
    ULONG count;
    ULONG collected = 0;

    if (out_count) *out_count = 0;
    if (!groups || !out_groups || !out_count) return STATUS_INVALID_PARAMETER;
    if (!stubs_user_range_mapped(groups, sizeof(groups->GroupCount))) return STATUS_ACCESS_VIOLATION;

    count = groups->GroupCount;
    if (count &&
        !stubs_user_range_mapped(groups,
                                 __builtin_offsetof(STUBS_TOKEN_GROUPS_NPF, Groups) +
                                 (size_t)count * sizeof(groups->Groups[0])))
        return STATUS_ACCESS_VIOLATION;

    for (ULONG i = 0; i < count; ++i)
    {
        STUBS_FILTER_SID_NPF *sid = groups->Groups[i].Sid;
        if (!sid) return STATUS_INVALID_PARAMETER;
        if (!stubs_user_range_mapped(groups->Groups[i].Sid, sizeof(STUBS_FILTER_SID_NPF)))
            return STATUS_ACCESS_VIOLATION;

        if (sid->Revision != 1 || sid->SubAuthorityCount > 15) return STATUS_INVALID_PARAMETER;
        ULONG bytes = 8 + 4u * sid->SubAuthorityCount;
        if (!stubs_user_range_mapped(sid, bytes)) return STATUS_ACCESS_VIOLATION;
        int sid_id = myos_sid_register(sid, bytes);
        if (sid_id <= 0) return STATUS_INVALID_PARAMETER;

        for (ULONG j = 0; j < collected; ++j)
            if (out_groups[j] == (uint32_t)sid_id) sid_id = -1;
        if (sid_id < 0) continue;
        if (collected >= max_groups) return STATUS_NOT_SUPPORTED;
        out_groups[collected++] = (uint32_t)sid_id;
    }

    *out_count = collected;
    return STATUS_SUCCESS;
}

static uint32_t stubs_privilege_mask_from_luid(const STUBS_LUID *luid)
{
    if (!luid || luid->HighPart != 0) return 0;

    switch (luid->LowPart) {
    case 8:  return MYOS_PRIV_SECURITY;
    case 9:  return MYOS_PRIV_TAKE_OWNERSHIP;
    case 19: return MYOS_PRIV_SHUTDOWN;
    case 20: return MYOS_PRIV_DEBUG;
    case 29: return MYOS_PRIV_IMPERSONATE;
    default: return 0;
    }
}

/* NtSuspendThread â€” suspend a thread by handle */
NTSTATUS __attribute__((stdcall)) NtSuspendThread(HANDLE ThreadHandle, ULONG *PreviousSuspendCount)
{
    DBG_ENTER("NTDLL", "NtSuspendThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("PreviousSuspendCount", PreviousSuspendCount);
    DBG_END_ARGS();
    extern int ntdll_myos_virtual_lock_held_by(int tid);
    extern int ntdll_myos_thread_lock_held_by(int tid);
    int tid = handle_to_tid(ThreadHandle);
    if (tid <= 0) return STATUS_INVALID_HANDLE;
    int kernel_arg = handle_to_thread_kernel_arg(ThreadHandle);
    int prev = myos_thread_suspend(kernel_arg);
    /* A thread must not stay suspended while it holds one of ntdll's own
     * bookkeeping locks: on Windows that state lives in the kernel, here the
     * suspending thread would wait for the lock for ever with its next
     * VirtualQuery / thread query.  Chrome's stack sampling profiler suspends
     * the main thread and walks its stack with VirtualQuery - the browser
     * stood still at start whenever the sample hit such a moment.  Let the
     * thread run on until it has left the lock. */
    if (prev == 0 && tid > 0 && tid != (int)myos_thread_self()) {
        for (int tries = 0; tries < 2000 &&
                            (ntdll_myos_virtual_lock_held_by(tid) || ntdll_myos_thread_lock_held_by(tid)); tries++) {
            myos_thread_resume(kernel_arg);
            myos_task_yield();
            prev = myos_thread_suspend(kernel_arg);
            if (prev != 0) break;
        }
    }
    if (PreviousSuspendCount) *PreviousSuspendCount = (prev >= 0) ? (ULONG)prev : 0;
    if (prev >= 0) ntdll_myos_set_thread_suspend_count(tid, (ULONG)prev + 1u);
    return (prev >= 0) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

/* NtResumeThread â€” resume a thread by handle */
NTSTATUS __attribute__((stdcall)) NtResumeThread(HANDLE ThreadHandle, ULONG *PreviousSuspendCount)
{
    DBG_ENTER("NTDLL", "NtResumeThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("PreviousSuspendCount", PreviousSuspendCount);
    DBG_END_ARGS();
    int tid = handle_to_tid(ThreadHandle);
    if (tid <= 0) return STATUS_INVALID_HANDLE;
    int prev = myos_thread_resume(handle_to_thread_kernel_arg(ThreadHandle));
    if (PreviousSuspendCount) *PreviousSuspendCount = (prev >= 0) ? (ULONG)prev : 0;
    if (prev >= 0)
    {
        ULONG new_count = prev > 0 ? (ULONG)(prev - 1) : 0;
        ntdll_myos_set_thread_suspend_count(tid, new_count);
        if (!new_count) ntdll_debug_resume_delayed_thread_events(tid);
    }
    return (prev >= 0) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

/* NtSuspendProcess â€” suspend all known live threads of the target process. */
NTSTATUS __attribute__((stdcall)) NtSuspendProcess(HANDLE ProcessHandle)
{
    DBG_ENTER("NTDLL", "NtSuspendProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_END_ARGS();
    return stubs_set_process_suspend_state(ProcessHandle, 0);
}

/* NtResumeProcess â€” resume all known live threads of the target process. */
NTSTATUS __attribute__((stdcall)) NtResumeProcess(HANDLE ProcessHandle)
{
    DBG_ENTER("NTDLL", "NtResumeProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_END_ARGS();
    return stubs_set_process_suspend_state(ProcessHandle, 1);
}

#if defined(__x86_64__)
typedef struct __attribute__((aligned(16))) _STUBS_M128A {
    LONGLONG Low;
    ULONGLONG High;
} STUBS_M128A;

typedef struct _STUBS_CONTEXT {
    ULONGLONG P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;
    ULONG ContextFlags;
    ULONG MxCsr;
    USHORT SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
    ULONG EFlags;
    ULONGLONG Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    ULONGLONG Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi;
    ULONGLONG R8, R9, R10, R11, R12, R13, R14, R15;
    ULONGLONG Rip;
    union {
        UCHAR FltSave[0x200];
        struct {
            STUBS_M128A Header[2];
            STUBS_M128A Legacy[8];
            STUBS_M128A Xmm0, Xmm1, Xmm2, Xmm3, Xmm4, Xmm5, Xmm6, Xmm7;
            STUBS_M128A Xmm8, Xmm9, Xmm10, Xmm11, Xmm12, Xmm13, Xmm14, Xmm15;
        };
    };
    STUBS_M128A VectorRegister[26];
    ULONGLONG VectorControl;
    ULONGLONG DebugControl;
    ULONGLONG LastBranchToRip;
    ULONGLONG LastBranchFromRip;
    ULONGLONG LastExceptionToRip;
    ULONGLONG LastExceptionFromRip;
} STUBS_CONTEXT;

#define STUBS_CONTEXT_AMD64      0x00100000L
#define STUBS_CONTEXT_CONTROL    (STUBS_CONTEXT_AMD64 | 0x00000001L)
#define STUBS_CONTEXT_INTEGER    (STUBS_CONTEXT_AMD64 | 0x00000002L)
#define STUBS_CONTEXT_SEGMENTS   (STUBS_CONTEXT_AMD64 | 0x00000004L)
#define STUBS_CONTEXT_DEBUG_REGS (STUBS_CONTEXT_AMD64 | 0x00000010L)
#define STUBS_CONTEXT_FULL       (STUBS_CONTEXT_CONTROL | STUBS_CONTEXT_INTEGER)
#define STUBS_CONTEXT_FLOATING_POINT (STUBS_CONTEXT_AMD64 | 0x00000008L)
#define STUBS_USER_CODE_SEG      0x23
#define STUBS_USER_DATA_SEG      0x1b

#define STUBS_REG_RAX       0
#define STUBS_REG_RBX       1
#define STUBS_REG_RCX       2
#define STUBS_REG_RDX       3
#define STUBS_REG_RSI       4
#define STUBS_REG_RDI       5
#define STUBS_REG_RBP       6
#define STUBS_REG_RSP       7
#define STUBS_REG_RIP       8
#define STUBS_REG_RFLAGS    9
#define STUBS_REG_R8        10
#define STUBS_REG_R9        11
#define STUBS_REG_R10       12
#define STUBS_REG_R11       13
#define STUBS_REG_R12       14
#define STUBS_REG_R13       15
#define STUBS_REG_R14       16
#define STUBS_REG_R15       17
#define STUBS_REG_CS        18
#define STUBS_REG_SS        19
#define STUBS_REG_DR0       22
#define STUBS_REG_DR1       23
#define STUBS_REG_DR2       24
#define STUBS_REG_DR3       25
#define STUBS_REG_DR6       26
#define STUBS_REG_DR7       27
#define STUBS_REG_COUNT     28

static ULONG stubs_context_requested_flags(const STUBS_CONTEXT *ctx)
{
    ULONG flags;

    if (!ctx) return STUBS_CONTEXT_FULL;
    flags = ctx->ContextFlags;
    if (!(flags & STUBS_CONTEXT_AMD64)) flags |= STUBS_CONTEXT_FULL;
    return flags;
}

extern void __attribute__((stdcall)) RtlCaptureContext(void *ContextRecord);

NTSTATUS __attribute__((stdcall)) NtGetContextThread(HANDLE ThreadHandle, void *Context)
{
    STUBS_CONTEXT *ctx = (STUBS_CONTEXT *)Context;
    ULONGLONG regs[STUBS_REG_COUNT];
    ULONG flags;
    int tid;
    int current_tid;

    DBG_ENTER("NTDLL", "NtGetContextThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_END_ARGS();

    if (!Context) return STATUS_INVALID_PARAMETER;
    flags = stubs_context_requested_flags(ctx);
    tid = handle_to_tid(ThreadHandle);
    if (tid <= 0 || !myos_task_alive((uint32_t)tid))
        return STATUS_INVALID_HANDLE;

    current_tid = myos_thread_self();
    if (current_tid <= 0) current_tid = (int)myos_get_pid();

    memset(ctx, 0, sizeof(*ctx));
    ctx->ContextFlags = flags;

    if (tid == current_tid && !(flags & STUBS_CONTEXT_DEBUG_REGS))
    {
        STUBS_CONTEXT captured;

        memset(&captured, 0, sizeof(captured));
        RtlCaptureContext(&captured);

        if (flags & STUBS_CONTEXT_CONTROL)
        {
            ctx->SegCs = captured.SegCs ? captured.SegCs : STUBS_USER_CODE_SEG;
            ctx->SegSs = captured.SegSs ? captured.SegSs : STUBS_USER_DATA_SEG;
            ctx->EFlags = captured.EFlags;
            ctx->Rsp = captured.Rsp;
            ctx->Rip = captured.Rip;
        }
        if (flags & STUBS_CONTEXT_INTEGER)
        {
            ctx->Rax = captured.Rax;
            ctx->Rbx = captured.Rbx;
            ctx->Rcx = captured.Rcx;
            ctx->Rdx = captured.Rdx;
            ctx->Rsi = captured.Rsi;
            ctx->Rdi = captured.Rdi;
            ctx->Rbp = captured.Rbp;
            ctx->R8  = captured.R8;
            ctx->R9  = captured.R9;
            ctx->R10 = captured.R10;
            ctx->R11 = captured.R11;
            ctx->R12 = captured.R12;
            ctx->R13 = captured.R13;
            ctx->R14 = captured.R14;
            ctx->R15 = captured.R15;
        }
        if (flags & STUBS_CONTEXT_SEGMENTS)
        {
            ctx->SegDs = captured.SegDs ? captured.SegDs : STUBS_USER_DATA_SEG;
            ctx->SegEs = captured.SegEs ? captured.SegEs : STUBS_USER_DATA_SEG;
            ctx->SegFs = captured.SegFs ? captured.SegFs : STUBS_USER_DATA_SEG;
            ctx->SegGs = captured.SegGs ? captured.SegGs : STUBS_USER_DATA_SEG;
        }
        if ((flags & STUBS_CONTEXT_FLOATING_POINT) == STUBS_CONTEXT_FLOATING_POINT)
        {
            memcpy(ctx->FltSave, captured.FltSave, sizeof(ctx->FltSave));
            ctx->MxCsr = captured.MxCsr;
        }
        return STATUS_SUCCESS;
    }

    if (myos_dbg_get_regs(tid, regs) != 0)
        return STATUS_ACCESS_DENIED;

    if (flags & STUBS_CONTEXT_CONTROL)
    {
        ctx->SegCs = (USHORT)(regs[STUBS_REG_CS] ? regs[STUBS_REG_CS] : STUBS_USER_CODE_SEG);
        ctx->SegSs = (USHORT)(regs[STUBS_REG_SS] ? regs[STUBS_REG_SS] : STUBS_USER_DATA_SEG);
        ctx->EFlags = (ULONG)regs[STUBS_REG_RFLAGS];
        ctx->Rsp = regs[STUBS_REG_RSP];
        ctx->Rip = regs[STUBS_REG_RIP];
    }
    if (flags & STUBS_CONTEXT_INTEGER)
    {
        ctx->Rax = regs[STUBS_REG_RAX];
        ctx->Rbx = regs[STUBS_REG_RBX];
        ctx->Rcx = regs[STUBS_REG_RCX];
        ctx->Rdx = regs[STUBS_REG_RDX];
        ctx->Rsi = regs[STUBS_REG_RSI];
        ctx->Rdi = regs[STUBS_REG_RDI];
        ctx->Rbp = regs[STUBS_REG_RBP];
        ctx->R8  = regs[STUBS_REG_R8];
        ctx->R9  = regs[STUBS_REG_R9];
        ctx->R10 = regs[STUBS_REG_R10];
        ctx->R11 = regs[STUBS_REG_R11];
        ctx->R12 = regs[STUBS_REG_R12];
        ctx->R13 = regs[STUBS_REG_R13];
        ctx->R14 = regs[STUBS_REG_R14];
        ctx->R15 = regs[STUBS_REG_R15];
    }
    if (flags & STUBS_CONTEXT_SEGMENTS)
    {
        ctx->SegDs = STUBS_USER_DATA_SEG;
        ctx->SegEs = STUBS_USER_DATA_SEG;
        ctx->SegFs = STUBS_USER_DATA_SEG;
        ctx->SegGs = STUBS_USER_DATA_SEG;
    }
    if (flags & STUBS_CONTEXT_DEBUG_REGS)
    {
        ctx->Dr0 = regs[STUBS_REG_DR0];
        ctx->Dr1 = regs[STUBS_REG_DR1];
        ctx->Dr2 = regs[STUBS_REG_DR2];
        ctx->Dr3 = regs[STUBS_REG_DR3];
        ctx->Dr6 = regs[STUBS_REG_DR6];
        ctx->Dr7 = regs[STUBS_REG_DR7];
    }
    if ((flags & STUBS_CONTEXT_FLOATING_POINT) == STUBS_CONTEXT_FLOATING_POINT)
    {
        /* The x87 / SSE state of the other thread.  Until 2026-12-01 the context came back with the
         * floating-point flag set and all of it zero: a runtime that suspends a thread, redirects it
         * and later restores this context (.NET's garbage collector does that with every thread it
         * finds in managed code) put zeros into XMM0-15 and 0 into MXCSR - every SSE exception
         * unmasked, the thread's next inexact operation raised one (Visual Studio died that way). */
        extern int myos_dbg_get_fpstate(int target_tid, void *fxsave512);
        if (myos_dbg_get_fpstate(tid, ctx->FltSave) == 0)
            ctx->MxCsr = *(ULONG *)(ctx->FltSave + 24);
        else
            ctx->ContextFlags &= ~0x00000008UL;      /* not known: do not claim it */
    }
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtSetContextThread(HANDLE ThreadHandle, const void *Context)
{
    const STUBS_CONTEXT *ctx = (const STUBS_CONTEXT *)Context;
    ULONGLONG regs[STUBS_REG_COUNT];
    ULONG flags;
    int tid;

    DBG_ENTER("NTDLL", "NtSetContextThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_END_ARGS();

    if (!Context) return STATUS_INVALID_PARAMETER;
    tid = handle_to_tid(ThreadHandle);
    if (tid <= 0 || !myos_task_alive((uint32_t)tid))
        return STATUS_INVALID_HANDLE;
    if (myos_dbg_get_regs(tid, regs) != 0)
        return STATUS_ACCESS_DENIED;

    flags = stubs_context_requested_flags(ctx);
    if (flags & STUBS_CONTEXT_CONTROL)
    {
        regs[STUBS_REG_RFLAGS] = ctx->EFlags;
        regs[STUBS_REG_RSP] = ctx->Rsp;
        regs[STUBS_REG_RIP] = ctx->Rip;
    }
    if (flags & STUBS_CONTEXT_INTEGER)
    {
        regs[STUBS_REG_RAX] = ctx->Rax;
        regs[STUBS_REG_RBX] = ctx->Rbx;
        regs[STUBS_REG_RCX] = ctx->Rcx;
        regs[STUBS_REG_RDX] = ctx->Rdx;
        regs[STUBS_REG_RSI] = ctx->Rsi;
        regs[STUBS_REG_RDI] = ctx->Rdi;
        regs[STUBS_REG_RBP] = ctx->Rbp;
        regs[STUBS_REG_R8]  = ctx->R8;
        regs[STUBS_REG_R9]  = ctx->R9;
        regs[STUBS_REG_R10] = ctx->R10;
        regs[STUBS_REG_R11] = ctx->R11;
        regs[STUBS_REG_R12] = ctx->R12;
        regs[STUBS_REG_R13] = ctx->R13;
        regs[STUBS_REG_R14] = ctx->R14;
        regs[STUBS_REG_R15] = ctx->R15;
    }
    if (flags & STUBS_CONTEXT_DEBUG_REGS)
    {
        regs[STUBS_REG_DR0] = ctx->Dr0;
        regs[STUBS_REG_DR1] = ctx->Dr1;
        regs[STUBS_REG_DR2] = ctx->Dr2;
        regs[STUBS_REG_DR3] = ctx->Dr3;
        regs[STUBS_REG_DR6] = ctx->Dr6;
        regs[STUBS_REG_DR7] = ctx->Dr7;
    }
    if (myos_dbg_set_regs(tid, regs) != 0)
        return STATUS_ACCESS_DENIED;
    if ((flags & STUBS_CONTEXT_FLOATING_POINT) == STUBS_CONTEXT_FLOATING_POINT &&
        tid != (int)myos_thread_self())
    {
        extern int myos_dbg_set_fpstate(int target_tid, const void *fxsave512);
        unsigned char fx[0x200];
        memcpy(fx, ctx->FltSave, sizeof(fx));
        *(ULONG *)(fx + 24) = ctx->MxCsr;            /* the context's own MxCsr field wins, as on Windows */
        myos_dbg_set_fpstate(tid, fx);
    }
    return STATUS_SUCCESS;
}

#else /* __aarch64__: Windows ARM64 CONTEXT + kernel dbg-regs layout (x0..x30, sp, pc, pstate) */
typedef struct __attribute__((aligned(16))) _STUBS_CONTEXT {
    ULONG ContextFlags;
    ULONG Cpsr;
    ULONGLONG X[31];          /* X0..X28, Fp, Lr */
    ULONGLONG Sp;
    ULONGLONG Pc;
    struct { ULONGLONG Low; LONGLONG High; } V[32];
    ULONG Fpcr, Fpsr;
    ULONG Bcr[8];
    ULONGLONG Bvr[8];
    ULONG Wcr[2];
    ULONGLONG Wvr[2];
} STUBS_CONTEXT;
#define STUBS_CONTEXT_ARM64      0x00400000L
#define STUBS_CONTEXT_CONTROL    (STUBS_CONTEXT_ARM64 | 0x00000001L)
#define STUBS_CONTEXT_INTEGER    (STUBS_CONTEXT_ARM64 | 0x00000002L)
#define STUBS_CONTEXT_FLOAT      (STUBS_CONTEXT_ARM64 | 0x00000004L)
#define STUBS_CONTEXT_DEBUG_REGS (STUBS_CONTEXT_ARM64 | 0x00000008L)
#define STUBS_CONTEXT_FULL       (STUBS_CONTEXT_CONTROL | STUBS_CONTEXT_INTEGER | STUBS_CONTEXT_FLOAT)
#define STUBS_REG_SP        31
#define STUBS_REG_PC        32
#define STUBS_REG_PSTATE    33
#define STUBS_REG_COUNT     40
static ULONG stubs_context_requested_flags(const STUBS_CONTEXT *ctx)
{
    ULONG flags;
    if (!ctx) return STUBS_CONTEXT_FULL;
    flags = ctx->ContextFlags;
    if (!(flags & STUBS_CONTEXT_ARM64)) flags |= STUBS_CONTEXT_FULL;
    return flags;
}
extern void __attribute__((stdcall)) RtlCaptureContext(void *ContextRecord);

NTSTATUS __attribute__((stdcall)) NtGetContextThread(HANDLE ThreadHandle, void *Context)
{
    STUBS_CONTEXT *ctx = (STUBS_CONTEXT *)Context;
    ULONGLONG regs[STUBS_REG_COUNT];
    ULONG flags;
    int tid, current_tid, i;

    DBG_ENTER("NTDLL", "NtGetContextThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_END_ARGS();

    if (!Context) return STATUS_INVALID_PARAMETER;
    flags = stubs_context_requested_flags(ctx);
    tid = handle_to_tid(ThreadHandle);
    if (tid <= 0 || !myos_task_alive((uint32_t)tid))
        return STATUS_INVALID_HANDLE;
    current_tid = myos_thread_self();
    if (current_tid <= 0) current_tid = (int)myos_get_pid();

    memset(ctx, 0, sizeof(*ctx));
    ctx->ContextFlags = flags;

    if (tid == current_tid)
    {
        STUBS_CONTEXT captured;
        memset(&captured, 0, sizeof(captured));
        RtlCaptureContext(&captured);
        if (flags & STUBS_CONTEXT_CONTROL)
        {
            ctx->X[29] = captured.X[29]; ctx->X[30] = captured.X[30];
            ctx->Sp = captured.Sp; ctx->Pc = captured.Pc; ctx->Cpsr = captured.Cpsr;
        }
        if (flags & STUBS_CONTEXT_INTEGER)
            for (i = 0; i < 29; i++) ctx->X[i] = captured.X[i];
        if (flags & STUBS_CONTEXT_FLOAT)
        {
            memcpy(ctx->V, captured.V, sizeof(ctx->V));
            ctx->Fpcr = captured.Fpcr; ctx->Fpsr = captured.Fpsr;
        }
        return STATUS_SUCCESS;
    }

    memset(regs, 0, sizeof(regs));
    if (myos_dbg_get_regs(tid, regs) != 0)
        return STATUS_ACCESS_DENIED;
    if (flags & STUBS_CONTEXT_CONTROL)
    {
        ctx->X[29] = regs[29]; ctx->X[30] = regs[30];
        ctx->Sp = regs[STUBS_REG_SP]; ctx->Pc = regs[STUBS_REG_PC];
        ctx->Cpsr = (ULONG)regs[STUBS_REG_PSTATE];
    }
    if (flags & STUBS_CONTEXT_INTEGER)
        for (i = 0; i < 29; i++) ctx->X[i] = regs[i];
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtSetContextThread(HANDLE ThreadHandle, const void *Context)
{
    const STUBS_CONTEXT *ctx = (const STUBS_CONTEXT *)Context;
    ULONGLONG regs[STUBS_REG_COUNT];
    ULONG flags;
    int tid, i;

    DBG_ENTER("NTDLL", "NtSetContextThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_END_ARGS();

    if (!Context) return STATUS_INVALID_PARAMETER;
    tid = handle_to_tid(ThreadHandle);
    if (tid <= 0 || !myos_task_alive((uint32_t)tid))
        return STATUS_INVALID_HANDLE;
    memset(regs, 0, sizeof(regs));
    if (myos_dbg_get_regs(tid, regs) != 0)
        return STATUS_ACCESS_DENIED;

    flags = stubs_context_requested_flags(ctx);
    if (flags & STUBS_CONTEXT_CONTROL)
    {
        regs[29] = ctx->X[29]; regs[30] = ctx->X[30];
        regs[STUBS_REG_SP] = ctx->Sp; regs[STUBS_REG_PC] = ctx->Pc;
        regs[STUBS_REG_PSTATE] = (regs[STUBS_REG_PSTATE] & ~0xF0000000ULL) | (ctx->Cpsr & 0xF0000000ULL);
    }
    if (flags & STUBS_CONTEXT_INTEGER)
        for (i = 0; i < 29; i++) regs[i] = ctx->X[i];
    if (myos_dbg_set_regs(tid, regs) != 0)
        return STATUS_ACCESS_DENIED;
    return STATUS_SUCCESS;
}
#endif /* __aarch64__ */

/* NtFilterToken â€” create a filtered copy of an existing token.
 * The kernel applies deny-only groups and the restricting SID list during access checks. */
NTSTATUS __attribute__((stdcall)) NtFilterToken(
    HANDLE ExistingTokenHandle, ULONG Flags, void *SidsToDisable,
    void *PrivilegesToDelete, void *RestrictedSids, HANDLE *NewTokenHandle)
{
    int token_id;
    int dup_id;
    STUBS_TOKEN_PRIVILEGES *privs = (STUBS_TOKEN_PRIVILEGES *)PrivilegesToDelete;
    STUBS_TOKEN_GROUPS_NPF *disable_sids = (STUBS_TOKEN_GROUPS_NPF *)SidsToDisable;
    uint32_t remove_groups[9], restrict_sids[16];
    ULONG restrict_count = 0;
    uint32_t remove_mask = 0;
    ULONG remove_group_count = 0;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtFilterToken");
    DBG_ARG_HEX("ExistingTokenHandle", ExistingTokenHandle);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("SidsToDisable", SidsToDisable);
    DBG_SEP(); DBG_ARG_HEX("PrivilegesToDelete", PrivilegesToDelete);
    DBG_SEP(); DBG_ARG_HEX("RestrictedSids", RestrictedSids);
    DBG_SEP(); DBG_ARG_HEX("NewTokenHandle", NewTokenHandle);
    DBG_END_ARGS();
    if (Flags & ~1u) return STATUS_NOT_SUPPORTED;
    if (Flags & 1u) remove_mask = ~(uint32_t)0; /* DISABLE_MAX_PRIVILEGE */

    status = stubs_probe_handle_out_ptr(NewTokenHandle);
    if (status != STATUS_SUCCESS) return status;
    *NewTokenHandle = 0;

    token_id = stubs_token_handle_to_id(ExistingTokenHandle);
    if (token_id < 0) return STATUS_INVALID_HANDLE;

    if (privs) {
        if (!stubs_user_range_mapped(privs, sizeof(privs->PrivilegeCount))) return STATUS_ACCESS_VIOLATION;
        if (privs->PrivilegeCount &&
            !stubs_user_range_mapped(privs,
                                     __builtin_offsetof(STUBS_TOKEN_PRIVILEGES, Privileges) +
                                     (size_t)privs->PrivilegeCount * sizeof(privs->Privileges[0])))
            return STATUS_ACCESS_VIOLATION;
        for (ULONG i = 0; i < privs->PrivilegeCount; i++)
            remove_mask |= stubs_privilege_mask_from_luid(&privs->Privileges[i].Luid);
    }

    if (disable_sids)
    {
        status = stubs_collect_filter_groups(disable_sids, remove_groups,
                                             9, &remove_group_count);
        if (status != STATUS_SUCCESS) return status;
    }

    if (RestrictedSids) {
        status = stubs_collect_filter_groups(RestrictedSids, restrict_sids, 16, &restrict_count);
        if (status != STATUS_SUCCESS) return status;
    }
    dup_id = myos_token_filter_ex(token_id, remove_mask, remove_groups, remove_group_count,
                                  restrict_sids, restrict_count);
    if (dup_id < 0) return STATUS_UNSUCCESSFUL;

    status = stubs_wrap_token_handle(dup_id, NewTokenHandle);
    myos_token_close(dup_id);
    return status;
}

/* NtImpersonateAnonymousToken â€” set the calling thread's effective token
 * to a dedicated anonymous impersonation token. */
NTSTATUS __attribute__((stdcall)) NtImpersonateAnonymousToken(HANDLE ThreadHandle)
{
    int tid;
    int anon;
    int anon_imp;

    DBG_ENTER("NTDLL", "NtImpersonateAnonymousToken");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_END_ARGS();

    tid = handle_to_tid(ThreadHandle);
    if (tid <= 0) return STATUS_INVALID_HANDLE;

    anon = myos_token_create(0, NULL, 0, 0);
    if (anon < 0) return STATUS_UNSUCCESSFUL;
    anon_imp = myos_token_duplicate(anon, 0, 2, 2);
    myos_token_close(anon);
    if (anon_imp < 0) return STATUS_UNSUCCESSFUL;
    if (myos_token_impersonate_thread((uint32_t)tid, anon_imp, 2) < 0) {
        myos_token_close(anon_imp);
        return STATUS_ACCESS_DENIED;
    }
    myos_token_close(anon_imp);
    return STATUS_SUCCESS;
}

/* ---------------------------------------------------------------------
 * Tier 2: File / IO â€” named pipes, mailslots, fs notifications, scatter
 *
 * Wine's NtCreateNamedPipeFile takes a UNICODE_STRING name in
 * OBJECT_ATTRIBUTES; we strip the leading "\??\pipe\" prefix and pass
 * the remainder to myos_npipe_create. Similar story for mailslots.
 * ------------------------------------------------------------------- */

/* Local UNICODE_STRING / OBJECT_ATTRIBUTES (this file does not
 * include ntdll_myos_helpers.h). Suffixed _NPF to avoid name clashes. */
typedef struct _UNICODE_STRING_NPF {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
} UNICODE_STRING_NPF;

typedef struct _OBJECT_ATTRIBUTES_NPF {
    ULONG               Length;
    HANDLE              RootDirectory;
    UNICODE_STRING_NPF *ObjectName;
    ULONG               Attributes;
    PVOID               SecurityDescriptor;
    PVOID               SecurityQualityOfService;
} OBJECT_ATTRIBUTES_NPF;

static int stubs_user_range_mapped(const void *ptr, size_t size)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t page;
    uintptr_t last_page;

    if (!size) return 1;
    if (!ptr) return 0;

    start = (uintptr_t)ptr;
    end = start + size - 1u;
    if (end < start) return 0;

    page = start & ~(uintptr_t)0xfff;
    last_page = end & ~(uintptr_t)0xfff;
    for (;;)
    {
        if (!myos_vmm_is_mapped((uint64_t)page)) return 0;
        if (page == last_page) break;
        if (page > UINTPTR_MAX - 0x1000u) return 0;
        page += 0x1000u;
    }
    return 1;
}

static NTSTATUS stubs_probe_handle_out_ptr(HANDLE *out)
{
    volatile HANDLE value;

    if (!out) return STATUS_ACCESS_VIOLATION;
    if (!stubs_user_range_mapped(out, sizeof(*out))) return STATUS_ACCESS_VIOLATION;
    value = *(volatile HANDLE *)out;
    (void)value;
    return STATUS_SUCCESS;
}

static NTSTATUS stubs_probe_size_out_ptr(ULONG_PTR *out)
{
    volatile ULONG_PTR value;

    if (!out) return STATUS_SUCCESS;
    if (!stubs_user_range_mapped(out, sizeof(*out))) return STATUS_ACCESS_VIOLATION;
    value = *(volatile ULONG_PTR *)out;
    (void)value;
    return STATUS_SUCCESS;
}

static NTSTATUS stubs_probe_pvoid_out_ptr(PVOID *out)
{
    volatile PVOID value;

    if (!out) return STATUS_ACCESS_VIOLATION;
    if (!stubs_user_range_mapped(out, sizeof(*out))) return STATUS_ACCESS_VIOLATION;
    value = *(volatile PVOID *)out;
    (void)value;
    return STATUS_SUCCESS;
}

static HANDLE stubs_wrap_task_handle(int id, const OBJECT_ATTRIBUTES_NPF *oa)
{
    int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, id);

    if (wrapped > 0)
    {
        if (oa && (oa->Attributes & OBJ_INHERIT_NPF))
            myos_handle_set_inheritable(wrapped, 1);
        return (HANDLE)(intptr_t)wrapped;
    }
    {   /* the kernel table had no room: a raw id as handle (ntdll_myos_thread.c) */
        extern void ntdll_myos_note_raw_id_handle(int id);
        ntdll_myos_note_raw_id_handle(id);
    }
    return (HANDLE)myos_nth_rawid(id);
}

static int stubs_query_task_identity(int pid, myos_task_identity_t *identity)
{
    if (identity) memset(identity, 0, sizeof(*identity));
    if (pid <= 0 || !myos_task_alive((uint32_t)pid)) return 0;
    return myos_task_query_identity((uint32_t)pid, identity) == 0;
}

typedef struct _GUID_NPF {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    unsigned char Data4[8];
} GUID_NPF;

typedef struct _WNF_STATE_NAME_NPF {
    ULONG Data[2];
} WNF_STATE_NAME_NPF, *PWNF_STATE_NAME_NPF;

typedef const WNF_STATE_NAME_NPF *PCWNF_STATE_NAME_NPF;

typedef enum _WNF_STATE_NAME_LIFETIME_NPF {
    WnfWellKnownStateName_NPF,
    WnfPermanentStateName_NPF,
    WnfPersistentStateName_NPF,
    WnfTemporaryStateName_NPF
} WNF_STATE_NAME_LIFETIME_NPF;

typedef enum _WNF_DATA_SCOPE_NPF {
    WnfDataScopeSystem_NPF,
    WnfDataScopeSession_NPF,
    WnfDataScopeUser_NPF,
    WnfDataScopeProcess_NPF
} WNF_DATA_SCOPE_NPF;

typedef struct _WNF_TYPE_ID_NPF {
    GUID_NPF TypeId;
} WNF_TYPE_ID_NPF, *PWNF_TYPE_ID_NPF;

typedef const WNF_TYPE_ID_NPF *PCWNF_TYPE_ID_NPF;
typedef ULONG WNF_CHANGE_STAMP_NPF, *PWNF_CHANGE_STAMP_NPF;

#ifndef NTDLL_MYOS_ALPC_TYPES_DEFINED
typedef struct _ALPC_MESSAGE_ATTRIBUTES_NPF {
    ULONG AllocatedAttributes;
    ULONG ValidAttributes;
} ALPC_MESSAGE_ATTRIBUTES_NPF;

typedef struct _ALPC_SECURITY_ATTR_NPF {
    ULONG Flags;
    PVOID QoS;
    HANDLE ContextHandle;
} ALPC_SECURITY_ATTR_NPF;

typedef struct _ALPC_VIEW_ATTR_NPF {
    ULONG Flags;
    HANDLE SectionHandle;
    void *ViewBase;
    size_t ViewSize;
} ALPC_VIEW_ATTR_NPF;

typedef struct _ALPC_CONTEXT_ATTR_NPF {
    void *PortContext;
    void *MessageContext;
    ULONG Sequence;
    ULONG MessageId;
    ULONG CallbackId;
} ALPC_CONTEXT_ATTR_NPF;

typedef struct _ALPC_HANDLE_ATTR_NPF {
    ULONG Flags;
    HANDLE Handle;
    ULONG ObjectType;
    ACCESS_MASK DesiredAccess;
} ALPC_HANDLE_ATTR_NPF;

typedef struct _ALPC_TOKEN_ATTR_NPF {
    ULONGLONG TokenId;
    ULONGLONG AuthenticationId;
    ULONGLONG ModifiedId;
} ALPC_TOKEN_ATTR_NPF;

typedef struct _ALPC_DIRECT_ATTR_NPF {
    HANDLE Event;
} ALPC_DIRECT_ATTR_NPF;

typedef struct _ALPC_WORK_ON_BEHALF_ATTR_NPF {
    ULONGLONG Ticket;
} ALPC_WORK_ON_BEHALF_ATTR_NPF;

#define ALPC_MESSAGE_SECURITY_ATTRIBUTE_NPF       0x80000000u
#define ALPC_MESSAGE_VIEW_ATTRIBUTE_NPF           0x40000000u
#define ALPC_MESSAGE_CONTEXT_ATTRIBUTE_NPF        0x20000000u
#define ALPC_MESSAGE_HANDLE_ATTRIBUTE_NPF         0x10000000u
#define ALPC_MESSAGE_TOKEN_ATTRIBUTE_NPF          0x08000000u
#define ALPC_MESSAGE_DIRECT_ATTRIBUTE_NPF         0x04000000u
#define ALPC_MESSAGE_WORK_ON_BEHALF_ATTRIBUTE_NPF 0x02000000u
#define ALPC_MESSAGE_ATTRIBUTE_ALL_NPF            0xfe000000u
#endif

typedef struct _FILE_PIPE_PEEK_BUFFER_NPF {
    ULONG NamedPipeState;
    ULONG ReadDataAvailable;
    ULONG NumberOfMessages;
    ULONG MessageLength;
    CHAR  Data[1];
} FILE_PIPE_PEEK_BUFFER_NPF;

typedef struct _FILE_PIPE_WAIT_FOR_BUFFER_NPF {
    LARGE_INTEGER_S Timeout;
    ULONG           NameLength;
    BOOLEAN         TimeoutSpecified;
    WCHAR           Name[1];
} FILE_PIPE_WAIT_FOR_BUFFER_NPF;

extern void ntdll_register_named_pipe_handle(HANDLE handle, int endpoint_id,
                                             ACCESS_MASK desired_access, ULONG share_access,
                                             ULONG create_options, ULONG read_mode,
                                             ULONG completion_mode, const char *name);
extern int ntdll_get_named_pipe_handle_info(HANDLE handle, int *endpoint_id,
                                            ULONG *read_mode, ULONG *completion_mode);
extern NTSTATUS ntdll_npipe_read(int endpoint_id, void *buffer, ULONG length, int *bytes);
extern void ntdll_update_named_pipe_handle_modes(HANDLE handle, ULONG read_mode,
                                                 ULONG completion_mode);
extern int ntdll_is_pipe_device_handle(HANDLE handle);
extern int ntdll_named_pipe_may(HANDLE handle, ACCESS_MASK right);

#include "ntdll_myos_names.h"
/* the name of a pipe for the kernel; its length, 0 = none, -1 = this is no pipe's name */
static int extract_pipe_name(const OBJECT_ATTRIBUTES_NPF *attr, char *out, int max_len)
{
    if (!attr || !attr->ObjectName || !attr->ObjectName->Buffer) return -1;
    return myos_pipe_name(ntdll_is_pipe_device_handle(attr->RootDirectory), attr->ObjectName->Buffer, attr->ObjectName->Length / 2, out, max_len);
}

static NTSTATUS extract_pipe_wait_name(const FILE_PIPE_WAIT_FOR_BUFFER_NPF *wait,
                                       ULONG input_len, char *out, size_t out_len)
{
    ULONG header = offsetof(FILE_PIPE_WAIT_FOR_BUFFER_NPF, Name);
    ULONG byte_len;
    ULONG chars;
    ULONG in_pos = 0;

    if (!wait || !out || out_len < 2) return STATUS_INVALID_PARAMETER;
    if (input_len < header) return STATUS_INVALID_PARAMETER;
    byte_len = wait->NameLength;
    if (!byte_len || (byte_len & (sizeof(WCHAR) - 1))) return STATUS_OBJECT_NAME_INVALID;
    if (byte_len > input_len - header) return STATUS_INVALID_PARAMETER;

    chars = byte_len / sizeof(WCHAR);
    while (in_pos < chars && (wait->Name[in_pos] == '\\' || wait->Name[in_pos] == '/'))
        in_pos++;
    if (in_pos >= chars) return STATUS_OBJECT_NAME_INVALID;
    myos_name_text(wait->Name + in_pos, (int)(chars - in_pos), out, (int)out_len, 1);
    return STATUS_SUCCESS;
}

/* NtCreateNamedPipeFile â€” server end of a named pipe.
 * Wine signature is rich; we honour the name and a few core flags. */
NTSTATUS __attribute__((stdcall)) NtCreateNamedPipeFile(
    HANDLE *FileHandle, ULONG DesiredAccess, void *ObjectAttributes,
    void *IoStatusBlock, ULONG ShareAccess, ULONG CreateDisposition,
    ULONG CreateOptions, ULONG NamedPipeType, ULONG ReadMode,
    ULONG CompletionMode, ULONG MaxInstances, ULONG InboundQuota,
    ULONG OutboundQuota, void *DefaultTimeout)
{
    DBG_ENTER("NTDLL", "NtCreateNamedPipeFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("MaxInstances", MaxInstances);
    DBG_END_ARGS();
    (void)DefaultTimeout;

    {   /* MYOS_NPIPE_NAMES: every call with its parameters (a refused call has no other trace) */
        extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
        char info[200];
        _snprintf(info, sizeof(info) - 1, "access=%lx share=%lx disp=%lx options=%lx type=%lu read=%lu completion=%lu max=%lu",
                  (unsigned long)DesiredAccess, (unsigned long)ShareAccess, (unsigned long)CreateDisposition,
                  (unsigned long)CreateOptions, (unsigned long)NamedPipeType, (unsigned long)ReadMode,
                  (unsigned long)CompletionMode, (unsigned long)MaxInstances);
        info[sizeof(info) - 1] = 0;
        ntdll_npipe_name_trace("create-call", info, 0);
    }
    if (!FileHandle || !ObjectAttributes) return STATUS_INVALID_PARAMETER;
    if (!ShareAccess) return STATUS_INVALID_PARAMETER;
    if (CreateDisposition == FILE_OVERWRITE || CreateDisposition == FILE_OVERWRITE_IF)
        return STATUS_INVALID_PARAMETER;
    if (CreateDisposition != FILE_CREATE && CreateDisposition != FILE_OPEN_IF)
        return STATUS_INVALID_PARAMETER;
    if (ReadMode == FILE_PIPE_MESSAGE_MODE && NamedPipeType != FILE_PIPE_TYPE_MESSAGE)
        return STATUS_INVALID_PARAMETER;
    if (CompletionMode != FILE_PIPE_QUEUE_OPERATION &&
        CompletionMode != FILE_PIPE_COMPLETE_OPERATION)
        return STATUS_INVALID_PARAMETER;
    if (CreateOptions & FILE_DIRECTORY_FILE) return STATUS_INVALID_PARAMETER;

    char name[256];
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    int n;
    if ((intptr_t)myos_nth_canon(oa->RootDirectory) == (0xFFF3 << 2) /* MYOS_NT_PIPE_DEVICE_HANDLE: NtOpenFile("\??\PIPE\") */ &&
        (!oa->ObjectName || !oa->ObjectName->Length)) {
        /* An unnamed pipe (no name, relative to the pipe file system): Rust's std::process
         * (anon_pipe since 1.83, every Command with piped stdio - cargo -> rustc) and Windows' own
         * CreatePipe.  It gets a unique name of its own; the client end is opened relative to the
         * server handle (NtCreateFile in ntdll_myos_file.c). */
        static volatile LONG anon_seq;
        LONG k = __sync_add_and_fetch(&anon_seq, 1);
        n = snprintf(name, sizeof(name), "MyOS.Anon.%d.%ld", (int)myos_get_pid(), (long)k);
        if (CreateDisposition != FILE_CREATE && CreateDisposition != FILE_OPEN_IF) return STATUS_INVALID_PARAMETER;
    } else
        n = extract_pipe_name(oa, name, sizeof(name));
    if (n <= 0) return n < 0 ? STATUS_OBJECT_NAME_INVALID : STATUS_INVALID_PARAMETER;

    /* PIPE_UNLIMITED_INSTANCES arrives as 0xFFFFFFFF; a server creates one instance per client */
    int max_inst = (MaxInstances == 0) ? 1 : (MaxInstances >= 255) ? 255 : (int)MaxInstances;
    int buf = (InboundQuota > OutboundQuota) ? (int)InboundQuota : (int)OutboundQuota;
    int mode = (NamedPipeType == FILE_PIPE_TYPE_MESSAGE) ? MYOS_NPIPE_MODE_MESSAGE
                                                         : MYOS_NPIPE_MODE_BYTE;
    if (buf <= 0) buf = 4096;
    if (ReadMode && mode != MYOS_NPIPE_MODE_MESSAGE) return STATUS_INVALID_PARAMETER;       /* a pipe of bytes has no messages to read */

    /* FILE_OPEN_IF: a further instance of an existing pipe name is what the caller wants
     * (FILE_CREATE = FILE_FLAG_FIRST_PIPE_INSTANCE must be the first) */
    int npid = myos_npipe_create(name, max_inst, buf,
                                 mode | (CreateDisposition == FILE_OPEN_IF ? MYOS_NPIPE_MODE_MORE_INSTANCES : 0) |
                                 ((ShareAccess & 3) == 2 /* FILE_SHARE_WRITE */ ? MYOS_NPIPE_MODE_INBOUND :
                                  (ShareAccess & 3) == 1 /* FILE_SHARE_READ */ ? MYOS_NPIPE_MODE_OUTBOUND : 0) |
                                 ((CreateOptions & 0x30) /* FILE_SYNCHRONOUS_IO_* */ ? MYOS_NPIPE_MODE_SYNC : 0));
    { extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
      ntdll_npipe_name_trace(CreateDisposition == FILE_OPEN_IF ? "create" : "create-first", name, npid); }
    if (npid < 0)
        return (CreateDisposition == FILE_OPEN_IF) ? ((NTSTATUS)0xC00000ABL) /* STATUS_INSTANCE_NOT_AVAILABLE */
                                                   : STATUS_ACCESS_DENIED;
    myos_npipe_set_info(npid, ReadMode ? 1 : 0, CompletionMode ? 1 : 0);        /* a pipe of messages may be read as bytes */

    /* Wrap into a unified handle so the caller can use ReadFile/WriteFile */
    int h = myos_handle_wrap(MYOS_HANDLE_TYPE_NPIPE, npid);
    if (h < 0) return STATUS_INSUFFICIENT_RESOURCES;
    /* OBJ_INHERIT = an inheritable SECURITY_ATTRIBUTES (CreatePipe / the C runtime's _pipe: the
     * pipeline stages of busybox ash inherit their pipe ends this way) */
    if (((const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes)->Attributes & 0x00000002 /* OBJ_INHERIT */)
        myos_handle_set_inheritable(h, 1);
    *FileHandle = (HANDLE)(intptr_t)h;
    ntdll_register_named_pipe_handle(*FileHandle, npid, DesiredAccess, ShareAccess,
                                     CreateOptions, ReadMode, CompletionMode, name);

    if (IoStatusBlock) {
        IO_STATUS_BLOCK_NPF *iosb = (IO_STATUS_BLOCK_NPF *)IoStatusBlock;
        iosb->Status = STATUS_SUCCESS;
        iosb->Information = 1; /* FILE_CREATED */
    }
    return STATUS_SUCCESS;
}

#if defined(__x86_64__) && !defined(__arm64ec__)
/* The kernel before this one - the boot menu offers it for some time after an update - has no mailslots, and an ntdll whose import table names a function
 * the kernel lacks is not loaded: this one is asked for at its first call (the same as userland/libmyos_crt/late.c does for MyOS' programs). */
typedef uint64_t (*late_call_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
extern void *myos_get_syscall_thunk(const char *name);
static uint64_t late_nobody(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) { (void)a; (void)b; (void)c; (void)d; (void)e; return ~0ull; }
static uint64_t late_mailslot(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);
late_call_t volatile __imp_myos_mailslot = late_mailslot;
static uint64_t late_mailslot(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
    void *at = myos_get_syscall_thunk("myos_mailslot");
    return (__imp_myos_mailslot = at ? (late_call_t)at : late_nobody)(a, b, c, d, e);
}
static uint64_t late_wait_packet(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);
late_call_t volatile __imp_myos_wait_packet = late_wait_packet;
static uint64_t late_wait_packet(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
    void *at = myos_get_syscall_thunk("myos_wait_packet");
    return (__imp_myos_wait_packet = at ? (late_call_t)at : late_nobody)(a, b, c, d, e);
}
static uint64_t late_flush_writes(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);
late_call_t volatile __imp_myos_flush_writes = late_flush_writes;
static uint64_t late_flush_writes(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
    void *at = myos_get_syscall_thunk("myos_flush_writes");
    return (__imp_myos_flush_writes = at ? (late_call_t)at : late_nobody)(a, b, c, d, e);
}
#endif

/* NtCreateMailslotFile: the reader's end of a mailslot (ntdll_myos_mailslot.h). */
NTSTATUS __attribute__((stdcall)) NtCreateMailslotFile(
    HANDLE *FileHandle, ULONG DesiredAccess, void *ObjectAttributes,
    void *IoStatusBlock, ULONG CreateOptions, ULONG MailslotQuota,
    ULONG MaxMessageSize, void *ReadTimeout)
{
    const OBJECT_ATTRIBUTES_NPF *attr = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    char name[256];
    int from, n, end, h;
    (void)MailslotQuota;

    if (!FileHandle || !attr || !attr->ObjectName || !attr->ObjectName->Buffer) return STATUS_INVALID_PARAMETER;
    n = attr->ObjectName->Length / 2;
    if (attr->RootDirectory || (from = myos_device_rest(attr->ObjectName->Buffer, n, "mailslot", "\\device\\mailslot")) < 0 ||
        myos_name_text(attr->ObjectName->Buffer + from, n - from, name, sizeof(name), 1) < 1) return STATUS_OBJECT_NAME_INVALID;

    end = (int)myos_mailslot(MYOS_MAILSLOT_MAKE, (uintptr_t)name, NULL, MaxMessageSize,
                             ReadTimeout ? *(const long long *)ReadTimeout : 0x7FFFFFFFFFFFFFFFll);
    { extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
      ntdll_npipe_name_trace("mailslot", name, end); }
    if (end < 0) return end == -2 ? STATUS_OBJECT_NAME_COLLISION : end == -3 ? STATUS_OBJECT_NAME_INVALID : STATUS_INSUFFICIENT_RESOURCES;
    if ((h = myos_handle_wrap(MYOS_HANDLE_TYPE_NPIPE, end)) < 0) return STATUS_INSUFFICIENT_RESOURCES;
    if (attr->Attributes & 0x00000002 /* OBJ_INHERIT */) myos_handle_set_inheritable(h, 1);
    *FileHandle = (HANDLE)(intptr_t)h;
    /* (Wine's CreateMailslot asks for a handle for synchronous use; Windows' is one for overlapped requests.) */
    ntdll_register_named_pipe_handle(*FileHandle, end, DesiredAccess, 3, CreateOptions & ~0x30u, MYOS_NPIPE_READ_MAILSLOT, 0, name);
    if (IoStatusBlock) {
        IO_STATUS_BLOCK_NPF *iosb = (IO_STATUS_BLOCK_NPF *)IoStatusBlock;
        iosb->Status = STATUS_SUCCESS;
        iosb->Information = 2;                  /* FILE_CREATED */
    }
    return STATUS_SUCCESS;
}

/* NtNotifyChangeDirectoryFile: see "Directory change notification" at the top of this file. */
extern int nt_handle_to_myos_dir(HANDLE h);
extern int ntdll_get_dir_handle_path(HANDLE h, char *out, unsigned long long out_len);

/* A failed (re-)arm ends the caller's watch loop - Wine's schedsvc stops its service then -
 * so say why (first 12 per process). */
static void dir_notify_fail(HANDLE h, const char *why)
{
    static int logged;
    char l[160];
    if (logged++ >= 12) return;
    snprintf(l, sizeof(l), "[DIR-NOTIFY] pid %d handle %p: %s\n", (int)myos_get_pid(), h, why);
    myos_print(l);
}

NTSTATUS __attribute__((stdcall)) NtNotifyChangeDirectoryFile(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, void *ApcContext,
    void *IoStatusBlock, void *Buffer, ULONG BufferSize,
    ULONG CompletionFilter, BOOLEAN WatchTree)
{
    extern NTSTATUS __stdcall NtResetEvent(HANDLE, PVOID);
    IO_STATUS_BLOCK_NPF *iosb = (IO_STATUS_BLOCK_NPF *)IoStatusBlock;
    dir_notify_req_t *r;
    dir_notify_slot_t *slot;
    char path[512];
    int dir_id, idx = -1, i, wait_event_id, watch = -1;

    DBG_ENTER("NTDLL", "NtNotifyChangeDirectoryFile");
    DBG_END_ARGS();

    if (nt_handle_to_myos_dir(FileHandle) < 0 || !iosb)
        { dir_notify_fail(FileHandle, "no directory handle"); return STATUS_INVALID_HANDLE; }
    if (ntdll_get_dir_handle_path(FileHandle, path, sizeof(path)) < 0)
        { dir_notify_fail(FileHandle, "no path"); return STATUS_INVALID_HANDLE; }

    dir_id = ntdll_dir_object(FileHandle, 1);
    r = dir_id < 0 ? NULL : (dir_notify_req_t *)myos_alloc(sizeof(*r));
    if (!r) { dir_notify_fail(FileHandle, "no memory"); return STATUS_NO_MEMORY; }
    memset(r, 0, sizeof(*r));
    r->handle = FileHandle;
    r->iosb = dn_iosb_ptr(iosb);                             /* before anything writes the block */
    r->user_event = Event;
    r->apc_routine = ApcRoutine;
    r->apc_context = ApcContext;
    r->buffer = Buffer;
    r->buffer_size = Buffer ? BufferSize : 0;
    r->want = dir_notify_filter_to_myos(CompletionFilter);
    r->origin_tid = stubs_fast_tid();
    r->refs = 2;                                             /* the pending list + the worker */

    dir_notify_lock();
    slot = dir_notify_slot_ensure(dir_id);
    wait_event_id = slot ? dir_notify_get_wait_event_locked(dir_id) : -1;
    if (wait_event_id >= 0) myos_event_reset(wait_event_id);
    if (slot && !slot->watch_plus1) {
        dir_notify_unlock();
        /* bWatchSubtree: a subtree watch reports changes below the directory with their relative
         * path (gate 24); the first request of a handle decides, like the handle's own state */
        watch = myos_fsnotify_watch(path, MYOS_FSNOTIFY_CREATE | MYOS_FSNOTIFY_DELETE |
                                          MYOS_FSNOTIFY_MODIFY | MYOS_FSNOTIFY_RENAME |
                                          (WatchTree ? MYOS_FSNOTIFY_SUBTREE : 0));
        dir_notify_lock();
        slot = dir_notify_slot_get(dir_id);
        if (slot && watch >= 0 && !slot->watch_plus1) { slot->watch_plus1 = watch + 1; watch = -1; }
    }
    if (slot && slot->watch_plus1)
        for (i = 0; i < DIR_NOTIFY_MAX_PENDING; i++)
            if (!slot->pending[i]) { idx = i; break; }
    if (idx >= 0) {
        r->dir_id = dir_id;
        r->generation = slot->generation;
        r->watch_id = slot->watch_plus1 - 1;
        r->port = slot->port;
        r->key = slot->key;
        slot->pending[idx] = r;
    }
    dir_notify_unlock();
    if (watch >= 0) myos_fsnotify_close(watch);              /* another request made the watch first */
    if (idx < 0) {
        myos_free(r);
        if (!slot) { dir_notify_fail(FileHandle, "no memory / event"); return STATUS_NO_MEMORY; }
        if (!slot->watch_plus1) { dir_notify_fail(FileHandle, "watch refused"); return STATUS_UNSUCCESSFUL; }
        dir_notify_fail(FileHandle, "too many pending requests");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (ntdll_dir_trace_on()) {
        char d[100];
        snprintf(d, sizeof(d), "filter 0x%lx tree %d room %lu", (unsigned long)CompletionFilter, (int)WatchTree, (unsigned long)BufferSize);
        ntdll_dir_trace("watch", FileHandle, NULL, d);
    }
    if (Event) NtResetEvent(Event, NULL);                    /* NT clears the caller's event when a request starts */
    if (!((uintptr_t)r->iosb & 1)) {                         /* a WoW64 caller's temporary block keeps its pointer */
        iosb->Status = STATUS_PENDING;
        iosb->Information = 0;
    }
    if (myos_thread_create(dir_notify_worker, r, 0) < 0) {
        int mine;
        dir_notify_lock();
        slot = dir_notify_slot_get(dir_id);
        if (slot) dir_notify_unlink_locked(slot, r);         /* drops the list's reference */
        dir_notify_unlock();
        mine = dir_notify_claim(r);
        dir_notify_req_put(r);                               /* the worker's reference */
        if (mine) { dir_notify_fail(FileHandle, "no thread"); return STATUS_NO_MEMORY; }
        return STATUS_PENDING;                               /* a cancel completed it meanwhile */
    }
    return STATUS_PENDING;
}

/* NtNotifyChangeKey / NtNotifyChangeMultipleKeys â€” implemented in
 * ntdll_myos_registry.c */

/* NtReadFileScatter / NtWriteFileGather â€” vector I/O implemented as a loop
 * over single-page reads/writes. Wine uses these for paging file backing. */
typedef struct _FILE_SEGMENT_ELEMENT {
    PVOID Buffer;
    ULONG Alignment;
} FILE_SEGMENT_ELEMENT;

extern NTSTATUS __attribute__((stdcall)) NtReadFile(
    HANDLE, HANDLE, void *, PVOID, void *, PVOID, ULONG, void *, void *);
extern NTSTATUS __attribute__((stdcall)) NtWriteFile(
    HANDLE, HANDLE, void *, PVOID, void *, PVOID, ULONG, void *, void *);

NTSTATUS __attribute__((stdcall)) NtReadFileScatter(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, void *ApcContext,
    void *IoStatusBlock, FILE_SEGMENT_ELEMENT *SegmentArray, ULONG Length,
    void *ByteOffset, void *Key)
{
    DBG_ENTER("NTDLL", "NtReadFileScatter");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_END_ARGS();
    (void)Event; (void)ApcRoutine; (void)ApcContext; (void)Key;
    if (!SegmentArray || Length == 0) return STATUS_INVALID_PARAMETER;

    /* Each segment is one 4 KB page (Win32 contract). Loop over segments. */
    const ULONG PAGE = 4096;
    ULONG remaining = Length;
    ULONG idx = 0;
    NTSTATUS rc = STATUS_SUCCESS;
    while (remaining >= PAGE && SegmentArray[idx].Buffer) {
        rc = NtReadFile(FileHandle, NULL, NULL, NULL, IoStatusBlock,
                        SegmentArray[idx].Buffer, PAGE, ByteOffset, NULL);
        if (rc != STATUS_SUCCESS) break;
        remaining -= PAGE;
        idx++;
    }
    return rc;
}

NTSTATUS __attribute__((stdcall)) NtWriteFileGather(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, void *ApcContext,
    void *IoStatusBlock, FILE_SEGMENT_ELEMENT *SegmentArray, ULONG Length,
    void *ByteOffset, void *Key)
{
    DBG_ENTER("NTDLL", "NtWriteFileGather");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_END_ARGS();
    (void)Event; (void)ApcRoutine; (void)ApcContext; (void)Key;
    if (!SegmentArray || Length == 0) return STATUS_INVALID_PARAMETER;

    const ULONG PAGE = 4096;
    ULONG remaining = Length;
    ULONG idx = 0;
    NTSTATUS rc = STATUS_SUCCESS;
    while (remaining >= PAGE && SegmentArray[idx].Buffer) {
        rc = NtWriteFile(FileHandle, NULL, NULL, NULL, IoStatusBlock,
                         SegmentArray[idx].Buffer, PAGE, ByteOffset, NULL);
        if (rc != STATUS_SUCCESS) break;
        remaining -= PAGE;
        idx++;
    }
    return rc;
}

/* ---------------------------------------------------------------------
 * Tier 2: Object Manager / Atoms / Misc
 *
 * In-memory tables to satisfy Wine apps that touch the NT object
 * namespace or RegisterClipboardFormat/GlobalAddAtom paths. They are
 * intentionally simple â€” no persistence, no inheritance, no security.
 * ------------------------------------------------------------------- */

/* === Object Manager Directory namespace === */
#define OBJDIR_INITIAL_SLOTS 64
#define SYMLINK_INITIAL_SLOTS 128

typedef struct {
    int    active;
    char  *name;        /* ASCII normalized */
} objdir_slot_t;

typedef struct {
    int    active;
    char  *name;
    char  *target;
    int    kind;         /* SYMLINK_BUILTIN / _CREATED / _OPENED (a handle of its own each) */
    int    shared_id1;   /* kernel mapping id + 1 of the published / opened link, 0 = none */
} symlink_slot_t;
enum { SYMLINK_BUILTIN = 0, SYMLINK_CREATED = 1, SYMLINK_OPENED = 2 };

static stubs_slot_table_t g_objdirs;
static stubs_slot_table_t g_symlinks;

typedef struct _DIRECTORY_BASIC_INFORMATION_NPF {
    UNICODE_STRING_NPF ObjectName;
    UNICODE_STRING_NPF ObjectTypeName;
} DIRECTORY_BASIC_INFORMATION_NPF;

static void ustr_to_ascii(const UNICODE_STRING_NPF *us, char *out, int max)
{
    out[0] = 0;
    if (!us || !us->Buffer) return;
    int wlen = us->Length / 2;
    int i = 0;
    while (i < wlen && i < max - 1) {
        out[i] = (us->Buffer[i] < 128) ? (char)us->Buffer[i] : '?';
        i++;
    }
    out[i] = 0;
}

/* simple strcmp/strcpy without depending on libc â€” only used by this section */
static int s_cmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static void s_cpy(char *d, const char *s, int max) {
    int i = 0;
    while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static int s_len(const char *s)
{
    int n = 0;
    while (s && s[n]) n++;
    return n;
}

static int s_ncmp(const char *a, const char *b, int len)
{
    for (int i = 0; i < len; ++i)
    {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca != cb) return (int)ca - (int)cb;
        if (!ca) return 0;
    }
    return 0;
}

static int objdir_find_symlink(const char *name)
{
    size_t capacity = stubs_slot_table_capacity(&g_symlinks);
    for (size_t i = 0; i < capacity; ++i) {
        symlink_slot_t *slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, i);
        if (slot && slot->active && slot->name && s_cmp(slot->name, name) == 0)
            return (int)i;
    }
    return -1;
}

static int objdir_symlink_handle_to_index(HANDLE handle)
{
    int idx = myos_nth_index(handle, MYOS_NTH_SYMLINK_BASE, MYOS_NTH_SYMLINK_SLOTS);
    symlink_slot_t *slot;

    if (idx < 0) return -1;
    slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, (size_t)idx);
    if (!slot || !slot->active) return -1;
    return idx;
}

static int objdir_handle_to_index(HANDLE handle)
{
    int idx = myos_nth_index(handle, MYOS_NTH_OBJDIR_BASE, MYOS_NTH_OBJDIR_SLOTS);
    objdir_slot_t *slot;

    if (idx < 0) return -1;
    slot = (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, (size_t)idx);
    if (!slot || !slot->active) return -1;
    return idx;
}

/* Object-directory handles another process duplicated into this one (DuplicateHandle into a
 * target): a directory handle is an entry of the process's own table, so the duplicator publishes
 * the name as a named kernel mapping "objdirdup:<target pid>:<index>" with an index from the top
 * of the handle range, and the target takes it into its table at the first use of that value.
 * A sandbox broker hands the AppContainer's object directory to its child that way. */
#define OBJDIR_DUP_FIRST 0xE00u
extern int ntdll_myos_current_process_id(void);
static volatile long objdir_dup_next;

static objdir_slot_t *objdir_dup_import(int idx)
{
    char kn[48], name[160];
    objdir_slot_t *slot;
    uint64_t va;
    int id;

    snprintf(kn, sizeof(kn), "objdirdup:%d:%d", ntdll_myos_current_process_id(), idx);
    id = myos_open_file_mapping(kn);
    if (id < 0) return NULL;
    name[0] = 0;
    va = myos_map_view_of_file(id, 0, 0x1000);
    if (va) {
        s_cpy(name, (const char *)(uintptr_t)va, sizeof(name));
        myos_unmap_view_of_file(va);
    }
    myos_close_file_mapping(id);     /* this open's reference and the one the duplicator gave us */
    myos_close_file_mapping(id);
    if (!name[0] || !stubs_slot_table_ensure(&g_objdirs, (size_t)idx, OBJDIR_INITIAL_SLOTS, sizeof(objdir_slot_t)))
        return NULL;
    slot = (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, (size_t)idx);
    if (!slot || slot->active) return slot;
    slot->name = stubs_strdup(name);
    if (!slot->name) return NULL;
    slot->active = 1;
    return slot;
}

static const char *objdir_path_from_handle(HANDLE handle)
{
    int idx = objdir_handle_to_index(handle);
    objdir_slot_t *slot = (idx >= 0) ?
        (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, (size_t)idx) : NULL;
    if ((!slot || !slot->active) && idx >= (int)OBJDIR_DUP_FIRST) slot = objdir_dup_import(idx);
    return (slot && slot->active) ? slot->name : NULL;
}

static const char *objdir_symlink_path_from_handle(HANDLE handle)
{
    int idx = objdir_symlink_handle_to_index(handle);
    symlink_slot_t *slot = (idx >= 0) ?
        (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, (size_t)idx) : NULL;
    return (slot && slot->active) ? slot->name : NULL;
}

/* The object namespace tables (directories, symbolic links) are used by every thread of the
 * process: NtOpenSymbolicLinkObject copied the target of the link it found while another thread's
 * NtClose freed that link (QueryDosDevice from several threads at once - Office's App-V layer;
 * the copy read freed, unmapped memory and the process ended with an access violation inside
 * ntdll).  One recursive lock around every entry point.  A holder that was killed (process exit
 * with other threads ended) must not hang the exit: after 2 s without progress the lock is taken
 * over. */
static volatile LONG g_objns_lock = 0;
static volatile LONG g_objns_owner = 0;
static LONG g_objns_depth = 0;

static void objns_lock_acquire(void)
{
    LONG tid = (LONG)myos_thread_self();
    unsigned spins = 0;

    if (g_objns_owner == tid && g_objns_lock) { g_objns_depth++; return; }
    while (__sync_lock_test_and_set(&g_objns_lock, 1)) {
        if (++spins > 264) break;               /* ~2 s: the holder is gone */
        if (spins < 64) myos_task_yield(); else myos_sleep(1);   /* 10-ms ticks */
    }
    g_objns_owner = tid;
    g_objns_depth = 1;
}

static void objns_lock_release(void)
{
    if (g_objns_owner != (LONG)myos_thread_self()) return;
    if (--g_objns_depth > 0) return;
    g_objns_owner = 0;
    __sync_lock_release(&g_objns_lock);
}

static int objdir_alloc_dir_slot(const char *name)
{
    size_t capacity;

    if (!stubs_slot_table_ensure(&g_objdirs, OBJDIR_INITIAL_SLOTS - 1,
                                 OBJDIR_INITIAL_SLOTS, sizeof(objdir_slot_t)))
        return -1;
    capacity = stubs_slot_table_capacity(&g_objdirs);
    if (capacity > MYOS_NTH_OBJDIR_SLOTS) capacity = MYOS_NTH_OBJDIR_SLOTS;   /* the handle range */
    for (size_t i = 0; i < capacity; ++i)
    {
        objdir_slot_t *slot = (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, i);
        if (!slot || slot->active) continue;
        slot->name = stubs_strdup(name ? name : "");
        if (!slot->name) return -1;
        slot->active = 1;
        return (int)i;
    }
    if (capacity < MYOS_NTH_OBJDIR_SLOTS && stubs_slot_table_ensure(&g_objdirs, capacity,
                                OBJDIR_INITIAL_SLOTS, sizeof(objdir_slot_t))) {
        objdir_slot_t *slot = (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, capacity);
        if (slot) {
            slot->name = stubs_strdup(name ? name : "");
            if (!slot->name) return -1;
            slot->active = 1;
            return (int)capacity;
        }
    }
    return -1;
}

static int objdir_alloc_symlink_slot(const char *name, const char *target)
{
    size_t capacity;

    if (!stubs_slot_table_ensure(&g_symlinks, SYMLINK_INITIAL_SLOTS - 1,
                                 SYMLINK_INITIAL_SLOTS, sizeof(symlink_slot_t)))
        return -1;
    capacity = stubs_slot_table_capacity(&g_symlinks);
    if (capacity > MYOS_NTH_SYMLINK_SLOTS) capacity = MYOS_NTH_SYMLINK_SLOTS;   /* the handle range */
    for (size_t i = 0; i < capacity; ++i)
    {
        symlink_slot_t *slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, i);
        if (!slot || slot->active) continue;
        slot->name = stubs_strdup(name ? name : "");
        slot->target = stubs_strdup(target ? target : "");
        if (!slot->name || !slot->target) {
            if (slot->name) myos_free(slot->name);
            if (slot->target) myos_free(slot->target);
            memset(slot, 0, sizeof(*slot));
            return -1;
        }
        slot->active = 1;
        return (int)i;
    }
    if (capacity < MYOS_NTH_SYMLINK_SLOTS && stubs_slot_table_ensure(&g_symlinks, capacity,
                                SYMLINK_INITIAL_SLOTS, sizeof(symlink_slot_t))) {
        symlink_slot_t *slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, capacity);
        if (slot) {
            slot->name = stubs_strdup(name ? name : "");
            slot->target = stubs_strdup(target ? target : "");
            if (!slot->name || !slot->target) {
                if (slot->name) myos_free(slot->name);
                if (slot->target) myos_free(slot->target);
                memset(slot, 0, sizeof(*slot));
                return -1;
            }
            slot->active = 1;
            return (int)capacity;
        }
    }
    return -1;
}

static int objdir_find(const char *name);

static void objdir_ensure_builtin_namespace(void)
{
    if (objdir_find("\\") < 0) objdir_alloc_dir_slot("\\");
    if (objdir_find("\\BaseNamedObjects") < 0) objdir_alloc_dir_slot("\\BaseNamedObjects");
    if (objdir_find("\\DosDevices") < 0) objdir_alloc_dir_slot("\\DosDevices");
    if (objdir_find("\\??") < 0) objdir_alloc_dir_slot("\\??");                 /* the same directory on Windows */
    if (objdir_find("\\GLOBAL??") < 0) objdir_alloc_dir_slot("\\GLOBAL??");
    if (objdir_find("\\KnownDlls") < 0) objdir_alloc_dir_slot("\\KnownDlls");
    if (objdir_find("\\BaseNamedObjects\\Global") < 0) objdir_alloc_dir_slot("\\BaseNamedObjects\\Global");
    if (objdir_find_symlink("\\BaseNamedObjects\\Local") < 0)
        objdir_alloc_symlink_slot("\\BaseNamedObjects\\Local", "\\BaseNamedObjects");
    if (objdir_find("\\Sessions") < 0) objdir_alloc_dir_slot("\\Sessions");
    if (objdir_find("\\Sessions\\0") < 0) objdir_alloc_dir_slot("\\Sessions\\0");
    if (objdir_find("\\Sessions\\0\\BaseNamedObjects") < 0) objdir_alloc_dir_slot("\\Sessions\\0\\BaseNamedObjects");
    if (objdir_find("\\Sessions\\1") < 0) objdir_alloc_dir_slot("\\Sessions\\1");
    if (objdir_find("\\Sessions\\1\\BaseNamedObjects") < 0) objdir_alloc_dir_slot("\\Sessions\\1\\BaseNamedObjects");
    /* Cygwin / Git Bash make their directory below \Sessions\BNOLINKS\<session> */
    if (objdir_find("\\Sessions\\BNOLINKS") < 0) objdir_alloc_dir_slot("\\Sessions\\BNOLINKS");
    if (objdir_find("\\Sessions\\BNOLINKS\\0") < 0) objdir_alloc_dir_slot("\\Sessions\\BNOLINKS\\0");
    if (objdir_find("\\Sessions\\BNOLINKS\\1") < 0) objdir_alloc_dir_slot("\\Sessions\\BNOLINKS\\1");
}

static int objdir_component_count(const char *path)
{
    int count = 0;
    int in_component = 0;

    if (!path) return 0;
    for (int i = 0; path[i]; ++i)
    {
        if (path[i] == '\\')
        {
            in_component = 0;
            continue;
        }
        if (!in_component)
        {
            ++count;
            in_component = 1;
        }
    }
    return count;
}

static int objdir_has_empty_component(const char *path)
{
    if (!path) return 0;
    for (int i = 0; path[i]; ++i)
        if (path[i] == '\\' && path[i + 1] == '\\')
            return 1;
    return 0;
}

static int objdir_apply_local_alias(const char *src, char *dst, int max)
{
    static const char prefix[] = "\\BaseNamedObjects\\Local\\";
    int prefix_len = (int)(sizeof(prefix) - 1);
    int src_len;

    if (!src || !dst || max <= 0) return 0;
    src_len = s_len(src);
    if (src_len <= prefix_len || s_ncmp(src, prefix, prefix_len) != 0)
    {
        s_cpy(dst, src, max);
        return 0;
    }

    s_cpy(dst, "\\BaseNamedObjects\\", max);
    src_len = s_len(dst);
    for (int i = prefix_len; src[i] && src_len < max - 1; ++i)
        dst[src_len++] = src[i];
    dst[src_len] = 0;
    return 1;
}

static NTSTATUS objdir_prepare_path_from_oa(const OBJECT_ATTRIBUTES_NPF *oa, int for_open,
                                            char *out, int max)
{
    UNICODE_STRING_NPF *us;
    const char *root_path;
    int raw_len;
    char raw[128];

    if (out && max > 0) out[0] = 0;
    if (!oa) return for_open ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
    if (oa->Length != sizeof(*oa)) return STATUS_INVALID_PARAMETER;
    if (!oa->ObjectName)
    {
        if (oa->RootDirectory) return STATUS_OBJECT_NAME_INVALID;
        return for_open ? STATUS_OBJECT_PATH_SYNTAX_BAD : STATUS_SUCCESS;
    }

    us = oa->ObjectName;
    if (!stubs_user_range_mapped(us, sizeof(*us))) return STATUS_ACCESS_VIOLATION;
    if ((us->Length & 1) != 0 || us->Length > 65532) return STATUS_OBJECT_NAME_INVALID;
    if (us->Length && !us->Buffer) return STATUS_ACCESS_VIOLATION;
    if (us->Length && ((uintptr_t)us->Buffer & (sizeof(WCHAR) - 1))) return STATUS_DATATYPE_MISALIGNMENT;
    if (us->Length && !stubs_user_range_mapped(us->Buffer, us->Length)) return STATUS_ACCESS_VIOLATION;

    if (!us->Length)
    {
        if (oa->RootDirectory)
        {
            root_path = objdir_path_from_handle(oa->RootDirectory);
            if (root_path)
            {
                s_cpy(out, root_path, max);
                return STATUS_SUCCESS;
            }
            if (objdir_symlink_path_from_handle(oa->RootDirectory)) return STATUS_OBJECT_TYPE_MISMATCH;
            return STATUS_INVALID_HANDLE;
        }
        return for_open ? STATUS_OBJECT_PATH_SYNTAX_BAD : STATUS_SUCCESS;
    }

    ustr_to_ascii(us, raw, sizeof(raw));
    for (int i = 0; raw[i]; ++i)
        if (raw[i] == '/') raw[i] = '\\';
    raw_len = s_len(raw);

    if (oa->RootDirectory)
    {
        if (raw[0] == '\\') return STATUS_OBJECT_PATH_SYNTAX_BAD;
        root_path = objdir_path_from_handle(oa->RootDirectory);
        if (!root_path)
        {
            if (objdir_symlink_path_from_handle(oa->RootDirectory)) return STATUS_OBJECT_TYPE_MISMATCH;
            return STATUS_INVALID_HANDLE;
        }
        if (objdir_has_empty_component(raw)) return STATUS_OBJECT_NAME_INVALID;
        if (raw_len && raw[raw_len - 1] == '\\') return STATUS_OBJECT_PATH_NOT_FOUND;

        s_cpy(out, root_path, max);
        raw_len = s_len(out);
        if (raw[0] && raw_len < max - 1 && (raw_len == 1 ? out[0] != '\\' : out[raw_len - 1] != '\\'))
            out[raw_len++] = '\\';
        for (int i = 0; raw[i] && raw_len < max - 1; ++i)
            out[raw_len++] = raw[i];
        out[raw_len] = 0;
        return STATUS_SUCCESS;
    }

    if (raw[0] != '\\') return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (raw[1] == '\\') return STATUS_OBJECT_NAME_INVALID;
    if (raw[1] == 0)
    {
        s_cpy(out, "\\", max);
        return STATUS_SUCCESS;
    }
    if (objdir_has_empty_component(raw)) return STATUS_OBJECT_NAME_INVALID;
    if (raw[raw_len - 1] == '\\')
        return (objdir_component_count(raw) <= 1) ? STATUS_OBJECT_NAME_INVALID : STATUS_OBJECT_PATH_NOT_FOUND;

    s_cpy(out, raw, max);
    return STATUS_SUCCESS;
}

static int objdir_split_parent_leaf(const char *path, char *parent, int parent_max,
                                    char *leaf, int leaf_max)
{
    int len;
    int last_sep = -1;

    if (parent && parent_max > 0) parent[0] = 0;
    if (leaf && leaf_max > 0) leaf[0] = 0;
    if (!path || !path[0]) return 0;
    if (s_cmp(path, "\\") == 0)
    {
        if (parent && parent_max > 0) s_cpy(parent, "\\", parent_max);
        return 1;
    }

    len = s_len(path);
    for (int i = 0; i < len; ++i)
        if (path[i] == '\\') last_sep = i;
    if (last_sep < 0) return 0;

    if (parent && parent_max > 0)
    {
        if (last_sep == 0) s_cpy(parent, "\\", parent_max);
        else
        {
            int copy = (last_sep < parent_max - 1) ? last_sep : (parent_max - 1);
            for (int i = 0; i < copy; ++i) parent[i] = path[i];
            parent[copy] = 0;
        }
    }
    if (leaf && leaf_max > 0)
    {
        int pos = 0;
        for (int i = last_sep + 1; path[i] && pos < leaf_max - 1; ++i)
            leaf[pos++] = path[i];
        leaf[pos] = 0;
    }
    return 1;
}

static int objdir_parent_exists(const char *path)
{
    char parent[128];
    char leaf[192];             /* device interface links are long: PCI#VEN_..#{class GUID} */

    if (!objdir_split_parent_leaf(path, parent, sizeof(parent), leaf, sizeof(leaf))) return 0;
    if (s_cmp(path, "\\") == 0) return 1;
    return objdir_find(parent) >= 0;
}

static int objdir_match_immediate_child(const char *parent, const char *full_name,
                                        const char **child_name_out)
{
    int full_len;
    int parent_len;
    int last_sep = -1;

    if (child_name_out) *child_name_out = NULL;
    if (!full_name || !full_name[0]) return 0;

    full_len = s_len(full_name);
    parent_len = (parent && parent[0]) ? s_len(parent) : 0;
    for (int i = 0; i < full_len; ++i)
        if (full_name[i] == '\\') last_sep = i;

    if (last_sep < 0)
    {
        if (parent_len != 0) return 0;
        if (child_name_out) *child_name_out = full_name;
        return 1;
    }

    if (last_sep == 0)
    {
        if (parent_len != 0) return 0;
        if (!full_name[1]) return 0;
        if (child_name_out) *child_name_out = full_name + 1;
        return 1;
    }

    if (parent_len != last_sep) return 0;
    if (!parent || s_ncmp(parent, full_name, parent_len) != 0) return 0;
    if (!full_name[last_sep + 1]) return 0;
    if (child_name_out) *child_name_out = full_name + last_sep + 1;
    return 1;
}

/* scratch: OBJDIR_SCRATCH bytes the caller owns (a published link's name is built there) */
#define OBJDIR_SCRATCH 160
static int objdir_nth_entry(const char *dir_name, unsigned int wanted_index,
                            const char **name_out, const char **type_out, char *scratch)
{
    extern int ntdll_sync_nth_named_object(const char *dir_name, unsigned int wanted_index,
                                           const char **name_out, const char **type_out);
    unsigned int seen = 0;
    const char *child_name;
    size_t capacity;

    capacity = stubs_slot_table_capacity(&g_objdirs);
    for (size_t i = 0; i < capacity; ++i)
    {
        objdir_slot_t *slot = (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, i);
        if (!slot || !slot->active || !slot->name) continue;
        if (!objdir_match_immediate_child(dir_name, slot->name, &child_name)) continue;
        if (seen++ == wanted_index)
        {
            if (name_out) *name_out = child_name;
            if (type_out) *type_out = "Directory";
            return 1;
        }
    }

    capacity = stubs_slot_table_capacity(&g_symlinks);
    for (size_t i = 0; i < capacity; ++i)
    {
        symlink_slot_t *slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, i);
        if (!slot || !slot->active || !slot->name) continue;
        if (!objdir_match_immediate_child(dir_name, slot->name, &child_name)) continue;
        if (seen++ == wanted_index)
        {
            if (name_out) *name_out = child_name;
            if (type_out) *type_out = "SymbolicLink";
            return 1;
        }
    }

    /* the symbolic links OTHER processes published under this directory (the kernel mappings
     * "objlink:<path>", see objlink_publish): Cygwin / MSYS2 lists its processes this way
     * (winpids::enum_processes: NtQueryDirectoryObject on \BaseNamedObjects\msys-2.0S5-<hash>, entries
     * "winpid.<WINPID>").  With only this process's own links, Ctrl+C in an interactive Git Bash found
     * no process of the foreground group (process_sigs) and its console thread wrote the key back for
     * ever; `kill -INT -<pgid>` and ps saw only the caller.  This process's links are listed above
     * (created and opened ones alike) and skipped here. */
    if (scratch && dir_name && dir_name[0])
    {
        char prefix[OBJDIR_SCRATCH];
        int pl = s_len("objlink:"), dl = s_len(dir_name), idx;
        if (pl + dl + 2 < (int)sizeof(prefix))
        {
            s_cpy(prefix, "objlink:", sizeof(prefix));
            s_cpy(prefix + pl, dir_name, sizeof(prefix) - pl);
            pl += dl;
            if (prefix[pl - 1] != '\\') { prefix[pl++] = '\\'; prefix[pl] = 0; }
            for (idx = myos_fmap_next_name(prefix, 0, scratch, OBJDIR_SCRATCH); idx >= 0;
                 idx = myos_fmap_next_name(prefix, idx + 1, scratch, OBJDIR_SCRATCH))
            {
                const char *leaf = scratch + pl;
                int deeper = 0;
                if (s_len(scratch) <= pl) continue;
                for (const char *p = leaf; *p; p++) if (*p == '\\') { deeper = 1; break; }
                if (deeper) continue;                                       /* not an immediate child */
                if (objdir_find_symlink(scratch + s_len("objlink:")) >= 0) continue;   /* listed above */
                if (seen++ == wanted_index)
                {
                    int k = 0;
                    while (leaf[k]) { scratch[k] = leaf[k]; k++; }     /* forward: leaf lies behind */
                    scratch[k] = 0;
                    if (name_out) *name_out = scratch;
                    if (type_out) *type_out = "SymbolicLink";
                    return 1;
                }
            }
        }
    }

    /* the drive letters: \DosDevices (= \?? = \GLOBAL??) lists every mounted drive as a symbolic
     * link "C:", like the object manager.  kernelbase's GetLogicalDrives enumerates this
     * directory - without the entries it returned 0 (last error 0), .NET's DriveInfo.GetDrives()
     * threw "Success." and PowerShell's FileSystem provider had no drives. */
    if (dir_name && (!s_cmp(dir_name, "\\DosDevices") || !s_cmp(dir_name, "\\??") ||
                     !s_cmp(dir_name, "\\GLOBAL??")))
    {
        static const char drive_names[26][3] = {
            "A:", "B:", "C:", "D:", "E:", "F:", "G:", "H:", "I:", "J:", "K:", "L:", "M:",
            "N:", "O:", "P:", "Q:", "R:", "S:", "T:", "U:", "V:", "W:", "X:", "Y:", "Z:" };
        for (int d = 0; d < 26; ++d)
        {
            if (!myos_drive_exists((char)('A' + d))) continue;
            if (seen++ == wanted_index)
            {
                if (name_out) *name_out = drive_names[d];
                if (type_out) *type_out = "SymbolicLink";
                return 1;
            }
        }
    }

    if (wanted_index >= seen &&
        ntdll_sync_nth_named_object(dir_name, wanted_index - seen, name_out, type_out))
        return 1;
    return 0;
}

static int myos_guid_equal_npf(const GUID_NPF *a, const GUID_NPF *b)
{
    unsigned int i;

    if (!a || !b) return 0;
    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3) return 0;
    for (i = 0; i < sizeof(a->Data4); ++i)
        if (a->Data4[i] != b->Data4[i]) return 0;
    return 1;
}

static size_t myos_align_up_size(size_t value, size_t alignment)
{
    size_t mask;

    if (!alignment) return value;
    mask = alignment - 1;
    return (value + mask) & ~mask;
}

static ULONG myos_alpc_valid_attributes(ULONG attributes)
{
    return attributes & ALPC_MESSAGE_ATTRIBUTE_ALL_NPF;
}

static size_t myos_alpc_attribute_size(ULONG attribute)
{
    switch (attribute)
    {
    case ALPC_MESSAGE_SECURITY_ATTRIBUTE_NPF: return sizeof(ALPC_SECURITY_ATTR_NPF);
    case ALPC_MESSAGE_VIEW_ATTRIBUTE_NPF: return sizeof(ALPC_VIEW_ATTR_NPF);
    case ALPC_MESSAGE_CONTEXT_ATTRIBUTE_NPF: return sizeof(ALPC_CONTEXT_ATTR_NPF);
    case ALPC_MESSAGE_HANDLE_ATTRIBUTE_NPF: return sizeof(ALPC_HANDLE_ATTR_NPF);
    case ALPC_MESSAGE_TOKEN_ATTRIBUTE_NPF: return sizeof(ALPC_TOKEN_ATTR_NPF);
    case ALPC_MESSAGE_DIRECT_ATTRIBUTE_NPF: return sizeof(ALPC_DIRECT_ATTR_NPF);
    case ALPC_MESSAGE_WORK_ON_BEHALF_ATTRIBUTE_NPF: return sizeof(ALPC_WORK_ON_BEHALF_ATTR_NPF);
    default: return 0;
    }
}

static size_t myos_alpc_header_size_internal(ULONG attributes)
{
    static const ULONG order[] = {
        ALPC_MESSAGE_SECURITY_ATTRIBUTE_NPF,
        ALPC_MESSAGE_VIEW_ATTRIBUTE_NPF,
        ALPC_MESSAGE_CONTEXT_ATTRIBUTE_NPF,
        ALPC_MESSAGE_HANDLE_ATTRIBUTE_NPF,
        ALPC_MESSAGE_TOKEN_ATTRIBUTE_NPF,
        ALPC_MESSAGE_DIRECT_ATTRIBUTE_NPF,
        ALPC_MESSAGE_WORK_ON_BEHALF_ATTRIBUTE_NPF
    };
    size_t total = myos_align_up_size(sizeof(ALPC_MESSAGE_ATTRIBUTES_NPF), sizeof(ULONG_PTR));
    unsigned int i;

    attributes = myos_alpc_valid_attributes(attributes);
    for (i = 0; i < sizeof(order) / sizeof(order[0]); ++i)
    {
        if (attributes & order[i])
            total += myos_align_up_size(myos_alpc_attribute_size(order[i]), sizeof(ULONG_PTR));
    }
    return total;
}

static void *myos_alpc_message_attribute_ptr(ALPC_MESSAGE_ATTRIBUTES_NPF *attrs, ULONG attribute)
{
    static const ULONG order[] = {
        ALPC_MESSAGE_SECURITY_ATTRIBUTE_NPF,
        ALPC_MESSAGE_VIEW_ATTRIBUTE_NPF,
        ALPC_MESSAGE_CONTEXT_ATTRIBUTE_NPF,
        ALPC_MESSAGE_HANDLE_ATTRIBUTE_NPF,
        ALPC_MESSAGE_TOKEN_ATTRIBUTE_NPF,
        ALPC_MESSAGE_DIRECT_ATTRIBUTE_NPF,
        ALPC_MESSAGE_WORK_ON_BEHALF_ATTRIBUTE_NPF
    };
    size_t offset;
    unsigned int i;

    if (!attrs || !(attribute & myos_alpc_valid_attributes(attribute))) return NULL;
    if (!(attrs->AllocatedAttributes & attribute)) return NULL;

    offset = myos_align_up_size(sizeof(*attrs), sizeof(ULONG_PTR));
    for (i = 0; i < sizeof(order) / sizeof(order[0]); ++i)
    {
        if (!(attrs->AllocatedAttributes & order[i])) continue;
        if (order[i] == attribute) return (char *)attrs + offset;
        offset += myos_align_up_size(myos_alpc_attribute_size(order[i]), sizeof(ULONG_PTR));
    }
    return NULL;
}

typedef struct _wnf_state_slot_t {
    WNF_STATE_NAME_NPF name;
    WNF_STATE_NAME_LIFETIME_NPF lifetime;
    WNF_DATA_SCOPE_NPF scope;
    BOOLEAN persist;
    BOOLEAN has_type;
    WNF_TYPE_ID_NPF type_id;
    ULONG max_size;
    void *data;
    ULONG data_size;
    WNF_CHANGE_STAMP_NPF change_stamp;
    struct _wnf_state_slot_t *next;
} wnf_state_slot_t;

typedef struct _wnf_subscription_t {
    WNF_STATE_NAME_NPF state_name;
    ULONGLONG subscription_id;
    ULONG event_mask;
    WNF_CHANGE_STAMP_NPF change_stamp;
    struct _wnf_subscription_t *next;
} wnf_subscription_t;

static volatile LONG g_wnf_lock = 0;
static wnf_state_slot_t *g_wnf_states = NULL;
static wnf_subscription_t *g_wnf_subscriptions = NULL;
static ULONGLONG g_wnf_next_state_id = 1;
static ULONGLONG g_wnf_next_subscription_id = 1;
static HANDLE g_wnf_process_event = NULL;

static void wnf_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&g_wnf_lock, 1))
        myos_task_yield();
}

static void wnf_lock_release(void)
{
    __sync_lock_release(&g_wnf_lock);
}

static int wnf_state_name_equal(const WNF_STATE_NAME_NPF *a, const WNF_STATE_NAME_NPF *b)
{
    return a && b && a->Data[0] == b->Data[0] && a->Data[1] == b->Data[1];
}

static wnf_state_slot_t *wnf_find_state_unlocked(const WNF_STATE_NAME_NPF *state_name)
{
    wnf_state_slot_t *cur = g_wnf_states;

    while (cur)
    {
        if (wnf_state_name_equal(&cur->name, state_name)) return cur;
        cur = cur->next;
    }
    return NULL;
}

static int wnf_state_type_matches(const wnf_state_slot_t *state, PCWNF_TYPE_ID_NPF type_id)
{
    if (!state || !type_id) return 1;
    if (!state->has_type) return 0;
    return myos_guid_equal_npf(&state->type_id.TypeId, &type_id->TypeId);
}

static int wnf_has_subscription_unlocked(const WNF_STATE_NAME_NPF *state_name)
{
    wnf_subscription_t *sub = g_wnf_subscriptions;

    while (sub)
    {
        if (wnf_state_name_equal(&sub->state_name, state_name)) return 1;
        sub = sub->next;
    }
    return 0;
}

static void wnf_remove_subscriptions_unlocked(const WNF_STATE_NAME_NPF *state_name)
{
    wnf_subscription_t *cur = g_wnf_subscriptions;
    wnf_subscription_t *prev = NULL;

    while (cur)
    {
        wnf_subscription_t *next = cur->next;

        if (wnf_state_name_equal(&cur->state_name, state_name))
        {
            if (prev) prev->next = next;
            else g_wnf_subscriptions = next;
            myos_free(cur);
        }
        else
        {
            prev = cur;
        }
        cur = next;
    }
}

static int objdir_find(const char *name) {
    size_t capacity = stubs_slot_table_capacity(&g_objdirs);
    for (size_t i = 0; i < capacity; i++) {
        objdir_slot_t *slot = (objdir_slot_t *)stubs_slot_table_get(&g_objdirs, i);
        if (slot && slot->active && slot->name && s_cmp(slot->name, name) == 0)
            return (int)i;
    }
    return -1;
}

static NTSTATUS NtCreateDirectoryObject_nolock(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes);
NTSTATUS __attribute__((stdcall)) NtCreateDirectoryObject(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes)
{
    NTSTATUS r;
    objns_lock_acquire();
    r = NtCreateDirectoryObject_nolock(DirectoryHandle, DesiredAccess, ObjectAttributes);
    objns_lock_release();
    return r;
}

static NTSTATUS NtCreateDirectoryObject_nolock(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes)
{
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    NTSTATUS status;
    char name[128];
    char resolved[128];
    int idx;

    DBG_ENTER("NTDLL", "NtCreateDirectoryObject");
    DBG_ARG_HEX("DirectoryHandle", DirectoryHandle);
    DBG_END_ARGS();
    (void)DesiredAccess;

    status = stubs_probe_handle_out_ptr(DirectoryHandle);
    if (status != STATUS_SUCCESS) return status;
    *DirectoryHandle = 0;
    if (oa && !stubs_user_range_mapped(oa, sizeof(*oa))) return STATUS_ACCESS_VIOLATION;

    objdir_ensure_builtin_namespace();
    status = objdir_prepare_path_from_oa(oa, 0, resolved, sizeof(resolved));
    if (status != STATUS_SUCCESS) return status;

    if (resolved[0]) objdir_apply_local_alias(resolved, name, sizeof(name));
    else name[0] = 0;

    if (!name[0])
    {
        idx = objdir_alloc_dir_slot("");
        if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
        *DirectoryHandle = (HANDLE)myos_nth_make(MYOS_NTH_OBJDIR_BASE, (uint32_t)idx);
        return STATUS_SUCCESS;
    }

    idx = objdir_find(name);
    if (idx >= 0)
    {
        *DirectoryHandle = (HANDLE)myos_nth_make(MYOS_NTH_OBJDIR_BASE, (uint32_t)idx);
        if (oa && (oa->Attributes & OBJ_OPENIF_NPF)) return STATUS_OBJECT_NAME_EXISTS;
        return STATUS_OBJECT_NAME_COLLISION;
    }
    if (objdir_find_symlink(name) >= 0) return STATUS_OBJECT_TYPE_MISMATCH;
    if (!objdir_parent_exists(name)) return STATUS_OBJECT_PATH_NOT_FOUND;

    idx = objdir_alloc_dir_slot(name);
    if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
    *DirectoryHandle = (HANDLE)myos_nth_make(MYOS_NTH_OBJDIR_BASE, (uint32_t)idx);
    return STATUS_SUCCESS;
}

static NTSTATUS NtOpenDirectoryObject_nolock(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes);
NTSTATUS __attribute__((stdcall)) NtOpenDirectoryObject(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes)
{
    NTSTATUS r;
    objns_lock_acquire();
    r = NtOpenDirectoryObject_nolock(DirectoryHandle, DesiredAccess, ObjectAttributes);
    objns_lock_release();
    if (r != STATUS_SUCCESS)
    {
        /* which object directory a program did not get (the first 16 of a process) */
        static int logged;
        const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
        if (logged < 16 && oa && stubs_user_range_mapped(oa, sizeof(*oa)))
        {
            char raw[200], line[300];
            logged++;
            raw[0] = 0;
            if (oa->ObjectName && stubs_user_range_mapped(oa->ObjectName, sizeof(UNICODE_STRING_NPF)))
                ustr_to_ascii(oa->ObjectName, raw, sizeof(raw));
            snprintf(line, sizeof(line), "[OBJDIR] open '%s' (%u characters, root %p) failed: 0x%x\n",
                     raw, oa->ObjectName ? (unsigned)(((UNICODE_STRING_NPF *)oa->ObjectName)->Length / 2) : 0,
                     oa->RootDirectory, (unsigned)r);
            myos_print(line);
        }
    }
    return r;
}

static NTSTATUS NtOpenDirectoryObject_nolock(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes)
{
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    NTSTATUS status;
    char name[128];
    char resolved[128];
    int idx;

    DBG_ENTER("NTDLL", "NtOpenDirectoryObject");
    DBG_ARG_HEX("DirectoryHandle", DirectoryHandle);
    DBG_END_ARGS();
    (void)DesiredAccess;

    status = stubs_probe_handle_out_ptr(DirectoryHandle);
    if (status != STATUS_SUCCESS) return status;
    *DirectoryHandle = 0;
    if (oa && !stubs_user_range_mapped(oa, sizeof(*oa))) return STATUS_ACCESS_VIOLATION;

    objdir_ensure_builtin_namespace();
    status = objdir_prepare_path_from_oa(oa, 1, resolved, sizeof(resolved));
    if (status != STATUS_SUCCESS) return status;

    if (resolved[0]) objdir_apply_local_alias(resolved, name, sizeof(name));
    else name[0] = 0;

    idx = objdir_find(name);
    if (idx < 0)
    {
        /* The object directory of an AppContainer, \Sessions\<n>\AppContainerNamedObjects\<SID>:
         * Windows makes it with the container; a sandbox broker opens it and hands it to its
         * child.  Directories are local path prefixes here, so it exists as soon as it is asked for. */
        static const char mid[] = "\\AppContainerNamedObjects\\S-1-15-2-";
        const char *p = name;
        int ok = 0;
        if (s_len(name) > 10 && (name[1] == 'S' || name[1] == 's') && name[9] == '\\')
        {
            p = name + 10;
            while (*p >= '0' && *p <= '9') p++;
            if (p > name + 10)
            {
                ok = 1;
                for (int i = 0; mid[i]; i++)
                {
                    char a = p[i], b = mid[i];
                    if (a >= 'a' && a <= 'z') a = (char)(a - 32);
                    if (b >= 'a' && b <= 'z') b = (char)(b - 32);
                    if (a != b) { ok = 0; break; }
                }
                if (ok && (name[2] != 'e' && name[2] != 'E')) ok = 0;      /* "\Sessions\" */
            }
        }
        if (ok)
        {
            char part[128];
            for (int i = 1; name[i] && i < (int)sizeof(part) - 1; i++)
            {
                if (name[i] != '\\') continue;
                memcpy(part, name, (size_t)i);
                part[i] = 0;
                if (objdir_find(part) < 0) objdir_alloc_dir_slot(part);
            }
            if (objdir_find(name) < 0) objdir_alloc_dir_slot(name);
            idx = objdir_find(name);
        }
    }
    if (idx >= 0)
    {
        *DirectoryHandle = (HANDLE)myos_nth_make(MYOS_NTH_OBJDIR_BASE, (uint32_t)idx);
        return STATUS_SUCCESS;
    }
    if (objdir_find_symlink(name) >= 0) return STATUS_OBJECT_TYPE_MISMATCH;
    if (!objdir_parent_exists(name)) return STATUS_OBJECT_PATH_NOT_FOUND;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

static NTSTATUS NtQueryDirectoryObject_nolock(HANDLE DirectoryHandle, PVOID Buffer, ULONG Length, BOOLEAN ReturnSingleEntry,
    BOOLEAN RestartScan, ULONG *Context, ULONG *ReturnLength);
NTSTATUS __attribute__((stdcall)) NtQueryDirectoryObject(HANDLE DirectoryHandle, PVOID Buffer, ULONG Length, BOOLEAN ReturnSingleEntry,
    BOOLEAN RestartScan, ULONG *Context, ULONG *ReturnLength)
{
    NTSTATUS r;
    objns_lock_acquire();
    r = NtQueryDirectoryObject_nolock(DirectoryHandle, Buffer, Length, ReturnSingleEntry, RestartScan, Context, ReturnLength);
    objns_lock_release();
    return r;
}

static NTSTATUS NtQueryDirectoryObject_nolock(HANDLE DirectoryHandle, PVOID Buffer, ULONG Length, BOOLEAN ReturnSingleEntry,
    BOOLEAN RestartScan, ULONG *Context, ULONG *ReturnLength)
{
    DIRECTORY_BASIC_INFORMATION_NPF *info = (DIRECTORY_BASIC_INFORMATION_NPF *)Buffer;
    const char *dir_name;
    const char *entry_name;
    const char *entry_type;
    char scratch[OBJDIR_SCRATCH];
    ULONG index;
    ULONG used_count = 0;
    ULONG used_size = sizeof(*info);
    ULONG strpool_head;
    ULONG next_index;

    DBG_ENTER("NTDLL", "NtQueryDirectoryObject");
    DBG_ARG_HEX("DirectoryHandle", DirectoryHandle);
    DBG_END_ARGS();

    dir_name = objdir_path_from_handle(DirectoryHandle);
    if (!dir_name) return STATUS_INVALID_HANDLE;
    if (!Context) return STATUS_ACCESS_VIOLATION;
    if (!stubs_user_range_mapped(Context, sizeof(*Context))) return STATUS_ACCESS_VIOLATION;
    if (ReturnLength && !stubs_user_range_mapped(ReturnLength, sizeof(*ReturnLength)))
        return STATUS_ACCESS_VIOLATION;
    if (Length && !stubs_user_range_mapped(Buffer, Length)) return STATUS_ACCESS_VIOLATION;

    if (Buffer && Length) memset(Buffer, 0, Length);
    if (ReturnLength) *ReturnLength = sizeof(*info);

    index = RestartScan ? 0 : *Context;
    next_index = index;
    if (!objdir_nth_entry(dir_name, index, &entry_name, &entry_type, scratch))
        return STATUS_NO_MORE_ENTRIES;

    if (ReturnSingleEntry)
    {
        ULONG name_len = (ULONG)(s_len(entry_name) * sizeof(WCHAR));
        ULONG type_len = (ULONG)(s_len(entry_type) * sizeof(WCHAR));
        ULONG needed = sizeof(*info) * 2u + name_len + sizeof(WCHAR) + type_len + sizeof(WCHAR);
        WCHAR *name_buf;
        WCHAR *type_buf;

        if (ReturnLength) *ReturnLength = needed;
        if (Length < needed) return STATUS_BUFFER_TOO_SMALL;

        strpool_head = sizeof(*info) * 2u;
        name_buf = (WCHAR *)((char *)info + strpool_head);
        info[0].ObjectName.Buffer = name_buf;
        info[0].ObjectName.Length = (USHORT)name_len;
        info[0].ObjectName.MaximumLength = (USHORT)(name_len + sizeof(WCHAR));
        for (ULONG i = 0; i < name_len / sizeof(WCHAR); ++i) name_buf[i] = (WCHAR)(unsigned char)entry_name[i];
        name_buf[name_len / sizeof(WCHAR)] = 0;

        strpool_head += name_len + sizeof(WCHAR);
        type_buf = (WCHAR *)((char *)info + strpool_head);
        info[0].ObjectTypeName.Buffer = type_buf;
        info[0].ObjectTypeName.Length = (USHORT)type_len;
        info[0].ObjectTypeName.MaximumLength = (USHORT)(type_len + sizeof(WCHAR));
        for (ULONG i = 0; i < type_len / sizeof(WCHAR); ++i) type_buf[i] = (WCHAR)(unsigned char)entry_type[i];
        type_buf[type_len / sizeof(WCHAR)] = 0;

        memset(&info[1], 0, sizeof(info[1]));
        *Context = index + 1;
        return STATUS_SUCCESS;
    }

    while (objdir_nth_entry(dir_name, next_index, &entry_name, &entry_type, scratch))
    {
        ULONG name_len = (ULONG)(s_len(entry_name) * sizeof(WCHAR));
        ULONG type_len = (ULONG)(s_len(entry_type) * sizeof(WCHAR));
        ULONG entry_size = sizeof(*info) + name_len + sizeof(WCHAR) + type_len + sizeof(WCHAR);

        if (used_size + entry_size > Length)
        {
            if (!used_count)
            {
                if (ReturnLength) *ReturnLength = sizeof(*info);
                return STATUS_MORE_ENTRIES;
            }
            break;
        }

        used_size += entry_size;
        ++used_count;
        ++next_index;
    }

    strpool_head = sizeof(*info) * (used_count + 1u);
    for (ULONG i = 0; i < used_count; ++i)
    {
        ULONG name_len;
        ULONG type_len;
        WCHAR *name_buf;
        WCHAR *type_buf;

        /* the list may have changed since the sizing pass (another process's link came or went):
         * stop where the next entry would no longer fit */
        if (!objdir_nth_entry(dir_name, index + i, &entry_name, &entry_type, scratch)) { used_count = i; break; }
        name_len = (ULONG)(s_len(entry_name) * sizeof(WCHAR));
        type_len = (ULONG)(s_len(entry_type) * sizeof(WCHAR));
        if (strpool_head + name_len + sizeof(WCHAR) + type_len + sizeof(WCHAR) > Length) { used_count = i; break; }

        name_buf = (WCHAR *)((char *)info + strpool_head);
        info[i].ObjectName.Buffer = name_buf;
        info[i].ObjectName.Length = (USHORT)name_len;
        info[i].ObjectName.MaximumLength = (USHORT)(name_len + sizeof(WCHAR));
        for (ULONG j = 0; j < name_len / sizeof(WCHAR); ++j) name_buf[j] = (WCHAR)(unsigned char)entry_name[j];
        name_buf[name_len / sizeof(WCHAR)] = 0;
        strpool_head += name_len + sizeof(WCHAR);

        type_buf = (WCHAR *)((char *)info + strpool_head);
        info[i].ObjectTypeName.Buffer = type_buf;
        info[i].ObjectTypeName.Length = (USHORT)type_len;
        info[i].ObjectTypeName.MaximumLength = (USHORT)(type_len + sizeof(WCHAR));
        for (ULONG j = 0; j < type_len / sizeof(WCHAR); ++j) type_buf[j] = (WCHAR)(unsigned char)entry_type[j];
        type_buf[type_len / sizeof(WCHAR)] = 0;
        strpool_head += type_len + sizeof(WCHAR);
    }

    if (Length >= sizeof(*info) * (used_count + 1u))
        memset(&info[used_count], 0, sizeof(info[used_count]));

    *Context = index + used_count;
    if (ReturnLength) *ReturnLength = strpool_head;
    return objdir_nth_entry(dir_name, *Context, &entry_name, &entry_type, scratch) ? STATUS_MORE_ENTRIES : STATUS_SUCCESS;
}

/* ---- named symbolic links, visible to every process ----
 * The Cygwin / MSYS2 runtime finds a forked child's Cygwin pid through the child's
 * "winpid.<WINPID>" link (pinfo.cc cygwin_pid).  The link table above is per process: the parent
 * never saw the link, cygwin_pid() returned 0, and fork() returned 0 in the PARENT as well - both
 * processes ran the child's side of `a | b` and died of SIGPIPE.  A named link is now also published
 * as a small named kernel mapping "objlink:<path>" holding the target.  It lives as long as a
 * process holds it (the creator's handle, every opener's handle; the kernel drops a process's
 * references when the process ends), like the link object on Windows.  Directory handles are local
 * path prefixes - every process that uses a directory creates or opens it itself (Cygwin does so
 * with OBJ_OPENIF) - so the full path is the key. */
#define OBJLINK_PREFIX "objlink:"

static symlink_slot_t *objdir_symlink_slot(int idx)
{
    return idx >= 0 ? (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, (size_t)idx) : NULL;
}

static int objlink_kernel_name(const char *path, char *out, int cap)
{
    char canon[128];
    int pl = s_len(OBJLINK_PREFIX), n;
    if (!path || !path[0] || !myos_objlink_canon(path, canon, sizeof(canon))) return 0;
    n = s_len(canon);
    if (pl + n >= 128 || pl + n >= cap) return 0;   /* kernel mapping names < 128 */
    s_cpy(out, OBJLINK_PREFIX, cap);
    s_cpy(out + pl, canon, cap - pl);
    return 1;
}

/* -> the mapping id that keeps the published link alive, or -1 (then the link stays local) */
static void objlink_keep_permanent(int idx);
static int objlink_publish(const char *path, const char *target)
{
    char kn[160];
    int id, n = s_len(target);
    uint64_t va;
    if (!objlink_kernel_name(path, kn, sizeof(kn))) return -1;
    id = myos_create_file_mapping(kn, -1, 0x04 /* PAGE_READWRITE */, 0x1000);
    if (id < 0) return -1;
    va = myos_map_view_of_file(id, 0, 0x1000);
    if (!va) { myos_close_file_mapping(id); return -1; }
    if (n > 0xFFF) n = 0xFFF;
    memcpy((void *)(uintptr_t)va, target, (size_t)n);
    ((char *)(uintptr_t)va)[n] = 0;
    myos_unmap_view_of_file(va);
    return id;
}

/* another process's link: -> a mapping reference the caller keeps (or closes) + the target, or -1 */
static int objlink_lookup(const char *path, char *target, int cap)
{
    char kn[160];
    int id;
    uint64_t va;
    if (!objlink_kernel_name(path, kn, sizeof(kn))) return -1;
    id = myos_open_file_mapping(kn);
    if (id < 0) return -1;
    va = myos_map_view_of_file(id, 0, 0x1000);
    if (!va) { myos_close_file_mapping(id); return -1; }
    s_cpy(target, (const char *)(uintptr_t)va, cap);
    myos_unmap_view_of_file(va);
    return id;
}

/* A section, event, mutex or semaphore of that name (their kernel names are the last part of the
 * object name): opening it as a link is STATUS_OBJECT_TYPE_MISMATCH on Windows - Cygwin's
 * create_cygwin_pid takes a pid as used when "cygpid.<PID>" answers that way. */
static int objlink_other_object_exists(const OBJECT_ATTRIBUTES_NPF *oa)
{
    char raw[160], *leaf = raw;
    int id;
    ustr_to_ascii(oa ? oa->ObjectName : NULL, raw, sizeof(raw));
    for (char *p = raw; *p; p++)
        if ((*p == '\\' || *p == '/') && p[1]) leaf = p + 1;
    if (!leaf[0] || *leaf == '\\') return 0;
    id = myos_open_file_mapping(leaf);
    if (id >= 0) { myos_close_file_mapping(id); return 1; }
    for (int type = 1; type <= 3; type++)       /* named events, mutexes, semaphores */
        if (myos_named_obj_open(leaf, type) >= 0) { myos_named_obj_release(leaf, type); return 1; }
    return 0;
}

/* Device objects ntdll opens itself (NtCreateFile): they exist without being symbolic links.
 * Cygwin asks NtOpenSymbolicLinkObject whether its devices exist (devices.cc exists_ntdev:
 * anything but OBJECT_NAME/PATH_NOT_FOUND counts as "exists") - with NAME_NOT_FOUND for
 * \Device\Null every /dev/null in Git Bash was "No such device or address" (`> /dev/null`,
 * `2> /dev/null`, `< /dev/null`, bash's background jobs). */
static int objdir_is_device_object(const char *name)
{
    static const char *const devices[] = { "\\Device\\Null", "\\Device\\NamedPipe", "\\Device\\Afd",
                                           "\\Device\\ConDrv", "\\Device\\Nsi" };
    for (unsigned i = 0; i < sizeof(devices) / sizeof(devices[0]); i++) {
        const char *a = name, *b = devices[i];
        while (*a && *b) {
            char ca = *a, cb = *b;
            if (ca >= 'a' && ca <= 'z') ca = (char)(ca - 32);
            if (cb >= 'a' && cb <= 'z') cb = (char)(cb - 32);
            if (ca != cb) break;
            a++; b++;
        }
        if (!*b && (!*a || *a == '\\')) return 1;     /* the device or a name below it */
    }
    return 0;
}

/* a handle slot: created (this process made the link), opened (a reference) */
static int objdir_add_link(const char *name, const char *target, int kind, int shared_id)
{
    int idx = objdir_alloc_symlink_slot(name, target);
    symlink_slot_t *slot = objdir_symlink_slot(idx);
    if (!slot) {
        if (shared_id >= 0) myos_close_file_mapping(shared_id);
        return -1;
    }
    slot->kind = kind;
    slot->shared_id1 = shared_id >= 0 ? shared_id + 1 : 0;
    return idx;
}

/* NtClose of a link handle: a link this process created or opened is released (with its kernel
 * mapping reference); the built-in links stay.  1 = it was a link handle. */
static int ntdll_objdir_close_handle_nolock(HANDLE handle);
int ntdll_objdir_close_handle(HANDLE handle)
{
    int r;
    objns_lock_acquire();
    r = ntdll_objdir_close_handle_nolock(handle);
    objns_lock_release();
    return r;
}

static int ntdll_objdir_close_handle_nolock(HANDLE handle)
{
    int idx = objdir_symlink_handle_to_index(handle);
    symlink_slot_t *slot = objdir_symlink_slot(idx);
    /* an object directory: kept (directories live as long as the process), the close succeeds -
     * it fell through to the other ranges and failed (and with 0x10000 + index shared with the
     * sections it could close a section of the same number) */
    if (!slot) return objdir_handle_to_index(handle) >= 0;
    if (slot->kind == SYMLINK_BUILTIN) return 1;
    if (slot->shared_id1) myos_close_file_mapping(slot->shared_id1 - 1);
    if (slot->name) myos_free(slot->name);
    if (slot->target) myos_free(slot->target);
    memset(slot, 0, sizeof(*slot));
    return 1;
}

/* NtDuplicateObject of a link handle (1 = it was one, the status in *st).  Into another process:
 * that process gets a kernel reference on the published link, so the link lives until that process
 * ends (Windows: a handle there keeps the object; the handle itself is not used through this ntdll -
 * the same value comes back).  Cygwin's exec stub creates the new program's "winpid.<PID>" link and
 * passes it on this way (DuplicateHandle with no target handle) right before it exits; without the
 * reference the link died with the stub and the program was missing from Cygwin's process list.
 * In this process: a second handle of its own on the same link. */
static int ntdll_objdir_duplicate_handle_nolock(HANDLE handle, int target_pid, HANDLE *out, NTSTATUS *st);
int ntdll_objdir_duplicate_handle(HANDLE handle, int target_pid, HANDLE *out, NTSTATUS *st)
{
    int r;
    objns_lock_acquire();
    r = ntdll_objdir_duplicate_handle_nolock(handle, target_pid, out, st);
    objns_lock_release();
    return r;
}

static int ntdll_objdir_duplicate_handle_nolock(HANDLE handle, int target_pid, HANDLE *out, NTSTATUS *st)
{
    int idx = objdir_symlink_handle_to_index(handle), nidx, sid = -1;
    symlink_slot_t *slot = objdir_symlink_slot(idx);
    const char *name, *target;
    const char *dir = objdir_path_from_handle(handle);
    if (dir) {
        /* an object directory: a second entry of the same name here, a published one for a target */
        *st = STATUS_INSUFFICIENT_RESOURCES;
        if (target_pid > 0) {
            char kn[48];
            int didx = (int)(MYOS_NTH_OBJDIR_SLOTS - 1u -
                             ((unsigned long)__sync_fetch_and_add(&objdir_dup_next, 1) % (MYOS_NTH_OBJDIR_SLOTS - OBJDIR_DUP_FIRST)));
            int id;
            uint64_t va;
            snprintf(kn, sizeof(kn), "objdirdup:%d:%d", target_pid, didx);
            id = myos_create_file_mapping(kn, -1, 0x04 /* PAGE_READWRITE */, 0x1000);
            if (id < 0) return 1;
            va = myos_map_view_of_file(id, 0, 0x1000);
            if (va) {
                s_cpy((char *)(uintptr_t)va, dir, 0x1000);
                myos_unmap_view_of_file(va);
                if (myos_inherit_file_mapping(id, (uint32_t)target_pid) >= 0) {
                    if (out) *out = (HANDLE)myos_nth_make(MYOS_NTH_OBJDIR_BASE, (uint32_t)didx);
                    *st = STATUS_SUCCESS;
                }
            }
            myos_close_file_mapping(id);
            return 1;
        }
        nidx = objdir_alloc_dir_slot(dir);
        if (nidx < 0) return 1;
        if (out) *out = (HANDLE)myos_nth_make(MYOS_NTH_OBJDIR_BASE, (uint32_t)nidx);
        *st = STATUS_SUCCESS;
        return 1;
    }
    if (!slot || !slot->active) return 0;
    if (target_pid > 0) {
        if (!slot->shared_id1) { *st = STATUS_NOT_SUPPORTED; return 1; }   /* built-in or unpublished */
        if (myos_inherit_file_mapping(slot->shared_id1 - 1, (uint32_t)target_pid) < 0) {
            *st = STATUS_INVALID_HANDLE;
            return 1;
        }
        if (out) *out = handle;
        *st = STATUS_SUCCESS;
        return 1;
    }
    name = slot->name ? slot->name : "";
    target = slot->target ? slot->target : "";
    if (slot->shared_id1 && myos_dup_file_mapping(slot->shared_id1 - 1) >= 0) sid = slot->shared_id1 - 1;
    nidx = objdir_add_link(name, target, SYMLINK_OPENED, sid);   /* copies the strings; closes sid on failure */
    if (nidx < 0) { *st = STATUS_INSUFFICIENT_RESOURCES; return 1; }
    if (out) *out = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)nidx);
    *st = STATUS_SUCCESS;
    return 1;
}

/* NtTerminateProcess of the own process, before myos_exit: the process's link handles go now, like
 * Windows closes a process's handles before the process is signalled.  The kernel releases the
 * mapping references of an ended process only when the reaper gets to it - after a waiter on the
 * process handle may already have looked: Cygwin's winpid.<PID> link of an ended process (and
 * WTESTJ objlink "the child's link went away with the child") was still there. */
void ntdll_objdir_close_all(void)
{
    size_t capacity = stubs_slot_table_capacity(&g_symlinks);
    for (size_t i = 0; i < capacity; ++i) {
        symlink_slot_t *slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, i);
        if (!slot || !slot->active || slot->kind == SYMLINK_BUILTIN || !slot->shared_id1) continue;
        myos_close_file_mapping(slot->shared_id1 - 1);
        slot->shared_id1 = 0;
    }
}

static NTSTATUS NtCreateSymbolicLinkObject_nolock(HANDLE *LinkHandle, ACCESS_MASK DesiredAccess,
    void *ObjectAttributes, void *LinkTarget);
NTSTATUS __attribute__((stdcall)) NtCreateSymbolicLinkObject(HANDLE *LinkHandle, ACCESS_MASK DesiredAccess,
    void *ObjectAttributes, void *LinkTarget)
{
    NTSTATUS r;
    objns_lock_acquire();
    r = NtCreateSymbolicLinkObject_nolock(LinkHandle, DesiredAccess, ObjectAttributes, LinkTarget);
    objns_lock_release();
    return r;
}

static NTSTATUS NtCreateSymbolicLinkObject_nolock(HANDLE *LinkHandle, ACCESS_MASK DesiredAccess,
    void *ObjectAttributes, void *LinkTarget)
{
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    const UNICODE_STRING_NPF *target_us = (const UNICODE_STRING_NPF *)LinkTarget;
    NTSTATUS status;
    char name[256];
    char resolved[256];
    char target[256];
    int idx;

    DBG_ENTER("NTDLL", "NtCreateSymbolicLinkObject");
    DBG_END_ARGS();
    (void)DesiredAccess;

    status = stubs_probe_handle_out_ptr(LinkHandle);
    if (status != STATUS_SUCCESS) return status;
    *LinkHandle = 0;
    if (oa && !stubs_user_range_mapped(oa, sizeof(*oa))) return STATUS_ACCESS_VIOLATION;
    if (!target_us || !stubs_user_range_mapped(target_us, sizeof(*target_us))) return STATUS_ACCESS_VIOLATION;
    if (!target_us->Length || (target_us->Length & 1) != 0 || target_us->Length > 65532)
        return STATUS_INVALID_PARAMETER;
    if (!target_us->Buffer) return STATUS_INVALID_PARAMETER;
    if (((uintptr_t)target_us->Buffer & (sizeof(WCHAR) - 1)) != 0) return STATUS_DATATYPE_MISALIGNMENT;
    if (!stubs_user_range_mapped(target_us->Buffer, target_us->Length)) return STATUS_ACCESS_VIOLATION;

    objdir_ensure_builtin_namespace();
    status = objdir_prepare_path_from_oa(oa, 0, resolved, sizeof(resolved));
    if (status != STATUS_SUCCESS) return status;

    if (resolved[0]) objdir_apply_local_alias(resolved, name, sizeof(name));
    else name[0] = 0;
    ustr_to_ascii(target_us, target, sizeof(target));

    if (name[0])
    {
        idx = objdir_find(name);
        if (idx >= 0) return STATUS_OBJECT_TYPE_MISMATCH;

        idx = objdir_find_symlink(name);
        if (idx >= 0)
        {
            symlink_slot_t *have = objdir_symlink_slot(idx);
            if (!(oa && (oa->Attributes & OBJ_OPENIF_NPF))) return STATUS_OBJECT_NAME_COLLISION;
            idx = objdir_add_link(name, have && have->target ? have->target : "", SYMLINK_OPENED, -1);
            if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
            *LinkHandle = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)idx);
            return STATUS_OBJECT_NAME_EXISTS;
        }
        if (!objdir_parent_exists(name)) return STATUS_OBJECT_PATH_NOT_FOUND;
        {
            char other[256];
            int sid = objlink_lookup(name, other, sizeof(other));
            if (sid >= 0)                           /* another process's link of that name */
            {
                if (!(oa && (oa->Attributes & OBJ_OPENIF_NPF))) {
                    myos_close_file_mapping(sid);
                    return STATUS_OBJECT_NAME_COLLISION;
                }
                idx = objdir_add_link(name, other, SYMLINK_OPENED, sid);
                if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
                *LinkHandle = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)idx);
                return STATUS_OBJECT_NAME_EXISTS;
            }
        }
    }

    idx = objdir_add_link(name, target, SYMLINK_CREATED, name[0] ? objlink_publish(name, target) : -1);
    if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
    *LinkHandle = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)idx);
    if (oa && (oa->Attributes & 0x10 /* OBJ_PERMANENT */)) objlink_keep_permanent(idx);
    return STATUS_SUCCESS;
}

/* OBJ_PERMANENT: the link outlives its creator's handle (a kernel driver's IoCreateSymbolicLink
 * creates the link and closes the handle at once; the device name must stay reachable).  The
 * process keeps one more reference on the published link until NtMakeTemporaryObject of a handle
 * to it, or its own end. */
#define OBJLINK_PERM_MAX 64
static struct { int id1; char name[128]; } objlink_perm[OBJLINK_PERM_MAX];

static int objlink_name_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void objlink_keep_permanent(int idx)
{
    symlink_slot_t *slot = objdir_symlink_slot(idx);
    int i;
    if (!slot || !slot->shared_id1 || !slot->name) return;
    for (i = 0; i < OBJLINK_PERM_MAX; i++) if (objlink_perm[i].id1 && objlink_name_eq(objlink_perm[i].name, slot->name)) return;
    for (i = 0; i < OBJLINK_PERM_MAX; i++)
        if (!objlink_perm[i].id1) {
            if (myos_dup_file_mapping(slot->shared_id1 - 1) < 0) return;
            objlink_perm[i].id1 = slot->shared_id1;
            s_cpy(objlink_perm[i].name, slot->name, sizeof(objlink_perm[i].name));
            return;
        }
}

/* NtMakeTemporaryObject of a symbolic link handle: 1 = it was a link handle */
int ntdll_objlink_make_temporary(HANDLE handle)
{
    int idx = myos_nth_index(handle, MYOS_NTH_SYMLINK_BASE, MYOS_NTH_SYMLINK_SLOTS), i;
    symlink_slot_t *slot;
    if (idx < 0) return 0;
    objns_lock_acquire();
    slot = objdir_symlink_slot(idx);
    if (slot && slot->active && slot->name)
        for (i = 0; i < OBJLINK_PERM_MAX; i++)
            if (objlink_perm[i].id1 && objlink_name_eq(objlink_perm[i].name, slot->name)) {
                myos_close_file_mapping(objlink_perm[i].id1 - 1);
                objlink_perm[i].id1 = 0;
            }
    objns_lock_release();
    return 1;
}

static NTSTATUS NtOpenSymbolicLinkObject_nolock(HANDLE *LinkHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes);
NTSTATUS __attribute__((stdcall)) NtOpenSymbolicLinkObject(HANDLE *LinkHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes)
{
    NTSTATUS r;
    objns_lock_acquire();
    r = NtOpenSymbolicLinkObject_nolock(LinkHandle, DesiredAccess, ObjectAttributes);
    objns_lock_release();
    return r;
}

static NTSTATUS NtOpenSymbolicLinkObject_nolock(HANDLE *LinkHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes)
{
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    NTSTATUS status;
    char name[128];
    char resolved[128];
    int idx;

    DBG_ENTER("NTDLL", "NtOpenSymbolicLinkObject");
    DBG_END_ARGS();
    (void)DesiredAccess;

    status = stubs_probe_handle_out_ptr(LinkHandle);
    if (status != STATUS_SUCCESS) return status;
    *LinkHandle = 0;
    if (oa && !stubs_user_range_mapped(oa, sizeof(*oa))) return STATUS_ACCESS_VIOLATION;

    objdir_ensure_builtin_namespace();
    status = objdir_prepare_path_from_oa(oa, 1, resolved, sizeof(resolved));
    if (status != STATUS_SUCCESS) return status;

    if (resolved[0]) objdir_apply_local_alias(resolved, name, sizeof(name));
    else name[0] = 0;

    idx = objdir_find_symlink(name);
    if (idx >= 0)                               /* every open is a handle of its own */
    {
        symlink_slot_t *have = objdir_symlink_slot(idx);
        idx = objdir_add_link(name, have && have->target ? have->target : "", SYMLINK_OPENED, -1);
        if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
        *LinkHandle = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)idx);
        return STATUS_SUCCESS;
    }
    if (name[0])
    {
        char target[256];
        int sid = objlink_lookup(name, target, sizeof(target));
        if (sid >= 0)                           /* another process's link */
        {
            idx = objdir_add_link(name, target, SYMLINK_OPENED, sid);
            if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
            *LinkHandle = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)idx);
            return STATUS_SUCCESS;
        }
    }
    if (name[0])
    {
        /* a drive letter or volume GUID link of a mounted volume -> \Device\HarddiskVolumeN
         * (QueryDosDevice("C:"), GetVolumeNameForVolumeMountPoint; ntdll_myos_file.c "Volumes") */
        extern int ntdll_volume_link_target(const char *name, char *target, int cap);
        char target[64];
        if (ntdll_volume_link_target(name, target, sizeof(target)))
        {
            idx = objdir_add_link(name, target, SYMLINK_OPENED, -1);
            if (idx < 0) return STATUS_INSUFFICIENT_RESOURCES;
            *LinkHandle = (HANDLE)myos_nth_make(MYOS_NTH_SYMLINK_BASE, (uint32_t)idx);
            return STATUS_SUCCESS;
        }
    }
    if (objdir_find(name) >= 0) return STATUS_OBJECT_TYPE_MISMATCH;
    if (objdir_is_device_object(name)) return STATUS_OBJECT_TYPE_MISMATCH;
    if (!objdir_parent_exists(name)) return STATUS_OBJECT_PATH_NOT_FOUND;
    if (objlink_other_object_exists(oa)) return STATUS_OBJECT_TYPE_MISMATCH;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

static NTSTATUS NtQuerySymbolicLinkObject_nolock(HANDLE LinkHandle, void *LinkTarget, ULONG *ReturnedLength);
NTSTATUS __attribute__((stdcall)) NtQuerySymbolicLinkObject(HANDLE LinkHandle, void *LinkTarget, ULONG *ReturnedLength)
{
    NTSTATUS r;
    objns_lock_acquire();
    r = NtQuerySymbolicLinkObject_nolock(LinkHandle, LinkTarget, ReturnedLength);
    objns_lock_release();
    return r;
}

static NTSTATUS NtQuerySymbolicLinkObject_nolock(HANDLE LinkHandle, void *LinkTarget, ULONG *ReturnedLength)
{
    UNICODE_STRING_NPF *us = (UNICODE_STRING_NPF *)LinkTarget;
    const char *target;
    ULONG full_len;
    int idx;

    DBG_ENTER("NTDLL", "NtQuerySymbolicLinkObject");
    DBG_ARG_HEX("LinkHandle", LinkHandle);
    DBG_END_ARGS();

    idx = objdir_symlink_handle_to_index(LinkHandle);
    if (idx < 0) return STATUS_INVALID_HANDLE;
    if (!us || !stubs_user_range_mapped(us, sizeof(*us))) return STATUS_ACCESS_VIOLATION;
    if (ReturnedLength && !stubs_user_range_mapped(ReturnedLength, sizeof(*ReturnedLength)))
        return STATUS_ACCESS_VIOLATION;

    {
        symlink_slot_t *slot = (symlink_slot_t *)stubs_slot_table_get(&g_symlinks, (size_t)idx);
        if (!slot || !slot->active || !slot->target) return STATUS_INVALID_HANDLE;
        target = slot->target;
    }
    full_len = (ULONG)((s_len(target) + 1) * sizeof(WCHAR));
    if (ReturnedLength) *ReturnedLength = full_len;
    if (us->MaximumLength < full_len) return STATUS_BUFFER_TOO_SMALL;
    if (!us->Buffer) return STATUS_ACCESS_VIOLATION;
    if (((uintptr_t)us->Buffer & (sizeof(WCHAR) - 1)) != 0) return STATUS_DATATYPE_MISALIGNMENT;
    if (!stubs_user_range_mapped(us->Buffer, full_len)) return STATUS_ACCESS_VIOLATION;

    for (ULONG i = 0; i + 1 < full_len / sizeof(WCHAR); ++i)
        us->Buffer[i] = (WCHAR)(unsigned char)target[i];
    us->Buffer[full_len / sizeof(WCHAR) - 1] = 0;
    us->Length = (USHORT)(full_len - sizeof(WCHAR));
    return STATUS_SUCCESS;
}

/* === Atom table === */
#define ATOM_INITIAL_SLOTS 256
#define MAXINTATOM_NPF 0xC000
#define AtomBasicInformation_NPF 0

typedef struct _ATOM_BASIC_INFORMATION_NPF {
    USHORT ReferenceCount;
    USHORT Pinned;
    USHORT NameLength;
    WCHAR  Name[1];
} ATOM_BASIC_INFORMATION_NPF;

typedef struct {
    int      active;
    USHORT   atom;
    int      ref_count;
    char    *name;
} atom_slot_t;

static stubs_slot_table_t g_atoms;
static USHORT      g_next_atom = 0xC000;  /* user atoms start here */

static int atom_ascii_equal(const char *a, const char *b)
{
    while (a && b && *a && *b)
    {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + ('a' - 'A')) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + ('a' - 'A')) : *b;
        if (ca != cb) return 0;
        ++a;
        ++b;
    }
    return a && b && *a == 0 && *b == 0;
}

static int atom_find_by_name(const char *name) {
    size_t capacity = stubs_slot_table_capacity(&g_atoms);
    for (size_t i = 0; i < capacity; i++) {
        atom_slot_t *slot = (atom_slot_t *)stubs_slot_table_get(&g_atoms, i);
        if (slot && slot->active && atom_ascii_equal(slot->name, name))
            return (int)i;
    }
    return -1;
}

static int atom_find_by_value(USHORT atom) {
    size_t capacity = stubs_slot_table_capacity(&g_atoms);
    for (size_t i = 0; i < capacity; i++) {
        atom_slot_t *slot = (atom_slot_t *)stubs_slot_table_get(&g_atoms, i);
        if (slot && slot->active && slot->atom == atom)
            return (int)i;
    }
    return -1;
}

static char *atom_name_from_wchars(const WCHAR *Name, ULONG Length)
{
    int wlen = (int)(Length / sizeof(WCHAR));
    char *name;

    if (!Name || Length == 0 || (Length & 1) != 0) return NULL;
    if (wlen <= 0 || wlen > 255) return NULL;
    name = (char *)stubs_zalloc((size_t)wlen + 1u);
    if (!name) return NULL;
    for (int i = 0; i < wlen; i++)
        name[i] = (Name[i] < 128) ? (char)Name[i] : '?';
    name[wlen] = 0;
    return name;
}

static atom_slot_t *atom_get_slot(int idx)
{
    if (idx < 0) return NULL;
    return (atom_slot_t *)stubs_slot_table_get(&g_atoms, (size_t)idx);
}

static ULONG atom_copy_ascii_name_to_wchars(WCHAR *dst, ULONG dst_bytes, const char *src)
{
    ULONG count = 0;
    ULONG max_chars = dst_bytes / sizeof(WCHAR);

    while (src[count]) count++;
    if (max_chars)
    {
        ULONG copy = (count < max_chars - 1) ? count : (max_chars - 1);
        ULONG i;
        for (i = 0; i < copy; i++) dst[i] = (unsigned char)src[i];
        dst[copy] = 0;
        return copy * sizeof(WCHAR);
    }
    return 0;
}

static ULONG atom_copy_integral_name(WCHAR *dst, ULONG dst_bytes, USHORT atom)
{
    char tmp[16];
    int pos = 0;
    unsigned int value = atom;
    char digits[10];
    int dcount = 0;

    tmp[pos++] = '#';
    do
    {
        digits[dcount++] = (char)('0' + (value % 10));
        value /= 10;
    } while (value && dcount < (int)sizeof(digits));

    while (dcount > 0 && pos < (int)sizeof(tmp) - 1) tmp[pos++] = digits[--dcount];
    tmp[pos] = 0;
    return atom_copy_ascii_name_to_wchars(dst, dst_bytes, tmp);
}

/* Global atoms are the kernel's (kernel/atoms.c: one table for the session, or the job's own); MYOS_JOB_ATOM_DEFAULT = a kernel from before 2026-12-25,
 * then this process has a table of its own (below).  Delphi looks its controls' atom up with every message: no memory is asked for on the way. */
static NTSTATUS job_named_atom(unsigned op, const WCHAR *name, ULONG bytes, USHORT *out) {
    myos_job_atom_req_t req;
    const char *stack = (const char *)&req;
    if (!name || !bytes || (bytes & 1) || bytes > sizeof(req.name)) return STATUS_INVALID_PARAMETER;
    if (!stubs_user_range_mapped(name, bytes)) return STATUS_ACCESS_VIOLATION;
    if (((const char *)out < stack || (const char *)out > stack + 0x1000) && !stubs_user_range_mapped(out, sizeof(*out)))   /* (kernel32's lies on the stack) */
        return STATUS_ACCESS_VIOLATION;
    req.atom = req.references = req.user_table = 0;
    req.length = bytes / sizeof(WCHAR);
    memcpy(req.name, name, bytes);
    NTSTATUS status = myos_job_atom(op, &req);
    if (status == STATUS_SUCCESS) *out = req.atom;
    return status;
}

/* "#1234" and a number in place of the name are numbers of their own, no names.  1 = an ordinary name */
static NTSTATUS atom_is_number(const WCHAR *name, ULONG bytes, USHORT *out)
{
    unsigned value = 0, n = bytes / sizeof(WCHAR), i = 1;

    if ((ULONG_PTR)name >> 16) {
        if (!n) return STATUS_OBJECT_NAME_INVALID;
        if (!stubs_user_range_mapped(name, sizeof(WCHAR))) return STATUS_ACCESS_VIOLATION;
        if (name[0] != '#' || n < 2 || n > 6 || !stubs_user_range_mapped(name, n * sizeof(WCHAR))) return 1;
        for (; i < n && name[i] >= '0' && name[i] <= '9'; i++) value = value * 10 + name[i] - '0';
        if (i < n) return 1;
    } else value = (unsigned)(ULONG_PTR)name;
    if (!value || value >= 0xc000) return STATUS_INVALID_PARAMETER;
    *out = (USHORT)value;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtAddAtom(const WCHAR *Name, ULONG Length, USHORT *Atom)
{
    DBG_ENTER("NTDLL", "NtAddAtom");
    DBG_END_ARGS();
    if (!Atom) return STATUS_INVALID_PARAMETER;
    { NTSTATUS number = atom_is_number(Name, Length, Atom); if (number != 1) return number; }
    NTSTATUS isolated = job_named_atom(MYOS_ATOM_ADD, Name, Length, Atom);
    if (isolated != MYOS_JOB_ATOM_DEFAULT) return isolated;

    /* Wine: Length is in bytes; the buffer holds Length/2 WCHARs without
     * a null terminator. We downcast to ASCII into a local. */
    char *name = atom_name_from_wchars(Name, Length);
    size_t capacity;
    if (!name) return STATUS_INVALID_PARAMETER;

    int idx = atom_find_by_name(name);
    if (idx >= 0) {
        atom_slot_t *slot = atom_get_slot(idx);
        if (!slot) {
            myos_free(name);
            return STATUS_INVALID_HANDLE;
        }
        slot->ref_count++;
        *Atom = slot->atom;
        myos_free(name);
        return STATUS_SUCCESS;
    }

    if (!stubs_slot_table_ensure(&g_atoms, ATOM_INITIAL_SLOTS - 1,
                                 ATOM_INITIAL_SLOTS, sizeof(atom_slot_t))) {
        myos_free(name);
        return STATUS_NO_MEMORY;
    }
    capacity = stubs_slot_table_capacity(&g_atoms);
    for (size_t i = 0; i < capacity; i++) {
        atom_slot_t *slot = (atom_slot_t *)stubs_slot_table_get(&g_atoms, i);
        if (slot && !slot->active) {
            slot->active = 1;
            slot->atom = g_next_atom++;
            slot->ref_count = 1;
            slot->name = name;
            *Atom = slot->atom;
            return STATUS_SUCCESS;
        }
    }
    if (stubs_slot_table_ensure(&g_atoms, capacity,
                                ATOM_INITIAL_SLOTS, sizeof(atom_slot_t))) {
        atom_slot_t *slot = (atom_slot_t *)stubs_slot_table_get(&g_atoms, capacity);
        if (slot) {
            slot->active = 1;
            slot->atom = g_next_atom++;
            slot->ref_count = 1;
            slot->name = name;
            *Atom = slot->atom;
            return STATUS_SUCCESS;
        }
    }
    myos_free(name);
    return STATUS_NO_MEMORY;
}

NTSTATUS __attribute__((stdcall)) NtFindAtom(const WCHAR *Name, ULONG Length, USHORT *Atom)
{
    DBG_ENTER("NTDLL", "NtFindAtom");
    DBG_END_ARGS();
    if (!Atom) return STATUS_INVALID_PARAMETER;
    { NTSTATUS number = atom_is_number(Name, Length, Atom); if (number != 1) return number; }
    NTSTATUS isolated = job_named_atom(MYOS_ATOM_FIND, Name, Length, Atom);
    if (isolated != MYOS_JOB_ATOM_DEFAULT) return isolated;
    char *name = atom_name_from_wchars(Name, Length);
    if (!name) return STATUS_INVALID_PARAMETER;

    int idx = atom_find_by_name(name);
    if (idx < 0) {
        myos_free(name);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    {
        atom_slot_t *slot = atom_get_slot(idx);
        if (!slot) {
            myos_free(name);
            return STATUS_INVALID_HANDLE;
        }
        *Atom = slot->atom;
    }
    myos_free(name);
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtDeleteAtom(USHORT Atom)
{
    DBG_ENTER("NTDLL", "NtDeleteAtom");
    DBG_END_ARGS();
    myos_job_atom_req_t req = { .atom = Atom };
    NTSTATUS isolated = myos_job_atom(MYOS_ATOM_DELETE, &req);
    if (isolated != MYOS_JOB_ATOM_DEFAULT) return isolated;
    int idx = atom_find_by_value(Atom);
    if (idx < 0) return STATUS_INVALID_HANDLE;
    atom_slot_t *slot = atom_get_slot(idx);
    if (!slot) return STATUS_INVALID_HANDLE;
    if (--slot->ref_count <= 0) {
        if (slot->name) myos_free(slot->name);
        memset(slot, 0, sizeof(*slot));
    }
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtQueryInformationAtom(
    USHORT Atom, ULONG InformationClass, PVOID Buffer,
    ULONG BufferSize, ULONG *ReturnLength)
{
    ATOM_BASIC_INFORMATION_NPF *abi = (ATOM_BASIC_INFORMATION_NPF *)Buffer;
    ULONG name_capacity;
    ULONG copied = 0;

    DBG_ENTER("NTDLL", "NtQueryInformationAtom");
    DBG_END_ARGS();
    if (ReturnLength && !stubs_user_range_mapped(ReturnLength, sizeof(*ReturnLength)))
        return STATUS_ACCESS_VIOLATION;

    if (InformationClass != AtomBasicInformation_NPF)
    {
        if (ReturnLength) *ReturnLength = 0;
        return STATUS_INVALID_INFO_CLASS;
    }
    if (BufferSize < sizeof(*abi)) return STATUS_INVALID_PARAMETER;
    if (!Buffer || !stubs_user_range_mapped(Buffer, BufferSize)) return STATUS_ACCESS_VIOLATION;

    memset(Buffer, 0, BufferSize);
    name_capacity = BufferSize - sizeof(*abi);

    if (Atom < MAXINTATOM_NPF)
    {
        if (!Atom) return STATUS_INVALID_PARAMETER;
        copied = atom_copy_integral_name(abi->Name, name_capacity, Atom);
        abi->ReferenceCount = 1;
        abi->Pinned = 1;
        abi->NameLength = (USHORT)copied;
        if (ReturnLength) *ReturnLength = sizeof(*abi) + copied;
        return name_capacity ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
    }

    myos_job_atom_req_t req = { .atom = Atom };
    NTSTATUS isolated = myos_job_atom(MYOS_ATOM_NAME, &req);
    if (isolated != MYOS_JOB_ATOM_DEFAULT) {
        if (isolated != STATUS_SUCCESS) return isolated;
        ULONG name_bytes = req.length * sizeof(WCHAR);
        ULONG capacity = BufferSize - offsetof(ATOM_BASIC_INFORMATION_NPF, Name);
        ULONG bytes = name_bytes < capacity ? name_bytes : capacity & ~1u;
        memcpy(abi->Name, req.name, bytes);
        abi->ReferenceCount = req.references;
        abi->NameLength = bytes;
        if (ReturnLength) *ReturnLength = offsetof(ATOM_BASIC_INFORMATION_NPF, Name) + name_bytes;
        return bytes == name_bytes ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
    }
    {
        int idx = atom_find_by_value(Atom);
        atom_slot_t *slot;
        if (idx < 0) return STATUS_INVALID_HANDLE;
        slot = atom_get_slot(idx);
        if (!slot || !slot->active) return STATUS_INVALID_HANDLE;
        copied = atom_copy_ascii_name_to_wchars(abi->Name, name_capacity, slot->name ? slot->name : "");
        abi->ReferenceCount = (slot->ref_count > 0xffff) ? 0xffff : (USHORT)slot->ref_count;
        abi->Pinned = 0;
        abi->NameLength = (USHORT)copied;
        if (ReturnLength) *ReturnLength = sizeof(*abi) + copied;
        return name_capacity ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
    }
}

/* === NtRaiseHardError — fatal-error / service notification === */
NTSTATUS __attribute__((stdcall)) NtRaiseHardError(
    NTSTATUS ErrorStatus, ULONG NumberOfParameters, ULONG UnicodeStringParameterMask,
    void *Parameters, ULONG ResponseOption, ULONG *Response)
{
    DBG_ENTER("NTDLL", "NtRaiseHardError");
    DBG_ARG_HEX("ErrorStatus", (void*)(intptr_t)ErrorStatus);
    DBG_END_ARGS();
    (void)ResponseOption;

    /* STATUS_UNHANDLED_EXCEPTION (code, address): kernelbase's unhandled exception filter (Wine patch 0183) - a notice on the desktop */
    if ((ULONG)ErrorStatus == 0xC0000144u && !UnicodeStringParameterMask && NumberOfParameters >= 2 && Parameters) {
        const ULONG_PTR *p = (const ULONG_PTR *)Parameters;
        int rc = myos_crash_note((uint32_t)p[0], (uint64_t)p[1]);
        if (Response) *Response = 6;      /* ResponseOk */
        return rc < 0 ? STATUS_NOT_IMPLEMENTED : STATUS_SUCCESS;
    }

    char msg_u8[256];
    char title_u8[128];
    msg_u8[0] = 0;
    title_u8[0] = 0;
    if (Parameters && NumberOfParameters > 0 && NumberOfParameters <= 8) {
        const uintptr_t *params = (const uintptr_t *)Parameters;
        for (ULONG p = 0; p < NumberOfParameters && p < 2; p++) {
            if (!(UnicodeStringParameterMask & (1u << p))) continue;
            const UNICODE_STRING_NPF *us = (const UNICODE_STRING_NPF *)params[p];
            if (!us || !us->Buffer || !us->Length) continue;
            char *dst = (p == 0) ? msg_u8 : title_u8;
            size_t cap = (p == 0) ? sizeof(msg_u8) : sizeof(title_u8);
            size_t nchars = (size_t)(us->Length / 2);
            size_t out = 0;
            for (size_t i = 0; i < nchars && out + 1 < cap; i++) {
                uint16_t ch = us->Buffer[i];
                if (ch == '\r') continue;
                if (ch == '\n') ch = ' ';
                dst[out++] = (ch >= 0x20 && ch < 0x7f) ? (char)ch : '?';
            }
            dst[out] = 0;
        }
    }
    {
        char line[440];
        snprintf(line, sizeof(line),
                 "[NtRaiseHardError] status=0x%08x nparams=%u mask=0x%x title='%s' msg='%s'\n",
                 (unsigned)ErrorStatus, (unsigned)NumberOfParameters,
                 (unsigned)UnicodeStringParameterMask, title_u8, msg_u8);
        myos_print(line);
    }
    if (Response) *Response = ((ULONG)ErrorStatus == 0x50000018u) ? 6u : 0u; /* ResponseOk = 6 */
    /* For fatal/error status codes (severity == 0xC0000000), terminate;
     * for informational/warning (e.g. STATUS_SERVICE_NOTIFICATION 0x50000018), return. */
    if (((ULONG)ErrorStatus & 0xC0000000u) == 0xC0000000u)
        myos_exit((int)ErrorStatus);
    return STATUS_SUCCESS;
}

/* --- Minimal functional implementations --- */

/* NtCancelIoFile / Ex / Synchronous — implemented below with handle validation */

/* NtLockFile / NtUnlockFile â€” implemented in ntdll_myos_file.c */

/* NtLockVirtualMemory / Unlock â€” approximate current-process validation + page rounding */
extern int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out);
extern int ntdll_myos_current_process_id(void);

NTSTATUS __attribute__((stdcall)) NtLockVirtualMemory(
    HANDLE ProcessHandle, PVOID *BaseAddress, ULONG_PTR *RegionSize, ULONG MapType)
{
    NTSTATUS status;
    uintptr_t start;
    uintptr_t end;
    int pid;

    DBG_ENTER("NTDLL", "NtLockVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_UINT("MapType", MapType);
    DBG_END_ARGS();
    (void)MapType;

    status = stubs_probe_pvoid_out_ptr(BaseAddress);
    if (status != STATUS_SUCCESS) return status;
    status = stubs_probe_size_out_ptr(RegionSize);
    if (status != STATUS_SUCCESS) return status;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid) || pid <= 0)
        return STATUS_INVALID_HANDLE;
    if (pid != ntdll_myos_current_process_id()) return STATUS_ACCESS_DENIED;

    start = (uintptr_t)*BaseAddress & ~(uintptr_t)0xfff;
    end = ((uintptr_t)*BaseAddress + *RegionSize + 0xfffu) & ~(uintptr_t)0xfff;
    if (end < (uintptr_t)*BaseAddress) return STATUS_INVALID_PARAMETER;

    *BaseAddress = (PVOID)start;
    *RegionSize = (ULONG_PTR)(end - start);
    if (*RegionSize && !stubs_user_range_mapped(*BaseAddress, *RegionSize))
        return STATUS_ACCESS_DENIED;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtUnlockVirtualMemory(
    HANDLE ProcessHandle, PVOID *BaseAddress, ULONG_PTR *RegionSize, ULONG MapType)
{
    NTSTATUS status;
    uintptr_t start;
    uintptr_t end;
    int pid;

    DBG_ENTER("NTDLL", "NtUnlockVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_UINT("MapType", MapType);
    DBG_END_ARGS();
    (void)MapType;

    status = stubs_probe_pvoid_out_ptr(BaseAddress);
    if (status != STATUS_SUCCESS) return status;
    status = stubs_probe_size_out_ptr(RegionSize);
    if (status != STATUS_SUCCESS) return status;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid) || pid <= 0)
        return STATUS_INVALID_HANDLE;
    if (pid != ntdll_myos_current_process_id()) return STATUS_ACCESS_DENIED;

    start = (uintptr_t)*BaseAddress & ~(uintptr_t)0xfff;
    end = ((uintptr_t)*BaseAddress + *RegionSize + 0xfffu) & ~(uintptr_t)0xfff;
    if (end < (uintptr_t)*BaseAddress) return STATUS_INVALID_PARAMETER;

    *BaseAddress = (PVOID)start;
    *RegionSize = (ULONG_PTR)(end - start);
    if (*RegionSize && !stubs_user_range_mapped(*BaseAddress, *RegionSize))
        return STATUS_ACCESS_DENIED;
    return STATUS_SUCCESS;
}

__declspec(dllimport) int myos_handle_vm_access(uint32_t handle, uint32_t mask, uint32_t restrict_access);

BOOL ntdll_myos_restrict_process_vm(HANDLE handle, ACCESS_MASK desired)
{
    const ACCESS_MASK generic_read = 0x80000000u, generic_write = 0x40000000u;
    uint32_t denied = TASK_HANDLE_ACCESS_MASK;
    if (desired & (0x10000000u /* GENERIC_ALL */ | 0x02000000u /* MAXIMUM_ALLOWED */)) denied = 0;
    if (desired & (CHILD_VM_ACCESS_READ | generic_read)) denied &= ~CHILD_VM_ACCESS_READ;
    if (desired & (CHILD_VM_ACCESS_WRITE | generic_write)) denied &= ~CHILD_VM_ACCESS_WRITE;
    if (desired & (CHILD_VM_ACCESS_OP | generic_write)) denied &= ~CHILD_VM_ACCESS_OP;
    if (desired & PROCESS_ACCESS_DUP_HANDLE) denied &= ~PROCESS_ACCESS_DUP_HANDLE;
    return myos_handle_vm_access((uint32_t)(uintptr_t)handle, denied, 1) > 0;
}

static NTSTATUS stubs_process_vm_access(HANDLE handle, int pid, uint32_t rights)
{
    if (!handle || (intptr_t)handle == -1) return STATUS_SUCCESS;
    if ((intptr_t)handle <= 0 || (uintptr_t)handle > INT32_MAX) return STATUS_INVALID_HANDLE;
    int target = myos_handle_vm_access((uint32_t)(uintptr_t)handle, rights, 0);
    if (!target) return STATUS_ACCESS_DENIED;
    return target == pid ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* NtReadVirtualMemory â€” chunked debugger-backed process read */
NTSTATUS __attribute__((stdcall)) NtReadVirtualMemory(
    HANDLE ProcessHandle, PVOID BaseAddress, PVOID Buffer,
    ULONG_PTR NumberOfBytesToRead, ULONG_PTR *NumberOfBytesRead)
{
    NTSTATUS status;
    ULONG_PTR total = 0;
    int pid;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtReadVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("NumberOfBytesToRead", NumberOfBytesToRead);
    DBG_SEP(); DBG_ARG_HEX("NumberOfBytesRead", NumberOfBytesRead);
    DBG_END_ARGS();

    status = stubs_probe_size_out_ptr(NumberOfBytesRead);
    if (status != STATUS_SUCCESS) return status;
    if (NumberOfBytesRead) *NumberOfBytesRead = 0;

    if (NumberOfBytesToRead && !stubs_user_range_mapped(Buffer, NumberOfBytesToRead))
        return STATUS_ACCESS_VIOLATION;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid) || pid <= 0 ||
        !myos_task_alive((uint32_t)pid))
        return STATUS_INVALID_HANDLE;
    status = stubs_process_vm_access(ProcessHandle, pid, CHILD_VM_ACCESS_READ);
    if (status != STATUS_SUCCESS) return status;

    while (total < NumberOfBytesToRead)
    {
        ULONG_PTR remaining = NumberOfBytesToRead - total;
        ULONG_PTR chunk = (remaining > 4096u) ? 4096u : remaining;
        int read = myos_dbg_read_mem(pid,
                                     (uint64_t)(uintptr_t)BaseAddress + total,
                                     (unsigned char *)Buffer + total,
                                     (int)chunk);

        if (read <= 0) break;
        total += (ULONG_PTR)read;
        if ((ULONG_PTR)read < chunk) break;
    }

    if (NumberOfBytesRead) *NumberOfBytesRead = total;
    return (total == NumberOfBytesToRead) ? STATUS_SUCCESS : STATUS_PARTIAL_COPY;
}

/* NtWriteVirtualMemory â€” chunked debugger-backed process write */
NTSTATUS __attribute__((stdcall)) NtWriteVirtualMemory(
    HANDLE ProcessHandle, PVOID BaseAddress, PVOID Buffer,
    ULONG_PTR NumberOfBytesToWrite, ULONG_PTR *NumberOfBytesWritten)
{
    NTSTATUS status;
    ULONG_PTR total = 0;
    int pid;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWriteVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("NumberOfBytesToWrite", NumberOfBytesToWrite);
    DBG_SEP(); DBG_ARG_HEX("NumberOfBytesWritten", NumberOfBytesWritten);
    DBG_END_ARGS();

    status = stubs_probe_size_out_ptr(NumberOfBytesWritten);
    if (status != STATUS_SUCCESS) return status;
    if (NumberOfBytesWritten) *NumberOfBytesWritten = 0;

    if (NumberOfBytesToWrite && !stubs_user_range_mapped(Buffer, NumberOfBytesToWrite))
        return STATUS_PARTIAL_COPY;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid) || pid <= 0 ||
        !myos_task_alive((uint32_t)pid))
        return STATUS_INVALID_HANDLE;
    status = stubs_process_vm_access(ProcessHandle, pid, CHILD_VM_ACCESS_WRITE | CHILD_VM_ACCESS_OP);
    if (status != STATUS_SUCCESS) return status;

    while (total < NumberOfBytesToWrite)
    {
        ULONG_PTR remaining = NumberOfBytesToWrite - total;
        ULONG_PTR chunk = (remaining > 4096u) ? 4096u : remaining;
        int written = myos_dbg_write_mem(pid,
                                         (uint64_t)(uintptr_t)BaseAddress + total,
                                         (const unsigned char *)Buffer + total,
                                         (int)chunk);

        if (written <= 0) break;
        total += (ULONG_PTR)written;
        if ((ULONG_PTR)written < chunk) break;
    }

    if (NumberOfBytesWritten) *NumberOfBytesWritten = total;
    return (total == NumberOfBytesToWrite) ? STATUS_SUCCESS : STATUS_PARTIAL_COPY;
}

/* NtQueryDebugFilterState â€” return FALSE (no debug filter active) */
NTSTATUS __attribute__((stdcall)) NtQueryDebugFilterState(ULONG Component, ULONG Level) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryDebugFilterState"); DBG_ARG_UINT("Component", Component); DBG_SEP(); DBG_ARG_UINT("Level", Level); DBG_END_ARGS();
    (void)Component; (void)Level;
    return FALSE; /* NTSTATUS used as BOOLEAN here per NT convention */
}

/* NtDeviceIoControlFile â€” dispatch to console IOCTL handler if console handle */
extern int console_is_handle(void *h);

/* Forward declaration from ntdll_myos_console.c */
typedef struct _IO_STATUS_BLOCK_S {
    union { long Status; void *Pointer; };
    uintptr_t Information;
} IO_STATUS_BLOCK_S;

extern NTSTATUS console_ioctl(
    HANDLE FileHandle, IO_STATUS_BLOCK_S *IoStatusBlock, ULONG IoControlCode,
    PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength);

extern int ntdll_get_named_pipe_completion(HANDLE handle, HANDLE *port, ULONG_PTR *key);
extern void ntdll_named_pipe_post_completion(HANDLE handle, PVOID apc_ctx, NTSTATUS status, ULONG_PTR information);

typedef struct {
    HANDLE handle;
    int endpoint;
    HANDLE event;
    void *apc;
    PVOID apc_ctx;
    void *iosb;
    HANDLE port;                 /* the completion port the handle was bound to when the listen was issued */
    ULONG_PTR key;
    int origin_tid;
    volatile NTSTATUS cancel;    /* CancelIo / CancelIoEx / the close of the handle asked for it: what to say then */
} npipe_listen_ctx_t;

/* Pending overlapped ConnectNamedPipe requests, so CancelIo / CancelIoEx can end them: each waits in
 * the kernel on a helper thread.  Until 2026-12-01 a cancel did not reach them at all: .NET's
 * NamedPipeServerStream.WaitForConnectionAsync(token) never finished after its token was cancelled
 * (Visual Studio's ServiceHub: "NamedPipeServer.serverTask timed out to finish in 2000 ms" for every
 * pipe server it disposed - its identity service ran into its timeouts and devenv gave up its start). */
static npipe_listen_ctx_t *npipe_listens_first[64], **npipe_listens = npipe_listens_first;      /* grows */
static int npipe_listens_max = 64;
#define NPIPE_LISTEN_MAX npipe_listens_max
static volatile LONG npipe_listens_lock;
static void npipe_listens_acquire(void) { while (__sync_val_compare_and_swap(&npipe_listens_lock, 0, 1) != 0) myos_task_yield(); }
static void npipe_listens_release(void) { npipe_listens_lock = 0; }
static int npipe_listens_add(npipe_listen_ctx_t *c)
{
    int i, ok = 1;
    npipe_listens_acquire();
    for (i = 0; i < NPIPE_LISTEN_MAX && npipe_listens[i]; i++) ;
    if (i == NPIPE_LISTEN_MAX) {
        npipe_listen_ctx_t **more = (npipe_listen_ctx_t **)myos_alloc((size_t)i * 2 * sizeof(*more));
        if (more) {
            memset(more, 0, (size_t)i * 2 * sizeof(*more));
            memcpy(more, npipe_listens, (size_t)i * sizeof(*more));
            if (npipe_listens != npipe_listens_first) myos_free(npipe_listens);
            npipe_listens = more;
            npipe_listens_max = i * 2;
        } else ok = 0;
    }
    if (ok) npipe_listens[i] = c;
    npipe_listens_release();
    return ok;
}
static void npipe_listens_remove(npipe_listen_ctx_t *c)
{
    npipe_listens_acquire();
    for (int i = 0; i < NPIPE_LISTEN_MAX; i++) if (npipe_listens[i] == c) { npipe_listens[i] = NULL; break; }
    npipe_listens_release();
}

/* tid: only requests of that thread (NtCancelIoFile), 0 = any; iosb: only that request, NULL = all; why: the status they end with.
 * Returns the number of requests ended; they are complete (status block, event, APC, port packet) when this returns, or at most
 * 300 ms later. */
int ntdll_named_pipe_listen_end(HANDLE handle, int tid, void *iosb, NTSTATUS why)
{
    extern int myos_npipe_listen_abort(int npipe_id);
    extern uint64_t myos_timer_get_monotonic_us(void);
    npipe_listen_ctx_t *hit[16];
    int eps[16], n = 0;
    uint64_t t0;

    npipe_listens_acquire();
    for (int i = 0; i < NPIPE_LISTEN_MAX && n < 16; i++) {
        npipe_listen_ctx_t *c = npipe_listens[i];
        if (!c || c->handle != handle) continue;
        if (tid && c->origin_tid != tid) continue;
        if (iosb && (void *)((uintptr_t)c->iosb & ~(uintptr_t)1) != iosb) continue;
        c->cancel = why;
        hit[n] = c;
        eps[n++] = c->endpoint;
    }
    npipe_listens_release();
    if (!n) return 0;
    for (int k = 0; k < n; k++) myos_npipe_listen_abort(eps[k]);
    t0 = myos_timer_get_monotonic_us();
    for (;;) {                      /* the helper thread completes the request and leaves the list */
        int left = 0;
        npipe_listens_acquire();
        for (int i = 0; i < NPIPE_LISTEN_MAX; i++)
            for (int k = 0; k < n; k++) if (npipe_listens[i] && npipe_listens[i] == hit[k]) left++;
        npipe_listens_release();
        if (!left || myos_timer_get_monotonic_us() - t0 > 300000) break;
        if (myos_timer_get_monotonic_us() - t0 < 2000) myos_task_yield();       /* it is awake already and has next to nothing to do */
        else myos_sleep(1);
    }
    return n;
}
int ntdll_named_pipe_listen_cancel(HANDLE handle, int tid, void *iosb) { return ntdll_named_pipe_listen_end(handle, tid, iosb, STATUS_CANCELLED); }

static NTSTATUS device_ioctl_complete(HANDLE Event, void *ApcRoutine, PVOID ApcContext,
                                      void *IoStatusBlock, NTSTATUS status, ULONG_PTR information);

/* ConnectNamedPipe with an event / APC / completion port: wait for the client
 * on a helper thread and complete like the kernel would. */
/* WoW64: wow64.dll passes a temporary 64-bit status block whose Pointer field names the
 * 32-bit caller's block; an asynchronous completion must write that one, in the 32-bit
 * layout (cf. myos_iosb_async_ptr in ntdll_myos_helpers.h) */
static void *npipe_listen_async_iosb(void *io)
{
#if defined(MYOS_HAS_WOW64)
    extern int myos_wow64_is_process(void);
    if (io && myos_wow64_is_process())
    {
        uintptr_t io32 = *(uintptr_t *)io;
        if (io32 && !(io32 >> 32) && !(io32 & 3)) return (void *)(io32 | 1);
    }
#endif
    return io;
}

extern int ntdll_named_pipe_is_overlapped(HANDLE handle);
static void npipe_listen_thread(void *arg)
{
    extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
    npipe_listen_ctx_t *c = (npipe_listen_ctx_t *)arg;
    NTSTATUS st;
    for (;;) {
        int r;
        if (c->cancel) { st = c->cancel; break; }
        r = myos_npipe_listen(c->endpoint);
        if (r == -2) {              /* aborted: ours, or a mark left by an earlier request - listen again */
            if (c->cancel) { st = c->cancel; break; }
            continue;
        }
        st = (r >= 0) ? STATUS_SUCCESS : c->cancel ? c->cancel : STATUS_PIPE_DISCONNECTED;
        break;
    }
    { extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
      char info[96];
      _snprintf(info, sizeof(info) - 1, "ep=%d port=%p event=%p ctx=%p", c->endpoint, (void *)c->port, (void *)c->event, c->apc_ctx);
      info[sizeof(info) - 1] = 0;
      ntdll_npipe_name_trace("listen-done", info, (long)st); }
    if (!c->port && st == STATUS_SUCCESS && ntdll_get_named_pipe_completion(c->handle, &c->port, &c->key) != 0)
        c->port = 0;                /* (a port bound after the request was issued gets the packet too) */
    device_ioctl_complete(c->event, c->apc, c->apc_ctx, c->iosb, st, 0);
    if (!c->event) { extern void ntdll_named_pipe_signal(HANDLE handle, int endpoint, int on); ntdll_named_pipe_signal(c->handle, c->endpoint, 1); }
    /* the packet goes to the port the handle was bound to when ConnectNamedPipe was issued - also
     * after CloseHandle, like on Windows.  libuv closes a listening pipe (uv_close) and waits for the
     * aborted accept's packet; looked up by the closed handle it never came, the loop never ended and
     * a Node worker with a pipe server (node-pty's conout worker: VS Code's terminal) never exited */
    if (c->port && c->apc_ctx)
        NtSetIoCompletion(c->port, c->key, (ULONG_PTR)c->apc_ctx, st, 0);
    npipe_listens_remove(c);        /* after the completion: a cancel waits for this */
    myos_free(c);
    myos_thread_exit(0);
}

static NTSTATUS device_ioctl_complete(
    HANDLE Event, void *ApcRoutine, PVOID ApcContext, void *IoStatusBlock,
    NTSTATUS status, ULONG_PTR information)
{
    IO_STATUS_BLOCK_S *iosb = (IO_STATUS_BLOCK_S *)IoStatusBlock;

    if ((uintptr_t)IoStatusBlock & 1) {
        /* the 32-bit block of a WoW64 caller (npipe_listen_async_iosb) */
        struct { NTSTATUS Status; unsigned int Information; } *io32 = (void *)((uintptr_t)IoStatusBlock & ~(uintptr_t)1);
        io32->Status = status;
        io32->Information = (unsigned int)information;
        IoStatusBlock = io32;
    } else if (iosb) {
        iosb->Status = status;
        iosb->Information = information;
    }
    if (Event) {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent(Event, NULL);
    }
    if (ApcRoutine) {
        extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
            HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
        NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, ApcRoutine,
                           ApcContext, IoStatusBlock, NULL);
    }
    return status;
}

extern NTSTATUS __attribute__((stdcall)) NtFsControlFile(
    HANDLE, HANDLE, void *, PVOID, void *, ULONG, PVOID, ULONG, PVOID, ULONG);
extern int ntdll_get_fd_from_handle(HANDLE);
extern int ntdll_get_dir_handle_path(HANDLE, char *, size_t);
extern int ntdll_get_file_handle_path(HANDLE, char *, size_t);

extern int ntdll_afd_is_handle(HANDLE);
extern NTSTATUS ntdll_afd_ioctl(HANDLE, HANDLE, void *, PVOID, void *, ULONG, PVOID, ULONG, PVOID, ULONG);
extern int ntdll_nsi_is_handle(HANDLE);
extern NTSTATUS ntdll_nsi_ioctl(HANDLE, HANDLE, void *, void *, ULONG, PVOID, ULONG, PVOID, ULONG, uintptr_t *);
extern int ntdll_nsi_cancel(HANDLE, void *);

static int is_socket_handle(HANDLE handle)
{
    intptr_t value = (intptr_t)handle;

    if (ntdll_afd_is_handle(handle)) return 1;
    if (value <= 0 || value > 0x7fffffff) return 0;
    if (myos_handle_get_type((int)value) != 0) return 0;
    return myos_net_getopt((int)value, MYOS_SOCKOPT_ERROR) >= 0;
}

static int is_cancelable_io_handle(HANDLE handle)
{
    int endpoint = -1;
    ULONG read_mode = 0, completion_mode = 0;
    char path_buf[4];

    if (console_is_handle(handle)) return 1;
    if (ntdll_nsi_is_handle(handle)) return 1;
    if (ntdll_get_named_pipe_handle_info(handle, &endpoint, &read_mode, &completion_mode) >= 0)
        return 1;
    if (ntdll_get_dir_handle_path(handle, path_buf, sizeof(path_buf)) >= 0) return 1;
    if (ntdll_get_fd_from_handle(handle) >= 0) return 1;
    if (is_socket_handle(handle)) return 1;
    return 0;
}

static NTSTATUS cancel_io_return(IO_STATUS_BLOCK_NPF *iosb, NTSTATUS status)
{
    if (iosb) {
        iosb->Status = status;
        iosb->Information = 0;
    }
    return status;
}

extern int ntdll_named_pipe_cancel_io(HANDLE handle, int tid, void *iosb);

/* every cancel on a named-pipe handle (capped): does Firefox's AudioIPC client cancel its
 * pending reads when it drops the connection, and do we find them? */
static void npcancel_trace(const char *what, HANDLE h, void *iosb, int n)
{
    static int logged;
    char line[200];
    if (logged++ >= 200) return;
    _snprintf(line, sizeof(line) - 1, "[NPCANCEL] pid %d tid %d %s h=%p iosb=%p -> %d pending marked\n",
              myos_get_pid(), (int)myos_thread_self(), what, h, iosb, n);
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}
NTSTATUS __attribute__((stdcall)) NtCancelIoFile(
    HANDLE FileHandle,
    IO_STATUS_BLOCK_NPF *IoStatusBlock)
{
    DBG_ENTER("NTDLL", "NtCancelIoFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_END_ARGS();

    if (!IoStatusBlock) return STATUS_ACCESS_VIOLATION;
    if (!is_cancelable_io_handle(FileHandle))
        return cancel_io_return(IoStatusBlock, STATUS_INVALID_HANDLE);
    if (ntdll_afd_is_handle(FileHandle)) {
        extern int ntdll_afd_cancel_io(HANDLE, void *);
        ntdll_afd_cancel_io(FileHandle, NULL);
        return cancel_io_return(IoStatusBlock, STATUS_SUCCESS);
    }
    if (ntdll_nsi_is_handle(FileHandle)) {
        ntdll_nsi_cancel(FileHandle, NULL);
        return cancel_io_return(IoStatusBlock, STATUS_SUCCESS);
    }
    if (nt_handle_to_myos_dir(FileHandle) >= 0) {           /* ReadDirectoryChangesW of this thread */
        ntdll_dir_notify_cancel_io(FileHandle, stubs_fast_tid(), NULL);
        return cancel_io_return(IoStatusBlock, STATUS_SUCCESS);
    }
    {
        int n = ntdll_named_pipe_cancel_io(FileHandle, myos_thread_self(), NULL);
        n += ntdll_named_pipe_listen_cancel(FileHandle, (int)myos_thread_self(), NULL);
        npcancel_trace("NtCancelIoFile", FileHandle, NULL, n);
    }
    return cancel_io_return(IoStatusBlock, STATUS_SUCCESS);
}

/* Windows' / Wine's order: the request to cancel comes second, the result block third
 * (kernelbase CancelIoEx: NtCancelIoFileEx(handle, overlapped, &io)).  Until 2026-11-23 the two
 * were swapped here: CancelIoEx(h, NULL) failed with STATUS_ACCESS_VIOLATION and
 * CancelIoEx(h, ovl) cancelled nothing and wrote STATUS_NOT_FOUND into the pending OVERLAPPED. */
NTSTATUS __attribute__((stdcall)) NtCancelIoFileEx(
    HANDLE FileHandle,
    IO_STATUS_BLOCK_NPF *IoRequestToCancel,
    IO_STATUS_BLOCK_NPF *IoStatusBlock)
{
    DBG_ENTER("NTDLL", "NtCancelIoFileEx");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("IoRequestToCancel", IoRequestToCancel);
    DBG_END_ARGS();

    if (!IoStatusBlock) return STATUS_ACCESS_VIOLATION;
    if (!is_cancelable_io_handle(FileHandle))
        return cancel_io_return(IoStatusBlock, STATUS_INVALID_HANDLE);
    if (ntdll_afd_is_handle(FileHandle)) {
        extern int ntdll_afd_cancel_io(HANDLE, void *);
        int n = ntdll_afd_cancel_io(FileHandle, IoRequestToCancel);
        return cancel_io_return(IoStatusBlock, n ? STATUS_SUCCESS : STATUS_NOT_FOUND);
    }
    if (ntdll_nsi_is_handle(FileHandle)) {
        int n = ntdll_nsi_cancel(FileHandle, IoRequestToCancel);
        return cancel_io_return(IoStatusBlock, (IoRequestToCancel && !n) ? STATUS_NOT_FOUND : STATUS_SUCCESS);
    }
    if (nt_handle_to_myos_dir(FileHandle) >= 0) {           /* ReadDirectoryChangesW: one request, or all */
        int n = ntdll_dir_notify_cancel_io(FileHandle, 0, IoRequestToCancel);
        return cancel_io_return(IoStatusBlock, n > 0 ? STATUS_SUCCESS : STATUS_NOT_FOUND);
    }
    if (IoRequestToCancel) {
        int n = ntdll_named_pipe_cancel_io(FileHandle, 0, IoRequestToCancel);
        n += ntdll_named_pipe_listen_cancel(FileHandle, 0, IoRequestToCancel);
        npcancel_trace("NtCancelIoFileEx", FileHandle, IoRequestToCancel, n);
        return cancel_io_return(IoStatusBlock, n ? STATUS_SUCCESS : STATUS_NOT_FOUND);
    }
    {
        int n = ntdll_named_pipe_cancel_io(FileHandle, 0, NULL);
        n += ntdll_named_pipe_listen_cancel(FileHandle, 0, NULL);
        npcancel_trace("NtCancelIoFileEx-all", FileHandle, NULL, n);
        return cancel_io_return(IoStatusBlock, n ? STATUS_SUCCESS : STATUS_NOT_FOUND);
    }
}

NTSTATUS __attribute__((stdcall)) NtCancelSynchronousIoFile(
    HANDLE ThreadHandle,
    IO_STATUS_BLOCK_NPF *IoRequestToCancel,       /* same order as NtCancelIoFileEx */
    IO_STATUS_BLOCK_NPF *IoStatusBlock)
{
    intptr_t value = (intptr_t)ThreadHandle;

    DBG_ENTER("NTDLL", "NtCancelSynchronousIoFile");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("IoRequestToCancel", IoRequestToCancel);
    DBG_END_ARGS();

    if (!IoStatusBlock) return STATUS_ACCESS_VIOLATION;
    {   /* a zero-byte read of the redirected stdin pipe waiting in that thread returns STATUS_CANCELLED
         * (libuv's uv_read_stop spins on CancelSynchronousIo until its reader thread leaves ReadFile;
         * the handle is a DuplicateHandle of GetCurrentThread()) */
        extern int ntdll_myos_resolve_thread_handle(HANDLE, int *);
        extern int console_std_pipe_cancel_thread(DWORD tid);
        int tid = 0;
        int ok = value == -2 || (value > 0 && myos_handle_get_type((int)value) == MYOS_HANDLE_TYPE_TASK);
        if ((value == -2 || value > 0) && ntdll_myos_resolve_thread_handle(ThreadHandle, &tid) && tid > 0) {
            ok = 1;
            console_std_pipe_cancel_thread((DWORD)tid);
        }
        if (!ok) return cancel_io_return(IoStatusBlock, STATUS_INVALID_HANDLE);
    }
    if (IoRequestToCancel)
        return cancel_io_return(IoStatusBlock, STATUS_NOT_FOUND);
    return cancel_io_return(IoStatusBlock, STATUS_SUCCESS);
}

static uint64_t stable_object_id_hash(const char *path, uint64_t seed)
{
    uint64_t hash = seed;

    if (!path) return 0;
    for (size_t i = 0; path[i]; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

static void fill_object_id_bytes(unsigned char out[16], const char *path)
{
    uint64_t lo = stable_object_id_hash(path, 1469598103934665603ULL);
    uint64_t hi = stable_object_id_hash(path, 1099511628211ULL ^ 0x9e3779b97f4a7c15ULL);

    if (!out) return;
    memcpy(out, &lo, sizeof(lo));
    memcpy(out + sizeof(lo), &hi, sizeof(hi));
}

NTSTATUS __attribute__((stdcall)) NtDeviceIoControlFile(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, PVOID ApcContext,
    void *IoStatusBlock, ULONG IoControlCode,
    PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDeviceIoControlFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("Event", Event);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_UINT("IoControlCode", IoControlCode);
    DBG_SEP(); DBG_ARG_HEX("InputBuffer", InputBuffer);
    DBG_SEP(); DBG_ARG_UINT("InputBufferLength", InputBufferLength);
    DBG_SEP(); DBG_ARG_HEX("OutputBuffer", OutputBuffer);
    DBG_SEP(); DBG_ARG_UINT("OutputBufferLength", OutputBufferLength);
    DBG_END_ARGS();
    {
        ULONG device_type = (IoControlCode >> 16) & 0xffff;

        if (nt_handle_to_myos_dir(FileHandle) >= 0) {       /* what programs ask folders / volumes */
            static int dir_ioctl_logged;
            if (dir_ioctl_logged < 30) {
                char line[160];
                dir_ioctl_logged++;
                _snprintf(line, sizeof(line) - 1, "[DIR-IOCTL] pid %d handle %p code 0x%x in %u out %u\n",
                          (int)myos_get_pid(), FileHandle, (unsigned)IoControlCode,
                          (unsigned)InputBufferLength, (unsigned)OutputBufferLength);
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }

        /* Console device IOCTLs */
        if (console_is_handle(FileHandle))
            return console_ioctl(FileHandle, (IO_STATUS_BLOCK_S *)IoStatusBlock,
                                  IoControlCode, InputBuffer, InputBufferLength,
                                  OutputBuffer, OutputBufferLength);

        /* \??\MountPointManager: FindFirstVolume & co (ntdll_myos_file.c "Volumes") */
        {
            extern int ntdll_is_mountmgr_handle(HANDLE handle);
            extern NTSTATUS ntdll_mountmgr_ioctl(ULONG code, const void *in, ULONG inlen,
                                                 void *out, ULONG outlen, ULONG_PTR *info);
            if (ntdll_is_mountmgr_handle(FileHandle)) {
                ULONG_PTR info = 0;
                NTSTATUS st = ntdll_mountmgr_ioctl(IoControlCode, InputBuffer, InputBufferLength,
                                                   OutputBuffer, OutputBufferLength, &info);
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, st, info);
            }
        }

        /* DeviceIoControl() reaches this path for pipe FSCTLs and future
         * file-system controls. Reuse NtFsControlFile so event/APC semantics
         * stay consistent. */
        if (device_type == FILE_DEVICE_NAMED_PIPE || device_type == FILE_DEVICE_FILE_SYSTEM)
            return NtFsControlFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                   IoControlCode, InputBuffer, InputBufferLength,
                                   OutputBuffer, OutputBufferLength);

        if (ntdll_afd_is_handle(FileHandle))
            return ntdll_afd_ioctl(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                   IoControlCode, InputBuffer, InputBufferLength,
                                   OutputBuffer, OutputBufferLength);

        {   /* a file on a kernel driver's device (ntdll_myos_device.c) */
            extern int ntdll_device_is_handle(HANDLE);
            extern NTSTATUS ntdll_device_io(HANDLE, int, ULONG, const void *, ULONG, void *, ULONG, ULONGLONG, uintptr_t *);
            if (ntdll_device_is_handle(FileHandle)) {
                uintptr_t dev_info = 0;
                NTSTATUS dev_st = ntdll_device_io(FileHandle, 6 /* IRP_CALL_IOCTL */, IoControlCode, InputBuffer,
                                                  InputBufferLength, OutputBuffer, OutputBufferLength, 0, &dev_info);
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, dev_st, dev_info);
            }
        }

        /* \Device\Nsi: iphlpapi's tables (ntdll_myos_nsi.c); a change notification stays pending */
        if (ntdll_nsi_is_handle(FileHandle)) {
            uintptr_t info = 0;
            NTSTATUS st = ntdll_nsi_ioctl(FileHandle, Event, ApcContext, IoStatusBlock, IoControlCode,
                                          InputBuffer, InputBufferLength, OutputBuffer, OutputBufferLength, &info);
            if (st == STATUS_PENDING) return st;
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, st, info);
        }

        if (is_socket_handle(FileHandle))
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                         STATUS_INVALID_DEVICE_REQUEST, 0);

        /* IOCTL_STORAGE_QUERY_PROPERTY on a volume, folder or file handle: what kind of drive the
         * file lives on.  Programs choose their file I/O by it (sector sizes for unbuffered I/O, seek
         * penalty, TRIM); Office asks the volume device before it reads a document out of its cache.
         * Answered: the device descriptor (bus type, removable), access alignment, seek penalty and
         * TRIM.  A buffer of 8 bytes gets the header with the full size, like on Windows. */
        if (IoControlCode == 0x2d1400 &&
            (nt_handle_to_myos_dir(FileHandle) >= 0 || ntdll_get_fd_from_handle(FileHandle) >= 0))
        {
            const ULONG *query = (const ULONG *)InputBuffer;       /* PropertyId, QueryType */
            ULONG *out = (ULONG *)OutputBuffer;
            unsigned char full[40];
            ULONG size = 0, give;
            char path[512];
            int removable = 0;
            myos_volume_info_t vi;

            if (!query || InputBufferLength < 8)
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                             STATUS_INVALID_PARAMETER, 0);
            path[0] = 0;
            if (ntdll_get_dir_handle_path(FileHandle, path, sizeof(path)) < 0)
                (void)ntdll_get_file_handle_path(FileHandle, path, sizeof(path));
            if (path[0] && path[1] == ':' && myos_volume_info(path[0], &vi) == 0)
                removable = (vi.flags & MYOS_VOL_REMOVABLE) != 0;
            memset(full, 0, sizeof(full));
            switch (query[0])
            {
            case 0:                                  /* StorageDeviceProperty: STORAGE_DEVICE_DESCRIPTOR */
                size = 40;
                full[10] = (unsigned char)removable;           /* RemovableMedia */
                full[11] = 1;                                  /* CommandQueueing */
                ((ULONG *)full)[7] = removable ? 7 : 17;       /* BusType: USB / NVMe */
                break;
            case 6:                                  /* StorageAccessAlignmentProperty */
                size = 28;
                ((ULONG *)full)[4] = 512;                      /* BytesPerLogicalSector */
                ((ULONG *)full)[5] = 4096;                     /* BytesPerPhysicalSector */
                break;
            case 7:                                  /* StorageDeviceSeekPenaltyProperty: none */
            case 8:                                  /* StorageDeviceTrimProperty: not enabled */
                size = 12;
                break;
            default:
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                             STATUS_INVALID_DEVICE_REQUEST, 0);
            }
            if (query[1] == 1)                       /* PropertyExistsQuery */
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, STATUS_SUCCESS, 0);
            ((ULONG *)full)[0] = size;               /* Version */
            ((ULONG *)full)[1] = size;               /* Size */
            if (!out || OutputBufferLength < 8)
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                             STATUS_INFO_LENGTH_MISMATCH, 0);
            give = OutputBufferLength < size ? OutputBufferLength : size;
            memcpy(out, full, give);
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, STATUS_SUCCESS, give);
        }

        /* what programs ask a drive ("\\\\.\\X:", also through a folder or file on it): is there a medium, can it be written, which device
         * is it; and "let the medium go" */
        if (nt_handle_to_myos_dir(FileHandle) >= 0 || ntdll_get_fd_from_handle(FileHandle) >= 0)
        {
            char path[512];
            myos_volume_info_t vi;
            int there;

            path[0] = 0;
            if (ntdll_get_dir_handle_path(FileHandle, path, sizeof(path)) < 0)
                (void)ntdll_get_file_handle_path(FileHandle, path, sizeof(path));
            there = path[0] && path[1] == ':' && myos_volume_info(path[0], &vi) == 0;
            switch (IoControlCode)
            {
            case 0x2d4800:                           /* IOCTL_STORAGE_CHECK_VERIFY */
            case 0x2d0800:                           /* IOCTL_STORAGE_CHECK_VERIFY2 */
            case 0x24800:                            /* IOCTL_CDROM_CHECK_VERIFY */
            case 0x74800:                            /* IOCTL_DISK_CHECK_VERIFY */
            case 0x2d4804:                           /* IOCTL_STORAGE_MEDIA_REMOVAL: nothing is locked in */
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, there ? STATUS_SUCCESS : 0xC0000013 /* STATUS_NO_MEDIA_IN_DEVICE */, 0);
            case 0x70024:                            /* IOCTL_DISK_IS_WRITABLE */
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                             !there ? 0xC0000013 : (vi.flags & MYOS_VOL_READONLY) ? 0xC00000A2 /* STATUS_MEDIA_WRITE_PROTECTED */ : STATUS_SUCCESS, 0);
            case 0x2d1080:                           /* IOCTL_STORAGE_GET_DEVICE_NUMBER: kind, number, partition */
                if (there && OutputBuffer && OutputBufferLength >= 12)
                {
                    uint8_t drive = 0; uint32_t mb; char model[41];

                    myos_get_volume_info(path[0], &drive, &mb, model);
                    ((ULONG *)OutputBuffer)[0] = (vi.flags & MYOS_VOL_CDROM) ? 2 : 7;
                    ((ULONG *)OutputBuffer)[1] = drive;
                    ((ULONG *)OutputBuffer)[2] = (vi.flags & MYOS_VOL_CDROM) ? ~0u : 1;
                    return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, STATUS_SUCCESS, 12);
                }
                break;
            case 0x2d4808:                           /* IOCTL_STORAGE_EJECT_MEDIA */
            case 0x24808:                            /* IOCTL_CDROM_EJECT_MEDIA */
                if (there && (vi.flags & MYOS_VOL_REMOVABLE))
                    return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, myos_unmount(path[0]) == 0 ? STATUS_SUCCESS : STATUS_ACCESS_DENIED, 0);
                break;
            }
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                         STATUS_INVALID_DEVICE_REQUEST, 0);
        }

        return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                     STATUS_INVALID_HANDLE, 0);
    }
}

/* NtFsControlFile â€” not supported */
static NTSTATUS NtFsControlFile_impl(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, PVOID ApcContext,
    void *IoStatusBlock, ULONG FsControlCode,
    PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength);
NTSTATUS __attribute__((stdcall)) NtFsControlFile(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, PVOID ApcContext,
    void *IoStatusBlock, ULONG FsControlCode,
    PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength)
{
    NTSTATUS st = NtFsControlFile_impl(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, FsControlCode, InputBuffer, InputBufferLength, OutputBuffer, OutputBufferLength);
    if (ntdll_dir_trace_on()) {
        char d[120];
        snprintf(d, sizeof(d), "code 0x%lx in %lu (0x%lx) out %lu -> 0x%lx", (unsigned long)FsControlCode, (unsigned long)InputBufferLength,
                 InputBuffer && InputBufferLength >= 4 ? *(unsigned long *)InputBuffer & 0xFFFFFFFFul : 0ul, (unsigned long)OutputBufferLength, (unsigned long)st);
        ntdll_dir_trace("control", FileHandle, NULL, d);
    }
    return st;
}
static NTSTATUS NtFsControlFile_impl(
    HANDLE FileHandle, HANDLE Event, void *ApcRoutine, PVOID ApcContext,
    void *IoStatusBlock, ULONG FsControlCode,
    PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtFsControlFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("Event", Event);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_UINT("FsControlCode", FsControlCode);
    DBG_SEP(); DBG_ARG_HEX("InputBuffer", InputBuffer);
    DBG_SEP(); DBG_ARG_UINT("InputBufferLength", InputBufferLength);
    DBG_SEP(); DBG_ARG_HEX("OutputBuffer", OutputBuffer);
    DBG_SEP(); DBG_ARG_UINT("OutputBufferLength", OutputBufferLength);
    DBG_END_ARGS();
    {
        int endpoint = -1;
        int dir_id = nt_handle_to_myos_dir(FileHandle);
        ULONG read_mode = 0, completion_mode = 0;
        myos_npipe_info_t info;
        IO_STATUS_BLOCK_NPF *iosb = (IO_STATUS_BLOCK_NPF *)IoStatusBlock;
        NTSTATUS status = STATUS_NOT_SUPPORTED;
        ULONG_PTR information = 0;

        {   /* a redirected std pipe: FSCTL_PIPE_PEEK on stdin (PeekNamedPipe: libuv, Cygwin's select) */
            extern int console_is_std_pipe(void *h);
            extern NTSTATUS console_std_pipe_fsctl(void *h, void *io, ULONG code, PVOID out, ULONG outlen);
            if (console_is_std_pipe(FileHandle))
                return console_std_pipe_fsctl(FileHandle, IoStatusBlock, FsControlCode, OutputBuffer, OutputBufferLength);
        }

        if (ntdll_is_pipe_device_handle(FileHandle)) {
            if (FsControlCode != FSCTL_PIPE_WAIT)
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                             STATUS_INVALID_DEVICE_REQUEST, 0);

            {
                char wait_name[256];

                status = extract_pipe_wait_name((const FILE_PIPE_WAIT_FOR_BUFFER_NPF *)InputBuffer,
                                                InputBufferLength, wait_name, sizeof(wait_name));
                if (status == STATUS_SUCCESS) {
                    /* WaitNamedPipe: until an instance of that name can take a client.  The answer was
                     * always "no such pipe", so rpcrt4's "is the server listening?" (ncalrpc) said no for
                     * every server - Office's Click-to-Run setup gave up on its own service. */
                    const FILE_PIPE_WAIT_FOR_BUFFER_NPF *w = (const FILE_PIPE_WAIT_FOR_BUFFER_NPF *)InputBuffer;
                    extern int myos_npipe_wait(const char *name);
                    long long ms = 50;                       /* the pipe's default timeout */
                    if (w->TimeoutSpecified) {
                        long long t = *(const long long *)&w->Timeout;
                        ms = t == (long long)0x8000000000000000ULL ? 0x7FFFFFFF : (t < 0 ? -t : t) / 10000;
                    }
                    for (;;) {
                        int r = myos_npipe_wait(wait_name);
                        { extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
                          static volatile LONG wait_lines;
                          if (r != 0 || __sync_add_and_fetch(&wait_lines, 1) <= 40) ntdll_npipe_name_trace("wait", wait_name, r); }
                        if (r > 0) { status = STATUS_SUCCESS; break; }
                        if (r < 0) { status = STATUS_OBJECT_NAME_NOT_FOUND; break; }
                        if (ms <= 0) { status = (NTSTATUS)0xC00000B5L; break; }   /* STATUS_IO_TIMEOUT */
                        myos_sleep(1);                       /* one 10-ms tick */
                        ms -= 10;
                    }
                }
            }
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                         status, 0);
        }

        { extern void ntdll_npipe_call_trace(const char *call, HANDLE handle, unsigned long arg, NTSTATUS st); ntdll_npipe_call_trace("NtFsControlFile", FileHandle, (unsigned long)FsControlCode, 0); }
        if (ntdll_get_named_pipe_handle_info(FileHandle, &endpoint, &read_mode, &completion_mode) < 0) {
            if (FsControlCode == FSCTL_GET_OBJECT_ID) {
                char path[512];

                if ((dir_id >= 0 && ntdll_get_dir_handle_path(FileHandle, path, sizeof(path)) == 0) ||
                    ntdll_get_file_handle_path(FileHandle, path, sizeof(path)) == 0)
                {
                    FILE_OBJECTID_BUFFER_NPF *objid = (FILE_OBJECTID_BUFFER_NPF *)OutputBuffer;

                    if (!objid || OutputBufferLength < sizeof(*objid))
                        return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                                     STATUS_INFO_LENGTH_MISMATCH, 0);

                    memset(objid, 0, sizeof(*objid));
                    fill_object_id_bytes(objid->ObjectId, path);
                    return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                                 STATUS_SUCCESS, sizeof(*objid));
                }
            }

            if ((FsControlCode == 0x000900A4 || FsControlCode == 0x000900A8 || FsControlCode == 0x000900AC) &&
                (dir_id >= 0 || ntdll_get_fd_from_handle(FileHandle) >= 0)) {
                /* reparse points: symbolic links and junctions (NTFS).  A volume without them
                 * (FAT32, exFAT): the empty file or folder CreateSymbolicLinkW made for the link
                 * goes away with its handle (ntdll_myos_file.c) */
                extern NTSTATUS ntdll_file_reparse_fsctl(HANDLE h, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, ULONG_PTR *info);
                extern int ntdll_file_reparse_set_failed(HANDLE h);
                ULONG_PTR rinfo = 0;
                NTSTATUS rst = ntdll_file_reparse_fsctl(FileHandle, FsControlCode, InputBuffer, InputBufferLength,
                                                        OutputBuffer, OutputBufferLength, &rinfo);
                if (rst == STATUS_INVALID_DEVICE_REQUEST && FsControlCode == 0x000900A4) ntdll_file_reparse_set_failed(FileHandle);
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, rst, rinfo);
            }
            if ((FsControlCode == 0x000900C4 || FsControlCode == 0x000980C8 || FsControlCode == 0x000940CF) && (dir_id >= 0 || ntdll_get_fd_from_handle(FileHandle) >= 0)) {
                extern NTSTATUS ntdll_file_sparse_fsctl(HANDLE h, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, ULONG_PTR *info);      /* files with holes */
                ULONG_PTR hinfo = 0;
                NTSTATUS hst = ntdll_file_sparse_fsctl(FileHandle, FsControlCode, InputBuffer, InputBufferLength, OutputBuffer, OutputBufferLength, &hinfo);
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, hst, hinfo);
            }
            if (FsControlCode == 0x000900EB /* FSCTL_READ_FILE_USN_DATA */ && (dir_id >= 0 || ntdll_get_fd_from_handle(FileHandle) >= 0)) {
                extern NTSTATUS ntdll_file_usn_data(HANDLE h, void *out, ULONG cap, ULONG_PTR *info);
                ULONG_PTR uinfo = 0;
                NTSTATUS ust = ntdll_file_usn_data(FileHandle, OutputBuffer, OutputBufferLength, &uinfo);
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, ust, uinfo);
            }
            if (dir_id >= 0 || ntdll_get_fd_from_handle(FileHandle) >= 0 || is_socket_handle(FileHandle))
                return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                             STATUS_INVALID_DEVICE_REQUEST, 0);
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                         STATUS_INVALID_HANDLE, 0);
        }

        if (myos_npipe_query(endpoint, &info) < 0)
            return device_ioctl_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                         STATUS_PIPE_DISCONNECTED, 0);

        switch (FsControlCode) {
        case FSCTL_PIPE_LISTEN:
            { extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
              char linfo[96];
              _snprintf(linfo, sizeof(linfo) - 1, "ep=%d end=%d state=%d event=%p apc=%p bound=%d", endpoint, (int)info.pipe_end,
                        (int)info.state, (void *)Event, (void *)ApcRoutine, ntdll_get_named_pipe_completion(FileHandle, NULL, NULL) == 0);
              linfo[sizeof(linfo) - 1] = 0;
              ntdll_npipe_name_trace("listen", linfo, 0); }
            if (info.pipe_end != FILE_PIPE_SERVER_END) {
                status = STATUS_ILLEGAL_FUNCTION;
                break;
            }
            if (info.state == FILE_PIPE_CONNECTED_STATE) {
                status = STATUS_PIPE_CONNECTED;
                break;
            }
            if (info.state == FILE_PIPE_CLOSING_STATE) {
                status = STATUS_PIPE_CLOSING;
                break;
            }
            /* An OVERLAPPED without an event (ApcContext = its address, there is none without one) does not wait either when
             * the handle is an overlapped one: Mozilla's crash helper listens that way and binds its port afterwards - the
             * main thread of Thunderbird stood here for ever */
            if (Event || ApcRoutine || ntdll_get_named_pipe_completion(FileHandle, NULL, NULL) == 0 ||
                (ApcContext && ntdll_named_pipe_is_overlapped(FileHandle))) {
                npipe_listen_ctx_t *c = (npipe_listen_ctx_t *)myos_alloc(sizeof(*c));
                if (!c) { status = STATUS_NO_MEMORY; break; }
                c->handle = FileHandle;
                c->endpoint = endpoint;
                c->event = Event;
                c->apc = (void *)ApcRoutine;
                c->apc_ctx = ApcContext;
                c->port = 0;
                c->key = 0;
                c->cancel = 0;
                c->origin_tid = (int)myos_thread_self();
                if (ntdll_get_named_pipe_completion(FileHandle, &c->port, &c->key) != 0) {
                    c->port = 0;
                    c->key = 0;
                }
                {   /* from now on a client can come, not only when the helper thread runs */
                    int now = myos_npipe_begin_listen(endpoint);
                    if (now) {
                        myos_free(c);
                        status = now == 1 ? STATUS_PIPE_CONNECTED : now == 2 ? STATUS_PIPE_CLOSING : STATUS_PIPE_DISCONNECTED;
                        break;
                    }
                }
                /* WoW64: the completion goes to the 32-bit caller's own block (bit 0 marks it) */
                c->iosb = npipe_listen_async_iosb(IoStatusBlock);
                if (IoStatusBlock && !((uintptr_t)c->iosb & 1)) ((IO_STATUS_BLOCK_S *)IoStatusBlock)->Status = STATUS_PENDING;
                /* NT clears the caller's event when the request is issued: rpcrt4 reuses one
                 * event per connection and took a stale signal for "client connected" */
                if (Event) {
                    extern NTSTATUS __stdcall NtResetEvent(HANDLE, PVOID);
                    NtResetEvent(Event, NULL);
                }
                { extern void ntdll_named_pipe_signal(HANDLE handle, int endpoint, int on); ntdll_named_pipe_signal(FileHandle, endpoint, 0); }
                if (!npipe_listens_add(c)) { myos_free(c); status = STATUS_NO_MEMORY; break; }
                if (myos_thread_create(npipe_listen_thread, c, 64 * 1024) < 0) {
                    npipe_listens_remove(c);
                    myos_free(c);
                    status = STATUS_UNSUCCESSFUL;
                    break;
                }
                return STATUS_PENDING;
            }
            status = (myos_npipe_listen(endpoint) >= 0) ? STATUS_SUCCESS : STATUS_PIPE_DISCONNECTED;
            break;

        case CTL_CODE(FILE_DEVICE_NAMED_PIPE, 12, METHOD_BUFFERED, FILE_ANY_ACCESS): {  /* FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE */
            /* GetNamedPipeClientProcessId / GetNamedPipeServerProcessId (kernel32 asks for the
             * attribute by name, with its terminating NUL).  A server checks who connected with it:
             * Chromium's mojo broker refuses a named-pipe invitation when the call fails - a WebView2
             * host never got its browser. */
            extern int myos_npipe_peer_pid(int npipe_id, int which);
            const char *attr = (const char *)InputBuffer;
            int which, pid;

            if (attr && InputBufferLength == sizeof("ClientProcessId") && !memcmp(attr, "ClientProcessId", InputBufferLength)) which = 0;
            else if (attr && InputBufferLength == sizeof("ServerProcessId") && !memcmp(attr, "ServerProcessId", InputBufferLength)) which = 1;
            else { status = STATUS_ILLEGAL_FUNCTION; break; }
            if (!OutputBuffer || OutputBufferLength < sizeof(ULONG)) { status = STATUS_INFO_LENGTH_MISMATCH; break; }
            pid = myos_npipe_peer_pid(endpoint, which);
            if (pid <= 0) { status = STATUS_PIPE_DISCONNECTED; break; }
            *(ULONG *)OutputBuffer = (ULONG)pid;
            information = sizeof(ULONG);
            status = STATUS_SUCCESS;
            break;
        }

        case CTL_CODE(FILE_DEVICE_NAMED_PIPE, 7, METHOD_BUFFERED, FILE_ANY_ACCESS): {   /* FSCTL_PIPE_IMPERSONATE */
            /* ImpersonateNamedPipeClient: the calling thread takes on the token of the process at the
             * other end.  RPC servers (RpcImpersonateClient on ncalrpc) check their caller that way -
             * Office's Click-to-Run service answered every request with E_ACCESSDENIED without it. */
            extern int myos_npipe_client_pid(int npipe_id);
            int cpid, tok, imp;
            if (info.pipe_end != FILE_PIPE_SERVER_END) { status = STATUS_ILLEGAL_FUNCTION; break; }
            cpid = myos_npipe_client_pid(endpoint);
            if (cpid <= 0) { status = STATUS_PIPE_DISCONNECTED; break; }
            tok = myos_token_open_process((uint32_t)cpid);
            if (tok < 0) { status = STATUS_ACCESS_DENIED; break; }
            imp = myos_token_duplicate(tok, 0, 2, 2);        /* an impersonation token, level Impersonation */
            myos_token_close(tok);
            if (imp < 0) { status = STATUS_ACCESS_DENIED; break; }
            status = myos_token_impersonate_thread((uint32_t)handle_to_tid((HANDLE)(intptr_t)-2), imp, 2) < 0
                     ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
            myos_token_close(imp);
            break;
        }

        case FSCTL_PIPE_DISCONNECT:
            if (info.pipe_end != FILE_PIPE_SERVER_END) {
                status = STATUS_PIPE_DISCONNECTED;
                break;
            }
            {   /* a read, a write or a wait for a client on its way on this end is over when the call returns (build/apptest/apps/pipewait.c, pipedisc.c) */
                extern int ntdll_named_pipe_end_io(HANDLE handle, NTSTATUS why);
                ntdll_named_pipe_end_io(FileHandle, STATUS_PIPE_DISCONNECTED);
                ntdll_named_pipe_listen_end(FileHandle, 0, NULL, STATUS_PIPE_DISCONNECTED);
            }
            status = (myos_npipe_disconnect(endpoint) >= 0) ? STATUS_SUCCESS
                                                            : STATUS_PIPE_DISCONNECTED;
            break;

        case FSCTL_PIPE_PEEK: {
            FILE_PIPE_PEEK_BUFFER_NPF *peek = (FILE_PIPE_PEEK_BUFFER_NPF *)OutputBuffer;
            ULONG header = offsetof(FILE_PIPE_PEEK_BUFFER_NPF, Data);
            int bytes_available = 0, bytes_left = 0, copied = 0;
            ULONG data_capacity = 0;

            /* only an end that may read can look into the pipe: git's poll() takes the refusal as "this is
             * a write end" and asks how much fits (git commit waited for ever in a big repository) */
            if (!ntdll_named_pipe_may(FileHandle, 1 /* FILE_READ_DATA */)) { status = STATUS_ACCESS_DENIED; break; }
            if (!peek || OutputBufferLength < header) {
                status = STATUS_INFO_LENGTH_MISMATCH;
                break;
            }

            if (info.state == FILE_PIPE_DISCONNECTED_STATE) {
                status = (info.pipe_end == FILE_PIPE_SERVER_END) ? STATUS_INVALID_PIPE_STATE
                                                                 : STATUS_PIPE_DISCONNECTED;
                break;
            }
            if (info.state == FILE_PIPE_LISTENING_STATE) {
                status = STATUS_INVALID_PIPE_STATE;
                break;
            }
            data_capacity = OutputBufferLength - header;
            copied = myos_npipe_peek(endpoint, peek->Data, (int)data_capacity,
                                     &bytes_available, &bytes_left);
            if (copied < 0) {
                status = (info.state == FILE_PIPE_CLOSING_STATE) ? STATUS_PIPE_BROKEN
                                                                 : STATUS_PIPE_DISCONNECTED;
                break;
            }

            /* the other side is gone: what it wrote can still be read, then the pipe is broken (both ends) */
            if (info.state == FILE_PIPE_CLOSING_STATE && !bytes_available) {
                status = STATUS_PIPE_BROKEN;
                break;
            }

            peek->NamedPipeState = info.state;
            peek->ReadDataAvailable = (ULONG)bytes_available;
            peek->NumberOfMessages = info.pipe_type && (bytes_available || (info.pipe_configuration & MYOS_NPIPE_CONFIG_EMPTY)) ? 1 : 0;
            peek->MessageLength = info.pipe_type ? (ULONG)(copied + bytes_left) : 0;     /* the first message; a pipe of bytes has none */
            information = header + (ULONG_PTR)copied;
            status = (copied < bytes_available) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
            break;
        }

        case FSCTL_PIPE_TRANSCEIVE: {
            int written, read;
            if (!ntdll_named_pipe_may(FileHandle, 1) || !ntdll_named_pipe_may(FileHandle, 2)) { status = STATUS_ACCESS_DENIED; break; }
            if (info.state == FILE_PIPE_DISCONNECTED_STATE) {
                status = STATUS_PIPE_DISCONNECTED;
                break;
            }
            if (info.state == FILE_PIPE_LISTENING_STATE) {
                status = STATUS_PIPE_LISTENING;
                break;
            }
            if (info.state == FILE_PIPE_CLOSING_STATE) {
                status = STATUS_PIPE_CLOSING;
                break;
            }

            if (!info.read_mode) { status = (NTSTATUS)0xC00000B4 /* STATUS_INVALID_READ_MODE: ERROR_BAD_PIPE */; break; }

            written = myos_npipe_write(endpoint, InputBuffer, (int)InputBufferLength);
            if (written < 0) {
                status = STATUS_PIPE_BROKEN;
                break;
            }

            read = 0;
            status = OutputBuffer ? ntdll_npipe_read(endpoint, OutputBuffer, OutputBufferLength, &read) : STATUS_SUCCESS;
            information = (ULONG_PTR)read;
            break;
        }

        default:
            status = STATUS_NOT_SUPPORTED;
            break;
        }

        if (iosb) {
            iosb->Status = status;
            iosb->Information = information;
        }
        if (Event && status != STATUS_PENDING) {
            extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
            NtSetEvent(Event, NULL);
        }
        if (ApcRoutine && status != STATUS_PENDING) {
            extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
                HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
            NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, ApcRoutine,
                               ApcContext, IoStatusBlock, NULL);
        }
        return status;
    }
}

typedef struct _GENERIC_MAPPING_NPF {
    ACCESS_MASK GenericRead;
    ACCESS_MASK GenericWrite;
    ACCESS_MASK GenericExecute;
    ACCESS_MASK GenericAll;
} GENERIC_MAPPING_NPF;

typedef struct _SECURITY_DESCRIPTOR_NPF {
    unsigned char Revision;
    unsigned char Sbz1;
    USHORT Control;
    PVOID Owner;
    PVOID Group;
    PVOID Sacl;
    PVOID Dacl;
} SECURITY_DESCRIPTOR_NPF;

typedef struct _ACL_NPF {
    unsigned char AclRevision;
    unsigned char Sbz1;
    USHORT AclSize;
    USHORT AceCount;
    USHORT Sbz2;
} ACL_NPF;

typedef struct _ACE_HEADER_NPF {
    unsigned char AceType;
    unsigned char AceFlags;
    USHORT AceSize;
} ACE_HEADER_NPF;

typedef struct _ACCESS_ACE_NPF {
    ACE_HEADER_NPF Header;
    ACCESS_MASK Mask;
    ULONG SidStart;
} ACCESS_ACE_NPF;

typedef struct _SID_NPF {
    unsigned char Revision;
    unsigned char SubAuthorityCount;
    unsigned char IdentifierAuthority[6];
    ULONG SubAuthority[1];
} SID_NPF;

#define ACCESS_ALLOWED_ACE_TYPE 0
#define ACCESS_DENIED_ACE_TYPE  1
#define SE_DACL_PRESENT         0x0004
#define SE_SELF_RELATIVE        0x8000
#define GENERIC_READ            0x80000000u
#define GENERIC_WRITE           0x40000000u
#define GENERIC_EXECUTE         0x20000000u
#define GENERIC_ALL             0x10000000u
#define ACCESS_SYSTEM_SECURITY  0x01000000u
#define MAXIMUM_ALLOWED         0x02000000u
#define STANDARD_RIGHTS_REQUIRED 0x000F0000u
#define SYNCHRONIZE             0x00100000u
#define WRITE_DAC               0x00040000u
#define WRITE_OWNER             0x00080000u

static void accesscheck_map_generic(ACCESS_MASK *mask, const GENERIC_MAPPING_NPF *mapping)
{
    if (!mask || !mapping) return;
    if (*mask & GENERIC_READ) *mask = (*mask & ~GENERIC_READ) | mapping->GenericRead;
    if (*mask & GENERIC_WRITE) *mask = (*mask & ~GENERIC_WRITE) | mapping->GenericWrite;
    if (*mask & GENERIC_EXECUTE) *mask = (*mask & ~GENERIC_EXECUTE) | mapping->GenericExecute;
    if (*mask & GENERIC_ALL) *mask = (*mask & ~GENERIC_ALL) | mapping->GenericAll;
}

typedef struct _SECURITY_DESCRIPTOR_RELATIVE_NPF {
    unsigned char Revision;
    unsigned char Sbz1;
    USHORT Control;
    ULONG Owner;
    ULONG Group;
    ULONG Sacl;
    ULONG Dacl;
} SECURITY_DESCRIPTOR_RELATIVE_NPF;

enum { SD_PART_OWNER, SD_PART_GROUP, SD_PART_SACL, SD_PART_DACL };

/* Owner / group / SACL / DACL of an absolute or a self-relative descriptor.  The self-relative
 * layout has 32-bit offsets right behind Control (offsets 4, 8, 12, 16), the absolute one pointers
 * from offset 8: reading the absolute layout from a self-relative descriptor took
 * (Sacl offset << 32 | Group offset) for the owner's offset and the next pair for the DACL - LibreOffice's
 * AccessCheck at start faulted on such an address (soffice.bin, c0000005 in NtAccessCheck). */
static const void *accesscheck_sd_part(const SECURITY_DESCRIPTOR_NPF *sd, int part)
{
    if (!sd) return NULL;
    if (sd->Control & SE_SELF_RELATIVE) {
        const SECURITY_DESCRIPTOR_RELATIVE_NPF *rel = (const SECURITY_DESCRIPTOR_RELATIVE_NPF *)sd;
        ULONG off = part == SD_PART_OWNER ? rel->Owner : part == SD_PART_GROUP ? rel->Group :
                    part == SD_PART_SACL ? rel->Sacl : rel->Dacl;
        return off ? (const char *)sd + off : NULL;
    }
    return part == SD_PART_OWNER ? sd->Owner : part == SD_PART_GROUP ? sd->Group :
           part == SD_PART_SACL ? sd->Sacl : sd->Dacl;
}

/* a SID the caller handed in, readable as a whole (NULL otherwise) */
static const SID_NPF *accesscheck_checked_sid(const void *p)
{
    const SID_NPF *sid = (const SID_NPF *)p;
    if (!sid || !stubs_user_range_mapped(sid, 8)) return NULL;
    if (!stubs_user_range_mapped(sid, 8 + 4u * sid->SubAuthorityCount)) return NULL;
    return sid;
}

static unsigned long long accesscheck_sid_authority(const SID_NPF *sid)
{
    unsigned long long authority = 0;
    if (!sid) return 0;
    for (int i = 0; i < 6; i++) authority = (authority << 8) | sid->IdentifierAuthority[i];
    return authority;
}

static int accesscheck_sid_to_myos_id(const SID_NPF *sid)
{
    unsigned long long authority;

    if (!sid || sid->Revision != 1) return -1;
    authority = accesscheck_sid_authority(sid);

    if (authority == 1 && sid->SubAuthorityCount == 1 && sid->SubAuthority[0] == 0)
        return MYOS_SID_EVERYONE;
    if (authority == 5 && sid->SubAuthorityCount == 1 && sid->SubAuthority[0] == 18)
        return MYOS_SID_SYSTEM;
    if (authority == 5 && sid->SubAuthorityCount == 2 &&
        sid->SubAuthority[0] == 32 && sid->SubAuthority[1] == 544)
        return MYOS_SID_ADMIN;
    if (authority == 5 && sid->SubAuthorityCount == 2 &&
        sid->SubAuthority[0] == 32 && sid->SubAuthority[1] == 545)
        return MYOS_SID_USERS;
    return -1;
}

static int accesscheck_decode_token_id(HANDLE token_handle)
{
    return stubs_token_handle_to_id(token_handle);
}

static int accesscheck_token_has_sid(int token_id, const SID_NPF *sid)
{
    int sid_id = accesscheck_sid_to_myos_id(sid);
    uint32_t user_sid = 0;
    uint32_t group_sids[8];
    int group_count;

    if (sid_id < 0) return 0;
    if (myos_token_get_user(token_id, &user_sid, sizeof(user_sid)) == 0 && user_sid == (uint32_t)sid_id)
        return 1;

    group_count = myos_token_get_groups(token_id, group_sids, sizeof(group_sids));
    if (group_count < 0) return 0;
    for (int i = 0; i < group_count; i++) {
        if (group_sids[i] == (uint32_t)sid_id) return 1;
    }
    return 0;
}

/* Copy absolute and relative descriptors into the same bounded, self-relative
 * representation that file and section access checks use in the kernel. */
static NTSTATUS accesscheck_kernel_rights(const SECURITY_DESCRIPTOR_NPF *sd, int token,
                                          const GENERIC_MAPPING_NPF *mapping, ACCESS_MASK mask,
                                          ACCESS_MASK *out)
{
    const void *parts[4];
    ULONG offsets[4] = {0}, lengths[4] = {0};
    ULONG size = sizeof(SECURITY_DESCRIPTOR_RELATIVE_NPF);
    for (int i = 0; i < 4; ++i) {
        parts[i] = accesscheck_sd_part(sd, i);
        if (!parts[i]) continue;
        if (i < 2) {
            const SID_NPF *sid = accesscheck_checked_sid(parts[i]);
            if (!sid) return STATUS_INVALID_SECURITY_DESCR;
            lengths[i] = 8 + 4u * sid->SubAuthorityCount;
        } else {
            const ACL_NPF *acl = parts[i];
            if (!stubs_user_range_mapped(acl, sizeof(*acl)) || acl->AclSize < sizeof(*acl))
                return STATUS_INVALID_SECURITY_DESCR;
            lengths[i] = acl->AclSize;
        }
        if (!stubs_user_range_mapped(parts[i], lengths[i])) return STATUS_INVALID_SECURITY_DESCR;
        offsets[i] = size;
        size += (lengths[i] + 3u) & ~3u;
    }
    SECURITY_DESCRIPTOR_RELATIVE_NPF *rel = myos_alloc(size);
    if (!rel) return STATUS_INSUFFICIENT_RESOURCES;
    rel->Revision = sd->Revision;
    rel->Sbz1 = 0;
    rel->Control = sd->Control | SE_SELF_RELATIVE;
    rel->Owner = offsets[0]; rel->Group = offsets[1];
    rel->Sacl = offsets[2]; rel->Dacl = offsets[3];
    for (int i = 0; i < 4; ++i)
        if (lengths[i]) memcpy((char *)rel + offsets[i], parts[i], lengths[i]);
    int64_t rights = myos_token_sd_rights(token, rel, size, mapping, mask);
    myos_free(rel);
    if (rights < 0) return STATUS_INVALID_SECURITY_DESCR;
    *out = (ACCESS_MASK)rights;
    return STATUS_SUCCESS;
}

/* NtAccessCheck â€” simplified SD/DACL evaluation for the current token model */
NTSTATUS __attribute__((stdcall)) NtAccessCheck(
    PVOID SecurityDescriptor, HANDLE ClientToken, ACCESS_MASK DesiredAccess,
    PVOID GenericMapping, PVOID PrivilegeSet, ULONG *PrivilegeSetLength,
    ACCESS_MASK *GrantedAccess, NTSTATUS *AccessStatus)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAccessCheck");
    DBG_ARG_HEX("SecurityDescriptor", SecurityDescriptor);
    DBG_SEP(); DBG_ARG_HEX("ClientToken", ClientToken);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("GenericMapping", GenericMapping);
    DBG_SEP(); DBG_ARG_HEX("PrivilegeSet", PrivilegeSet);
    DBG_SEP(); DBG_ARG_HEX("PrivilegeSetLength", PrivilegeSetLength);
    DBG_SEP(); DBG_ARG_HEX("GrantedAccess", GrantedAccess);
    DBG_SEP(); DBG_ARG_HEX("AccessStatus", AccessStatus);
    DBG_END_ARGS();

    const SECURITY_DESCRIPTOR_NPF *sd = (const SECURITY_DESCRIPTOR_NPF *)SecurityDescriptor;
    const GENERIC_MAPPING_NPF *mapping = (const GENERIC_MAPPING_NPF *)GenericMapping;
    STUBS_PRIVILEGE_SET *privs = (STUBS_PRIVILEGE_SET *)PrivilegeSet;
    const ACL_NPF *acl;
    ACCESS_MASK desired = DesiredAccess;
    ACCESS_MASK granted = 0;
    ACCESS_MASK denied = 0;
    ACCESS_MASK granted_out = 0;
    NTSTATUS access_status_out = STATUS_ACCESS_DENIED;
    ULONG privilege_buffer_size;
    ULONG privilege_count_out = 0;
    int token_id;
    int token_type = 0;
    int imp_level = 0;
    uint32_t enabled_privs = 0;
    STUBS_LUID_AND_ATTRIBUTES used_privilege;
    const SID_NPF *owner;
    const SID_NPF *group;
    size_t needed_privilege_size = sizeof(*privs);

    if (!GrantedAccess || !AccessStatus || !SecurityDescriptor || !GenericMapping)
        return STATUS_ACCESS_VIOLATION;
    if (!stubs_user_range_mapped(GrantedAccess, sizeof(*GrantedAccess)) ||
        !stubs_user_range_mapped(AccessStatus, sizeof(*AccessStatus)) ||
        !stubs_user_range_mapped(sd, sizeof(*sd)) ||
        !stubs_user_range_mapped(mapping, sizeof(*mapping)))
        return STATUS_ACCESS_VIOLATION;
    if ((PrivilegeSet && !PrivilegeSetLength) || (!PrivilegeSet && PrivilegeSetLength))
        return STATUS_INVALID_PARAMETER;
    if (PrivilegeSetLength && !stubs_user_range_mapped(PrivilegeSetLength, sizeof(*PrivilegeSetLength)))
        return STATUS_ACCESS_VIOLATION;

    privilege_buffer_size = PrivilegeSetLength ? *PrivilegeSetLength : 0;
    if (PrivilegeSet) {
        if (privilege_buffer_size >= needed_privilege_size &&
            !stubs_user_range_mapped(privs, needed_privilege_size))
            return STATUS_ACCESS_VIOLATION;
    }

    used_privilege.Luid.LowPart = 8;
    used_privilege.Luid.HighPart = 0;
    used_privilege.Attributes = STUBS_SE_PRIVILEGE_USED_FOR_ACCESS;

    accesscheck_map_generic(&desired, mapping);
    token_id = accesscheck_decode_token_id(ClientToken);
    if (token_id < 0) return STATUS_INVALID_HANDLE;
    if (myos_token_get_meta(token_id, &token_type, &imp_level) < 0)
        return STATUS_INVALID_HANDLE;
    if (token_type == 1) return STATUS_NO_IMPERSONATION_TOKEN;
    if (imp_level <= 0) return STATUS_BAD_IMPERSONATION_LEVEL;

    if (!stubs_user_range_mapped(sd, (sd->Control & SE_SELF_RELATIVE) ?
                                     sizeof(SECURITY_DESCRIPTOR_RELATIVE_NPF) : sizeof(*sd)))
        return STATUS_ACCESS_VIOLATION;
    owner = accesscheck_checked_sid(accesscheck_sd_part(sd, SD_PART_OWNER));
    group = accesscheck_checked_sid(accesscheck_sd_part(sd, SD_PART_GROUP));
    (void)group;

    if (desired & ACCESS_SYSTEM_SECURITY)
    {
        if (myos_token_get_privileges(token_id, NULL, &enabled_privs) < 0)
            return STATUS_INVALID_HANDLE;
        if (enabled_privs & MYOS_PRIV_SECURITY)
        {
            granted |= ACCESS_SYSTEM_SECURITY;
            privilege_count_out = 1;
            if (desired == granted)
            {
                granted_out = granted;
                access_status_out = STATUS_SUCCESS;
                goto done;
            }
        }
        else
        {
            access_status_out = STATUS_PRIVILEGE_NOT_HELD;
            goto done;
        }
    }

    if (myos_token_policy_sids(token_id, 2, NULL, 0) > 0 ||
        myos_token_policy_sids(token_id, 0, NULL, 0) > 0 || myos_token_integrity(token_id) < 0x2000 ||
        (sd->Control & 0x10)) {
        ACCESS_MASK required = desired & ~(MAXIMUM_ALLOWED | ACCESS_SYSTEM_SECURITY);
        ACCESS_MASK rights = 0;
        NTSTATUS rc = accesscheck_kernel_rights(sd, token_id, mapping,
                            required | ((desired & MAXIMUM_ALLOWED) ? mapping->GenericAll : 0), &rights);
        if (rc != STATUS_SUCCESS) return rc;
        granted_out = rights | granted;
        access_status_out = ((rights & required) == required &&
                             (!(desired & MAXIMUM_ALLOWED) || granted_out)) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
        if (access_status_out != STATUS_SUCCESS) granted_out = 0;
        goto done;
    }
    acl = (const ACL_NPF *)accesscheck_sd_part(sd, SD_PART_DACL);
    if (acl && (!stubs_user_range_mapped(acl, sizeof(*acl)) ||
                acl->AclSize < sizeof(*acl) || !stubs_user_range_mapped(acl, acl->AclSize)))
        return STATUS_INVALID_SECURITY_DESCR;

    if (!(sd->Control & SE_DACL_PRESENT) || !acl) {
        granted_out = (desired & MAXIMUM_ALLOWED) ? mapping->GenericAll : desired;
        access_status_out = STATUS_SUCCESS;
        goto done;
    }

    if (accesscheck_token_has_sid(token_id, owner))
        granted |= STANDARD_RIGHTS_REQUIRED | SYNCHRONIZE;

    {
        const unsigned char *ace = (const unsigned char *)(acl + 1);
        const unsigned char *acl_end = (const unsigned char *)acl + acl->AclSize;

        for (USHORT i = 0; i < acl->AceCount && ace + sizeof(ACE_HEADER_NPF) <= acl_end; i++) {
            const ACE_HEADER_NPF *hdr = (const ACE_HEADER_NPF *)ace;
            const ACCESS_ACE_NPF *access_ace = (const ACCESS_ACE_NPF *)ace;
            const SID_NPF *sid;
            ACCESS_MASK ace_mask;

            if (hdr->AceSize < sizeof(ACCESS_ACE_NPF) || ace + hdr->AceSize > acl_end) break;
            sid = (const SID_NPF *)&access_ace->SidStart;
            if (!accesscheck_token_has_sid(token_id, sid)) {
                ace += hdr->AceSize;
                continue;
            }

            ace_mask = access_ace->Mask;
            accesscheck_map_generic(&ace_mask, mapping);
            if (hdr->AceType == ACCESS_DENIED_ACE_TYPE) denied |= ace_mask;
            else if (hdr->AceType == ACCESS_ALLOWED_ACE_TYPE) granted |= ace_mask;

            ace += hdr->AceSize;
        }
    }

    granted &= ~denied;
    if (DesiredAccess & MAXIMUM_ALLOWED) {
        granted_out = granted;
        access_status_out = granted ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
        goto done;
    }

    granted_out = granted & desired;
    access_status_out = ((granted & desired) == desired) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;

done:
    if (PrivilegeSetLength) *PrivilegeSetLength = (ULONG)needed_privilege_size;
    if (PrivilegeSet) {
        if (privilege_buffer_size < needed_privilege_size) return STATUS_BUFFER_TOO_SMALL;
        memset(privs, 0, needed_privilege_size);
        privs->PrivilegeCount = privilege_count_out;
        if (privilege_count_out) privs->Privilege[0] = used_privilege;
    }
    *GrantedAccess = granted_out;
    *AccessStatus = access_status_out;
    return STATUS_SUCCESS;
}

/* NtPrivilegeCheck â€” report whether all required privileges are enabled */
NTSTATUS __attribute__((stdcall)) NtPrivilegeCheck(
    HANDLE ClientToken, PVOID RequiredPrivileges, BOOLEAN *Result)
{
    STUBS_PRIVILEGE_SET *required = (STUBS_PRIVILEGE_SET *)RequiredPrivileges;
    uint32_t enabled = 0;
    int token_id;
    int token_type = 0;
    int imp_level = 0;
    ULONG enabled_count = 0;
    size_t required_size;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtPrivilegeCheck");
    DBG_ARG_HEX("ClientToken", ClientToken);
    DBG_SEP(); DBG_ARG_HEX("RequiredPrivileges", RequiredPrivileges);
    DBG_SEP(); DBG_ARG_HEX("Result", Result);
    DBG_END_ARGS();
    if (!Result || !stubs_user_range_mapped(Result, sizeof(*Result)))
        return STATUS_ACCESS_VIOLATION;
    *Result = FALSE;

    if (!required || !stubs_user_range_mapped(required, offsetof(STUBS_PRIVILEGE_SET, Privilege)))
        return STATUS_ACCESS_VIOLATION;
    required_size = offsetof(STUBS_PRIVILEGE_SET, Privilege) +
                    (size_t)required->PrivilegeCount * sizeof(required->Privilege[0]);
    if (required_size < offsetof(STUBS_PRIVILEGE_SET, Privilege) ||
        !stubs_user_range_mapped(required, required_size))
        return STATUS_ACCESS_VIOLATION;

    token_id = stubs_token_handle_to_id(ClientToken);
    if (token_id < 0) return STATUS_INVALID_HANDLE;
    if (myos_token_get_meta(token_id, &token_type, &imp_level) < 0 ||
        myos_token_get_privileges(token_id, NULL, &enabled) < 0)
        return STATUS_INVALID_HANDLE;
    if (token_type != 1 && imp_level <= 0) return STATUS_BAD_IMPERSONATION_LEVEL;

    for (ULONG i = 0; i < required->PrivilegeCount; i++)
    {
        uint32_t mask = stubs_privilege_mask_from_luid(&required->Privilege[i].Luid);
        ULONG attrs = required->Privilege[i].Attributes & ~STUBS_SE_PRIVILEGE_USED_FOR_ACCESS;

        if (mask && (enabled & mask))
        {
            attrs |= STUBS_SE_PRIVILEGE_USED_FOR_ACCESS;
            enabled_count++;
        }
        required->Privilege[i].Attributes = attrs;
    }

    if (required->Control & STUBS_PRIVILEGE_SET_ALL_NECESSARY)
        *Result = (enabled_count == required->PrivilegeCount) ? TRUE : FALSE;
    else
        *Result = enabled_count ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

typedef enum _SYSTEM_POWER_STATE_NPF {
    PowerSystemUnspecified_NPF = 0,
    PowerSystemWorking_NPF = 1,
    PowerSystemSleeping1_NPF = 2,
    PowerSystemSleeping2_NPF = 3,
    PowerSystemSleeping3_NPF = 4,
    PowerSystemHibernate_NPF = 5,
    PowerSystemShutdown_NPF = 6,
    PowerSystemMaximum_NPF = 7
} SYSTEM_POWER_STATE_NPF;

typedef struct _BATTERY_REPORTING_SCALE_NPF {
    ULONG Granularity;
    ULONG Capacity;
} BATTERY_REPORTING_SCALE_NPF;

typedef struct _PROCESSOR_POWER_INFORMATION_NPF {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
} PROCESSOR_POWER_INFORMATION_NPF;

typedef struct _SYSTEM_BATTERY_STATE_NPF {
    BOOLEAN AcOnLine;
    BOOLEAN BatteryPresent;
    BOOLEAN Charging;
    BOOLEAN Discharging;
    BOOLEAN Spare1[3];
    UCHAR Tag;
    ULONG MaxCapacity;
    ULONG RemainingCapacity;
    ULONG Rate;
    ULONG EstimatedTime;
    ULONG DefaultAlert1;
    ULONG DefaultAlert2;
} SYSTEM_BATTERY_STATE_NPF;

typedef struct _SYSTEM_POWER_CAPABILITIES_NPF {
    BOOLEAN PowerButtonPresent;
    BOOLEAN SleepButtonPresent;
    BOOLEAN LidPresent;
    BOOLEAN SystemS1;
    BOOLEAN SystemS2;
    BOOLEAN SystemS3;
    BOOLEAN SystemS4;
    BOOLEAN SystemS5;
    BOOLEAN HiberFilePresent;
    BOOLEAN FullWake;
    BOOLEAN VideoDimPresent;
    BOOLEAN ApmPresent;
    BOOLEAN UpsPresent;
    BOOLEAN ThermalControl;
    BOOLEAN ProcessorThrottle;
    UCHAR ProcessorMinThrottle;
    UCHAR ProcessorMaxThrottle;
    UCHAR spare2[4];
    BOOLEAN DiskSpinDown;
    UCHAR spare3[8];
    BOOLEAN SystemBatteriesPresent;
    BOOLEAN BatteriesAreShortTerm;
    BATTERY_REPORTING_SCALE_NPF BatteryScale[3];
    SYSTEM_POWER_STATE_NPF AcOnLineWake;
    SYSTEM_POWER_STATE_NPF SoftLidWake;
    SYSTEM_POWER_STATE_NPF RtcWake;
    SYSTEM_POWER_STATE_NPF MinDeviceWakeState;
    SYSTEM_POWER_STATE_NPF DefaultLowLatencyWake;
} SYSTEM_POWER_CAPABILITIES_NPF;

#define POWER_LEVEL_SystemPowerCapabilities 4
#define POWER_LEVEL_SystemBatteryState      5
#define POWER_LEVEL_ProcessorInformation    11
#define POWER_LEVEL_SystemExecutionState    16
#define ES_USER_PRESENT                     0x00000004

/* NtPowerInformation â€” cover the small Wine-relevant subset used by powrprof/wbemprox */
NTSTATUS __attribute__((stdcall)) NtPowerInformation(
    ULONG InformationLevel, PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtPowerInformation");
    DBG_ARG_UINT("InformationLevel", InformationLevel);
    DBG_SEP(); DBG_ARG_HEX("InputBuffer", InputBuffer);
    DBG_SEP(); DBG_ARG_UINT("InputBufferLength", InputBufferLength);
    DBG_SEP(); DBG_ARG_HEX("OutputBuffer", OutputBuffer);
    DBG_SEP(); DBG_ARG_UINT("OutputBufferLength", OutputBufferLength);
    DBG_END_ARGS();
    (void)InputBufferLength;

    switch (InformationLevel)
    {
    case POWER_LEVEL_SystemPowerCapabilities:
    {
        SYSTEM_POWER_CAPABILITIES_NPF *caps = (SYSTEM_POWER_CAPABILITIES_NPF *)OutputBuffer;

        if (OutputBufferLength < sizeof(*caps)) return STATUS_BUFFER_TOO_SMALL;
        if (!caps) return STATUS_ACCESS_VIOLATION;

        memset(caps, 0, sizeof(*caps));
        caps->PowerButtonPresent = TRUE;
        caps->SleepButtonPresent = FALSE;
        caps->LidPresent = FALSE;
        caps->SystemS1 = TRUE;
        caps->SystemS2 = FALSE;
        caps->SystemS3 = FALSE;
        caps->SystemS4 = TRUE;
        caps->SystemS5 = TRUE;
        caps->HiberFilePresent = TRUE;
        caps->FullWake = TRUE;
        caps->VideoDimPresent = FALSE;
        caps->ApmPresent = FALSE;
        caps->UpsPresent = FALSE;
        caps->ThermalControl = FALSE;
        caps->ProcessorThrottle = FALSE;
        caps->ProcessorMinThrottle = 100;
        caps->ProcessorMaxThrottle = 100;
        caps->DiskSpinDown = TRUE;
        caps->SystemBatteriesPresent = FALSE;
        caps->BatteriesAreShortTerm = FALSE;
        caps->AcOnLineWake = PowerSystemUnspecified_NPF;
        caps->SoftLidWake = PowerSystemUnspecified_NPF;
        caps->RtcWake = PowerSystemSleeping1_NPF;
        caps->MinDeviceWakeState = PowerSystemUnspecified_NPF;
        caps->DefaultLowLatencyWake = PowerSystemUnspecified_NPF;
        return STATUS_SUCCESS;
    }

    case POWER_LEVEL_SystemBatteryState:
        if (OutputBufferLength < sizeof(SYSTEM_BATTERY_STATE_NPF)) return STATUS_BUFFER_TOO_SMALL;
        if (!OutputBuffer) return STATUS_ACCESS_VIOLATION;
        memset(OutputBuffer, 0, sizeof(SYSTEM_BATTERY_STATE_NPF));
        return STATUS_NOT_IMPLEMENTED;

    case POWER_LEVEL_SystemExecutionState:
        if (InputBuffer != NULL) return STATUS_INVALID_PARAMETER;
        if (OutputBufferLength < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
        if (!OutputBuffer) return STATUS_ACCESS_VIOLATION;
        *(ULONG *)OutputBuffer = ES_USER_PRESENT;
        return STATUS_SUCCESS;

    case POWER_LEVEL_ProcessorInformation:
    {
        extern ULONG ntdll_myos_cpu_count(void);
        const ULONG cpu_count = ntdll_myos_cpu_count();
        const ULONG canned_mhz = 1000;
        PROCESSOR_POWER_INFORMATION_NPF *info = (PROCESSOR_POWER_INFORMATION_NPF *)OutputBuffer;
        ULONG i;

        if (!OutputBuffer || !OutputBufferLength) return STATUS_INVALID_PARAMETER;
        if (OutputBufferLength < cpu_count * sizeof(*info)) return STATUS_BUFFER_TOO_SMALL;

        memset(info, 0, cpu_count * sizeof(*info));
        for (i = 0; i < cpu_count; ++i)
        {
            info[i].Number = i;
            info[i].MaxMhz = canned_mhz;
            info[i].CurrentMhz = canned_mhz;
            info[i].MhzLimit = canned_mhz;
            info[i].MaxIdleState = 0;
            info[i].CurrentIdleState = 0;
        }
        return STATUS_SUCCESS;
    }

    default:
        return STATUS_NOT_IMPLEMENTED;
    }
}

/* NtShutdownSystem â€” exit the process */
NTSTATUS __attribute__((stdcall)) NtShutdownSystem(ULONG Action) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtShutdownSystem"); DBG_ARG_UINT("Action", Action); DBG_END_ARGS();
    (void)Action;
    myos_exit(0);
    return STATUS_SUCCESS; /* unreachable */
}

/* NtOpenEvent/Mutant/Semaphore/Timer â€” real impls in ntdll_myos_sync.c. */

extern int ntdll_myos_current_process_id(void);
extern int ntdll_myos_thread_owner_pid_from_tid(int tid);
extern void ntdll_myos_register_thread_info(int tid, int owner_pid, void *start_address,
                                            uintptr_t teb_address, int hide_from_debugger);
extern int ntdll_myos_tokens_equivalent(int left_token_id, int right_token_id);

/* NtOpenProcess / NtOpenThread â€” Wine-nearer CLIENT_ID lookup over MyOS task handles */
NTSTATUS __attribute__((stdcall)) NtOpenProcess(
    HANDLE *ProcessHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes, void *ClientId)
{
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    const CLIENT_ID_NPF *cid = (const CLIENT_ID_NPF *)ClientId;
    NTSTATUS status;
    int pid;
    myos_task_identity_t identity;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("ClientId", ClientId);
    DBG_END_ARGS();

    status = stubs_probe_handle_out_ptr(ProcessHandle);
    if (status != STATUS_SUCCESS) return status;
    *ProcessHandle = 0;

    if (!cid) return ObjectAttributes ? STATUS_INVALID_PARAMETER_MIX : STATUS_ACCESS_VIOLATION;
    if (!stubs_user_range_mapped(cid, sizeof(*cid))) return STATUS_ACCESS_VIOLATION;
    if (oa && !stubs_user_range_mapped(oa, sizeof(*oa))) return STATUS_ACCESS_VIOLATION;

    pid = (int)(intptr_t)cid->UniqueProcess;
    if (!stubs_query_task_identity(pid, &identity)) {
        /* Windows keeps a process object and its id while a handle to it is open: Git for Windows'
         * waitpid() opens its child by id after the child has ended (the CreateProcess handle is
         * still open) - "waitpid for index-pack failed: No child processes" ended every git clone.
         * An ended process this process started or opened can be opened again: the handle is
         * signaled and reports the exit code (the kernel keeps the recent ones, ntdll its own). */
        extern int ntdll_myos_process_known(int pid);
        if (pid > 0 && !myos_task_alive((uint32_t)pid) && ntdll_myos_process_known(pid)) {
            if (!DesiredAccess) return STATUS_ACCESS_DENIED;
            *ProcessHandle = stubs_wrap_task_handle(pid, oa);
            return STATUS_SUCCESS;
        }
        return STATUS_INVALID_CID;
    }
    if (identity.flags & MYOS_TASK_IDENTITY_FLAG_THREAD)
        return STATUS_INVALID_CID;
    if (!DesiredAccess) return STATUS_ACCESS_DENIED;

    /* PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE. */
    const ACCESS_MASK vm_rights = 0x0038u | GENERIC_ALL | GENERIC_READ | GENERIC_WRITE;
    if ((DesiredAccess & vm_rights) && !myos_process_vm_access((uint32_t)pid))
        return STATUS_ACCESS_DENIED;

    int wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, pid);
    if (wrapped <= 0) return STATUS_NO_MEMORY;
    HANDLE result = (HANDLE)(intptr_t)wrapped;
    if (!ntdll_myos_restrict_process_vm(result, DesiredAccess)) {
        myos_handle_close(wrapped);
        return STATUS_UNSUCCESSFUL;
    }
    if (oa && (oa->Attributes & OBJ_INHERIT_NPF))
        myos_handle_set_inheritable(wrapped, 1);
    *ProcessHandle = result;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) NtOpenThread(
    HANDLE *ThreadHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes, void *ClientId)
{
    const OBJECT_ATTRIBUTES_NPF *oa = (const OBJECT_ATTRIBUTES_NPF *)ObjectAttributes;
    const CLIENT_ID_NPF *cid = (const CLIENT_ID_NPF *)ClientId;
    NTSTATUS status;
    int tid;
    int supplied_pid;
    myos_task_identity_t identity;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("ClientId", ClientId);
    DBG_END_ARGS();

    status = stubs_probe_handle_out_ptr(ThreadHandle);
    if (status != STATUS_SUCCESS) return status;
    *ThreadHandle = 0;

    if (!cid) return ObjectAttributes ? STATUS_INVALID_PARAMETER_MIX : STATUS_ACCESS_VIOLATION;
    if (!stubs_user_range_mapped(cid, sizeof(*cid))) return STATUS_ACCESS_VIOLATION;
    if (oa && !stubs_user_range_mapped(oa, sizeof(*oa))) return STATUS_ACCESS_VIOLATION;

    tid = (int)(intptr_t)cid->UniqueThread;
    if (!stubs_query_task_identity(tid, &identity)) return STATUS_INVALID_CID;
    supplied_pid = (int)(intptr_t)cid->UniqueProcess;
    if (supplied_pid < 0) return STATUS_INVALID_CID;
    if (supplied_pid > 0)
    {
        myos_task_identity_t process_identity;

        if (!stubs_query_task_identity(supplied_pid, &process_identity)) return STATUS_INVALID_CID;
        if (process_identity.flags & MYOS_TASK_IDENTITY_FLAG_THREAD) return STATUS_INVALID_CID;
        if ((int)identity.owner_pid > 0 && supplied_pid != (int)identity.owner_pid)
            return STATUS_INVALID_CID;
    }

    if (!DesiredAccess) return STATUS_ACCESS_DENIED;

    ntdll_myos_register_thread_info(
        tid,
        identity.owner_pid ? (int)identity.owner_pid :
            ((tid == myos_thread_self()) ? ntdll_myos_current_process_id() : tid),
        NULL, 0, -1);
    *ThreadHandle = stubs_wrap_task_handle(tid, oa);
    {
        extern void ntdll_handle_note_thread(HANDLE handle, int on);
        ntdll_handle_note_thread(*ThreadHandle, 1);
    }
    return STATUS_SUCCESS;
}

/* NtQueryEvent, NtQueryMutant, NtQuerySemaphore: ntdll_myos_sync.c */
/* NtQueryKey â€” implemented in ntdll_myos_registry.c */

extern NTSTATUS myos_query_section_info(HANDLE h, ULONG cls, PVOID buf, ULONG len, ULONG *rlen);

/* NtQuerySection â€” basic info */
NTSTATUS __attribute__((stdcall)) NtQuerySection(HANDLE h, ULONG cls, PVOID buf, ULONG len, ULONG *rlen) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQuerySection");
    DBG_ARG_HEX("h", h);
    DBG_SEP(); DBG_ARG_UINT("cls", cls);
    DBG_SEP(); DBG_ARG_HEX("buf", buf);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("rlen", rlen);
    DBG_END_ARGS();
    return myos_query_section_info(h, cls, buf, len, rlen);
}

/* NtQuerySecurityObject â€” implemented in ntdll_myos_security.c */

/* NtQueryFullAttributesFile â€” map to returning not-found for simplicity */
/* NtQueryFullAttributesFile implemented in ntdll_myos_file.c */

/*
 * NLS casemap table â€” identity mapping (no case conversion).
 *
 * Wine's RtlInitNlsTables does:
 *   info->UpperCaseTable = casetable + 2;
 *   info->LowerCaseTable = casetable + casetable[1] + 2;
 *
 * casemap() is a 3-level USHORT trie:
 *   return ch + table[table[table[ch >> 8] + ((ch >> 4) & 0x0f)] + (ch & 0x0f)];
 *
 * For identity: all level-3 entries = 0 (offset to add = 0).
 * Layout per sub-table (288 USHORTs):
 *   [0..255]   level 1: all = 256 (point to level 2 block)
 *   [256..271] level 2: all = 272 (point to level 3 block)
 *   [272..287] level 3: all = 0   (identity)
 */
static unsigned short nls_casemap[2 + 288 + 288];
static int nls_casemap_ready = 0;

static void nls_casemap_init(void) {
    if (nls_casemap_ready) return;
    /* Header */
    nls_casemap[0] = 0;    /* info (unused by casemap) */
    nls_casemap[1] = 288;  /* offset to lowercase sub-table */
    /* Build both upper (offset 2) and lower (offset 290) identity tables */
    unsigned short *tbl;
    for (int t = 0; t < 2; t++) {
        tbl = &nls_casemap[2 + t * 288];
        for (int i = 0; i < 256; i++) tbl[i] = 256;
        for (int i = 0; i < 16; i++)  tbl[256 + i] = 272;
        for (int i = 0; i < 16; i++)  tbl[272 + i] = 0;
    }
    nls_casemap_ready = 1;
}

/*
 * Minimal codepage table for SBCS (single-byte) codepages.
 * Format expected by RtlInitCodePageTable:
 *   [0]  CodePage
 *   [1]  MaximumCharacterSize (1 = SBCS)
 *   [2]  DefaultChar
 *   [3]  UniDefaultChar
 *   [4]  TransDefaultChar
 *   [5]  TransUniDefaultChar
 *   [6]  DBCSCodePage (0 = not DBCS)
 *   [7..12] LeadByte[12] (all 0 for SBCS)
 *   After header: 256-entry MultiByteTable (byteâ†’wchar), then WideCharTable, etc.
 * We provide a 1:1 Latin-1 mapping (good enough for cp1252 basic range).
 */
#define CP_TABLE_SIZE (13 + 256 + 4 + 256)
static unsigned short nls_ansi_cp[CP_TABLE_SIZE];
static unsigned short nls_oem_cp[CP_TABLE_SIZE];
static int nls_cp_ready = 0;

static void nls_cp_init_table(unsigned short *t, unsigned short cp) {
    t[0] = cp;    /* CodePage */
    t[1] = 1;     /* MaximumCharacterSize = SBCS */
    t[2] = '?';   /* DefaultChar */
    t[3] = '?';   /* UniDefaultChar */
    t[4] = '?';   /* TransDefaultChar */
    t[5] = '?';   /* TransUniDefaultChar */
    t[6] = 0;     /* DBCSCodePage = 0 */
    /* t[7..12] = LeadByte, already 0 */
    /* MultiByteTable at offset 13: byte â†’ wchar (1:1 for Latin-1) */
    for (int i = 0; i < 256; i++) t[13 + i] = (unsigned short)i;
    /* WideCharTable header at offset 13+256 = 269 */
    t[269] = 0;   /* TransUniDefaultChar replacement */
    t[270] = 256; /* table size */
    t[271] = 0;   /* flags */
    t[272] = 0;   /* padding */
    /* WideCharTable at offset 273: wchar â†’ byte (1:1 for first 256) */
    for (int i = 0; i < 256; i++) t[273 + i] = (unsigned short)i;
}

static void nls_cp_init(void) {
    if (nls_cp_ready) return;
    nls_cp_init_table(nls_ansi_cp, 1252);
    nls_cp_init_table(nls_oem_cp, 437);
    nls_cp_ready = 1;
}

/* ============================================================================
 * NLS file loading â€” load real Wine NLS data files from C:\WINDOWS\SYSTEM32\NLS\
 * ============================================================================
 *
 * These mirror Wine's NtGetNlsSectionPtr / NtInitializeNlsFiles in
 * dlls/ntdll/unix/env.c, but instead of using NtCreateSection / map_section
 * to map the file, we read it whole into a malloc'd buffer (cached for
 * subsequent calls). The on-disk NLS files are the original Wine-built
 * .nls binaries shipped under diskfiles/WINDOWS/SYSTEM32/NLS/ on the FAT32 image.
 *
 * Files used:
 *   C:\WINDOWS\SYSTEM32\NLS\LOCALE.NLS  â†’ NtInitializeNlsFiles  (Wine's locale.nls)
 *   C:\WINDOWS\SYSTEM32\NLS\SORTDEF.NLS â†’ Type 9  NLS_SECTION_SORTKEYS  (sortdefault.nls)
 *   C:\WINDOWS\SYSTEM32\NLS\L_INTL.NLS  â†’ Type 10 NLS_SECTION_CASEMAP   (l_intl.nls)
 *   C:\WINDOWS\SYSTEM32\NLS\C_<id>.NLS  â†’ Type 11 NLS_SECTION_CODEPAGE  (c_NNN.nls)
 *
 * The synthetic casemap / codepage tables built above are kept as a
 * fallback when the corresponding file is missing on disk.
 */

/* MyOS file mode constants */
#define MYOS_FMODE_READ  0
#define MYOS_FSEEK_SET   0
#define MYOS_FSEEK_END   2

/* Cached NLS file buffers (each loaded at most once) */
static void *nls_locale_buf  = NULL;
static unsigned long nls_locale_size  = 0;
static void *nls_sortdef_buf = NULL;
static unsigned long nls_sortdef_size = 0;
static void *nls_lintl_buf   = NULL;
static unsigned long nls_lintl_size   = 0;
static void *nls_norm_nfc_buf  = NULL;
static unsigned long nls_norm_nfc_size  = 0;
static void *nls_norm_nfd_buf  = NULL;
static unsigned long nls_norm_nfd_size  = 0;
static void *nls_norm_nfkc_buf = NULL;
static unsigned long nls_norm_nfkc_size = 0;
static void *nls_norm_nfkd_buf = NULL;
static unsigned long nls_norm_nfkd_size = 0;
static void *nls_norm_idna_buf = NULL;
static unsigned long nls_norm_idna_size = 0;
static void *nls_owner_image_base = NULL;

#if MYOS_WINE_DEBUG
static const char *nls_debug_type_name(unsigned int type)
{
    switch (type)
    {
    case 0:  return "locale";
    case 9:  return "sortkeys";
    case 10: return "casemap";
    case 11: return "codepage";
    case 12: return "normalize";
    default: return "unknown";
    }
}

static unsigned long nls_debug_elapsed_ms(uint64_t start_us)
{
    uint64_t now_us = myos_timer_get_monotonic_us();
    if (now_us < start_us) return 0;
    return (unsigned long)((now_us - start_us) / 1000ULL);
}

static void nls_debug_kernel_done(const char *op, unsigned int type, unsigned int id,
                                  NTSTATUS status, uint64_t start_us,
                                  void *ptr, uint64_t size)
{
    DbgPrint("[NTDLL-NLS] %s done type=%u(%s) id=%u status=0x%lx ptr=%p size=%lu dt_ms=%lu\n",
             op, type, nls_debug_type_name(type), id, (unsigned long)status,
             ptr, (unsigned long)size, nls_debug_elapsed_ms(start_us));
}
#endif

typedef struct _nls_cp_cache_entry {
    unsigned int  id;
    void         *buf;
    unsigned long size;
} nls_cp_cache_entry_t;

static nls_cp_cache_entry_t *nls_cp_cache = NULL;
static int nls_cp_cache_count = 0;
static int nls_cp_cache_capacity = 0;

static int nls_cp_cache_reserve(int needed)
{
    nls_cp_cache_entry_t *new_cache;
    int new_capacity;

    if (needed <= nls_cp_cache_capacity) return 1;
    new_capacity = nls_cp_cache_capacity ? nls_cp_cache_capacity : 8;
    while (new_capacity < needed)
    {
        if (new_capacity > 0x40000000) return 0;
        new_capacity *= 2;
    }
    new_cache = (nls_cp_cache_entry_t *)stubs_zalloc((size_t)new_capacity * sizeof(*new_cache));
    if (!new_cache) return 0;
    if (nls_cp_cache && nls_cp_cache_count > 0)
        memcpy(new_cache, nls_cp_cache, (size_t)nls_cp_cache_count * sizeof(*new_cache));
    if (nls_cp_cache) myos_free(nls_cp_cache);
    nls_cp_cache = new_cache;
    nls_cp_cache_capacity = new_capacity;
    return 1;
}

static NTSTATUS nls_get_kernel_section(unsigned int type, unsigned int id,
                                       void **section_ptr, uint64_t *section_size,
                                       ULONG *lcid)
{
    myos_nls_section_req_t req;
    void *base = NULL;
    uint64_t size = 0;
    uint32_t locale = 0;
    NTSTATUS status;
#if MYOS_WINE_DEBUG
    uint64_t dbg_start_us = myos_timer_get_monotonic_us();
    DbgPrint("[NTDLL-NLS] kernel_section begin type=%u(%s) id=%u\n",
             type, nls_debug_type_name(type), id);
#endif

    memset(&req, 0, sizeof(req));
    req.type = type;
    req.id = id;
    req.section_ptr = &base;
    req.section_size = &size;
    req.lcid = lcid ? &locale : NULL;

    status = (NTSTATUS)myos_nls_get_section(&req);
    if (status != STATUS_SUCCESS) {
#if MYOS_WINE_DEBUG
        nls_debug_kernel_done("kernel_section", type, id, status,
                              dbg_start_us, base, size);
#endif
        return status;
    }

    if (section_ptr) *section_ptr = base;
    if (section_size) *section_size = size;
    if (lcid) *lcid = (ULONG)locale;
#if MYOS_WINE_DEBUG
    nls_debug_kernel_done("kernel_section", type, id, STATUS_SUCCESS,
                          dbg_start_us, base, size);
#endif
    return STATUS_SUCCESS;
}

extern void * __stdcall NtCurrentTeb(void);

static void *nls_current_image_base(void)
{
    unsigned char *teb = (unsigned char *)NtCurrentTeb();
    void *peb;
    if (!teb) return NULL;
    peb = *(void **)(teb + 0x60);
    if (!peb) return NULL;
    return *(void **)((unsigned char *)peb + 0x10); /* PEB.ImageBaseAddress */
}

static void nls_reset_for_new_process(void)
{
    void *image_base = nls_current_image_base();
    if (!image_base) return;
    if (nls_owner_image_base == image_base) return;

    nls_owner_image_base = image_base;
    nls_locale_buf = NULL;
    nls_locale_size = 0;
    nls_sortdef_buf = NULL;
    nls_sortdef_size = 0;
    nls_lintl_buf = NULL;
    nls_lintl_size = 0;
    nls_norm_nfc_buf = NULL;
    nls_norm_nfc_size = 0;
    nls_norm_nfd_buf = NULL;
    nls_norm_nfd_size = 0;
    nls_norm_nfkc_buf = NULL;
    nls_norm_nfkc_size = 0;
    nls_norm_nfkd_buf = NULL;
    nls_norm_nfkd_size = 0;
    nls_norm_idna_buf = NULL;
    nls_norm_idna_size = 0;
    nls_cp_cache_count = 0;
}

/* Read entire file into a freshly-allocated buffer.
 * On success: *out_buf points to the data, *out_size is byte count, returns 0.
 * On failure: returns -1 and leaves *out_buf / *out_size untouched.
 */
static int nls_load_file(const char *path, void **out_buf, unsigned long *out_size)
{
#if MYOS_WINE_DEBUG
    uint64_t dbg_start_us = myos_timer_get_monotonic_us();
    DbgPrint("[NTDLL-NLS] file_load begin path=%s\n", path ? path : "(null)");
#endif
    int fd = myos_fopen(path, MYOS_FMODE_READ);
    if (fd < 0) {
#if MYOS_WINE_DEBUG
        DbgPrint("[NTDLL-NLS] file_load open_failed path=%s dt_ms=%lu\n",
                 path ? path : "(null)", nls_debug_elapsed_ms(dbg_start_us));
#endif
        return -1;
    }

    /* Determine file size via fseek/ftell */
    if (myos_fseek(fd, 0, MYOS_FSEEK_END) < 0) { myos_fclose(fd); return -1; }
    int size = myos_ftell(fd);
    if (size <= 0) { myos_fclose(fd); return -1; }
    if (myos_fseek(fd, 0, MYOS_FSEEK_SET) < 0) { myos_fclose(fd); return -1; }

    void *buf = myos_alloc((unsigned int)size);
    if (!buf) { myos_fclose(fd); return -1; }

    /* Read in chunks (myos_fread may return short reads) */
    int total = 0;
    while (total < size) {
        int n = myos_fread(fd, (unsigned char *)buf + total,
                           (unsigned int)(size - total));
        if (n <= 0) { myos_free(buf); myos_fclose(fd); return -1; }
        total += n;
    }

    myos_fclose(fd);
    *out_buf  = buf;
    *out_size = (unsigned long)size;
#if MYOS_WINE_DEBUG
    DbgPrint("[NTDLL-NLS] file_load done path=%s size=%lu dt_ms=%lu\n",
             path ? path : "(null)", (unsigned long)size,
             nls_debug_elapsed_ms(dbg_start_us));
#endif
    return 0;
}

/* Build "C:\WINDOWS\SYSTEM32\NLS\C_NNN.NLS" path for a given codepage id */
static void nls_build_cp_path(char *out, unsigned int id)
{
    static const char prefix[] = "C:\\WINDOWS\\SYSTEM32\\NLS\\C_";
    int i = 0;
    for (const char *p = prefix; *p; p++) out[i++] = *p;

    /* Decimal id (no leading zeros â€” try as-is first; many CPs have 3-4 digits) */
    char num[12];
    int  nl = 0;
    if (id == 0) { num[nl++] = '0'; }
    else {
        unsigned int v = id;
        while (v > 0) { num[nl++] = '0' + (v % 10); v /= 10; }
    }
    while (nl > 0) out[i++] = num[--nl];

    static const char ext[] = ".NLS";
    for (const char *p = ext; *p; p++) out[i++] = *p;
    out[i] = 0;
}

static int nls_get_normalize_file(unsigned int id, const char **path,
                                  void ***buf_slot,
                                  unsigned long **size_slot)
{
    switch (id)
    {
    case 1:
        *path = "C:\\WINDOWS\\SYSTEM32\\NLS\\NORMNFC.NLS";
        *buf_slot = &nls_norm_nfc_buf;
        *size_slot = &nls_norm_nfc_size;
        return 1;
    case 2:
        *path = "C:\\WINDOWS\\SYSTEM32\\NLS\\NORMNFD.NLS";
        *buf_slot = &nls_norm_nfd_buf;
        *size_slot = &nls_norm_nfd_size;
        return 1;
    case 5:
        *path = "C:\\WINDOWS\\SYSTEM32\\NLS\\NORMNFKC.NLS";
        *buf_slot = &nls_norm_nfkc_buf;
        *size_slot = &nls_norm_nfkc_size;
        return 1;
    case 6:
        *path = "C:\\WINDOWS\\SYSTEM32\\NLS\\NORMNFKD.NLS";
        *buf_slot = &nls_norm_nfkd_buf;
        *size_slot = &nls_norm_nfkd_size;
        return 1;
    case 0x0d:
        *path = "C:\\WINDOWS\\SYSTEM32\\NLS\\NORMIDNA.NLS";
        *buf_slot = &nls_norm_idna_buf;
        *size_slot = &nls_norm_idna_size;
        return 1;
    default:
        return 0;
    }
}

/* NtGetNlsSectionPtr â€” provide NLS data tables (Wine-compatible) */
NTSTATUS __attribute__((stdcall)) NtGetNlsSectionPtr(
    ULONG Type, ULONG Id, PVOID Unknown, PVOID *SectionPointer, ULONG_PTR *SectionSize)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtGetNlsSectionPtr");
    DBG_ARG_UINT("Type", Type);
    DBG_SEP(); DBG_ARG_UINT("Id", Id);
    DBG_SEP(); DBG_ARG_HEX("Unknown", Unknown);
    DBG_SEP(); DBG_ARG_HEX("SectionPointer", SectionPointer);
    DBG_SEP(); DBG_ARG_HEX("SectionSize", SectionSize);
    DBG_END_ARGS();
    (void)Unknown;

    nls_reset_for_new_process();

    if (SectionPointer) *SectionPointer = NULL;
    if (SectionSize)    *SectionSize    = 0;
#if MYOS_WINE_DEBUG
    DbgPrint("[NTDLL-NLS] NtGetNlsSectionPtr enter type=%lu(%s) id=%lu\n",
             (unsigned long)Type, nls_debug_type_name((unsigned int)Type),
             (unsigned long)Id);
#endif

    switch (Type) {
    case 9: { /* NLS_SECTION_SORTKEYS â€” sortdefault.nls */
        void *kernel_buf = NULL;
        uint64_t kernel_size = 0;
        NTSTATUS status;

        if (Id != 0) return STATUS_INVALID_PARAMETER;
        status = nls_get_kernel_section(Type, Id, &kernel_buf, &kernel_size, NULL);
        if (status == STATUS_SUCCESS) {
            if (SectionPointer) *SectionPointer = kernel_buf;
            if (SectionSize)    *SectionSize    = (ULONG_PTR)kernel_size;
            return STATUS_SUCCESS;
        }
        if (status != STATUS_OBJECT_NAME_NOT_FOUND)
            return status;
        if (!nls_sortdef_buf) {
            if (nls_load_file("C:\\WINDOWS\\SYSTEM32\\NLS\\SORTDEFAULT.NLS",
                              &nls_sortdef_buf, &nls_sortdef_size) != 0) {
                myos_wine_debug_print("[ntdll] NtGetNlsSectionPtr: failed to load C:\\WINDOWS\\SYSTEM32\\NLS\\SORTDEFAULT.NLS\n");
                return STATUS_OBJECT_NAME_NOT_FOUND;
            }
            myos_wine_debug_print("[ntdll] Loaded C:\\WINDOWS\\SYSTEM32\\NLS\\SORTDEFAULT.NLS\n");
        }
        if (SectionPointer) *SectionPointer = nls_sortdef_buf;
        if (SectionSize)    *SectionSize    = nls_sortdef_size;
        return STATUS_SUCCESS;
    }

    case 10: { /* NLS_SECTION_CASEMAP â€” l_intl.nls */
        void *kernel_buf = NULL;
        uint64_t kernel_size = 0;
        NTSTATUS status;

        if (Id != 0) return STATUS_UNSUCCESSFUL;
        status = nls_get_kernel_section(Type, Id, &kernel_buf, &kernel_size, NULL);
        if (status == STATUS_SUCCESS) {
            if (SectionPointer) *SectionPointer = kernel_buf;
            if (SectionSize)    *SectionSize    = (ULONG_PTR)kernel_size;
            return STATUS_SUCCESS;
        }
        /* Try real file first; fall back to synthetic identity table */
        if (!nls_lintl_buf) {
            if (nls_load_file("C:\\WINDOWS\\SYSTEM32\\NLS\\L_INTL.NLS",
                              &nls_lintl_buf, &nls_lintl_size) == 0) {
                myos_wine_debug_print("[ntdll] Loaded C:\\WINDOWS\\SYSTEM32\\NLS\\L_INTL.NLS\n");
            }
        }
        if (nls_lintl_buf) {
            if (SectionPointer) *SectionPointer = nls_lintl_buf;
            if (SectionSize)    *SectionSize    = nls_lintl_size;
            return STATUS_SUCCESS;
        }
        nls_casemap_init();
        if (SectionPointer) *SectionPointer = nls_casemap;
        if (SectionSize)    *SectionSize    = sizeof(nls_casemap);
        return STATUS_SUCCESS;
    }

    case 11: { /* NLS_SECTION_CODEPAGE â€” c_<id>.nls */
        void *kernel_buf = NULL;
        uint64_t kernel_size = 0;
        NTSTATUS status;

        status = nls_get_kernel_section(Type, Id, &kernel_buf, &kernel_size, NULL);
        if (status == STATUS_SUCCESS) {
            if (SectionPointer) *SectionPointer = kernel_buf;
            if (SectionSize)    *SectionSize    = (ULONG_PTR)kernel_size;
            return STATUS_SUCCESS;
        }

        /* Look in cache first */
        for (int i = 0; i < nls_cp_cache_count; i++) {
            if (nls_cp_cache[i].id == Id) {
                if (SectionPointer) *SectionPointer = nls_cp_cache[i].buf;
                if (SectionSize)    *SectionSize    = nls_cp_cache[i].size;
                return STATUS_SUCCESS;
            }
        }
        /* Not cached â€” try to load from disk */
        {
            char path[64];
            void *buf = NULL;
            unsigned long size = 0;

            nls_build_cp_path(path, Id);
            if (nls_load_file(path, &buf, &size) == 0) {
                if (!nls_cp_cache_reserve(nls_cp_cache_count + 1)) {
                    myos_free(buf);
                    return STATUS_NO_MEMORY;
                }
                nls_cp_cache[nls_cp_cache_count].id   = Id;
                nls_cp_cache[nls_cp_cache_count].buf  = buf;
                nls_cp_cache[nls_cp_cache_count].size = size;
                nls_cp_cache_count++;
                myos_wine_debug_print("[ntdll] Loaded codepage NLS file\n");
                if (SectionPointer) *SectionPointer = buf;
                if (SectionSize)    *SectionSize    = size;
                return STATUS_SUCCESS;
            }
        }
        /* Fall back to synthetic SBCS table for the ANSI/OEM defaults */
        nls_cp_init();
        if (SectionPointer) *SectionPointer = (Id == 437) ? nls_oem_cp : nls_ansi_cp;
        if (SectionSize)    *SectionSize    = sizeof(nls_ansi_cp);
        return STATUS_SUCCESS;
    }

    case 12: { /* NLS_SECTION_NORMALIZE - norm*.nls */
        void *kernel_buf = NULL;
        uint64_t kernel_size = 0;
        const char *path = NULL;
        void **buf_slot = NULL;
        unsigned long *size_slot = NULL;
        NTSTATUS status;

        status = nls_get_kernel_section(Type, Id, &kernel_buf, &kernel_size, NULL);
        if (status == STATUS_SUCCESS) {
            if (SectionPointer) *SectionPointer = kernel_buf;
            if (SectionSize)    *SectionSize    = (ULONG_PTR)kernel_size;
            return STATUS_SUCCESS;
        }

        if (!nls_get_normalize_file((unsigned int)Id, &path, &buf_slot, &size_slot))
            return STATUS_OBJECT_NAME_NOT_FOUND;

        if (!*buf_slot) {
            if (nls_load_file(path, buf_slot, size_slot) != 0) {
                myos_wine_debug_print("[ntdll] NtGetNlsSectionPtr: failed to load normalization NLS file\n");
                return STATUS_OBJECT_NAME_NOT_FOUND;
            }
            myos_wine_debug_print("[ntdll] Loaded normalization NLS file\n");
        }

        if (SectionPointer) *SectionPointer = *buf_slot;
        if (SectionSize)    *SectionSize    = *size_slot;
        return STATUS_SUCCESS;
    }

    default:
#if MYOS_WINE_DEBUG
        DbgPrint("[NTDLL-NLS] NtGetNlsSectionPtr miss type=%lu(%s) id=%lu status=0x%lx\n",
                 (unsigned long)Type, nls_debug_type_name((unsigned int)Type),
                 (unsigned long)Id, (unsigned long)STATUS_OBJECT_NAME_NOT_FOUND);
#endif
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
}

/* NtInitializeNlsFiles â€” load locale.nls (Wine-compatible).
 *
 * Mirrors Wine's dlls/ntdll/unix/env.c:NtInitializeNlsFiles, which opens
 * <data_dir>/nls/locale.nls, maps it as a section, and returns the base
 * pointer + system LCID. We instead read C:\WINDOWS\SYSTEM32\NLS\LOCALE.NLS into a
 * malloc'd buffer (cached), since MyOS doesn't have section objects yet.
 *
 * kernelbase!init_locale -> load_locale_nls calls
 * RtlGetLocaleFileMappingAddress, which forwards to NtInitializeNlsFiles
 * once and caches the result. The returned pointer must point at a real
 * locale.nls table (the Wine binary format produced by tools/make_unicode),
 * because load_locale_nls reads the header offsets and walks subtables
 * without checking the NTSTATUS.
 */
extern ULONG ntdll_myos_configured_lcid(void);
NTSTATUS __attribute__((stdcall)) NtInitializeNlsFiles(PVOID *BaseAddress,
                                                       ULONG *DefaultLocaleId,
                                                       void  *DefaultCasingTableSize)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtInitializeNlsFiles");
    DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("DefaultLocaleId", DefaultLocaleId);
    DBG_SEP(); DBG_ARG_HEX("DefaultCasingTableSize", DefaultCasingTableSize);
    DBG_END_ARGS();

    nls_reset_for_new_process();
#if MYOS_WINE_DEBUG
    DbgPrint("[NTDLL-NLS] NtInitializeNlsFiles enter\n");
#endif

    {
        void *kernel_base = NULL;
        uint64_t kernel_size = 0;
        ULONG kernel_lcid = 0;
        NTSTATUS status = nls_get_kernel_section(0, 0, &kernel_base,
                                                 &kernel_size, &kernel_lcid);
        if (status == STATUS_SUCCESS) {
            if (BaseAddress)     *BaseAddress     = kernel_base;
            if (DefaultLocaleId) *DefaultLocaleId = ntdll_myos_configured_lcid();   /* not the kernel section's fixed en-US */
            if (DefaultCasingTableSize)
                *(int64_t *)DefaultCasingTableSize = (int64_t)kernel_size;
#if MYOS_WINE_DEBUG
            DbgPrint("[NTDLL-NLS] NtInitializeNlsFiles kernel hit base=%p size=%lu lcid=0x%lx\n",
                     kernel_base, (unsigned long)kernel_size,
                     (unsigned long)kernel_lcid);
#endif
            return STATUS_SUCCESS;
        }
    }

    if (!nls_locale_buf) {
        if (nls_load_file("C:\\WINDOWS\\SYSTEM32\\NLS\\LOCALE.NLS",
                          &nls_locale_buf, &nls_locale_size) != 0) {
            myos_wine_debug_print("[ntdll] NtInitializeNlsFiles: failed to load C:\\WINDOWS\\SYSTEM32\\NLS\\LOCALE.NLS\n");
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }
        myos_wine_debug_print("[ntdll] Loaded C:\\WINDOWS\\SYSTEM32\\NLS\\LOCALE.NLS\n");
    }

    if (BaseAddress)     *BaseAddress     = nls_locale_buf;
    if (DefaultLocaleId) *DefaultLocaleId = ntdll_myos_configured_lcid();   /* the machine's language (ntdll_myos_misc.c) */
    if (DefaultCasingTableSize) {
        /* Wine declares this as LARGE_INTEGER* â€” size of the mapping */
        *(int64_t *)DefaultCasingTableSize = (int64_t)nls_locale_size;
    }
#if MYOS_WINE_DEBUG
    DbgPrint("[NTDLL-NLS] NtInitializeNlsFiles file fallback base=%p size=%lu lcid=0x409\n",
             nls_locale_buf, nls_locale_size);
#endif
    return STATUS_SUCCESS;
}

typedef struct _STUBS_OBJECT_IDENTITY {
    int kind;
    int type;
    uint32_t object_id;
    uint32_t owner_pid;
} STUBS_OBJECT_IDENTITY;

#define STUBS_OBJECT_KIND_GENERIC 1
#define STUBS_OBJECT_KIND_PROCESS 2
#define STUBS_OBJECT_KIND_THREAD  3
#define STUBS_OBJECT_KIND_TOKEN   4

static int stubs_resolve_object_identity(HANDLE handle, STUBS_OBJECT_IDENTITY *identity)
{
    intptr_t value = (intptr_t)handle;
    int type;

    if (!identity) return 0;
    memset(identity, 0, sizeof(*identity));

    if (!value) return 0;
    if (value == -1)
    {
        identity->kind = STUBS_OBJECT_KIND_PROCESS;
        identity->object_id = (uint32_t)myos_get_pid();
        identity->owner_pid = identity->object_id;
        return 1;
    }
    if (value == -2)
    {
        identity->kind = STUBS_OBJECT_KIND_THREAD;
        identity->object_id = (uint32_t)myos_thread_self();
        identity->owner_pid = (uint32_t)ntdll_myos_current_process_id();
        return 1;
    }
    if (value == (intptr_t)~(uintptr_t)3u ||
        value == (intptr_t)~(uintptr_t)4u ||
        value == (intptr_t)~(uintptr_t)5u)
    {
        int token_id = stubs_token_handle_to_id(handle);

        if (token_id < 0) return 0;
        identity->kind = STUBS_OBJECT_KIND_TOKEN;
        identity->type = MYOS_HANDLE_TYPE_TOKEN;
        identity->object_id = (uint32_t)token_id;
        return 1;
    }
    if (value <= 0 || value > 0x7fffffff) return 0;

    type = myos_handle_get_type((int)value);
    if (type == 0) return 0;

    identity->type = type;
    identity->object_id = (uint32_t)myos_handle_get_id((int)value);

    if (type == MYOS_HANDLE_TYPE_TASK)
    {
        myos_task_identity_t task_identity;

        if (!stubs_query_task_identity((int)identity->object_id, &task_identity)) return 0;
        identity->kind = (task_identity.flags & MYOS_TASK_IDENTITY_FLAG_THREAD)
                             ? STUBS_OBJECT_KIND_THREAD
                             : STUBS_OBJECT_KIND_PROCESS;
        identity->owner_pid = task_identity.owner_pid ? task_identity.owner_pid
                                                      : task_identity.pid;
        return 1;
    }
    if (type == MYOS_HANDLE_TYPE_TOKEN)
    {
        identity->kind = STUBS_OBJECT_KIND_TOKEN;
        return 1;
    }

    identity->kind = STUBS_OBJECT_KIND_GENERIC;
    return 1;
}

/* NtCompareObjects â€” compare the resolved underlying object, not just the raw handle value. */
NTSTATUS __attribute__((stdcall)) NtCompareObjects(HANDLE h1, HANDLE h2) {
    STUBS_OBJECT_IDENTITY left, right;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCompareObjects"); DBG_ARG_HEX("h1", h1); DBG_SEP(); DBG_ARG_HEX("h2", h2); DBG_END_ARGS();

    if (!stubs_resolve_object_identity(h1, &left) ||
        !stubs_resolve_object_identity(h2, &right))
        return STATUS_INVALID_HANDLE;

    if (left.kind == right.kind &&
        left.type == right.type &&
        left.object_id == right.object_id &&
        left.owner_pid == right.owner_pid)
        return STATUS_SUCCESS;
    return STATUS_NOT_SAME_OBJECT;
}

/* NtCompareTokens â€” compare token content instead of collapsing to literal handle equality. */
NTSTATUS __attribute__((stdcall)) NtCompareTokens(HANDLE h1, HANDLE h2, BOOLEAN *Equal) {
    int left_token_id;
    int right_token_id;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCompareTokens");
    DBG_ARG_HEX("h1", h1);
    DBG_SEP(); DBG_ARG_HEX("h2", h2);
    DBG_SEP(); DBG_ARG_HEX("Equal", Equal);
    DBG_END_ARGS();

    if (!Equal || !stubs_user_range_mapped(Equal, sizeof(*Equal))) return STATUS_ACCESS_VIOLATION;
    *Equal = FALSE;

    left_token_id = stubs_token_handle_to_id(h1);
    right_token_id = stubs_token_handle_to_id(h2);
    if (left_token_id < 0 || right_token_id < 0) return STATUS_INVALID_HANDLE;

    *Equal = ntdll_myos_tokens_equivalent(left_token_id, right_token_id) ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

/* NtGetNextThread â€” enumerate known process threads via thread_meta. */
NTSTATUS __attribute__((stdcall)) NtGetNextThread(
    HANDLE ProcessHandle, HANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
    ULONG HandleAttributes, ULONG Flags, HANDLE *NewThreadHandle)
{
    extern int ntdll_myos_resolve_thread_handle(HANDLE, int *);
    OBJECT_ATTRIBUTES_NPF oa = {0};
    NTSTATUS status;
    myos_task_identity_t process_identity;
    int pid = 0;
    int tids[STUBS_MAX_PROCESS_THREADS];
    int count = 0;
    int prev_tid = 0;
    int next_tid = 0;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtGetNextThread");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("HandleAttributes", HandleAttributes);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("NewThreadHandle", NewThreadHandle);
    DBG_END_ARGS();

    status = stubs_probe_handle_out_ptr(NewThreadHandle);
    if (status != STATUS_SUCCESS) return status;
    *NewThreadHandle = 0;

    if (Flags) return STATUS_INVALID_PARAMETER;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid) || pid <= 0)
        return STATUS_INVALID_HANDLE;
    if (!stubs_query_task_identity(pid, &process_identity) ||
        (process_identity.flags & MYOS_TASK_IDENTITY_FLAG_THREAD))
        return STATUS_INVALID_HANDLE;

    count = ntdll_myos_collect_process_threads(pid, tids, STUBS_MAX_PROCESS_THREADS);
    if (pid == ntdll_myos_current_process_id())
    {
        int current_tid = myos_thread_self();
        int found = 0;

        if (current_tid <= 0) current_tid = pid;
        for (int i = 0; i < count; ++i)
        {
            if (tids[i] == current_tid)
            {
                found = 1;
                if (i > 0)
                {
                    int tmp = tids[0];
                    tids[0] = tids[i];
                    tids[i] = tmp;
                }
                break;
            }
        }
        if (!found && count < STUBS_MAX_PROCESS_THREADS)
        {
            for (int i = count; i > 0; --i) tids[i] = tids[i - 1];
            tids[0] = current_tid;
            ++count;
        }
    }

    if (ThreadHandle)
    {
        int found = 0;

        if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &prev_tid) || prev_tid <= 0)
            return STATUS_INVALID_HANDLE;

        for (int i = 0; i < count; ++i)
        {
            if (tids[i] != prev_tid) continue;
            found = 1;
            if (i + 1 < count) next_tid = tids[i + 1];
            break;
        }
        if (!found) return STATUS_INVALID_HANDLE;
    }
    else if (count > 0)
    {
        next_tid = tids[0];
    }

    if (next_tid <= 0) return STATUS_NO_MORE_ENTRIES;

    oa.Attributes = HandleAttributes;
    ntdll_myos_register_thread_info(next_tid, pid, NULL, 0, -1);
    (void)DesiredAccess;
    *NewThreadHandle = stubs_wrap_task_handle(next_tid, &oa);
    if (!*NewThreadHandle) return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

/* NtAlertThreadByThreadId / NtAlertMultipleThreadByThreadId / NtWaitForAlertByThreadId
 * are now functionally implemented at the top of this file using the per-TID
 * alert event table (see lines ~150-310). */

/* NtNotifyChangeDirectoryFile / NtNotifyChangeKey / NtNotifyChangeMultipleKeys
 * NtCreateNamedPipeFile â€” see Tier 2 File/IO implementations above */

/* --- Remaining stubs â€” categorised by tier:
 *   WONTFIX_FUNC : NT subsystem with no MyOS counterpart, deliberately unimplemented
 *   NOTSUP_FUNC  : feature not supported on MyOS, callers must handle gracefully
 *   SUCCESS_FUNC : safe no-op (typically pseudo-handles or audit-related)
 *   STUB_FUNC    : real lacking stub â€” next implementation candidate
 * --- */

/* LPC ports â€” NT-internal IPC, no MyOS counterpart */
/* NtAcceptConnectPort - implemented in ntdll_myos_port.c */
/* NtCompleteConnectPort - implemented in ntdll_myos_port.c */
/* NtConnectPort - implemented in ntdll_myos_port.c */
/* NtCreatePort - implemented in ntdll_myos_port.c */
/* NtListenPort - implemented in ntdll_myos_port.c */
/* NtReplyPort - implemented in ntdll_myos_port.c */
/* NtReplyWaitReceivePort - implemented in ntdll_myos_port.c */
/* NtRequestPort - implemented in ntdll_myos_port.c */
/* NtRequestWaitReplyPort - implemented in ntdll_myos_port.c */
/* NtSecureConnectPort - implemented in ntdll_myos_port.c */

/* Kernel Transaction Manager (KTM) â€” only used by DTCs */

/* Debug objects â€” hooked through MyOS native debugger interface, not Wine */
/* Windows Notification Facility â€” pub/sub for Windows internal state */
NTSTATUS __attribute__((stdcall)) NtCreateWnfStateName(
    PWNF_STATE_NAME_NPF StateName, WNF_STATE_NAME_LIFETIME_NPF NameLifetime,
    WNF_DATA_SCOPE_NPF DataScope, BOOLEAN PersistData, PCWNF_TYPE_ID_NPF TypeId,
    ULONG MaximumStateSize, void *SecurityDescriptor)
{
    wnf_state_slot_t *state;
    ULONGLONG id;

    DBG_ENTER("NTDLL", "NtCreateWnfStateName");
    DBG_ARG_HEX("StateName", StateName);
    DBG_SEP(); DBG_ARG_UINT("NameLifetime", NameLifetime);
    DBG_SEP(); DBG_ARG_UINT("DataScope", DataScope);
    DBG_SEP(); DBG_ARG_UINT("PersistData", PersistData);
    DBG_SEP(); DBG_ARG_HEX("TypeId", TypeId);
    DBG_SEP(); DBG_ARG_UINT("MaximumStateSize", MaximumStateSize);
    DBG_END_ARGS();

    (void)SecurityDescriptor;
    if (!StateName || MaximumStateSize == 0) return STATUS_INVALID_PARAMETER;
    if (NameLifetime > WnfTemporaryStateName_NPF || DataScope > WnfDataScopeProcess_NPF)
        return STATUS_INVALID_PARAMETER;

    state = (wnf_state_slot_t *)myos_alloc((unsigned int)sizeof(*state));
    if (!state) return STATUS_NO_MEMORY;
    memset(state, 0, sizeof(*state));

    wnf_lock_acquire();
    id = g_wnf_next_state_id++;
    state->name.Data[0] = (ULONG)id;
    state->name.Data[1] = 0x574e4600u | ((ULONG)NameLifetime << 4) | ((ULONG)DataScope & 0x3u) | (PersistData ? 0x80u : 0);
    state->lifetime = NameLifetime;
    state->scope = DataScope;
    state->persist = PersistData ? TRUE : FALSE;
    state->has_type = TypeId ? TRUE : FALSE;
    if (TypeId) memcpy(&state->type_id, TypeId, sizeof(*TypeId));
    state->max_size = MaximumStateSize;
    state->next = g_wnf_states;
    g_wnf_states = state;
    *StateName = state->name;
    wnf_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtDeleteWnfStateName(PCWNF_STATE_NAME_NPF StateName)
{
    wnf_state_slot_t *cur;
    wnf_state_slot_t *prev = NULL;

    DBG_ENTER("NTDLL", "NtDeleteWnfStateName");
    DBG_ARG_HEX("StateName", StateName);
    DBG_END_ARGS();

    if (!StateName) return STATUS_INVALID_PARAMETER;
    wnf_lock_acquire();
    cur = g_wnf_states;
    while (cur)
    {
        if (wnf_state_name_equal(&cur->name, StateName))
        {
            if (prev) prev->next = cur->next;
            else g_wnf_states = cur->next;
            wnf_remove_subscriptions_unlocked(StateName);
            wnf_lock_release();
            if (cur->data) myos_free(cur->data);
            myos_free(cur);
            return STATUS_SUCCESS;
        }
        prev = cur;
        cur = cur->next;
    }
    wnf_lock_release();
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS __attribute__((stdcall)) NtQueryWnfStateData(
    PCWNF_STATE_NAME_NPF StateName, PCWNF_TYPE_ID_NPF TypeId, const void *ExplicitScope,
    PWNF_CHANGE_STAMP_NPF ChangeStamp, void *Buffer, ULONG *BufferSize)
{
    wnf_state_slot_t *state;
    ULONG needed = 0;

    DBG_ENTER("NTDLL", "NtQueryWnfStateData");
    DBG_ARG_HEX("StateName", StateName);
    DBG_SEP(); DBG_ARG_HEX("TypeId", TypeId);
    DBG_SEP(); DBG_ARG_HEX("ExplicitScope", ExplicitScope);
    DBG_SEP(); DBG_ARG_HEX("ChangeStamp", ChangeStamp);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_HEX("BufferSize", BufferSize);
    DBG_END_ARGS();

    (void)ExplicitScope;
    if (!StateName || !ChangeStamp || !BufferSize) return STATUS_INVALID_PARAMETER;

    wnf_lock_acquire();
    state = wnf_find_state_unlocked(StateName);
    if (!state)
    {
        wnf_lock_release();
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (!wnf_state_type_matches(state, TypeId))
    {
        wnf_lock_release();
        return STATUS_INVALID_PARAMETER;
    }

    needed = state->data_size;
    *ChangeStamp = state->change_stamp;
    if (*BufferSize < needed)
    {
        *BufferSize = needed;
        wnf_lock_release();
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (needed && Buffer) memcpy(Buffer, state->data, needed);
    *BufferSize = needed;
    wnf_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtSetWnfProcessNotificationEvent(HANDLE NotificationEvent)
{
    DBG_ENTER("NTDLL", "NtSetWnfProcessNotificationEvent");
    DBG_ARG_HEX("NotificationEvent", NotificationEvent);
    DBG_END_ARGS();
    g_wnf_process_event = NotificationEvent;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtSubscribeWnfStateChange(
    PCWNF_STATE_NAME_NPF StateName, WNF_CHANGE_STAMP_NPF ChangeStamp,
    ULONG EventMask, ULONGLONG *SubscriptionId)
{
    wnf_state_slot_t *state;
    wnf_subscription_t *sub;

    DBG_ENTER("NTDLL", "NtSubscribeWnfStateChange");
    DBG_ARG_HEX("StateName", StateName);
    DBG_SEP(); DBG_ARG_UINT("ChangeStamp", ChangeStamp);
    DBG_SEP(); DBG_ARG_UINT("EventMask", EventMask);
    DBG_SEP(); DBG_ARG_HEX("SubscriptionId", SubscriptionId);
    DBG_END_ARGS();

    if (!StateName) return STATUS_INVALID_PARAMETER;
    sub = (wnf_subscription_t *)myos_alloc((unsigned int)sizeof(*sub));
    if (!sub) return STATUS_NO_MEMORY;
    memset(sub, 0, sizeof(*sub));

    wnf_lock_acquire();
    state = wnf_find_state_unlocked(StateName);
    if (!state)
    {
        wnf_lock_release();
        myos_free(sub);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    sub->state_name = *StateName;
    sub->change_stamp = ChangeStamp;
    sub->event_mask = EventMask;
    sub->subscription_id = g_wnf_next_subscription_id++;
    sub->next = g_wnf_subscriptions;
    g_wnf_subscriptions = sub;
    if (SubscriptionId) *SubscriptionId = sub->subscription_id;
    wnf_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtUnsubscribeWnfStateChange(PCWNF_STATE_NAME_NPF StateName)
{
    DBG_ENTER("NTDLL", "NtUnsubscribeWnfStateChange");
    DBG_ARG_HEX("StateName", StateName);
    DBG_END_ARGS();
    if (!StateName) return STATUS_INVALID_PARAMETER;
    wnf_lock_acquire();
    if (!wnf_find_state_unlocked(StateName) && !wnf_has_subscription_unlocked(StateName))
    {
        wnf_lock_release();
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    wnf_remove_subscriptions_unlocked(StateName);
    wnf_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtUpdateWnfStateData(
    PCWNF_STATE_NAME_NPF StateName, const void *Buffer, ULONG Length,
    PCWNF_TYPE_ID_NPF TypeId, const void *ExplicitScope,
    WNF_CHANGE_STAMP_NPF MatchingChangeStamp, BOOL CheckStamp)
{
    wnf_state_slot_t *state;
    void *copy = NULL;
    HANDLE notify_event = NULL;
    int notify = 0;

    DBG_ENTER("NTDLL", "NtUpdateWnfStateData");
    DBG_ARG_HEX("StateName", StateName);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("TypeId", TypeId);
    DBG_SEP(); DBG_ARG_HEX("ExplicitScope", ExplicitScope);
    DBG_SEP(); DBG_ARG_UINT("MatchingChangeStamp", MatchingChangeStamp);
    DBG_SEP(); DBG_ARG_UINT("CheckStamp", CheckStamp);
    DBG_END_ARGS();

    (void)ExplicitScope;
    if (!StateName) return STATUS_INVALID_PARAMETER;
    if (Length && !Buffer) return STATUS_INVALID_PARAMETER;

    if (Length)
    {
        copy = myos_alloc((unsigned int)Length);
        if (!copy) return STATUS_NO_MEMORY;
        memcpy(copy, Buffer, Length);
    }

    wnf_lock_acquire();
    state = wnf_find_state_unlocked(StateName);
    if (!state)
    {
        wnf_lock_release();
        if (copy) myos_free(copy);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (!wnf_state_type_matches(state, TypeId) || Length > state->max_size)
    {
        wnf_lock_release();
        if (copy) myos_free(copy);
        return STATUS_INVALID_PARAMETER;
    }
    if (CheckStamp && MatchingChangeStamp && MatchingChangeStamp != state->change_stamp)
    {
        wnf_lock_release();
        if (copy) myos_free(copy);
        return STATUS_UNSUCCESSFUL;
    }

    if (state->data) myos_free(state->data);
    state->data = copy;
    state->data_size = Length;
    state->change_stamp++;
    notify = wnf_has_subscription_unlocked(StateName);
    notify_event = g_wnf_process_event;
    wnf_lock_release();

    if (notify && notify_event)
    {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent(notify_event, NULL);
    }
    return STATUS_SUCCESS;
}

/* Driver loading â€” keep Wine's current stub contract */
NTSTATUS __attribute__((stdcall)) NtLoadDriver(const UNICODE_STRING_NPF *DriverServiceName)
{
    DBG_ENTER("NTDLL", "NtLoadDriver");
    DBG_ARG_HEX("DriverServiceName", DriverServiceName);
    DBG_END_ARGS();

    if (!DriverServiceName || !DriverServiceName->Buffer || !DriverServiceName->Length)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_IMPLEMENTED;
}
NTSTATUS __attribute__((stdcall)) NtUnloadDriver(const UNICODE_STRING_NPF *DriverServiceName)
{
    DBG_ENTER("NTDLL", "NtUnloadDriver");
    DBG_ARG_HEX("DriverServiceName", DriverServiceName);
    DBG_END_ARGS();

    if (!DriverServiceName || !DriverServiceName->Buffer || !DriverServiceName->Length)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_IMPLEMENTED;
}

typedef struct _PEB_PROCESS_MUTANT_MIN {
    unsigned char InheritedAddressSpace;
    unsigned char ReadImageFileExecOptions;
    unsigned char BeingDebugged;
    unsigned char BitField;
    PVOID Mutant;
} PEB_PROCESS_MUTANT_MIN;

extern PEB_PROCESS_MUTANT_MIN * __attribute__((stdcall)) RtlGetCurrentPeb(void);
extern NTSTATUS __attribute__((stdcall)) NtReleaseMutant(HANDLE, LONG *);
extern NTSTATUS __attribute__((stdcall)) NtClose(HANDLE);

/* Misc NT-internal compatibility shims */
NTSTATUS __attribute__((stdcall)) NtOpenSession(
    HANDLE *SessionHandle, ACCESS_MASK DesiredAccess, OBJECT_ATTRIBUTES_NPF *ObjectAttributes)
{
    DBG_ENTER("NTDLL", "NtOpenSession");
    DBG_ARG_HEX("SessionHandle", SessionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!SessionHandle) return STATUS_INVALID_PARAMETER;
    *SessionHandle = NULL;
    if (!ObjectAttributes || !ObjectAttributes->ObjectName ||
        !ObjectAttributes->ObjectName->Buffer || !ObjectAttributes->ObjectName->Length)
        return STATUS_INVALID_PARAMETER;
    return STATUS_NOT_SUPPORTED;
}
/* NtQueryLicenseValue implemented in ntdll_myos_registry.c */
NTSTATUS __attribute__((stdcall)) NtTraceControl(
    ULONG FunctionCode, void *InputBuffer, ULONG InputBufferLength,
    void *OutputBuffer, ULONG OutputBufferLength, ULONG *ReturnLength)
{
    DBG_ENTER("NTDLL", "NtTraceControl");
    DBG_ARG_UINT("FunctionCode", FunctionCode);
    DBG_SEP(); DBG_ARG_HEX("InputBuffer", InputBuffer);
    DBG_SEP(); DBG_ARG_UINT("InputBufferLength", InputBufferLength);
    DBG_SEP(); DBG_ARG_HEX("OutputBuffer", OutputBuffer);
    DBG_SEP(); DBG_ARG_UINT("OutputBufferLength", OutputBufferLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    if (ReturnLength) *ReturnLength = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtCreatePagingFile(
    const UNICODE_STRING_NPF *PageFileName, const LARGE_INTEGER_S *MinimumSize,
    const LARGE_INTEGER_S *MaximumSize, const LARGE_INTEGER_S *Priority)
{
    DBG_ENTER("NTDLL", "NtCreatePagingFile");
    DBG_ARG_HEX("PageFileName", PageFileName);
    DBG_SEP(); DBG_ARG_HEX("MinimumSize", MinimumSize);
    DBG_SEP(); DBG_ARG_HEX("MaximumSize", MaximumSize);
    DBG_SEP(); DBG_ARG_HEX("Priority", Priority);
    DBG_END_ARGS();
    (void)Priority;

    if (!PageFileName || !PageFileName->Buffer || !PageFileName->Length ||
        !MinimumSize || !MaximumSize)
        return STATUS_INVALID_PARAMETER;
    if (MinimumSize->QuadPart < 0 || MaximumSize->QuadPart < 0 ||
        MinimumSize->QuadPart > MaximumSize->QuadPart)
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}
/* NtCreateLowBoxToken - implemented in ntdll_myos_security.c */
/* NtCreateToken - implemented in ntdll_myos_security.c */
/* NtCreateUserProcess â€” implemented in ntdll_myos_process.c */

NTSTATUS __attribute__((stdcall)) NtReleaseProcessMutant(void)
{
    PEB_PROCESS_MUTANT_MIN *peb;
    HANDLE mutant;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtReleaseProcessMutant");
    DBG_END_ARGS();

    peb = RtlGetCurrentPeb();
    mutant = peb ? (HANDLE)peb->Mutant : NULL;
    if (!mutant) return STATUS_SUCCESS;

    status = NtReleaseMutant(mutant, NULL);
    NtClose(mutant);
    peb->Mutant = NULL;
    return status;
}

/* --- Tier 3: better error codes / safe no-ops --- */

/* Already implemented above (Tier 2) â€” placeholder comments only */
/* NtAddAtom               â€” see Tier 2 Object Manager / Atom */
/* NtCreateDirectoryObject â€” see Tier 2 Object Manager */
/* NtCreateMailslotFile    â€” see Tier 2 File/IO */
/* NtCreateSymbolicLinkObject â€” see Tier 2 Object Manager */
/* NtDeleteAtom            â€” see Tier 2 Object Manager / Atom */
/* NtFilterToken           â€” see Tier 2 Sync & Process */
/* NtFindAtom              â€” see Tier 2 Object Manager / Atom */
/* NtGetContextThread      â€” see Tier 2 Sync & Process */
/* NtImpersonateAnonymousToken â€” see Tier 2 Sync & Process */
/* NtOpenDirectoryObject   â€” see Tier 2 Object Manager */
/* NtOpenSymbolicLinkObject â€” see Tier 2 Object Manager */
/* NtQueryDirectoryObject  â€” see Tier 2 Object Manager */
/* NtQueryInformationAtom  â€” see Tier 2 Object Manager / Atom */
/* NtQuerySymbolicLinkObject â€” see Tier 2 Object Manager */
/* NtRaiseHardError        â€” see Tier 2 Object Manager / Misc */
/* NtReadFileScatter       â€” see Tier 2 File/IO */
/* NtSetContextThread      â€” see Tier 2 Sync & Process */
/* NtSuspendProcess        â€” see Tier 2 Sync & Process */
/* NtWriteFileGather       â€” see Tier 2 File/IO */

NTSTATUS __stdcall NtAreMappedFilesTheSame(PVOID addr1, PVOID addr2)
{
    MYOS_DOS_HEADER_MIN *dos1 = (MYOS_DOS_HEADER_MIN *)addr1;
    MYOS_DOS_HEADER_MIN *dos2 = (MYOS_DOS_HEADER_MIN *)addr2;
    MYOS_NT_HEADERS_MIN *nt1;
    MYOS_NT_HEADERS_MIN *nt2;
    int same;
    extern int ntdll_myos_mapped_files_same(PVOID addr1, PVOID addr2);

    DBG_ENTER("NTDLL", "NtAreMappedFilesTheSame");
    DBG_ARG_HEX("addr1", addr1);
    DBG_SEP(); DBG_ARG_HEX("addr2", addr2);
    DBG_END_ARGS();

    if (!addr1 || !addr2) return STATUS_INVALID_PARAMETER;
    if (addr1 == addr2) return STATUS_SUCCESS;

    same = ntdll_myos_mapped_files_same(addr1, addr2);
    if (same == 1) return STATUS_SUCCESS;
    if (same == 0) return STATUS_NOT_SAME_OBJECT;

    if (dos1->e_magic != IMAGE_DOS_SIGNATURE || dos2->e_magic != IMAGE_DOS_SIGNATURE) return STATUS_NOT_SAME_OBJECT;
    if (dos1->e_lfanew < 0 || dos2->e_lfanew < 0) return STATUS_NOT_SAME_OBJECT;

    nt1 = (MYOS_NT_HEADERS_MIN *)((unsigned char *)addr1 + dos1->e_lfanew);
    nt2 = (MYOS_NT_HEADERS_MIN *)((unsigned char *)addr2 + dos2->e_lfanew);
    if (nt1->Signature != IMAGE_NT_SIGNATURE || nt2->Signature != IMAGE_NT_SIGNATURE) return STATUS_NOT_SAME_OBJECT;

    if (nt1->FileHeader.SizeOfOptionalHeader < sizeof(MYOS_OPTIONAL_HEADER_MIN) ||
        nt2->FileHeader.SizeOfOptionalHeader < sizeof(MYOS_OPTIONAL_HEADER_MIN))
        return STATUS_NOT_SAME_OBJECT;
    if (nt1->OptionalHeader.Magic != nt2->OptionalHeader.Magic) return STATUS_NOT_SAME_OBJECT;
    if (nt1->FileHeader.TimeDateStamp != nt2->FileHeader.TimeDateStamp) return STATUS_NOT_SAME_OBJECT;
    if (nt1->OptionalHeader.CheckSum != nt2->OptionalHeader.CheckSum) return STATUS_NOT_SAME_OBJECT;
    if (nt1->OptionalHeader.SizeOfImage != nt2->OptionalHeader.SizeOfImage) return STATUS_NOT_SAME_OBJECT;
    if (nt1->OptionalHeader.SizeOfHeaders != nt2->OptionalHeader.SizeOfHeaders) return STATUS_NOT_SAME_OBJECT;
    return STATUS_SUCCESS;
}

/* Memory write tracking / AWE â€” not supported by MyOS VM */
NOTSUP_FUNC(NtFreeUserPhysicalPages)              /* AWE not supported */
NOTSUP_FUNC(NtMapUserPhysicalPages)               /* AWE not supported */

/* Profiling / debug control â€” no support on MyOS */
NOTSUP_FUNC(NtCreateProfile)
NTSTATUS __attribute__((stdcall)) NtSystemDebugControl(
    ULONG Command, PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength, ULONG *ReturnLength)
{
    DBG_ENTER("NTDLL", "NtSystemDebugControl");
    DBG_ARG_UINT("Command", Command);
    DBG_END_ARGS();
    (void)InputBuffer;
    (void)InputBufferLength;
    (void)OutputBuffer;
    (void)OutputBufferLength;
    (void)ReturnLength;
    return STATUS_DEBUGGER_INACTIVE;
}
/* NtCreate/Associate/CancelWaitCompletionPacket implemented in ntdll_myos_sync.c */

/* Extended attributes â€” FAT32 has none */
EAS_NOTSUP_FUNC(NtQueryEaFile)
EAS_NOTSUP_FUNC(NtSetEaFile)

/* Pseudo-job: handles allocated, no enforcement */
SUCCESS_FUNC(NtCreateJobSet)

/* Audit / hard-error / power â€” silently succeed */
SUCCESS_FUNC(NtAccessCheckAndAuditAlarm)          /* No audit subsystem */
SUCCESS_FUNC(NtOpenObjectAuditAlarm)              /* No audit subsystem */
SUCCESS_FUNC(NtSetDefaultHardErrorPort)           /* No-op on MyOS */
SUCCESS_FUNC(NtInitiatePowerAction)               /* No power management */
/* NtSetSystemInformation â€” implemented in ntdll_myos_misc.c */

/* --- Real lacking stubs (true STUB_FUNC = next implementation candidates) --- */

/* Job object queries: no real job state, must report failure */

/* Registry tree manipulation â€” would need advapi32-side hive editing */
/* NtOpenKeyedEvent implemented in ntdll_myos_sync.c */

/* Misc handle openers (would map to real subsystems) */
/* NtOpenIoCompletion implemented in ntdll_myos_sync.c */

void __attribute__((cdecl)) __wine_unix_spawnvp(void) {}
void __attribute__((cdecl)) __wine_ctrl_routine(void) {}

/* LDR_DATA_TABLE_ENTRY layout (matching Wine's expectations).
 * Wine's virtual_unwind only reads DllBase and Flags, and Wine's
 * RtlLookupFunctionTable reads DllBase (and calls RtlImageDirectoryEntryToData
 * on DllBase to find the .pdata). */
typedef struct _LDR_LIST_ENTRY {
    struct _LDR_LIST_ENTRY *Flink;
    struct _LDR_LIST_ENTRY *Blink;
} LDR_LIST_ENTRY;

typedef struct _LDR_UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
} LDR_UNICODE_STRING;

typedef struct _LDR_MODULE_ENTRY {
    LDR_LIST_ENTRY InLoadOrderLinks;
    LDR_LIST_ENTRY InMemoryOrderLinks;
    LDR_LIST_ENTRY InInitializationOrderLinks;
    void           *DllBase;
    void           *EntryPoint;
    ULONG           SizeOfImage;
    LDR_UNICODE_STRING FullDllName;
    LDR_UNICODE_STRING BaseDllName;
    ULONG           Flags;
    USHORT          LoadCount;
    USHORT          TlsIndex;
} LDR_MODULE_ENTRY;

/* Read SizeOfImage from the PE header at `base`. Returns 0 on failure. */
static ULONG ldr_read_size_of_image(uint64_t base)
{
    if (!base) return 0;
    const MYOS_DOS_HEADER_MIN *dos = (const MYOS_DOS_HEADER_MIN *)(uintptr_t)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const MYOS_NT_HEADERS_MIN *nt = (const MYOS_NT_HEADERS_MIN *)(uintptr_t)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

/* Static pool of LDR entries (one per known module). Populated on demand
 * in LdrFindEntryForAddress; returned pointer remains valid across calls.
 * The set of known DLL names matches the list used by LdrEnumerateLoadedModules. */
#define LDR_POOL_INITIAL_SLOTS 32

typedef struct _ldr_cache_slot {
    int active;
    uint64_t base;
    LDR_MODULE_ENTRY entry;
    WCHAR *fullname;
    WCHAR *basename;
} ldr_cache_slot_t;

static stubs_slot_table_t ldr_pool;

static const char *ldr_known_dll_names[] = {
    "ntdll.dll", "kernel32.dll", "kernelbase.dll", "msvcrt.dll", "ucrtbase.dll",
    "user32.dll", "gdi32.dll", "advapi32.dll", "ws2_32.dll", "wsock32.dll",
    "shell32.dll", "shlwapi.dll", "ole32.dll", "oleaut32.dll", "version.dll",
    "comctl32.dll", "comdlg32.dll", "winmm.dll", "wininet.dll",
    "myos.dll", "gui.dll", "tls.dll", "win32u.dll", "win32u_myos.dll",
    NULL
};

static ldr_cache_slot_t *ldr_find_slot_by_base(uint64_t base)
{
    size_t capacity = stubs_slot_table_capacity(&ldr_pool);

    for (size_t i = 0; i < capacity; ++i) {
        ldr_cache_slot_t *slot = (ldr_cache_slot_t *)stubs_slot_table_get(&ldr_pool, i);
        if (slot && slot->active && slot->base == base) return slot;
    }
    return NULL;
}

static ldr_cache_slot_t *ldr_alloc_slot(uint64_t base)
{
    size_t capacity;

    if (!stubs_slot_table_ensure(&ldr_pool, LDR_POOL_INITIAL_SLOTS - 1,
                                 LDR_POOL_INITIAL_SLOTS, sizeof(ldr_cache_slot_t)))
        return NULL;
    capacity = stubs_slot_table_capacity(&ldr_pool);
    for (size_t i = 0; i < capacity; ++i) {
        ldr_cache_slot_t *slot = (ldr_cache_slot_t *)stubs_slot_table_get(&ldr_pool, i);
        if (slot && !slot->active) {
            slot->active = 1;
            slot->base = base;
            return slot;
        }
    }
    if (stubs_slot_table_ensure(&ldr_pool, capacity,
                                LDR_POOL_INITIAL_SLOTS, sizeof(ldr_cache_slot_t))) {
        ldr_cache_slot_t *slot = (ldr_cache_slot_t *)stubs_slot_table_get(&ldr_pool, capacity);
        if (slot) {
            slot->active = 1;
            slot->base = base;
            return slot;
        }
    }
    return NULL;
}

/* Fill a pool slot from an already-known module base.
 * Returns a stable LDR entry pointer on success. */
static LDR_MODULE_ENTRY *ldr_populate_entry_from_base(uint64_t base)
{
    ldr_cache_slot_t *slot;
    ULONG size;
    char path_buf[512];
    int path_len;
    const char *bname;
    int blen = 0;
    USHORT full_bytes = 0;
    USHORT base_bytes = 0;

    if (!base) return NULL;
    slot = ldr_find_slot_by_base(base);
    if (slot) return &slot->entry;

    size = ldr_read_size_of_image(base);
    if (!size) size = 0x100000; /* fallback, unlikely but safe */

    memset(path_buf, 0, sizeof(path_buf));
    path_len = myos_get_module_filename(base, path_buf, sizeof(path_buf));
    if (path_len <= 0) return NULL;
    if (path_len >= (int)sizeof(path_buf)) path_len = (int)sizeof(path_buf) - 1;
    path_buf[path_len] = 0;

    slot = ldr_alloc_slot(base);
    if (!slot) return NULL;

    slot->fullname = stubs_ascii_to_wstr_alloc(path_buf, path_len, &full_bytes);
    if (!slot->fullname) {
        memset(slot, 0, sizeof(*slot));
        return NULL;
    }

    bname = path_buf;
    for (int j = 0; j < path_len; j++)
        if (path_buf[j] == '\\' || path_buf[j] == '/')
            bname = &path_buf[j + 1];
    while (bname[blen]) blen++;
    slot->basename = stubs_ascii_to_wstr_alloc(bname, blen, &base_bytes);
    if (!slot->basename) {
        myos_free(slot->fullname);
        memset(slot, 0, sizeof(*slot));
        return NULL;
    }

    memset(&slot->entry, 0, sizeof(slot->entry));
    slot->entry.DllBase     = (void *)(uintptr_t)base;
    slot->entry.EntryPoint  = (void *)(uintptr_t)base; /* not needed by virtual_unwind */
    slot->entry.SizeOfImage = size;
    slot->entry.FullDllName.Buffer        = slot->fullname;
    slot->entry.FullDllName.Length        = full_bytes;
    slot->entry.FullDllName.MaximumLength = (USHORT)(full_bytes + sizeof(WCHAR));
    slot->entry.BaseDllName.Buffer        = slot->basename;
    slot->entry.BaseDllName.Length        = base_bytes;
    slot->entry.BaseDllName.MaximumLength = (USHORT)(base_bytes + sizeof(WCHAR));
    slot->entry.Flags     = 0;   /* NOT LDR_WINE_INTERNAL: these are real PE modules */
    slot->entry.LoadCount = 1;
    return &slot->entry;
}

/* Fill a pool slot for the named module (or for the main EXE if name==NULL).
 * Returns non-zero on success. */
static LDR_MODULE_ENTRY *ldr_populate_entry(const char *name)
{
    uint64_t base = myos_get_module_handle(name);
    return ldr_populate_entry_from_base(base);
}

/* LdrFindEntryForAddress: find the loaded module containing `addr`.
 *   Walks the main EXE + known DLLs and checks whether addr is inside
 *   [DllBase, DllBase + SizeOfImage).
 *   On success, sets *pentry to a pointer to a statically-allocated
 *   LDR_DATA_TABLE_ENTRY describing the module, and returns STATUS_SUCCESS.
 *   On failure, sets *pentry = NULL and returns STATUS_NOT_FOUND (c0000225). */
#ifndef STATUS_NOT_FOUND
#define STATUS_NOT_FOUND ((NTSTATUS)0xC0000225L)
#endif

NTSTATUS __attribute__((stdcall)) LdrFindEntryForAddress(const void *addr, void **pentry)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrFindEntryForAddress");
    DBG_ARG_HEX("addr", addr); DBG_SEP(); DBG_ARG_HEX("pentry", pentry);
    DBG_END_ARGS();
    if (!pentry) return STATUS_INVALID_PARAMETER;
    *pentry = NULL;

    uintptr_t pc = (uintptr_t)addr;
    LDR_MODULE_ENTRY *entry;

    /* Slot 0: main EXE (name = NULL) */
    entry = ldr_populate_entry(NULL);
    if (entry) {
        uintptr_t base = (uintptr_t)entry->DllBase;
        uintptr_t end  = base + entry->SizeOfImage;
        if (pc >= base && pc < end) { *pentry = entry; return STATUS_SUCCESS; }
    }

    /* Slots 1..: each known DLL */
    for (int i = 0; ldr_known_dll_names[i]; i++) {
        entry = ldr_populate_entry(ldr_known_dll_names[i]);
        if (!entry) continue;
        uintptr_t base = (uintptr_t)entry->DllBase;
        uintptr_t end  = base + entry->SizeOfImage;
        if (pc >= base && pc < end) { *pentry = entry; return STATUS_SUCCESS; }
    }

    /* Dynamic LoadLibrary/myos_dlopen modules are not in ldr_known_dll_names.
     * Resource activation contexts call this with the module handle itself, so
     * an exact-base fallback is enough to describe app-local resource DLLs. */
    entry = ldr_populate_entry_from_base((uint64_t)pc);
    if (entry) {
        uintptr_t base = (uintptr_t)entry->DllBase;
        uintptr_t end  = base + entry->SizeOfImage;
        if (pc >= base && pc < end) { *pentry = entry; return STATUS_SUCCESS; }
    }

    return STATUS_NOT_FOUND;
}

/* pBaseThreadInitThunk â€” thread start callback */
static void __attribute__((ms_abi)) default_thread_init_thunk(DWORD unknown, void *start, void *param) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "default_thread_init_thunk");
    DBG_ARG_UINT("unknown", unknown);
    DBG_SEP(); DBG_ARG_HEX("start", start);
    DBG_SEP(); DBG_ARG_HEX("param", param);
    DBG_END_ARGS();
    (void)unknown;
    typedef DWORD (__attribute__((stdcall)) *thread_func_t)(void *);
    thread_func_t func = (thread_func_t)start;
    if (func) func(param);
}
void (__attribute__((ms_abi)) *pBaseThreadInitThunk)(DWORD, void *, void *) = default_thread_init_thunk;

/* =====================================================================
 * Ldr* Loader functions â€” needed by Wine kernelbase loader.c
 * ===================================================================== */

/* LdrAddDllDirectory â€” add a DLL search directory (MyOS has fixed DLL path) */
NTSTATUS __attribute__((stdcall)) LdrAddDllDirectory(void *dir, void **cookie)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrAddDllDirectory"); DBG_ARG_HEX("dir", dir); DBG_SEP(); DBG_ARG_HEX("cookie", cookie); DBG_END_ARGS();
    (void)dir;
    static int dummy_cookie = 1;
    if (cookie) *cookie = &dummy_cookie;
    return STATUS_SUCCESS;
}

/* LdrRemoveDllDirectory â€” remove a DLL search directory */
NTSTATUS __attribute__((stdcall)) LdrRemoveDllDirectory(void *cookie)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrRemoveDllDirectory"); DBG_ARG_HEX("cookie", cookie); DBG_END_ARGS();
    (void)cookie;
    return STATUS_SUCCESS;
}

/* LdrSetDefaultDllDirectories â€” set default DLL search directories */
NTSTATUS __attribute__((stdcall)) LdrSetDefaultDllDirectories(ULONG flags)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrSetDefaultDllDirectories"); DBG_ARG_UINT("flags", flags); DBG_END_ARGS();
    (void)flags;
    return STATUS_SUCCESS;
}

/* LdrDisableThreadCalloutsForDll â€” disable DLL_THREAD_ATTACH/DETACH */
NTSTATUS __attribute__((stdcall)) LdrDisableThreadCalloutsForDll(void *BaseAddress)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrDisableThreadCalloutsForDll"); DBG_ARG_HEX("BaseAddress", BaseAddress); DBG_END_ARGS();
    (void)BaseAddress;
    return STATUS_SUCCESS;
}

/* LdrGetDllFullName â€” get the full path of a loaded DLL */
NTSTATUS __attribute__((stdcall)) LdrGetDllFullName(void *Module, void *FullDllName)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrGetDllFullName"); DBG_ARG_HEX("Module", Module); DBG_SEP(); DBG_ARG_HEX("FullDllName", FullDllName); DBG_END_ARGS();
    (void)Module;
    /* FullDllName is a UNICODE_STRING* */
    typedef struct { unsigned short Length; unsigned short MaximumLength; WCHAR *Buffer; } USTR;
    USTR *ustr = (USTR *)FullDllName;
    if (ustr && ustr->Buffer && ustr->MaximumLength >= 4) {
        /* Return empty path â€” DLL path tracking not implemented */
        ustr->Buffer[0] = 0;
        ustr->Length = 0;
    }
    return STATUS_SUCCESS;
}

/* LdrGetDllHandleEx â€” extended version of LdrGetDllHandle */
NTSTATUS __attribute__((stdcall)) LdrGetDllHandleEx(ULONG flags, const WCHAR *load_path,
    void *reserved, void *name, void **base)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrGetDllHandleEx");
    DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_WSTR("load_path", load_path);
    DBG_SEP(); DBG_ARG_HEX("reserved", reserved);
    DBG_SEP(); DBG_ARG_HEX("name", name);
    DBG_SEP(); DBG_ARG_HEX("base", base);
    DBG_END_ARGS();
    (void)flags; (void)load_path; (void)reserved; (void)name;
    if (base) *base = NULL;
    return STATUS_DLL_NOT_FOUND;
}

/* LdrGetDllPath â€” get DLL search path */
NTSTATUS __attribute__((stdcall)) LdrGetDllPath(const WCHAR *module, ULONG flags,
    WCHAR **path, WCHAR **unknown)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrGetDllPath");
    DBG_ARG_WSTR("module", module);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_WSTR("path", path);
    DBG_SEP(); DBG_ARG_WSTR("unknown", unknown);
    DBG_END_ARGS();
    (void)module; (void)flags;
    /* Return a static search path: "C:\;C:\WINDOWS;C:\WINDOWS\SYSTEM32" */
#if defined(__aarch64__)
    static WCHAR dll_path[] = MYOS_WINE_DLL_PATH_W;
#else
    static WCHAR dll_path[] = { 'C',':','\\',';','C',':','\\','W','I','N','D','O','W','S',';',
        'C',':','\\','W','I','N','D','O','W','S','\\','S','Y','S','T','E','M','3','2',0 };
#endif
    if (path) *path = dll_path;
    if (unknown) *unknown = NULL;
    return STATUS_SUCCESS;
}

/* =====================================================================
 * Nt* functions â€” needed by Wine kernelbase C code
 * ===================================================================== */

/* MemExtendedParameterAddressRequirements (MEM_EXTENDED_PARAMETER type 1 -> MEM_ADDRESS_REQUIREMENTS
 * { LowestStartingAddress, HighestEndingAddress, Alignment }): JavaScriptCore (Bun = claude.exe)
 * reserves its 4 GB structure heap aligned to 4 GB this way, mimalloc its arenas; the parameter
 * used to be ignored, the unaligned result failed JSC's alignment check and the program called
 * abort().  Done like Windows' allocator would: find a hole of size + alignment, release it and
 * reserve the aligned part inside it (a racing thread can take it - then try again). */
#ifndef MEM_TOP_DOWN
#define MEM_TOP_DOWN 0x00100000
#endif
#ifndef MEM_RESERVE
#define MEM_RESERVE 0x00002000
#endif
#ifndef MEM_RELEASE
#define MEM_RELEASE 0x00008000
#endif
#ifndef PAGE_NOACCESS
#define PAGE_NOACCESS 0x01
#endif
#ifndef STATUS_CONFLICTING_ADDRESSES
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xC0000018L)
#endif
static NTSTATUS myos_alloc_with_requirements(HANDLE process, PVOID *base, ULONG_PTR *size, ULONG type,
                                             ULONG protect, uintptr_t lowest, uintptr_t highest,
                                             ULONG_PTR alignment)
{
    extern NTSTATUS __attribute__((stdcall)) NtAllocateVirtualMemory(
        HANDLE, PVOID *, ULONG_PTR, ULONG_PTR *, ULONG, ULONG);
    extern NTSTATUS __attribute__((stdcall)) NtFreeVirtualMemory(HANDLE, PVOID *, ULONG_PTR *, ULONG);
    ULONG_PTR want = (*size + 0xFFF) & ~(ULONG_PTR)0xFFF;
    ULONG_PTR align = alignment > 0x10000 ? alignment : 0x10000;
    ULONG_PTR zero_bits = 0;
    if (alignment & (alignment - 1)) return STATUS_INVALID_PARAMETER;
    if (highest && highest < 0xFFFFFFFFULL) zero_bits = highest;          /* a ZeroBits mask: the limit */
    for (int attempt = 0; attempt < 8; attempt++) {
        PVOID probe = NULL, aligned;
        ULONG_PTR probe_size = want + align, sz = want, zero = 0;
        uintptr_t a;
        NTSTATUS st = NtAllocateVirtualMemory(process, &probe, zero_bits, &probe_size,
                                              MEM_RESERVE | (type & MEM_TOP_DOWN), PAGE_NOACCESS);
        if (st != STATUS_SUCCESS) return st;
        a = ((uintptr_t)probe + align - 1) & ~(uintptr_t)(align - 1);
        if (lowest && a < lowest) a = (lowest + align - 1) & ~(uintptr_t)(align - 1);
        NtFreeVirtualMemory(process, &probe, &zero, MEM_RELEASE);
        if ((highest && a + want - 1 > highest) || a + want > (uintptr_t)probe + probe_size) {
            if (attempt == 7) return STATUS_NO_MEMORY;
            continue;
        }
        aligned = (PVOID)a;
        st = NtAllocateVirtualMemory(process, &aligned, 0, &sz, type & ~MEM_TOP_DOWN, protect);
        if (st == STATUS_SUCCESS) { *base = aligned; *size = sz; return st; }
        if (st != STATUS_CONFLICTING_ADDRESSES) return st;
    }
    return STATUS_NO_MEMORY;
}

/* MEM_ADDRESS_REQUIREMENTS with an address range (LowestStartingAddress / HighestEndingAddress):
 * the Cygwin / MSYS2 runtime puts every thread stack - the main thread's too - into
 * 0x600000000..0x7FFFFFFFF this way (VirtualAlloc2, MEM_TOP_DOWN, 1 MB alignment), so that a
 * fork()ed child can reserve the same addresses.  The probe above reserves wherever this
 * process allocates and only then looks at the range, so it never landed inside it: the
 * request failed, Cygwin kept the main thread on the stack the kernel had placed at random,
 * and the child of a fork could not take over the parent's stack.  Here the range itself is
 * searched: candidates from its top (MEM_TOP_DOWN) or bottom in steps of the alignment, a taken
 * candidate skips the allocation that holds it (NtQueryVirtualMemory). */
static NTSTATUS myos_alloc_in_range(HANDLE process, PVOID *base, ULONG_PTR *size, ULONG type,
                                    ULONG protect, uintptr_t lowest, uintptr_t highest,
                                    ULONG_PTR alignment)
{
    extern NTSTATUS __attribute__((stdcall)) NtAllocateVirtualMemory(
        HANDLE, PVOID *, ULONG_PTR, ULONG_PTR *, ULONG, ULONG);
    extern NTSTATUS __attribute__((stdcall)) NtQueryVirtualMemory(
        HANDLE, PVOID, ULONG, PVOID, ULONG_PTR, ULONG_PTR *);
    struct { void *base, *alloc_base; ULONG alloc_prot; USHORT part; ULONG_PTR size;
             ULONG state, prot, type; } mbi;     /* MEMORY_BASIC_INFORMATION (64-bit) */
    ULONG_PTR want = (*size + 0xFFF) & ~(ULONG_PTR)0xFFF;
    ULONG_PTR align = alignment > 0x10000 ? alignment : 0x10000;
    int top_down = (type & MEM_TOP_DOWN) != 0;
    uintptr_t a;
    int attempt;

    if (alignment & (alignment - 1)) return STATUS_INVALID_PARAMETER;
    if (!want) return STATUS_INVALID_PARAMETER;
    if (lowest < 0x10000) lowest = 0x10000;
    if (!highest || highest > 0x7FFFFFFEFFFFULL) highest = 0x7FFFFFFEFFFFULL;
    if (highest < lowest || highest - lowest + 1 < want) return STATUS_NO_MEMORY;
    if (top_down) a = (highest + 1 - want) & ~(uintptr_t)(align - 1);
    else a = (lowest + align - 1) & ~(uintptr_t)(align - 1);
    for (attempt = 0; attempt < 4096; attempt++) {
        PVOID p;
        ULONG_PTR sz = want;
        NTSTATUS st;
        ULONG_PTR ret = 0;

        if (a < lowest || a + want - 1 > highest || a + want < a) return STATUS_NO_MEMORY;
        p = (PVOID)a;
        st = NtAllocateVirtualMemory(process, &p, 0, &sz, type & ~MEM_TOP_DOWN, protect);
        if (st == STATUS_SUCCESS) { *base = p; *size = sz; return st; }
        if (st != STATUS_CONFLICTING_ADDRESSES && st != STATUS_NO_MEMORY &&
            st != (NTSTATUS)0xC0000045L /* STATUS_INVALID_PAGE_PROTECTION */ &&
            st != (NTSTATUS)0xC000000DL /* STATUS_INVALID_PARAMETER */)
            return st;
        /* skip what holds the candidate: below its allocation (top-down) or behind it */
        memset(&mbi, 0, sizeof(mbi));
        if (NtQueryVirtualMemory(process, (PVOID)a, 0 /* MemoryBasicInformation */, &mbi,
                                 sizeof(mbi), &ret) == STATUS_SUCCESS && mbi.state != 0x10000 /* MEM_FREE */) {
            if (top_down) {
                uintptr_t below = mbi.alloc_base ? (uintptr_t)mbi.alloc_base : (uintptr_t)mbi.base;
                if (below < want) return STATUS_NO_MEMORY;
                below = (below - want) & ~(uintptr_t)(align - 1);
                a = below < a ? below : a - align;
            } else {
                uintptr_t behind = (uintptr_t)mbi.base + mbi.size;
                behind = (behind + align - 1) & ~(uintptr_t)(align - 1);
                a = behind > a ? behind : a + align;
            }
        }
        else a = top_down ? a - align : a + align;
    }
    return STATUS_NO_MEMORY;
}

/* NtAllocateVirtualMemoryEx — extended version (address requirements honoured, other params ignored) */
NTSTATUS __attribute__((stdcall)) NtAllocateVirtualMemoryEx(
    HANDLE ProcessHandle, PVOID *BaseAddress, ULONG_PTR *RegionSize,
    ULONG AllocationType, ULONG Protect, void *ExtendedParameters, ULONG ParameterCount)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAllocateVirtualMemoryEx");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_UINT("AllocationType", AllocationType);
    DBG_SEP(); DBG_ARG_UINT("Protect", Protect);
    DBG_SEP(); DBG_ARG_HEX("ExtendedParameters", ExtendedParameters);
    DBG_SEP(); DBG_ARG_UINT("ParameterCount", ParameterCount);
    DBG_END_ARGS();
    (void)ExtendedParameters; (void)ParameterCount;
    if (AllocationType & (0x00040000 /* MEM_RESERVE_PLACEHOLDER */ | 0x00004000 /* MEM_REPLACE_PLACEHOLDER */)) {
        extern NTSTATUS ntdll_myos_placeholder_allocate(HANDLE, PVOID *, ULONG_PTR *, ULONG, ULONG);
        return ntdll_myos_placeholder_allocate(ProcessHandle, BaseAddress, RegionSize, AllocationType, Protect);
    }
    {
        /* MEM_EXTENDED_PARAMETER = { Type (low 8 bits) | Reserved, value }: 16 bytes each */
        const unsigned long long *ep = (const unsigned long long *)ExtendedParameters;
        const struct { void *lowest, *highest; ULONG_PTR alignment; } *req = NULL;
        for (ULONG i = 0; ep && i < ParameterCount; i++)
            if ((ep[i * 2] & 0xff) == 1 /* MemExtendedParameterAddressRequirements */ && ep[i * 2 + 1])
                req = (const void *)(uintptr_t)ep[i * 2 + 1];
        if (req && BaseAddress && !*BaseAddress && RegionSize && *RegionSize && req->lowest)
            return myos_alloc_in_range(ProcessHandle, BaseAddress, RegionSize, AllocationType, Protect,
                                       (uintptr_t)req->lowest, (uintptr_t)req->highest, req->alignment);
        if (req && BaseAddress && !*BaseAddress && RegionSize && *RegionSize &&
            (req->alignment > 0x10000 || req->lowest || req->highest))
            return myos_alloc_with_requirements(ProcessHandle, BaseAddress, RegionSize, AllocationType, Protect,
                                                (uintptr_t)req->lowest, (uintptr_t)req->highest, req->alignment);
    }
    /* Forward to NtAllocateVirtualMemory */
    extern NTSTATUS __attribute__((stdcall)) NtAllocateVirtualMemory(
        HANDLE, PVOID *, ULONG_PTR, ULONG_PTR *, ULONG, ULONG);
#ifdef MYOS_ARM64EC
    {
        /* MEM_EXTENDED_PARAMETER { Type : 8, Reserved : 56; ULONG64 value }: attribute flags
         * (type 5) with MEM_EXTENDED_PARAMETER_EC_CODE (0x40) = memory for ARM64EC code, which
         * the x86-64 emulator asks for its translated code */
        extern void myos_ec_mark_code(void *base, size_t size);
        NTSTATUS st = NtAllocateVirtualMemory(ProcessHandle, BaseAddress, 0, RegionSize, AllocationType, Protect);
        const unsigned long long *ep = (const unsigned long long *)ExtendedParameters;
        if (!st && ep && BaseAddress && RegionSize)
            for (ULONG i = 0; i < ParameterCount; i++)
                if ((ep[i * 2] & 0xff) == 5 && (ep[i * 2 + 1] & 0x40)) myos_ec_mark_code(*BaseAddress, *RegionSize);
        return st;
    }
#else
    return NtAllocateVirtualMemory(ProcessHandle, BaseAddress, 0, RegionSize,
                                    AllocationType, Protect);
#endif
}

/* NtMapViewOfSectionEx â€” extended version (ignore extended params) */
NTSTATUS __attribute__((stdcall)) NtMapViewOfSectionEx(
    HANDLE SectionHandle, HANDLE ProcessHandle, PVOID *BaseAddress,
    void *SectionOffset, ULONG_PTR *ViewSize, ULONG AllocationType,
    ULONG Protect, void *ExtendedParameters, ULONG ParameterCount)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtMapViewOfSectionEx");
    DBG_ARG_HEX("SectionHandle", SectionHandle);
    DBG_SEP(); DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("SectionOffset", SectionOffset);
    DBG_SEP(); DBG_ARG_HEX("ViewSize", ViewSize);
    DBG_SEP(); DBG_ARG_UINT("AllocationType", AllocationType);
    DBG_SEP(); DBG_ARG_UINT("Protect", Protect);
    DBG_SEP(); DBG_ARG_HEX("ExtendedParameters", ExtendedParameters);
    DBG_SEP(); DBG_ARG_UINT("ParameterCount", ParameterCount);
    DBG_END_ARGS();
    (void)ExtendedParameters; (void)ParameterCount;
    extern NTSTATUS __attribute__((stdcall)) NtMapViewOfSection(
        HANDLE, HANDLE, PVOID *, ULONG_PTR, ULONG_PTR, void *, ULONG_PTR *, ULONG, ULONG, ULONG);
    return NtMapViewOfSection(SectionHandle, ProcessHandle, BaseAddress,
                               0, 0, SectionOffset, ViewSize, 1,
                               AllocationType & (0x00100000 /* MEM_TOP_DOWN */ | 0x00004000 /* MEM_REPLACE_PLACEHOLDER */),
                               Protect);
}

/* NtUnmapViewOfSectionEx â€” extended version */
NTSTATUS __attribute__((stdcall)) NtUnmapViewOfSectionEx(
    HANDLE ProcessHandle, PVOID BaseAddress, ULONG Flags)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtUnmapViewOfSectionEx");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_END_ARGS();
    extern NTSTATUS ntdll_myos_unmap_view_ex(HANDLE, PVOID, ULONG);
    return ntdll_myos_unmap_view_ex(ProcessHandle, BaseAddress, Flags);
}

/* NtCreateSectionEx â€” extended version (ignore extended params) */
NTSTATUS __attribute__((stdcall)) NtCreateSectionEx(
    HANDLE *SectionHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes,
    void *MaximumSize, ULONG SectionPageProtection, ULONG AllocationAttributes,
    HANDLE FileHandle, void *ExtendedParameters, ULONG ParameterCount)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateSectionEx");
    DBG_ARG_HEX("SectionHandle", SectionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("MaximumSize", MaximumSize);
    DBG_SEP(); DBG_ARG_UINT("SectionPageProtection", SectionPageProtection);
    DBG_SEP(); DBG_ARG_UINT("AllocationAttributes", AllocationAttributes);
    DBG_SEP(); DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("ExtendedParameters", ExtendedParameters);
    DBG_SEP(); DBG_ARG_UINT("ParameterCount", ParameterCount);
    DBG_END_ARGS();
    (void)ExtendedParameters; (void)ParameterCount;
    extern NTSTATUS __attribute__((stdcall)) NtCreateSection(
        HANDLE *, ACCESS_MASK, void *, void *, ULONG, ULONG, HANDLE);
    return NtCreateSection(SectionHandle, DesiredAccess, ObjectAttributes,
                            MaximumSize, SectionPageProtection, AllocationAttributes, FileHandle);
}

/* NtAdjustGroupsToken â€” adjust token groups (no-op) */
NTSTATUS __attribute__((stdcall)) NtAdjustGroupsToken(
    HANDLE TokenHandle, BOOL ResetToDefault, void *NewState,
    ULONG BufferLength, void *PreviousState, ULONG *ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAdjustGroupsToken");
    DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_SEP(); DBG_ARG_UINT("ResetToDefault", ResetToDefault);
    DBG_SEP(); DBG_ARG_HEX("NewState", NewState);
    DBG_SEP(); DBG_ARG_UINT("BufferLength", BufferLength);
    DBG_SEP(); DBG_ARG_HEX("PreviousState", PreviousState);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    (void)TokenHandle; (void)ResetToDefault; (void)NewState;
    (void)BufferLength; (void)PreviousState;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_SUCCESS;
}

/* NtAllocateLocallyUniqueId â€” allocate a LUID */
NTSTATUS __attribute__((stdcall)) NtAllocateLocallyUniqueId(void *Luid)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAllocateLocallyUniqueId"); DBG_ARG_HEX("Luid", Luid); DBG_END_ARGS();
    static volatile long luid_counter = 1000;
    typedef struct { ULONG LowPart; long HighPart; } LUID;
    if (!Luid) return STATUS_INVALID_PARAMETER;
    LUID *luid = (LUID *)Luid;
    /* Simple atomic increment */
    luid->LowPart = __sync_fetch_and_add(&luid_counter, 1);
    luid->HighPart = 0;
    return STATUS_SUCCESS;
}

/* NtQueueApcThreadEx2 â€” rarely used, stub */
extern NTSTATUS ntdll_myos_queue_apc_thread_ex2_internal(
    HANDLE ThreadHandle, HANDLE ReserveHandle, ULONG Flags,
    void *ApcRoutine, PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3);

NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx2(
    HANDLE ThreadHandle, HANDLE ReserveHandle, ULONG Flags,
    void *ApcRoutine, PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueueApcThreadEx2");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("ReserveHandle", ReserveHandle);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("SystemArgument1", SystemArgument1);
    DBG_SEP(); DBG_ARG_HEX("SystemArgument2", SystemArgument2);
    DBG_SEP(); DBG_ARG_HEX("SystemArgument3", SystemArgument3);
    DBG_END_ARGS();
    return ntdll_myos_queue_apc_thread_ex2_internal(ThreadHandle, ReserveHandle, Flags,
                                                    ApcRoutine, SystemArgument1,
                                                    SystemArgument2, SystemArgument3);
}

/* NtConvertBetweenAuxiliaryCounterAndPerformanceCounter */
NTSTATUS __attribute__((stdcall)) NtConvertBetweenAuxiliaryCounterAndPerformanceCounter(
    ULONG Direction, void *AuxValue, void *PerfValue, void *ConversionError)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtConvertBetweenAuxiliaryCounterAndPerformanceCounter");
    DBG_ARG_UINT("Direction", Direction);
    DBG_SEP(); DBG_ARG_HEX("AuxValue", AuxValue);
    DBG_SEP(); DBG_ARG_HEX("PerfValue", PerfValue);
    DBG_SEP(); DBG_ARG_HEX("ConversionError", ConversionError);
    DBG_END_ARGS();
    (void)Direction; (void)AuxValue; (void)PerfValue; (void)ConversionError;
    return STATUS_NOT_SUPPORTED;
}

/* =====================================================================
 * Etw* Event Tracing â€” all no-op stubs (needed as spec forwarders)
 * ===================================================================== */
ULONG __attribute__((stdcall)) EtwEventActivityIdControl(ULONG code, void *guid) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventActivityIdControl"); DBG_ARG_UINT("code", code); DBG_SEP(); DBG_ARG_HEX("guid", guid); DBG_END_ARGS();
    (void)code; (void)guid; return 0;
}
ULONG __attribute__((stdcall)) EtwEventEnabled(unsigned long long handle, void *desc) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventEnabled"); DBG_ARG_HEX("handle", handle); DBG_SEP(); DBG_ARG_HEX("desc", desc); DBG_END_ARGS();
    (void)handle; (void)desc; return 0;
}
ULONG __attribute__((stdcall)) EtwEventProviderEnabled(unsigned long long handle, ULONG level, unsigned long long keyword) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventProviderEnabled");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_UINT("level", level);
    DBG_SEP(); DBG_ARG_HEX("keyword", keyword);
    DBG_END_ARGS();
    (void)handle; (void)level; (void)keyword; return 0;
}
ULONG __attribute__((stdcall)) EtwEventRegister(void *guid, void *callback, void *ctx, unsigned long long *handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventRegister");
    DBG_ARG_HEX("guid", guid);
    DBG_SEP(); DBG_ARG_HEX("callback", callback);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("handle", handle);
    DBG_END_ARGS();
    (void)guid; (void)callback; (void)ctx;
    if (handle) *handle = 0;
    return 0;
}
ULONG __attribute__((stdcall)) EtwEventSetInformation(unsigned long long handle, ULONG cls, void *info, ULONG len) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventSetInformation");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_UINT("cls", cls);
    DBG_SEP(); DBG_ARG_HEX("info", info);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_END_ARGS();
    (void)handle; (void)cls; (void)info; (void)len; return 0;
}
ULONG __attribute__((stdcall)) EtwEventUnregister(unsigned long long handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventUnregister"); DBG_ARG_HEX("handle", handle); DBG_END_ARGS();
    (void)handle; return 0;
}
ULONG __attribute__((stdcall)) EtwEventWrite(unsigned long long handle, void *desc, ULONG count, void *data) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventWrite");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_HEX("desc", desc);
    DBG_SEP(); DBG_ARG_UINT("count", count);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_END_ARGS();
    (void)handle; (void)desc; (void)count; (void)data; return 0;
}
ULONG __attribute__((stdcall)) EtwEventWriteFull(unsigned long long handle, void *desc, USHORT flag, void *guid, void *rguid, ULONG count, void *data) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventWriteFull");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_HEX("desc", desc);
    DBG_SEP(); DBG_ARG_UINT("flag", flag);
    DBG_SEP(); DBG_ARG_HEX("guid", guid);
    DBG_SEP(); DBG_ARG_HEX("rguid", rguid);
    DBG_SEP(); DBG_ARG_UINT("count", count);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_END_ARGS();
    (void)handle; (void)desc; (void)flag; (void)guid; (void)rguid; (void)count; (void)data; return 0;
}
ULONG __attribute__((stdcall)) EtwEventWriteString(unsigned long long handle, ULONG level, unsigned long long keyword, const WCHAR *str) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventWriteString");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_UINT("level", level);
    DBG_SEP(); DBG_ARG_HEX("keyword", keyword);
    DBG_SEP(); DBG_ARG_WSTR("str", str);
    DBG_END_ARGS();
    (void)handle; (void)level; (void)keyword; (void)str; return 0;
}
ULONG __attribute__((stdcall)) EtwEventWriteTransfer(unsigned long long handle, void *desc, void *guid, void *rguid, ULONG count, void *data) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwEventWriteTransfer");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_HEX("desc", desc);
    DBG_SEP(); DBG_ARG_HEX("guid", guid);
    DBG_SEP(); DBG_ARG_HEX("rguid", rguid);
    DBG_SEP(); DBG_ARG_UINT("count", count);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_END_ARGS();
    (void)handle; (void)desc; (void)guid; (void)rguid; (void)count; (void)data; return 0;
}
ULONG __attribute__((stdcall)) EtwGetTraceEnableFlags(unsigned long long handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwGetTraceEnableFlags"); DBG_ARG_HEX("handle", handle); DBG_END_ARGS();
    (void)handle; return 0;
}
ULONG __attribute__((stdcall)) EtwGetTraceEnableLevel(unsigned long long handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwGetTraceEnableLevel"); DBG_ARG_HEX("handle", handle); DBG_END_ARGS();
    (void)handle; return 0;
}
unsigned long long __attribute__((stdcall)) EtwGetTraceLoggerHandle(void *buf) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwGetTraceLoggerHandle"); DBG_ARG_HEX("buf", buf); DBG_END_ARGS();
    (void)buf; return 0;
}
ULONG __attribute__((stdcall)) EtwLogTraceEvent(unsigned long long handle, void *trace) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwLogTraceEvent"); DBG_ARG_HEX("handle", handle); DBG_SEP(); DBG_ARG_HEX("trace", trace); DBG_END_ARGS();
    (void)handle; (void)trace; return 0;
}
ULONG __attribute__((stdcall)) EtwRegisterTraceGuidsA(void *cb, void *ctx, void *guid, ULONG count, void *list, const char *mof, const char *res, unsigned long long *handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwRegisterTraceGuidsA");
    DBG_ARG_HEX("cb", cb);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("guid", guid);
    DBG_SEP(); DBG_ARG_UINT("count", count);
    DBG_SEP(); DBG_ARG_HEX("list", list);
    DBG_SEP(); DBG_ARG_STR("mof", mof);
    DBG_SEP(); DBG_ARG_STR("res", res);
    DBG_SEP(); DBG_ARG_HEX("handle", handle);
    DBG_END_ARGS();
    (void)cb; (void)ctx; (void)guid; (void)count; (void)list; (void)mof; (void)res;
    if (handle) *handle = 0;
    return 0;
}
ULONG __attribute__((stdcall)) EtwRegisterTraceGuidsW(void *cb, void *ctx, void *guid, ULONG count, void *list, const WCHAR *mof, const WCHAR *res, unsigned long long *handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwRegisterTraceGuidsW");
    DBG_ARG_HEX("cb", cb);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("guid", guid);
    DBG_SEP(); DBG_ARG_UINT("count", count);
    DBG_SEP(); DBG_ARG_HEX("list", list);
    DBG_SEP(); DBG_ARG_WSTR("mof", mof);
    DBG_SEP(); DBG_ARG_WSTR("res", res);
    DBG_SEP(); DBG_ARG_HEX("handle", handle);
    DBG_END_ARGS();
    (void)cb; (void)ctx; (void)guid; (void)count; (void)list; (void)mof; (void)res;
    if (handle) *handle = 0;
    return 0;
}
ULONG __attribute__((stdcall)) EtwTraceMessage(unsigned long long handle, ULONG flags, void *guid, USHORT num, ...) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwTraceMessage");
    DBG_ARG_HEX("handle", handle);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("guid", guid);
    DBG_SEP(); DBG_ARG_UINT("num", num);
    DBG_END_ARGS();
    (void)handle; (void)flags; (void)guid; (void)num; return 0;
}
ULONG __attribute__((stdcall)) EtwUnregisterTraceGuids(unsigned long long handle) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "EtwUnregisterTraceGuids"); DBG_ARG_HEX("handle", handle); DBG_END_ARGS();
    (void)handle; return 0;
}

/* =====================================================================
 * Misc spec forwarder stubs
 * ===================================================================== */

/* RtlCopyMemoryNonTemporal â€” same as memcpy */
void __attribute__((cdecl)) RtlCopyMemoryNonTemporal(void *dst, const void *src, ULONG_PTR len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCopyMemoryNonTemporal");
    DBG_ARG_HEX("dst", dst);
    DBG_SEP(); DBG_ARG_HEX("src", src);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_END_ARGS();
    memcpy(dst, src, len);
}

/* RtlDecodeSystemPointer / RtlEncodeSystemPointer â€” identity (no encoding on MyOS) */
PVOID __attribute__((stdcall)) RtlDecodeSystemPointer(PVOID ptr) { return ptr; }
PVOID __attribute__((stdcall)) RtlEncodeSystemPointer(PVOID ptr) { return ptr; }

/* RtlInterlockedCompareExchange64 â€” 64-bit CAS */
long long __attribute__((stdcall)) RtlInterlockedCompareExchange64(
    volatile long long *dest, long long exchange, long long comparand)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInterlockedCompareExchange64");
    DBG_ARG_HEX("dest", dest);
    DBG_SEP(); DBG_ARG_HEX("exchange", exchange);
    DBG_SEP(); DBG_ARG_HEX("comparand", comparand);
    DBG_END_ARGS();
    return __sync_val_compare_and_swap(dest, comparand, exchange);
}

/* RtlRestoreLastWin32Error â€” set last error from RTL */
void __attribute__((stdcall)) RtlRestoreLastWin32Error(ULONG error)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlRestoreLastWin32Error"); DBG_ARG_UINT("error", error); DBG_END_ARGS();
    extern void __attribute__((stdcall)) RtlSetLastWin32Error(ULONG);
    RtlSetLastWin32Error(error);
}

/* NtAuthoritySid â€” global SID identifier authority {0,0,0,0,0,5} */
typedef struct {
    unsigned char Value[6];
} SID_IDENTIFIER_AUTHORITY;

SID_IDENTIFIER_AUTHORITY NtAuthoritySid = {{0,0,0,0,0,5}};

/* NLS globals â€” defined here as defaults, locale.c may override via link order */
unsigned int NlsAnsiCodePage = 1252;
unsigned char NlsMbCodePageTag = 0;
unsigned char NlsMbOemCodePageTag = 0;

/* RtlGetLocaleFileMappingAddress â€” needed by locale.c's locale_init() */
NTSTATUS __attribute__((stdcall)) RtlGetLocaleFileMappingAddress(
    void **BaseAddress, ULONG *DefaultLocaleId, void *DefaultCasingTableSize)
{
    static void *cached_base;
    static ULONG cached_lcid;
    static LARGE_INTEGER_S cached_size;
    static volatile int locale_map_lock;
    LARGE_INTEGER_S size = {0};
    NTSTATUS status = STATUS_SUCCESS;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGetLocaleFileMappingAddress");
    DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("DefaultLocaleId", DefaultLocaleId);
    DBG_SEP(); DBG_ARG_HEX("DefaultCasingTableSize", DefaultCasingTableSize);
    DBG_END_ARGS();

    if (!BaseAddress || !DefaultLocaleId) return STATUS_INVALID_PARAMETER;

    while (__sync_lock_test_and_set(&locale_map_lock, 1)) myos_task_yield();
    if (!cached_base)
    {
        status = NtInitializeNlsFiles(&cached_base, &cached_lcid, &size);
        if (status == STATUS_SUCCESS) cached_size = size;
    }
    if (status == STATUS_SUCCESS)
    {
        *BaseAddress = cached_base;
        *DefaultLocaleId = cached_lcid;
        if (DefaultCasingTableSize) *(LARGE_INTEGER_S *)DefaultCasingTableSize = cached_size;
    }
    __sync_lock_release(&locale_map_lock);
    return status;
}

/* RtlInitNlsTables â€” real implementation in Wine's locale.c (linked first, wins) */
