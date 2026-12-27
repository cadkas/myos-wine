/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_debug.h"
#include "dll_debug.h"

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
extern int ntdll_myos_current_process_id(void);
extern int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out);
extern void ntdll_myos_deliver_pending_apcs(void);
extern int ntdll_myos_has_pending_apc(void);
extern void *ntdll_myos_query_process_image_base(int pid);
extern NTSTATUS __stdcall NtAccessCheck(PVOID SecurityDescriptor, HANDLE ClientToken,
                                        ACCESS_MASK DesiredAccess, PVOID GenericMapping,
                                        PVOID PrivilegeSet, ULONG *PrivilegeSetLength,
                                        ACCESS_MASK *GrantedAccess, NTSTATUS *AccessStatus);
extern NTSTATUS __stdcall NtQueryInformationThread(HANDLE ThreadHandle, THREADINFOCLASS ThreadInformationClass,
                                                   PVOID ThreadInformation, ULONG ThreadInformationLength,
                                                   ULONG *ReturnLength);
extern NTSTATUS __stdcall RtlSetSecurityObject(ULONG info, void *mod, void **obj,
                                               void *genmap, void *token);
extern NTSTATUS __stdcall RtlDeleteSecurityObject(void **obj);
extern void ntdll_myos_debug_mark_process_flags(int pid, ULONG debug_flags);

#define MYOS_NT_DEBUG_HANDLE_BASE   0x23000000
#define DEBUG_OBJECT_INITIAL_SLOTS  32
#define DEBUG_HANDLE_INITIAL_SLOTS  64
#define DEBUG_ATTACHMENT_INITIAL_SLOTS 32
#define DEBUG_EVENT_INITIAL_SLOTS   16

#define DEBUG_KILL_ON_CLOSE 0x1u
#define DebugObjectKillProcessOnExitInformation 1
#define MaxDebugObjectInfoClass 2
#define DEBUG_READ_EVENT           0x0001u
#define DEBUG_PROCESS_ASSIGN       0x0002u
#define DEBUG_SET_INFORMATION      0x0004u
#define DEBUG_QUERY_INFORMATION    0x0008u
#define READ_CONTROL               0x00020000u
#define STANDARD_RIGHTS_REQUIRED   0x000f0000u
#define STANDARD_RIGHTS_READ       READ_CONTROL
#define STANDARD_RIGHTS_WRITE      READ_CONTROL
#define STANDARD_RIGHTS_EXECUTE    READ_CONTROL
#define SYNCHRONIZE                0x00100000u
#ifndef GENERIC_READ
#define GENERIC_READ               0x80000000u
#endif
#ifndef GENERIC_WRITE
#define GENERIC_WRITE              0x40000000u
#endif
#define GENERIC_EXECUTE            0x20000000u
#define GENERIC_ALL                0x10000000u
#define MAXIMUM_ALLOWED            0x02000000u
#define DEBUG_ALL_ACCESS           (STANDARD_RIGHTS_REQUIRED | SYNCHRONIZE | 0x0fu)
#define OWNER_SECURITY_INFORMATION 0x00000001u
#define GROUP_SECURITY_INFORMATION 0x00000002u
#define DACL_SECURITY_INFORMATION  0x00000004u
#define SACL_SECURITY_INFORMATION  0x00000008u
#define BASIC_SECURITY_INFORMATION_MASK \
    (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | \
     DACL_SECURITY_INFORMATION | SACL_SECURITY_INFORMATION)
#define CURRENT_EFFECTIVE_TOKEN_PSEUDO_VALUE ((intptr_t)~(uintptr_t)5u)

#define STATUS_PORT_ALREADY_SET      ((NTSTATUS)0xC0000048L)
#ifndef STATUS_PORT_NOT_SET
#define STATUS_PORT_NOT_SET          ((NTSTATUS)0xC0000353L)
#endif
#define STATUS_DEBUGGER_INACTIVE     ((NTSTATUS)0xC0000354L)
#define STATUS_BREAKPOINT            ((NTSTATUS)0x80000003L)
#ifndef STATUS_SINGLE_STEP
#define STATUS_SINGLE_STEP           ((NTSTATUS)0x80000004L)
#endif
#ifndef STATUS_DATATYPE_MISALIGNMENT
#define STATUS_DATATYPE_MISALIGNMENT ((NTSTATUS)0x80000002L)
#endif
#ifndef DBG_EXCEPTION_HANDLED
#define DBG_EXCEPTION_HANDLED        ((NTSTATUS)0x00010001L)
#endif
#ifndef DBG_CONTINUE
#define DBG_CONTINUE                 ((NTSTATUS)0x00010002L)
#endif
#ifndef DBG_REPLY_LATER
#define DBG_REPLY_LATER              ((NTSTATUS)0x40010001L)
#endif
#ifndef DBG_EXCEPTION_NOT_HANDLED
#define DBG_EXCEPTION_NOT_HANDLED    ((NTSTATUS)0x80010001L)
#endif
#ifndef ThreadQuerySetWin32StartAddress
#define ThreadQuerySetWin32StartAddress 9
#endif

#define DbgIdle                      0
#define DbgReplyPending              1
#define DbgCreateThreadStateChange   2
#define DbgCreateProcessStateChange  3
#define DbgExitThreadStateChange     4
#define DbgExitProcessStateChange    5
#define DbgExceptionStateChange      6
#define DbgBreakpointStateChange     7
#define DbgSingleStepStateChange     8
#define DbgLoadDllStateChange        9
#define DbgUnloadDllStateChange      10

typedef UCHAR BOOLEAN;

typedef struct _EXCEPTION_RECORD_NPF {
    ULONG ExceptionCode;
    ULONG ExceptionFlags;
    struct _EXCEPTION_RECORD_NPF *ExceptionRecord;
    PVOID ExceptionAddress;
    ULONG NumberParameters;
    uintptr_t ExceptionInformation[15];
} EXCEPTION_RECORD_NPF;

typedef struct _DBGKM_EXCEPTION_NPF {
    EXCEPTION_RECORD_NPF ExceptionRecord;
    ULONG FirstChance;
} DBGKM_EXCEPTION_NPF;

typedef struct _DBGKM_CREATE_THREAD_NPF {
    ULONG SubSystemKey;
    PVOID StartAddress;
} DBGKM_CREATE_THREAD_NPF;

typedef struct _DBGKM_CREATE_PROCESS_NPF {
    ULONG SubSystemKey;
    HANDLE FileHandle;
    PVOID BaseOfImage;
    ULONG DebugInfoFileOffset;
    ULONG DebugInfoSize;
    DBGKM_CREATE_THREAD_NPF InitialThread;
} DBGKM_CREATE_PROCESS_NPF;

typedef struct _DBGKM_EXIT_THREAD_NPF {
    NTSTATUS ExitStatus;
} DBGKM_EXIT_THREAD_NPF;

typedef struct _DBGKM_EXIT_PROCESS_NPF {
    NTSTATUS ExitStatus;
} DBGKM_EXIT_PROCESS_NPF;

typedef struct _DBGKM_LOAD_DLL_NPF {
    HANDLE FileHandle;
    PVOID BaseOfDll;
    ULONG DebugInfoFileOffset;
    ULONG DebugInfoSize;
    PVOID NamePointer;
} DBGKM_LOAD_DLL_NPF;

typedef struct _DBGKM_UNLOAD_DLL_NPF {
    PVOID BaseAddress;
} DBGKM_UNLOAD_DLL_NPF;

typedef struct _DBGUI_CREATE_THREAD_NPF {
    HANDLE HandleToThread;
    DBGKM_CREATE_THREAD_NPF NewThread;
} DBGUI_CREATE_THREAD_NPF;

typedef struct _DBGUI_CREATE_PROCESS_NPF {
    HANDLE HandleToProcess;
    HANDLE HandleToThread;
    DBGKM_CREATE_PROCESS_NPF NewProcess;
} DBGUI_CREATE_PROCESS_NPF;

typedef struct _DBGUI_WAIT_STATE_CHANGE_NPF {
    ULONG NewState;
    CLIENT_ID AppClientId;
    union {
        DBGKM_EXCEPTION_NPF Exception;
        DBGUI_CREATE_THREAD_NPF CreateThread;
        DBGUI_CREATE_PROCESS_NPF CreateProcessInfo;
        DBGKM_EXIT_THREAD_NPF ExitThread;
        DBGKM_EXIT_PROCESS_NPF ExitProcess;
        DBGKM_LOAD_DLL_NPF LoadDll;
        DBGKM_UNLOAD_DLL_NPF UnloadDll;
    } StateInfo;
} DBGUI_WAIT_STATE_CHANGE_NPF;

typedef struct debug_attachment
{
    int used;
    int pid;
    int tid;
    HANDLE process_handle;
    HANDLE thread_handle;
} debug_attachment_t;

typedef struct debug_object
{
    int used;
    char name[128];
    ULONG handle_count;
    ULONG flags;
    void *sd;
    debug_attachment_t *attachments;
    size_t attachment_capacity;
    DBGUI_WAIT_STATE_CHANGE_NPF *events;
    size_t event_capacity;
    int event_head;
    int event_tail;
    int event_count;
    DBGUI_WAIT_STATE_CHANGE_NPF *delayed_events;
    size_t delayed_capacity;
    int delayed_count;
    int outstanding_valid;
    DBGUI_WAIT_STATE_CHANGE_NPF outstanding;
    int continue_valid;
    CLIENT_ID continue_client;
    NTSTATUS continue_status;
} debug_object_t;

typedef struct debug_handle
{
    int used;
    HANDLE handle;
    int inherit;
    ACCESS_MASK granted_access;
    debug_object_t *obj;
} debug_handle_t;

static ntdll_myos_slot_table_t g_debug_objects;
static ntdll_myos_slot_table_t g_debug_handles;
static volatile LONG g_debug_lock = 0;
static uintptr_t g_next_debug_handle = MYOS_NT_DEBUG_HANDLE_BASE;

typedef struct _GENERIC_MAPPING_NPF {
    ACCESS_MASK GenericRead;
    ACCESS_MASK GenericWrite;
    ACCESS_MASK GenericExecute;
    ACCESS_MASK GenericAll;
} GENERIC_MAPPING_NPF;

static const GENERIC_MAPPING_NPF g_debug_generic_mapping = {
    STANDARD_RIGHTS_READ | DEBUG_READ_EVENT,
    STANDARD_RIGHTS_WRITE | DEBUG_PROCESS_ASSIGN,
    STANDARD_RIGHTS_EXECUTE | SYNCHRONIZE,
    DEBUG_ALL_ACCESS
};

static debug_object_t *debug_object_slot(int slot)
{
    if (slot < 0) return NULL;
    return (debug_object_t *)ntdll_myos_slot_table_get(&g_debug_objects, (size_t)slot);
}

static int debug_object_ensure(int slot)
{
    if (slot < 0) return 0;
    return ntdll_myos_slot_table_ensure(&g_debug_objects, (size_t)slot,
                                        DEBUG_OBJECT_INITIAL_SLOTS, sizeof(debug_object_t));
}

static debug_handle_t *debug_handle_slot(int slot)
{
    if (slot < 0) return NULL;
    return (debug_handle_t *)ntdll_myos_slot_table_get(&g_debug_handles, (size_t)slot);
}

static int debug_handle_ensure(int slot)
{
    if (slot < 0) return 0;
    return ntdll_myos_slot_table_ensure(&g_debug_handles, (size_t)slot,
                                        DEBUG_HANDLE_INITIAL_SLOTS, sizeof(debug_handle_t));
}

static size_t debug_object_capacity(void)
{
    return ntdll_myos_slot_table_capacity(&g_debug_objects);
}

static size_t debug_handle_capacity(void)
{
    return ntdll_myos_slot_table_capacity(&g_debug_handles);
}

static void *debug_grow_array(void *old_ptr, size_t old_count, size_t new_count, size_t elem_size)
{
    size_t bytes;
    void *new_ptr;

    if (ntdll_myos_size_mul_overflow(new_count, elem_size, &bytes)) return NULL;
    new_ptr = ntdll_myos_zalloc(bytes);
    if (!new_ptr) return NULL;
    if (old_ptr && old_count)
    {
        size_t copy_bytes = old_count * elem_size;
        memcpy(new_ptr, old_ptr, copy_bytes);
        myos_free(old_ptr);
    }
    return new_ptr;
}

static int debug_ensure_attachment_capacity(debug_object_t *obj, size_t needed)
{
    size_t old_capacity, new_capacity;
    void *new_ptr;

    if (!obj) return 0;
    if (obj->attachment_capacity >= needed) return 1;
    old_capacity = obj->attachment_capacity;
    new_capacity = old_capacity ? old_capacity : DEBUG_ATTACHMENT_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > ((size_t)-1) / 2) return 0;
        new_capacity *= 2;
    }
    new_ptr = debug_grow_array(obj->attachments, old_capacity, new_capacity,
                               sizeof(debug_attachment_t));
    if (!new_ptr) return 0;
    obj->attachments = (debug_attachment_t *)new_ptr;
    obj->attachment_capacity = new_capacity;
    return 1;
}

static int debug_ensure_event_capacity(debug_object_t *obj, size_t needed)
{
    size_t old_capacity, new_capacity;
    size_t bytes;
    DBGUI_WAIT_STATE_CHANGE_NPF *new_events;

    if (!obj) return 0;
    if (obj->event_capacity >= needed) return 1;
    old_capacity = obj->event_capacity;
    new_capacity = old_capacity ? old_capacity : DEBUG_EVENT_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > ((size_t)-1) / 2) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow(new_capacity, sizeof(DBGUI_WAIT_STATE_CHANGE_NPF), &bytes))
        return 0;
    new_events = (DBGUI_WAIT_STATE_CHANGE_NPF *)ntdll_myos_zalloc(bytes);
    if (!new_events) return 0;
    if (obj->events && old_capacity)
    {
        for (int i = 0; i < obj->event_count; ++i)
            new_events[i] = obj->events[(obj->event_head + i) % (int)old_capacity];
        myos_free(obj->events);
    }
    obj->events = new_events;
    obj->event_capacity = new_capacity;
    obj->event_head = 0;
    obj->event_tail = obj->event_count;
    return 1;
}

static int debug_ensure_delayed_capacity(debug_object_t *obj, size_t needed)
{
    size_t old_capacity, new_capacity;
    void *new_ptr;

    if (!obj) return 0;
    if (obj->delayed_capacity >= needed) return 1;
    old_capacity = obj->delayed_capacity;
    new_capacity = old_capacity ? old_capacity : DEBUG_EVENT_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > ((size_t)-1) / 2) return 0;
        new_capacity *= 2;
    }
    new_ptr = debug_grow_array(obj->delayed_events, old_capacity, new_capacity,
                               sizeof(DBGUI_WAIT_STATE_CHANGE_NPF));
    if (!new_ptr) return 0;
    obj->delayed_events = (DBGUI_WAIT_STATE_CHANGE_NPF *)new_ptr;
    obj->delayed_capacity = new_capacity;
    return 1;
}

static void debug_clear_object_nolock(debug_object_t *obj)
{
    debug_attachment_t *attachments;
    DBGUI_WAIT_STATE_CHANGE_NPF *events;
    DBGUI_WAIT_STATE_CHANGE_NPF *delayed_events;
    size_t attachment_capacity;
    size_t event_capacity;
    size_t delayed_capacity;

    if (!obj) return;
    attachments = obj->attachments;
    events = obj->events;
    delayed_events = obj->delayed_events;
    attachment_capacity = obj->attachment_capacity;
    event_capacity = obj->event_capacity;
    delayed_capacity = obj->delayed_capacity;
    if (attachments && attachment_capacity)
        memset(attachments, 0, attachment_capacity * sizeof(*attachments));
    if (events && event_capacity)
        memset(events, 0, event_capacity * sizeof(*events));
    if (delayed_events && delayed_capacity)
        memset(delayed_events, 0, delayed_capacity * sizeof(*delayed_events));
    memset(obj, 0, sizeof(*obj));
    obj->attachments = attachments;
    obj->attachment_capacity = attachment_capacity;
    obj->events = events;
    obj->event_capacity = event_capacity;
    obj->delayed_events = delayed_events;
    obj->delayed_capacity = delayed_capacity;
}

static void debug_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&g_debug_lock, 1)) myos_task_yield();
}

static void debug_lock_release(void)
{
    __sync_lock_release(&g_debug_lock);
}

static char ascii_tolower(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static int ascii_ieq(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b) return 0;
    for (;;)
    {
        char ca = ascii_tolower(a[i]);
        char cb = ascii_tolower(b[i]);
        if (ca != cb) return 0;
        if (!ca) return 1;
        ++i;
    }
}

static void debug_copy_name(char *dst, size_t dst_len, const char *src)
{
    size_t i = 0;
    if (!dst || !dst_len) return;
    if (!src) src = "";
    while (src[i] && i + 1 < dst_len)
    {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static void debug_extract_name(const OBJECT_ATTRIBUTES *oa, char *out, size_t out_len)
{
    char raw[256];
    char *name = raw;
    char *last = raw;

    if (!out || !out_len)
        return;
    out[0] = '\0';

    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer || !oa->ObjectName->Length)
        return;

    memset(raw, 0, sizeof(raw));
    wchar_to_char(raw, oa->ObjectName->Buffer, sizeof(raw));

    while (*name == '\\' || *name == '/') name++;
    if (!strncmp(name, "BaseNamedObjects", 16))
    {
        name += 16;
        if (*name == '\\' || *name == '/') name++;
    }

    for (char *p = name; *p; ++p)
        if ((*p == '\\' || *p == '/') && p[1]) last = p + 1;

    if (last != raw && *last) name = last;
    debug_copy_name(out, out_len, name);
}

static NTSTATUS debug_prepare_name(const OBJECT_ATTRIBUTES *oa, char *name, size_t name_len,
                                   int for_open, int *has_name_out)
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

    debug_extract_name(oa, name, name_len);
    if (has_name_out) *has_name_out = 1;
    return STATUS_SUCCESS;
}

static int current_thread_id_local(void)
{
    int tid = myos_thread_self();
    if (tid > 0) return tid;
    return ntdll_myos_current_process_id();
}

static debug_handle_t *debug_find_handle_nolock(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits */
    for (size_t i = 0; i < debug_handle_capacity(); ++i)
    {
        debug_handle_t *entry = debug_handle_slot((int)i);
        if (entry && entry->used && entry->handle == handle)
            return entry;
    }
    return NULL;
}

static debug_object_t *debug_find_named_nolock(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < debug_object_capacity(); ++i)
    {
        debug_object_t *obj = debug_object_slot((int)i);
        if (obj && obj->used && ascii_ieq(obj->name, name))
            return obj;
    }
    return NULL;
}

static debug_object_t *debug_alloc_object_nolock(void)
{
    for (int i = 0;; ++i)
    {
        debug_object_t *obj = debug_object_slot(i);
        if (!obj)
        {
            if (!debug_object_ensure(i)) return NULL;
            obj = debug_object_slot(i);
            if (!obj) return NULL;
        }
        if (!obj->used)
        {
            debug_clear_object_nolock(obj);
            obj->used = 1;
            return obj;
        }
    }
}

static ACCESS_MASK debug_map_access_mask(ACCESS_MASK access)
{
    if (access & MAXIMUM_ALLOWED) access = (access & ~MAXIMUM_ALLOWED) | GENERIC_ALL;
    if (access & GENERIC_READ)
        access = (access & ~GENERIC_READ) | g_debug_generic_mapping.GenericRead;
    if (access & GENERIC_WRITE)
        access = (access & ~GENERIC_WRITE) | g_debug_generic_mapping.GenericWrite;
    if (access & GENERIC_EXECUTE)
        access = (access & ~GENERIC_EXECUTE) | g_debug_generic_mapping.GenericExecute;
    if (access & GENERIC_ALL)
        access = (access & ~GENERIC_ALL) | g_debug_generic_mapping.GenericAll;
    return access & DEBUG_ALL_ACCESS;
}

static NTSTATUS debug_copy_security_descriptor_nolock(void *sd, void **copy_out)
{
    void *copy = NULL;

    if (!copy_out) return STATUS_INVALID_PARAMETER;
    *copy_out = NULL;
    if (!sd) return STATUS_SUCCESS;

    if (RtlSetSecurityObject(BASIC_SECURITY_INFORMATION_MASK, sd, &copy, NULL, NULL) != STATUS_SUCCESS)
        return STATUS_INVALID_PARAMETER;
    *copy_out = copy;
    return STATUS_SUCCESS;
}

static void debug_release_security_descriptor_nolock(debug_object_t *obj)
{
    if (!obj || !obj->sd) return;
    RtlDeleteSecurityObject(&obj->sd);
    obj->sd = NULL;
}

static NTSTATUS debug_resolve_granted_access_nolock(debug_object_t *obj, ACCESS_MASK desired_access,
                                                    int check_access, ACCESS_MASK *granted_out)
{
    ACCESS_MASK granted = 0;
    NTSTATUS status;
    NTSTATUS access_status = STATUS_SUCCESS;

    if (!granted_out) return STATUS_INVALID_PARAMETER;
    *granted_out = 0;

    if (!check_access)
    {
        *granted_out = debug_map_access_mask(desired_access);
        return STATUS_SUCCESS;
    }

    if (!desired_access) return STATUS_ACCESS_DENIED;
    if (!obj || !obj->sd)
    {
        granted = debug_map_access_mask(desired_access);
        if (!granted) return STATUS_ACCESS_DENIED;
        *granted_out = granted;
        return STATUS_SUCCESS;
    }

    status = NtAccessCheck(obj->sd, (HANDLE)CURRENT_EFFECTIVE_TOKEN_PSEUDO_VALUE,
                           desired_access, (PVOID)&g_debug_generic_mapping,
                           NULL, NULL, &granted, &access_status);
    if (!NT_SUCCESS(status)) return status;
    if (!NT_SUCCESS(access_status)) return access_status;
    if (!granted) return STATUS_ACCESS_DENIED;
    *granted_out = granted;
    return STATUS_SUCCESS;
}

static int debug_handle_has_access_nolock(const debug_handle_t *entry, ACCESS_MASK required_access)
{
    ACCESS_MASK required = debug_map_access_mask(required_access);
    if (!required) return 1;
    return entry && ((entry->granted_access & required) == required);
}

static NTSTATUS debug_alloc_handle_nolock(debug_object_t *obj, int inherit,
                                          ACCESS_MASK granted_access, HANDLE *handle_out)
{
    if (!obj || !handle_out) return STATUS_INVALID_PARAMETER;

    for (int i = 0;; ++i)
    {
        debug_handle_t *entry = debug_handle_slot(i);
        if (!entry)
        {
            if (!debug_handle_ensure(i)) return STATUS_INSUFFICIENT_RESOURCES;
            entry = debug_handle_slot(i);
            if (!entry) return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!entry->used)
        {
            HANDLE handle = (HANDLE)myos_nth_take(&g_next_debug_handle);
            entry->used = 1;
            entry->handle = handle;
            entry->inherit = inherit ? 1 : 0;
            entry->granted_access = granted_access;
            entry->obj = obj;
            obj->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
}

static int debug_count_live_attachments_nolock(debug_object_t *obj)
{
    int count = 0;
    if (!obj) return 0;
    for (size_t i = 0; i < obj->attachment_capacity; ++i)
    {
        debug_attachment_t *att = &obj->attachments[i];
        if (!att->used) continue;
        if (!myos_task_alive((uint32_t)att->pid))
        {
            memset(att, 0, sizeof(*att));
            continue;
        }
        ++count;
    }
    return count;
}

static void debug_try_destroy_nolock(debug_object_t *obj)
{
    if (!obj || !obj->used) return;
    if (obj->handle_count != 0) return;
    if (debug_count_live_attachments_nolock(obj) != 0) return;
    debug_release_security_descriptor_nolock(obj);
    debug_clear_object_nolock(obj);
}

static int debug_find_attachment_index_nolock(debug_object_t *obj, int pid)
{
    if (!obj || pid <= 0) return -1;
    for (size_t i = 0; i < obj->attachment_capacity; ++i)
    {
        if (obj->attachments[i].used && obj->attachments[i].pid == pid)
            return (int)i;
    }
    return -1;
}

static debug_object_t *debug_find_object_for_pid_nolock(int pid)
{
    if (pid <= 0) return NULL;
    for (size_t i = 0; i < debug_object_capacity(); ++i)
    {
        debug_object_t *obj = debug_object_slot((int)i);
        if (!obj || !obj->used) continue;
        if (debug_find_attachment_index_nolock(obj, pid) >= 0) return obj;
    }
    return NULL;
}

static NTSTATUS debug_queue_event_nolock(debug_object_t *obj, const DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    if (!obj || !state) return STATUS_INVALID_PARAMETER;
    if (!debug_ensure_event_capacity(obj, (size_t)obj->event_count + 1))
        return STATUS_INSUFFICIENT_RESOURCES;
    obj->events[obj->event_tail] = *state;
    obj->event_tail = (obj->event_tail + 1) % (int)obj->event_capacity;
    obj->event_count++;
    return STATUS_SUCCESS;
}

static NTSTATUS debug_queue_event_front_nolock(debug_object_t *obj, const DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    if (!obj || !state) return STATUS_INVALID_PARAMETER;
    if (!debug_ensure_event_capacity(obj, (size_t)obj->event_count + 1))
        return STATUS_INSUFFICIENT_RESOURCES;
    obj->event_head = (obj->event_head + (int)obj->event_capacity - 1) % (int)obj->event_capacity;
    obj->events[obj->event_head] = *state;
    obj->event_count++;
    return STATUS_SUCCESS;
}

static int debug_pop_event_nolock(debug_object_t *obj, DBGUI_WAIT_STATE_CHANGE_NPF *state_out)
{
    if (!obj || obj->event_count <= 0 || !state_out) return 0;
    *state_out = obj->events[obj->event_head];
    memset(&obj->events[obj->event_head], 0, sizeof(obj->events[obj->event_head]));
    obj->event_head = (obj->event_head + 1) % (int)obj->event_capacity;
    obj->event_count--;
    return 1;
}

static NTSTATUS debug_queue_delayed_event_nolock(debug_object_t *obj, const DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    if (!obj || !state) return STATUS_INVALID_PARAMETER;
    if (!debug_ensure_delayed_capacity(obj, (size_t)obj->delayed_count + 1))
        return STATUS_INSUFFICIENT_RESOURCES;
    obj->delayed_events[obj->delayed_count++] = *state;
    return STATUS_SUCCESS;
}

static void debug_resume_delayed_events_for_tid_nolock(debug_object_t *obj, int tid)
{
    DBGUI_WAIT_STATE_CHANGE_NPF *keep;
    DBGUI_WAIT_STATE_CHANGE_NPF *replay;
    int keep_count = 0;
    int replay_count = 0;
    int delayed_count;

    if (!obj || tid <= 0) return;
    delayed_count = obj->delayed_count;
    if (delayed_count <= 0) return;
    keep = (DBGUI_WAIT_STATE_CHANGE_NPF *)ntdll_myos_zalloc(
        (size_t)delayed_count * sizeof(*keep));
    replay = (DBGUI_WAIT_STATE_CHANGE_NPF *)ntdll_myos_zalloc(
        (size_t)delayed_count * sizeof(*replay));
    if (!keep || !replay)
    {
        if (keep) myos_free(keep);
        if (replay) myos_free(replay);
        return;
    }

    for (int i = 0; i < delayed_count; ++i)
    {
        DBGUI_WAIT_STATE_CHANGE_NPF state = obj->delayed_events[i];
        if ((int)(uintptr_t)state.AppClientId.UniqueThread == tid)
            replay[replay_count++] = state;
        else
            keep[keep_count++] = state;
    }

    memset(obj->delayed_events, 0, obj->delayed_capacity * sizeof(*obj->delayed_events));
    obj->delayed_count = 0;
    for (int i = 0; i < keep_count; ++i)
        obj->delayed_events[obj->delayed_count++] = keep[i];

    for (int i = replay_count - 1; i >= 0; --i)
    {
        if (!NT_SUCCESS(debug_queue_event_front_nolock(obj, &replay[i])))
        {
            for (; i >= 0; --i)
            {
                if (!debug_ensure_delayed_capacity(obj, (size_t)obj->delayed_count + 1)) break;
                obj->delayed_events[obj->delayed_count++] = replay[i];
            }
            break;
        }
    }
    myos_free(keep);
    myos_free(replay);
}

static void debug_flush_events_for_pid_nolock(debug_object_t *obj, int pid)
{
    DBGUI_WAIT_STATE_CHANGE_NPF *tmp;
    DBGUI_WAIT_STATE_CHANGE_NPF *delayed_keep;
    int keep = 0;
    int delayed_keep_count = 0;
    int event_count;
    int delayed_count;

    if (!obj || pid <= 0) return;
    event_count = obj->event_count;
    delayed_count = obj->delayed_count;
    tmp = (DBGUI_WAIT_STATE_CHANGE_NPF *)ntdll_myos_zalloc(
        (event_count ? (size_t)event_count : 1) * sizeof(*tmp));
    delayed_keep = (DBGUI_WAIT_STATE_CHANGE_NPF *)ntdll_myos_zalloc(
        (delayed_count ? (size_t)delayed_count : 1) * sizeof(*delayed_keep));
    if (!tmp || !delayed_keep)
    {
        if (tmp) myos_free(tmp);
        if (delayed_keep) myos_free(delayed_keep);
        return;
    }
    if (obj->outstanding_valid &&
        (int)(uintptr_t)obj->outstanding.AppClientId.UniqueProcess == pid)
    {
        obj->outstanding_valid = 0;
        memset(&obj->outstanding, 0, sizeof(obj->outstanding));
    }
    if (obj->continue_valid &&
        (int)(uintptr_t)obj->continue_client.UniqueProcess == pid)
    {
        obj->continue_valid = 0;
        memset(&obj->continue_client, 0, sizeof(obj->continue_client));
        obj->continue_status = STATUS_SUCCESS;
    }

    while (obj->event_count > 0)
    {
        DBGUI_WAIT_STATE_CHANGE_NPF state;
        if (!debug_pop_event_nolock(obj, &state)) break;
        if ((int)(uintptr_t)state.AppClientId.UniqueProcess == pid) continue;
        tmp[keep++] = state;
    }
    for (int i = 0; i < obj->delayed_count; ++i)
    {
        DBGUI_WAIT_STATE_CHANGE_NPF state = obj->delayed_events[i];
        if ((int)(uintptr_t)state.AppClientId.UniqueProcess == pid) continue;
        delayed_keep[delayed_keep_count++] = state;
    }
    obj->event_head = 0;
    obj->event_tail = 0;
    obj->event_count = 0;
    if (obj->events && obj->event_capacity)
        memset(obj->events, 0, obj->event_capacity * sizeof(*obj->events));
    if (obj->delayed_events && obj->delayed_capacity)
        memset(obj->delayed_events, 0, obj->delayed_capacity * sizeof(*obj->delayed_events));
    obj->delayed_count = 0;
    for (int i = 0; i < keep; ++i)
        debug_queue_event_nolock(obj, &tmp[i]);
    for (int i = 0; i < delayed_keep_count; ++i)
        obj->delayed_events[obj->delayed_count++] = delayed_keep[i];
    myos_free(tmp);
    myos_free(delayed_keep);
}

void ntdll_debug_resume_delayed_thread_events(int tid)
{
    if (tid <= 0) return;

    debug_lock_acquire();
    for (size_t i = 0; i < debug_object_capacity(); ++i)
    {
        debug_object_t *obj = debug_object_slot((int)i);
        if (!obj || !obj->used) continue;
        debug_resume_delayed_events_for_tid_nolock(obj, tid);
    }
    debug_lock_release();
}

static void debug_fill_exception_event(int pid, int tid, NTSTATUS code, ULONG flags,
                                       void *record, void *address, ULONG parameter_count,
                                       const uintptr_t *parameters, ULONG first_chance,
                                       DBGUI_WAIT_STATE_CHANGE_NPF *state);

NTSTATUS ntdll_debug_wait_for_exception(int pid, int tid, NTSTATUS code, ULONG flags,
                                        void *record, void *address, ULONG parameter_count,
                                        const uintptr_t *parameters, ULONG first_chance)
{
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    NTSTATUS status;

    if (pid <= 0 || tid <= 0) return DBG_EXCEPTION_NOT_HANDLED;

    debug_lock_acquire();
    debug_object_t *obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return DBG_EXCEPTION_NOT_HANDLED;
    }

    if (obj->continue_valid &&
        obj->continue_client.UniqueProcess == (HANDLE)(uintptr_t)pid &&
        obj->continue_client.UniqueThread == (HANDLE)(uintptr_t)tid)
    {
        obj->continue_valid = 0;
        memset(&obj->continue_client, 0, sizeof(obj->continue_client));
        obj->continue_status = STATUS_SUCCESS;
    }

    debug_fill_exception_event(pid, tid, code, flags, record, address, parameter_count,
                               parameters, first_chance, &state);
    status = debug_queue_event_nolock(obj, &state);
    debug_lock_release();
    if (!NT_SUCCESS(status)) return DBG_EXCEPTION_NOT_HANDLED;

    for (;;)
    {
        debug_lock_acquire();
        obj = debug_find_object_for_pid_nolock(pid);
        if (!obj)
        {
            debug_lock_release();
            return DBG_EXCEPTION_NOT_HANDLED;
        }
        if (obj->continue_valid &&
            obj->continue_client.UniqueProcess == (HANDLE)(uintptr_t)pid &&
            obj->continue_client.UniqueThread == (HANDLE)(uintptr_t)tid)
        {
            status = obj->continue_status;
            obj->continue_valid = 0;
            memset(&obj->continue_client, 0, sizeof(obj->continue_client));
            obj->continue_status = STATUS_SUCCESS;
            debug_lock_release();
            return status;
        }
        debug_lock_release();
        myos_task_yield();
    }
}

static void debug_fill_create_process_event(debug_object_t *obj, debug_attachment_t *att,
                                            DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    (void)obj;
    memset(state, 0, sizeof(*state));
    state->NewState = DbgCreateProcessStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)att->pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)att->tid;
    state->StateInfo.CreateProcessInfo.HandleToProcess = att->process_handle;
    state->StateInfo.CreateProcessInfo.HandleToThread = att->thread_handle;
    state->StateInfo.CreateProcessInfo.NewProcess.FileHandle = NULL;
    state->StateInfo.CreateProcessInfo.NewProcess.BaseOfImage =
        ntdll_myos_query_process_image_base(att->pid);
    state->StateInfo.CreateProcessInfo.NewProcess.DebugInfoFileOffset = 0;
    state->StateInfo.CreateProcessInfo.NewProcess.DebugInfoSize = 0;
    state->StateInfo.CreateProcessInfo.NewProcess.InitialThread.StartAddress = NULL;
}

static ULONG debug_exception_state_code(NTSTATUS code)
{
    if (code == STATUS_BREAKPOINT) return DbgBreakpointStateChange;
    if (code == STATUS_SINGLE_STEP) return DbgSingleStepStateChange;
    return DbgExceptionStateChange;
}

static void debug_fill_exception_event(int pid, int tid, NTSTATUS code, ULONG flags,
                                       void *record, void *address, ULONG parameter_count,
                                       const uintptr_t *parameters, ULONG first_chance,
                                       DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    ULONG count = parameter_count;

    if (count > 15) count = 15;

    memset(state, 0, sizeof(*state));
    state->NewState = debug_exception_state_code(code);
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)tid;
    state->StateInfo.Exception.FirstChance = first_chance ? 1u : 0u;
    state->StateInfo.Exception.ExceptionRecord.ExceptionCode = (ULONG)code;
    state->StateInfo.Exception.ExceptionRecord.ExceptionFlags = flags;
    state->StateInfo.Exception.ExceptionRecord.ExceptionRecord = record;
    state->StateInfo.Exception.ExceptionRecord.ExceptionAddress = address;
    state->StateInfo.Exception.ExceptionRecord.NumberParameters = count;

    for (ULONG i = 0; i < count; ++i)
        state->StateInfo.Exception.ExceptionRecord.ExceptionInformation[i] =
            parameters ? parameters[i] : 0;
}

static void debug_fill_create_thread_event(int pid, int tid, HANDLE thread_handle, void *start_address,
                                           DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgCreateThreadStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)tid;
    state->StateInfo.CreateThread.HandleToThread =
        thread_handle ? thread_handle : (HANDLE)myos_nth_rawid(tid);
    {   /* a raw thread id as the debugger's handle: the thread calls take it (ntdll_myos_thread.c) */
        extern void ntdll_myos_note_raw_id_handle(int id);
        intptr_t hv = (intptr_t)state->StateInfo.CreateThread.HandleToThread;
        if (myos_nth_rawid_id((HANDLE)hv) > 0) ntdll_myos_note_raw_id_handle(myos_nth_rawid_id((HANDLE)hv));
    }
    state->StateInfo.CreateThread.NewThread.StartAddress = start_address;
}

static void debug_fill_load_dll_event(debug_attachment_t *att, DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgLoadDllStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)att->pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)att->tid;
    state->StateInfo.LoadDll.FileHandle = NULL;
    state->StateInfo.LoadDll.BaseOfDll = ntdll_myos_query_process_image_base(att->pid);
    state->StateInfo.LoadDll.DebugInfoFileOffset = 0;
    state->StateInfo.LoadDll.DebugInfoSize = 0;
    state->StateInfo.LoadDll.NamePointer = NULL;
}

static void debug_fill_load_dll_event_base(int pid, int tid, HANDLE file_handle, void *base_address,
                                           ULONG debug_info_offset, ULONG debug_info_size,
                                           void *name_pointer, DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgLoadDllStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)tid;
    state->StateInfo.LoadDll.FileHandle = file_handle;
    state->StateInfo.LoadDll.BaseOfDll = base_address;
    state->StateInfo.LoadDll.DebugInfoFileOffset = debug_info_offset;
    state->StateInfo.LoadDll.DebugInfoSize = debug_info_size;
    state->StateInfo.LoadDll.NamePointer = name_pointer;
}

static void debug_fill_unload_dll_event(int pid, int tid, void *base_address,
                                        DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgUnloadDllStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)tid;
    state->StateInfo.UnloadDll.BaseAddress = base_address;
}

static void debug_fill_breakpoint_event(debug_attachment_t *att, DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgBreakpointStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)att->pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)att->tid;
    state->StateInfo.Exception.FirstChance = 1;
    state->StateInfo.Exception.ExceptionRecord.ExceptionCode = STATUS_BREAKPOINT;
    state->StateInfo.Exception.ExceptionRecord.ExceptionFlags = 0;
    state->StateInfo.Exception.ExceptionRecord.ExceptionRecord = NULL;
    state->StateInfo.Exception.ExceptionRecord.ExceptionAddress = NULL;
    state->StateInfo.Exception.ExceptionRecord.NumberParameters = 0;
}

static void debug_fill_exit_process_event(debug_attachment_t *att, DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgExitProcessStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)att->pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)att->tid;
    state->StateInfo.ExitProcess.ExitStatus = STATUS_SUCCESS;
}

static void debug_fill_exit_thread_event(int pid, int tid, NTSTATUS exit_status,
                                         DBGUI_WAIT_STATE_CHANGE_NPF *state)
{
    memset(state, 0, sizeof(*state));
    state->NewState = DbgExitThreadStateChange;
    state->AppClientId.UniqueProcess = (HANDLE)(uintptr_t)pid;
    state->AppClientId.UniqueThread = (HANDLE)(uintptr_t)tid;
    state->StateInfo.ExitThread.ExitStatus = exit_status;
}

static void *debug_query_thread_start_address(HANDLE thread_handle)
{
    void *start_address = NULL;

    if (!thread_handle) return NULL;
    if (NtQueryInformationThread(thread_handle, ThreadQuerySetWin32StartAddress,
                                 &start_address, sizeof(start_address), NULL) != STATUS_SUCCESS)
        return NULL;
    return start_address;
}

static NTSTATUS debug_queue_startup_events_nolock(debug_object_t *obj, debug_attachment_t *att)
{
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    ntdll_myos_debug_thread_info_t *threads = NULL;
    int thread_capacity = DEBUG_ATTACHMENT_INITIAL_SLOTS;
    int thread_count;
    NTSTATUS status;

    debug_fill_create_process_event(obj, att, &state);
    state.StateInfo.CreateProcessInfo.NewProcess.InitialThread.StartAddress =
        debug_query_thread_start_address(att->thread_handle);
    status = debug_queue_event_nolock(obj, &state);
    if (!NT_SUCCESS(status)) return status;

    for (;;)
    {
        threads = (ntdll_myos_debug_thread_info_t *)ntdll_myos_zalloc(
            (size_t)thread_capacity * sizeof(*threads));
        if (!threads) return STATUS_INSUFFICIENT_RESOURCES;
        thread_count = ntdll_myos_collect_debug_threads(att->pid, threads, thread_capacity);
        if (thread_count < thread_capacity) break;
        myos_free(threads);
        threads = NULL;
        if (thread_capacity > 0x10000000) return STATUS_INSUFFICIENT_RESOURCES;
        thread_capacity *= 2;
    }
    for (int i = 0; i < thread_count; ++i)
    {
        if (threads[i].tid == att->tid) continue;
        debug_fill_create_thread_event(att->pid, threads[i].tid, (HANDLE)(intptr_t)threads[i].tid,
                                       threads[i].start_address, &state);
        status = debug_queue_event_nolock(obj, &state);
        if (!NT_SUCCESS(status))
        {
            myos_free(threads);
            return status;
        }
    }
    myos_free(threads);
    return STATUS_SUCCESS;
}

static void debug_queue_pending_exit_events_nolock(debug_object_t *obj)
{
    if (!obj) return;

    for (size_t i = 0; i < obj->attachment_capacity; ++i)
    {
        debug_attachment_t *att = &obj->attachments[i];
        DBGUI_WAIT_STATE_CHANGE_NPF state;

        if (!att->used || myos_task_alive((uint32_t)att->pid)) continue;

        debug_fill_exit_process_event(att, &state);
        if (!NT_SUCCESS(debug_queue_event_nolock(obj, &state))) return;
        memset(att, 0, sizeof(*att));
    }
}

static ULONG debug_timeout_to_wait_us(const LARGE_INTEGER *timeout)
{
    if (!timeout) return 0;
    if (timeout->QuadPart == 0) return 0;
    if (timeout->QuadPart < 0)
    {
        ULONGLONG rel_100ns = (ULONGLONG)(-timeout->QuadPart);
        ULONGLONG rel_us = rel_100ns / 10ULL;
        if (!rel_us) rel_us = 1;
        return (ULONG)rel_us;
    }
    return 0;
}

int ntdll_debug_handle_in_range(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;
    int found = 0;
    if (value < MYOS_NT_DEBUG_HANDLE_BASE) return 0;
    debug_lock_acquire();
    found = (debug_find_handle_nolock(handle) != NULL);
    debug_lock_release();
    return found;
}

int ntdll_debug_is_handle(HANDLE handle)
{
    int found;
    debug_lock_acquire();
    found = (debug_find_handle_nolock(handle) != NULL);
    debug_lock_release();
    return found;
}

int ntdll_debug_process_has_debug_port(int pid)
{
    int found;

    if (pid <= 0) return 0;

    debug_lock_acquire();
    found = (debug_find_object_for_pid_nolock(pid) != NULL);
    debug_lock_release();
    return found;
}

NTSTATUS ntdll_debug_close_handle(HANDLE handle)
{
    debug_handle_t *entry;
    debug_object_t *obj;
    int *pids = NULL;
    int pid_count = 0;
    int kill_on_close = 0;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (!entry)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }

    obj = entry->obj;
    memset(entry, 0, sizeof(*entry));
    if (obj && obj->handle_count) obj->handle_count--;

    if (obj)
    {
        kill_on_close = (obj->handle_count == 0 &&
                         (obj->flags & DEBUG_KILL_ON_CLOSE) != 0 &&
                         debug_count_live_attachments_nolock(obj) > 0);
        if (kill_on_close)
        {
            pids = (int *)ntdll_myos_zalloc(
                (obj->attachment_capacity ? obj->attachment_capacity : 1) * sizeof(*pids));
            if (!pids)
            {
                kill_on_close = 0;
                debug_try_destroy_nolock(obj);
            }
            for (size_t i = 0; pids && i < obj->attachment_capacity; ++i)
            {
                if (!obj->attachments[i].used) continue;
                pids[pid_count++] = obj->attachments[i].pid;
            }
        }
        else debug_try_destroy_nolock(obj);
    }
    debug_lock_release();

    if (kill_on_close)
    {
        int current_pid = ntdll_myos_current_process_id();
        for (int i = 0; i < pid_count; ++i)
            if (pids[i] > 0 && pids[i] != current_pid)
                myos_task_kill((uint32_t)pids[i]);
        debug_lock_acquire();
        if (obj && obj->used)
        {
            for (size_t i = 0; i < obj->attachment_capacity; ++i)
                memset(&obj->attachments[i], 0, sizeof(obj->attachments[i]));
            debug_try_destroy_nolock(obj);
        }
        debug_lock_release();
    }
    if (pids) myos_free(pids);

    return STATUS_SUCCESS;
}

NTSTATUS ntdll_debug_duplicate_handle(HANDLE source, HANDLE *dest)
{
    debug_handle_t *entry;
    NTSTATUS status;

    if (!dest) return STATUS_INVALID_PARAMETER;
    *dest = NULL;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(source);
    if (!entry)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    status = debug_alloc_handle_nolock(entry->obj, entry->inherit, entry->granted_access, dest);
    debug_lock_release();
    return status;
}

int ntdll_debug_get_handle_inherit(HANDLE handle, int *inherit_out)
{
    debug_handle_t *entry;
    int ret = -1;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (entry)
    {
        if (inherit_out) *inherit_out = entry->inherit;
        ret = 0;
    }
    debug_lock_release();
    return ret;
}

NTSTATUS ntdll_debug_set_handle_inherit(HANDLE handle, int inherit)
{
    debug_handle_t *entry;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (!entry)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    entry->inherit = inherit ? 1 : 0;
    debug_lock_release();
    return STATUS_SUCCESS;
}

int ntdll_debug_get_nt_name(HANDLE handle, WCHAR *buffer, ULONG buffer_chars)
{
    debug_handle_t *entry;
    int ret = -1;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (entry)
    {
        char nt_name[180];
        if (entry->obj && entry->obj->name[0])
            snprintf(nt_name, sizeof(nt_name), "\\BaseNamedObjects\\%s", entry->obj->name);
        else
            nt_name[0] = '\0';
        if (buffer && buffer_chars) char_to_wchar(buffer, nt_name, (int)buffer_chars);
        ret = 0;
    }
    debug_lock_release();
    return ret;
}

ULONG ntdll_debug_get_handle_count(HANDLE handle)
{
    debug_handle_t *entry;
    ULONG count = 0;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (entry && entry->obj) count = entry->obj->handle_count;
    debug_lock_release();
    return count;
}

ACCESS_MASK ntdll_debug_get_granted_access(HANDLE handle)
{
    debug_handle_t *entry;
    ACCESS_MASK access = 0;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (entry) access = entry->granted_access;
    debug_lock_release();
    return access;
}

NTSTATUS ntdll_debug_make_temporary(HANDLE handle)
{
    debug_handle_t *entry;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(handle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    entry->obj->name[0] = '\0';
    debug_lock_release();
    return STATUS_SUCCESS;
}

static NTSTATUS debug_attach_process_nolock(debug_object_t *obj, int pid, int tid,
                                            HANDLE process_handle, HANDLE thread_handle)
{
    debug_attachment_t *att = NULL;
    debug_object_t *existing;
    NTSTATUS status;

    if (!obj || pid <= 0) return STATUS_INVALID_PARAMETER;

    existing = debug_find_object_for_pid_nolock(pid);
    if (existing) return (existing == obj) ? STATUS_SUCCESS : STATUS_PORT_ALREADY_SET;

    if (!debug_ensure_attachment_capacity(obj, 1)) return STATUS_INSUFFICIENT_RESOURCES;
    for (size_t i = 0;; ++i)
    {
        if (i >= obj->attachment_capacity)
        {
            if (!debug_ensure_attachment_capacity(obj, i + 1))
                return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!obj->attachments[i].used)
        {
            att = &obj->attachments[i];
            break;
        }
    }
    if (!att) return STATUS_INSUFFICIENT_RESOURCES;

    memset(att, 0, sizeof(*att));
    att->used = 1;
    att->pid = pid;
    att->tid = (tid > 0) ? tid : pid;
    att->process_handle = process_handle ? process_handle : (HANDLE)myos_nth_rawid(pid);
    att->thread_handle = thread_handle ? thread_handle : (HANDLE)myos_nth_rawid(att->tid);
    {   /* raw ids as the debugger's handles: the process / thread calls take them (ntdll_myos_thread.c) */
        extern void ntdll_myos_note_raw_id_handle(int id);
        if (!process_handle) ntdll_myos_note_raw_id_handle(pid);
        if (!thread_handle) ntdll_myos_note_raw_id_handle(att->tid);
    }

    status = debug_queue_startup_events_nolock(obj, att);
    if (!NT_SUCCESS(status)) memset(att, 0, sizeof(*att));
    return status;
}

NTSTATUS ntdll_debug_query_process_object(int pid, HANDLE *handle_out)
{
    debug_object_t *obj;
    NTSTATUS status;
    ACCESS_MASK granted_access = 0;

    if (!handle_out) return STATUS_INVALID_PARAMETER;
    *handle_out = NULL;
    if (pid <= 0) return STATUS_INVALID_HANDLE;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }

    status = debug_resolve_granted_access_nolock(obj, MAXIMUM_ALLOWED, 1, &granted_access);
    if (NT_SUCCESS(status))
        status = debug_alloc_handle_nolock(obj, 0, granted_access, handle_out);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_notify_thread_create(int pid, int tid, HANDLE thread_handle, void *start_address)
{
    debug_object_t *obj;
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    NTSTATUS status;

    if (pid <= 0 || tid <= 0) return STATUS_INVALID_PARAMETER;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }

    debug_fill_create_thread_event(pid, tid, thread_handle, start_address, &state);
    status = debug_queue_event_nolock(obj, &state);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_notify_thread_exit(int pid, int tid, NTSTATUS exit_status)
{
    debug_object_t *obj;
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    NTSTATUS status;

    if (pid <= 0 || tid <= 0) return STATUS_INVALID_PARAMETER;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }

    debug_fill_exit_thread_event(pid, tid, exit_status, &state);
    status = debug_queue_event_nolock(obj, &state);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_notify_exception(int pid, int tid, NTSTATUS code, ULONG flags,
                                      void *record, void *address, ULONG parameter_count,
                                      const uintptr_t *parameters, ULONG first_chance)
{
    debug_object_t *obj;
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    NTSTATUS status;

    if (pid <= 0) return STATUS_INVALID_PARAMETER;
    if (tid <= 0) tid = pid;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }

    debug_fill_exception_event(pid, tid, code, flags, record, address, parameter_count,
                               parameters, first_chance, &state);
    status = debug_queue_event_nolock(obj, &state);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_notify_load_dll(int pid, int tid, HANDLE file_handle, void *base_address,
                                     ULONG debug_info_offset, ULONG debug_info_size, void *name_pointer)
{
    debug_object_t *obj;
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    NTSTATUS status;

    if (pid <= 0 || !base_address) return STATUS_INVALID_PARAMETER;
    if (tid <= 0) tid = pid;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }

    debug_fill_load_dll_event_base(pid, tid, file_handle, base_address,
                                   debug_info_offset, debug_info_size, name_pointer, &state);
    status = debug_queue_event_nolock(obj, &state);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_notify_unload_dll(int pid, int tid, void *base_address)
{
    debug_object_t *obj;
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    NTSTATUS status;

    if (pid <= 0 || !base_address) return STATUS_INVALID_PARAMETER;
    if (tid <= 0) tid = pid;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }

    debug_fill_unload_dll_event(pid, tid, base_address, &state);
    status = debug_queue_event_nolock(obj, &state);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_issue_remote_breakin(HANDLE debug_handle, HANDLE process_handle)
{
    debug_handle_t *entry;
    debug_object_t *obj;
    debug_attachment_t *att;
    DBGUI_WAIT_STATE_CHANGE_NPF state;
    int pid;
    NTSTATUS status;

    if (!ntdll_myos_resolve_process_handle(process_handle, &pid))
        return STATUS_INVALID_PARAMETER;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(debug_handle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    obj = entry->obj;
    {
        int idx = debug_find_attachment_index_nolock(obj, pid);
        if (idx < 0)
        {
            debug_lock_release();
            return STATUS_DEBUGGER_INACTIVE;
        }
        if ((size_t)idx >= obj->attachment_capacity)
        {
            debug_lock_release();
            return STATUS_DEBUGGER_INACTIVE;
        }
        att = &obj->attachments[idx];
        debug_fill_breakpoint_event(att, &state);
        status = debug_queue_event_nolock(obj, &state);
    }
    debug_lock_release();
    return status;
}

NTSTATUS __stdcall NtCreateDebugObject(HANDLE *DebugHandle, ACCESS_MASK DesiredAccess,
                                       const OBJECT_ATTRIBUTES *ObjectAttributes, ULONG Flags)
{
    char name[128];
    int has_name = 0;
    debug_object_t *obj;
    NTSTATUS status;
    ACCESS_MASK granted_access = 0;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateDebugObject");
    DBG_ARG_HEX("DebugHandle", DebugHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_END_ARGS();

    if (!DebugHandle) return STATUS_ACCESS_VIOLATION;
    *DebugHandle = NULL;
    if (Flags & ~DEBUG_KILL_ON_CLOSE) return STATUS_INVALID_PARAMETER;

    status = debug_prepare_name(ObjectAttributes, name, sizeof(name), 0, &has_name);
    if (!NT_SUCCESS(status)) return status;

    debug_lock_acquire();
    obj = debug_find_named_nolock(name);
    if (obj)
    {
        if (has_name && !DesiredAccess)
        {
            debug_lock_release();
            return STATUS_ACCESS_DENIED;
        }
        status = debug_resolve_granted_access_nolock(obj, DesiredAccess, 1, &granted_access);
        if (NT_SUCCESS(status))
            status = debug_alloc_handle_nolock(obj,
                                               (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                               granted_access, DebugHandle);
        debug_lock_release();
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
    }

    obj = debug_alloc_object_nolock();
    if (!obj)
    {
        debug_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    debug_copy_name(obj->name, sizeof(obj->name), name);
    obj->flags = (Flags & DEBUG_KILL_ON_CLOSE) ? DEBUG_KILL_ON_CLOSE : 0;
    status = debug_copy_security_descriptor_nolock(ObjectAttributes ? ObjectAttributes->SecurityDescriptor : NULL,
                                                   &obj->sd);
    if (NT_SUCCESS(status))
        status = debug_resolve_granted_access_nolock(obj, DesiredAccess, 0, &granted_access);
    if (NT_SUCCESS(status))
        status = debug_alloc_handle_nolock(obj,
                                           (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                           granted_access, DebugHandle);
    if (!NT_SUCCESS(status))
    {
        debug_release_security_descriptor_nolock(obj);
        debug_clear_object_nolock(obj);
    }
    debug_lock_release();
    return status;
}

NTSTATUS __stdcall NtSetInformationDebugObject(HANDLE DebugObjectHandle,
                                               ULONG DebugObjectInformationClass,
                                               PVOID DebugInformation,
                                               ULONG DebugInformationLength,
                                               ULONG *ReturnLength)
{
    debug_handle_t *entry;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationDebugObject");
    DBG_ARG_HEX("DebugObjectHandle", DebugObjectHandle);
    DBG_SEP(); DBG_ARG_UINT("DebugObjectInformationClass", DebugObjectInformationClass);
    DBG_SEP(); DBG_ARG_HEX("DebugInformation", DebugInformation);
    DBG_SEP(); DBG_ARG_UINT("DebugInformationLength", DebugInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    debug_lock_acquire();
    entry = debug_find_handle_nolock(DebugObjectHandle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (!debug_handle_has_access_nolock(entry, DEBUG_SET_INFORMATION))
    {
        debug_lock_release();
        return STATUS_ACCESS_DENIED;
    }

    if (DebugObjectInformationClass != DebugObjectKillProcessOnExitInformation)
    {
        debug_lock_release();
        return STATUS_INVALID_PARAMETER;
    }

    if (DebugInformationLength != sizeof(ULONG))
    {
        debug_lock_release();
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_INFO_LENGTH_MISMATCH;
    }

    {
        ULONG flags;

        if (!DebugInformation)
        {
            debug_lock_release();
            return STATUS_ACCESS_VIOLATION;
        }

        memcpy(&flags, DebugInformation, sizeof(flags));
        if (flags & ~DEBUG_KILL_ON_CLOSE)
        {
            debug_lock_release();
            return STATUS_INVALID_PARAMETER;
        }

        if (flags) entry->obj->flags |= DEBUG_KILL_ON_CLOSE;
        else entry->obj->flags &= ~DEBUG_KILL_ON_CLOSE;
        debug_lock_release();
        if (ReturnLength) *ReturnLength = 0;
        return STATUS_SUCCESS;
    }
}

NTSTATUS __stdcall NtDebugActiveProcess(HANDLE ProcessHandle, HANDLE DebugObjectHandle)
{
    debug_handle_t *entry;
    debug_object_t *obj;
    int pid;
    int current_pid = ntdll_myos_current_process_id();
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDebugActiveProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("DebugObjectHandle", DebugObjectHandle);
    DBG_END_ARGS();

    if (!ProcessHandle) return STATUS_INVALID_PARAMETER;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid)) return STATUS_INVALID_HANDLE;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(DebugObjectHandle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (!debug_handle_has_access_nolock(entry, DEBUG_PROCESS_ASSIGN))
    {
        debug_lock_release();
        return STATUS_ACCESS_DENIED;
    }
    obj = entry->obj;
    status = debug_attach_process_nolock(obj, pid,
                                         (pid == current_pid) ? current_thread_id_local() : pid,
                                         ProcessHandle,
                                         (pid == current_pid) ? (HANDLE)(intptr_t)-2 : NULL);
    debug_lock_release();
    if (NT_SUCCESS(status)) ntdll_myos_debug_mark_process_flags(pid, 0);
    return status;
}

NTSTATUS __stdcall NtRemoveProcessDebug(HANDLE ProcessHandle, HANDLE DebugObjectHandle)
{
    debug_handle_t *entry;
    debug_object_t *obj;
    int pid;
    int idx;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtRemoveProcessDebug");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("DebugObjectHandle", DebugObjectHandle);
    DBG_END_ARGS();

    if (!ProcessHandle) return STATUS_INVALID_PARAMETER;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid)) return STATUS_INVALID_HANDLE;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(DebugObjectHandle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (!debug_handle_has_access_nolock(entry, DEBUG_PROCESS_ASSIGN))
    {
        debug_lock_release();
        return STATUS_ACCESS_DENIED;
    }
    obj = entry->obj;
    idx = debug_find_attachment_index_nolock(obj, pid);
    if (idx < 0)
    {
        debug_lock_release();
        return STATUS_DEBUGGER_INACTIVE;
    }
    if ((size_t)idx < obj->attachment_capacity)
        memset(&obj->attachments[idx], 0, sizeof(obj->attachments[idx]));
    debug_flush_events_for_pid_nolock(obj, pid);
    debug_try_destroy_nolock(obj);
    debug_lock_release();
    ntdll_myos_debug_mark_process_flags(pid, 1);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtWaitForDebugEvent(HANDLE DebugObjectHandle, BOOLEAN Alertable,
                                       LARGE_INTEGER *Timeout, DBGUI_WAIT_STATE_CHANGE_NPF *StateChange)
{
    ULONG wait_us = debug_timeout_to_wait_us(Timeout);
    uint64_t start_us = myos_timer_get_monotonic_us();
    int infinite_wait = (Timeout == NULL);

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWaitForDebugEvent");
    DBG_ARG_HEX("DebugObjectHandle", DebugObjectHandle);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_SEP(); DBG_ARG_HEX("StateChange", StateChange);
    DBG_END_ARGS();
    if (!StateChange) return STATUS_INVALID_PARAMETER;

    for (;;)
    {
        debug_handle_t *entry;
        debug_object_t *obj;

        debug_lock_acquire();
        entry = debug_find_handle_nolock(DebugObjectHandle);
        if (!entry || !entry->obj)
        {
            debug_lock_release();
            return STATUS_INVALID_HANDLE;
        }
        if (!debug_handle_has_access_nolock(entry, DEBUG_READ_EVENT))
        {
            debug_lock_release();
            return STATUS_ACCESS_DENIED;
        }
        obj = entry->obj;
        debug_queue_pending_exit_events_nolock(obj);

        if (obj->outstanding_valid)
        {
            debug_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        if (debug_pop_event_nolock(obj, &obj->outstanding))
        {
            obj->outstanding_valid = 1;
            *StateChange = obj->outstanding;
            debug_lock_release();
            return STATUS_SUCCESS;
        }
        debug_lock_release();

        if (Alertable && ntdll_myos_has_pending_apc())
        {
            ntdll_myos_deliver_pending_apcs();
            return STATUS_USER_APC;
        }

        if (!infinite_wait)
        {
            if (wait_us == 0) return STATUS_TIMEOUT;
            if (myos_timer_get_monotonic_us() - start_us >= wait_us) return STATUS_TIMEOUT;
        }
        myos_task_yield();
    }
}

NTSTATUS __stdcall NtDebugContinue(HANDLE DebugObjectHandle, CLIENT_ID *ClientId, NTSTATUS ContinueStatus)
{
    debug_handle_t *entry;
    debug_object_t *obj;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDebugContinue");
    DBG_ARG_HEX("DebugObjectHandle", DebugObjectHandle);
    DBG_SEP(); DBG_ARG_HEX("ClientId", ClientId);
    DBG_SEP(); DBG_ARG_INT("ContinueStatus", ContinueStatus);
    DBG_END_ARGS();
    if (!ClientId) return STATUS_INVALID_PARAMETER;
    if (ContinueStatus != DBG_EXCEPTION_NOT_HANDLED &&
        ContinueStatus != DBG_EXCEPTION_HANDLED &&
        ContinueStatus != DBG_CONTINUE &&
        ContinueStatus != DBG_REPLY_LATER)
        return STATUS_INVALID_PARAMETER;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(DebugObjectHandle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (!debug_handle_has_access_nolock(entry, DEBUG_READ_EVENT))
    {
        debug_lock_release();
        return STATUS_ACCESS_DENIED;
    }
    obj = entry->obj;
    if (!obj->outstanding_valid)
    {
        debug_lock_release();
        return STATUS_INVALID_PARAMETER;
    }
    if (obj->outstanding.AppClientId.UniqueProcess != ClientId->UniqueProcess ||
        obj->outstanding.AppClientId.UniqueThread != ClientId->UniqueThread)
    {
        debug_lock_release();
        return STATUS_INVALID_PARAMETER;
    }

    if (ContinueStatus == DBG_REPLY_LATER)
    {
        DBGUI_WAIT_STATE_CHANGE_NPF delayed = obj->outstanding;
        int tid = (int)(uintptr_t)ClientId->UniqueThread;
        NTSTATUS status;
        obj->outstanding_valid = 0;
        memset(&obj->outstanding, 0, sizeof(obj->outstanding));
        if (ntdll_myos_get_thread_suspend_count(tid) > 0)
            status = debug_queue_delayed_event_nolock(obj, &delayed);
        else
            status = debug_queue_event_front_nolock(obj, &delayed);
        debug_lock_release();
        return status;
    }

    obj->continue_valid = 1;
    obj->continue_client = *ClientId;
    obj->continue_status = ContinueStatus;
    obj->outstanding_valid = 0;
    memset(&obj->outstanding, 0, sizeof(obj->outstanding));
    debug_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_debug_attach_process(HANDLE debug_handle, int pid, int tid)
{
    debug_handle_t *entry;
    NTSTATUS status;

    if (pid <= 0) return STATUS_INVALID_PARAMETER;

    debug_lock_acquire();
    entry = debug_find_handle_nolock(debug_handle);
    if (!entry || !entry->obj)
    {
        debug_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (!debug_handle_has_access_nolock(entry, DEBUG_PROCESS_ASSIGN))
    {
        debug_lock_release();
        return STATUS_ACCESS_DENIED;
    }
    status = debug_attach_process_nolock(entry->obj, pid, tid, NULL, NULL);
    debug_lock_release();
    return status;
}

NTSTATUS ntdll_debug_inherit_child_process(int parent_pid, int child_pid, int child_tid)
{
    debug_object_t *obj;
    NTSTATUS status;

    if (parent_pid <= 0 || child_pid <= 0) return STATUS_INVALID_PARAMETER;

    debug_lock_acquire();
    obj = debug_find_object_for_pid_nolock(parent_pid);
    if (!obj)
    {
        debug_lock_release();
        return STATUS_PORT_NOT_SET;
    }
    status = debug_attach_process_nolock(obj, child_pid, child_tid, NULL, NULL);
    debug_lock_release();
    return status;
}
