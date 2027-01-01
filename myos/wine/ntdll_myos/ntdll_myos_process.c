/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_process.c — Process management: Nt* process → MyOS syscalls
 *
 * Maps NT process operations to MyOS task API:
 *   NtTerminateProcess      → myos_exit
 *   NtQueryInformationProcess → myos_get_task_info
 *   RtlExitUserProcess       → myos_exit
 */
#include "ntdll_myos_helpers.h"
#include "../../kernel/job_policy.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_arch.h"
#include "ntdll_myos_debug.h"
#include "ntdll_myos_win32srv.h"
#include "ntdll_myos_gfxsrv.h"
#include "dll_debug.h"
/* thread id from TEB.ClientId.UniqueThread (gs:0x48) without a syscall; 0 if unset */
static inline int myos_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    return (int)v;
}

#ifndef STATUS_PORT_NOT_SET
#define STATUS_PORT_NOT_SET ((NTSTATUS)0xC0000353L)
#endif
#ifndef STATUS_DATATYPE_MISALIGNMENT
#define STATUS_DATATYPE_MISALIGNMENT ((NTSTATUS)0x80000002L)
#endif
#ifndef STATUS_REVISION_MISMATCH
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059L)
#endif
#ifndef IMAGE_FILE_MACHINE_AMD64
#define IMAGE_FILE_MACHINE_AMD64 0x8664
#endif
#ifndef IMAGE_FILE_MACHINE_ARM64
#define IMAGE_FILE_MACHINE_ARM64 0xAA64
#endif
/* machine type of the EXEs this build can start (child processes: Firefox GPU/content processes) */
#if defined(__aarch64__)
#define MYOS_NATIVE_IMAGE_MACHINE IMAGE_FILE_MACHINE_ARM64
#else
#define MYOS_NATIVE_IMAGE_MACHINE IMAGE_FILE_MACHINE_AMD64
#endif
#ifndef IMAGE_FILE_MACHINE_I386
#define IMAGE_FILE_MACHINE_I386 0x014c
#endif

#define TOKEN_TYPE_PRIMARY_NPF 1
#define MYOS_TOKEN_GROUP_INITIAL_LOCAL 8
#define MYOS_MAX_TOKEN_APP_SID_LOCAL 68
#define PROCESS_CREATE_REMOTE_TEB_ADDRESS   0x10000u
extern ULONG_PTR ntdll_myos_cpu_mask(void);   /* ntdll_myos_misc.c: processors Wine programs see */
#define PROCESS_CREATE_REMOTE_PEB_ADDRESS   0x12000u    /* kernel/thread.h PE_PEB_VA */
#define PROCESS_CREATE_REMOTE_PARAMS_ADDRESS 0x14000u   /* kernel/thread.h PE_PARAMS_VA */

void * __stdcall NtCurrentTeb(void);
int __cdecl _myos_dbgprint(const char *fmt, ...);
int __cdecl _myos_errprint(const char *fmt, ...);
extern void ntdll_cleanup_tracked_handles(void);
extern void ntdll_cleanup_tracked_handles_keep(void);
/* NtTerminateProcess(NULL) ended every other thread (the leader's call; a worker's too since the kernel
 * parks the leader, 2026-11-25): the final NtTerminateProcess(self) may tear the handle tables down */
static volatile int ntdll_exit_others_gone;
/* The process is ending and the calling thread is the only one left: helper threads that finish somebody's I/O are gone, too */
int ntdll_is_last_thread(void) { return ntdll_exit_others_gone; }
extern void ntdll_myos_register_thread_info(int tid, int owner_pid, void *start_address,
                                            uintptr_t teb_address, int hide_from_debugger);
extern uint32_t ntdll_snapshot_file_handles(uint32_t *out, uint32_t capacity);
enum { ProcessHandleTable = 58 };
extern NTSTATUS __stdcall NtAllocateVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress,
                                                  ULONG_PTR ZeroBits, SIZE_T *RegionSize,
                                                  ULONG AllocationType, ULONG Protect);
extern NTSTATUS __stdcall NtCreateEvent(HANDLE *EventHandle, ACCESS_MASK DesiredAccess,
                                        POBJECT_ATTRIBUTES ObjectAttributes, ULONG EventType,
                                        UCHAR InitialState);
extern int ntdll_win32srv_retain_inherited_handles(const HANDLE *handles,
                                                   int count, int inherit_all);
extern NTSTATUS ntdll_myos_token_handle_to_id(HANDLE token_handle, int *token_id);
extern NTSTATUS ntdll_debug_attach_process(HANDLE debug_handle, int pid, int tid);
extern NTSTATUS ntdll_file_not_there(const char *path);            /* ntdll_myos_file.c */
extern int ntdll_name_is_invalid(const char *path);
extern NTSTATUS ntdll_debug_inherit_child_process(int parent_pid, int child_pid, int child_tid);

typedef struct _MYOS_PEB_MIN {
    unsigned char pad[0x10];
    void *ImageBaseAddress;
    unsigned char pad2[0x08];
    void *ProcessParameters;
} MYOS_PEB_MIN;

typedef struct _MYOS_TEB_MIN {
    unsigned char pad_ids[0x40];
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
    unsigned char pad_to_peb[0x10];
    MYOS_PEB_MIN *Peb;
} MYOS_TEB_MIN;

typedef struct _MYOS_RTL_USER_PROCESS_PARAMETERS_MIN {
    unsigned char pad[0x60];
    UNICODE_STRING ImagePathName;
    UNICODE_STRING CommandLine;
} MYOS_RTL_USER_PROCESS_PARAMETERS_MIN;

typedef struct process_meta {
    struct process_meta *next;
    int pid;
    uint32_t parent_pid;
    uint64_t create_time_100ns;
    ULONG cookie;
    UCHAR priority_class;
    UCHAR foreground;
    ULONG execute_flags;
    ULONG debug_flags;
    ULONG break_on_termination;
    ULONG default_hard_error_mode;
    LONG base_priority;
    uintptr_t affinity_mask;
    UCHAR priority_boost_disabled;
    UCHAR token_virtualization_enabled;
    ULONG page_priority;
    ULONG power_throttling_version;
    ULONG power_throttling_control_mask;
    ULONG power_throttling_state_mask;
    char image_path[260];
    UCHAR exit_known;       /* exit_status holds the exit code of the ended process */
    int32_t exit_status;
} process_meta_t;

static process_meta_t *process_meta_head = NULL;
static volatile LONG process_meta_lock = 0;
static void *myos_query_image_base_from_path(const char *path);

/* --------------------------------------------------------------------------
 * Process information structures
 * -------------------------------------------------------------------------- */
typedef struct _PROCESS_BASIC_INFORMATION {
    NTSTATUS  ExitStatus;
    PVOID     PebBaseAddress;
    uintptr_t AffinityMask;
    LONG      BasePriority;
    uintptr_t UniqueProcessId;
    uintptr_t InheritedFromUniqueProcessId;
} PROCESS_BASIC_INFORMATION;

typedef struct _SECTION_IMAGE_INFORMATION {
    PVOID TransferAddress;
    ULONG ZeroBits;
    SIZE_T MaximumStackSize;
    SIZE_T CommittedStackSize;
    ULONG SubSystemType;
    USHORT MinorSubsystemVersion;
    USHORT MajorSubsystemVersion;
    USHORT MajorOperatingSystemVersion;
    USHORT MinorOperatingSystemVersion;
    USHORT ImageCharacteristics;
    USHORT DllCharacteristics;
    USHORT Machine;
    UCHAR ImageContainsCode;
    UCHAR ImageFlags;
    ULONG LoaderFlags;
    ULONG ImageFileSize;
    ULONG CheckSum;
} SECTION_IMAGE_INFORMATION, *PSECTION_IMAGE_INFORMATION;

typedef struct _PROCESS_ACCESS_TOKEN {
    HANDLE Token;
    HANDLE Thread;
} PROCESS_ACCESS_TOKEN;

typedef struct _PROCESS_STACK_ALLOCATION_INFORMATION {
    SIZE_T ReserveSize;
    SIZE_T ZeroBits;
    PVOID  StackBase;
} PROCESS_STACK_ALLOCATION_INFORMATION;

typedef struct _PROCESS_STACK_ALLOCATION_INFORMATION_EX {
    ULONG PreferredNode;
    ULONG Reserved0;
    ULONG Reserved1;
    ULONG Reserved2;
    PROCESS_STACK_ALLOCATION_INFORMATION AllocInfo;
} PROCESS_STACK_ALLOCATION_INFORMATION_EX;

typedef struct _MEMORY_PRIORITY_INFORMATION {
    ULONG MemoryPriority;
} MEMORY_PRIORITY_INFORMATION;

typedef struct _PROCESS_POWER_THROTTLING_STATE {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
} PROCESS_POWER_THROTTLING_STATE;

typedef struct _PROCESS_LEAP_SECOND_INFO {
    ULONG Flags;
    ULONG Reserved;
} PROCESS_LEAP_SECOND_INFO;

#ifndef ProcessAccessToken
#define ProcessAccessToken 9
#endif
#ifndef ProcessDefaultHardErrorMode
#define ProcessDefaultHardErrorMode 12
#endif
#ifndef ProcessAffinityMask
#define ProcessAffinityMask 21
#endif
#ifndef ProcessThreadStackAllocation
#define ProcessThreadStackAllocation 41
#endif
#ifndef ProcessPagePriority
#define ProcessPagePriority 39
#endif
#ifndef ProcessTokenVirtualizationEnabled
#define ProcessTokenVirtualizationEnabled 48
#endif
#ifndef ProcessPowerThrottlingState
#define ProcessPowerThrottlingState 77
#endif
#ifndef ProcessLeapSecondInformation
#define ProcessLeapSecondInformation 97
#endif
#ifndef ProcessWineMakeProcessSystem
#define ProcessWineMakeProcessSystem 1000
#endif
#ifndef ProcessWineGrantAdminToken
#define ProcessWineGrantAdminToken 1002
#endif
#ifndef SYNCHRONIZE
#define SYNCHRONIZE 0x00100000u
#endif

#define MEMORY_PRIORITY_NORMAL 5
#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#define PROCESS_POWER_THROTTLING_VALID_FLAGS (PROCESS_POWER_THROTTLING_EXECUTION_SPEED | \
                                              PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)
#define PROCESS_LEAP_SECOND_INFO_FLAG_ENABLE_SIXTY_SECOND 0x1
#define PROCESS_LEAP_SECOND_INFO_VALID_FLAGS PROCESS_LEAP_SECOND_INFO_FLAG_ENABLE_SIXTY_SECOND

#define IMAGE_DOS_SIGNATURE 0x5A4D
#define IMAGE_NT_SIGNATURE  0x00004550
#define IMAGE_NT_OPTIONAL_HDR32_MAGIC 0x10b
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC 0x20b

#pragma pack(push,1)
typedef struct {
    USHORT e_magic;
    UCHAR  e_cblp[58];
    LONG   e_lfanew;
} MYOS_IMAGE_DOS_HEADER;

typedef struct {
    USHORT Machine;
    USHORT NumberOfSections;
    ULONG  TimeDateStamp;
    ULONG  PointerToSymbolTable;
    ULONG  NumberOfSymbols;
    USHORT SizeOfOptionalHeader;
    USHORT Characteristics;
} MYOS_IMAGE_FILE_HEADER;

typedef struct {
    ULONG Signature;
    MYOS_IMAGE_FILE_HEADER FileHeader;
} MYOS_IMAGE_NT_HEADERS_PREFIX;

typedef struct {
    USHORT Magic;
    UCHAR  MajorLinkerVersion;
    UCHAR  MinorLinkerVersion;
    ULONG  SizeOfCode;
    ULONG  SizeOfInitializedData;
    ULONG  SizeOfUninitializedData;
    ULONG  AddressOfEntryPoint;
    ULONG  BaseOfCode;
    ULONG  BaseOfData;
    ULONG  ImageBase;
    ULONG  SectionAlignment;
    ULONG  FileAlignment;
    USHORT MajorOperatingSystemVersion;
    USHORT MinorOperatingSystemVersion;
    USHORT MajorImageVersion;
    USHORT MinorImageVersion;
    USHORT MajorSubsystemVersion;
    USHORT MinorSubsystemVersion;
    ULONG  Win32VersionValue;
    ULONG  SizeOfImage;
    ULONG  SizeOfHeaders;
    ULONG  CheckSum;
    USHORT Subsystem;
    USHORT DllCharacteristics;
    ULONG  SizeOfStackReserve;
    ULONG  SizeOfStackCommit;
} MYOS_IMAGE_OPTIONAL_HEADER32_MIN;

typedef struct {
    USHORT Magic;
    UCHAR  MajorLinkerVersion;
    UCHAR  MinorLinkerVersion;
    ULONG  SizeOfCode;
    ULONG  SizeOfInitializedData;
    ULONG  SizeOfUninitializedData;
    ULONG  AddressOfEntryPoint;
    ULONG  BaseOfCode;
    ULONGLONG ImageBase;
    ULONG  SectionAlignment;
    ULONG  FileAlignment;
    USHORT MajorOperatingSystemVersion;
    USHORT MinorOperatingSystemVersion;
    USHORT MajorImageVersion;
    USHORT MinorImageVersion;
    USHORT MajorSubsystemVersion;
    USHORT MinorSubsystemVersion;
    ULONG  Win32VersionValue;
    ULONG  SizeOfImage;
    ULONG  SizeOfHeaders;
    ULONG  CheckSum;
    USHORT Subsystem;
    USHORT DllCharacteristics;
    ULONGLONG SizeOfStackReserve;
    ULONGLONG SizeOfStackCommit;
} MYOS_IMAGE_OPTIONAL_HEADER64_MIN;
#pragma pack(pop)

static void process_meta_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&process_meta_lock, 1)) myos_task_yield();
}

static void process_meta_lock_release(void)
{
    __sync_lock_release(&process_meta_lock);
}

#define K32_HANDLE_OFFSET 0x100

int ntdll_myos_current_process_id(void)
{
    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    if (teb && (intptr_t)teb->UniqueProcess > 0) return (int)(intptr_t)teb->UniqueProcess;
    return (int)myos_get_pid();
}

static int nt_current_thread_id(void)
{
    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    int tid = myos_fast_tid();
    if (tid <= 0) tid = myos_thread_self();
    if (tid > 0) return tid;
    if (teb && (intptr_t)teb->UniqueThread > 0) return (int)(intptr_t)teb->UniqueThread;
    return (int)myos_get_pid();
}

static MYOS_RTL_USER_PROCESS_PARAMETERS_MIN *current_process_parameters(void)
{
    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    if (!teb || !teb->Peb) return NULL;
    return (MYOS_RTL_USER_PROCESS_PARAMETERS_MIN *)teb->Peb->ProcessParameters;
}

static process_meta_t *process_meta_find_nolock(int pid)
{
    for (process_meta_t *m = process_meta_head; m; m = m->next) {
        if (m->pid == pid) return m;
    }
    return NULL;
}

static void process_capture_current_image_path(char *out, size_t out_len)
{
    MYOS_RTL_USER_PROCESS_PARAMETERS_MIN *params = current_process_parameters();

    if (!out || !out_len) return;
    out[0] = '\0';

    if (params && params->ImagePathName.Buffer && params->ImagePathName.Length)
        wchar_to_char(out, params->ImagePathName.Buffer, (int)out_len);
}

/* When task `id` (process or thread) was made, as a FILETIME.  From the kernel, never from the moment this process first
 * looks at it: every parent looked younger than its children then (busybox-w32's getppid() says 1, busybox sh waited for none
 * of its commands).  The kernel fixes it once: it was kept on the monotonic clock before and moved whenever NTP set the clock
 * after the start, so a program that had noted the time of its service no longer knew it (AnyDesk).  "Now" only for an id
 * nobody knows any more. */
uint64_t ntdll_myos_task_create_100ns(int id)
{
    uint64_t t[4];
    if (id > 0 && myos_task_times((uint32_t)id, 0, t) == 0) return t[0];
    return myos_timer_get_realtime_us() * 10ULL + 116444736000000000ULL;
}

static process_meta_t *process_meta_ensure(int pid, const char *image_path)
{
    process_meta_t *meta;

    if (pid <= 0) return NULL;

    process_meta_lock_acquire();
    meta = process_meta_find_nolock(pid);
    if (!meta) {
        meta = (process_meta_t *)myos_alloc(sizeof(*meta));
        if (meta) {
            memset(meta, 0, sizeof(*meta));
            meta->pid = pid;
            meta->create_time_100ns = ntdll_myos_task_create_100ns(pid);
            meta->priority_class = PROCESS_PRIOCLASS_NORMAL;
            meta->debug_flags = 1;
            meta->base_priority = 8;
            meta->affinity_mask = ntdll_myos_cpu_mask();
            meta->page_priority = MEMORY_PRIORITY_NORMAL;
            meta->power_throttling_version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
            meta->next = process_meta_head;
            process_meta_head = meta;
        }
    }
    if (meta && image_path && image_path[0]) {
        strncpy(meta->image_path, image_path, sizeof(meta->image_path) - 1);
        meta->image_path[sizeof(meta->image_path) - 1] = '\0';
    } else if (meta && !meta->image_path[0] && pid == ntdll_myos_current_process_id()) {
        process_capture_current_image_path(meta->image_path, sizeof(meta->image_path));
    }
    if (meta && !meta->parent_pid && pid == ntdll_myos_current_process_id())
        meta->parent_pid = (uint32_t)myos_get_parent_pid();
    if (meta && !meta->cookie) {
        uint64_t us = myos_timer_get_monotonic_us();
        meta->cookie = (ULONG)(pid ^ us ^ (us >> 16));
        if (!meta->cookie) meta->cookie = 0xdeadc0de;
    }
    process_meta_lock_release();
    return meta;
}

/* the processors this process may use */
uintptr_t ntdll_myos_process_affinity(void)
{
    process_meta_t *meta = process_meta_ensure(ntdll_myos_current_process_id(), NULL);
    return meta && meta->affinity_mask ? meta->affinity_mask : ntdll_myos_cpu_mask();
}

static process_meta_t *process_meta_lookup(int pid)
{
    process_meta_t *meta;
    process_meta_lock_acquire();
    meta = process_meta_find_nolock(pid);
    process_meta_lock_release();
    return meta;
}

/* NtOpenProcess of a process that has ended (ntdll_myos_stubs.c): this process started or opened it
 * before (it has a record here) */
int ntdll_myos_process_known(int pid)
{
    return pid > 0 && process_meta_lookup(pid) != NULL;
}

static void process_meta_set_parent_pid(int pid, uint32_t parent_pid)
{
    process_meta_t *meta;

    if (pid <= 0) return;
    process_meta_lock_acquire();
    meta = process_meta_find_nolock(pid);
    if (meta) meta->parent_pid = parent_pid;
    process_meta_lock_release();
}

void *ntdll_myos_query_process_image_base(int pid)
{
    process_meta_t *meta;
    MYOS_TEB_MIN *teb;

    if (pid <= 0) return NULL;

    if (pid == ntdll_myos_current_process_id())
    {
        teb = (MYOS_TEB_MIN *)NtCurrentTeb();
        if (!teb || !teb->Peb) return NULL;
        return teb->Peb->ImageBaseAddress;
    }

    meta = process_meta_lookup(pid);
    if (!meta || !meta->image_path[0]) return NULL;
    return myos_query_image_base_from_path(meta->image_path);
}

void ntdll_myos_debug_mark_process_flags(int pid, ULONG debug_flags)
{
    process_meta_t *meta;

    if (pid <= 0) return;
    meta = process_meta_ensure(pid, NULL);
    if (!meta) return;

    process_meta_lock_acquire();
    meta = process_meta_find_nolock(pid);
    if (meta) meta->debug_flags = debug_flags;
    process_meta_lock_release();
}

int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out)
{
    intptr_t v = (intptr_t)handle;
    int current_pid = ntdll_myos_current_process_id();

    if (!handle || v == -1) {
        if (pid_out) *pid_out = current_pid;
        process_meta_ensure(current_pid, NULL);
        return 1;
    }

    if (v > 0) {
        extern int ntdll_myos_raw_id_handle_known(int id);
        extern void ntdll_myos_stale_handle_note(int v, const char *kind, void *caller);
        int h = (int)v;
        int type = myos_handle_get_type(h);
        int pid = 0;
        /* a TASK handle, or a raw pid ntdll itself handed out as a handle - before, every other
         * positive value (an event, a closed number, ...) counted as a pid and acted on whatever
         * process had that id (ntdll_myos_thread.c, ntdll_myos_note_raw_id_handle) */
        if (type == MYOS_HANDLE_TYPE_TASK) pid = myos_handle_get_id(h);
        else if (myos_nth_rawid_id((HANDLE)v) > 0 && ntdll_myos_raw_id_handle_known(myos_nth_rawid_id((HANDLE)v)))
            pid = myos_nth_rawid_id((HANDLE)v);           /* a raw pid ntdll handed out (A4 step 2: its own range) */
        else if (type == 0) ntdll_myos_stale_handle_note((int)v, "process", __builtin_return_address(0));
        if (pid > 0) {
            if (pid_out) *pid_out = pid;
            process_meta_ensure(pid, NULL);
            return 1;
        }
    }

    return 0;
}

static NTSTATUS fill_process_path_info(PVOID ProcessInformation, ULONG ProcessInformationLength,
                                       PULONG ReturnLength, const char *path)
{
    size_t chars = path ? strlen(path) : 0;
    size_t bytes = chars * sizeof(WCHAR);
    size_t total = sizeof(UNICODE_STRING) + bytes + sizeof(WCHAR);
    UNICODE_STRING *us = (UNICODE_STRING *)ProcessInformation;
    WCHAR *buffer;

    if (ReturnLength) *ReturnLength = (ULONG)total;
    if (ProcessInformationLength < total) return STATUS_INFO_LENGTH_MISMATCH;

    buffer = (WCHAR *)((char *)ProcessInformation + sizeof(UNICODE_STRING));
    if (path) char_to_wchar(buffer, path, (int)chars + 1);
    else buffer[0] = 0;

    us->Length = (USHORT)bytes;
    us->MaximumLength = (USHORT)(bytes + sizeof(WCHAR));
    us->Buffer = buffer;
    return STATUS_SUCCESS;
}

static NTSTATUS myos_fill_image_info_from_path(const char *path, PSECTION_IMAGE_INFORMATION info)
{
    unsigned char header[8192];
    int fd;
    int got;
    MYOS_IMAGE_DOS_HEADER *dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;

    if (!path || !path[0] || !info) return STATUS_INVALID_PARAMETER;
    memset(info, 0, sizeof(*info));

    fd = myos_fopen(path, FMODE_READ);
    if (fd < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    got = myos_fread(fd, header, sizeof(header));
    myos_fclose(fd);
    if (got < (int)sizeof(*dos)) return STATUS_INVALID_IMAGE_FORMAT;

    dos = (MYOS_IMAGE_DOS_HEADER *)header;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        dos->e_lfanew + (LONG)sizeof(*nt) + (LONG)sizeof(USHORT) > got)
        return STATUS_INVALID_IMAGE_FORMAT;

    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(header + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return STATUS_INVALID_IMAGE_FORMAT;

    info->Machine = nt->FileHeader.Machine;
    info->ImageCharacteristics = nt->FileHeader.Characteristics;
    info->ImageContainsCode = 1;
    {
        unsigned char *opt = (unsigned char *)(nt + 1);
        USHORT magic = *(USHORT *)opt;
        if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt64 = (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)opt;
            info->TransferAddress = (PVOID)(uintptr_t)opt64->AddressOfEntryPoint;
            info->MaximumStackSize = (SIZE_T)opt64->SizeOfStackReserve;
            info->CommittedStackSize = (SIZE_T)opt64->SizeOfStackCommit;
            info->SubSystemType = opt64->Subsystem;
            info->MinorSubsystemVersion = opt64->MinorSubsystemVersion;
            info->MajorSubsystemVersion = opt64->MajorSubsystemVersion;
            info->MajorOperatingSystemVersion = opt64->MajorOperatingSystemVersion;
            info->MinorOperatingSystemVersion = opt64->MinorOperatingSystemVersion;
            info->DllCharacteristics = opt64->DllCharacteristics;
            info->ImageFileSize = opt64->SizeOfImage;
            info->CheckSum = opt64->CheckSum;
            return STATUS_SUCCESS;
        }
        if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
            MYOS_IMAGE_OPTIONAL_HEADER32_MIN *opt32 = (MYOS_IMAGE_OPTIONAL_HEADER32_MIN *)opt;
            info->TransferAddress = (PVOID)(uintptr_t)opt32->AddressOfEntryPoint;
            info->MaximumStackSize = (SIZE_T)opt32->SizeOfStackReserve;
            info->CommittedStackSize = (SIZE_T)opt32->SizeOfStackCommit;
            info->SubSystemType = opt32->Subsystem;
            info->MinorSubsystemVersion = opt32->MinorSubsystemVersion;
            info->MajorSubsystemVersion = opt32->MajorSubsystemVersion;
            info->MajorOperatingSystemVersion = opt32->MajorOperatingSystemVersion;
            info->MinorOperatingSystemVersion = opt32->MinorOperatingSystemVersion;
            info->DllCharacteristics = opt32->DllCharacteristics;
            info->ImageFileSize = opt32->SizeOfImage;
            info->CheckSum = opt32->CheckSum;
            return STATUS_SUCCESS;
        }
    }

    return STATUS_INVALID_IMAGE_FORMAT;
}

static NTSTATUS myos_fill_process_image_info(PSECTION_IMAGE_INFORMATION info)
{
    void *base;
    MYOS_IMAGE_DOS_HEADER *dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;

    if (!info) return STATUS_INVALID_PARAMETER;
    memset(info, 0, sizeof(*info));

    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    if (!teb || !teb->Peb) return STATUS_UNSUCCESSFUL;
    base = teb->Peb->ImageBaseAddress;
    if (!base) return STATUS_UNSUCCESSFUL;

    dos = (MYOS_IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0) return STATUS_INVALID_IMAGE_FORMAT;

    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)((char *)base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return STATUS_INVALID_IMAGE_FORMAT;

    info->Machine = nt->FileHeader.Machine;
    info->ImageCharacteristics = nt->FileHeader.Characteristics;
    info->ImageContainsCode = 1;

    {
        unsigned char *opt = (unsigned char *)(nt + 1);
        USHORT magic = *(USHORT *)opt;
        if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt64 = (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)opt;
            info->TransferAddress = (PVOID)((char *)base + opt64->AddressOfEntryPoint);
            info->MaximumStackSize = (SIZE_T)opt64->SizeOfStackReserve;
            info->CommittedStackSize = (SIZE_T)opt64->SizeOfStackCommit;
            info->SubSystemType = opt64->Subsystem;
            info->MinorSubsystemVersion = opt64->MinorSubsystemVersion;
            info->MajorSubsystemVersion = opt64->MajorSubsystemVersion;
            info->MajorOperatingSystemVersion = opt64->MajorOperatingSystemVersion;
            info->MinorOperatingSystemVersion = opt64->MinorOperatingSystemVersion;
            info->DllCharacteristics = opt64->DllCharacteristics;
            info->CheckSum = opt64->CheckSum;
            /* A 64-bit .NET program (built for x64 / ARM64, or the PE32+ form of AnyCPU) has no
             * entry point and no import of mscoree: the loader has to see that it is an IL-only
             * image (LoaderFlags, ComPlusILOnly) and start it through mscoree!_CorExeMain.
             * Without this the thread started at the image base and ran the DOS header. */
            {
                ULONG dirs = *(ULONG *)(opt + 108);                       /* NumberOfRvaAndSizes */
                ULONG rva = dirs > 14 ? *(ULONG *)(opt + 112 + 14 * 8) : 0;
                ULONG size = dirs > 14 ? *(ULONG *)(opt + 112 + 14 * 8 + 4) : 0;
                if (rva && size >= 0x48 && rva < opt64->SizeOfImage)
                {
                    ULONG flags = *(ULONG *)((char *)base + rva + 16);    /* IMAGE_COR20_HEADER.Flags */
                    info->LoaderFlags = 1;
                    if (flags & 1) info->ImageFlags |= 0x02;              /* COMIMAGE_FLAGS_ILONLY -> ComPlusILOnly */
                }
            }
        } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
            MYOS_IMAGE_OPTIONAL_HEADER32_MIN *opt32 = (MYOS_IMAGE_OPTIONAL_HEADER32_MIN *)opt;
            info->TransferAddress = (PVOID)((char *)base + opt32->AddressOfEntryPoint);
            info->MaximumStackSize = (SIZE_T)opt32->SizeOfStackReserve;
            info->CommittedStackSize = (SIZE_T)opt32->SizeOfStackCommit;
            info->SubSystemType = opt32->Subsystem;
            info->MinorSubsystemVersion = opt32->MinorSubsystemVersion;
            info->MajorSubsystemVersion = opt32->MajorSubsystemVersion;
            info->MajorOperatingSystemVersion = opt32->MajorOperatingSystemVersion;
            info->MinorOperatingSystemVersion = opt32->MinorOperatingSystemVersion;
            info->DllCharacteristics = opt32->DllCharacteristics;
            info->CheckSum = opt32->CheckSum;
        } else return STATUS_INVALID_IMAGE_FORMAT;
    }

    return STATUS_SUCCESS;
}

static void *myos_query_image_base_from_path(const char *path)
{
    unsigned char header[8192];
    int fd;
    int got;
    MYOS_IMAGE_DOS_HEADER *dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;

    if (!path || !path[0]) return NULL;

    fd = myos_fopen(path, FMODE_READ);
    if (fd < 0) return NULL;
    got = myos_fread(fd, header, sizeof(header));
    myos_fclose(fd);
    if (got < (int)sizeof(*dos)) return NULL;

    dos = (MYOS_IMAGE_DOS_HEADER *)header;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        dos->e_lfanew + (LONG)sizeof(*nt) + (LONG)sizeof(USHORT) > got)
        return NULL;

    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(header + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;

    {
        unsigned char *opt = (unsigned char *)(nt + 1);
        USHORT magic = *(USHORT *)opt;

        if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        {
            MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt64 = (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)opt;
            return (void *)(uintptr_t)opt64->ImageBase;
        }
        if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        {
            MYOS_IMAGE_OPTIONAL_HEADER32_MIN *opt32 = (MYOS_IMAGE_OPTIONAL_HEADER32_MIN *)opt;
            return (void *)(uintptr_t)opt32->ImageBase;
        }
    }

    return NULL;
}

typedef struct {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
} PS_UNICODE_STRING;

typedef struct {
    ULONG MaximumLength;
    ULONG Length;
    ULONG Flags;
    ULONG DebugFlags;
    HANDLE ConsoleHandle;
    ULONG ConsoleFlags;
    HANDLE StandardInput;
    HANDLE StandardOutput;
    HANDLE StandardError;
    PS_UNICODE_STRING CurrentDirectory_DosPath;
    HANDLE CurrentDirectory_Handle;
    PS_UNICODE_STRING DllPath;
    PS_UNICODE_STRING ImagePathName;
    PS_UNICODE_STRING CommandLine;
    WCHAR *Environment;
    ULONG StartupNumbers[9];            /* dwX .. dwFlags, wShowWindow */
    PS_UNICODE_STRING WindowTitle;
    PS_UNICODE_STRING Desktop;
} RTL_USER_PROCESS_PARAMETERS_PS;

/* Convert the caller's UTF-16 environment block ("K=V\0K=V\0\0") into the
 * UTF-8 double-NUL block that myos_start_task_env() expects. Returns a
 * myos_alloc'd buffer or NULL when there is no usable environment. */
static char *process_build_env_block(const RTL_USER_PROCESS_PARAMETERS_PS *params)
{
    const WCHAR *env;
    size_t wlen = 0, len;
    char *out;

    if (!params || params->MaximumLength < offsetof(RTL_USER_PROCESS_PARAMETERS_PS, Environment) + sizeof(WCHAR *))
        return NULL;
    env = params->Environment;
    if (!env || !env[0]) return NULL;
    while (!(env[wlen] == 0 && env[wlen + 1] == 0)) {
        wlen++;
        if (wlen > 65536) return NULL;
    }
    out = (char *)myos_alloc((uint32_t)wlen * 3 + 2 + 96);
    if (!out) return NULL;
    len = (size_t)myos_wide_to_utf8(env, (int)wlen, out, (int)wlen * 3);
    out[len] = 0;
    out[len + 1] = 0;
    {
        /* WINEUSERNAME belongs to every process (Wine adds it at process start, whatever block
         * the parent passed): sspicli's GetUserNameEx reads it.  A block made by
         * CreateEnvironmentBlock() - services.exe starts its services with one - has none, and
         * GetUserName failed in every service: rsaenh then refused each CryptAcquireContext, the
         * certificate checks of Google's updater service had no hash provider.  Take the block's
         * USERNAME, else the caller's own value. */
        extern int _strnicmp(const char *a, const char *b, size_t n);
        const char *v, *user = NULL;
        int have = 0;
        for (v = out; *v; v += strlen(v) + 1) {
            if (!_strnicmp(v, "WINEUSERNAME=", 13)) have = 1;
            if (!_strnicmp(v, "USERNAME=", 9) && v[9]) user = v + 9;
        }
        if (!have) {
            extern const char *myos_getenv(const char *name);
            if (!user) user = myos_getenv("WINEUSERNAME");
            if (user && user[0] && strlen(user) < 64) {
                char *e = out + len + 1;       /* behind the last variable's terminator */
                size_t n;
                if (wlen == 0) e = out;
                memcpy(e, "WINEUSERNAME=", 13);
                n = strlen(user);
                memcpy(e + 13, user, n);
                e[13 + n] = 0;
                e[13 + n + 1] = 0;
            }
        }
    }
    return out;
}

/* The creator's STARTUPINFO.lpReserved2 = RuntimeInfo of the process parameters (offset 0xE0 of
 * RTL_USER_PROCESS_PARAMETERS on 64-bit, behind StartupInfo and WindowTitle/Desktop/ShellInfo):
 * the C runtime's fd table of a _spawn* call - busybox-w32's ash hands its pipeline pipes to the
 * stages that way and the child's CRT maps fds 0..n from it (without it the first stage wrote to
 * the console and `sed` read the keyboard) -, Cygwin/MSYS2's child_info.  The kernel builds the
 * child's parameters itself and has no field for it, so it travels as the hidden variable
 * "=MyOSRuntimeInfo=<hex>"; the child's init_user_process_params (wine_src/dlls/ntdll/env.c)
 * takes it out of the environment and puts it back into RuntimeInfo.  The handles inside are
 * inherited under the same values (handle inheritance keeps the numbers). */
#define PS_RUNTIMEINFO_OFFSET 0xE0
static char *process_env_add_runtime(char *block, const RTL_USER_PROCESS_PARAMETERS_PS *params)
{
    static const char name[] = "=MyOSRuntimeInfo=";
    static const char hexd[] = "0123456789abcdef";
    const PS_UNICODE_STRING *rt;
    const unsigned char *src;
    size_t used = 0, n, i;
    char *nb, *e;

    if (!block || !params || params->MaximumLength < PS_RUNTIMEINFO_OFFSET + sizeof(PS_UNICODE_STRING))
        return block;
    rt = (const PS_UNICODE_STRING *)((const char *)params + PS_RUNTIMEINFO_OFFSET);
    n = rt->Length;
    if (!rt->Buffer || !n) return block;
    if (n > 8192) {                       /* the kernel keeps 32 KB of environment per process */
        extern void myos_print(const char *s);
        myos_print("[NTDLL] CreateProcess: STARTUPINFO.lpReserved2 too large to pass on\n");
        return block;
    }
    while (block[used]) used += strlen(block + used) + 1;      /* offset of the final NUL */
    nb = (char *)myos_alloc((uint32_t)(used + sizeof(name) + 2 * n + 2));
    if (!nb) return block;
    memcpy(nb, block, used);
    e = nb + used;
    memcpy(e, name, sizeof(name) - 1);
    e += sizeof(name) - 1;
    src = (const unsigned char *)rt->Buffer;
    for (i = 0; i < n; i++) {
        *e++ = hexd[src[i] >> 4];
        *e++ = hexd[src[i] & 15];
    }
    *e++ = 0;
    *e = 0;
    myos_free(block);
    {
        static int logged;
        if (logged++ < 3) {
            extern void myos_print(const char *s);
            char line[96];
            _snprintf(line, sizeof(line), "[NTDLL] CreateProcess: STARTUPINFO.lpReserved2 (%u bytes) passed on\n",
                      (unsigned)n);
            myos_print(line);
        }
    }
    return nb;
}

/* Sockets a child inherits (handles of ntdll_myos_afd.c's table, not kernel handle-table entries):
 * the kernel knows nothing about these handle values, so their description travels as the hidden
 * variable "=MyOSSockets=<spec>" (ntdll_afd_inherit_spec); the child's init_user_process_params
 * (wine_src/dlls/ntdll/env.c) takes it out of the environment, installs the sockets under the same
 * handle values and makes them its std handles where the creator's were (STARTF_USESTDHANDLES:
 * Win32-OpenSSH starts sshd-session.exe with the client socket as stdin/stdout).  The kernel
 * references are added after the child exists (NtCreateUserProcess, before it runs). */
extern int ntdll_afd_is_handle(HANDLE h);
extern int ntdll_afd_get_fd(HANDLE h);
extern int ntdll_afd_collect_inheritable(HANDLE *out, int max);
extern int ntdll_afd_inherit_spec(const HANDLE *list, int n, const HANDLE std[3], char *out, size_t cap);
static char *process_env_add_sockets(char *block, const RTL_USER_PROCESS_PARAMETERS_PS *params,
                                     const HANDLE *list, int n)
{
    static const char name[] = "=MyOSSockets=";
    HANDLE std[3] = { 0, 0, 0 };
    char spec[4096];
    size_t used = 0, len;
    char *nb;

    if (!block || n <= 0) return block;          /* no block: the kernel passes the creator's own */
    if (params) {
        HANDLE h[3] = { params->StandardInput, params->StandardOutput, params->StandardError };
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < n; k++)
                if (h[i] && h[i] == list[k]) std[i] = h[i];
    }
    if (!ntdll_afd_inherit_spec(list, n, std, spec, sizeof(spec))) return block;
    len = strlen(spec);
    while (block[used]) used += strlen(block + used) + 1;      /* offset of the final NUL */
    nb = (char *)myos_alloc((uint32_t)(used + sizeof(name) + len + 2));
    if (!nb) return block;
    memcpy(nb, block, used);
    memcpy(nb + used, name, sizeof(name) - 1);
    memcpy(nb + used + sizeof(name) - 1, spec, len);
    nb[used + sizeof(name) - 1 + len] = 0;
    nb[used + sizeof(name) + len] = 0;
    myos_free(block);
    {
        static int logged;
        if (logged++ < 8) {
            char line[160];
            _snprintf(line, sizeof(line), "[NTDLL] CreateProcess: %d socket(s) passed on (std %p %p %p)\n",
                      n, std[0], std[1], std[2]);
            myos_print(line);
        }
    }
    return nb;
}

extern int ntdll_section_handle_code(HANDLE h);                                  /* ntdll_myos_misc.c: section id * 2, + 1 = read-only alias */
extern int ntdll_section_inherit_code_to(int code, uint32_t child_pid);

/* Sections a child inherits (codes of handles, the inherit flag kept in ntdll's own table):
 * "=MyOSSections=<code>,<code>,..." - the child's init_user_process_params flags them again, so it hands
 * them on to its own children (see ntdll_section_inherit_install in ntdll_myos_misc.c). */
static char *process_env_add_sections(char *block, const int *ids, int n)
{
    static const char name[] = "=MyOSSections=";
    char spec[2048];
    size_t used = 0, len = 0;
    char *nb;

    if (!block || n <= 0) return block;
    for (int i = 0; i < n && len + 12 < sizeof(spec); i++)
        len += (size_t)_snprintf(spec + len, sizeof(spec) - len, i ? ",%d" : "%d", ids[i]);
    spec[len] = 0;
    while (block[used]) used += strlen(block + used) + 1;      /* offset of the final NUL */
    nb = (char *)myos_alloc((uint32_t)(used + sizeof(name) + len + 2));
    if (!nb) return block;
    memcpy(nb, block, used);
    memcpy(nb + used, name, sizeof(name) - 1);
    memcpy(nb + used + sizeof(name) - 1, spec, len);
    nb[used + sizeof(name) - 1 + len] = 0;
    nb[used + sizeof(name) + len] = 0;
    myos_free(block);
    return nb;
}

/* What else a Windows child has to know of its start: which console it gets - what kernelbase made of the creation flags - and
 * STARTUPINFO's numbers and title, for which the kernel's process parameters have no room (a program started maximized or hidden
 * did not hear of it).  "=MyOSStart=K,M,C,n0..n8,TITLE" (hex): K = N a new console, H one without a window, 0 none, P the first program in
 * a pseudo console, I the
 * creator's; M = the std handles left out on purpose (not in a pseudo console: there the console's streams stand in for each of them,
 * and Windows Terminal starts every program so; build/apptest/apps/ptyduplex.cpp); C = ConsoleFlags; n = dwX .. wShowWindow.  Native programs send none.
 * The child takes it out again (wine_src/dlls/ntdll/env.c). */
static char *process_env_add_start(char *block, const RTL_USER_PROCESS_PARAMETERS_PS *params, int window_program)
{
    static const char name[] = "=MyOSStart=";
    extern int console_pty_is_ref(HANDLE console_handle);
    const ULONG *num;
    const WCHAR *title;
    char spec[1100], *nb;
    size_t used = 0, len;
    int ch, kind, none = 0, n, title_len, i, pseudo;

    if (!block || !params || params->MaximumLength < offsetof(RTL_USER_PROCESS_PARAMETERS_PS, Desktop)) return block;
    num = params->StartupNumbers;
    title = params->WindowTitle.Buffer;
    title_len = title ? params->WindowTitle.Length / (int)sizeof(WCHAR) : 0;
    ch = (int)(intptr_t)params->ConsoleHandle;
    pseudo = console_pty_is_ref(params->ConsoleHandle);
    kind = ch == -1 ? 'N' : ch == -2 ? 'H' : ch == 0 ? '0' : pseudo ? 'P' : 'I';
    if (window_program) kind = 'I';                              /* has none in any case */
    if ((num[7] & 0x100) && !pseudo)                             /* STARTF_USESTDHANDLES */
        none = (params->StandardInput ? 0 : 1) | (params->StandardOutput ? 0 : 2) | (params->StandardError ? 0 : 4);
    n = _snprintf(spec, sizeof(spec), "%c,%x,%x", kind, none, (unsigned)(params->ConsoleFlags & 1));
    for (i = 0; i < 9; i++) n += _snprintf(spec + n, sizeof(spec) - (size_t)n, ",%x", (unsigned)num[i]);
    spec[n++] = ',';
    if (title_len > 260) title_len = 260;
    i = title_len > 0 ? myos_wide_to_utf8(title, title_len, spec + n, (int)sizeof(spec) - n - 1) : 0;
    n += i > 0 ? i : 0;
    spec[n] = 0;
    for (i = 0; i < n; i++) if (!spec[i]) { spec[i] = 0; n = i; break; }
    len = (size_t)n;
    while (block[used]) used += strlen(block + used) + 1;        /* offset of the final NUL */
    nb = (char *)myos_alloc((uint32_t)(used + sizeof(name) + len + 2));
    if (!nb) return block;
    memcpy(nb, block, used);
    memcpy(nb + used, name, sizeof(name) - 1);
    memcpy(nb + used + sizeof(name) - 1, spec, len);
    nb[used + sizeof(name) - 1 + len] = 0;
    nb[used + sizeof(name) + len] = 0;
    myos_free(block);
    return nb;
}

/* The folder the creator named with SetDllDirectory: Windows hands it to the child in DllPath of the process parameters, and WinDbg starts itself again for that (build/apptest/apps/dlldirkid.c).
 * The kernel writes that field itself, so the folder travels as "=MyOSDllFolder=<path>"; the child's init_user_process_params (wine_src/dlls/ntdll/env.c) puts it into DllPath. */
static char *process_env_add_dll_folder(char *block, const RTL_USER_PROCESS_PARAMETERS_PS *params)
{
    static const char name[] = "=MyOSDllFolder=";
    const WCHAR *w = params ? params->DllPath.Buffer : NULL;
    int n = w ? params->DllPath.Length / (int)sizeof(WCHAR) : 0, i;
    size_t used = 0;
    char *nb, *e;

    for (i = 0; i < n; i++) if (w[i] == ';') return block;       /* a whole search path, not a folder */
    if (!block || n <= 0) return block;
    while (block[used]) used += strlen(block + used) + 1;        /* offset of the final NUL */
    nb = (char *)myos_alloc((uint32_t)(used + sizeof(name) + 3 * (size_t)n + 2));
    if (!nb) return block;
    memcpy(nb, block, used);
    e = nb + used;
    memcpy(e, name, sizeof(name) - 1);
    e += sizeof(name) - 1;
    i = myos_wide_to_utf8(w, n, e, 3 * n);
    if (i > 0) e += i;
    e[0] = e[1] = 0;
    myos_free(block);
    return nb;
}

/* UTF-16 -> UTF-8: the kernel takes names, command lines and the environment in UTF-8 and gives them to the child as UTF-16 */
static void unicode_slice_to_utf8(const WCHAR *src, size_t wlen, char *out, size_t out_len)
{
    if (!out || !out_len) return;
    out[src ? myos_wide_to_utf8(src, (int)wlen, out, (int)out_len - 1) : 0] = '\0';
}

static int process_ascii_tolower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int process_ascii_icontains(const char *s, const char *needle)
{
    size_t needle_len;

    if (!s || !needle) return 0;
    needle_len = strlen(needle);
    if (!needle_len) return 1;

    for (; *s; s++) {
        size_t i;

        for (i = 0; i < needle_len; i++) {
            if (!s[i]) return 0;
            if (process_ascii_tolower((unsigned char)s[i]) !=
                process_ascii_tolower((unsigned char)needle[i]))
                break;
        }
        if (i == needle_len) return 1;
    }
    return 0;
}

static int process_debug_salmon_path(const char *path)
{
    return process_ascii_icontains(path, "salmon");
}

static void process_debug_create_call(const char *path, const char *cmdline,
                                      ULONG process_flags, ULONG thread_flags)
{
    static int log_count;

    if (log_count >= 16) return;
    log_count++;
    _myos_dbgprint("[NTCREATE-PROC] path='%s' cmd='%s' pflags=0x%lx tflags=0x%lx\n",
                   path ? path : "(null)", cmdline ? cmdline : "",
                   (unsigned long)process_flags, (unsigned long)thread_flags);
}

static void process_debug_create_entry(RTL_USER_PROCESS_PARAMETERS_PS *params,
                                       PPS_ATTRIBUTE_LIST attr_list,
                                       ULONG process_flags, ULONG thread_flags)
{
    static int log_count;
    ULONG image_len = 0, cmd_len = 0;
    void *image_buf = NULL, *cmd_buf = NULL;
    size_t attr_count = 0;

    if (log_count >= 16) return;
    log_count++;

    if (attr_list && attr_list->TotalLength >= sizeof(SIZE_T))
        attr_count = (attr_list->TotalLength - sizeof(SIZE_T)) / sizeof(PS_ATTRIBUTE);
    if (params) {
        image_len = params->ImagePathName.Length;
        image_buf = params->ImagePathName.Buffer;
        cmd_len = params->CommandLine.Length;
        cmd_buf = params->CommandLine.Buffer;
    }

    _myos_dbgprint("[NTCREATE-ENTRY] params=%p attr=%p attr_count=%lu image_len=%lu image_buf=%p cmd_len=%lu cmd_buf=%p pflags=0x%lx tflags=0x%lx\n",
                   params, attr_list, (unsigned long)attr_count,
                   (unsigned long)image_len, image_buf,
                   (unsigned long)cmd_len, cmd_buf,
                   (unsigned long)process_flags, (unsigned long)thread_flags);
}

static void normalize_nt_path_ascii(char *path)
{
    size_t len;

    if (!path || !path[0]) return;

    if (!strncmp(path, "\\??\\", 4) || !strncmp(path, "\\\\?\\", 4))
        memmove(path, path + 4, strlen(path + 4) + 1);

    len = strlen(path);
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/') path[i] = '\\';
    }
}

static void process_unicode_path_to_utf8(const WCHAR *src, size_t wlen, char *out, size_t out_len)
{
    unicode_slice_to_utf8(src, wlen, out, out_len);
    normalize_nt_path_ascii(out);
}

static void process_extract_cmdline_tail(const WCHAR *src, size_t wlen, char *out, size_t out_len)
{
    size_t i = 0;

    if (!out || !out_len) return;
    out[0] = '\0';
    if (!src || !wlen) return;

    if (src[0] == '"') {
        i = 1;
        while (i < wlen && src[i] != '"') i++;
        if (i < wlen) i++;
    } else {
        while (i < wlen && src[i] != ' ' && src[i] != '\t') i++;
    }
    while (i < wlen && (src[i] == ' ' || src[i] == '\t')) i++;

    unicode_slice_to_utf8(src + i, wlen - i, out, out_len);
}

static size_t process_attr_count(PPS_ATTRIBUTE_LIST attr_list)
{
    if (!attr_list || attr_list->TotalLength < sizeof(SIZE_T)) return 0;
    return (attr_list->TotalLength - sizeof(SIZE_T)) / sizeof(PS_ATTRIBUTE);
}

static PS_ATTRIBUTE *process_find_attribute(PPS_ATTRIBUTE_LIST attr_list, ULONG_PTR attribute)
{
    size_t count = process_attr_count(attr_list);

    for (size_t i = 0; i < count; i++) {
        if (attr_list->Attributes[i].Attribute == attribute)
            return &attr_list->Attributes[i];
    }
    return NULL;
}

static UCHAR priority_class_to_base_class(UCHAR priority_class)
{
    if (priority_class < PROCESS_PRIOCLASS_IDLE || priority_class > PROCESS_PRIOCLASS_ABOVE_NORMAL)
        return PROCESS_PRIOCLASS_NORMAL;
    return priority_class;
}

static LONG priority_class_to_base_priority(UCHAR priority_class)
{
    switch (priority_class_to_base_class(priority_class)) {
    case PROCESS_PRIOCLASS_IDLE:
        return 4;
    case PROCESS_PRIOCLASS_BELOW_NORMAL:
        return 6;
    case PROCESS_PRIOCLASS_ABOVE_NORMAL:
        return 10;
    case PROCESS_PRIOCLASS_HIGH:
        return 13;
    case PROCESS_PRIOCLASS_REALTIME:
        return 24;
    default:
        return 8;
    }
}

static UCHAR process_priority_from_attr(PPS_ATTRIBUTE_LIST attr_list)
{
    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_PRIORITY_CLASS);

    if (!attr || !attr->ValuePtr || !attr->Size) return PROCESS_PRIOCLASS_NORMAL;
    if (attr->Size >= sizeof(PROCESS_PRIORITY_CLASS))
        return priority_class_to_base_class(((PROCESS_PRIORITY_CLASS *)attr->ValuePtr)->PriorityClass);
    return priority_class_to_base_class(*(UCHAR *)attr->ValuePtr);
}

static NTSTATUS process_collect_handle_list(PPS_ATTRIBUTE_LIST attr_list,
                                            const HANDLE **handles_out, int *count_out)
{
    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_HANDLE_LIST);

    if (handles_out) *handles_out = NULL;
    if (count_out) *count_out = 0;
    if (!attr) return STATUS_SUCCESS;
    if (attr->Size % sizeof(HANDLE)) return STATUS_INVALID_PARAMETER;
    if (attr->Size && !attr->ValuePtr) return STATUS_INVALID_PARAMETER;
    if (!attr->Size) return STATUS_SUCCESS;

    if (handles_out) *handles_out = (const HANDLE *)attr->ValuePtr;
    if (count_out) *count_out = (int)(attr->Size / sizeof(HANDLE));
    return STATUS_SUCCESS;
}

static int process_get_image_path(RTL_USER_PROCESS_PARAMETERS_PS *params,
                                  PPS_ATTRIBUTE_LIST attr_list,
                                  char *path, size_t path_len)
{
    if (!path || !path_len) return 0;
    path[0] = '\0';

    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_IMAGE_NAME);
    if (attr && attr->ValuePtr && attr->Size >= sizeof(WCHAR)) {
        process_unicode_path_to_utf8((const WCHAR *)attr->ValuePtr,
                                      attr->Size / sizeof(WCHAR), path, path_len);
        return path[0] != '\0';
    }

    if (params && params->ImagePathName.Buffer && params->ImagePathName.Length) {
        process_unicode_path_to_utf8(params->ImagePathName.Buffer,
                                      params->ImagePathName.Length / sizeof(WCHAR),
                                      path, path_len);
        return path[0] != '\0';
    }

    return 0;
}

enum process_syscall_nr {           /* raw syscall numbers (position in kernel/syscall_list.h) */
#define SYSCALL_ENTRY(id, name, handler) PROCESS_##id,
#include "../../kernel/syscall_list.h"
#undef SYSCALL_ENTRY
};

/* Kernels from version 0x101 on take a complete command line (myos_start_task_env_ex flag 2): the
 * child then sees lpCommandLine unchanged, argv[0] included, like on Windows.  Older kernels put
 * the program path in front of what they get, so they are handed the arguments behind argv[0]. */
static int process_kernel_takes_full_cmdline(void)
{
    static int known = -1;
    if (known < 0) known = myos_arch_syscall(PROCESS_NR_VERSION, 0, 0, 0, 0) >= 0x101;
    return known;
}

/* The command line for myos_start_task_env_ex: the complete one (sets flag 2 in *flags) or, for an
 * older kernel, the arguments behind argv[0]; UTF-8, up to Windows' 32766 characters.  NULL = no memory (the caller falls back); myos_free() it. */
/* A MyOS-native program (CALC.EXE, FILEMGR.EXE, a test program) started by a Windows program.
 * The kernel gives a child its creator's mode, so such a program ran through Wine's loader, which
 * does not know MyOS' own DLLs: it ended with 0xC0000135 before its first line (Open Salamander:
 * Enter on C:\CALC.EXE did nothing).  The rule is the launcher's: a 64-bit image that imports
 * myos.dll and whose file name has no lowercase letter is a MyOS build output - unless it lies in
 * the Windows tree, where Wine's own test and helper programs (WTEST*.EXE, TRAYHOST.EXE) import
 * myos.dll as well and are Windows programs. */
static int process_native_rd(int fd, unsigned int off, void *buf, unsigned int n)
{
    if (myos_fseek(fd, (int)off, 0) < 0) return 0;
    return myos_fread(fd, buf, n) == (int)n;
}
static unsigned int process_native_u32(const unsigned char *b)
{
    return (unsigned int)b[0] | ((unsigned int)b[1] << 8) | ((unsigned int)b[2] << 16) | ((unsigned int)b[3] << 24);
}
static int process_image_is_myos_native(const char *path)
{
    static const char win_tree[] = "C:\\WINDOWS\\";
    const char *file = path, *q;
    unsigned char h[24 + 240], sec[40], desc[20];
    unsigned int pe, nsec, optsz, imp_rva, sec_off, imp_off = 0, sec_va = 0, sec_raw = 0, i;
    int fd, native = 0, has_dot_exe = 0;

    if (!path || !path[0]) return 0;
    for (i = 0; win_tree[i]; i++) {
        char c = path[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c == '/') c = '\\';
        if (c != win_tree[i]) break;
    }
    if (!win_tree[i]) return 0;
    for (q = path; *q; q++) if (*q == '\\' || *q == '/') file = q + 1;
    for (q = file; *q; q++) {
        if (*q >= 'a' && *q <= 'z') return 0;
        if (q[0] == '.' && q[1] == 'E' && q[2] == 'X' && q[3] == 'E' && !q[4]) has_dot_exe = 1;
    }
    if (!has_dot_exe) return 0;
    if ((fd = myos_fopen(path, FMODE_READ)) < 0) return 0;
    if (process_native_rd(fd, 0, h, 64) && h[0] == 'M' && h[1] == 'Z' &&
        (pe = process_native_u32(h + 0x3C)) < 0x10000 &&
        process_native_rd(fd, pe, h, sizeof(h)) && h[0] == 'P' && h[1] == 'E' &&
        (h[24] | (h[25] << 8)) == 0x20B)
    {
        nsec = h[6] | (h[7] << 8);
        optsz = h[20] | (h[21] << 8);
        if (optsz >= 112 + 16) {
            imp_rva = process_native_u32(h + 24 + 112 + 8);
            sec_off = pe + 24 + optsz;
            for (i = 0; imp_rva && i < nsec && i < 96; i++) {
                unsigned int va, vs, raw, rs;
                if (!process_native_rd(fd, sec_off + i * 40, sec, 40)) break;
                vs = process_native_u32(sec + 8); va = process_native_u32(sec + 12);
                rs = process_native_u32(sec + 16); raw = process_native_u32(sec + 20);
                if (vs < rs) vs = rs;
                if (imp_rva >= va && imp_rva < va + vs) { sec_va = va; sec_raw = raw; imp_off = imp_rva - va + raw; break; }
            }
            for (i = 0; imp_off && i < 64 && !native; i++) {
                unsigned char nm[12];
                unsigned int name_rva;
                if (!process_native_rd(fd, imp_off + i * 20, desc, 20)) break;
                if (!(name_rva = process_native_u32(desc + 12))) break;
                memset(nm, 0, sizeof(nm));
                if (name_rva < sec_va || !process_native_rd(fd, name_rva - sec_va + sec_raw, nm, 9)) continue;
                if ((nm[0] | 32) == 'm' && (nm[1] | 32) == 'y' && (nm[2] | 32) == 'o' && (nm[3] | 32) == 's' &&
                    nm[4] == '.' && (nm[5] | 32) == 'd' && (nm[6] | 32) == 'l' && (nm[7] | 32) == 'l' && !nm[8])
                    native = 1;
            }
        }
    }
    myos_fclose(fd);
    return native;
}

static char *process_start_cmdline(RTL_USER_PROCESS_PARAMETERS_PS *params, unsigned int *flags)
{
    const WCHAR *src = (params && params->CommandLine.Buffer) ? params->CommandLine.Buffer : NULL;
    size_t n = src ? params->CommandLine.Length / sizeof(WCHAR) : 0;
    char *out;

    if (n > 32766) n = 32766;
    out = (char *)myos_alloc((uint32_t)n * 3 + 1);
    if (!out) return NULL;
    out[0] = 0;
    if (!process_kernel_takes_full_cmdline()) {
        if (n) process_extract_cmdline_tail(src, n, out, n * 3 + 1);
        return out;
    }
    /* every character, like Windows: make hands sh multi-line scripts (a recipe's
     * backslash-newlines), and a newline turned into '?' made "\<newline>else" the word "?else" -
     * the else branch vanished (2026-11-24) */
    unicode_slice_to_utf8(src, n, out, n * 3 + 1);
    *flags |= 2u;
    return out;
}

/* The child's Windows std handles for myos_start_task_env_ex flag 4 (kernel 0x102): what Wine's
 * kernelbase put into its process parameters (STARTF_USESTDHANDLES, or the parent's own).  Only
 * values the child will have: kernel handle-table entries it inherits (pipes ...), the NUL device,
 * and files (0x4000 + fd: the kernel gives the child a descriptor of the same open file under a
 * number of its own and puts that into its parameters).  A console handle is the default anyway,
 * other kinds cannot be handed down: those stay 0 (= the console). */
static unsigned long long process_std_flags(RTL_USER_PROCESS_PARAMETERS_PS *params, int inherit_all,
                                            const int *list, int list_count)
{
    extern int ntdll_is_nul_handle(HANDLE handle);
    extern int ntdll_get_fd_from_handle(HANDLE handle);
    unsigned long long f = 0;
    HANDLE h[3];

    if (!params || myos_arch_syscall(PROCESS_NR_VERSION, 0, 0, 0, 0) < 0x102) return 0;
    h[0] = params->StandardInput; h[1] = params->StandardOutput; h[2] = params->StandardError;
    for (int i = 0; i < 3; i++) {
        uintptr_t v = (uintptr_t)h[i];
        int ok = ntdll_is_nul_handle(h[i]) || (v >= 0x10000 && v < 0x10000 + (0xB000 << 2) && ntdll_get_fd_from_handle(h[i]) >= 0);
        if (!ok && v > 0 && v < MYOS_NTH_KERNEL_END) {
            /* a kernel handle only when the child inherits it: else the number names nothing in
             * the child - or something else later - and the console is the better place */
            if (inherit_all) ok = myos_handle_get_inheritable((int)v) > 0;
            for (int k = 0; !ok && k < list_count; k++) ok = list[k] == (int)v;
        }
        /* the kernel takes std handles compact: NT value >> 2 (A4 step 2) - the old numbering */
        if (ok) f |= (unsigned long long)((v >> 2) & 0xFFFFu) << (16 + 16 * i);
    }
    return f ? (f | 4ull) : 0;
}

static void process_get_cmdline_tail(RTL_USER_PROCESS_PARAMETERS_PS *params, char *cmdline, size_t cmdline_len)
{
    if (!cmdline || !cmdline_len) return;
    cmdline[0] = '\0';

    if (params && params->CommandLine.Buffer && params->CommandLine.Length) {
        process_extract_cmdline_tail(params->CommandLine.Buffer,
                                     params->CommandLine.Length / sizeof(WCHAR),
                                     cmdline, cmdline_len);
    }
}

static ULONG process_current_handle_count(void)
{
    return (ULONG)myos_handle_snapshot(NULL, 0) + ntdll_snapshot_file_handles(NULL, 0);
}

/* ProcessHandleTable returns consecutive 32-bit handle values, including
 * to 64-bit callers. Take a fresh snapshot rather than trusting a preceding
 * ProcessHandleCount query. A short buffer receives as many values as fit. */
static NTSTATUS process_query_handle_table(int pid, void *info, ULONG length, ULONG *returned)
{
    if (pid != ntdll_myos_current_process_id()) return STATUS_ACCESS_DENIED;
    uint32_t *out = info;
    uint32_t capacity = length / sizeof(*out);
    int count = 0;
    if (capacity) {
        count = myos_handle_snapshot(out, capacity);
        if (count == -2) return STATUS_NO_MEMORY;
        if (count < 0) return STATUS_ACCESS_VIOLATION;
        count += ntdll_snapshot_file_handles(out + count, capacity - count);
    }
    if (returned) *returned = count * sizeof(*out);
    return STATUS_SUCCESS;
}

static NTSTATUS process_fill_image_info(int pid, process_meta_t *meta, PSECTION_IMAGE_INFORMATION info)
{
    if (pid == ntdll_myos_current_process_id()) return myos_fill_process_image_info(info);
    if (!meta || !meta->image_path[0]) return STATUS_NOT_FOUND;
    return myos_fill_image_info_from_path(meta->image_path, info);
}

static uint32_t process_query_parent_pid(int pid, process_meta_t *meta)
{
    myos_task_identity_t identity;

    if (myos_task_query_identity((uint32_t)pid, &identity) == 0 && identity.parent_pid)
        return identity.parent_pid;
    if (meta && meta->parent_pid) return meta->parent_pid;
    if (pid == ntdll_myos_current_process_id()) return (uint32_t)myos_get_parent_pid();
    return 0;
}

static uint32_t *process_fetch_token_groups(int token_id, int *count_out)
{
    int capacity = MYOS_TOKEN_GROUP_INITIAL_LOCAL;
    uint32_t *groups;
    int count;

    if (count_out) *count_out = 0;
    for (;;)
    {
        groups = (uint32_t *)ntdll_myos_zalloc((size_t)capacity * sizeof(*groups));
        if (!groups) return NULL;
        count = myos_token_get_groups(token_id, groups, (uint32_t)((size_t)capacity * sizeof(*groups)));
        if (count < 0)
        {
            myos_free(groups);
            return NULL;
        }
        if (count < capacity)
        {
            if (count_out) *count_out = count;
            return groups;
        }
        myos_free(groups);
        if (capacity > 0x40000000) return NULL;
        capacity *= 2;
    }
}

int ntdll_myos_tokens_equivalent(int left_token_id, int right_token_id)
{
    uint32_t left_user = 0, right_user = 0;
    uint32_t *left_groups;
    uint32_t *right_groups;
    uint32_t left_present = 0, right_present = 0;
    uint32_t left_enabled = 0, right_enabled = 0;
    unsigned char left_app[MYOS_MAX_TOKEN_APP_SID_LOCAL];
    unsigned char right_app[MYOS_MAX_TOKEN_APP_SID_LOCAL];
    int left_type = 0, right_type = 0;
    int left_imp = 0, right_imp = 0;
    int left_group_count, right_group_count;
    int left_has_app, right_has_app;
    int left_app_len = 0, right_app_len = 0;
    int left_restricted = 0, right_restricted = 0;

    if (left_token_id == right_token_id) return 1;
    if (myos_token_integrity(left_token_id) != myos_token_integrity(right_token_id) ||
        myos_token_policy_sids(left_token_id, 2, NULL, 0) !=
        myos_token_policy_sids(right_token_id, 2, NULL, 0)) return 0;
    for (int kind = 0; kind < 2; ++kind) {
        uint32_t left[16], right[16];
        int n = myos_token_policy_sids(left_token_id, kind, left, 16);
        if (n < 0 || n != myos_token_policy_sids(right_token_id, kind, right, 16)) return 0;
        for (int i = 0; i < n; ++i) {
            int j = 0;
            while (j < n && left[i] != right[j]) ++j;
            if (j == n) return 0;
        }
    }
    if (myos_token_get_meta(left_token_id, &left_type, &left_imp) < 0 ||
        myos_token_get_meta(right_token_id, &right_type, &right_imp) < 0)
        return 0;
    if (left_type != right_type || left_imp != right_imp) return 0;
    if (myos_token_get_user(left_token_id, &left_user, sizeof(left_user)) < 0 ||
        myos_token_get_user(right_token_id, &right_user, sizeof(right_user)) < 0)
        return 0;
    if (left_user != right_user) return 0;

    left_groups = process_fetch_token_groups(left_token_id, &left_group_count);
    right_groups = process_fetch_token_groups(right_token_id, &right_group_count);
    if (!left_groups || !right_groups || left_group_count != right_group_count)
    {
        if (left_groups) myos_free(left_groups);
        if (right_groups) myos_free(right_groups);
        return 0;
    }
    if (left_group_count &&
        memcmp(left_groups, right_groups, (size_t)left_group_count * sizeof(uint32_t)) != 0)
    {
        myos_free(left_groups);
        myos_free(right_groups);
        return 0;
    }
    myos_free(left_groups);
    myos_free(right_groups);

    if (myos_token_get_privileges(left_token_id, &left_present, &left_enabled) < 0 ||
        myos_token_get_privileges(right_token_id, &right_present, &right_enabled) < 0)
        return 0;
    if (left_present != right_present || left_enabled != right_enabled) return 0;

    left_has_app = myos_token_get_appcontainer(left_token_id, left_app, sizeof(left_app),
                                               &left_app_len, &left_restricted);
    right_has_app = myos_token_get_appcontainer(right_token_id, right_app, sizeof(right_app),
                                                &right_app_len, &right_restricted);
    if (left_has_app < 0 || right_has_app < 0) return 0;
    if (left_has_app != right_has_app || left_app_len != right_app_len ||
        left_restricted != right_restricted)
        return 0;
    if (left_has_app > 0 && left_app_len &&
        memcmp(left_app, right_app, (size_t)left_app_len) != 0)
        return 0;

    return 1;
}

static NTSTATUS process_resolve_parent_attribute(PPS_ATTRIBUTE_LIST attr_list, int *parent_pid_out)
{
    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_PARENT_PROCESS);
    int parent_pid = ntdll_myos_current_process_id();

    if (parent_pid_out) *parent_pid_out = parent_pid;
    if (!attr) return STATUS_SUCCESS;
    if (attr->Size < sizeof(HANDLE)) return STATUS_INVALID_PARAMETER;
    if (!ntdll_myos_resolve_process_handle((HANDLE)attr->ValuePtr, &parent_pid))
        return STATUS_INVALID_HANDLE;
    if (parent_pid_out) *parent_pid_out = parent_pid;
    return STATUS_SUCCESS;
}

static NTSTATUS process_validate_primary_token_attribute(PPS_ATTRIBUTE_LIST attr_list, int *token_id_out)
{
    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_TOKEN);
    int token_id;
    int token_type = 0;
    NTSTATUS status;

    if (token_id_out) *token_id_out = -1;
    if (!attr) return STATUS_SUCCESS;
    if (attr->Size < sizeof(HANDLE)) return STATUS_INVALID_PARAMETER;

    status = ntdll_myos_token_handle_to_id((HANDLE)attr->ValuePtr, &token_id);
    if (!NT_SUCCESS(status)) return status;
    if (myos_token_get_meta(token_id, &token_type, NULL) < 0) return STATUS_INVALID_HANDLE;
    if (token_type != TOKEN_TYPE_PRIMARY_NPF) return STATUS_BAD_TOKEN_TYPE;
    /* An AppContainer (lowbox) token starts a process: the kernel's access checks grant such a
     * token only what the container's SID or ALL APPLICATION PACKAGES is granted (kernel/access.c). */

    if (token_id_out) *token_id_out = token_id;
    return STATUS_SUCCESS;
}

extern NTSTATUS ntdll_job_prepare_spawn(HANDLE handle, int *event);
extern NTSTATUS __stdcall NtAssignProcessToJobObject(HANDLE, HANDLE);

static NTSTATUS process_validate_job_list_attribute(PPS_ATTRIBUTE_LIST attr_list, HANDLE *job, int *event)
{
    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_JOB_LIST);

    if (!attr) return STATUS_SUCCESS;
    if (attr->Size % sizeof(HANDLE)) return STATUS_INVALID_PARAMETER;
    if (attr->Size && !attr->ValuePtr) return STATUS_INVALID_PARAMETER;
    if (!attr->Size) return STATUS_SUCCESS;
    if (attr->Size != sizeof(HANDLE)) return STATUS_NOT_SUPPORTED;
    *job = *(HANDLE *)attr->ValuePtr;
    return ntdll_job_prepare_spawn(*job, event);
}

static NTSTATUS process_get_machine_attribute(PPS_ATTRIBUTE_LIST attr_list,
                                              USHORT *machine_out, int *has_machine_out)
{
    PS_ATTRIBUTE *attr = process_find_attribute(attr_list, PS_ATTRIBUTE_MACHINE_TYPE);

    if (machine_out) *machine_out = 0;
    if (has_machine_out) *has_machine_out = 0;
    if (!attr) return STATUS_SUCCESS;
    if (attr->Size != sizeof(USHORT) && attr->Size != sizeof(ULONG) &&
        attr->Size != sizeof(ULONG_PTR))
        return STATUS_INVALID_PARAMETER;
    if (machine_out) *machine_out = (USHORT)attr->Value;
    if (has_machine_out) *has_machine_out = 1;
    return STATUS_SUCCESS;
}

static void process_copy_attribute_output(PS_ATTRIBUTE *attr, const void *data, SIZE_T full_size)
{
    SIZE_T copy_size;

    if (!attr) return;
    copy_size = (attr->Size < full_size) ? attr->Size : full_size;
    if (attr->ValuePtr && data && copy_size) memcpy(attr->ValuePtr, data, copy_size);
    if (attr->ReturnLength) *attr->ReturnLength = full_size;
}

static void process_fill_create_info_failure(PPS_CREATE_INFO create_info, PS_CREATE_STATE state)
{
    if (!create_info) return;
    if (create_info->Size < offsetof(PS_CREATE_INFO, State) + sizeof(create_info->State))
        return;
    create_info->State = state;
}

static void process_fill_create_info_success(PPS_CREATE_INFO create_info)
{
    if (!create_info) return;
    if (create_info->Size < offsetof(PS_CREATE_INFO, SuccessState) + sizeof(create_info->SuccessState))
        return;

    memset(&create_info->SuccessState, 0, sizeof(create_info->SuccessState));
    create_info->State = PsCreateSuccess;
    create_info->SuccessState.UserProcessParametersNative = PROCESS_CREATE_REMOTE_PARAMS_ADDRESS;
    create_info->SuccessState.PebAddressNative = PROCESS_CREATE_REMOTE_PEB_ADDRESS;
}

static void fill_process_attribute_outputs(PPS_ATTRIBUTE_LIST attr_list, int pid, int tid,
                                           const SECTION_IMAGE_INFORMATION *image_info)
{
    size_t count = process_attr_count(attr_list);
    CLIENT_ID id;
    SECTION_IMAGE_INFORMATION info;
    void *teb = (void *)(uintptr_t)PROCESS_CREATE_REMOTE_TEB_ADDRESS;

    id.UniqueProcess = (HANDLE)(intptr_t)pid;
    id.UniqueThread = (HANDLE)(intptr_t)tid;
    memset(&info, 0, sizeof(info));
    if (image_info) info = *image_info;

    for (size_t i = 0; i < count; i++) {
        PS_ATTRIBUTE *attr = &attr_list->Attributes[i];

        switch (attr->Attribute) {
        case PS_ATTRIBUTE_CLIENT_ID:
            process_copy_attribute_output(attr, &id, sizeof(id));
            break;

        case PS_ATTRIBUTE_IMAGE_INFO:
            process_copy_attribute_output(attr, &info, sizeof(info));
            break;

        case PS_ATTRIBUTE_TEB_ADDRESS:
            process_copy_attribute_output(attr, &teb, sizeof(teb));
            break;

        default:
            break;
        }
    }
}

static int nt_is_current_process(HANDLE handle)
{
    int pid = 0;
    return ntdll_myos_resolve_process_handle(handle, &pid) && pid == ntdll_myos_current_process_id();
}

static int process_user_range_mapped(const void *ptr, size_t size)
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

static NTSTATUS probe_return_length_ptr(PULONG ReturnLength)
{
    volatile ULONG value;

    if (!ReturnLength) return STATUS_SUCCESS;
    if (!process_user_range_mapped(ReturnLength, sizeof(*ReturnLength)))
        return STATUS_ACCESS_VIOLATION;
    value = *(volatile ULONG *)ReturnLength;
    (void)value;
    return STATUS_SUCCESS;
}

static NTSTATUS query_process_debug_probe_info(PVOID ProcessInformation, size_t expected_size)
{
    if (!ProcessInformation)
        return STATUS_ACCESS_VIOLATION;
    if (!process_user_range_mapped(ProcessInformation, expected_size))
        return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

static NTSTATUS query_process_debug_object_handle(HANDLE ProcessHandle, PVOID ProcessInformation,
                                                  ULONG ProcessInformationLength, PULONG ReturnLength)
{
    int pid = 0;
    HANDLE debug_handle = NULL;
    NTSTATUS status;
    const ULONG len = sizeof(HANDLE);

    if (ProcessInformationLength && ((uintptr_t)ProcessInformation & 3))
        return STATUS_DATATYPE_MISALIGNMENT;
    status = probe_return_length_ptr(ReturnLength);
    if (status) return status;
    if (ProcessInformationLength != sizeof(HANDLE))
        return STATUS_INFO_LENGTH_MISMATCH;
    status = query_process_debug_probe_info(ProcessInformation, sizeof(HANDLE));
    if (status) return status;

    if (!ProcessHandle)
        status = STATUS_INVALID_HANDLE;
    else if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid))
        status = STATUS_INVALID_HANDLE;
    else
        status = ntdll_debug_query_process_object(pid, &debug_handle);

    *(HANDLE *)ProcessInformation = debug_handle;
    if (ReturnLength) *ReturnLength = len;
    return status;
}

static NTSTATUS query_process_debug_port(HANDLE ProcessHandle, PVOID ProcessInformation,
                                         ULONG ProcessInformationLength, PULONG ReturnLength)
{
    int pid = 0;
    NTSTATUS status;
    const ULONG len = sizeof(uintptr_t);

    if (ProcessInformationLength != sizeof(uintptr_t))
        return STATUS_INFO_LENGTH_MISMATCH;
    status = query_process_debug_probe_info(ProcessInformation, sizeof(uintptr_t));
    if (status) return status;

    if (!ProcessHandle || !ntdll_myos_resolve_process_handle(ProcessHandle, &pid))
    {
        *(uintptr_t *)ProcessInformation = 0;
        if (ReturnLength) *ReturnLength = len;
        return STATUS_INVALID_HANDLE;
    }

    *(uintptr_t *)ProcessInformation =
        ntdll_debug_process_has_debug_port(pid) ? ~(uintptr_t)0 : (uintptr_t)0;
    if (ReturnLength) *ReturnLength = len;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtTerminateProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus)
{
    int pid = 0;
    void *caller = __builtin_return_address(0);

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtTerminateProcess"); DBG_ARG_HEX("ProcessHandle", ProcessHandle); DBG_SEP(); DBG_ARG_INT("ExitStatus", ExitStatus); DBG_END_ARGS();
    if (!ProcessHandle) {
        /* NULL = every OTHER thread of this process, and the call returns (Windows, Wine's server).
         * Wine's RtlExitUserProcess goes on with LdrShutdownProcess - DLL_PROCESS_DETACH, where the
         * C runtime flushes its stdio buffers - and ends with NtTerminateProcess(GetCurrentProcess()).
         * Ending everything right here lost the CRT's buffered output of every program whose stdout
         * is a file or a pipe (busybox `md5sum f > g` wrote nothing, 2026-11-23).  The kernel does it
         * for the main thread and kills the process if its detach takes longer than 30 s (a safety
         * net for a hung detach: node's detach took ~10 s under QEMU and was killed with the old
         * 10 s).  Called by a worker thread the kernel parks the leader (its slot is the process) and
         * ends the other workers (2026-11-25); an older kernel (and ARM, for now) refuses, and the exit
         * below runs at once with the other threads alive. */
        if (myos_terminate_other_threads(30000) >= 0) {
            extern void ntdll_npipe_others_gone(void), win32srv_others_gone(void);
            ntdll_exit_others_gone = 1;
            ntdll_npipe_others_gone();
            win32srv_others_gone();
            return STATUS_SUCCESS;
        }
    }
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid))
        return STATUS_INVALID_HANDLE;

    _myos_dbgprint("[NTDLL-EXIT] NtTerminateProcess curpid=%d tid=%d target=%d handle=%p status=0x%x caller=%p\n",
                   ntdll_myos_current_process_id(), myos_thread_self(), pid,
                   ProcessHandle, (unsigned)ExitStatus, caller);
    {
        /* MYOS_EXIT_TRACE=1: who ends the process, and why (stack of the caller) */
        extern const char *myos_getenv(const char *name);
        extern void myos_log_backtrace_here(void);
        extern void myos_print(const char *s);
        const char *trace = myos_getenv("MYOS_EXIT_TRACE");
        if (trace && trace[0] == '1') {
            char buf[128];
            _snprintf(buf, sizeof(buf), "[NTDLL-EXIT-TRACE] pid=%d tid=%d status=0x%x\n",
                      ntdll_myos_current_process_id(), myos_thread_self(), (unsigned)ExitStatus);
            myos_print(buf);
            myos_log_backtrace_here();
        }
    }

    if (pid != ntdll_myos_current_process_id()) {
        win32srv_process_exit((uint32_t)pid);
        ntdll_gfxsrv_process_exit((uint32_t)pid);
        extern int myos_task_terminate(uint32_t pid, int exit_code);
        int rc = myos_task_terminate((uint32_t)pid, (int)ExitStatus);
        /* the handle is good, the process is not there any more (or may not be ended): both are "access denied"
         * for a program, and Python's Popen.kill() expects exactly that of a process that has just ended */
        return (rc >= 0) ? STATUS_SUCCESS : (NTSTATUS)0xC000010AL /* STATUS_PROCESS_IS_TERMINATING */;
    }

    /* The handle tables go only when no other thread of the process can run any more: a thread that
     * still used a freed directory handle got ERROR_INVALID_HANDLE from ReadDirectoryChangesW, where
     * Chromium's FilePathWatcher has a CHECK (VS Code's network service turned its clean exit into a
     * crash, 2026-11-24).  The other threads end first (TerminateProcess(self) without the NULL call
     * too); when the kernel refuses (older kernel, ARM), nothing is freed - the kernel closes the files,
     * pipes and directory watches when the process is gone. */
    if (!ntdll_exit_others_gone && myos_terminate_other_threads(30000) >= 0)
    {
        extern void win32srv_others_gone(void);
        ntdll_exit_others_gone = 1;
        win32srv_others_gone();
    }
    win32srv_process_exit((uint32_t)pid);
    ntdll_gfxsrv_process_exit((uint32_t)pid);
    win32srv_client_reset();
    if (ntdll_exit_others_gone) ntdll_cleanup_tracked_handles();
    else ntdll_cleanup_tracked_handles_keep();
    {
        /* the process's symbolic links (published as named kernel mappings) go before the
         * process is signalled - ntdll_myos_stubs.c ntdll_objdir_close_all */
        extern void ntdll_objdir_close_all(void);
        ntdll_objdir_close_all();
    }
    myos_exit((int)ExitStatus);
    for (;;);
}

void __stdcall RtlExitUserProcess(NTSTATUS ExitStatus)
{
    void *caller = __builtin_return_address(0);

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlExitUserProcess"); DBG_ARG_INT("ExitStatus", ExitStatus); DBG_END_ARGS();
    _myos_dbgprint("[NTDLL-EXIT] RtlExitUserProcess pid=%d tid=%d status=0x%x caller=%p\n",
                   ntdll_myos_current_process_id(), myos_thread_self(),
                   (unsigned)ExitStatus, caller);
    win32srv_process_exit((uint32_t)ntdll_myos_current_process_id());
    ntdll_gfxsrv_process_exit((uint32_t)ntdll_myos_current_process_id());
    win32srv_client_reset();
    ntdll_cleanup_tracked_handles();
    myos_exit((int)ExitStatus);
    for (;;);
}

NTSTATUS __stdcall NtQueryInformationProcess(
    HANDLE ProcessHandle,
    PROCESSINFOCLASS ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength,
    PULONG ReturnLength)
{
    int pid = 0;
    process_meta_t *meta;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryInformationProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("ProcessInformationClass", ProcessInformationClass);
    DBG_SEP(); DBG_ARG_HEX("ProcessInformation", ProcessInformation);
    DBG_SEP(); DBG_ARG_UINT("ProcessInformationLength", ProcessInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    if ((int)ProcessInformationClass == ProcessDebugObjectHandle)
        return query_process_debug_object_handle(ProcessHandle, ProcessInformation,
                                                 ProcessInformationLength, ReturnLength);
    if ((int)ProcessInformationClass == ProcessDebugPort)
        return query_process_debug_port(ProcessHandle, ProcessInformation,
                                        ProcessInformationLength, ReturnLength);

    if (!ProcessInformation && ProcessInformationLength) return STATUS_INVALID_PARAMETER;
    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid)) return STATUS_INVALID_HANDLE;

    meta = process_meta_ensure(pid, NULL);

    switch ((int)ProcessInformationClass) {
    case ProcessBasicInformation: {
        PROCESS_BASIC_INFORMATION *info;
        if (ProcessInformationLength < sizeof(PROCESS_BASIC_INFORMATION))
            return STATUS_INFO_LENGTH_MISMATCH;
        info = (PROCESS_BASIC_INFORMATION *)ProcessInformation;
        memset(info, 0, sizeof(*info));
        {
            /* the real exit code (GetExitCodeProcess): installers and build tools read it;
             * kept in the process record because the kernel remembers only the newest ones */
            int32_t code = 0;
            int st = meta && meta->exit_known ? 0 : myos_task_exit_status((uint32_t)pid, &code);
            if (st == 0 && meta && !meta->exit_known) { meta->exit_known = 1; meta->exit_status = code; }
            if (meta && meta->exit_known) info->ExitStatus = (NTSTATUS)meta->exit_status;
            else if (st == 0) info->ExitStatus = (NTSTATUS)code;
            else info->ExitStatus = (st == 1 || myos_task_alive((uint32_t)pid)) ? STATUS_PENDING : STATUS_SUCCESS;
        }
        /* another process's PEB: every Windows process has its 64-bit PEB at the same address
         * (kernel/thread.h PE_PEB_VA; WoW64 processes too).  kernelbase walks another process's
         * module list from there (EnumProcessModules, GetModuleFileNameEx: .NET's Process.Modules /
         * MainModule of a child); NULL made every such walk fail with ERROR_PARTIAL_COPY.  A native
         * MyOS process has nothing mapped there, and reading it fails as before. */
        info->PebBaseAddress = (pid == ntdll_myos_current_process_id()) ? ((MYOS_TEB_MIN *)NtCurrentTeb())->Peb
                                                                         : (void *)(uintptr_t)PROCESS_CREATE_REMOTE_PEB_ADDRESS;
        info->AffinityMask = meta ? meta->affinity_mask : ntdll_myos_cpu_mask();
        info->BasePriority = meta ? meta->base_priority : 8;
        info->UniqueProcessId = (uintptr_t)pid;
        info->InheritedFromUniqueProcessId = (uintptr_t)process_query_parent_pid(pid, meta);
        if (ReturnLength) *ReturnLength = sizeof(*info);
        return STATUS_SUCCESS;
    }

    case ProcessWow64Information:
        if (ProcessInformationLength < sizeof(uintptr_t)) return STATUS_INFO_LENGTH_MISMATCH;
        *(uintptr_t *)ProcessInformation = 0;
#if defined(MYOS_HAS_WOW64)
        {
            /* the address of the 32-bit PEB of a 32-bit process, like Windows: kernelbase walks
             * another process's 32-bit module list from there (EnumProcessModulesEx with
             * LIST_MODULES_32BIT), and wow64.dll answers a 32-bit ProcessBasicInformation with it
             * (wine/patches/0013) */
            extern int myos_wow64_is_pid(ULONG pid);
            extern void *myos_wow64_peb32(void);
            extern void *myos_wow64_peb32_of(ULONG pid);
            if (pid == ntdll_myos_current_process_id())
                *(uintptr_t *)ProcessInformation = (uintptr_t)myos_wow64_peb32();
            else if (myos_wow64_is_pid((ULONG)pid)) {
                void *peb32 = myos_wow64_peb32_of((ULONG)pid);
                *(uintptr_t *)ProcessInformation = peb32 ? (uintptr_t)peb32 : 1;   /* 1: 32-bit, place unknown */
            }
        }
#endif
        if (ReturnLength) *ReturnLength = sizeof(uintptr_t);
        return STATUS_SUCCESS;

    case ProcessImageFileName:
    case ProcessImageFileNameWin32:
    {
        /* Another process's program: this process's record of it has a path only when it started
         * that process itself.  For any other one (the parent, a pipe peer) the kernel knows it.
         * QueryFullProcessImageName answered an empty string for those - Visual Studio's installer
         * checks the program at the other end of its pipe that way ("Process ID N is not supported
         * for RPC"). */
        char kpath[260];
        const char *path = (meta && meta->image_path[0]) ? meta->image_path : NULL;
        if (!path && pid > 0 && myos_task_exe_path((uint32_t)pid, kpath, sizeof(kpath)) == 0 && kpath[0]) {
            for (char *q = kpath; *q; q++) if (*q == '/') *q = 92;
            path = kpath;
        }
        return fill_process_path_info(ProcessInformation, ProcessInformationLength, ReturnLength, path);
    }

    case 60: {  /* ProcessCommandLineInformation */
        /* { UNICODE_STRING, the text, 0 }: the command line as the process got it, out of its own PEB (measured: probe cmdline2).  Task managers and
         * installers ask for it with a handle that may only query. */
        struct { USHORT len, max; ULONG pad; uint64_t text; } cl;
        const int self = pid == ntdll_myos_current_process_id();
        const uint64_t peb = self ? (uint64_t)(uintptr_t)((MYOS_TEB_MIN *)NtCurrentTeb())->Peb : (uint64_t)PROCESS_CREATE_REMOTE_PEB_ADDRESS;
        uint64_t params = 0;
        UNICODE_STRING *info = (UNICODE_STRING *)ProcessInformation;
        WCHAR *text = (WCHAR *)(info + 1);
        char kpath[260] = "";
        ULONG need, n = 0;

        memset(&cl, 0, sizeof(cl));
        if (self) {
            params = *(uint64_t *)(uintptr_t)(peb + 0x20);
            if (params) memcpy(&cl, (void *)(uintptr_t)(params + 0x70), sizeof(cl));
        } else {
            if (!myos_task_alive((uint32_t)pid)) return (NTSTATUS)0xC000010AL;          /* STATUS_PROCESS_IS_TERMINATING */
            if (myos_dbg_read_mem(pid, peb + 0x20, &params, 8) != 8 || !params ||
                myos_dbg_read_mem(pid, params + 0x70, &cl, sizeof(cl)) != (int)sizeof(cl)) memset(&cl, 0, sizeof(cl));
        }
        if (!cl.text) {                                 /* a program of MyOS itself has no PEB: its file */
            if (myos_task_exe_path((uint32_t)pid, kpath, sizeof(kpath)) != 0) kpath[0] = 0;
            for (n = 0; kpath[n]; n++) if (kpath[n] == '/') kpath[n] = 92;
            cl.len = (USHORT)(n * sizeof(WCHAR));
        }
        need = (ULONG)sizeof(*info) + cl.len + (ULONG)sizeof(WCHAR);
        if (ReturnLength) *ReturnLength = need;
        if (ProcessInformationLength < need) return STATUS_INFO_LENGTH_MISMATCH;
        if (!cl.text) for (n = 0; n < cl.len / sizeof(WCHAR); n++) text[n] = (unsigned char)kpath[n];
        else if (self) memcpy(text, (void *)(uintptr_t)cl.text, cl.len);
        else for (n = 0; n < cl.len; ) {
            int chunk = cl.len - n > 4096 ? 4096 : (int)(cl.len - n), got = myos_dbg_read_mem(pid, cl.text + n, (char *)text + n, chunk);
            if (got <= 0) return (NTSTATUS)0x8000000DL;     /* STATUS_PARTIAL_COPY */
            n += (ULONG)got;
        }
        text[cl.len / sizeof(WCHAR)] = 0;
        info->Length = cl.len;
        info->MaximumLength = (USHORT)(cl.len + sizeof(WCHAR));
        info->Buffer = text;
        return STATUS_SUCCESS;
    }

    case ProcessImageInformation: {
        NTSTATUS status;
        if (ProcessInformationLength < sizeof(SECTION_IMAGE_INFORMATION))
            return STATUS_INFO_LENGTH_MISMATCH;
        status = process_fill_image_info(pid, meta, (PSECTION_IMAGE_INFORMATION)ProcessInformation);
        if (!status && ReturnLength) *ReturnLength = sizeof(SECTION_IMAGE_INFORMATION);
        return status;
    }

    case ProcessTimes: {
        KERNEL_USER_TIMES info;
        uint64_t t[4] = { 0, 0, 0, 0 };
        if (ProcessInformationLength < sizeof(info))
            return STATUS_INFO_LENGTH_MISMATCH;
        /* the kernel knows them, also for processes that have ended (its newest 256) */
        if (myos_task_times((uint32_t)pid, 1, t)) t[0] = t[1] = meta ? meta->create_time_100ns : ntdll_myos_task_create_100ns(pid);
        info.CreateTime.QuadPart = (LONGLONG)t[0];
        info.ExitTime.QuadPart = (LONGLONG)t[1];
        info.KernelTime.QuadPart = (LONGLONG)t[2];
        info.UserTime.QuadPart = (LONGLONG)t[3];
        memcpy(ProcessInformation, &info, sizeof(info));
        if (ReturnLength) *ReturnLength = sizeof(info);
        return STATUS_SUCCESS;
    }

    case 38: {   /* ProcessCycleTime (QueryProcessCycleTime) */
        /* Chromium's ProcessMetrics asks for it whenever CPUID reports an invariant time stamp
         * counter (the x86-64 emulator on ARM does) and treats a failure as "cannot happen". */
        extern uint64_t ntdll_myos_time_to_cycles(uint64_t t);
        struct { ULONGLONG AccumulatedCycles; ULONGLONG CurrentCycleCount; } info;
        uint64_t t[4] = { 0, 0, 0, 0 };
        if (ProcessInformationLength < sizeof(info)) return STATUS_INFO_LENGTH_MISMATCH;
        myos_task_times((uint32_t)pid, 1, t);
        info.AccumulatedCycles = ntdll_myos_time_to_cycles(t[2] + t[3]);
        info.CurrentCycleCount = 0;
        memcpy(ProcessInformation, &info, sizeof(info));
        if (ReturnLength) *ReturnLength = sizeof(info);
        return STATUS_SUCCESS;
    }

    case ProcessHandleTable:
        return process_query_handle_table(pid, ProcessInformation, ProcessInformationLength, ReturnLength);

    case ProcessHandleCount:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = (pid == ntdll_myos_current_process_id()) ? process_current_handle_count() : 0;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessCookie:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->cookie : 0xdeadc0de;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessPriorityClass:
        if (ProcessInformationLength < sizeof(PROCESS_PRIORITY_CLASS))
            return STATUS_INFO_LENGTH_MISMATCH;
        ((PROCESS_PRIORITY_CLASS *)ProcessInformation)->Foreground = meta ? meta->foreground : 0;
        ((PROCESS_PRIORITY_CLASS *)ProcessInformation)->PriorityClass = meta ? meta->priority_class
                                                                             : PROCESS_PRIOCLASS_NORMAL;
        if (ReturnLength) *ReturnLength = sizeof(PROCESS_PRIORITY_CLASS);
        return STATUS_SUCCESS;

    case ProcessBasePriority:
        if (ProcessInformationLength < sizeof(LONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(LONG *)ProcessInformation = meta ? meta->base_priority : 8;
        if (ReturnLength) *ReturnLength = sizeof(LONG);
        return STATUS_SUCCESS;

    case ProcessAffinityMask:
        if (ProcessInformationLength < sizeof(uintptr_t)) return STATUS_INFO_LENGTH_MISMATCH;
        *(uintptr_t *)ProcessInformation = meta ? meta->affinity_mask : ntdll_myos_cpu_mask();
        if (ReturnLength) *ReturnLength = sizeof(uintptr_t);
        return STATUS_SUCCESS;

    case ProcessSessionInformation:
        if (ProcessInformationLength < sizeof(PROCESS_SESSION_INFORMATION))
            return STATUS_INFO_LENGTH_MISMATCH;
        {   /* 1 = the user at the machine, 0 = services (kernel: task_t.win_session) */
            int session = myos_session_ctl(0, pid > 0 ? (uint32_t)pid : 0, 0);
            ((PROCESS_SESSION_INFORMATION *)ProcessInformation)->SessionId = session > 0 ? (ULONG)session : 0;
        }
        if (ReturnLength) *ReturnLength = sizeof(PROCESS_SESSION_INFORMATION);
        return STATUS_SUCCESS;

    case ProcessDebugFlags:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->debug_flags : 1;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessExecuteFlags:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->execute_flags : 0;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessBreakOnTermination:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->break_on_termination : 0;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessDefaultHardErrorMode: {
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->default_hard_error_mode : 0;
        int flags = myos_job_policy((uint32_t)pid, 0);
        if (flags > 0 && (flags & MYOS_JOB_NO_FAULT_DIALOG))
            *(ULONG *)ProcessInformation |= 2; /* SEM_NOGPFAULTERRORBOX */
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    case ProcessPriorityBoost:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->priority_boost_disabled : 0;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessTokenVirtualizationEnabled:
        if (ProcessInformationLength < sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)ProcessInformation = meta ? meta->token_virtualization_enabled : 0;
        if (ReturnLength) *ReturnLength = sizeof(ULONG);
        return STATUS_SUCCESS;

    case ProcessVmCounters: {
        VM_COUNTERS_EX info;
        if (ProcessInformationLength < sizeof(VM_COUNTERS))
            return STATUS_INFO_LENGTH_MISMATCH;
        memset(&info, 0, sizeof(info));
        if (ProcessInformationLength >= sizeof(info)) {
            memcpy(ProcessInformation, &info, sizeof(info));
            if (ReturnLength) *ReturnLength = sizeof(info);
        } else {
            memcpy(ProcessInformation, &info, sizeof(VM_COUNTERS));
            if (ReturnLength) *ReturnLength = sizeof(VM_COUNTERS);
        }
        return STATUS_SUCCESS;
    }

    case ProcessIoCounters: {
        IO_COUNTERS info;
        if (ProcessInformationLength < sizeof(info)) return STATUS_INFO_LENGTH_MISMATCH;
        memset(&info, 0, sizeof(info));
        memcpy(ProcessInformation, &info, sizeof(info));
        if (ReturnLength) *ReturnLength = sizeof(info);
        return STATUS_SUCCESS;
    }

    default:
        return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtSetInformationProcess(
    HANDLE ProcessHandle,
    PROCESSINFOCLASS ProcessInformationClass,
    PVOID ProcessInformation,
    ULONG ProcessInformationLength)
{
    int pid = 0;
    process_meta_t *meta;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("ProcessInformationClass", ProcessInformationClass);
    DBG_SEP(); DBG_ARG_HEX("ProcessInformation", ProcessInformation);
    DBG_SEP(); DBG_ARG_UINT("ProcessInformationLength", ProcessInformationLength);
    DBG_END_ARGS();

    if (!ntdll_myos_resolve_process_handle(ProcessHandle, &pid)) return STATUS_INVALID_HANDLE;
    meta = process_meta_ensure(pid, NULL);
    if (!meta) return STATUS_NO_MEMORY;

    switch ((int)ProcessInformationClass) {
    case ProcessPriorityClass:
        if (!ProcessInformation || ProcessInformationLength != sizeof(PROCESS_PRIORITY_CLASS))
            return STATUS_INVALID_PARAMETER;
        meta->foreground = ((PROCESS_PRIORITY_CLASS *)ProcessInformation)->Foreground;
        meta->priority_class = priority_class_to_base_class(
            ((PROCESS_PRIORITY_CLASS *)ProcessInformation)->PriorityClass);
        meta->base_priority = priority_class_to_base_priority(meta->priority_class);
        return STATUS_SUCCESS;

    case ProcessBasePriority:
        if (!ProcessInformation || ProcessInformationLength != sizeof(LONG))
            return STATUS_INVALID_PARAMETER;
        meta->base_priority = *(LONG *)ProcessInformation;
        return STATUS_SUCCESS;

    case ProcessAffinityMask: {
        uintptr_t mask;
        if (!ProcessInformation || ProcessInformationLength != sizeof(uintptr_t))
            return STATUS_INVALID_PARAMETER;
        mask = *(uintptr_t *)ProcessInformation;
        /* (Windows 11, build/apptest/apps/affin.c: any processors the computer has, all threads get the process's mask.  Kept, reported and
         * handed on; the scheduler does not hold a program to them yet.) */
        if (!mask || (mask & ~(uintptr_t)ntdll_myos_cpu_mask())) return STATUS_INVALID_PARAMETER;
        meta->affinity_mask = mask;
        if (meta->pid == ntdll_myos_current_process_id()) { extern volatile LONG ntdll_myos_affinity_round; __sync_fetch_and_add(&ntdll_myos_affinity_round, 1); }
        return STATUS_SUCCESS;
    }

    case ProcessDebugFlags:
        if (!ProcessInformation || ProcessInformationLength < sizeof(ULONG))
            return STATUS_INFO_LENGTH_MISMATCH;
        meta->debug_flags = *(ULONG *)ProcessInformation;
        return STATUS_SUCCESS;

    case ProcessExecuteFlags:
        if (!ProcessInformation || ProcessInformationLength < sizeof(ULONG))
            return STATUS_INFO_LENGTH_MISMATCH;
        meta->execute_flags = *(ULONG *)ProcessInformation;
        return STATUS_SUCCESS;

    case ProcessBreakOnTermination:
        if (!ProcessInformation || ProcessInformationLength < sizeof(ULONG))
            return STATUS_INFO_LENGTH_MISMATCH;
        meta->break_on_termination = *(ULONG *)ProcessInformation;
        return STATUS_SUCCESS;

    case ProcessDefaultHardErrorMode:
        if (!ProcessInformation || ProcessInformationLength != sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        meta->default_hard_error_mode = *(ULONG *)ProcessInformation;
        return STATUS_SUCCESS;

    case ProcessPriorityBoost:
        if (!ProcessInformation || ProcessInformationLength != sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        meta->priority_boost_disabled = (*(ULONG *)ProcessInformation) ? 1 : 0;
        return STATUS_SUCCESS;

    case ProcessPagePriority:
        if (!ProcessInformation || ProcessInformationLength != sizeof(MEMORY_PRIORITY_INFORMATION))
            return STATUS_INVALID_PARAMETER;
        meta->page_priority = ((MEMORY_PRIORITY_INFORMATION *)ProcessInformation)->MemoryPriority;
        return STATUS_SUCCESS;

    case ProcessTokenVirtualizationEnabled:
        if (!ProcessInformation || ProcessInformationLength < sizeof(ULONG))
            return STATUS_INFO_LENGTH_MISMATCH;
        meta->token_virtualization_enabled = (*(ULONG *)ProcessInformation) ? 1 : 0;
        return STATUS_SUCCESS;

    case ProcessSessionInformation:
        if (!ProcessInformation || ProcessInformationLength < sizeof(PROCESS_SESSION_INFORMATION))
            return STATUS_INFO_LENGTH_MISMATCH;
        return (((PROCESS_SESSION_INFORMATION *)ProcessInformation)->SessionId ==
                (ULONG)myos_session_ctl(0, pid > 0 ? (uint32_t)pid : 0, 0)) ? STATUS_SUCCESS : STATUS_NOT_IMPLEMENTED;

    case ProcessAccessToken: {
        PROCESS_ACCESS_TOKEN *access_token;
        int token_id;
        NTSTATUS status;

        if (!ProcessInformation || ProcessInformationLength != sizeof(PROCESS_ACCESS_TOKEN))
            return STATUS_INFO_LENGTH_MISMATCH;
        if (pid != ntdll_myos_current_process_id()) return STATUS_ACCESS_DENIED;

        access_token = (PROCESS_ACCESS_TOKEN *)ProcessInformation;
        if (access_token->Thread) return STATUS_NOT_IMPLEMENTED;

        status = ntdll_myos_token_handle_to_id(access_token->Token, &token_id);
        if (!NT_SUCCESS(status)) return status;
        return (myos_token_set(token_id) == 0) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
    }

    case ProcessThreadStackAllocation: {
        PROCESS_STACK_ALLOCATION_INFORMATION *alloc;
        PVOID base = NULL;
        SIZE_T size;

        if (!ProcessInformation) return STATUS_INFO_LENGTH_MISMATCH;
        if (ProcessInformationLength == sizeof(PROCESS_STACK_ALLOCATION_INFORMATION_EX))
            alloc = &((PROCESS_STACK_ALLOCATION_INFORMATION_EX *)ProcessInformation)->AllocInfo;
        else if (ProcessInformationLength == sizeof(PROCESS_STACK_ALLOCATION_INFORMATION))
            alloc = (PROCESS_STACK_ALLOCATION_INFORMATION *)ProcessInformation;
        else
            return STATUS_INFO_LENGTH_MISMATCH;
        if (pid != ntdll_myos_current_process_id()) return STATUS_ACCESS_DENIED;

        if (!alloc->ReserveSize) return STATUS_INVALID_PARAMETER;

        size = alloc->ReserveSize;
        alloc->StackBase = NULL;
        {
            NTSTATUS status = NtAllocateVirtualMemory((HANDLE)(intptr_t)-1, &base, alloc->ZeroBits, &size,
                                                      MEM_RESERVE, PAGE_READWRITE);
            if (!NT_SUCCESS(status)) return status;
        }
        alloc->ReserveSize = size;
        alloc->StackBase = base;
        return STATUS_SUCCESS;
    }

    case ProcessWineMakeProcessSystem:
        if (!ProcessInformation || ProcessInformationLength != sizeof(HANDLE *))
            return STATUS_INFO_LENGTH_MISMATCH;
        return NtCreateEvent((HANDLE *)ProcessInformation, SYNCHRONIZE, NULL, 0, 0);

    case ProcessWineGrantAdminToken:
        return STATUS_SUCCESS;

    case ProcessPowerThrottlingState:
        if (ProcessInformation && ProcessInformationLength == sizeof(PROCESS_POWER_THROTTLING_STATE)) {
            PROCESS_POWER_THROTTLING_STATE *state = (PROCESS_POWER_THROTTLING_STATE *)ProcessInformation;
            ULONG valid_mask = PROCESS_POWER_THROTTLING_VALID_FLAGS;

            if (state->Version == PROCESS_POWER_THROTTLING_CURRENT_VERSION &&
                (((state->ControlMask | state->StateMask) & ~valid_mask) == 0)) {
                meta->power_throttling_version = state->Version;
                meta->power_throttling_control_mask = state->ControlMask & valid_mask;
                meta->power_throttling_state_mask = state->StateMask & meta->power_throttling_control_mask;
            }
        }
        return STATUS_SUCCESS;

    case ProcessLeapSecondInformation:
        return STATUS_NOT_IMPLEMENTED;

    case 40:  /* ProcessInstrumentationCallback — Wine: accept and ignore */
    case 83:  /* ProcessManageWritesToExecutableMemory — Wine: accept and ignore */
        return STATUS_SUCCESS;

    default:
        return STATUS_NOT_IMPLEMENTED;
    }
}

static NTSTATUS NtCreateUserProcess_impl(
    HANDLE *ProcessHandle, HANDLE *ThreadHandle, ACCESS_MASK ProcessDesiredAccess,
    ACCESS_MASK ThreadDesiredAccess, POBJECT_ATTRIBUTES ProcessObjectAttributes,
    POBJECT_ATTRIBUTES ThreadObjectAttributes, ULONG ProcessFlags, ULONG ThreadFlags,
    RTL_USER_PROCESS_PARAMETERS_PS *ProcessParameters, void *CreateInfo, void *AttributeList);

/* Every failed process creation leaves one line with the program, the flags and the attributes
 * it came with: most exits of the implementation say nothing, and CreateProcess then just fails
 * (cargo: "could not execute process `rustc -vV` ... Invalid parameter (os error 87)"). */
NTSTATUS __stdcall NtCreateUserProcess(
    HANDLE *ProcessHandle,
    HANDLE *ThreadHandle,
    ACCESS_MASK ProcessDesiredAccess,
    ACCESS_MASK ThreadDesiredAccess,
    POBJECT_ATTRIBUTES ProcessObjectAttributes,
    POBJECT_ATTRIBUTES ThreadObjectAttributes,
    ULONG ProcessFlags,
    ULONG ThreadFlags,
    RTL_USER_PROCESS_PARAMETERS_PS *ProcessParameters,
    void *CreateInfo,
    void *AttributeList)
{
    if (ProcessHandle) *ProcessHandle = 0; if (ThreadHandle) *ThreadHandle = 0;
    NTSTATUS st = NtCreateUserProcess_impl(ProcessHandle, ThreadHandle, ProcessDesiredAccess,
                                           ThreadDesiredAccess, ProcessObjectAttributes,
                                           ThreadObjectAttributes, ProcessFlags, ThreadFlags,
                                           ProcessParameters, CreateInfo, AttributeList);
    if (!NT_SUCCESS(st)) {
        static volatile LONG logged;
        if (__sync_add_and_fetch(&logged, 1) <= 40) {
            char line[520], image[260], attrs[120];
            size_t n = 0, count = process_attr_count((PPS_ATTRIBUTE_LIST)AttributeList);
            image[0] = attrs[0] = 0;
            process_get_image_path(ProcessParameters, (PPS_ATTRIBUTE_LIST)AttributeList, image, sizeof(image));
            for (size_t i = 0; i < count && i < 8 && n + 24 < sizeof(attrs); i++)
                n += (size_t)_snprintf(attrs + n, sizeof(attrs) - n, " %lx/%lu",
                                       (unsigned long)((PPS_ATTRIBUTE_LIST)AttributeList)->Attributes[i].Attribute,
                                       (unsigned long)((PPS_ATTRIBUTE_LIST)AttributeList)->Attributes[i].Size);
            _snprintf(line, sizeof(line), "[NTCREATE-FAIL] pid %d status 0x%lx pflags 0x%lx tflags 0x%lx image '%s' attributes:%s\n",
                      (int)myos_get_pid(), (unsigned long)st, (unsigned long)ProcessFlags,
                      (unsigned long)ThreadFlags, image, attrs);
            myos_print(line);
        }
    }
    return st;
}

static NTSTATUS NtCreateUserProcess_impl(
    HANDLE *ProcessHandle,
    HANDLE *ThreadHandle,
    ACCESS_MASK ProcessDesiredAccess,
    ACCESS_MASK ThreadDesiredAccess,
    POBJECT_ATTRIBUTES ProcessObjectAttributes,
    POBJECT_ATTRIBUTES ThreadObjectAttributes,
    ULONG ProcessFlags,
    ULONG ThreadFlags,
    RTL_USER_PROCESS_PARAMETERS_PS *ProcessParameters,
    void *CreateInfo,
    void *AttributeList)
{
    PPS_CREATE_INFO create_info = (PPS_CREATE_INFO)CreateInfo;
    PPS_ATTRIBUTE_LIST attr_list = (PPS_ATTRIBUTE_LIST)AttributeList;
    PS_ATTRIBUTE *debug_attr = process_find_attribute(attr_list, PS_ATTRIBUTE_DEBUG_PORT);
    SECTION_IMAGE_INFORMATION image_info;
    const HANDLE *inherit_handles = NULL;
    int inherit_handle_count = 0;
    int local_inherit_handles[256];
    int local_inherit_handle_count = 0;
    int local_section_ids[64];
    int local_section_count = 0;
    int local_file_fds[64];
    int local_file_count = 0;
    char path[260];
    char cmdline[4096];
    int pid = -1;
    int initial_tid;
    int parent_pid = ntdll_myos_current_process_id();
    int primary_token = -1, job_event = 0;
    HANDLE initial_job = NULL;
    int has_machine_attr = 0;
    int has_explicit_handle_list = 0;
    UCHAR priority_class;
    int create_suspended;
    USHORT requested_machine = 0;
    HANDLE process_handle_out = NULL;
    HANDLE thread_handle_out = NULL;
    HANDLE debug_handle = NULL;
    ULONG unsupported_process_flags;
    ULONG unsupported_thread_flags;
    NTSTATUS debug_status = STATUS_SUCCESS;
    NTSTATUS status;
    NTSTATUS image_info_status = STATUS_SUCCESS;
    int debug_salmon = 0;
    int win32srv_process_registered = 0;
    /* MYOS_SPAWN_TRACE=1 (environment or C:\MYOS\DEBUG.ENV): one [SPAWN-T] line per created process
     * with the time of its phases - where the parent's CreateProcess call spends its time */
    static int spawn_trace = -1;
    uint64_t spt0 = 0, spt1 = 0, spt2 = 0, spt3 = 0, spt4 = 0;
    if (spawn_trace < 0) {
        extern const char *myos_dbgenv(const char *key);
        const char *v = myos_dbgenv("MYOS_SPAWN_TRACE");
        spawn_trace = (v && v[0] && v[0] != '0') ? 1 : 0;
    }
    if (spawn_trace) spt0 = myos_timer_get_monotonic_us();

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateUserProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("ProcessParameters", ProcessParameters);
    DBG_SEP(); DBG_ARG_HEX("CreateInfo", CreateInfo);
    DBG_SEP(); DBG_ARG_HEX("AttributeList", AttributeList);
    DBG_END_ARGS();
    (void)ProcessDesiredAccess; (void)ThreadDesiredAccess;
    (void)ProcessObjectAttributes; (void)ThreadObjectAttributes;

    process_debug_create_entry(ProcessParameters, attr_list, ProcessFlags, ThreadFlags);

    if (ProcessHandle) *ProcessHandle = NULL;
    if (ThreadHandle) *ThreadHandle = NULL;
    if (create_info && create_info->Size >= offsetof(PS_CREATE_INFO, State) + sizeof(create_info->State))
        create_info->State = PsCreateInitialState;

    unsupported_process_flags = ProcessFlags &
        (PROCESS_CREATE_FLAGS_OVERRIDE_ADDRESS_SPACE |
         PROCESS_CREATE_FLAGS_LARGE_PAGES |
         PROCESS_CREATE_FLAGS_LARGE_PAGE_SYSTEM_DLL |
         PROCESS_CREATE_FLAGS_PROTECTED_PROCESS);
    unsupported_thread_flags = ThreadFlags &
        ~(THREAD_CREATE_FLAGS_CREATE_SUSPENDED |
          THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH |
          THREAD_CREATE_FLAGS_LOADER_WORKER |
          THREAD_CREATE_FLAGS_SKIP_LOADER_INIT |
          THREAD_CREATE_FLAGS_BYPASS_PROCESS_FREEZE |
          THREAD_CREATE_FLAGS_INITIAL_THREAD);

    if (unsupported_process_flags || unsupported_thread_flags)
        return STATUS_NOT_SUPPORTED;
    if (ThreadFlags & THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER)
        return STATUS_INVALID_PARAMETER;
    if (debug_attr && debug_attr->Size < sizeof(HANDLE))
        return STATUS_INVALID_PARAMETER;

    status = process_resolve_parent_attribute(attr_list, &parent_pid);
    if (!NT_SUCCESS(status)) return status;
    status = process_validate_primary_token_attribute(attr_list, &primary_token);
    if (!NT_SUCCESS(status)) return status;
    status = process_validate_job_list_attribute(attr_list, &initial_job, &job_event);
    if (!NT_SUCCESS(status)) return status;
    status = process_get_machine_attribute(attr_list, &requested_machine, &has_machine_attr);
    if (!NT_SUCCESS(status)) return status;

    if (!process_get_image_path(ProcessParameters, attr_list, path, sizeof(path))) {
        process_fill_create_info_failure(create_info, PsCreateFailExeName);
        _myos_dbgprint("[NTCREATE-PROC] fail: image path missing params=%p attr=%p\n",
                       ProcessParameters, attr_list);
        return STATUS_INVALID_PARAMETER;
    }
    {   /* CreatePseudoConsole / AllocConsole start conhost.exe as console server: MyOS has none,
         * ntdll keeps the pseudo console itself, a console's window is TERMINAL.EXE (ntdll_myos_console.c) */
        extern int console_pty_conhost_hook(const char *, const WCHAR *, int, HANDLE, HANDLE, const ULONG *, const WCHAR *, int, HANDLE *, HANDLE *);
        if (ProcessParameters &&
            console_pty_conhost_hook(path, ProcessParameters->CommandLine.Buffer, ProcessParameters->CommandLine.Length / 2,
                                     ProcessParameters->StandardInput, ProcessParameters->StandardOutput,
                                     ProcessParameters->StartupNumbers, ProcessParameters->WindowTitle.Buffer,
                                     ProcessParameters->WindowTitle.Length / 2, ProcessHandle, ThreadHandle)) {
            process_fill_create_info_success(create_info);
            fill_process_attribute_outputs(attr_list, 0, 0, NULL);
            return STATUS_SUCCESS;
        }
    }
#if defined(__aarch64__)
    {
        /* C:\windows\system32\NAME names the ARM64 program when there is one (the image has
         * the x86-64 tree there and the ARM64 one under C:\ARM64 - like the file layer does
         * for opens): services, COM servers and installers start system programs by that path */
        static const char x86dir[] = "C:\\WINDOWS\\SYSTEM32\\";
        size_t i;
        for (i = 0; x86dir[i]; i++) {
            char a = path[i];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a == '/') a = '\\';
            if (a != x86dir[i]) break;
        }
        if (!x86dir[i] && path[i]) {
            char cand[512];
            int fd;
            snprintf(cand, sizeof(cand), MYOS_WINE_SYSTEM32_DIR "%s", path + i);
            if ((fd = myos_fopen(cand, 0)) >= 0) {
                myos_fclose(fd);
                if (strlen(cand) < sizeof(path)) strcpy(path, cand);
            }
        }
    }
#endif
    process_get_cmdline_tail(ProcessParameters, cmdline, sizeof(cmdline));
    process_debug_create_call(path, cmdline, ProcessFlags, ThreadFlags);
    debug_salmon = process_debug_salmon_path(path) || process_debug_salmon_path(cmdline);

    if (process_ascii_icontains(path, "winemenubuilder.exe")) {
        process_fill_create_info_failure(create_info, PsCreateFailExeName);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    create_suspended = 1;
    priority_class = process_priority_from_attr(attr_list);
    debug_handle = debug_attr ? (HANDLE)debug_attr->ValuePtr : NULL;

    image_info_status = myos_fill_image_info_from_path(path, &image_info);
    if (!NT_SUCCESS(image_info_status)) memset(&image_info, 0, sizeof(image_info));

    if (!NT_SUCCESS(image_info_status)) {
        process_fill_create_info_failure(create_info,
            image_info_status == STATUS_OBJECT_NAME_NOT_FOUND ? PsCreateFailExeName : PsCreateFailExeFormat);
        if (image_info_status == STATUS_OBJECT_NAME_NOT_FOUND) image_info_status = ntdll_name_is_invalid(path) ? (NTSTATUS)0xC0000033 /* STATUS_OBJECT_NAME_INVALID */ : ntdll_file_not_there(path);
        _myos_dbgprint("[NTCREATE-PROC] fail: image info path='%s' status=0x%08lx\n",
                       path, (unsigned long)image_info_status);
        return image_info_status;
    }

    if (image_info.Machine && image_info.Machine != MYOS_NATIVE_IMAGE_MACHINE
#if defined(__aarch64__)
        /* the ARM kernel starts an x86-64 program as an ARM64EC process (its own ntdll + the
         * x86-64 emulator), whatever the parent is */
        && image_info.Machine != IMAGE_FILE_MACHINE_AMD64
#endif
#if defined(MYOS_HAS_WOW64) || defined(MYOS_ARM64EC)
        && image_info.Machine != IMAGE_FILE_MACHINE_I386   /* a 32-bit program: the kernel starts it as a WoW64 process */
#endif
        ) {
        process_fill_create_info_failure(create_info, PsCreateFailMachineMismatch);
        _myos_dbgprint("[NTCREATE-PROC] fail: unsupported machine path='%s' machine=0x%04x\n",
                       path, image_info.Machine);
        return image_info.Machine == IMAGE_FILE_MACHINE_I386 ?
            STATUS_INVALID_IMAGE_WIN_32 : STATUS_INVALID_IMAGE_FORMAT;
    }

    if (has_machine_attr && requested_machine) {
        if (image_info.Machine && requested_machine != image_info.Machine) {
            process_fill_create_info_failure(create_info, PsCreateFailMachineMismatch);
            return STATUS_INVALID_IMAGE_FORMAT;
        }
    }

    /* sockets the child inherits (ntdll_myos_afd.c table): passed as "=MyOSSockets=" in its
     * environment, the kernel references added once it exists (before it runs) */
    HANDLE afd_inherit[32];
    int afd_inherit_count = 0;
    if (ProcessFlags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES) {
        has_explicit_handle_list = process_find_attribute(attr_list, PS_ATTRIBUTE_HANDLE_LIST) != NULL;
        status = process_collect_handle_list(attr_list, &inherit_handles, &inherit_handle_count);
        if (!NT_SUCCESS(status)) return status;
        if (!has_explicit_handle_list)
            afd_inherit_count = ntdll_afd_collect_inheritable(afd_inherit,
                                                              (int)(sizeof(afd_inherit) / sizeof(afd_inherit[0])));
        if (has_explicit_handle_list) {
            if (inherit_handle_count >
                (int)(sizeof(local_inherit_handles) / sizeof(local_inherit_handles[0])))
                return STATUS_INVALID_PARAMETER;
            for (int i = 0; i < inherit_handle_count; i++) {
                intptr_t hv = (intptr_t)inherit_handles[i];
                if (wsr_is_client_handle(inherit_handles[i])) continue;
                if (ntdll_afd_is_handle(inherit_handles[i])) {
                    int dup = 0;
                    for (int k = 0; k < afd_inherit_count; k++) dup |= afd_inherit[k] == inherit_handles[i];
                    if (!dup && afd_inherit_count < (int)(sizeof(afd_inherit) / sizeof(afd_inherit[0])))
                        afd_inherit[afd_inherit_count++] = inherit_handles[i];
                    continue;
                }
                if (myos_nth_section_id((HANDLE)hv) >= 0) {
                    /* section handle (or its read-only alias): kernel file mapping, inherited by id */
                    if (local_section_count < (int)(sizeof(local_section_ids) / sizeof(local_section_ids[0])))
                        local_section_ids[local_section_count++] = ntdll_section_handle_code((HANDLE)hv);
                    continue;
                }
                {   /* a file (0x4000 + fd): placed in the child under the same number */
                    extern int ntdll_get_fd_from_handle(HANDLE handle);
                    int fd = ntdll_get_fd_from_handle(inherit_handles[i]);
                    if (fd >= 0) {
                        if (local_file_count < (int)(sizeof(local_file_fds) / sizeof(local_file_fds[0])))
                            local_file_fds[local_file_count++] = fd;
                        continue;
                    }
                }
                if (hv <= 0 || hv >= MYOS_NTH_KERNEL_END) {   /* kernel handle table (A4 step 2) */
                    /* not a kernel handle-table entry (file fd, socket, ...):
                     * cannot be inherited yet - skip instead of failing the launch */
                    static int skip_log;
                    if (skip_log++ < 8)
                        _myos_dbgprint("[NTDLL] CreateProcess: cannot inherit handle %p (unsupported kind)\n",
                                       inherit_handles[i]);
                    continue;
                }
                local_inherit_handles[local_inherit_handle_count++] = (int)hv;
            }
        }
    }

    {
        static int cp_trace;
        if (cp_trace++ < 32)
            _myos_dbgprint("[NTDLL] CreateProcess path='%s' cmd='%.160s' pflags=0x%lx tflags=0x%lx handles=%d sections=%d\n",
                           path, cmdline, (unsigned long)ProcessFlags, (unsigned long)ThreadFlags,
                           local_inherit_handle_count, local_section_count);
    }
    if (debug_salmon)
        _myos_dbgprint("[SALMON-PROC] NtCreateUserProcess path='%s' cmd='%s' pflags=0x%lx tflags=0x%lx parent=%d\n",
                       path, cmdline, (unsigned long)ProcessFlags,
                       (unsigned long)ThreadFlags, parent_pid);

    /* Forward the caller's environment block (kernelbase always passes a
     * complete block: the parent's environment or lpEnvironment). The kernel
     * installs it as the child's private environment before the child builds
     * its PEB, so the child sees exactly these variables. */
    {
        char *env_block = process_env_add_runtime(process_build_env_block(ProcessParameters),
                                                  ProcessParameters);
        if (afd_inherit_count) env_block = process_env_add_sockets(env_block, ProcessParameters,
                                                                    afd_inherit, afd_inherit_count);
        {   /* the sections it inherits stay inheritable in the child (ntdll_section_inherit_install) */
            extern int ntdll_section_inheritable_ids(int *out, int cap);
            int sec_ids[256], nsec = 0;
            if (has_explicit_handle_list)
                for (int i = 0; i < local_section_count; i++) sec_ids[nsec++] = local_section_ids[i];
            else if (ProcessFlags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES)
                nsec = ntdll_section_inheritable_ids(sec_ids, (int)(sizeof(sec_ids) / sizeof(sec_ids[0])));
            if (nsec) env_block = process_env_add_sections(env_block, sec_ids, nsec);
        }
        if (!process_image_is_myos_native(path)) {
            env_block = process_env_add_start(env_block, ProcessParameters, image_info.SubSystemType == 2);
            env_block = process_env_add_dll_folder(env_block, ProcessParameters);
        }
        /* lpCurrentDirectory: the kernel gives a new process the directory of
         * the task that starts it (kept per task, so other threads are not
         * affected by the switch).  Open Salamander starts utils\\salmon.exe
         * with its own folder as directory, where the runtime DLL is; without
         * this the child ended with STATUS_DLL_NOT_FOUND unless the user had
         * started Salamander from that folder. */
        char child_dir[260], saved_dir[260];
        int dir_set = 0;
        child_dir[0] = saved_dir[0] = 0;
        if (ProcessParameters && ProcessParameters->CurrentDirectory_DosPath.Buffer) {
            const WCHAR *w = ProcessParameters->CurrentDirectory_DosPath.Buffer;
            unsigned n = ProcessParameters->CurrentDirectory_DosPath.Length / sizeof(WCHAR), k = 0;
            if (n >= 4 && w[0] == '\\' && w[1] == '?' && w[2] == '?' && w[3] == '\\') { w += 4; n -= 4; }
            while (k < n && w[k]) k++;
            n = k;
            k = (unsigned)myos_wide_to_utf8(w, (int)n, child_dir, sizeof(child_dir) - 1);
            if (myos_utf8_to_wide(child_dir, (int)k, NULL, 0) != (int)n) k = 0;     /* too long: leave the directory alone */
            while (k > 3 && child_dir[k - 1] == '\\') k--;
            child_dir[k] = 0;
        }
        if (child_dir[0]) {
            const char *cur = myos_getcwd();
            unsigned k = 0;
            for (; cur && cur[k] && k < sizeof(saved_dir) - 1; k++) saved_dir[k] = cur[k];
            saved_dir[k] = 0;
            if (saved_dir[0] && _stricmp(saved_dir, child_dir) && myos_chdir(child_dir) == 0) dir_set = 1;
        }
        {
            /* the complete command line (argv[0] as the creator wrote it: busybox picks its applet
             * from it, ash's spawn passes "sh --fs HANDLE"), without the 4096-character cut of the
             * stack copy above (that one only feeds the log lines) */
            unsigned int start_flags = create_suspended ? 1u : 0u;
            char *start_cl = process_start_cmdline(ProcessParameters, &start_flags);
            {   /* a child of a pseudo console: the kernel gives it the console's pipes */
                extern void console_pty_prepare_child(HANDLE console_handle);
                if (ProcessParameters) console_pty_prepare_child(ProcessParameters->ConsoleHandle);
            }
            {
                /* the std handles go in the upper half of the flags: a 64-bit raw syscall (myos.h
                 * declares the flags as 32 bits) */
                int inherit_all = (ProcessFlags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES) && !has_explicit_handle_list;
                unsigned long long std_flags = start_cl ? process_std_flags(ProcessParameters, inherit_all,
                                                                            local_inherit_handles,
                                                                            local_inherit_handle_count) : 0;
                int native_child = process_image_is_myos_native(path);
                if (spawn_trace) spt1 = myos_timer_get_monotonic_us();
                if (native_child) {
                    char m[200];
                    _snprintf(m, sizeof(m), "[NTCREATE] pid %d starts the MyOS program '%s' natively\n", (int)parent_pid, path);
                    m[sizeof(m) - 1] = 0;
                    myos_print(m);
                    myos_set_wine_mode(0);
                }
                if (primary_token >= 0 || job_event) {
                    uint64_t flags = (start_cl ? start_flags : (start_flags & 1u)) | std_flags;
                    pid = myos_start_task_token(path, start_cl ? start_cl : cmdline, env_block, flags, primary_token, job_event);
                } else if (std_flags)
                    pid = (int)myos_arch_syscall(PROCESS_NR_START_TASK_ENV_EX, (long long)(uintptr_t)path,
                                                 (long long)(uintptr_t)start_cl, (long long)(uintptr_t)env_block,
                                                 (long long)(start_flags | std_flags));
                else
                    pid = myos_start_task_env_ex(path, start_cl ? start_cl : cmdline, env_block,
                                                 start_cl ? start_flags : (start_flags & 1u));
                if (native_child) myos_set_wine_mode(1);
            }
            if (start_cl) myos_free(start_cl);
        }
        if (dir_set) myos_chdir(saved_dir);
        if (env_block) myos_free(env_block);
    }
    if (debug_salmon)
        _myos_dbgprint("[SALMON-PROC] myos_start_task_ex -> pid=%d start_suspended=%d\n",
                       pid, create_suspended);
    if (pid < 0) {
        process_fill_create_info_failure(create_info, PsCreateFailExeName);
        if (debug_salmon)
            _myos_dbgprint("[SALMON-PROC] fail: start_task path='%s'\n", path);
        return pid == MYOS_START_ACCESS_DENIED ? STATUS_ACCESS_DENIED : STATUS_OBJECT_NAME_NOT_FOUND;
    }

    if (initial_job) {
        HANDLE child = (HANDLE)(intptr_t)myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, pid);
        status = (intptr_t)child > 0 ? NtAssignProcessToJobObject(initial_job, child) : STATUS_INSUFFICIENT_RESOURCES;
        if (status != STATUS_SUCCESS) {
            __declspec(dllimport) int myos_wait_single(int handle, int timeout_ms);
            myos_task_kill((uint32_t)pid);
            /* gone when the caller hears of it: until then it counts as a member of the creator's job */
            if ((intptr_t)child > 0) myos_wait_single((int)(intptr_t)child, 2000);
        }
        if ((intptr_t)child > 0) myos_handle_close((int)(intptr_t)child);
        if (status != STATUS_SUCCESS) return status;
    }
    initial_tid = pid;
    process_meta_t *meta = process_meta_ensure(pid, path);
    if (meta) {
        meta->priority_class = priority_class;
        meta->base_priority = priority_class_to_base_priority(priority_class);
        meta->foreground = 0;
        meta->debug_flags = 1;
    }
    process_meta_set_parent_pid(pid, (uint32_t)parent_pid);

    ntdll_myos_register_thread_info(initial_tid, pid, image_info.TransferAddress,
                                    PROCESS_CREATE_REMOTE_TEB_ADDRESS, 0);
    if (spawn_trace) spt2 = myos_timer_get_monotonic_us();
    if (win32srv_process_register((uint32_t)pid, (uint32_t)parent_pid,
                                  (uint32_t)initial_tid,
                                  (uint32_t)image_info.SubSystemType) == 0)
        win32srv_process_registered = 1;
    if (spawn_trace) spt3 = myos_timer_get_monotonic_us();

    if (debug_handle)
    {
        debug_status = ntdll_debug_attach_process(debug_handle, pid, initial_tid);
        if (NT_SUCCESS(debug_status))
            ntdll_myos_debug_mark_process_flags(pid,
                (ProcessFlags & PROCESS_CREATE_FLAGS_NO_DEBUG_INHERIT) ? 0 : 1);
    }
    else if (!(ProcessFlags & PROCESS_CREATE_FLAGS_NO_DEBUG_INHERIT))
    {
        process_meta_t *parent_meta = process_meta_lookup(parent_pid);
        if (parent_meta && parent_meta->debug_flags)
        {
            debug_status = ntdll_debug_inherit_child_process(parent_pid, pid, initial_tid);
            if (NT_SUCCESS(debug_status))
                ntdll_myos_debug_mark_process_flags(pid, 1);
        }
    }
    if (!NT_SUCCESS(debug_status) && debug_status != STATUS_PORT_NOT_SET)
    {
        if (win32srv_process_registered)
            win32srv_process_exit((uint32_t)pid);
        myos_task_kill((uint32_t)pid);
        return debug_status;
    }

    if (has_explicit_handle_list) {
        /* which step refused the handle list (the kernel names the handle: [HANDLE-INHERIT]) */
        if (local_inherit_handle_count > 0 &&
            myos_handle_inherit((uint32_t)pid, local_inherit_handles,
                                local_inherit_handle_count, 0) < 0) {
            char m[160];
            _snprintf(m, sizeof(m), "[NTCREATE-INHERIT] pid %d -> %d: kernel refused the handle list (%d handle(s), first %d)\n",
                     (int)parent_pid, pid, local_inherit_handle_count, local_inherit_handles[0]);
            myos_print(m);
            if (win32srv_process_registered)
                win32srv_process_exit((uint32_t)pid);
            myos_task_kill((uint32_t)pid);
            return STATUS_UNSUCCESSFUL;
        }
        if (ntdll_win32srv_retain_inherited_handles(inherit_handles,
                                                    inherit_handle_count, 0) < 0) {
            char m[160];
            _snprintf(m, sizeof(m), "[NTCREATE-INHERIT] pid %d -> %d: WIN32SRV refused to retain %d handle(s)\n",
                     (int)parent_pid, pid, inherit_handle_count);
            myos_print(m);
            if (win32srv_process_registered)
                win32srv_process_exit((uint32_t)pid);
            myos_task_kill((uint32_t)pid);
            return STATUS_UNSUCCESSFUL;
        }
        for (int i = 0; i < local_section_count; i++)
            ntdll_section_inherit_code_to(local_section_ids[i], (uint32_t)pid);
        if (local_file_count > 0) {
            extern void ntdll_file_inherit_to(uint32_t child_pid, const int *list, int n);
            ntdll_file_inherit_to((uint32_t)pid, local_file_fds, local_file_count);
        }
    } else if (ProcessFlags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES) {
        extern void ntdll_section_inherit_all_to(uint32_t child_pid);
        ntdll_section_inherit_all_to((uint32_t)pid);
        {   /* the inheritable files, under the same numbers */
            extern void ntdll_file_inherit_to(uint32_t child_pid, const int *list, int n);
            ntdll_file_inherit_to((uint32_t)pid, NULL, 0);
        }
        if (myos_handle_inherit((uint32_t)pid, NULL, 0, 1) < 0) {
            char m[128];
            _snprintf(m, sizeof(m), "[NTCREATE-INHERIT] pid %d -> %d: kernel refused to hand down the inheritable handles\n",
                      (int)parent_pid, pid);
            myos_print(m);
            if (win32srv_process_registered)
                win32srv_process_exit((uint32_t)pid);
            myos_task_kill((uint32_t)pid);
            return STATUS_UNSUCCESSFUL;
        }
        if (ntdll_win32srv_retain_inherited_handles(NULL, 0, 1) < 0) {
            if (win32srv_process_registered)
                win32srv_process_exit((uint32_t)pid);
            myos_task_kill((uint32_t)pid);
            return STATUS_UNSUCCESSFUL;
        }
    }

    /* the inherited sockets: one kernel reference each for the child, before it runs (it is
     * created suspended and resumed below) */
    for (int i = 0; i < afd_inherit_count; i++) {
        int sfd = ntdll_afd_get_fd(afd_inherit[i]);
        if (sfd >= 0 && myos_net_transfer_to_pid(sfd, (uint32_t)pid) < 0) {
            char m[128];
            _snprintf(m, sizeof(m), "[NTCREATE-INHERIT] pid %d -> %d: socket %p (kernel socket %d) not passed on\n",
                      (int)parent_pid, pid, afd_inherit[i], sfd);
            myos_print(m);
        }
    }

    {   /* A child on the interactive desktop may show windows even when a job with UI restrictions
         * puts it into a private USER session (Adobe Reader's sandboxed process draws the whole
         * user interface); one started on another desktop (a browser's renderer on the sandbox's
         * alternate desktop) may not.  The kernel takes the mark only from the creator. */
        __declspec(dllimport) int myos_job_ui_display(uint32_t pid, int op);
        static const WCHAR full[] = L"winsta0\\default";
        const WCHAR *d = ProcessParameters &&
                         ProcessParameters->MaximumLength >= offsetof(RTL_USER_PROCESS_PARAMETERS_PS, Desktop) + sizeof(PS_UNICODE_STRING)
                         ? ProcessParameters->Desktop.Buffer : NULL;
        unsigned n = d ? ProcessParameters->Desktop.Length / sizeof(WCHAR) : 0, k;
        const WCHAR *want = n == 15 ? full : full + 8;
        int interactive = !n || n == 15 || n == 7;
        while (n && !d[n - 1]) n--;
        if (n && n != 15 && n != 7) interactive = 0;
        for (k = 0; interactive && k < n; k++) {
            WCHAR c = d[k];
            if (c >= 'A' && c <= 'Z') c += 32;
            if (c != want[k]) interactive = 0;
        }
        {
            int rc = interactive ? myos_job_ui_display((uint32_t)pid, 0) : -2;
            if (rc == -1) {              /* the kernel refused (-2 = another desktop: nothing to say) */
                char m[160], dn[48];
                unsigned j = 0;
                for (k = 0; k < n && j < sizeof(dn) - 1; k++) dn[j++] = d[k] < 127 && d[k] >= 32 ? (char)d[k] : '?';
                dn[j] = 0;
                _snprintf(m, sizeof(m), "[NTCREATE] pid %d: no display mark (%d), desktop '%s'\n", pid, rc, dn);
                myos_print(m);
            }
        }
    }

    if (ProcessHandle) {
#ifndef MYOS_ARM64EC
        int handle = -1;
        /* PROCESS_VM_OPERATION, MAXIMUM_ALLOWED, GENERIC_ALL or GENERIC_WRITE. */
        const ACCESS_MASK vm_operation = 0x0008u | 0x02000000u | 0x10000000u | 0x40000000u;
        if (ProcessDesiredAccess & vm_operation)
            handle = myos_handle_wrap_child_vm((uint32_t)pid);
        if (handle <= 0) handle = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, pid);
#else
        int handle = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, pid);
#endif
        extern BOOL ntdll_myos_restrict_process_vm(HANDLE handle, ACCESS_MASK desired);
        process_handle_out = (HANDLE)(intptr_t)handle;
        if (handle <= 0 || !ntdll_myos_restrict_process_vm(process_handle_out, ProcessDesiredAccess)) {
            if (handle > 0) myos_handle_close(handle);
            if (win32srv_process_registered) win32srv_process_exit((uint32_t)pid);
            myos_task_kill((uint32_t)pid);
            return STATUS_NO_MEMORY;
        }
        if (debug_salmon)
            _myos_dbgprint("[SALMON-PROC] process handle pid=%d wrapped=%d out=%p\n",
                           pid, handle, process_handle_out);
    }
    {
        int resume_arg = initial_tid;
        if (ThreadHandle) {
            int handle = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, initial_tid);
            if (handle <= 0) {
                extern void ntdll_myos_note_raw_id_handle(int id);
                ntdll_myos_note_raw_id_handle(initial_tid);
            }
            thread_handle_out = (handle > 0) ? (HANDLE)(intptr_t)handle : (HANDLE)myos_nth_rawid(initial_tid);
            if (handle > 0) resume_arg = handle;
            if (debug_salmon)
                _myos_dbgprint("[SALMON-PROC] thread handle tid=%d wrapped=%d out=%p resume_arg=%d\n",
                               initial_tid, handle, thread_handle_out, resume_arg);
        }
        if (!(ProcessFlags & PROCESS_CREATE_FLAGS_SUSPENDED) &&
            !(ThreadFlags & THREAD_CREATE_FLAGS_CREATE_SUSPENDED)) {
            int resume_rc = myos_thread_resume(resume_arg);
            if (debug_salmon)
                _myos_dbgprint("[SALMON-PROC] resume arg=%d rc=%d\n", resume_arg, resume_rc);
            if (resume_rc < 0) {
                if (win32srv_process_registered)
                    win32srv_process_exit((uint32_t)pid);
                myos_task_kill((uint32_t)pid);
                if (debug_salmon)
                    _myos_dbgprint("[SALMON-PROC] fail: resume killed pid=%d\n", pid);
                return STATUS_UNSUCCESSFUL;
            }
        }
    }

    if (spawn_trace) spt4 = myos_timer_get_monotonic_us();
    if (win32srv_process_registered)
        win32srv_process_init_done((uint32_t)pid);
    if (spawn_trace) {
        extern void myos_print(const char *s);
        char line[200];
        uint64_t end = myos_timer_get_monotonic_us();
        _snprintf(line, sizeof(line), "[SPAWN-T] pid %d: before start %u us, kernel start %u us, "
                 "register %u us, resume %u us, init-done %u us\n", pid, (unsigned)(spt1 - spt0), (unsigned)(spt2 - spt1 > 1000000000 ? 0 : spt2 - spt1),
                 (unsigned)(spt3 - spt2), (unsigned)(spt4 - spt3), (unsigned)(end - spt4));
        myos_print(line);
    }

    process_fill_create_info_success(create_info);
    fill_process_attribute_outputs(attr_list, pid, initial_tid, &image_info);
    if (ProcessHandle) *ProcessHandle = process_handle_out;
    if (ThreadHandle) *ThreadHandle = thread_handle_out;
    if (debug_salmon)
        _myos_dbgprint("[SALMON-PROC] success pid=%d ph=%p th=%p\n",
                       pid, process_handle_out, thread_handle_out);

    return STATUS_SUCCESS;
}
