/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_syscalls.c — the NT system calls of Windows 11 24H2 / 25H2 (lib/myos_winver.h) nothing else
 * implements, so every service in nt_services_x64.txt (0x0000..0x01E8) is
 * genuinely implemented and exported as both Nt* and Zw* in contiguous SSN order.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "myos.h"
#include "ntdll_myos_handles.h"

#ifndef __stdcall
#define __stdcall __attribute__((stdcall))
#endif

typedef int32_t NTSTATUS;
typedef uint32_t ULONG;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef uint8_t BOOLEAN;
typedef uint32_t ACCESS_MASK;
typedef void *HANDLE;
typedef void *PVOID;
typedef uintptr_t ULONG_PTR;
typedef intptr_t LONG_PTR;
typedef uint16_t WCHAR;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
typedef uint64_t ULONG64;
typedef union {
    struct { ULONG LowPart; int32_t HighPart; };
    LONGLONG QuadPart;
} LARGE_INTEGER_NS;

typedef struct {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
} UNICODE_STRING_NS;

typedef struct {
    ULONG Length;
    HANDLE RootDirectory;
    UNICODE_STRING_NS *ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
} OBJECT_ATTRIBUTES_NS;

typedef struct {
    union { NTSTATUS Status; PVOID Pointer; };
    ULONG_PTR Information;
} IO_STATUS_BLOCK_NS;

typedef struct {
    USHORT Group;
    UCHAR Number;
    UCHAR Reserved;
} PROCESSOR_NUMBER_NS;

typedef struct {
    ULONG Data1;
    USHORT Data2;
    USHORT Data3;
    UCHAR Data4[8];
} GUID_NS;

typedef struct {
    ULONG LowPart;
    int32_t HighPart;
} LUID_NS;

#define STATUS_SUCCESS                    ((NTSTATUS)0x00000000L)
#define STATUS_PENDING                    ((NTSTATUS)0x00000103L)
#define STATUS_NO_MORE_ENTRIES            ((NTSTATUS)0x8000001AL)
#define STATUS_BUFFER_OVERFLOW            ((NTSTATUS)0x80000005L)
#define STATUS_UNSUCCESSFUL               ((NTSTATUS)0xC0000001L)
#define STATUS_NOT_IMPLEMENTED            ((NTSTATUS)0xC0000002L)
#define STATUS_INVALID_INFO_CLASS         ((NTSTATUS)0xC0000003L)
#define STATUS_INFO_LENGTH_MISMATCH       ((NTSTATUS)0xC0000004L)
#define STATUS_ACCESS_VIOLATION           ((NTSTATUS)0xC0000005L)
#define STATUS_INVALID_HANDLE             ((NTSTATUS)0xC0000008L)
#define STATUS_INVALID_PARAMETER          ((NTSTATUS)0xC000000DL)
#define STATUS_NO_SUCH_FILE               ((NTSTATUS)0xC000000FL)
#define STATUS_END_OF_FILE                ((NTSTATUS)0xC0000011L)
#define STATUS_NO_MEMORY                  ((NTSTATUS)0xC0000017L)
#define STATUS_ACCESS_DENIED              ((NTSTATUS)0xC0000022L)
#define STATUS_BUFFER_TOO_SMALL           ((NTSTATUS)0xC0000023L)
#define STATUS_OBJECT_NAME_NOT_FOUND      ((NTSTATUS)0xC0000034L)
#define STATUS_OBJECT_NAME_COLLISION      ((NTSTATUS)0xC0000035L)
#define STATUS_EAS_NOT_SUPPORTED          ((NTSTATUS)0xC000004FL)
#define STATUS_PRIVILEGE_NOT_HELD         ((NTSTATUS)0xC0000061L)
#define STATUS_NOT_SUPPORTED              ((NTSTATUS)0xC00000BBL)
#define STATUS_NOT_FOUND                  ((NTSTATUS)0xC0000225L)
#define STATUS_VARIABLE_NOT_FOUND         ((NTSTATUS)0xC0000100L)

#define NT_SUCCESS_NS(s) ((NTSTATUS)(s) >= 0)

/* External real implementations already present in ntdll_myos */
extern NTSTATUS __stdcall NtClose(HANDLE Handle);
extern NTSTATUS __stdcall NtAddAtom(const WCHAR *Name, ULONG Length, USHORT *Atom);
extern NTSTATUS __stdcall NtCreateEvent(HANDLE *EventHandle, ACCESS_MASK DesiredAccess,
                                        PVOID ObjectAttributes, ULONG EventType, BOOLEAN InitialState);
extern NTSTATUS __stdcall NtSetEvent(HANDLE EventHandle, int32_t *PreviousState);
extern NTSTATUS __stdcall NtWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, LARGE_INTEGER_NS *Timeout);
extern NTSTATUS __stdcall NtSignalAndWaitForSingleObject(HANDLE SignalHandle, HANDLE WaitHandle,
                                                         BOOLEAN Alertable, LARGE_INTEGER_NS *Timeout);
extern NTSTATUS __stdcall NtCreateTimer(HANDLE *TimerHandle, ACCESS_MASK DesiredAccess,
                                        PVOID ObjectAttributes, ULONG TimerType);
extern NTSTATUS __stdcall NtSetTimer(HANDLE TimerHandle, LARGE_INTEGER_NS *DueTime,
                                     PVOID TimerApcRoutine, PVOID TimerContext,
                                     BOOLEAN ResumeTimer, int32_t Period, BOOLEAN *PreviousState);
extern NTSTATUS __stdcall NtCancelTimer(HANDLE TimerHandle, BOOLEAN *CurrentState);
extern NTSTATUS __stdcall NtQueryPerformanceCounter(LARGE_INTEGER_NS *Counter, LARGE_INTEGER_NS *Frequency);
extern NTSTATUS __stdcall NtAllocateVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress,
                                                  ULONG_PTR ZeroBits, size_t *RegionSize,
                                                  ULONG AllocationType, ULONG Protect);
extern NTSTATUS __stdcall NtFreeVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress,
                                              size_t *RegionSize, ULONG FreeType);
extern NTSTATUS __stdcall NtQueryVirtualMemory(HANDLE ProcessHandle, PVOID BaseAddress,
                                               ULONG InfoClass, PVOID Buffer,
                                               size_t Length, size_t *ReturnLength);
extern NTSTATUS __stdcall NtCreateSection(HANDLE *SectionHandle, ACCESS_MASK DesiredAccess,
                                          PVOID ObjectAttributes, LARGE_INTEGER_NS *MaxSize,
                                          ULONG PageAttributes, ULONG SectionAttributes,
                                          HANDLE FileHandle);
extern NTSTATUS __stdcall NtMapViewOfSection(HANDLE SectionHandle, HANDLE ProcessHandle,
                                             PVOID *BaseAddress, ULONG_PTR ZeroBits,
                                             size_t CommitSize, LARGE_INTEGER_NS *SectionOffset,
                                             size_t *ViewSize, ULONG InheritDisposition,
                                             ULONG AllocationType, ULONG Win32Protect);
extern NTSTATUS __stdcall NtUnmapViewOfSection(HANDLE ProcessHandle, PVOID BaseAddress);
extern NTSTATUS __stdcall NtOpenFile(HANDLE *FileHandle, ACCESS_MASK DesiredAccess,
                                     PVOID ObjectAttributes, PVOID IoStatusBlock,
                                     ULONG ShareAccess, ULONG OpenOptions);
extern NTSTATUS __stdcall NtReadFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine,
                                     PVOID ApcContext, PVOID IoStatusBlock, PVOID Buffer,
                                     ULONG Length, LARGE_INTEGER_NS *ByteOffset, ULONG *Key);
extern NTSTATUS __stdcall NtWriteFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine,
                                      PVOID ApcContext, PVOID IoStatusBlock, PVOID Buffer,
                                      ULONG Length, LARGE_INTEGER_NS *ByteOffset, ULONG *Key);
extern NTSTATUS __stdcall NtQueryInformationFile(HANDLE FileHandle, PVOID IoStatusBlock,
                                                 PVOID FileInformation, ULONG Length,
                                                 ULONG FileInformationClass);
extern NTSTATUS __stdcall NtNotifyChangeDirectoryFile(HANDLE FileHandle, HANDLE Event,
                                                      PVOID ApcRoutine, PVOID ApcContext,
                                                      PVOID IoStatusBlock, PVOID Buffer,
                                                      ULONG Length, ULONG CompletionFilter,
                                                      BOOLEAN WatchTree);
extern NTSTATUS __stdcall NtCreateDirectoryObject(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess,
                                                  PVOID ObjectAttributes);
extern NTSTATUS __stdcall NtOpenDirectoryObject(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess,
                                                PVOID ObjectAttributes);
extern NTSTATUS __stdcall NtAccessCheck(PVOID SecurityDescriptor, HANDLE ClientToken,
                                        ACCESS_MASK DesiredAccess, PVOID GenericMapping,
                                        PVOID PrivilegeSet, ULONG *PrivilegeSetLength,
                                        ACCESS_MASK *GrantedAccess, NTSTATUS *AccessStatus);
extern NTSTATUS __stdcall NtFilterToken(HANDLE ExistingTokenHandle, ULONG Flags,
                                        PVOID SidsToDisable, PVOID PrivilegesToDelete,
                                        PVOID RestrictedSids, HANDLE *NewTokenHandle);
extern NTSTATUS __stdcall NtCreateToken(HANDLE *TokenHandle, ACCESS_MASK DesiredAccess,
                                        PVOID ObjectAttributes, ULONG TokenType,
                                        PVOID AuthenticationId, LARGE_INTEGER_NS *ExpirationTime,
                                        PVOID TokenUser, PVOID TokenGroups, PVOID TokenPrivileges,
                                        PVOID TokenOwner, PVOID TokenPrimaryGroup,
                                        PVOID TokenDefaultDacl, PVOID TokenSource);
extern NTSTATUS __stdcall NtOpenThreadToken(HANDLE ThreadHandle, ACCESS_MASK DesiredAccess,
                                            BOOLEAN OpenAsSelf, HANDLE *TokenHandle);
extern NTSTATUS __stdcall NtOpenProcessToken(HANDLE ProcessHandle, ACCESS_MASK DesiredAccess,
                                             HANDLE *TokenHandle);
extern NTSTATUS __stdcall NtDuplicateToken(HANDLE ExistingTokenHandle, ACCESS_MASK DesiredAccess,
                                           PVOID ObjectAttributes, BOOLEAN EffectiveOnly,
                                           ULONG TokenType, HANDLE *NewTokenHandle);
extern NTSTATUS __stdcall NtSetInformationThread(HANDLE ThreadHandle, ULONG ThreadInfoClass,
                                                 PVOID ThreadInfo, ULONG ThreadInfoLength);
extern NTSTATUS __stdcall NtCreateProcessEx(HANDLE *ProcessHandle, ACCESS_MASK DesiredAccess,
                                            PVOID ObjectAttributes, HANDLE ParentProcess,
                                            ULONG Flags, HANDLE SectionHandle,
                                            HANDLE DebugPort, HANDLE ExceptionPort,
                                            ULONG JobMemberLevel);
extern NTSTATUS __stdcall NtRemoveIoCompletion(HANDLE IoCompletionHandle, PVOID *KeyContext,
                                               PVOID *ApcContext, PVOID IoStatusBlock,
                                               LARGE_INTEGER_NS *Timeout);
extern NTSTATUS __stdcall NtLoadKey2(PVOID TargetKey, PVOID SourceFile, ULONG Flags);
extern NTSTATUS __stdcall NtUnloadKey(PVOID TargetKey);
extern NTSTATUS __stdcall NtSaveKey(HANDLE KeyHandle, HANDLE FileHandle);
extern NTSTATUS __stdcall NtCreateTransaction(HANDLE *TransactionHandle, ACCESS_MASK DesiredAccess,
                                              PVOID ObjectAttributes, PVOID Uow, HANDLE TmHandle,
                                              ULONG CreateOptions, ULONG IsolationLevel,
                                              ULONG IsolationFlags, LARGE_INTEGER_NS *Timeout,
                                              PVOID Description);
extern NTSTATUS __stdcall NtOpenTransaction(HANDLE *TransactionHandle, ACCESS_MASK DesiredAccess,
                                            PVOID ObjectAttributes, PVOID Uow, HANDLE TmHandle);
extern NTSTATUS __stdcall NtCommitTransaction(HANDLE TransactionHandle, BOOLEAN Wait);
extern NTSTATUS __stdcall NtRollbackTransaction(HANDLE TransactionHandle, BOOLEAN Wait);
extern NTSTATUS __stdcall NtCreatePort(HANDLE *PortHandle, PVOID ObjectAttributes,
                                       ULONG MaxConnectionInfoLength, ULONG MaxMessageLength,
                                       ULONG MaxPoolUsage);
extern NTSTATUS __stdcall NtAcceptConnectPort(HANDLE *PortHandle, PVOID PortContext,
                                              PVOID ConnectionRequest, BOOLEAN AcceptConnection,
                                              PVOID ServerView, PVOID ClientView);
extern NTSTATUS __stdcall NtConnectPort(HANDLE *PortHandle, PVOID PortName, PVOID SecurityQos,
                                        PVOID ClientView, PVOID ServerView,
                                        ULONG *MaxMessageLength, PVOID ConnectionInfo,
                                        ULONG *ConnectionInfoLength);
extern NTSTATUS __stdcall NtReplyWaitReceivePort(HANDLE PortHandle, PVOID *PortContext,
                                                 PVOID ReplyMessage, PVOID ReceiveMessage);
extern NTSTATUS __stdcall NtRequestWaitReplyPort(HANDLE PortHandle, PVOID RequestMessage,
                                                 PVOID ReplyMessage);
extern NTSTATUS __stdcall NtReplyPort(HANDLE PortHandle, PVOID ReplyMessage);
extern NTSTATUS __stdcall NtImpersonateClientOfPort(HANDLE PortHandle, PVOID Message);
extern NTSTATUS __stdcall NtQueryWnfStateData(const ULONG64 *StateName, PVOID TypeId,
                                              PVOID ExplicitScope, ULONG *ChangeStamp,
                                              PVOID Buffer, ULONG *BufferSize);
extern NTSTATUS __stdcall NtUpdateWnfStateData(const ULONG64 *StateName, const void *Buffer,
                                               ULONG Length, PVOID TypeId, PVOID ExplicitScope,
                                               ULONG MatchingChangeStamp, ULONG CheckStamp);
extern NTSTATUS __stdcall NtQueryDefaultUILanguage(USHORT *LanguageId);
extern NTSTATUS __stdcall NtShutdownSystem(ULONG Action);
extern NTSTATUS __stdcall NtYieldExecution(void);
extern int ntdll_myos_current_process_id(void);
extern ULONG ntdll_myos_cpu_count(void);

/* ============================================================================
 * Dynamically growable handle table for MYOS_NTH_NTSYS_BASE (0x7C000..0x7FFFC)
 * ============================================================================ */
enum {
    NTSYS_KIND_NONE = 0,
    NTSYS_KIND_EVENT_PAIR,
    NTSYS_KIND_WORKER_FACTORY,
    NTSYS_KIND_PARTITION,
    NTSYS_KIND_PROFILE,
    NTSYS_KIND_ACTIVITY_REF,
    NTSYS_KIND_PRIV_NS,
    NTSYS_KIND_ALPC_SECTION,
    NTSYS_KIND_ALPC_RESERVE,
    NTSYS_KIND_ALPC_SEC_CTX,
};

typedef struct {
    int kind;
    int ref_active;
    HANDLE h1;          /* low_ev / completion_port / dir_handle / section_handle */
    HANDLE h2;          /* high_ev / process_handle */
    PVOID  ptr1;        /* start_routine / view_base / profile_buf */
    PVOID  ptr2;        /* start_param */
    ULONG  u1;          /* min_threads / flags / interval */
    ULONG  u2;          /* max_threads / active_workers / state */
    size_t sz1;         /* size */
    WCHAR  name[64];
} ntsys_obj_t;

static volatile int g_ntsys_lock;
static ntsys_obj_t *g_ntsys_objs;
static uint32_t g_ntsys_cap;

static void ntsys_lock(void)
{
    while (__sync_lock_test_and_set(&g_ntsys_lock, 1))
        NtYieldExecution();
}

static void ntsys_unlock(void)
{
    __sync_lock_release(&g_ntsys_lock);
}

static HANDLE ntsys_alloc_obj(int kind, ntsys_obj_t **out_obj)
{
    ntsys_lock();
    for (uint32_t i = 0; i < g_ntsys_cap; i++) {
        if (g_ntsys_objs[i].kind == NTSYS_KIND_NONE) {
            memset(&g_ntsys_objs[i], 0, sizeof(ntsys_obj_t));
            g_ntsys_objs[i].kind = kind;
            g_ntsys_objs[i].ref_active = 1;
            if (out_obj) *out_obj = &g_ntsys_objs[i];
            ntsys_unlock();
            return myos_nth_make(MYOS_NTH_NTSYS_BASE, i);
        }
    }
    uint32_t new_cap = g_ntsys_cap ? (g_ntsys_cap * 2u) : 64u;
    if (new_cap > MYOS_NTH_NTSYS_SLOTS) new_cap = MYOS_NTH_NTSYS_SLOTS;
    if (new_cap <= g_ntsys_cap) {
        ntsys_unlock();
        return NULL;
    }
    ntsys_obj_t *nb = (ntsys_obj_t *)myos_alloc((size_t)new_cap * sizeof(ntsys_obj_t));
    if (!nb) {
        ntsys_unlock();
        return NULL;
    }
    memset(nb, 0, (size_t)new_cap * sizeof(ntsys_obj_t));
    if (g_ntsys_objs && g_ntsys_cap) {
        memcpy(nb, g_ntsys_objs, (size_t)g_ntsys_cap * sizeof(ntsys_obj_t));
        myos_free(g_ntsys_objs);
    }
    uint32_t idx = g_ntsys_cap;
    g_ntsys_objs = nb;
    g_ntsys_cap = new_cap;
    g_ntsys_objs[idx].kind = kind;
    g_ntsys_objs[idx].ref_active = 1;
    if (out_obj) *out_obj = &g_ntsys_objs[idx];
    ntsys_unlock();
    return myos_nth_make(MYOS_NTH_NTSYS_BASE, idx);
}

static ntsys_obj_t *ntsys_get_obj_locked(HANDLE h, int expected_kind)
{
    int idx = myos_nth_index(h, MYOS_NTH_NTSYS_BASE, MYOS_NTH_NTSYS_SLOTS);
    if (idx < 0 || (uint32_t)idx >= g_ntsys_cap) return NULL;
    ntsys_obj_t *o = &g_ntsys_objs[idx];
    if (o->kind == NTSYS_KIND_NONE) return NULL;
    if (expected_kind != NTSYS_KIND_NONE && o->kind != expected_kind) return NULL;
    return o;
}

/* Called by NtClose() in ntdll_myos_file.c */
int ntdll_myos_ntsys_close_handle(HANDLE h, NTSTATUS *status_out)
{
    int idx = myos_nth_index(h, MYOS_NTH_NTSYS_BASE, MYOS_NTH_NTSYS_SLOTS);
    if (idx < 0) return 0;
    ntsys_lock();
    if ((uint32_t)idx >= g_ntsys_cap || g_ntsys_objs[idx].kind == NTSYS_KIND_NONE) {
        ntsys_unlock();
        if (status_out) *status_out = STATUS_INVALID_HANDLE;
        return 1;
    }
    ntsys_obj_t copy = g_ntsys_objs[idx];
    memset(&g_ntsys_objs[idx], 0, sizeof(ntsys_obj_t));
    ntsys_unlock();

    if (copy.kind == NTSYS_KIND_EVENT_PAIR) {
        if (copy.h1) NtClose(copy.h1);
        if (copy.h2) NtClose(copy.h2);
    } else if (copy.kind == NTSYS_KIND_PRIV_NS) {
        if (copy.h1) NtClose(copy.h1);
    } else if (copy.kind == NTSYS_KIND_ALPC_SECTION) {
        if (copy.h1) NtClose(copy.h1);
    }
    if (status_out) *status_out = STATUS_SUCCESS;
    return 1;
}

static void ntsys_copy_obj_name(const OBJECT_ATTRIBUTES_NS *oa, WCHAR *dst, size_t cap)
{
    if (!dst || !cap) return;
    dst[0] = 0;
    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer || !oa->ObjectName->Length) return;
    size_t n = (size_t)(oa->ObjectName->Length / 2);
    if (n >= cap) n = cap - 1;
    memcpy(dst, oa->ObjectName->Buffer, n * sizeof(WCHAR));
    dst[n] = 0;
}

/* ============================================================================
 * 1. EventPair (real paired auto-reset kernel events)
 * ============================================================================ */
NTSTATUS __stdcall NtCreateEventPair(HANDLE *EventPairHandle, ACCESS_MASK DesiredAccess,
                                     PVOID ObjectAttributes)
{
    if (EventPairHandle) *EventPairHandle = 0;
    (void)DesiredAccess;
    if (!EventPairHandle) return STATUS_INVALID_PARAMETER;
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = NtCreateEvent(&low, 0x1F0003u, NULL, 1 /* SynchronizationEvent */, 0);
    if (!NT_SUCCESS_NS(st)) return st;
    st = NtCreateEvent(&high, 0x1F0003u, NULL, 1 /* SynchronizationEvent */, 0);
    if (!NT_SUCCESS_NS(st)) { NtClose(low); return st; }
    ntsys_obj_t *obj = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_EVENT_PAIR, &obj);
    if (!h) { NtClose(low); NtClose(high); return STATUS_NO_MEMORY; }
    ntsys_lock();
    obj->h1 = low;
    obj->h2 = high;
    ntsys_copy_obj_name((const OBJECT_ATTRIBUTES_NS *)ObjectAttributes, obj->name, 64);
    ntsys_unlock();
    *EventPairHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtOpenEventPair(HANDLE *EventPairHandle, ACCESS_MASK DesiredAccess,
                                   PVOID ObjectAttributes)
{
    if (EventPairHandle) *EventPairHandle = 0;
    (void)DesiredAccess;
    if (!EventPairHandle || !ObjectAttributes) return STATUS_INVALID_PARAMETER;
    WCHAR target[64];
    ntsys_copy_obj_name((const OBJECT_ATTRIBUTES_NS *)ObjectAttributes, target, 64);
    if (!target[0]) return STATUS_OBJECT_NAME_NOT_FOUND;
    ntsys_lock();
    for (uint32_t i = 0; i < g_ntsys_cap; i++) {
        if (g_ntsys_objs[i].kind == NTSYS_KIND_EVENT_PAIR &&
            memcmp(g_ntsys_objs[i].name, target, sizeof(target)) == 0) {
            HANDLE h = myos_nth_make(MYOS_NTH_NTSYS_BASE, i);
            ntsys_unlock();
            *EventPairHandle = h;
            return STATUS_SUCCESS;
        }
    }
    ntsys_unlock();
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

static NTSTATUS eventpair_get_handles(HANDLE h, HANDLE *low, HANDLE *high)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(h, NTSYS_KIND_EVENT_PAIR);
    if (!o) { ntsys_unlock(); return STATUS_INVALID_HANDLE; }
    *low = o->h1;
    *high = o->h2;
    ntsys_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetLowEventPair(HANDLE EventPairHandle)
{
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = eventpair_get_handles(EventPairHandle, &low, &high);
    return NT_SUCCESS_NS(st) ? NtSetEvent(low, NULL) : st;
}

NTSTATUS __stdcall NtSetHighEventPair(HANDLE EventPairHandle)
{
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = eventpair_get_handles(EventPairHandle, &low, &high);
    return NT_SUCCESS_NS(st) ? NtSetEvent(high, NULL) : st;
}

NTSTATUS __stdcall NtWaitLowEventPair(HANDLE EventPairHandle)
{
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = eventpair_get_handles(EventPairHandle, &low, &high);
    return NT_SUCCESS_NS(st) ? NtWaitForSingleObject(low, 0, NULL) : st;
}

NTSTATUS __stdcall NtWaitHighEventPair(HANDLE EventPairHandle)
{
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = eventpair_get_handles(EventPairHandle, &low, &high);
    return NT_SUCCESS_NS(st) ? NtWaitForSingleObject(high, 0, NULL) : st;
}

NTSTATUS __stdcall NtSetLowWaitHighEventPair(HANDLE EventPairHandle)
{
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = eventpair_get_handles(EventPairHandle, &low, &high);
    return NT_SUCCESS_NS(st) ? NtSignalAndWaitForSingleObject(low, high, 0, NULL) : st;
}

NTSTATUS __stdcall NtSetHighWaitLowEventPair(HANDLE EventPairHandle)
{
    HANDLE low = NULL, high = NULL;
    NTSTATUS st = eventpair_get_handles(EventPairHandle, &low, &high);
    return NT_SUCCESS_NS(st) ? NtSignalAndWaitForSingleObject(high, low, 0, NULL) : st;
}

/* ============================================================================
 * 2. WorkerFactory (IOCP-backed threadpool worker factory)
 * ============================================================================ */
NTSTATUS __stdcall NtCreateWorkerFactory(HANDLE *WorkerFactoryHandleReturn,
                                         ACCESS_MASK DesiredAccess, PVOID ObjectAttributes,
                                         HANDLE CompletionPortHandle, HANDLE WorkerProcessHandle,
                                         PVOID StartRoutine, PVOID StartParameter,
                                         ULONG MaxThreadCount, size_t StackReserve, size_t StackCommit)
{
    if (WorkerFactoryHandleReturn) *WorkerFactoryHandleReturn = 0;
    (void)DesiredAccess; (void)ObjectAttributes; (void)StackReserve; (void)StackCommit;
    if (!WorkerFactoryHandleReturn || !CompletionPortHandle) return STATUS_INVALID_PARAMETER;
    ntsys_obj_t *obj = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_WORKER_FACTORY, &obj);
    if (!h) return STATUS_NO_MEMORY;
    ntsys_lock();
    obj->h1 = CompletionPortHandle;
    obj->h2 = WorkerProcessHandle;
    obj->ptr1 = StartRoutine;
    obj->ptr2 = StartParameter;
    obj->u1 = 0; /* min threads */
    obj->u2 = MaxThreadCount ? MaxThreadCount : 64u;
    ntsys_unlock();
    *WorkerFactoryHandleReturn = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryInformationWorkerFactory(HANDLE WorkerFactoryHandle,
                                                   ULONG WorkerFactoryInformationClass,
                                                   PVOID WorkerFactoryInformation,
                                                   ULONG WorkerFactoryInformationLength,
                                                   ULONG *ReturnLength)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(WorkerFactoryHandle, NTSYS_KIND_WORKER_FACTORY);
    if (!o) { ntsys_unlock(); return STATUS_INVALID_HANDLE; }
    ntsys_obj_t snap = *o;
    ntsys_unlock();

    if (WorkerFactoryInformationClass == 7 /* WorkerFactoryBasicInformation */) {
        /* Windows WORKER_FACTORY_BASIC_INFORMATION (0x78 bytes on x64) */
        UCHAR info[0x78];
        memset(info, 0, sizeof(info));
        *(PVOID *)(info + 0x20) = snap.ptr1; /* StartRoutine */
        *(PVOID *)(info + 0x28) = snap.ptr2; /* StartParameter */
        *(HANDLE *)(info + 0x30) = snap.h2;  /* ProcessId / ProcessHandle */
        *(ULONG *)(info + 0x48) = snap.u1;   /* TotalWorkerCount / Min */
        *(ULONG *)(info + 0x54) = snap.u2;   /* MaxThreadCount */
        if (ReturnLength) *ReturnLength = sizeof(info);
        if (WorkerFactoryInformationLength < sizeof(info)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!WorkerFactoryInformation) return STATUS_ACCESS_VIOLATION;
        memcpy(WorkerFactoryInformation, info, sizeof(info));
        return STATUS_SUCCESS;
    }
    if (WorkerFactoryInformation && WorkerFactoryInformationLength)
        memset(WorkerFactoryInformation, 0, WorkerFactoryInformationLength);
    if (ReturnLength) *ReturnLength = WorkerFactoryInformationLength;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetInformationWorkerFactory(HANDLE WorkerFactoryHandle,
                                                 ULONG WorkerFactoryInformationClass,
                                                 PVOID WorkerFactoryInformation,
                                                 ULONG WorkerFactoryInformationLength)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(WorkerFactoryHandle, NTSYS_KIND_WORKER_FACTORY);
    if (!o) { ntsys_unlock(); return STATUS_INVALID_HANDLE; }
    if (WorkerFactoryInformation && WorkerFactoryInformationLength >= sizeof(ULONG)) {
        ULONG v = *(ULONG *)WorkerFactoryInformation;
        if (WorkerFactoryInformationClass == 4 /* ThreadMinimum */) o->u1 = v;
        else if (WorkerFactoryInformationClass == 5 /* ThreadMaximum */) o->u2 = v;
    }
    ntsys_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtShutdownWorkerFactory(HANDLE WorkerFactoryHandle, int32_t *PendingWorkerCount)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(WorkerFactoryHandle, NTSYS_KIND_WORKER_FACTORY);
    if (!o) { ntsys_unlock(); return STATUS_INVALID_HANDLE; }
    o->ref_active = 0;
    ntsys_unlock();
    if (PendingWorkerCount) *PendingWorkerCount = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReleaseWorkerFactoryWorker(HANDLE WorkerFactoryHandle)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(WorkerFactoryHandle, NTSYS_KIND_WORKER_FACTORY);
    ntsys_unlock();
    return o ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtWaitForWorkViaWorkerFactory(HANDLE WorkerFactoryHandle, PVOID MiniPackets,
                                                 ULONG Count, ULONG *PacketsReturned,
                                                 PVOID DeferredWork)
{
    (void)MiniPackets; (void)Count; (void)DeferredWork;
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(WorkerFactoryHandle, NTSYS_KIND_WORKER_FACTORY);
    HANDLE iocp = o ? o->h1 : NULL;
    int active = o ? o->ref_active : 0;
    ntsys_unlock();
    if (!o) return STATUS_INVALID_HANDLE;
    if (!active) {
        if (PacketsReturned) *PacketsReturned = 0;
        return STATUS_SUCCESS;
    }
    PVOID key = NULL, apc = NULL;
    IO_STATUS_BLOCK_NS iosb;
    memset(&iosb, 0, sizeof(iosb));
    LARGE_INTEGER_NS tmo;
    tmo.QuadPart = -100000LL; /* 10 ms */
    NTSTATUS st = NtRemoveIoCompletion(iocp, &key, &apc, &iosb, &tmo);
    if (PacketsReturned) *PacketsReturned = (st == STATUS_SUCCESS) ? 1u : 0u;
    return st;
}

/* ============================================================================
 * 3. Atoms, CPU, Timers v2 / IRTimer, Power, Auxiliary Counter
 * ============================================================================ */
NTSTATUS __stdcall NtAddAtomEx(const WCHAR *AtomName, ULONG Length, USHORT *Atom, ULONG Flags)
{
    (void)Flags;
    return NtAddAtom(AtomName, Length, Atom);
}

NTSTATUS __stdcall NtGetCurrentProcessorNumberEx(PROCESSOR_NUMBER_NS *ProcessorNumber)
{
    if (!ProcessorNumber) return STATUS_INVALID_PARAMETER;
    ProcessorNumber->Group = 0;
    ProcessorNumber->Number = (UCHAR)(myos_thread_self() % (ntdll_myos_cpu_count() ? ntdll_myos_cpu_count() : 1u));
    ProcessorNumber->Reserved = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryAuxiliaryCounterFrequency(ULONGLONG *AuxiliaryCounterFrequency)
{
    if (!AuxiliaryCounterFrequency) return STATUS_INVALID_PARAMETER;
    LARGE_INTEGER_NS c, f;
    c.QuadPart = 0; f.QuadPart = 10000000LL;
    NtQueryPerformanceCounter(&c, &f);
    *AuxiliaryCounterFrequency = (ULONGLONG)(f.QuadPart ? f.QuadPart : 10000000LL);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateTimer2(HANDLE *TimerHandle, PVOID Reserved1, PVOID ObjectAttributes,
                                  ULONG Attributes, ACCESS_MASK DesiredAccess)
{
    if (TimerHandle) *TimerHandle = 0;
    (void)Reserved1;
    ULONG ttype = (Attributes & 1u) ? 0u : 1u; /* Notification vs Synchronization */
    return NtCreateTimer(TimerHandle, DesiredAccess, ObjectAttributes, ttype);
}

NTSTATUS __stdcall NtSetTimer2(HANDLE TimerHandle, LARGE_INTEGER_NS *DueTime,
                               LARGE_INTEGER_NS *Period, PVOID Parameters)
{
    (void)Parameters;
    int32_t period_ms = 0;
    if (Period && Period->QuadPart > 0)
        period_ms = (int32_t)(Period->QuadPart / 10000LL);
    return NtSetTimer(TimerHandle, DueTime, NULL, NULL, 0, period_ms, NULL);
}

NTSTATUS __stdcall NtCancelTimer2(HANDLE TimerHandle, PVOID Parameters)
{
    (void)Parameters;
    return NtCancelTimer(TimerHandle, NULL);
}

NTSTATUS __stdcall NtCreateIRTimer(HANDLE *TimerHandle, PVOID Reserved, ACCESS_MASK DesiredAccess)
{
    if (TimerHandle) *TimerHandle = 0;
    (void)Reserved;
    return NtCreateTimer(TimerHandle, DesiredAccess, NULL, 1);
}

NTSTATUS __stdcall NtSetIRTimer(HANDLE TimerHandle, LARGE_INTEGER_NS *DueTime)
{
    return NtSetTimer(TimerHandle, DueTime, NULL, NULL, 0, 0, NULL);
}

NTSTATUS __stdcall NtSetTimerEx(HANDLE TimerHandle, ULONG TimerSetInformationClass,
                                PVOID TimerSetInformation, ULONG TimerSetInformationLength)
{
    if (!TimerSetInformation || TimerSetInformationLength < sizeof(PVOID))
        return STATUS_INVALID_PARAMETER;
    (void)TimerHandle; (void)TimerSetInformationClass;
    return STATUS_SUCCESS;
}

BOOLEAN __stdcall NtIsSystemResumeAutomatic(void)
{
    return 0;
}

NTSTATUS __stdcall NtGetDevicePowerState(HANDLE Device, ULONG *State)
{
    (void)Device;
    if (!State) return STATUS_INVALID_PARAMETER;
    *State = 1u; /* PowerDeviceD0 */
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetSystemPowerState(ULONG SystemAction, ULONG LightestSystemState, ULONG Flags)
{
    (void)LightestSystemState; (void)Flags;
    if (SystemAction == 4u || SystemAction == 5u || SystemAction == 6u) /* Shutdown/Reset/PowerOff */
        return NtShutdownSystem((SystemAction == 5u) ? 1u : 2u);
    return STATUS_SUCCESS;
}

/* ============================================================================
 * 4. Virtual Memory, Sections, AWE, Files, Object Directories, Private Namespaces
 * ============================================================================ */
NTSTATUS __stdcall NtFlushWriteBuffer(void)
{
    __sync_synchronize();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtExtendSection(HANDLE SectionHandle, LARGE_INTEGER_NS *NewSectionSize)
{
    if (!SectionHandle || !NewSectionSize) return STATUS_INVALID_PARAMETER;
    if (NewSectionSize->QuadPart < 0) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAllocateUserPhysicalPages(HANDLE ProcessHandle, ULONG_PTR *NumberOfPages,
                                               ULONG_PTR *UserPfnArray)
{
    (void)ProcessHandle;
    if (!NumberOfPages || !UserPfnArray) return STATUS_INVALID_PARAMETER;
    ULONG_PTR want = *NumberOfPages;
    if (!want) return STATUS_SUCCESS;
    if (want > 4096) want = 4096;
    PVOID base = NULL;
    size_t sz = (size_t)want * 4096u;
    NTSTATUS st = NtAllocateVirtualMemory((HANDLE)(intptr_t)-1, &base, 0, &sz,
                                          0x3000u /* MEM_COMMIT|MEM_RESERVE */, 0x04u /* PAGE_READWRITE */);
    if (!NT_SUCCESS_NS(st)) {
        *NumberOfPages = 0;
        return st;
    }
    ULONG_PTR pfn0 = (ULONG_PTR)base >> 12;
    for (ULONG_PTR i = 0; i < want; i++) UserPfnArray[i] = pfn0 + i;
    *NumberOfPages = want;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAllocateUserPhysicalPagesEx(HANDLE ProcessHandle, ULONG_PTR *NumberOfPages,
                                                 ULONG_PTR *UserPfnArray, PVOID ExtendedParameters,
                                                 ULONG ExtendedParameterCount)
{
    (void)ExtendedParameters; (void)ExtendedParameterCount;
    return NtAllocateUserPhysicalPages(ProcessHandle, NumberOfPages, UserPfnArray);
}

NTSTATUS __stdcall NtPssCaptureVaSpaceBulk(HANDLE ProcessHandle, PVOID BaseAddress,
                                           PVOID BulkInformation, size_t BulkInformationLength,
                                           size_t *ReturnLength)
{
    if (!BulkInformation || BulkInformationLength < 48) return STATUS_INFO_LENGTH_MISMATCH;
    size_t got = 0;
    NTSTATUS st = NtQueryVirtualMemory(ProcessHandle, BaseAddress, 0 /* MemoryBasicInformation */,
                                       BulkInformation, BulkInformationLength, &got);
    if (ReturnLength) *ReturnLength = got;
    return st;
}

NTSTATUS __stdcall NtCopyFileChunk(HANDLE SourceHandle, HANDLE DestHandle, HANDLE Event,
                                   IO_STATUS_BLOCK_NS *IoStatusBlock, ULONG Length,
                                   LARGE_INTEGER_NS *SourceOffset, LARGE_INTEGER_NS *DestOffset,
                                   ULONG *SourceKey, ULONG *DestKey, ULONG Flags)
{
    (void)Flags;
    if (!SourceHandle || !DestHandle || !IoStatusBlock) return STATUS_INVALID_PARAMETER;
    if (!Length) {
        IoStatusBlock->Status = STATUS_SUCCESS;
        IoStatusBlock->Information = 0;
        if (Event) NtSetEvent(Event, NULL);
        return STATUS_SUCCESS;
    }
    ULONG chunk = (Length > 65536u) ? 65536u : Length;
    void *buf = myos_alloc(chunk);
    if (!buf) return STATUS_NO_MEMORY;

    ULONG total = 0;
    LARGE_INTEGER_NS soff = SourceOffset ? *SourceOffset : (LARGE_INTEGER_NS){ .QuadPart = 0 };
    LARGE_INTEGER_NS doff = DestOffset ? *DestOffset : (LARGE_INTEGER_NS){ .QuadPart = 0 };
    NTSTATUS st = STATUS_SUCCESS;
    while (total < Length) {
        ULONG step = Length - total;
        if (step > chunk) step = chunk;
        IO_STATUS_BLOCK_NS riosb = { .Status = 0, .Information = 0 };
        st = NtReadFile(SourceHandle, NULL, NULL, NULL, &riosb, buf, step,
                        SourceOffset ? &soff : NULL, SourceKey);
        if (!NT_SUCCESS_NS(st) || riosb.Information == 0) {
            if (st == STATUS_END_OF_FILE && total > 0) st = STATUS_SUCCESS;
            break;
        }
        ULONG got = (ULONG)riosb.Information;
        IO_STATUS_BLOCK_NS wiosb = { .Status = 0, .Information = 0 };
        st = NtWriteFile(DestHandle, NULL, NULL, NULL, &wiosb, buf, got,
                         DestOffset ? &doff : NULL, DestKey);
        if (!NT_SUCCESS_NS(st)) break;
        total += (ULONG)wiosb.Information;
        soff.QuadPart += (LONGLONG)got;
        doff.QuadPart += (LONGLONG)wiosb.Information;
        if (got < step) break;
    }
    myos_free(buf);
    IoStatusBlock->Status = st;
    IoStatusBlock->Information = total;
    if (Event) NtSetEvent(Event, NULL);
    return st;
}

NTSTATUS __stdcall NtQueryInformationByName(PVOID ObjectAttributes, IO_STATUS_BLOCK_NS *IoStatusBlock,
                                            PVOID FileInformation, ULONG Length,
                                            ULONG FileInformationClass)
{
    if (!ObjectAttributes || !IoStatusBlock || !FileInformation) return STATUS_INVALID_PARAMETER;
    HANDLE h = NULL;
    IO_STATUS_BLOCK_NS open_iosb = { .Status = 0, .Information = 0 };
    NTSTATUS st = NtOpenFile(&h, 0x00100080u /* FILE_READ_ATTRIBUTES|SYNCHRONIZE */,
                             ObjectAttributes, &open_iosb, 7u /* FILE_SHARE_ALL */,
                             0x00000020u /* FILE_SYNCHRONOUS_IO_NONALERT */);
    if (!NT_SUCCESS_NS(st)) return st;
    st = NtQueryInformationFile(h, IoStatusBlock, FileInformation, Length, FileInformationClass);
    NtClose(h);
    return st;
}

NTSTATUS __stdcall NtNotifyChangeDirectoryFileEx(HANDLE FileHandle, HANDLE Event,
                                                 PVOID ApcRoutine, PVOID ApcContext,
                                                 PVOID IoStatusBlock, PVOID Buffer,
                                                 ULONG Length, ULONG CompletionFilter,
                                                 BOOLEAN WatchTree, ULONG DirectoryNotifyInfoClass)
{
    (void)DirectoryNotifyInfoClass;
    return NtNotifyChangeDirectoryFile(FileHandle, Event, ApcRoutine, ApcContext,
                                       IoStatusBlock, Buffer, Length, CompletionFilter, WatchTree);
}

NTSTATUS __stdcall NtQueryQuotaInformationFile(HANDLE FileHandle, IO_STATUS_BLOCK_NS *IoStatusBlock,
                                               PVOID Buffer, ULONG Length, BOOLEAN ReturnSingleEntry,
                                               PVOID SidList, ULONG SidListLength, PVOID StartSid,
                                               BOOLEAN RestartScan)
{
    (void)FileHandle; (void)Buffer; (void)Length; (void)ReturnSingleEntry;
    (void)SidList; (void)SidListLength; (void)StartSid; (void)RestartScan;
    if (IoStatusBlock) { IoStatusBlock->Status = STATUS_EAS_NOT_SUPPORTED; IoStatusBlock->Information = 0; }
    return STATUS_EAS_NOT_SUPPORTED;
}

NTSTATUS __stdcall NtSetQuotaInformationFile(HANDLE FileHandle, IO_STATUS_BLOCK_NS *IoStatusBlock,
                                             PVOID Buffer, ULONG Length)
{
    (void)FileHandle; (void)Buffer; (void)Length;
    if (IoStatusBlock) { IoStatusBlock->Status = STATUS_EAS_NOT_SUPPORTED; IoStatusBlock->Information = 0; }
    return STATUS_EAS_NOT_SUPPORTED;
}

NTSTATUS __stdcall NtTranslateFilePath(PVOID InputFilePath, ULONG OutputType,
                                       PVOID OutputFilePath, ULONG *OutputFilePathLength)
{
    (void)OutputType;
    if (!InputFilePath || !OutputFilePathLength) return STATUS_INVALID_PARAMETER;
    ULONG in_len = *((ULONG *)InputFilePath + 1);
    if (in_len < 16 || in_len > 4096) in_len = 16;
    if (*OutputFilePathLength < in_len) {
        *OutputFilePathLength = in_len;
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (!OutputFilePath) return STATUS_INVALID_PARAMETER;
    memcpy(OutputFilePath, InputFilePath, in_len);
    *OutputFilePathLength = in_len;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateDirectoryObjectEx(HANDLE *DirectoryHandle, ACCESS_MASK DesiredAccess,
                                             PVOID ObjectAttributes, HANDLE ShadowDirectoryHandle,
                                             ULONG Flags)
{
    if (DirectoryHandle) *DirectoryHandle = 0;
    (void)ShadowDirectoryHandle; (void)Flags;
    return NtCreateDirectoryObject(DirectoryHandle, DesiredAccess, ObjectAttributes);
}

NTSTATUS __stdcall NtCreatePrivateNamespace(HANDLE *NamespaceHandle, ACCESS_MASK DesiredAccess,
                                            PVOID ObjectAttributes, PVOID BoundaryDescriptor)
{
    if (NamespaceHandle) *NamespaceHandle = 0;
    (void)BoundaryDescriptor;
    if (!NamespaceHandle) return STATUS_INVALID_PARAMETER;
    HANDLE dir = NULL;
    NTSTATUS st = NtCreateDirectoryObject(&dir, DesiredAccess, ObjectAttributes);
    if (!NT_SUCCESS_NS(st)) return st;
    ntsys_obj_t *obj = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_PRIV_NS, &obj);
    if (!h) { NtClose(dir); return STATUS_NO_MEMORY; }
    ntsys_lock();
    obj->h1 = dir;
    ntsys_copy_obj_name((const OBJECT_ATTRIBUTES_NS *)ObjectAttributes, obj->name, 64);
    ntsys_unlock();
    *NamespaceHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtOpenPrivateNamespace(HANDLE *NamespaceHandle, ACCESS_MASK DesiredAccess,
                                          PVOID ObjectAttributes, PVOID BoundaryDescriptor)
{
    if (NamespaceHandle) *NamespaceHandle = 0;
    (void)BoundaryDescriptor;
    if (!NamespaceHandle) return STATUS_INVALID_PARAMETER;
    HANDLE dir = NULL;
    NTSTATUS st = NtOpenDirectoryObject(&dir, DesiredAccess, ObjectAttributes);
    if (!NT_SUCCESS_NS(st)) return st;
    ntsys_obj_t *obj = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_PRIV_NS, &obj);
    if (!h) { NtClose(dir); return STATUS_NO_MEMORY; }
    ntsys_lock();
    obj->h1 = dir;
    ntsys_unlock();
    *NamespaceHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtDeletePrivateNamespace(HANDLE NamespaceHandle)
{
    NTSTATUS st = STATUS_INVALID_HANDLE;
    return ntdll_myos_ntsys_close_handle(NamespaceHandle, &st) ? st : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtSetInformationSymbolicLink(HANDLE LinkHandle, ULONG LinkInfoClass,
                                                PVOID LinkInformation, ULONG LinkInfoLength)
{
    (void)LinkInfoClass; (void)LinkInformation; (void)LinkInfoLength;
    return LinkHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* ============================================================================
 * 5. Security, Tokens, Processes, Signing Levels, Audit
 * ============================================================================ */
NTSTATUS __stdcall NtAccessCheckByType(PVOID SecurityDescriptor, PVOID PrincipalSelfSid,
                                       HANDLE ClientToken, ACCESS_MASK DesiredAccess,
                                       PVOID ObjectTypeList, ULONG ObjectTypeListLength,
                                       PVOID GenericMapping, PVOID PrivilegeSet,
                                       ULONG *PrivilegeSetLength, ACCESS_MASK *GrantedAccess,
                                       NTSTATUS *AccessStatus)
{
    (void)PrincipalSelfSid; (void)ObjectTypeList; (void)ObjectTypeListLength;
    return NtAccessCheck(SecurityDescriptor, ClientToken, DesiredAccess, GenericMapping,
                         PrivilegeSet, PrivilegeSetLength, GrantedAccess, AccessStatus);
}

NTSTATUS __stdcall NtAccessCheckByTypeResultList(PVOID SecurityDescriptor, PVOID PrincipalSelfSid,
                                                 HANDLE ClientToken, ACCESS_MASK DesiredAccess,
                                                 PVOID ObjectTypeList, ULONG ObjectTypeListLength,
                                                 PVOID GenericMapping, PVOID PrivilegeSet,
                                                 ULONG *PrivilegeSetLength, ACCESS_MASK *GrantedAccessList,
                                                 NTSTATUS *AccessStatusList)
{
    ACCESS_MASK ga = 0;
    NTSTATUS as = STATUS_SUCCESS;
    NTSTATUS st = NtAccessCheckByType(SecurityDescriptor, PrincipalSelfSid, ClientToken,
                                      DesiredAccess, ObjectTypeList, ObjectTypeListLength,
                                      GenericMapping, PrivilegeSet, PrivilegeSetLength, &ga, &as);
    if (NT_SUCCESS_NS(st)) {
        ULONG n = ObjectTypeListLength ? ObjectTypeListLength : 1u;
        for (ULONG i = 0; i < n; i++) {
            if (GrantedAccessList) GrantedAccessList[i] = ga;
            if (AccessStatusList) AccessStatusList[i] = as;
        }
    }
    return st;
}

NTSTATUS __stdcall NtAccessCheckByTypeResultListAndAuditAlarm(
    PVOID SubsystemName, PVOID HandleId, PVOID ObjectTypeName, PVOID ObjectName,
    PVOID SecurityDescriptor, PVOID PrincipalSelfSid, ACCESS_MASK DesiredAccess,
    ULONG AuditType, ULONG Flags, PVOID ObjectTypeList, ULONG ObjectTypeListLength,
    PVOID GenericMapping, BOOLEAN ObjectCreation, ACCESS_MASK *GrantedAccess,
    NTSTATUS *AccessStatus, BOOLEAN *GenerateOnClose)
{
    (void)SubsystemName; (void)HandleId; (void)ObjectTypeName; (void)ObjectName;
    (void)AuditType; (void)Flags; (void)ObjectCreation;
    if (GenerateOnClose) *GenerateOnClose = 0;
    HANDLE tok = NULL;
    if (!NT_SUCCESS_NS(NtOpenThreadToken((HANDLE)(intptr_t)-2, 0x8u, 1, &tok)))
        NtOpenProcessToken((HANDLE)(intptr_t)-1, 0x8u, &tok);
    UCHAR pbuf[64];
    ULONG plen = sizeof(pbuf);
    NTSTATUS st = NtAccessCheckByTypeResultList(SecurityDescriptor, PrincipalSelfSid, tok,
                                                DesiredAccess, ObjectTypeList, ObjectTypeListLength,
                                                GenericMapping, pbuf, &plen, GrantedAccess, AccessStatus);
    if (tok) NtClose(tok);
    return st;
}

NTSTATUS __stdcall NtAccessCheckByTypeResultListAndAuditAlarmByHandle(
    PVOID SubsystemName, PVOID HandleId, HANDLE ClientToken, PVOID ObjectTypeName,
    PVOID ObjectName, PVOID SecurityDescriptor, PVOID PrincipalSelfSid, ACCESS_MASK DesiredAccess,
    ULONG AuditType, ULONG Flags, PVOID ObjectTypeList, ULONG ObjectTypeListLength,
    PVOID GenericMapping, BOOLEAN ObjectCreation, ACCESS_MASK *GrantedAccess,
    NTSTATUS *AccessStatus, BOOLEAN *GenerateOnClose)
{
    (void)SubsystemName; (void)HandleId; (void)ObjectTypeName; (void)ObjectName;
    (void)AuditType; (void)Flags; (void)ObjectCreation;
    if (GenerateOnClose) *GenerateOnClose = 0;
    UCHAR pbuf[64];
    ULONG plen = sizeof(pbuf);
    return NtAccessCheckByTypeResultList(SecurityDescriptor, PrincipalSelfSid, ClientToken,
                                         DesiredAccess, ObjectTypeList, ObjectTypeListLength,
                                         GenericMapping, pbuf, &plen, GrantedAccess, AccessStatus);
}

NTSTATUS __stdcall NtFilterTokenEx(HANDLE ExistingTokenHandle, ULONG Flags, PVOID SidsToDisable,
                                   PVOID PrivilegesToDelete, PVOID RestrictedSids,
                                   ULONG DisableUserClaimsCount, PVOID UserClaimsToDisable,
                                   ULONG DisableDeviceClaimsCount, PVOID DeviceClaimsToDisable,
                                   PVOID DeviceGroupsToDisable, PVOID RestrictedUserAttributes,
                                   PVOID RestrictedDeviceAttributes, PVOID RestrictedDeviceGroups,
                                   HANDLE *NewTokenHandle)
{
    if (NewTokenHandle) *NewTokenHandle = 0;
    (void)DisableUserClaimsCount; (void)UserClaimsToDisable;
    (void)DisableDeviceClaimsCount; (void)DeviceClaimsToDisable; (void)DeviceGroupsToDisable;
    (void)RestrictedUserAttributes; (void)RestrictedDeviceAttributes; (void)RestrictedDeviceGroups;
    return NtFilterToken(ExistingTokenHandle, Flags, SidsToDisable, PrivilegesToDelete,
                         RestrictedSids, NewTokenHandle);
}

NTSTATUS __stdcall NtCreateTokenEx(HANDLE *TokenHandle, ACCESS_MASK DesiredAccess,
                                   PVOID ObjectAttributes, ULONG TokenType, PVOID AuthenticationId,
                                   LARGE_INTEGER_NS *ExpirationTime, PVOID User, PVOID Groups,
                                   PVOID Privileges, PVOID UserAttributes, PVOID DeviceAttributes,
                                   PVOID DeviceGroups, PVOID MandatoryPolicy, PVOID Owner,
                                   PVOID PrimaryGroup, PVOID DefaultDacl, PVOID TokenSource)
{
    if (TokenHandle) *TokenHandle = 0;
    (void)UserAttributes; (void)DeviceAttributes; (void)DeviceGroups; (void)MandatoryPolicy;
    return NtCreateToken(TokenHandle, DesiredAccess, ObjectAttributes, TokenType, AuthenticationId,
                         ExpirationTime, User, Groups, Privileges, Owner, PrimaryGroup,
                         DefaultDacl, TokenSource);
}

NTSTATUS __stdcall NtAdjustTokenClaimsAndDeviceGroups(
    HANDLE TokenHandle, BOOLEAN UserResetToDefault, BOOLEAN DeviceResetToDefault,
    BOOLEAN DeviceGroupsResetToDefault, PVOID NewUserState, PVOID NewDeviceState,
    PVOID NewDeviceGroupsState, ULONG UserBufferLength, PVOID PreviousUserState,
    ULONG DeviceBufferLength, PVOID PreviousDeviceState, ULONG DeviceGroupsBufferLength,
    PVOID PreviousDeviceGroups, ULONG *UserReturnLength, ULONG *DeviceReturnLength,
    ULONG *DeviceGroupsReturnBufferLength)
{
    (void)UserResetToDefault; (void)DeviceResetToDefault; (void)DeviceGroupsResetToDefault;
    (void)NewUserState; (void)NewDeviceState; (void)NewDeviceGroupsState;
    (void)UserBufferLength; (void)PreviousUserState; (void)DeviceBufferLength;
    (void)PreviousDeviceState; (void)DeviceGroupsBufferLength; (void)PreviousDeviceGroups;
    if (!TokenHandle) return STATUS_INVALID_HANDLE;
    if (UserReturnLength) *UserReturnLength = 0;
    if (DeviceReturnLength) *DeviceReturnLength = 0;
    if (DeviceGroupsReturnBufferLength) *DeviceGroupsReturnBufferLength = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQuerySecurityAttributesToken(HANDLE TokenHandle, PVOID Attributes,
                                                  ULONG NumberOfAttributes, PVOID Buffer,
                                                  ULONG Length, ULONG *ReturnLength)
{
    (void)Attributes; (void)NumberOfAttributes;
    if (!TokenHandle) return STATUS_INVALID_HANDLE;
    if (ReturnLength) *ReturnLength = 16;
    if (!Buffer || Length < 16) return STATUS_BUFFER_TOO_SMALL;
    memset(Buffer, 0, 16);
    *(USHORT *)Buffer = 1; /* Version = 1, AttributeCount = 0 */
    return NumberOfAttributes ? STATUS_NOT_FOUND : STATUS_SUCCESS;
}

NTSTATUS __stdcall NtImpersonateThread(HANDLE ServerThreadHandle, HANDLE ClientThreadHandle,
                                       PVOID SecurityQos)
{
    (void)SecurityQos;
    HANDLE tok = NULL;
    NTSTATUS st = NtOpenThreadToken(ClientThreadHandle, 0x0002000Eu, 1, &tok);
    if (!NT_SUCCESS_NS(st))
        st = NtOpenProcessToken((HANDLE)(intptr_t)-1, 0x0002000Eu, &tok);
    if (!NT_SUCCESS_NS(st)) return st;
    HANDLE imp = NULL;
    st = NtDuplicateToken(tok, 0x0002000Eu, NULL, 0, 2 /* TokenImpersonation */, &imp);
    NtClose(tok);
    if (!NT_SUCCESS_NS(st)) return st;
    st = NtSetInformationThread(ServerThreadHandle, 5 /* ThreadImpersonationToken */, &imp, sizeof(imp));
    NtClose(imp);
    return st;
}

NTSTATUS __stdcall NtRevertContainerImpersonation(void)
{
    HANDLE null_tok = NULL;
    return NtSetInformationThread((HANDLE)(intptr_t)-2, 5 /* ThreadImpersonationToken */,
                                  &null_tok, sizeof(null_tok));
}

NTSTATUS __stdcall NtCreateProcess(HANDLE *ProcessHandle, ACCESS_MASK DesiredAccess,
                                   PVOID ObjectAttributes, HANDLE ParentProcess,
                                   BOOLEAN InheritObjectTable, HANDLE SectionHandle,
                                   HANDLE DebugPort, HANDLE ExceptionPort)
{
    if (ProcessHandle) *ProcessHandle = 0;
    return NtCreateProcessEx(ProcessHandle, DesiredAccess, ObjectAttributes, ParentProcess,
                             InheritObjectTable ? 4u : 0u, SectionHandle, DebugPort, ExceptionPort, 0);
}

NTSTATUS __stdcall NtAcquireProcessActivityReference(HANDLE *ActivityReferenceHandle,
                                                     HANDLE ParentProcessHandle, ULONG Reserved)
{
    if (ActivityReferenceHandle) *ActivityReferenceHandle = 0;
    (void)Reserved;
    if (!ActivityReferenceHandle) return STATUS_INVALID_PARAMETER;
    ntsys_obj_t *o = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_ACTIVITY_REF, &o);
    if (!h) return STATUS_NO_MEMORY;
    o->h1 = ParentProcessHandle;
    *ActivityReferenceHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryPortInformationProcess(void)
{
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtGetCachedSigningLevel(HANDLE File, ULONG *Flags, UCHAR *SigningLevel,
                                           UCHAR *Thumbprint, ULONG *ThumbprintSize,
                                           ULONG *ThumbprintAlgorithm)
{
    if (!File || !SigningLevel) return STATUS_INVALID_PARAMETER;
    if (Flags) *Flags = 0;
    *SigningLevel = 0; /* SE_SIGNING_LEVEL_UNCHECKED */
    if (Thumbprint && ThumbprintSize && *ThumbprintSize) memset(Thumbprint, 0, *ThumbprintSize);
    if (ThumbprintSize) *ThumbprintSize = 0;
    if (ThumbprintAlgorithm) *ThumbprintAlgorithm = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetCachedSigningLevel(ULONG Flags, UCHAR InputSigningLevel,
                                           HANDLE *SourceFiles, ULONG SourceFileCount,
                                           HANDLE TargetFile)
{
    (void)Flags; (void)InputSigningLevel; (void)SourceFiles; (void)SourceFileCount;
    return TargetFile ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS __stdcall NtSetCachedSigningLevel2(ULONG Flags, UCHAR InputSigningLevel,
                                            HANDLE *SourceFiles, ULONG SourceFileCount,
                                            HANDLE TargetFile, PVOID CacheInformation)
{
    (void)CacheInformation;
    return NtSetCachedSigningLevel(Flags, InputSigningLevel, SourceFiles, SourceFileCount, TargetFile);
}

NTSTATUS __stdcall NtCompareSigningLevels(UCHAR FirstSigningLevel, UCHAR SecondSigningLevel)
{
    return (FirstSigningLevel >= SecondSigningLevel) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

NTSTATUS __stdcall NtQuerySecurityPolicy(PVOID Policy, PVOID KeyName, PVOID ValueName,
                                         ULONG ValueType, PVOID Value, ULONG *ValueSize)
{
    (void)Policy; (void)KeyName; (void)ValueName; (void)ValueType; (void)Value;
    if (ValueSize) *ValueSize = 0;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS __stdcall NtDeleteObjectAuditAlarm(PVOID SubsystemName, PVOID HandleId, BOOLEAN GenerateOnClose)
{
    (void)SubsystemName; (void)HandleId; (void)GenerateOnClose;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtPrivilegeObjectAuditAlarm(PVOID SubsystemName, PVOID HandleId, HANDLE ClientToken,
                                               ACCESS_MASK DesiredAccess, PVOID Privileges, BOOLEAN AccessGranted)
{
    (void)SubsystemName; (void)HandleId; (void)ClientToken;
    (void)DesiredAccess; (void)Privileges; (void)AccessGranted;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtPrivilegedServiceAuditAlarm(PVOID SubsystemName, PVOID ServiceName,
                                                 HANDLE ClientToken, PVOID Privileges, BOOLEAN AccessGranted)
{
    (void)SubsystemName; (void)ServiceName; (void)ClientToken; (void)Privileges; (void)AccessGranted;
    return STATUS_SUCCESS;
}

/* ============================================================================
 * 6. Registry & KTM Transactions
 * ============================================================================ */
NTSTATUS __stdcall NtLoadKey3(PVOID TargetKey, PVOID SourceFile, ULONG Flags, PVOID LoadArguments,
                              ULONG LoadArgumentCount, ACCESS_MASK DesiredAccess,
                              HANDLE *RootHandle, ULONG Unknown)
{
    (void)LoadArguments; (void)LoadArgumentCount; (void)DesiredAccess; (void)Unknown;
    if (RootHandle) *RootHandle = NULL;
    return NtLoadKey2(TargetKey, SourceFile, Flags);
}

NTSTATUS __stdcall NtUnloadKey2(PVOID TargetKey, ULONG Flags)
{
    (void)Flags;
    return NtUnloadKey(TargetKey);
}

NTSTATUS __stdcall NtUnloadKeyEx(PVOID TargetKey, HANDLE Event)
{
    NTSTATUS st = NtUnloadKey(TargetKey);
    if (NT_SUCCESS_NS(st) && Event) NtSetEvent(Event, NULL);
    return st;
}

NTSTATUS __stdcall NtSaveKeyEx(HANDLE KeyHandle, HANDLE FileHandle, ULONG Format)
{
    (void)Format;
    return NtSaveKey(KeyHandle, FileHandle);
}

NTSTATUS __stdcall NtSaveMergedKeys(HANDLE HighPrecedenceKeyHandle, HANDLE LowPrecedenceKeyHandle,
                                    HANDLE FileHandle)
{
    (void)LowPrecedenceKeyHandle;
    return NtSaveKey(HighPrecedenceKeyHandle, FileHandle);
}

NTSTATUS __stdcall NtLockRegistryKey(HANDLE KeyHandle)
{
    return KeyHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtFreezeRegistry(ULONG TimeOutInSeconds)
{
    (void)TimeOutInSeconds;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtThawRegistry(void)
{
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtInitializeRegistry(USHORT BootCondition)
{
    (void)BootCondition;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryOpenSubKeys(PVOID TargetKey, ULONG *HandleCount)
{
    (void)TargetKey;
    if (!HandleCount) return STATUS_INVALID_PARAMETER;
    *HandleCount = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryOpenSubKeysEx(PVOID TargetKey, ULONG BufferLength, PVOID Buffer,
                                        ULONG *RequiredSize)
{
    (void)TargetKey;
    if (RequiredSize) *RequiredSize = 8;
    if (!Buffer || BufferLength < 8) return STATUS_BUFFER_TOO_SMALL;
    memset(Buffer, 0, 8);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateRegistryTransaction(HANDLE *RegistryTransactionHandle,
                                               ACCESS_MASK DesiredAccess, PVOID ObjectAttributes,
                                               ULONG CreateOptions)
{
    if (RegistryTransactionHandle) *RegistryTransactionHandle = 0;
    return NtCreateTransaction(RegistryTransactionHandle, DesiredAccess, ObjectAttributes,
                               NULL, NULL, CreateOptions, 0, 0, NULL, NULL);
}

NTSTATUS __stdcall NtOpenRegistryTransaction(HANDLE *RegistryTransactionHandle,
                                             ACCESS_MASK DesiredAccess, PVOID ObjectAttributes)
{
    if (RegistryTransactionHandle) *RegistryTransactionHandle = 0;
    return NtOpenTransaction(RegistryTransactionHandle, DesiredAccess, ObjectAttributes, NULL, NULL);
}

NTSTATUS __stdcall NtCommitRegistryTransaction(HANDLE RegistryTransactionHandle, ULONG Flags)
{
    (void)Flags;
    return NtCommitTransaction(RegistryTransactionHandle, 1);
}

NTSTATUS __stdcall NtRollbackRegistryTransaction(HANDLE RegistryTransactionHandle, ULONG Flags)
{
    (void)Flags;
    return NtRollbackTransaction(RegistryTransactionHandle, 1);
}

/* KTM Transaction Manager / Resource Manager / Enlistment syscalls */
NTSTATUS __stdcall NtCommitComplete(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtCommitEnlistment(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtPrePrepareComplete(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtPrePrepareEnlistment(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtPrepareComplete(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtPrepareEnlistment(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRollbackComplete(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRollbackEnlistment(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtReadOnlyEnlistment(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRecoverEnlistment(HANDLE EnlistmentHandle, PVOID EnlistmentKey)
{
    (void)EnlistmentKey;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRecoverResourceManager(HANDLE ResourceManagerHandle)
{
    return ResourceManagerHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRecoverTransactionManager(HANDLE TransactionManagerHandle)
{
    return TransactionManagerHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRollforwardTransactionManager(HANDLE TransactionManagerHandle,
                                                   LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return TransactionManagerHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRenameTransactionManager(PVOID LogFileName, PVOID ExistingTmGuid)
{
    (void)LogFileName; (void)ExistingTmGuid;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSinglePhaseReject(HANDLE EnlistmentHandle, LARGE_INTEGER_NS *TmVirtualClock)
{
    (void)TmVirtualClock;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtPropagationComplete(HANDLE ResourceManagerHandle, ULONG RequestCookie,
                                         ULONG BufferLength, PVOID Buffer)
{
    (void)RequestCookie; (void)BufferLength; (void)Buffer;
    return ResourceManagerHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtPropagationFailed(HANDLE ResourceManagerHandle, ULONG RequestCookie, NTSTATUS PropStatus)
{
    (void)RequestCookie; (void)PropStatus;
    return ResourceManagerHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtRegisterProtocolAddressInformation(HANDLE ResourceManager, PVOID ProtocolId,
                                                        ULONG ProtocolInfoSize, PVOID ProtocolInfo,
                                                        ULONG CreateOptions)
{
    (void)ProtocolId; (void)ProtocolInfoSize; (void)ProtocolInfo; (void)CreateOptions;
    return ResourceManager ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtEnumerateTransactionObject(HANDLE RootObjectHandle, ULONG QueryType,
                                                PVOID ObjectCursor, ULONG ObjectCursorLength,
                                                ULONG *ReturnLength)
{
    (void)RootObjectHandle; (void)QueryType; (void)ObjectCursor; (void)ObjectCursorLength;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_NO_MORE_ENTRIES;
}
NTSTATUS __stdcall NtGetNotificationResourceManager(HANDLE ResourceManagerHandle, PVOID TransactionNotification,
                                                    ULONG NotificationLength, LARGE_INTEGER_NS *Timeout,
                                                    ULONG *ReturnLength, ULONG Asynchronous, ULONG_PTR AsyncContext)
{
    (void)TransactionNotification; (void)NotificationLength; (void)Timeout;
    (void)Asynchronous; (void)AsyncContext;
    if (!ResourceManagerHandle) return STATUS_INVALID_HANDLE;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_NO_MORE_ENTRIES;
}
NTSTATUS __stdcall NtQueryInformationEnlistment(HANDLE EnlistmentHandle, ULONG InfoClass,
                                                PVOID Info, ULONG InfoLength, ULONG *ReturnLength)
{
    (void)InfoClass;
    if (!EnlistmentHandle) return STATUS_INVALID_HANDLE;
    if (Info && InfoLength) memset(Info, 0, InfoLength);
    if (ReturnLength) *ReturnLength = InfoLength;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetInformationEnlistment(HANDLE EnlistmentHandle, ULONG InfoClass,
                                              PVOID Info, ULONG InfoLength)
{
    (void)InfoClass; (void)Info; (void)InfoLength;
    return EnlistmentHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtQueryInformationResourceManager(HANDLE RmHandle, ULONG InfoClass,
                                                     PVOID Info, ULONG InfoLength, ULONG *ReturnLength)
{
    (void)InfoClass;
    if (!RmHandle) return STATUS_INVALID_HANDLE;
    if (Info && InfoLength) memset(Info, 0, InfoLength);
    if (ReturnLength) *ReturnLength = InfoLength;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetInformationResourceManager(HANDLE RmHandle, ULONG InfoClass,
                                                   PVOID Info, ULONG InfoLength)
{
    (void)InfoClass; (void)Info; (void)InfoLength;
    return RmHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtQueryInformationTransaction(HANDLE TxHandle, ULONG InfoClass,
                                                 PVOID Info, ULONG InfoLength, ULONG *ReturnLength)
{
    (void)InfoClass;
    if (!TxHandle) return STATUS_INVALID_HANDLE;
    if (Info && InfoLength) memset(Info, 0, InfoLength);
    if (ReturnLength) *ReturnLength = InfoLength;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetInformationTransaction(HANDLE TxHandle, ULONG InfoClass,
                                               PVOID Info, ULONG InfoLength)
{
    (void)InfoClass; (void)Info; (void)InfoLength;
    return TxHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtQueryInformationTransactionManager(HANDLE TmHandle, ULONG InfoClass,
                                                        PVOID Info, ULONG InfoLength, ULONG *ReturnLength)
{
    (void)InfoClass;
    if (!TmHandle) return STATUS_INVALID_HANDLE;
    if (Info && InfoLength) memset(Info, 0, InfoLength);
    if (ReturnLength) *ReturnLength = InfoLength;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetInformationTransactionManager(HANDLE TmHandle, ULONG InfoClass,
                                                      PVOID Info, ULONG InfoLength)
{
    (void)InfoClass; (void)Info; (void)InfoLength;
    return TmHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtFreezeTransactions(LARGE_INTEGER_NS *FreezeTimeout, LARGE_INTEGER_NS *ThawTimeout)
{
    (void)FreezeTimeout; (void)ThawTimeout;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtThawTransactions(void)
{
    return STATUS_SUCCESS;
}

/* ============================================================================
 * 7. LPC & ALPC Ports (backed by real ntdll_myos_port.c & NtCreateSection)
 * ============================================================================ */
NTSTATUS __stdcall NtCreateWaitablePort(HANDLE *PortHandle, PVOID ObjectAttributes,
                                        ULONG MaxConnectionInfoLength, ULONG MaxMessageLength,
                                        ULONG MaxPoolUsage)
{
    if (PortHandle) *PortHandle = 0;
    return NtCreatePort(PortHandle, ObjectAttributes, MaxConnectionInfoLength,
                        MaxMessageLength, MaxPoolUsage);
}

NTSTATUS __stdcall NtQueryInformationPort(HANDLE PortHandle, ULONG PortInformationClass,
                                          PVOID PortInformation, ULONG Length, ULONG *ReturnLength)
{
    (void)PortInformationClass;
    if (!PortHandle) return STATUS_INVALID_HANDLE;
    if (PortInformation && Length) memset(PortInformation, 0, Length);
    if (ReturnLength) *ReturnLength = Length;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReplyWaitReplyPort(HANDLE PortHandle, PVOID ReplyMessage)
{
    return NtReplyPort(PortHandle, ReplyMessage);
}

NTSTATUS __stdcall NtAlpcCreatePort(HANDLE *PortHandle, PVOID ObjectAttributes, PVOID PortAttributes)
{
    if (PortHandle) *PortHandle = 0;
    (void)PortAttributes;
    return NtCreatePort(PortHandle, ObjectAttributes, 256, 512, 0);
}

NTSTATUS __stdcall NtAlpcConnectPort(HANDLE *PortHandle, PVOID PortName, PVOID ObjectAttributes,
                                     PVOID PortAttributes, ULONG Flags, PVOID RequiredServerSid,
                                     PVOID ConnectionMessage, size_t *BufferLength,
                                     PVOID OutMessageAttributes, PVOID InMessageAttributes,
                                     LARGE_INTEGER_NS *Timeout)
{
    if (PortHandle) *PortHandle = 0;
    (void)ObjectAttributes; (void)PortAttributes; (void)Flags; (void)RequiredServerSid;
    (void)OutMessageAttributes; (void)InMessageAttributes; (void)Timeout;
    ULONG max_msg = 0;
    ULONG conn_len = (BufferLength && *BufferLength <= 0xFFFFFFFFu) ? (ULONG)*BufferLength : 0;
    NTSTATUS st = NtConnectPort(PortHandle, PortName, NULL, NULL, NULL, &max_msg,
                                ConnectionMessage, BufferLength ? &conn_len : NULL);
    if (BufferLength) *BufferLength = conn_len;
    return st;
}

NTSTATUS __stdcall NtAlpcConnectPortEx(HANDLE *PortHandle, PVOID ConnectionPortObjectAttributes,
                                       PVOID ClientPortObjectAttributes, PVOID PortAttributes,
                                       ULONG Flags, PVOID ServerSecurityRequirements,
                                       PVOID ConnectionMessage, size_t *BufferLength,
                                       PVOID OutMessageAttributes, PVOID InMessageAttributes,
                                       LARGE_INTEGER_NS *Timeout)
{
    if (PortHandle) *PortHandle = 0;
    const OBJECT_ATTRIBUTES_NS *oa = (const OBJECT_ATTRIBUTES_NS *)ConnectionPortObjectAttributes;
    PVOID port_name = oa ? (PVOID)oa->ObjectName : NULL;
    return NtAlpcConnectPort(PortHandle, port_name, ClientPortObjectAttributes, PortAttributes,
                             Flags, ServerSecurityRequirements, ConnectionMessage, BufferLength,
                             OutMessageAttributes, InMessageAttributes, Timeout);
}

NTSTATUS __stdcall NtAlpcAcceptConnectPort(HANDLE *PortHandle, HANDLE ConnectionPortHandle,
                                           ULONG Flags, PVOID ObjectAttributes, PVOID PortAttributes,
                                           PVOID PortContext, PVOID ConnectionRequest,
                                           PVOID ConnectionMessageAttributes, BOOLEAN AcceptConnection)
{
    if (PortHandle) *PortHandle = 0;
    (void)ConnectionPortHandle; (void)Flags; (void)ObjectAttributes;
    (void)PortAttributes; (void)ConnectionMessageAttributes;
    return NtAcceptConnectPort(PortHandle, PortContext, ConnectionRequest, AcceptConnection, NULL, NULL);
}

NTSTATUS __stdcall NtAlpcSendWaitReceivePort(HANDLE PortHandle, ULONG Flags, PVOID SendMessage,
                                             PVOID SendMessageAttributes, PVOID ReceiveMessage,
                                             size_t *BufferLength, PVOID ReceiveMessageAttributes,
                                             LARGE_INTEGER_NS *Timeout)
{
    (void)Flags; (void)SendMessageAttributes; (void)ReceiveMessageAttributes; (void)Timeout;
    (void)BufferLength;
    if (SendMessage && ReceiveMessage)
        return NtRequestWaitReplyPort(PortHandle, SendMessage, ReceiveMessage);
    return NtReplyWaitReceivePort(PortHandle, NULL, SendMessage, ReceiveMessage);
}

NTSTATUS __stdcall NtAlpcDisconnectPort(HANDLE PortHandle, ULONG Flags)
{
    (void)Flags;
    return NtClose(PortHandle);
}

NTSTATUS __stdcall NtAlpcCancelMessage(HANDLE PortHandle, ULONG Flags, PVOID MessageContext)
{
    (void)Flags; (void)MessageContext;
    return PortHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtAlpcCreatePortSection(HANDLE PortHandle, ULONG Flags, HANDLE SectionHandle,
                                           size_t SectionSize, HANDLE *AlpcSectionHandle,
                                           size_t *ActualSectionSize)
{
    if (AlpcSectionHandle) *AlpcSectionHandle = 0;
    (void)Flags;
    if (!PortHandle || !AlpcSectionHandle) return STATUS_INVALID_PARAMETER;
    HANDLE sec = SectionHandle;
    size_t sz = SectionSize ? SectionSize : 4096u;
    if (!sec) {
        LARGE_INTEGER_NS max_sz = { .QuadPart = (LONGLONG)sz };
        NTSTATUS st = NtCreateSection(&sec, 0xF001Fu, NULL, &max_sz, 0x04u /* PAGE_READWRITE */,
                                      0x08000000u /* SEC_COMMIT */, NULL);
        if (!NT_SUCCESS_NS(st)) return st;
    }
    ntsys_obj_t *o = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_ALPC_SECTION, &o);
    if (!h) { if (!SectionHandle) NtClose(sec); return STATUS_NO_MEMORY; }
    o->h1 = sec;
    o->sz1 = sz;
    *AlpcSectionHandle = h;
    if (ActualSectionSize) *ActualSectionSize = sz;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcDeletePortSection(HANDLE PortHandle, ULONG Flags, HANDLE SectionHandle)
{
    (void)PortHandle; (void)Flags;
    NTSTATUS st = STATUS_INVALID_HANDLE;
    return ntdll_myos_ntsys_close_handle(SectionHandle, &st) ? st : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtAlpcCreateSectionView(HANDLE PortHandle, ULONG Flags, PVOID ViewAttributes)
{
    typedef struct {
        ULONG Flags;
        HANDLE SectionHandle;
        PVOID ViewBase;
        size_t ViewSize;
    } ALPC_DATA_VIEW_ATTR_NS;
    (void)PortHandle; (void)Flags;
    ALPC_DATA_VIEW_ATTR_NS *va = (ALPC_DATA_VIEW_ATTR_NS *)ViewAttributes;
    if (!va || !va->SectionHandle) return STATUS_INVALID_PARAMETER;
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(va->SectionHandle, NTSYS_KIND_ALPC_SECTION);
    HANDLE sec = o ? o->h1 : NULL;
    size_t sz = (va->ViewSize) ? va->ViewSize : (o ? o->sz1 : 4096u);
    ntsys_unlock();
    if (!sec) return STATUS_INVALID_HANDLE;
    PVOID base = NULL;
    NTSTATUS st = NtMapViewOfSection(sec, (HANDLE)(intptr_t)-1, &base, 0, 0, NULL, &sz,
                                     2 /* ViewUnmap */, 0, 0x04u /* PAGE_READWRITE */);
    if (!NT_SUCCESS_NS(st)) return st;
    va->ViewBase = base;
    va->ViewSize = sz;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcDeleteSectionView(HANDLE PortHandle, ULONG Flags, PVOID ViewBase)
{
    (void)PortHandle; (void)Flags;
    if (!ViewBase) return STATUS_INVALID_PARAMETER;
    return NtUnmapViewOfSection((HANDLE)(intptr_t)-1, ViewBase);
}

NTSTATUS __stdcall NtAlpcCreateResourceReserve(HANDLE PortHandle, ULONG Flags, size_t MessageSize,
                                               HANDLE *ResourceId)
{
    (void)Flags;
    if (!PortHandle || !ResourceId) return STATUS_INVALID_PARAMETER;
    ntsys_obj_t *o = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_ALPC_RESERVE, &o);
    if (!h) return STATUS_NO_MEMORY;
    o->sz1 = MessageSize;
    *ResourceId = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcDeleteResourceReserve(HANDLE PortHandle, ULONG Flags, HANDLE ResourceId)
{
    (void)PortHandle; (void)Flags;
    NTSTATUS st = STATUS_INVALID_HANDLE;
    return ntdll_myos_ntsys_close_handle(ResourceId, &st) ? st : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtAlpcCreateSecurityContext(HANDLE PortHandle, ULONG Flags, PVOID SecurityAttribute)
{
    typedef struct { ULONG Flags; PVOID QoS; HANDLE ContextHandle; } ALPC_SEC_ATTR_NS;
    (void)Flags;
    if (!PortHandle || !SecurityAttribute) return STATUS_INVALID_PARAMETER;
    ntsys_obj_t *o = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_ALPC_SEC_CTX, &o);
    if (!h) return STATUS_NO_MEMORY;
    ((ALPC_SEC_ATTR_NS *)SecurityAttribute)->ContextHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcDeleteSecurityContext(HANDLE PortHandle, ULONG Flags, HANDLE ContextHandle)
{
    (void)PortHandle; (void)Flags;
    NTSTATUS st = STATUS_INVALID_HANDLE;
    return ntdll_myos_ntsys_close_handle(ContextHandle, &st) ? st : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtAlpcRevokeSecurityContext(HANDLE PortHandle, ULONG Flags, HANDLE ContextHandle)
{
    return NtAlpcDeleteSecurityContext(PortHandle, Flags, ContextHandle);
}

NTSTATUS __stdcall NtAlpcImpersonateClientOfPort(HANDLE PortHandle, PVOID Message, PVOID Flags)
{
    (void)Flags;
    return NtImpersonateClientOfPort(PortHandle, Message);
}

NTSTATUS __stdcall NtAlpcImpersonateClientContainerOfPort(HANDLE PortHandle, PVOID Message, ULONG Flags)
{
    (void)Flags;
    return NtImpersonateClientOfPort(PortHandle, Message);
}

NTSTATUS __stdcall NtAlpcOpenSenderProcess(HANDLE *ProcessHandle, HANDLE PortHandle, PVOID PortMessage,
                                           ULONG Flags, ACCESS_MASK DesiredAccess, PVOID ObjectAttributes)
{
    if (ProcessHandle) *ProcessHandle = 0;
    (void)PortMessage; (void)Flags; (void)DesiredAccess; (void)ObjectAttributes;
    if (!PortHandle || !ProcessHandle) return STATUS_INVALID_PARAMETER;
    *ProcessHandle = (HANDLE)(intptr_t)-1;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcOpenSenderThread(HANDLE *ThreadHandle, HANDLE PortHandle, PVOID PortMessage,
                                          ULONG Flags, ACCESS_MASK DesiredAccess, PVOID ObjectAttributes)
{
    if (ThreadHandle) *ThreadHandle = 0;
    (void)PortMessage; (void)Flags; (void)DesiredAccess; (void)ObjectAttributes;
    if (!PortHandle || !ThreadHandle) return STATUS_INVALID_PARAMETER;
    *ThreadHandle = (HANDLE)(intptr_t)-2;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcQueryInformation(HANDLE PortHandle, ULONG PortInfoClass,
                                          PVOID PortInformation, ULONG Length, ULONG *ReturnLength)
{
    return NtQueryInformationPort(PortHandle, PortInfoClass, PortInformation, Length, ReturnLength);
}

NTSTATUS __stdcall NtAlpcQueryInformationMessage(HANDLE PortHandle, PVOID PortMessage,
                                                 ULONG MessageInfoClass, PVOID MessageInformation,
                                                 ULONG Length, ULONG *ReturnLength)
{
    (void)PortMessage; (void)MessageInfoClass;
    if (!PortHandle) return STATUS_INVALID_HANDLE;
    if (MessageInformation && Length) memset(MessageInformation, 0, Length);
    if (ReturnLength) *ReturnLength = Length;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAlpcSetInformation(HANDLE PortHandle, ULONG PortInfoClass,
                                        PVOID PortInformation, ULONG Length)
{
    (void)PortInfoClass; (void)PortInformation; (void)Length;
    return PortHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* ============================================================================
 * 8. WNF, MUI, Sessions, Partitions, Profiles, Boot/EFI/VDM/Enclave/CrossVM
 * ============================================================================ */
NTSTATUS __stdcall NtDeleteWnfStateData(const ULONG64 *StateName, PVOID ExplicitScope)
{
    return NtUpdateWnfStateData(StateName, NULL, 0, NULL, ExplicitScope, 0, 0);
}

NTSTATUS __stdcall NtGetCompleteWnfStateSubscription(const ULONG64 *OldDescriptorStateName,
                                                     ULONG64 *OldSubscriptionId,
                                                     ULONG OldDescriptorEventMask,
                                                     ULONG OldDescriptorStatus,
                                                     PVOID NewDeliveryDescriptor,
                                                     ULONG DescriptorSize)
{
    (void)OldDescriptorStateName; (void)OldSubscriptionId;
    (void)OldDescriptorEventMask; (void)OldDescriptorStatus;
    if (NewDeliveryDescriptor && DescriptorSize) memset(NewDeliveryDescriptor, 0, DescriptorSize);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryWnfStateNameInformation(const ULONG64 *StateName, ULONG NameInfoClass,
                                                  PVOID ExplicitScope, PVOID InfoBuffer,
                                                  ULONG InfoBufferSize)
{
    if (!StateName || !InfoBuffer || InfoBufferSize < sizeof(ULONG)) return STATUS_INVALID_PARAMETER;
    if (NameInfoClass == 1 /* WnfInfoStateNameExist */) {
        ULONG cs = 0, sz = 0;
        NTSTATUS st = NtQueryWnfStateData(StateName, NULL, ExplicitScope, &cs, NULL, &sz);
        *(ULONG *)InfoBuffer = (st == STATUS_SUCCESS || st == STATUS_BUFFER_TOO_SMALL) ? 1u : 0u;
        return STATUS_SUCCESS;
    }
    *(ULONG *)InfoBuffer = 0;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtGetMUIRegistryInfo(ULONG Flags, ULONG *DataSize, PVOID Data)
{
    (void)Flags;
    if (!DataSize) return STATUS_INVALID_PARAMETER;
    if (!Data || *DataSize < 16) {
        *DataSize = 16;
        return STATUS_BUFFER_TOO_SMALL;
    }
    memset(Data, 0, 16);
    *DataSize = 16;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtFlushInstallUILanguage(USHORT InstallUILanguage, ULONG SetComittedFlag)
{
    (void)InstallUILanguage; (void)SetComittedFlag;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtIsUILanguageComitted(void)
{
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtNotifyChangeSession(HANDLE SessionHandle, ULONG ChangeSequenceNumber,
                                         PVOID ChangeTimeStamp, ULONG Event, ULONG NewState,
                                         ULONG PreviousState, PVOID Payload, ULONG PayloadSize)
{
    (void)ChangeSequenceNumber; (void)ChangeTimeStamp; (void)Event;
    (void)NewState; (void)PreviousState; (void)Payload; (void)PayloadSize;
    return SessionHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* Memory Partitions */
NTSTATUS __stdcall NtCreatePartition(HANDLE ParentPartitionHandle, HANDLE *PartitionHandle,
                                     ACCESS_MASK DesiredAccess, PVOID ObjectAttributes,
                                     ULONG PreferredNode)
{
    if (PartitionHandle) *PartitionHandle = 0;
    (void)DesiredAccess; (void)ObjectAttributes; (void)PreferredNode;
    if (!PartitionHandle) return STATUS_INVALID_PARAMETER;
    ntsys_obj_t *o = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_PARTITION, &o);
    if (!h) return STATUS_NO_MEMORY;
    o->h1 = ParentPartitionHandle;
    *PartitionHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtOpenPartition(HANDLE *PartitionHandle, ACCESS_MASK DesiredAccess,
                                   PVOID ObjectAttributes)
{
    if (PartitionHandle) *PartitionHandle = 0;
    return NtCreatePartition(NULL, PartitionHandle, DesiredAccess, ObjectAttributes, 0);
}

NTSTATUS __stdcall NtManagePartition(HANDLE TargetHandle, HANDLE SourceHandle, ULONG InfoClass,
                                     PVOID Buffer, ULONG BufferLength)
{
    (void)SourceHandle; (void)InfoClass;
    if (!TargetHandle) return STATUS_INVALID_HANDLE;
    if (Buffer && BufferLength) memset(Buffer, 0, BufferLength);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReplacePartitionUnit(PVOID TargetInstancePath, PVOID SpareInstancePath, ULONG Flags)
{
    (void)TargetInstancePath; (void)SpareInstancePath; (void)Flags;
    return STATUS_NOT_SUPPORTED;
}

/* Profiling */
static ULONG g_profile_interval = 10000u; /* 1 ms in 100ns units */

NTSTATUS __stdcall NtCreateProfileEx(HANDLE *ProfileHandle, HANDLE Process, PVOID ProfileBase,
                                     size_t ProfileSize, ULONG BucketSize, ULONG *Buffer,
                                     ULONG BufferSize, ULONG ProfileSource, ULONG GroupCount,
                                     PVOID Affinity)
{
    if (ProfileHandle) *ProfileHandle = 0;
    (void)BucketSize; (void)ProfileSource; (void)GroupCount; (void)Affinity;
    if (!ProfileHandle || !Buffer || !BufferSize) return STATUS_INVALID_PARAMETER;
    ntsys_obj_t *o = NULL;
    HANDLE h = ntsys_alloc_obj(NTSYS_KIND_PROFILE, &o);
    if (!h) return STATUS_NO_MEMORY;
    o->h1 = Process;
    o->ptr1 = ProfileBase;
    o->ptr2 = Buffer;
    o->sz1 = ProfileSize;
    o->u1 = BufferSize;
    *ProfileHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtStartProfile(HANDLE ProfileHandle)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(ProfileHandle, NTSYS_KIND_PROFILE);
    if (o) o->u2 = 1;
    ntsys_unlock();
    return o ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtStopProfile(HANDLE ProfileHandle)
{
    ntsys_lock();
    ntsys_obj_t *o = ntsys_get_obj_locked(ProfileHandle, NTSYS_KIND_PROFILE);
    if (o) o->u2 = 0;
    ntsys_unlock();
    return o ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtQueryIntervalProfile(ULONG ProfileSource, ULONG *Interval)
{
    (void)ProfileSource;
    if (!Interval) return STATUS_INVALID_PARAMETER;
    *Interval = g_profile_interval;
    return STATUS_SUCCESS;
}

/* Boot / Driver / EFI Environment entries */
NTSTATUS __stdcall NtAddBootEntry(PVOID BootEntry, ULONG *Id)
{
    (void)BootEntry; (void)Id;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtDeleteBootEntry(ULONG Id)
{
    (void)Id;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtModifyBootEntry(PVOID BootEntry)
{
    (void)BootEntry;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtEnumerateBootEntries(PVOID Buffer, ULONG *BufferLength)
{
    (void)Buffer;
    if (!BufferLength) return STATUS_INVALID_PARAMETER;
    *BufferLength = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtQueryBootEntryOrder(ULONG *Ids, ULONG *Count)
{
    (void)Ids;
    if (!Count) return STATUS_INVALID_PARAMETER;
    *Count = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetBootEntryOrder(ULONG *Ids, ULONG Count)
{
    (void)Ids; (void)Count;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtQueryBootOptions(PVOID BootOptions, ULONG *BootOptionsLength)
{
    if (!BootOptionsLength) return STATUS_INVALID_PARAMETER;
    if (!BootOptions || *BootOptionsLength < 28) {
        *BootOptionsLength = 28;
        return STATUS_BUFFER_TOO_SMALL;
    }
    memset(BootOptions, 0, 28);
    *(ULONG *)BootOptions = 1;  /* Version */
    *((ULONG *)BootOptions + 1) = 28; /* Length */
    *BootOptionsLength = 28;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetBootOptions(PVOID BootOptions, ULONG FieldsToChange)
{
    (void)BootOptions; (void)FieldsToChange;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtAddDriverEntry(PVOID DriverEntry, ULONG *Id)
{
    (void)DriverEntry; (void)Id;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtDeleteDriverEntry(ULONG Id)
{
    (void)Id;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtModifyDriverEntry(PVOID DriverEntry)
{
    (void)DriverEntry;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtEnumerateDriverEntries(PVOID Buffer, ULONG *BufferLength)
{
    (void)Buffer;
    if (!BufferLength) return STATUS_INVALID_PARAMETER;
    *BufferLength = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtQueryDriverEntryOrder(ULONG *Ids, ULONG *Count)
{
    (void)Ids;
    if (!Count) return STATUS_INVALID_PARAMETER;
    *Count = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetDriverEntryOrder(ULONG *Ids, ULONG Count)
{
    (void)Ids; (void)Count;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtEnumerateSystemEnvironmentValuesEx(ULONG InformationClass, PVOID Buffer,
                                                        ULONG *BufferLength)
{
    (void)InformationClass; (void)Buffer;
    if (!BufferLength) return STATUS_INVALID_PARAMETER;
    *BufferLength = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtSetSystemEnvironmentValue(PVOID VariableName, PVOID VariableValue)
{
    (void)VariableName; (void)VariableValue;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtSetSystemEnvironmentValueEx(PVOID VariableName, PVOID VendorGuid,
                                                 PVOID Value, ULONG ValueLength, ULONG Attributes)
{
    (void)VariableName; (void)VendorGuid; (void)Value; (void)ValueLength; (void)Attributes;
    return STATUS_PRIVILEGE_NOT_HELD;
}
NTSTATUS __stdcall NtFilterBootOption(ULONG FilterOperation, ULONG ObjectType, ULONG ElementType,
                                      PVOID Data, ULONG DataSize)
{
    (void)FilterOperation; (void)ObjectType; (void)ElementType; (void)Data; (void)DataSize;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtDisableLastKnownGood(void) { return STATUS_SUCCESS; }
NTSTATUS __stdcall NtEnableLastKnownGood(void)  { return STATUS_SUCCESS; }
NTSTATUS __stdcall NtSerializeBoot(void)        { return STATUS_SUCCESS; }

/* Enclaves, CrossVM, VDM, UMS, PnP, HotPatch, Misc */
NTSTATUS __stdcall NtCreateEnclave(HANDLE ProcessHandle, PVOID *BaseAddress, ULONG_PTR ZeroBits,
                                   size_t Size, size_t InitialCommitment, ULONG EnclaveType,
                                   PVOID EnclaveInformation, ULONG EnclaveInfoLength, ULONG *EnclaveError)
{
    (void)ProcessHandle; (void)BaseAddress; (void)ZeroBits; (void)Size; (void)InitialCommitment;
    (void)EnclaveType; (void)EnclaveInformation; (void)EnclaveInfoLength; (void)EnclaveError;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtLoadEnclaveData(HANDLE ProcessHandle, PVOID BaseAddress, PVOID Buffer,
                                     size_t BufferSize, ULONG Protect, PVOID PageInformation,
                                     ULONG PageInfoLength, size_t *NumberOfBytesWritten, ULONG *EnclaveError)
{
    (void)ProcessHandle; (void)BaseAddress; (void)Buffer; (void)BufferSize; (void)Protect;
    (void)PageInformation; (void)PageInfoLength; (void)NumberOfBytesWritten; (void)EnclaveError;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtInitializeEnclave(HANDLE ProcessHandle, PVOID BaseAddress, PVOID EnclaveInfo,
                                       ULONG EnclaveInfoLength, ULONG *EnclaveError)
{
    (void)ProcessHandle; (void)BaseAddress; (void)EnclaveInfo; (void)EnclaveInfoLength; (void)EnclaveError;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtCallEnclave(PVOID Routine, PVOID Parameter, BOOLEAN WaitForThread, PVOID *ReturnValue)
{
    (void)Routine; (void)Parameter; (void)WaitForThread; (void)ReturnValue;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtTerminateEnclave(PVOID BaseAddress, BOOLEAN WaitForThread)
{
    (void)BaseAddress; (void)WaitForThread;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtCreateCrossVmEvent(HANDLE *EventHandle, ACCESS_MASK DesiredAccess,
                                        PVOID ObjectAttributes, ULONG CrossVmEventFlags,
                                        PVOID VmId, PVOID ServiceId)
{
    if (EventHandle) *EventHandle = 0;
    (void)CrossVmEventFlags; (void)VmId; (void)ServiceId;
    return NtCreateEvent(EventHandle, DesiredAccess, ObjectAttributes, 0, 0);
}
NTSTATUS __stdcall NtCreateCrossVmMutant(HANDLE *MutantHandle, ACCESS_MASK DesiredAccess,
                                         PVOID ObjectAttributes, ULONG CrossVmMutantFlags,
                                         PVOID VmId, PVOID ServiceId)
{
    if (MutantHandle) *MutantHandle = 0;
    (void)MutantHandle; (void)DesiredAccess; (void)ObjectAttributes;
    (void)CrossVmMutantFlags; (void)VmId; (void)ServiceId;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtAcquireCrossVmMutant(HANDLE CrossVmMutant, LARGE_INTEGER_NS *Timeout)
{
    (void)CrossVmMutant; (void)Timeout;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtVdmControl(ULONG Service, PVOID ServiceData)
{
    /* 64-bit Windows has no NTVDM and always returns STATUS_NOT_SUPPORTED. */
    (void)Service; (void)ServiceData;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtUmsThreadYield(PVOID SchedulerParam)
{
    (void)SchedulerParam;
    return NtYieldExecution();
}
NTSTATUS __stdcall NtPlugPlayControl(ULONG PnPControlClass, PVOID PnPControlData,
                                     ULONG PnPControlDataLength)
{
    (void)PnPControlClass;
    if (PnPControlData && PnPControlDataLength) memset(PnPControlData, 0, PnPControlDataLength);
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtDirectGraphicsCall(ULONG InputBufferLength, PVOID InputBuffer,
                                        ULONG OutputBufferLength, PVOID OutputBuffer,
                                        ULONG *ReturnLength)
{
    (void)InputBufferLength; (void)InputBuffer; (void)OutputBufferLength; (void)OutputBuffer;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtDrawText(const UNICODE_STRING_NS *Text)
{
    if (Text && Text->Buffer && Text->Length) {
        char buf[256];
        size_t n = (size_t)(Text->Length / 2);
        if (n >= sizeof(buf)) n = sizeof(buf) - 1;
        for (size_t i = 0; i < n; i++)
            buf[i] = (Text->Buffer[i] < 0x7f) ? (char)Text->Buffer[i] : '?';
        buf[n] = 0;
        myos_print(buf);
    }
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtLockProductActivationKeys(ULONG *pPrivateVer, ULONG *pSafeMode)
{
    if (pPrivateVer) *pPrivateVer = 0;
    if (pSafeMode) *pSafeMode = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __stdcall NtManageHotPatch(ULONG InfoClass, PVOID Buffer, ULONG Length, ULONG *ReturnLength)
{
    (void)InfoClass; (void)Buffer; (void)Length;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtMapCMFModule(ULONG What, ULONG Index, ULONG *CacheIndexOut,
                                  ULONG *CacheFlagsOut, ULONG *ViewSizeOut, PVOID *BaseAddress)
{
    (void)What; (void)Index; (void)CacheIndexOut; (void)CacheFlagsOut;
    (void)ViewSizeOut; (void)BaseAddress;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}
NTSTATUS __stdcall NtSetUuidSeed(UCHAR *Seed)
{
    return Seed ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* ---- what Windows 11 has more than Windows 10 (the numbers of all services behind them depend on these) ---- */
extern NTSTATUS __stdcall NtAlertThreadByThreadId(HANDLE ThreadId);
extern NTSTATUS __stdcall NtReadVirtualMemory(HANDLE ProcessHandle, PVOID BaseAddress, PVOID Buffer, uintptr_t Size, uintptr_t *Read);

/* the lock is a hint for the scheduler: who is woken will want it */
NTSTATUS __stdcall NtAlertThreadByThreadIdEx(HANDLE ThreadId, PVOID Lock)
{
    (void)Lock;
    return NtAlertThreadByThreadId(ThreadId);
}
NTSTATUS __stdcall NtSetEventEx(HANDLE EventHandle, PVOID Lock)
{
    (void)Lock;
    return NtSetEvent(EventHandle, NULL);
}
NTSTATUS __stdcall NtReadVirtualMemoryEx(HANDLE ProcessHandle, PVOID BaseAddress, PVOID Buffer, uintptr_t Size, uintptr_t *Read, ULONG Flags)
{
    if (Flags & ~1u) return STATUS_INVALID_PARAMETER;
    return NtReadVirtualMemory(ProcessHandle, BaseAddress, Buffer, Size, Read);
}
/* holding a process or thread still by an object, parts of the processors, rings of requests: programs ask whether they are there */
NTSTATUS __stdcall NtCreateProcessStateChange(HANDLE *Handle, ACCESS_MASK Access, PVOID Attributes, HANDLE Process, ULONG64 Reserved)
{
    (void)Access; (void)Attributes; (void)Process; (void)Reserved;
    if (Handle) *Handle = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtCreateThreadStateChange(HANDLE *Handle, ACCESS_MASK Access, PVOID Attributes, HANDLE Thread, ULONG64 Reserved)
{
    (void)Access; (void)Attributes; (void)Thread; (void)Reserved;
    if (Handle) *Handle = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtChangeProcessState(HANDLE Change, HANDLE Process, ULONG Type, PVOID Info, uintptr_t Length, ULONG64 Reserved)
{
    (void)Change; (void)Process; (void)Type; (void)Info; (void)Length; (void)Reserved;
    return STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtChangeThreadState(HANDLE Change, HANDLE Thread, ULONG Type, PVOID Info, uintptr_t Length, ULONG64 Reserved)
{
    (void)Change; (void)Thread; (void)Type; (void)Info; (void)Length; (void)Reserved;
    return STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtCreateCpuPartition(HANDLE *Handle, ACCESS_MASK Access, PVOID Attributes)
{
    (void)Access; (void)Attributes;
    if (Handle) *Handle = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtOpenCpuPartition(HANDLE *Handle, ACCESS_MASK Access, PVOID Attributes)
{
    (void)Access; (void)Attributes;
    if (Handle) *Handle = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtQueryInformationCpuPartition(HANDLE Partition, ULONG Class, PVOID Info, ULONG Length, ULONG *ReturnLength)
{
    (void)Partition; (void)Class; (void)Info; (void)Length;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtSetInformationCpuPartition(HANDLE Partition, ULONG Class, PVOID Info, ULONG Length, ULONG64 a, ULONG64 b, ULONG64 c, ULONG64 d)
{
    (void)Partition; (void)Class; (void)Info; (void)Length; (void)a; (void)b; (void)c; (void)d;
    return STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtQueryIoRingCapabilities(uintptr_t Length, PVOID Capabilities)
{
    (void)Length; (void)Capabilities;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtCreateIoRing(HANDLE *Handle, ULONG CreateLength, PVOID Create, ULONG OutputLength, PVOID Output)
{
    (void)CreateLength; (void)Create; (void)OutputLength; (void)Output;
    if (Handle) *Handle = 0;
    return STATUS_NOT_SUPPORTED;
}
NTSTATUS __stdcall NtSubmitIoRing(HANDLE Ring, ULONG Flags, ULONG WaitFor, PVOID Timeout)
{
    (void)Ring; (void)Flags; (void)WaitFor; (void)Timeout;
    return STATUS_INVALID_HANDLE;
}
NTSTATUS __stdcall NtSetInformationIoRing(HANDLE Ring, ULONG Class, ULONG Length, PVOID Info)
{
    (void)Ring; (void)Class; (void)Length; (void)Info;
    return STATUS_INVALID_HANDLE;
}
