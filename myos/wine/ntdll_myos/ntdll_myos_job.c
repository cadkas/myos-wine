/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_job.c -- Job object compatibility layer for Wine ntdll.
 *
 * MyOS has no native job object type, so this file provides a small NT
 * compatibility layer with named objects, per-process membership, query/set
 * state for the core info classes, and object lifetime tied to handles plus
 * active members.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_job.h"
#include "dll_debug.h"

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);

#define MYOS_NT_JOB_HANDLE_BASE   MYOS_NTH_JOB_BASE   /* sequential, step 4: ntdll_myos_handles.h */
#define MYOS_NT_JOB_HANDLE_LIMIT  MYOS_NTH_JOB_LAST
#define MYOS_JOB_OBJECT_INITIAL_SLOTS   64
#define MYOS_JOB_HANDLE_INITIAL_SLOTS   128
#define MYOS_JOB_MEMBER_INITIAL_SLOTS   64

#define JobObjectBasicAccountingInformation    1
#define JobObjectBasicLimitInformation         2
#define JobObjectBasicProcessIdList            3
#define JobObjectBasicUIRestrictions           4
#define JobObjectAssociateCompletionPortInformation 7
#define JobObjectBasicAndIoAccountingInformation 8
#define JobObjectExtendedLimitInformation      9
#define MaxJobObjectInfoClass                  52

#ifndef STATUS_MORE_ENTRIES
#define STATUS_MORE_ENTRIES                    ((NTSTATUS)0x00000105L)
#endif
#ifndef STATUS_DATATYPE_MISALIGNMENT
#define STATUS_DATATYPE_MISALIGNMENT          ((NTSTATUS)0x80000002L)
#endif

#define JOB_OBJECT_LIMIT_ACTIVE_PROCESS        0x00000008u
#include "../../kernel/job_policy.h"
#define JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE     0x00002000u
#define JOB_OBJECT_LIMIT_VALID_FLAGS           0x0007ffffu
#define JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO     4u
#define JOB_OBJECT_MSG_NEW_PROCESS             6u
#define JOB_OBJECT_MSG_EXIT_PROCESS            7u

typedef struct _JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF
{
    LARGE_INTEGER TotalUserTime;
    LARGE_INTEGER TotalKernelTime;
    LARGE_INTEGER ThisPeriodTotalUserTime;
    LARGE_INTEGER ThisPeriodTotalKernelTime;
    ULONG TotalPageFaultCount;
    ULONG TotalProcesses;
    ULONG ActiveProcesses;
    ULONG TotalTerminatedProcesses;
} JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF;

typedef struct _JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF
{
    LARGE_INTEGER PerProcessUserTimeLimit;
    LARGE_INTEGER PerJobUserTimeLimit;
    ULONG LimitFlags;
    SIZE_T MinimumWorkingSetSize;
    SIZE_T MaximumWorkingSetSize;
    ULONG ActiveProcessLimit;
    ULONG_PTR Affinity;
    ULONG PriorityClass;
    ULONG SchedulingClass;
} JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF;

typedef struct _JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF
{
    ULONG NumberOfAssignedProcesses;
    ULONG NumberOfProcessIdsInList;
    ULONG_PTR ProcessIdList[1];
} JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF;

typedef struct _JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION_NPF
{
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF BasicInfo;
    IO_COUNTERS IoInfo;
} JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION_NPF;

typedef struct _JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF
{
    ULONG UIRestrictionsClass;
} JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF;

typedef struct _JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF
{
    PVOID  CompletionKey;
    HANDLE CompletionPort;
} JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF;

typedef struct _JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF
{
    JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF BasicLimitInformation;
    IO_COUNTERS IoInfo;
    SIZE_T ProcessMemoryLimit;
    SIZE_T JobMemoryLimit;
    SIZE_T PeakProcessMemoryUsed;
    SIZE_T PeakJobMemoryUsed;
} JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF;

typedef struct job_object
{
    int used;
    char name[128];
    uint64_t create_time_100ns;
    ULONG handle_count;
    ULONG total_assigned_processes;
    ULONG peak_assigned_processes;
    ULONG ui_restrictions_class;
    int kernel_job;
    int controller;   /* 0 until a kernel kill-on-close policy needs a controller */
    ULONG last_active_processes;
    int wait_event_id;
    int wait_handle;
    HANDLE completion_port;
    PVOID completion_key;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF limits;
    int *members;
    size_t member_capacity;
} job_object_t;

typedef struct job_handle
{
    int used;
    HANDLE handle;
    int inherit;
    job_object_t *job;
} job_handle_t;

static job_object_t *g_job_objects;
static size_t g_job_object_capacity;
static job_handle_t *g_job_handles;
static size_t g_job_handle_capacity;
static volatile LONG g_job_lock = 0;
static volatile LONG g_job_monitor_started = 0;
static uintptr_t g_next_job_handle = MYOS_NT_JOB_HANDLE_BASE;

extern int ntdll_myos_current_process_id(void);
extern int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out);
extern NTSTATUS __stdcall NtTerminateProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus);
extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE IoCompletionHandle, ULONG_PTR KeyContext,
                                            ULONG_PTR ApcContext, NTSTATUS IoStatus,
                                            ULONG IoStatusInformation);
extern NTSTATUS __stdcall NtQueryIoCompletion(HANDLE IoCompletionHandle, ULONG IoCompletionInformationClass,
                                              PVOID IoCompletionInformation, ULONG Length,
                                              PULONG ReturnLength);

static void job_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&g_job_lock, 1)) myos_task_yield();
}

static void job_lock_release(void)
{
    __sync_lock_release(&g_job_lock);
}

static int job_grow_array(void **array, size_t *capacity, size_t needed,
                          size_t initial, size_t elem_size)
{
    size_t new_capacity;
    size_t bytes;
    void *new_array;

    if (!array || !capacity || !elem_size) return 0;
    if (needed < *capacity) return 1;
    new_capacity = *capacity ? *capacity : initial;
    if (!new_capacity) new_capacity = 1;
    while (new_capacity <= needed)
    {
        if (new_capacity > ((size_t)-1) / 2) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow(new_capacity, elem_size, &bytes)) return 0;
    new_array = ntdll_myos_zalloc(bytes);
    if (!new_array) return 0;
    if (*array && *capacity)
    {
        memcpy(new_array, *array, (*capacity) * elem_size);
        if (*array == g_job_objects)
        {
            job_object_t *old_base = (job_object_t *)*array;
            for (size_t i = 0; i < g_job_handle_capacity; ++i)
                if (g_job_handles && g_job_handles[i].used && g_job_handles[i].job >= old_base &&
                    g_job_handles[i].job < old_base + *capacity)
                    g_job_handles[i].job = (job_object_t *)new_array + (g_job_handles[i].job - old_base);
        }
        myos_free(*array);
    }
    *array = new_array;
    *capacity = new_capacity;
    return 1;
}

static int job_ensure_object_capacity(size_t index)
{
    return job_grow_array((void **)&g_job_objects, &g_job_object_capacity, index,
                          MYOS_JOB_OBJECT_INITIAL_SLOTS, sizeof(*g_job_objects));
}

static int job_ensure_handle_capacity(size_t index)
{
    return job_grow_array((void **)&g_job_handles, &g_job_handle_capacity, index,
                          MYOS_JOB_HANDLE_INITIAL_SLOTS, sizeof(*g_job_handles));
}

static int job_ensure_member_capacity(job_object_t *job, size_t index)
{
    if (!job) return 0;
    return job_grow_array((void **)&job->members, &job->member_capacity, index,
                          MYOS_JOB_MEMBER_INITIAL_SLOTS, sizeof(*job->members));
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

static int ascii_iprefix(const char *str, const char *prefix)
{
    size_t i = 0;
    if (!str || !prefix) return 0;
    while (prefix[i])
    {
        if (ascii_tolower(str[i]) != ascii_tolower(prefix[i])) return 0;
        ++i;
    }
    return 1;
}

static void job_copy_name(char *dst, size_t dst_len, const char *src)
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

static void job_extract_name(const OBJECT_ATTRIBUTES *oa, char *out, size_t out_len)
{
    char raw[256];
    char *name = raw;
    char *last = raw;

    if (!out || !out_len) return;
    out[0] = '\0';

    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer || !oa->ObjectName->Length)
        return;

    memset(raw, 0, sizeof(raw));
    wchar_to_char(raw, oa->ObjectName->Buffer, sizeof(raw));

    while (*name == '\\' || *name == '/') name++;
    if (ascii_iprefix(name, "BaseNamedObjects"))
    {
        name += 16;
        if (*name == '\\' || *name == '/') name++;
    }

    for (char *p = name; *p; ++p)
        if ((*p == '\\' || *p == '/') && p[1]) last = p + 1;

    if (last != raw && *last) name = last;
    job_copy_name(out, out_len, name);
}

static NTSTATUS job_prepare_name(const OBJECT_ATTRIBUTES *oa, int for_open,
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

    job_extract_name(oa, name, name_len);
    if (has_name_out) *has_name_out = 1;
    return STATUS_SUCCESS;
}

static job_handle_t *job_find_handle_nolock(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits */
    for (size_t i = 0; i < g_job_handle_capacity; ++i)
        if (g_job_handles[i].used && g_job_handles[i].handle == handle)
            return &g_job_handles[i];
    return NULL;
}

static job_object_t *job_find_named_nolock(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < g_job_object_capacity; ++i)
        if (g_job_objects[i].used && ascii_ieq(g_job_objects[i].name, name))
            return &g_job_objects[i];
    return NULL;
}

static void job_update_wait_state_nolock(job_object_t *job, int signaled)
{
    if (!job || job->wait_event_id < 0) return;
    if (signaled) myos_event_set(job->wait_event_id);
    else myos_event_reset(job->wait_event_id);
}

static void job_release_kernel_state_nolock(job_object_t *job)
{
    if (!job) return;
    if (job->wait_handle >= 0)
    {
        myos_handle_close(job->wait_handle);
        job->wait_handle = -1;
    }
    if (job->wait_event_id >= 0)
    {
        myos_event_close(job->wait_event_id);
        job->wait_event_id = -1;
    }
}

static int job_count_alive_members_nolock(job_object_t *job)
{
    int count = 0;
    if (!job) return 0;

    for (size_t i = 0; i < job->member_capacity; ++i)
    {
        int pid = job->members[i];
        if (pid <= 0) continue;
        if (!myos_task_alive((uint32_t)pid))
        {
            job->members[i] = 0;
            continue;
        }
        ++count;
    }
    return count;
}

/* The processes of a job the kernel keeps: the ones assigned here, the ones these have started, and those in jobs inside it.  The first
 * `max` go into out; returns how many there are (0 = could not be asked). */
static ULONG job_kernel_members(job_object_t *job, ULONG_PTR *out, ULONG max)
{
    myos_task_info_ex_t *list;
    int cap = 256, n;
    ULONG found = 0;

    for (;;)
    {
        if (!(list = (myos_task_info_ex_t *)myos_alloc((uint32_t)cap * (uint32_t)sizeof(*list)))) return 0;
        n = myos_task_enum_ex(list, cap);
        if (n < cap || cap >= 32768) break;
        myos_free(list);
        cap *= 2;
    }
    for (int i = 0; i < n; ++i)
        if (myos_process_job(list[i].pid, job->wait_event_id | MYOS_JOB_QUERY) == 1)
        {
            if (found < max) out[found] = (ULONG_PTR)list[i].pid;
            ++found;
        }
    myos_free(list);
    return found;
}

static void job_try_destroy_nolock(job_object_t *job)
{
    if (!job || !job->used) return;
    if (job->handle_count != 0) return;
    if (job_count_alive_members_nolock(job) != 0) return;
    job_release_kernel_state_nolock(job);
    memset(job, 0, sizeof(*job));
}

static job_object_t *job_for_process_nolock(int pid)
{
    if (pid <= 0) return NULL;
    for (size_t i = 0; i < g_job_object_capacity; ++i)
    {
        job_object_t *job = &g_job_objects[i];
        if (!job->used) continue;
        for (size_t j = 0; j < job->member_capacity; ++j)
        {
            if (job->members[j] == pid)
            {
                if (!myos_task_alive((uint32_t)pid))
                {
                    job->members[j] = 0;
                    job_try_destroy_nolock(job);
                    return NULL;
                }
                return job;
            }
        }
    }
    return NULL;
}

static NTSTATUS job_alloc_handle_nolock(job_object_t *job, int inherit, HANDLE *handle_out)
{
    if (!job || !handle_out) return STATUS_INVALID_PARAMETER;
    if (inherit && (job->limits.BasicLimitInformation.LimitFlags & MYOS_JOB_KILL_ON_CLOSE))
        return STATUS_NOT_SUPPORTED;

    if (!job_ensure_handle_capacity(MYOS_JOB_HANDLE_INITIAL_SLOTS - 1))
        return STATUS_INSUFFICIENT_RESOURCES;
    for (size_t i = 0; i < g_job_handle_capacity; ++i)
    {
        if (!g_job_handles[i].used)
        {
            HANDLE handle;
            if (g_next_job_handle < MYOS_NT_JOB_HANDLE_BASE || g_next_job_handle > MYOS_NT_JOB_HANDLE_LIMIT)
                g_next_job_handle = MYOS_NT_JOB_HANDLE_BASE;
            handle = (HANDLE)myos_nth_take(&g_next_job_handle);
            g_job_handles[i].used = 1;
            g_job_handles[i].handle = handle;
            g_job_handles[i].inherit = inherit ? 1 : 0;
            g_job_handles[i].job = job;
            job->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
    if (job_ensure_handle_capacity(g_job_handle_capacity))
    {
        size_t i = g_job_handle_capacity / 2;
        while (i < g_job_handle_capacity && g_job_handles[i].used) ++i;
        if (i < g_job_handle_capacity)
        {
            HANDLE handle;
            if (g_next_job_handle < MYOS_NT_JOB_HANDLE_BASE || g_next_job_handle > MYOS_NT_JOB_HANDLE_LIMIT)
                g_next_job_handle = MYOS_NT_JOB_HANDLE_BASE;
            handle = (HANDLE)myos_nth_take(&g_next_job_handle);
            g_job_handles[i].used = 1;
            g_job_handles[i].handle = handle;
            g_job_handles[i].inherit = inherit ? 1 : 0;
            g_job_handles[i].job = job;
            job->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_INSUFFICIENT_RESOURCES;
}

static job_object_t *job_alloc_object_nolock(void)
{
    if (!job_ensure_object_capacity(MYOS_JOB_OBJECT_INITIAL_SLOTS - 1)) return NULL;
    for (size_t i = 0; i < g_job_object_capacity; ++i)
    {
        if (!g_job_objects[i].used)
        {
            memset(&g_job_objects[i], 0, sizeof(g_job_objects[i]));
            g_job_objects[i].used = 1;
            g_job_objects[i].create_time_100ns = myos_timer_get_monotonic_us() * 10ULL;
            g_job_objects[i].wait_event_id = myos_event_create(1, 1);
            if (g_job_objects[i].wait_event_id < 0)
            {
                memset(&g_job_objects[i], 0, sizeof(g_job_objects[i]));
                continue;
            }
            g_job_objects[i].wait_handle =
                myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, g_job_objects[i].wait_event_id);
            if (g_job_objects[i].wait_handle < 0)
            {
                myos_event_close(g_job_objects[i].wait_event_id);
                memset(&g_job_objects[i], 0, sizeof(g_job_objects[i]));
                continue;
            }
            return &g_job_objects[i];
        }
    }
    if (job_ensure_object_capacity(g_job_object_capacity))
    {
        size_t i = g_job_object_capacity / 2;
        while (i < g_job_object_capacity && g_job_objects[i].used) ++i;
        if (i < g_job_object_capacity)
        {
            memset(&g_job_objects[i], 0, sizeof(g_job_objects[i]));
            g_job_objects[i].used = 1;
            g_job_objects[i].create_time_100ns = myos_timer_get_monotonic_us() * 10ULL;
            g_job_objects[i].wait_event_id = myos_event_create(1, 1);
            if (g_job_objects[i].wait_event_id < 0)
            {
                memset(&g_job_objects[i], 0, sizeof(g_job_objects[i]));
                return NULL;
            }
            g_job_objects[i].wait_handle =
                myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, g_job_objects[i].wait_event_id);
            if (g_job_objects[i].wait_handle < 0)
            {
                myos_event_close(g_job_objects[i].wait_event_id);
                memset(&g_job_objects[i], 0, sizeof(g_job_objects[i]));
                return NULL;
            }
            return &g_job_objects[i];
        }
    }
    return NULL;
}

static int job_collect_member_pids_nolock(job_object_t *job, int *pids, int max_pids, int *has_current)
{
    int count = 0;
    int current_pid = ntdll_myos_current_process_id();

    if (has_current) *has_current = 0;
    if (!job || !pids || max_pids <= 0) return 0;

    for (size_t i = 0; i < job->member_capacity && count < max_pids; ++i)
    {
        int pid = job->members[i];
        if (pid <= 0) continue;
        if (!myos_task_alive((uint32_t)pid))
        {
            job->members[i] = 0;
            continue;
        }
        pids[count++] = pid;
        if (has_current && pid == current_pid) *has_current = 1;
    }
    return count;
}

static void job_kill_pid_list(int *pids, int count, NTSTATUS status, int include_current)
{
    int current_pid = ntdll_myos_current_process_id();

    for (int i = 0; i < count; ++i)
    {
        extern int myos_task_terminate(uint32_t pid, int exit_code);
        if (pids[i] <= 0 || pids[i] == current_pid) continue;
        myos_task_terminate((uint32_t)pids[i], (int)status);
    }
    if (include_current) NtTerminateProcess((HANDLE)(intptr_t)-1, status);
}

static void job_post_completion(HANDLE completion_port, PVOID completion_key, ULONG message, ULONG pid)
{
    if (!completion_port) return;
    /* GetQueuedCompletionStatus returns the job message as the byte count,
     * the registered key unchanged, and the process ID as the OVERLAPPED value. */
    NtSetIoCompletion(completion_port, (ULONG_PTR)completion_key, (ULONG_PTR)pid,
                      STATUS_SUCCESS, message);
}

static void job_monitor_thread(void *arg)
{
    (void)arg;

    for (;;)
    {
        HANDLE completion_port = NULL;
        PVOID completion_key = NULL;
        ULONG message = 0;
        ULONG pid = 0;
        int have_event = 0;
        int need_rescan = 0;

        job_lock_acquire();
        for (size_t i = 0; i < g_job_object_capacity && !have_event; ++i)
        {
            job_object_t *job = &g_job_objects[i];
            int active_count = 0;

            if (!job->used) continue;

            for (size_t j = 0; j < job->member_capacity; ++j)
            {
                int member_pid = job->members[j];
                if (member_pid <= 0) continue;
                if (!myos_task_alive((uint32_t)member_pid))
                {
                    completion_port = job->completion_port;
                    completion_key = job->completion_key;
                    message = JOB_OBJECT_MSG_EXIT_PROCESS;
                    pid = (ULONG)member_pid;
                    job->members[j] = 0;
                    need_rescan = 1;
                    have_event = completion_port ? 1 : 0;
                    break;
                }
                ++active_count;
            }

            if (have_event || need_rescan) break;

            if ((ULONG)active_count == 0 && job->last_active_processes > 0)
            {
                job_update_wait_state_nolock(job, 1);
                completion_port = job->completion_port;
                completion_key = job->completion_key;
                message = JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO;
                pid = 0;
                job->last_active_processes = 0;
                have_event = completion_port ? 1 : 0;
                if (!have_event) job_try_destroy_nolock(job);
                break;
            }

            job->last_active_processes = (ULONG)active_count;
            if (!active_count) job_try_destroy_nolock(job);
        }
        job_lock_release();

        if (have_event)
        {
            job_post_completion(completion_port, completion_key, message, pid);
            continue;
        }
        if (need_rescan) continue;

        myos_task_sleep(1);
    }
}

static void job_ensure_monitor_thread(void)
{
    if (__sync_bool_compare_and_swap(&g_job_monitor_started, 0, 1))
    {
        if (myos_thread_create(job_monitor_thread, NULL, 0) < 0)
            g_job_monitor_started = 0;
    }
}

static job_object_t *job_resolve_query_target_nolock(HANDLE handle, NTSTATUS *status_out)
{
    job_handle_t *entry;

    if (status_out) *status_out = STATUS_SUCCESS;

    if (!handle)
        return job_for_process_nolock(ntdll_myos_current_process_id());

    entry = job_find_handle_nolock(handle);
    if (!entry || !entry->job)
    {
        if (status_out) *status_out = STATUS_INVALID_HANDLE;
        return NULL;
    }
    return entry->job;
}

int ntdll_job_handle_in_range(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;
    return value >= MYOS_NT_JOB_HANDLE_BASE && value <= MYOS_NT_JOB_HANDLE_LIMIT;
}

/* Activate only policies enforced by the native process creation path. */
static NTSTATUS job_set_native_policy(job_object_t *job, const JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF *limits,
                                      SIZE_T process_memory, ULONG ui)
{
    ULONG flags = limits->LimitFlags;
    if ((flags & ~MYOS_JOB_LIMIT_MASK) || (ui & ~MYOS_JOB_UI_MASK)) {
        if (myos_getenv("MYOS_SANDBOX_TRACE")) {
            char msg[144];
            snprintf(msg, sizeof(msg), "[JOB] unsupported process policy: limit=0x%lx ui=0x%lx missing_limit=0x%lx missing_ui=0x%lx\n",
                     (unsigned long)flags, (unsigned long)ui, (unsigned long)(flags & ~MYOS_JOB_LIMIT_MASK),
                     (unsigned long)(ui & ~MYOS_JOB_UI_MASK));
            myos_print(msg);
        }
        return STATUS_NOT_SUPPORTED;
    }
    /* Process-local Wine handle values cannot be published in a child. */
    if (flags & MYOS_JOB_KILL_ON_CLOSE) {
        for (size_t i = 0; i < g_job_handle_capacity; ++i)
            if (g_job_handles[i].used && g_job_handles[i].job == job && g_job_handles[i].inherit)
                return STATUS_NOT_SUPPORTED;
    }
    int controller = job->controller;
    if ((flags & MYOS_JOB_KILL_ON_CLOSE) && !controller) {
        controller = myos_handle_wrap(MYOS_HANDLE_TYPE_JOB_CONTROLLER, job->wait_event_id);
        if (controller <= 0) return STATUS_INSUFFICIENT_RESOURCES;
    }
    unsigned active = flags & MYOS_JOB_ACTIVE_PROCESS ? limits->ActiveProcessLimit : 0;
    int rc = flags & MYOS_JOB_PROCESS_MEMORY
           ? myos_job_configure_memory(job->wait_event_id, active, flags, ui, process_memory)
           : myos_job_configure_ex(job->wait_event_id, active, flags, ui);
    if (rc < 0) {
        if (controller != job->controller) myos_handle_close(controller);
        return STATUS_ACCESS_DENIED;
    }
    job->controller = controller;
    job->kernel_job = 1;
    return STATUS_SUCCESS;
}

static NTSTATUS job_prepare_native(job_object_t *job)
{
    return job_set_native_policy(job, &job->limits.BasicLimitInformation, job->limits.ProcessMemoryLimit, job->ui_restrictions_class);
}

NTSTATUS ntdll_job_prepare_spawn(HANDLE handle, int *event)
{
    job_lock_acquire();
    job_handle_t *entry = job_find_handle_nolock(handle);
    NTSTATUS rc = entry && entry->job ? job_prepare_native(entry->job) : STATUS_INVALID_HANDLE;
    if (rc == STATUS_SUCCESS) *event = entry->job->wait_event_id;
    job_lock_release();
    return rc;
}

int ntdll_job_is_handle(HANDLE handle)
{
    int found;
    job_lock_acquire();
    found = (job_find_handle_nolock(handle) != NULL);
    job_lock_release();
    return found;
}

int ntdll_job_get_wait_handle(HANDLE handle, HANDLE *mapped_handle)
{
    job_handle_t *entry;
    int ret = 0;

    if (!mapped_handle) return 0;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (entry && entry->job && entry->job->wait_handle >= 0)
    {
        *mapped_handle = (HANDLE)(intptr_t)entry->job->wait_handle;
        ret = 1;
    }
    job_lock_release();
    return ret;
}

NTSTATUS ntdll_job_close_handle(HANDLE handle)
{
    job_handle_t *entry;
    job_object_t *job;
    int *pids = NULL;
    int pids_capacity = 0;
    int current_member = 0;
    int pid_count = 0;
    int kill_on_close = 0;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (!entry)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }

    job = entry->job;
    memset(entry, 0, sizeof(*entry));
    if (job && job->handle_count) job->handle_count--;
    if (job && !job->handle_count && job->controller) {
        myos_handle_close(job->controller);
        job->controller = 0;
    }

    if (job && job->kernel_job) {
        job_try_destroy_nolock(job);
        job_lock_release();
        return STATUS_SUCCESS;
    }
    if (job)
    {
        pids_capacity = (int)job->member_capacity;
        if (pids_capacity > 0)
            pids = (int *)ntdll_myos_zalloc((size_t)pids_capacity * sizeof(*pids));
        if (!pids && pids_capacity > 0)
        {
            job_lock_release();
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        pid_count = job_collect_member_pids_nolock(job, pids, pids_capacity, &current_member);
        kill_on_close = (job->handle_count == 0 &&
                         (job->limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE) != 0 &&
                         pid_count > 0);
        if (!kill_on_close) job_try_destroy_nolock(job);
    }
    job_lock_release();

    if (kill_on_close)
    {
        job_kill_pid_list(pids, pid_count, STATUS_SUCCESS, current_member);
        job_lock_acquire();
        if (job && job->used) job_try_destroy_nolock(job);
        job_lock_release();
    }

    if (pids) myos_free(pids);
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_job_duplicate_handle(HANDLE source, HANDLE *dest, int inherit)
{
    job_handle_t *entry;
    NTSTATUS status;

    if (!dest) return STATUS_INVALID_PARAMETER;

    job_lock_acquire();
    entry = job_find_handle_nolock(source);
    if (!entry)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    status = job_alloc_handle_nolock(entry->job, inherit, dest);
    job_lock_release();
    return status;
}

int ntdll_job_get_handle_inherit(HANDLE handle, int *inherit_out)
{
    job_handle_t *entry;
    int ret = -1;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (entry)
    {
        if (inherit_out) *inherit_out = entry->inherit;
        ret = 0;
    }
    job_lock_release();
    return ret;
}

NTSTATUS ntdll_job_set_handle_inherit(HANDLE handle, int inherit)
{
    job_handle_t *entry;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (!entry)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (inherit && (entry->job->limits.BasicLimitInformation.LimitFlags & MYOS_JOB_KILL_ON_CLOSE)) {
        job_lock_release();
        return STATUS_NOT_SUPPORTED;
    }
    entry->inherit = inherit ? 1 : 0;
    job_lock_release();
    return STATUS_SUCCESS;
}

int ntdll_job_get_nt_name(HANDLE handle, WCHAR *buffer, ULONG buffer_chars)
{
    job_handle_t *entry;
    int ret = -1;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (entry)
    {
        char nt_name[180];
        if (entry->job && entry->job->name[0])
            snprintf(nt_name, sizeof(nt_name), "\\BaseNamedObjects\\%s", entry->job->name);
        else
            nt_name[0] = '\0';
        if (buffer && buffer_chars) char_to_wchar(buffer, nt_name, (int)buffer_chars);
        ret = 0;
    }
    job_lock_release();
    return ret;
}

ULONG ntdll_job_get_handle_count(HANDLE handle)
{
    job_handle_t *entry;
    ULONG count = 0;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (entry && entry->job) count = entry->job->handle_count;
    job_lock_release();
    return count;
}

NTSTATUS ntdll_job_make_temporary(HANDLE handle)
{
    job_handle_t *entry;

    job_lock_acquire();
    entry = job_find_handle_nolock(handle);
    if (!entry || !entry->job)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    entry->job->name[0] = '\0';
    job_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateJobObject(HANDLE *JobHandle, ACCESS_MASK DesiredAccess,
                                     const OBJECT_ATTRIBUTES *ObjectAttributes)
{
    char name[128];
    int has_name = 0;
    job_object_t *job;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateJobObject");
    DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!JobHandle) return STATUS_ACCESS_VIOLATION;
    *JobHandle = NULL;

    status = job_prepare_name(ObjectAttributes, 0, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;

    job_lock_acquire();
    job = job_find_named_nolock(name);
    if (job)
    {
        status = job_alloc_handle_nolock(job,
                                         (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                         JobHandle);
        job_lock_release();
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
    }

    job = job_alloc_object_nolock();
    if (!job)
    {
        job_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    job_copy_name(job->name, sizeof(job->name), name);
    memset(&job->limits, 0, sizeof(job->limits));
    status = job_alloc_handle_nolock(job,
                                     (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                     JobHandle);
    if (!NT_SUCCESS(status))
    {
        job_release_kernel_state_nolock(job);
        memset(job, 0, sizeof(*job));
    }
    job_lock_release();
    return status;
}

NTSTATUS __stdcall NtOpenJobObject(HANDLE *JobHandle, ACCESS_MASK DesiredAccess,
                                   const OBJECT_ATTRIBUTES *ObjectAttributes)
{
    char name[128];
    int has_name = 0;
    job_object_t *job;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenJobObject");
    DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!JobHandle) return STATUS_ACCESS_VIOLATION;
    *JobHandle = NULL;

    status = job_prepare_name(ObjectAttributes, 1, name, sizeof(name), &has_name);
    if (!NT_SUCCESS(status)) return status;
    if (!has_name) return STATUS_OBJECT_NAME_INVALID;

    job_lock_acquire();
    job = job_find_named_nolock(name);
    if (!job)
    {
        job_lock_release();
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    status = job_alloc_handle_nolock(job,
                                     (ObjectAttributes->Attributes & OBJ_INHERIT) ? 1 : 0,
                                     JobHandle);
    job_lock_release();
    return status;
}

NTSTATUS __stdcall NtAssignProcessToJobObject(HANDLE JobHandle, HANDLE ProcessHandle)
{
    job_handle_t *entry;
    job_object_t *existing_job;
    HANDLE completion_port = NULL;
    PVOID completion_key = NULL;
    int pid;
    int active_count;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAssignProcessToJobObject");
    DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_SEP(); DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_END_ARGS();

    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid))
        return STATUS_INVALID_HANDLE;

    job_lock_acquire();
    entry = job_find_handle_nolock(JobHandle);
    if (!entry || !entry->job)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }

    existing_job = job_for_process_nolock(pid);
    if (existing_job == entry->job)
    {
        job_lock_release();
        return STATUS_PROCESS_IN_JOB;
    }
    /* Nested jobs (Windows 8 and later): a process that is in a job already - its parent's, which
     * it inherited - may be put into another one and is then a member of both.  Chromium's
     * process launcher does exactly that for helper processes and ends the child when the call
     * fails (base::LaunchProcess; Dropbox's network service was killed at every start).  The
     * process is added to the second job's member list; the kernel puts the new job inside the
     * old one (kevent_job_nest), so that the limits of both hold. */

    /* Restricted children must never enter a job whose limits exist only in
     * the broker's bookkeeping. Use kernel admission for ordinary limit jobs too. */
    int token = myos_token_open_process((uint32_t)pid);
    ULONG flags = entry->job->limits.BasicLimitInformation.LimitFlags;
    if ((flags & MYOS_JOB_PROCESS_MEMORY) ||
        (!(entry->job->ui_restrictions_class & ~MYOS_JOB_UI_MASK) && !(flags & ~MYOS_JOB_LIMIT_MASK)) ||
        (token >= 0 && (myos_token_integrity(token) < 0x2000 ||
                        myos_token_policy_sids(token, 2, NULL, 0) > 0 ||
                        myos_token_policy_sids(token, 0, NULL, 0) > 0))) {
        NTSTATUS status = job_prepare_native(entry->job);
        if (status != STATUS_SUCCESS) {
            job_lock_release();
            return status;
        }
    }
    active_count = job_count_alive_members_nolock(entry->job);
    if ((entry->job->limits.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_ACTIVE_PROCESS) &&
        (ULONG)active_count >= entry->job->limits.BasicLimitInformation.ActiveProcessLimit)
    {
        job_lock_release();
        return STATUS_ACCESS_DENIED;
    }

    if (!job_ensure_member_capacity(entry->job, entry->job->member_capacity ?
                                    entry->job->member_capacity - 1 :
                                    MYOS_JOB_MEMBER_INITIAL_SLOTS - 1))
    {
        job_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    for (size_t i = 0; i < entry->job->member_capacity; ++i)
    {
        if (!entry->job->members[i])
        {
            if (entry->job->kernel_job && myos_process_job(pid, entry->job->wait_event_id) < 0) {
                /* The kernel nests a job only while it is empty.  An ordinary process that cannot
                 * enter for that reason becomes a member in the bookkeeping only: terminating
                 * the job and "kill on close" reach it through the member list.  A restricted
                 * process is refused - its limits must be the kernel's. */
                int cur = myos_process_job(pid, 0);
                int restricted = token >= 0 && (myos_token_integrity(token) < 0x2000 ||
                                                myos_token_policy_sids(token, 2, NULL, 0) > 0 ||
                                                myos_token_policy_sids(token, 0, NULL, 0) > 0);
                if (!(cur > 0 && cur != entry->job->wait_event_id && !restricted)) {
                    job_lock_release();
                    return STATUS_ACCESS_DENIED;
                }
            }
            entry->job->members[i] = pid;
            entry->job->total_assigned_processes++;
            active_count++;
            if ((ULONG)active_count > entry->job->peak_assigned_processes)
                entry->job->peak_assigned_processes = (ULONG)active_count;
            entry->job->last_active_processes = (ULONG)active_count;
            job_update_wait_state_nolock(entry->job, 0);
            completion_port = entry->job->completion_port;
            completion_key = entry->job->completion_key;
            job_lock_release();
            if (completion_port)
            {
                job_ensure_monitor_thread();
                job_post_completion(completion_port, completion_key, JOB_OBJECT_MSG_NEW_PROCESS, (ULONG)pid);
            }
            return STATUS_SUCCESS;
        }
    }

    if (job_ensure_member_capacity(entry->job, entry->job->member_capacity))
    {
        size_t i = entry->job->member_capacity / 2;
        while (i < entry->job->member_capacity && entry->job->members[i]) ++i;
        if (i < entry->job->member_capacity)
        {
            if (entry->job->kernel_job && myos_process_job(pid, entry->job->wait_event_id) < 0) {
                /* The kernel nests a job only while it is empty.  An ordinary process that cannot
                 * enter for that reason becomes a member in the bookkeeping only: terminating
                 * the job and "kill on close" reach it through the member list.  A restricted
                 * process is refused - its limits must be the kernel's. */
                int cur = myos_process_job(pid, 0);
                int restricted = token >= 0 && (myos_token_integrity(token) < 0x2000 ||
                                                myos_token_policy_sids(token, 2, NULL, 0) > 0 ||
                                                myos_token_policy_sids(token, 0, NULL, 0) > 0);
                if (!(cur > 0 && cur != entry->job->wait_event_id && !restricted)) {
                    job_lock_release();
                    return STATUS_ACCESS_DENIED;
                }
            }
            entry->job->members[i] = pid;
            entry->job->total_assigned_processes++;
            active_count++;
            if ((ULONG)active_count > entry->job->peak_assigned_processes)
                entry->job->peak_assigned_processes = (ULONG)active_count;
            entry->job->last_active_processes = (ULONG)active_count;
            job_update_wait_state_nolock(entry->job, 0);
            completion_port = entry->job->completion_port;
            completion_key = entry->job->completion_key;
            job_lock_release();
            if (completion_port)
            {
                job_ensure_monitor_thread();
                job_post_completion(completion_port, completion_key, JOB_OBJECT_MSG_NEW_PROCESS, (ULONG)pid);
            }
            return STATUS_SUCCESS;
        }
    }

    job_lock_release();
    return STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS __stdcall NtIsProcessInJob(HANDLE ProcessHandle, HANDLE JobHandle)
{
    job_handle_t *entry = NULL;
    job_object_t *job;
    int pid;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtIsProcessInJob");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_END_ARGS();

    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid))
        return STATUS_INVALID_HANDLE;

    job_lock_acquire();
    if (JobHandle)
    {
        entry = job_find_handle_nolock(JobHandle);
        if (!entry || !entry->job)
        {
            job_lock_release();
            return STATUS_INVALID_HANDLE;
        }
        job = entry->job;
    }
    else
    {
        job = job_for_process_nolock(pid);
        job_lock_release();
        return (job || myos_process_job(pid, 0) > 0) ? STATUS_PROCESS_IN_JOB : STATUS_PROCESS_NOT_IN_JOB;
    }

    if (job->kernel_job && myos_process_job(pid, job->wait_event_id | MYOS_JOB_QUERY) == 1) {
        job_lock_release();
        return STATUS_PROCESS_IN_JOB;
    }
    for (size_t i = 0; i < job->member_capacity; ++i)
    {
        if (job->members[i] == pid)
        {
            if (!myos_task_alive((uint32_t)pid)) job->members[i] = 0;
            else
            {
                job_lock_release();
                return STATUS_PROCESS_IN_JOB;
            }
        }
    }
    job_try_destroy_nolock(job);
    job_lock_release();
    return STATUS_PROCESS_NOT_IN_JOB;
}

NTSTATUS __stdcall NtSetInformationJobObject(HANDLE JobHandle, ULONG JobObjectInformationClass,
                                             PVOID JobObjectInformation, ULONG JobObjectInformationLength)
{
    job_handle_t *entry;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationJobObject");
    DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_SEP(); DBG_ARG_UINT("JobObjectInformationClass", JobObjectInformationClass);
    DBG_SEP(); DBG_ARG_HEX("JobObjectInformation", JobObjectInformation);
    DBG_SEP(); DBG_ARG_UINT("JobObjectInformationLength", JobObjectInformationLength);
    DBG_END_ARGS();

    if (!JobObjectInformation && JobObjectInformationLength) return STATUS_INVALID_PARAMETER;
    if (JobObjectInformationClass >= MaxJobObjectInfoClass) return STATUS_INVALID_PARAMETER;

    job_lock_acquire();
    entry = job_find_handle_nolock(JobHandle);
    if (!entry || !entry->job)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }

    switch (JobObjectInformationClass)
    {
    case JobObjectBasicLimitInformation:
        if (JobObjectInformationLength != sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF))
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        if ((((JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF *)JobObjectInformation)->LimitFlags &
             ~JOB_OBJECT_LIMIT_VALID_FLAGS) != 0)
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        if (entry->job->kernel_job) {
            JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF *v = JobObjectInformation;
            NTSTATUS status = job_set_native_policy(entry->job, v, entry->job->limits.ProcessMemoryLimit, entry->job->ui_restrictions_class);
            if (status != STATUS_SUCCESS) {
                job_lock_release();
                return status;
            }
        }
        memcpy(&entry->job->limits.BasicLimitInformation, JobObjectInformation,
               sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF));
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectExtendedLimitInformation:
        if (JobObjectInformationLength != sizeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF))
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        if ((((JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF *)JobObjectInformation)->BasicLimitInformation.LimitFlags &
             ~JOB_OBJECT_LIMIT_VALID_FLAGS) != 0)
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        if (entry->job->kernel_job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF *v = JobObjectInformation;
            NTSTATUS status = job_set_native_policy(entry->job, &v->BasicLimitInformation,
                                                    v->ProcessMemoryLimit, entry->job->ui_restrictions_class);
            if (status != STATUS_SUCCESS) {
                job_lock_release();
                return status;
            }
        }
        memcpy(&entry->job->limits, JobObjectInformation,
               sizeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF));
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectAssociateCompletionPortInformation:
    {
        JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF *port_info;
        ULONG completion_depth = 0;

        if (JobObjectInformationLength != sizeof(JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF) ||
            !JobObjectInformation)
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        port_info = (JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF *)JobObjectInformation;

        if (port_info->CompletionPort)
        {
            NTSTATUS iocp_status = NtQueryIoCompletion(port_info->CompletionPort, 0,
                                                       &completion_depth, sizeof(completion_depth),
                                                       NULL);
            if (!NT_SUCCESS(iocp_status))
            {
                job_lock_release();
                return STATUS_INVALID_PARAMETER;
            }
        }

        if (entry->job->completion_port &&
            port_info->CompletionPort &&
            entry->job->completion_port == port_info->CompletionPort &&
            entry->job->completion_key == port_info->CompletionKey)
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }

        if (entry->job->completion_port && port_info->CompletionPort)
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }

        entry->job->completion_key = port_info->CompletionKey;
        entry->job->completion_port = port_info->CompletionPort;
        if (port_info->CompletionPort) job_ensure_monitor_thread();
        job_lock_release();
        return STATUS_SUCCESS;
    }

    case JobObjectBasicUIRestrictions:
        if (JobObjectInformationLength != sizeof(JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF) ||
            !JobObjectInformation)
        {
            job_lock_release();
            return STATUS_INVALID_PARAMETER;
        }
        if (entry->job->kernel_job) {
            ULONG ui = ((JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF *)JobObjectInformation)->UIRestrictionsClass;
            NTSTATUS status = job_set_native_policy(entry->job, &entry->job->limits.BasicLimitInformation, entry->job->limits.ProcessMemoryLimit, ui);
            if (status != STATUS_SUCCESS) {
                job_lock_release();
                return status;
            }
        }
        entry->job->ui_restrictions_class =
            ((JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF *)JobObjectInformation)->UIRestrictionsClass;
        job_lock_release();
        return STATUS_SUCCESS;

    default:
        job_lock_release();
        return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtQueryInformationJobObject(HANDLE JobHandle, ULONG JobObjectInformationClass,
                                               PVOID JobObjectInformation, ULONG JobObjectInformationLength,
                                               PULONG ReturnLength)
{
    job_object_t *job;
    int active_count;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryInformationJobObject");
    DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_SEP(); DBG_ARG_UINT("JobObjectInformationClass", JobObjectInformationClass);
    DBG_SEP(); DBG_ARG_HEX("JobObjectInformation", JobObjectInformation);
    DBG_SEP(); DBG_ARG_UINT("JobObjectInformationLength", JobObjectInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    if (!JobObjectInformation && JobObjectInformationLength) return STATUS_INVALID_PARAMETER;
    if (JobObjectInformationClass >= MaxJobObjectInfoClass) return STATUS_INVALID_PARAMETER;

    job_lock_acquire();
    job = job_resolve_query_target_nolock(JobHandle, &status);
    if (status != STATUS_SUCCESS)
    {
        job_lock_release();
        return status;
    }
    active_count = job ? job_count_alive_members_nolock(job) : 0;
    if (job && job->kernel_job)
    {   /* the kernel also knows the processes its members started and the ones in jobs inside it */
        int all = myos_process_job(0, job->wait_event_id | MYOS_JOB_QUERY);
        if (all > active_count) active_count = all;
        if (job->total_assigned_processes < (ULONG)active_count) job->total_assigned_processes = (ULONG)active_count;
    }

    switch (JobObjectInformationClass)
    {
    case JobObjectBasicAccountingInformation:
        if (ReturnLength) *ReturnLength = sizeof(JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF);
        if (JobObjectInformationLength < sizeof(JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (JobObjectInformation)
        {
            JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF *info =
                (JOBOBJECT_BASIC_ACCOUNTING_INFORMATION_NPF *)JobObjectInformation;
            memset(info, 0, sizeof(*info));
            info->TotalProcesses = job ? job->total_assigned_processes : 0;
            info->ActiveProcesses = active_count;
            info->TotalTerminatedProcesses =
                (job && job->total_assigned_processes >= (ULONG)active_count)
                ? (job->total_assigned_processes - (ULONG)active_count) : 0;
        }
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectBasicAndIoAccountingInformation:
        if (ReturnLength) *ReturnLength = sizeof(JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION_NPF);
        if (JobObjectInformationLength < sizeof(JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (JobObjectInformation)
        {
            JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION_NPF *info =
                (JOBOBJECT_BASIC_AND_IO_ACCOUNTING_INFORMATION_NPF *)JobObjectInformation;
            memset(info, 0, sizeof(*info));
            info->BasicInfo.TotalProcesses = job ? job->total_assigned_processes : 0;
            info->BasicInfo.ActiveProcesses = active_count;
            info->BasicInfo.TotalTerminatedProcesses =
                (job && job->total_assigned_processes >= (ULONG)active_count)
                ? (job->total_assigned_processes - (ULONG)active_count) : 0;
        }
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectBasicLimitInformation:
        if (ReturnLength) *ReturnLength = sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF);
        if (JobObjectInformationLength < sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (JobObjectInformation)
        {
            if (job) memcpy(JobObjectInformation, &job->limits.BasicLimitInformation,
                            sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF));
            else memset(JobObjectInformation, 0, sizeof(JOBOBJECT_BASIC_LIMIT_INFORMATION_NPF));
        }
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectExtendedLimitInformation:
        if (ReturnLength) *ReturnLength = sizeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF);
        if (JobObjectInformationLength < sizeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (JobObjectInformation)
        {
            if (job) memcpy(JobObjectInformation, &job->limits, sizeof(job->limits));
            else memset(JobObjectInformation, 0, sizeof(JOBOBJECT_EXTENDED_LIMIT_INFORMATION_NPF));
        }
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectBasicProcessIdList: {
        ULONG returned;
        JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF *list =
            (JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF *)JobObjectInformation;
        ULONG max_ids = 0;
        ULONG filled = 0;

        if (JobObjectInformationLength < sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }

        if (JobObjectInformation)
        {
            ULONG all = 0;
            memset(JobObjectInformation, 0, JobObjectInformationLength);
            max_ids = (JobObjectInformationLength -
                       (ULONG)offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF, ProcessIdList)) / sizeof(ULONG_PTR);
            /* The number and the list must come from the same place.  The number came from the kernel and the list from the
             * members known here: "there are more" for ever, and Dropbox asked again and again with a larger buffer. */
            if (job && job->kernel_job && (all = job_kernel_members(job, list->ProcessIdList, max_ids)))
            {
                filled = all < max_ids ? all : max_ids;
                active_count = (int)all;
            }
            else if (job) active_count = job_count_alive_members_nolock(job);
            list->NumberOfAssignedProcesses = active_count;
            for (size_t i = 0; job && !all && i < job->member_capacity && filled < max_ids; ++i)
            {
                int pid = job->members[i];
                if (pid <= 0 || !myos_task_alive((uint32_t)pid)) continue;
                list->ProcessIdList[filled++] = (ULONG_PTR)(uintptr_t)pid;
            }
            list->NumberOfProcessIdsInList = filled;
        }
        returned = (ULONG)offsetof(JOBOBJECT_BASIC_PROCESS_ID_LIST_NPF, ProcessIdList[filled]);
        if (ReturnLength) *ReturnLength = returned;
        job_lock_release();
        return (filled < (ULONG)active_count) ? STATUS_MORE_ENTRIES : STATUS_SUCCESS;
    }

    case JobObjectBasicUIRestrictions:
        if (ReturnLength) *ReturnLength = sizeof(JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF);
        if (JobObjectInformationLength < sizeof(JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (JobObjectInformation)
        {
            JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF *info =
                (JOBOBJECT_BASIC_UI_RESTRICTIONS_NPF *)JobObjectInformation;
            memset(info, 0, sizeof(*info));
            info->UIRestrictionsClass = job ? job->ui_restrictions_class : 0;
        }
        job_lock_release();
        return STATUS_SUCCESS;

    case JobObjectAssociateCompletionPortInformation:
        if (ReturnLength) *ReturnLength = sizeof(JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF);
        if (JobObjectInformationLength < sizeof(JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF))
        {
            job_lock_release();
            return STATUS_INFO_LENGTH_MISMATCH;
        }
        if (JobObjectInformation)
        {
            JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF *info =
                (JOBOBJECT_ASSOCIATE_COMPLETION_PORT_NPF *)JobObjectInformation;
            memset(info, 0, sizeof(*info));
            if (job)
            {
                info->CompletionKey = job->completion_key;
                info->CompletionPort = job->completion_port;
            }
        }
        job_lock_release();
        return STATUS_SUCCESS;

    default:
        job_lock_release();
        return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtTerminateJobObject(HANDLE JobHandle, NTSTATUS ExitStatus)
{
    job_handle_t *entry;
    job_object_t *job;
    int *pids = NULL;
    int pids_capacity = 0;
    int current_member = 0;
    int pid_count;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtTerminateJobObject");
    DBG_ARG_HEX("JobHandle", JobHandle);
    DBG_SEP(); DBG_ARG_INT("ExitStatus", ExitStatus);
    DBG_END_ARGS();

    job_lock_acquire();
    entry = job_find_handle_nolock(JobHandle);
    if (!entry || !entry->job)
    {
        job_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    job = entry->job;
    pids_capacity = job ? (int)job->member_capacity : 0;
    if (pids_capacity > 0)
        pids = (int *)ntdll_myos_zalloc((size_t)pids_capacity * sizeof(*pids));
    if (!pids && pids_capacity > 0)
    {
        job_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    pid_count = job_collect_member_pids_nolock(job, pids, pids_capacity, &current_member);
    job_lock_release();

    /* what the members have started is in the job as well, and only the kernel has the whole list (again: one of them may just have
     * started another) */
    for (int round = 0; job->kernel_job && round < 3; ++round)
    {
        ULONG_PTR ids[256];
        int list[256], n = (int)job_kernel_members(job, ids, 256), others = 0;

        if (n > 256) n = 256;
        for (int i = 0; i < n; ++i)
        {
            list[i] = (int)ids[i];
            if (list[i] == ntdll_myos_current_process_id()) current_member = 1;
            else others++;
        }
        if (!others) break;
        job_kill_pid_list(list, n, ExitStatus, 0);
    }
    if (pid_count > 0 || current_member) job_kill_pid_list(pids, pid_count, ExitStatus, current_member);

    job_lock_acquire();
    if (job && job->used)
    {
        job_count_alive_members_nolock(job);
        job_try_destroy_nolock(job);
    }
    job_lock_release();
    if (pids) myos_free(pids);
    return STATUS_SUCCESS;
}
