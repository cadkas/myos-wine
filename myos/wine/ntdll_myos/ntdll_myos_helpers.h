/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_helpers.h — Shared types and helpers for the ntdll MyOS backend
 *
 * Maps NT types/constants to MyOS equivalents.
 * Provides path conversion, handle mapping, and common definitions.
 */
#ifndef NTDLL_MYOS_HELPERS_H
#define NTDLL_MYOS_HELPERS_H

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "myos.h"

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

#ifndef MYOS_WINE_DEBUG_PULSE
#define MYOS_WINE_DEBUG_PULSE 0
#endif

#ifndef MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL
#define MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL 32
#endif

static inline int myos_wine_debug_enabled(void)
{
    return MYOS_WINE_DEBUG != 0;
}

static inline void myos_wine_debug_pulse(void)
{
#if MYOS_WINE_DEBUG_PULSE
    static volatile unsigned long pulse_count;
    unsigned long count;

    if (MYOS_WINE_DEBUG_OUTPUT) return;
    count = __sync_add_and_fetch(&pulse_count, 1);
    if (MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL > 0 &&
        (count % MYOS_WINE_DEBUG_PULSE_SLEEP_INTERVAL) == 0)
        myos_task_sleep(1);
    else
        myos_task_yield();
#endif
}

static inline void myos_wine_debug_print(const char *str)
{
    if (!MYOS_WINE_DEBUG || !str) return;
    if (MYOS_WINE_DEBUG_OUTPUT) myos_print(str);
    else myos_wine_debug_pulse();
}

/* C library builtins — declared here so -ffreestanding -fno-builtin works */
void *memset(void *s, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
char  *strcpy(char *dst, const char *src);
char  *strncpy(char *dst, const char *src, size_t n);
char  *strcat(char *dst, const char *src);
char  *strncat(char *dst, const char *src, size_t n);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *h, const char *n);
void  *memchr(const void *s, int c, size_t n);

typedef struct _ntdll_myos_slot_table {
    void  **chunks;
    size_t  chunk_count;
    size_t  chunk_capacity;
    size_t  chunk_slots;
    size_t  elem_size;
} ntdll_myos_slot_table_t;

static inline int ntdll_myos_size_mul_overflow(size_t a, size_t b, size_t *out)
{
    if (!out) return 1;
    if (a && b > ((size_t)-1) / a) return 1;
    *out = a * b;
    return 0;
}

static inline void *ntdll_myos_zalloc(size_t size)
{
    void *ptr;

    if (!size) size = 1;
    if (size > 0xffffffffu) return NULL;
    ptr = myos_alloc((uint32_t)size);
    if (ptr) memset(ptr, 0, size);
    return ptr;
}

static inline void *ntdll_myos_memdup(const void *src, size_t size)
{
    void *ptr = ntdll_myos_zalloc(size);
    if (ptr && src && size) memcpy(ptr, src, size);
    return ptr;
}

static inline int ntdll_myos_slot_table_ensure(ntdll_myos_slot_table_t *table,
                                               size_t index, size_t chunk_slots,
                                               size_t elem_size)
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
        if (ntdll_myos_size_mul_overflow(new_capacity, sizeof(*new_chunks), &bytes))
            return 0;
        new_chunks = (void **)ntdll_myos_zalloc(bytes);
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

        if (ntdll_myos_size_mul_overflow(table->chunk_slots, table->elem_size, &bytes))
            return 0;
        chunk = ntdll_myos_zalloc(bytes);
        if (!chunk) return 0;
        table->chunks[table->chunk_count++] = chunk;
    }
    return 1;
}

static inline void *ntdll_myos_slot_table_get(ntdll_myos_slot_table_t *table, size_t index)
{
    size_t chunk_index;
    size_t slot_index;

    if (!table || !table->chunks || !table->chunk_slots || !table->elem_size) return NULL;
    chunk_index = index / table->chunk_slots;
    if (chunk_index >= table->chunk_count || !table->chunks[chunk_index]) return NULL;
    slot_index = index % table->chunk_slots;
    return (unsigned char *)table->chunks[chunk_index] + slot_index * table->elem_size;
}

static inline size_t ntdll_myos_slot_table_capacity(const ntdll_myos_slot_table_t *table)
{
    if (!table || !table->chunk_slots) return 0;
    return table->chunk_count * table->chunk_slots;
}

/* ============================================================================
 * NT Status codes
 * ============================================================================ */
typedef long NTSTATUS;

#define STATUS_SUCCESS              ((NTSTATUS)0x00000000L)
#define STATUS_PENDING              ((NTSTATUS)0x00000103L)
#define STATUS_PROCESS_NOT_IN_JOB   ((NTSTATUS)0x00000123L)
#define STATUS_PROCESS_IN_JOB       ((NTSTATUS)0x00000124L)
#define STATUS_BUFFER_OVERFLOW      ((NTSTATUS)0x80000005L)
#define STATUS_NO_MORE_FILES        ((NTSTATUS)0x80000006L)
#define STATUS_INVALID_INFO_CLASS   ((NTSTATUS)0xC0000003L)
#define STATUS_INVALID_HANDLE       ((NTSTATUS)0xC0000008L)
#define STATUS_INVALID_PARAMETER    ((NTSTATUS)0xC000000DL)
#define STATUS_NO_MEMORY            ((NTSTATUS)0xC0000017L)
#define STATUS_CONFLICTING_ADDRESSES ((NTSTATUS)0xC0000018L)
#define STATUS_ALREADY_COMMITTED    ((NTSTATUS)0xC0000021L)
#define STATUS_ACCESS_DENIED        ((NTSTATUS)0xC0000022L)
#define STATUS_BUFFER_TOO_SMALL     ((NTSTATUS)0xC0000023L)
#define STATUS_OBJECT_NAME_INVALID  ((NTSTATUS)0xC0000033L)
#define STATUS_OBJECT_NAME_EXISTS    ((NTSTATUS)0x40000000L)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035L)
#define STATUS_OBJECT_PATH_INVALID  ((NTSTATUS)0xC0000039L)
#define STATUS_OBJECT_PATH_NOT_FOUND ((NTSTATUS)0xC000003AL)
#define STATUS_OBJECT_PATH_SYNTAX_BAD ((NTSTATUS)0xC000003BL)
#define STATUS_NOT_IMPLEMENTED      ((NTSTATUS)0xC0000002L)
#define STATUS_UNSUCCESSFUL         ((NTSTATUS)0xC0000001L)
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#define STATUS_ACCESS_VIOLATION     ((NTSTATUS)0xC0000005L)
#define STATUS_OBJECT_TYPE_MISMATCH ((NTSTATUS)0xC0000024L)
#define STATUS_NO_SUCH_FILE         ((NTSTATUS)0xC000000FL)
#define STATUS_END_OF_FILE          ((NTSTATUS)0xC0000011L)
#define STATUS_ALERTED              ((NTSTATUS)0x00000101L)
#define STATUS_TIMEOUT              ((NTSTATUS)0x00000102L)
#define STATUS_USER_APC             ((NTSTATUS)0x000000C0L)
#define STATUS_ABANDONED_WAIT_0     ((NTSTATUS)0x00000080L)
#define STATUS_MUTANT_NOT_OWNED     ((NTSTATUS)0xC0000046L)
#define STATUS_SHARING_VIOLATION    ((NTSTATUS)0xC0000043L)
#define STATUS_SEMAPHORE_LIMIT_EXCEEDED ((NTSTATUS)0xC0000047L)
#define STATUS_EAS_NOT_SUPPORTED    ((NTSTATUS)0xC000004FL)
#define STATUS_KEY_DELETED          ((NTSTATUS)0xC000017CL)
#define STATUS_NOT_COMMITTED        ((NTSTATUS)0xC000002DL)
#define STATUS_PRIVILEGE_NOT_HELD   ((NTSTATUS)0xC0000061L)
#define STATUS_DLL_NOT_FOUND        ((NTSTATUS)0xC0000135L)
#define STATUS_ENTRYPOINT_NOT_FOUND ((NTSTATUS)0xC0000139L)
#define STATUS_INVALID_IMAGE_FORMAT ((NTSTATUS)0xC000007BL)
#define STATUS_INVALID_IMAGE_WIN_32 ((NTSTATUS)0xC0000359L)
#define STATUS_CANCELLED            ((NTSTATUS)0xC0000120L)
#define STATUS_NOT_FOUND            ((NTSTATUS)0xC0000225L)
#define STATUS_VARIABLE_NOT_FOUND   ((NTSTATUS)0xC0000100L)
#define STATUS_NOT_A_DIRECTORY      ((NTSTATUS)0xC0000103L)
#define STATUS_NOT_SUPPORTED        ((NTSTATUS)0xC00000BBL)
#define STATUS_BAD_TOKEN_TYPE       ((NTSTATUS)0xC00000A8L)
#define STATUS_FILE_IS_A_DIRECTORY  ((NTSTATUS)0xC00000BAL)
#define STATUS_INVALID_PARAMETER_3  ((NTSTATUS)0xC00000F1L)
#define STATUS_INVALID_PARAMETER_4  ((NTSTATUS)0xC00000F2L)
#define STATUS_PIPE_NOT_AVAILABLE   ((NTSTATUS)0xC00000ACL)
#define STATUS_INVALID_PIPE_STATE   ((NTSTATUS)0xC00000ADL)
#define STATUS_ILLEGAL_FUNCTION     ((NTSTATUS)0xC00000AFL)
#define STATUS_PIPE_DISCONNECTED    ((NTSTATUS)0xC00000B0L)
#define STATUS_PIPE_CLOSING         ((NTSTATUS)0xC00000B1L)
#define STATUS_PIPE_CONNECTED       ((NTSTATUS)0xC00000B2L)
#define STATUS_PIPE_LISTENING       ((NTSTATUS)0xC00000B3L)
#define STATUS_PIPE_BROKEN          ((NTSTATUS)0xC000014BL)
#define STATUS_NO_MORE_ENTRIES      ((NTSTATUS)0x8000001AL)
#define STATUS_INVALID_CID          ((NTSTATUS)0xC000000BL)
#define STATUS_NO_TOKEN             ((NTSTATUS)0xC000007CL)
#define STATUS_NOT_MAPPED_DATA      ((NTSTATUS)0xC0000088L)
#define STATUS_INVALID_PAGE_PROTECTION ((NTSTATUS)0xC0000045L)
#define STATUS_MAPPED_ALIGNMENT     ((NTSTATUS)0xC0000220L)
#define STATUS_NOT_ALL_ASSIGNED     ((NTSTATUS)0x00000106L)

#define NT_SUCCESS(status)   ((NTSTATUS)(status) >= 0)
#define NT_ERROR(status)     ((NTSTATUS)(status) < 0)

/* ============================================================================
 * NT Basic types
 * ============================================================================ */
typedef void           *HANDLE;
typedef void           *PVOID;
typedef unsigned long   ULONG;
typedef unsigned short  USHORT;
typedef unsigned char   UCHAR;
typedef long            LONG;
typedef int             BOOL;
typedef uint32_t        DWORD;
typedef uint64_t        ULONGLONG;
typedef int64_t         LONGLONG;
typedef wchar_t         WCHAR;
typedef const char     *LPCSTR;
typedef char           *LPSTR;
typedef const WCHAR    *LPCWSTR;
typedef WCHAR          *LPWSTR;
typedef unsigned long   ACCESS_MASK;
typedef ULONG          *PULONG;
typedef USHORT         *PUSHORT;
typedef LONG           *PLONG;
typedef PVOID          *PPVOID;
typedef uint64_t        SIZE_T;
typedef SIZE_T         *PSIZE_T;
typedef uintptr_t       ULONG_PTR;
typedef ULONG_PTR      *PULONG_PTR;
typedef uintptr_t       DWORD_PTR;
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)

#ifndef TRUE
#define TRUE  1
#define FALSE 0
#endif

#ifndef INFINITE
#define INFINITE 0xFFFFFFFF
#endif

#ifndef INVALID_HANDLE_VALUE
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#endif

/* ============================================================================
 * NT Unicode string
 * ============================================================================ */
typedef struct _UNICODE_STRING {
    USHORT Length;        /* Bytes, not counting terminating null */
    USHORT MaximumLength; /* Total buffer size in bytes */
    WCHAR *Buffer;
} UNICODE_STRING, *PUNICODE_STRING;

typedef const UNICODE_STRING *PCUNICODE_STRING;

typedef struct _OBJECT_ATTRIBUTES {
    ULONG           Length;
    HANDLE          RootDirectory;
    PUNICODE_STRING ObjectName;
    ULONG           Attributes;
    PVOID           SecurityDescriptor;
    PVOID           SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;

#define OBJ_CASE_INSENSITIVE  0x00000040
#define OBJ_INHERIT           0x00000002

typedef struct _IO_STATUS_BLOCK {
    union {
        NTSTATUS Status;
        PVOID    Pointer;
    };
    uintptr_t Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

/* WoW64: where an asynchronous completion writes its result.
 * wow64.dll calls the Nt I/O functions with a temporary 64-bit IO_STATUS_BLOCK
 * whose Pointer field names the 32-bit caller's own block; a request that
 * completes later must write that one (the temporary is gone by then), in
 * the 32-bit layout.  myos_iosb_async_ptr() is called on entry, before the
 * block is written; the value it returns is what a pending request keeps
 * (bit 0 set = a 32-bit block). */
typedef struct { NTSTATUS Status; unsigned int Information; } MYOS_IO_STATUS_BLOCK32;
#if defined(MYOS_HAS_WOW64)
extern int myos_wow64_is_process(void);
static inline void *myos_iosb_async_ptr(void *io)
{
    if (io && myos_wow64_is_process())
    {
        uintptr_t io32 = (uintptr_t)((IO_STATUS_BLOCK *)io)->Pointer;
        if (io32 && !(io32 >> 32) && !(io32 & 3)) return (void *)(io32 | 1);
    }
    return io;
}
#else
static inline void *myos_iosb_async_ptr(void *io) { return io; }
#endif
/* the pointer the caller knows the request by (NtCancelIoFileEx, APC argument) */
static inline void *myos_iosb_async_user(void *stored) { return (void *)((uintptr_t)stored & ~(uintptr_t)1); }
static inline void myos_iosb_async_set(void *stored, NTSTATUS status, uintptr_t information)
{
    if (!stored) return;
    if ((uintptr_t)stored & 1)
    {
        MYOS_IO_STATUS_BLOCK32 *io32 = (MYOS_IO_STATUS_BLOCK32 *)myos_iosb_async_user(stored);
        io32->Status = status;
        io32->Information = (unsigned int)information;
    }
    else
    {
        ((IO_STATUS_BLOCK *)stored)->Status = status;
        ((IO_STATUS_BLOCK *)stored)->Information = information;
    }
}
/* a request went asynchronous: leave the temporary block as wow64.dll passed it, so that
 * it does not copy a stale "pending" over the result a quick completion already stored */
static inline void myos_iosb_async_pending(void *io, void *stored)
{
    if (io && ((uintptr_t)stored & 1)) ((IO_STATUS_BLOCK *)io)->Pointer = myos_iosb_async_user(stored);
}

typedef struct _LARGE_INTEGER {
    union {
        struct { uint32_t LowPart; int32_t HighPart; };
        int64_t QuadPart;
    };
} LARGE_INTEGER, *PLARGE_INTEGER;

typedef struct _ULARGE_INTEGER {
    union {
        struct { uint32_t LowPart; uint32_t HighPart; };
        uint64_t QuadPart;
    };
} ULARGE_INTEGER, *PULARGE_INTEGER;

typedef void (*PIO_APC_ROUTINE)(PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, ULONG Reserved);

typedef struct _CLIENT_ID {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} CLIENT_ID, *PCLIENT_ID;

typedef struct _KERNEL_USER_TIMES {
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER ExitTime;
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
} KERNEL_USER_TIMES, *PKERNEL_USER_TIMES;

typedef struct _IO_COUNTERS {
    ULONGLONG ReadOperationCount;
    ULONGLONG WriteOperationCount;
    ULONGLONG OtherOperationCount;
    ULONGLONG ReadTransferCount;
    ULONGLONG WriteTransferCount;
    ULONGLONG OtherTransferCount;
} IO_COUNTERS, *PIO_COUNTERS;

typedef struct _VM_COUNTERS {
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG  PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
} VM_COUNTERS, *PVM_COUNTERS;

typedef struct _VM_COUNTERS_EX {
    SIZE_T PeakVirtualSize;
    SIZE_T VirtualSize;
    ULONG  PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
    SIZE_T PrivateUsage;
} VM_COUNTERS_EX, *PVM_COUNTERS_EX;

#define PROCESS_PRIOCLASS_IDLE          1
#define PROCESS_PRIOCLASS_NORMAL        2
#define PROCESS_PRIOCLASS_HIGH          3
#define PROCESS_PRIOCLASS_REALTIME      4
#define PROCESS_PRIOCLASS_BELOW_NORMAL  5
#define PROCESS_PRIOCLASS_ABOVE_NORMAL  6

typedef struct _PROCESS_PRIORITY_CLASS {
    UCHAR Foreground;
    UCHAR PriorityClass;
} PROCESS_PRIORITY_CLASS, *PPROCESS_PRIORITY_CLASS;

typedef struct _PROCESS_SESSION_INFORMATION {
    ULONG SessionId;
} PROCESS_SESSION_INFORMATION, *PPROCESS_SESSION_INFORMATION;

typedef struct _THREAD_NAME_INFORMATION {
    UNICODE_STRING ThreadName;
} THREAD_NAME_INFORMATION, *PTHREAD_NAME_INFORMATION;

#define PROCESS_CREATE_FLAGS_BREAKAWAY              0x00000001
#define PROCESS_CREATE_FLAGS_NO_DEBUG_INHERIT       0x00000002
#define PROCESS_CREATE_FLAGS_INHERIT_HANDLES        0x00000004
#define PROCESS_CREATE_FLAGS_OVERRIDE_ADDRESS_SPACE 0x00000008
#define PROCESS_CREATE_FLAGS_LARGE_PAGES            0x00000010
#define PROCESS_CREATE_FLAGS_LARGE_PAGE_SYSTEM_DLL  0x00000020
#define PROCESS_CREATE_FLAGS_PROTECTED_PROCESS      0x00000040
#define PROCESS_CREATE_FLAGS_CREATE_SESSION         0x00000080
#define PROCESS_CREATE_FLAGS_INHERIT_FROM_PARENT    0x00000100
#define PROCESS_CREATE_FLAGS_SUSPENDED              0x00000200

#define THREAD_CREATE_FLAGS_CREATE_SUSPENDED        0x00000001
#define THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH      0x00000002
#define THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER      0x00000004
#define THREAD_CREATE_FLAGS_LOADER_WORKER           0x00000010
#define THREAD_CREATE_FLAGS_SKIP_LOADER_INIT        0x00000020
#define THREAD_CREATE_FLAGS_BYPASS_PROCESS_FREEZE   0x00000040
#define THREAD_CREATE_FLAGS_INITIAL_THREAD          0x00000080

#define PS_ATTRIBUTE_THREAD   0x00010000
#define PS_ATTRIBUTE_INPUT    0x00020000
#define PS_ATTRIBUTE_ADDITIVE 0x00040000

typedef enum _PS_ATTRIBUTE_NUM {
    PsAttributeParentProcess,
    PsAttributeDebugPort,
    PsAttributeToken,
    PsAttributeClientId,
    PsAttributeTebAddress,
    PsAttributeImageName,
    PsAttributeImageInfo,
    PsAttributeMemoryReserve,
    PsAttributePriorityClass,
    PsAttributeErrorMode,
    PsAttributeStdHandleInfo,
    PsAttributeHandleList,
} PS_ATTRIBUTE_NUM;

#define PS_ATTRIBUTE_PARENT_PROCESS  (PsAttributeParentProcess | PS_ATTRIBUTE_INPUT | PS_ATTRIBUTE_ADDITIVE)
#define PS_ATTRIBUTE_DEBUG_PORT      (PsAttributeDebugPort | PS_ATTRIBUTE_INPUT | PS_ATTRIBUTE_ADDITIVE)
#define PS_ATTRIBUTE_TOKEN           (PsAttributeToken | PS_ATTRIBUTE_INPUT | PS_ATTRIBUTE_ADDITIVE)
#define PS_ATTRIBUTE_CLIENT_ID       (PsAttributeClientId | PS_ATTRIBUTE_THREAD)
#define PS_ATTRIBUTE_TEB_ADDRESS     (PsAttributeTebAddress | PS_ATTRIBUTE_THREAD)
#define PS_ATTRIBUTE_IMAGE_NAME      (PsAttributeImageName | PS_ATTRIBUTE_INPUT)
#define PS_ATTRIBUTE_IMAGE_INFO      (PsAttributeImageInfo)
#define PS_ATTRIBUTE_PRIORITY_CLASS  (PsAttributePriorityClass | PS_ATTRIBUTE_INPUT)
#define PS_ATTRIBUTE_HANDLE_LIST     (PsAttributeHandleList | PS_ATTRIBUTE_INPUT)
#define PS_ATTRIBUTE_JOB_LIST        (19 | PS_ATTRIBUTE_INPUT)
#define PS_ATTRIBUTE_MACHINE_TYPE    (28 | PS_ATTRIBUTE_INPUT | PS_ATTRIBUTE_ADDITIVE)

typedef struct _PS_ATTRIBUTE {
    ULONG_PTR Attribute;
    SIZE_T    Size;
    union {
        ULONG_PTR Value;
        void     *ValuePtr;
    };
    SIZE_T *ReturnLength;
} PS_ATTRIBUTE, *PPS_ATTRIBUTE;

typedef struct _PS_ATTRIBUTE_LIST {
    SIZE_T       TotalLength;
    PS_ATTRIBUTE Attributes[1];
} PS_ATTRIBUTE_LIST, *PPS_ATTRIBUTE_LIST;

typedef enum _PS_CREATE_STATE {
    PsCreateInitialState,
    PsCreateFailOnFileOpen,
    PsCreateFailOnSectionCreate,
    PsCreateFailExeFormat,
    PsCreateFailMachineMismatch,
    PsCreateFailExeName,
    PsCreateSuccess,
} PS_CREATE_STATE;

typedef struct _PS_CREATE_INFO {
    SIZE_T          Size;
    PS_CREATE_STATE State;
    union {
        struct {
            union {
                ULONG InitFlags;
                struct {
                    UCHAR WriteOutputOnExit : 1;
                    UCHAR DetectManifest : 1;
                    UCHAR IFEOSkipDebugger : 1;
                    UCHAR IFEODoNotPropagateKeyState : 1;
                    UCHAR SpareBits1 : 4;
                    UCHAR SpareBits2 : 8;
                    USHORT ProhibitedImageCharacteristics : 16;
                };
            };
            ACCESS_MASK AdditionalFileAccess;
        } InitState;
        struct {
            union {
                ULONG OutputFlags;
                struct {
                    UCHAR ProtectedProcess : 1;
                    UCHAR AddressSpaceOverride : 1;
                    UCHAR DevOverrideEnabled : 1;
                    UCHAR ManifestDetected : 1;
                    UCHAR ProtectedProcessLight : 1;
                    UCHAR SpareBits1 : 3;
                    UCHAR SpareBits2 : 8;
                    USHORT SpareBits3 : 16;
                };
            };
            HANDLE     FileHandle;
            HANDLE     SectionHandle;
            ULONGLONG  UserProcessParametersNative;
            ULONG      UserProcessParametersWow64;
            ULONG      CurrentParameterFlags;
            ULONGLONG  PebAddressNative;
            ULONG      PebAddressWow64;
            ULONGLONG  ManifestAddress;
            ULONG      ManifestSize;
        } SuccessState;
    };
} PS_CREATE_INFO, *PPS_CREATE_INFO;

/* ============================================================================
 * NT file disposition / information enums
 * ============================================================================ */
typedef enum _FILE_INFORMATION_CLASS {
    FileDirectoryInformation       = 1,
    FileFullDirectoryInformation   = 2,
    FileBothDirectoryInformation   = 3,
    FileBasicInformation           = 4,
    FileStandardInformation        = 5,
    FileInternalInformation        = 6,
    FileEaInformation              = 7,
    FileAccessInformation          = 8,
    FileNameInformation            = 9,
    FileNamesInformation           = 12,
    FileDispositionInformation     = 13,
    FilePositionInformation        = 14,
    FileModeInformation            = 16,
    FileAlignmentInformation       = 17,
    FileAllInformation             = 18,
    FileAllocationInformation      = 19,
    FileEndOfFileInformation       = 20,
    FilePipeInformation            = 23,
    FilePipeLocalInformation       = 24,
    FileCompletionInformation      = 30,
    FileNetworkOpenInformation     = 34,
    FileAttributeTagInformation    = 35,
    FileIdBothDirectoryInformation = 37,
    FileIoCompletionNotificationInformation = 41,
} FILE_INFORMATION_CLASS;

/* File creation disposition */
#define FILE_SUPERSEDE      0
#define FILE_OPEN           1
#define FILE_CREATE         2
#define FILE_OPEN_IF        3
#define FILE_OVERWRITE      4
#define FILE_OVERWRITE_IF   5

/* File access */
#define FILE_READ_DATA          0x0001
#define FILE_WRITE_DATA         0x0002
#define FILE_APPEND_DATA        0x0004
#define FILE_READ_EA            0x0008
#define FILE_WRITE_EA           0x0010
#define FILE_EXECUTE            0x0020
#define FILE_READ_ATTRIBUTES    0x0080
#define FILE_WRITE_ATTRIBUTES   0x0100
#define FILE_LIST_DIRECTORY     0x0001
#define FILE_TRAVERSE           0x0020

#define FILE_GENERIC_READ    (FILE_READ_DATA | FILE_READ_ATTRIBUTES | FILE_READ_EA | 0x20000)
#define FILE_GENERIC_WRITE   (FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | FILE_APPEND_DATA | 0x20000)
#define GENERIC_READ         0x80000000UL
#define GENERIC_WRITE        0x40000000UL
#define DELETE               0x00010000UL

/* File create options */
#define FILE_DIRECTORY_FILE             0x00000001
#define FILE_NON_DIRECTORY_FILE         0x00000040
#define FILE_SYNCHRONOUS_IO_NONALERT    0x00000020
#define FILE_SEQUENTIAL_ONLY            0x00000004
#define FILE_DELETE_ON_CLOSE            0x00001000

/* Named-pipe modes / state */
#define FILE_PIPE_INBOUND               0x00000000
#define FILE_PIPE_OUTBOUND              0x00000001
#define FILE_PIPE_FULL_DUPLEX           0x00000002
#define FILE_PIPE_TYPE_BYTE             0x00000000
#define FILE_PIPE_TYPE_MESSAGE          0x00000001
#define FILE_PIPE_BYTE_STREAM_MODE      0x00000000
#define FILE_PIPE_MESSAGE_MODE          0x00000001
#define FILE_PIPE_QUEUE_OPERATION       0x00000000
#define FILE_PIPE_COMPLETE_OPERATION    0x00000001
#define FILE_PIPE_SERVER_END            0x00000001
#define FILE_PIPE_CLIENT_END            0x00000000
#define FILE_PIPE_DISCONNECTED_STATE    0x00000001
#define FILE_PIPE_LISTENING_STATE       0x00000002
#define FILE_PIPE_CONNECTED_STATE       0x00000003
#define FILE_PIPE_CLOSING_STATE         0x00000004

/* File attributes */
#define FILE_ATTRIBUTE_READONLY   0x0001
#define FILE_ATTRIBUTE_HIDDEN     0x0002
#define FILE_ATTRIBUTE_SYSTEM     0x0004
#define FILE_ATTRIBUTE_DIRECTORY  0x0010
#define FILE_ATTRIBUTE_ARCHIVE    0x0020
#define FILE_ATTRIBUTE_NORMAL     0x0080

/* Share flags */
#define FILE_SHARE_READ   0x0001
#define FILE_SHARE_WRITE  0x0002
#define FILE_SHARE_DELETE 0x0004

/* ============================================================================
 * Process / Thread information classes
 * ============================================================================ */
typedef enum _PROCESSINFOCLASS {
    ProcessBasicInformation = 0,
    ProcessIoCounters       = 2,
    ProcessVmCounters       = 3,
    ProcessTimes            = 4,
    ProcessBasePriority     = 5,
    ProcessDebugPort        = 7,
    ProcessPriorityClass    = 18,
    ProcessHandleCount      = 20,
    ProcessPriorityBoost    = 22,
    ProcessSessionInformation = 24,
    ProcessWow64Information = 26,
    ProcessImageFileName    = 27,
    ProcessBreakOnTermination = 29,
    ProcessDebugObjectHandle = 30,
    ProcessDebugFlags       = 31,
    ProcessExecuteFlags     = 34,
    ProcessCookie           = 36,
    ProcessImageInformation = 37,
    ProcessImageFileNameWin32 = 43,
} PROCESSINFOCLASS;

typedef enum _THREADINFOCLASS {
    ThreadBasicInformation  = 0,
    ThreadTimes             = 1,
    ThreadPriority          = 2,
    ThreadBasePriority      = 3,
    ThreadAffinityMask      = 4,
    ThreadImpersonationToken = 5,
    ThreadQuerySetWin32StartAddress = 9,
    ThreadAmILastThread     = 12,
    ThreadIsIoPending       = 16,
    ThreadHideFromDebugger  = 17,
    ThreadNameInformation   = 38,
} THREADINFOCLASS;

/* ============================================================================
 * System information classes
 * ============================================================================ */
typedef enum _SYSTEM_INFORMATION_CLASS {
    SystemBasicInformation          = 0,
    SystemPerformanceInformation    = 2,
    SystemTimeOfDayInformation      = 3,
    SystemProcessInformation        = 5,
    SystemFlagsInformation          = 9,
    SystemInterruptInformation      = 23,
    SystemTimeAdjustmentInformation = 28,
    SystemKernelDebuggerInformation = 35,
    SystemRegistryQuotaInformation  = 37,
    SystemCurrentTimeZoneInformation = 44,
    SystemTimeZoneInformation = 93,
    SystemDynamicTimeZoneInformation = 102,
    SystemProcessorPerformanceInformation = 8,
} SYSTEM_INFORMATION_CLASS;

/* ============================================================================
 * Memory protection
 * ============================================================================ */
#define PAGE_NOACCESS          0x01
#define PAGE_READONLY          0x02
#define PAGE_READWRITE         0x04
#define PAGE_WRITECOPY         0x08
#define PAGE_EXECUTE           0x10
#define PAGE_EXECUTE_READ      0x20
#define PAGE_EXECUTE_READWRITE 0x40
#define PAGE_GUARD             0x100

#define MEM_COMMIT      0x1000
#define MEM_RESERVE     0x2000
#define MEM_DECOMMIT    0x4000
#define MEM_RELEASE     0x8000
#define MEM_TOP_DOWN    0x100000
#define MEM_RESET       0x80000

/* ============================================================================
 * Key information classes
 * ============================================================================ */
typedef enum _KEY_INFORMATION_CLASS {
    KeyBasicInformation     = 0,
    KeyNodeInformation      = 1,
    KeyFullInformation      = 2,
    KeyNameInformation       = 3,
} KEY_INFORMATION_CLASS;

typedef enum _KEY_VALUE_INFORMATION_CLASS {
    KeyValueBasicInformation    = 0,
    KeyValueFullInformation     = 1,
    KeyValuePartialInformation  = 2,
} KEY_VALUE_INFORMATION_CLASS;

/* Registry types */
#define REG_NONE      0
#define REG_SZ        1
#define REG_EXPAND_SZ 2
#define REG_BINARY    3
#define REG_DWORD     4
#define REG_MULTI_SZ  7
#define REG_QWORD     11

/* ============================================================================
 * Token / Security
 * ============================================================================ */
typedef enum _TOKEN_INFORMATION_CLASS {
    TokenUser       = 1,
    TokenGroups     = 2,
    TokenPrivileges = 3,
    TokenOwner      = 4,
    TokenPrimaryGroup = 5,
    TokenDefaultDacl = 6,
    TokenSource = 7,
    TokenType       = 8,
    TokenImpersonationLevel = 9,
    TokenStatistics = 10,
    TokenSessionId  = 12,
    TokenElevationType = 18,
    TokenLinkedToken = 19,
    TokenElevation  = 20,
    TokenLogonSid   = 28,
} TOKEN_INFORMATION_CLASS;

/* ============================================================================
 * Section / Memory mapping
 * ============================================================================ */
typedef enum _SECTION_INHERIT {
    ViewShare = 1,
    ViewUnmap = 2,
} SECTION_INHERIT;

/* ============================================================================
 * Path Conversion Helpers
 * ============================================================================ */

/* File names: Windows programs use UTF-16, the kernel UTF-8.  (Every character above 127 used to
 * become '?' on the way in and every byte one WCHAR on the way out: a Windows program could not
 * create, open or list a name with an umlaut or any other non-ASCII character - Visual Studio's
 * installer stopped at "File(Glob <U+2026>).tmSnippet".) */
static inline int myos_wide_to_utf8(const WCHAR *src, int n, char *dst, int cap)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        unsigned int c = src[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && src[i + 1] >= 0xDC00 && src[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (src[i + 1] - 0xDC00);
            i++;
        }
        if (c < 0x80) { if (k + 1 > cap) break; dst[k++] = (char)c; }
        else if (c < 0x800) { if (k + 2 > cap) break; dst[k++] = (char)(0xC0 | (c >> 6)); dst[k++] = (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { if (k + 3 > cap) break; dst[k++] = (char)(0xE0 | (c >> 12)); dst[k++] = (char)(0x80 | ((c >> 6) & 0x3F)); dst[k++] = (char)(0x80 | (c & 0x3F)); }
        else { if (k + 4 > cap) break; dst[k++] = (char)(0xF0 | (c >> 18)); dst[k++] = (char)(0x80 | ((c >> 12) & 0x3F)); dst[k++] = (char)(0x80 | ((c >> 6) & 0x3F)); dst[k++] = (char)(0x80 | (c & 0x3F)); }
    }
    return k;
}

/* UTF-8 -> UTF-16; a byte that is not part of a valid sequence counts as Latin-1 (old names).
 * dst may be NULL (count only).  Returns the number of WCHARs. */
static inline int myos_utf8_to_wide(const char *src, int n, WCHAR *dst, int cap)
{
    const unsigned char *u = (const unsigned char *)src;
    int k = 0;
    for (int i = 0; i < n; ) {
        unsigned int c = u[i];
        int len = 1;
        if (c >= 0xC2 && c < 0xE0 && i + 1 < n && (u[i + 1] & 0xC0) == 0x80) {
            c = ((c & 0x1F) << 6) | (u[i + 1] & 0x3F); len = 2;
        } else if (c >= 0xE0 && c < 0xF0 && i + 2 < n && (u[i + 1] & 0xC0) == 0x80 && (u[i + 2] & 0xC0) == 0x80) {
            unsigned int v = ((c & 0x0F) << 12) | ((u[i + 1] & 0x3F) << 6) | (u[i + 2] & 0x3F);
            if (v >= 0x800 && !(v >= 0xD800 && v < 0xE000)) { c = v; len = 3; }
        } else if (c >= 0xF0 && c < 0xF5 && i + 3 < n && (u[i + 1] & 0xC0) == 0x80 && (u[i + 2] & 0xC0) == 0x80 && (u[i + 3] & 0xC0) == 0x80) {
            unsigned int v = ((c & 0x07) << 18) | ((u[i + 1] & 0x3F) << 12) | ((u[i + 2] & 0x3F) << 6) | (u[i + 3] & 0x3F);
            if (v >= 0x10000 && v < 0x110000) { c = v; len = 4; }
        }
        i += len;
        if (c >= 0x10000) {
            if (dst) { if (k + 2 > cap) break; dst[k] = (WCHAR)(0xD800 + ((c - 0x10000) >> 10)); dst[k + 1] = (WCHAR)(0xDC00 + ((c - 0x10000) & 0x3FF)); }
            k += 2;
        } else {
            if (dst) { if (k + 1 > cap) break; dst[k] = (WCHAR)c; }
            k++;
        }
    }
    return k;
}

/* Convert NT path to MyOS path.
 * NT paths like "\??\C:\foo\bar" or "\DosDevices\C:\foo" become "C:\foo\bar".
 * Also handles "\SystemRoot\..." -> "C:\WINDOWS\..."
 * Returns 0 on success, -1 on failure.
 */
extern void ntdll_myos_unc_map(char *path, int cap);   /* ntdll_myos_file.c: \\server\share\x -> X:\x for a connected network drive */
static inline int nt_path_to_myos(const WCHAR *nt_path, char *myos_path, int max_len) {
    if (!nt_path || !myos_path || max_len < 2) return -1;

    /* Convert WCHAR to char first (ASCII subset) */
    const WCHAR *src = nt_path;

    /* Skip common NT prefixes */
    /* \??\C:\... */
    if (src[0] == '\\' && src[1] == '?' && src[2] == '?' && src[3] == '\\') {
        src += 4;

        /* \??\unix\... — Wine's get_unix_full_path() wraps Unix-style paths
         * (anything starting with '/') in this prefix before calling NtOpenFile.
         * Strip the "unix" component (and its trailing separator) so the path
         * is presented to MyOS as the original Unix-style absolute path. */
        if ((src[0] == 'u' || src[0] == 'U') &&
            (src[1] == 'n' || src[1] == 'N') &&
            (src[2] == 'i' || src[2] == 'I') &&
            (src[3] == 'x' || src[3] == 'X') &&
            (src[4] == '\\' || src[4] == '/' || src[4] == 0))
        {
            src += 4;
            if (*src == '\\' || *src == '/') src++;
            /* Restore leading separator so the MyOS path stays absolute. */
            if (max_len >= 2) myos_path[0] = '/';
            int i = 1, wn = 0;
            while (src[wn]) wn++;
            i += myos_wide_to_utf8(src, wn, myos_path + 1, max_len - 2);
            myos_path[i] = '\0';
            for (int j = 0; j < i; j++)
                if (myos_path[j] == '\\') myos_path[j] = '/';
            return 0;
        }
        /* \??\UNC\server\share\... (what \\server\share\... becomes): the network drive that share is
         * connected as; a share that is not connected stays a UNC name, which opens nothing */
        if ((src[0] == 'U' || src[0] == 'u') && (src[1] == 'N' || src[1] == 'n') && (src[2] == 'C' || src[2] == 'c') &&
            (src[3] == '\\' || src[3] == '/') && max_len > 8)
        {
            int i = 2, wn = 0;
            src += 4;
            while (src[wn]) wn++;
            myos_path[0] = myos_path[1] = '\\';
            i += myos_wide_to_utf8(src, wn, myos_path + 2, max_len - 3);
            myos_path[i] = 0;
            for (int j = 0; j < i; j++) if (myos_path[j] == '/') myos_path[j] = '\\';
            ntdll_myos_unc_map(myos_path, max_len);
            return 0;
        }
    }
    /* \DosDevices\C:\... */
    else if (src[0] == '\\') {
        /* Check for \DosDevices\ prefix */
        const WCHAR dos[] = { 'D','o','s','D','e','v','i','c','e','s','\\',0 };
        const WCHAR *p = src + 1;
        const WCHAR *d = dos;
        int match = 1;
        while (*d) {
            if (*p != *d) { match = 0; break; }
            p++; d++;
        }
        if (match) src = p;
    }

    /* UTF-16 -> UTF-8 (the kernel's file names) */
    int i, wn = 0;
    while (src[wn]) wn++;
    i = myos_wide_to_utf8(src, wn, myos_path, max_len - 1);
    myos_path[i] = '\0';

    /* Convert forward slashes to backslashes */
    for (int j = 0; j < i; j++) {
        if (myos_path[j] == '/') myos_path[j] = '\\';
    }

    return 0;
}

/* Convert NT UNICODE_STRING path to MyOS char path */
static inline int nt_ustr_to_myos_path(const UNICODE_STRING *ustr, char *out, int max_len) {
    /* Respect UNICODE_STRING Length (callers like Wine's load_directory_fonts() strip trailing
     * backslashes by reducing Length without touching the buffer) - on a copy.  This used to
     * NUL-terminate the caller's buffer in place: a constant UNICODE_STRING lives in read-only
     * .rdata (the JDK's wepoll opens RTL_CONSTANT_STRING(L"\\Device\\Afd\\Wepoll") that way:
     * Gradle's launcher died with an access violation in Selector.open), a buffer with
     * MaximumLength == Length has no room for the NUL, and other threads read the string. */
    WCHAR tmp[1024];
    USHORT wchar_count;
    if (!ustr || !ustr->Buffer) return -1;
    wchar_count = ustr->Length / sizeof(WCHAR);
    if (wchar_count >= sizeof(tmp) / sizeof(tmp[0])) wchar_count = sizeof(tmp) / sizeof(tmp[0]) - 1;
    for (USHORT i = 0; i < wchar_count; i++) tmp[i] = ustr->Buffer[i];
    tmp[wchar_count] = 0;
    return nt_path_to_myos(tmp, out, max_len);
}

/* Convert MyOS error code to NTSTATUS */
static inline NTSTATUS myos_err_to_ntstatus(int err) {
    if (err >= 0) return STATUS_SUCCESS;
    switch (err) {
        case -1:  return STATUS_UNSUCCESSFUL;
        case -2:  return STATUS_NO_SUCH_FILE;
        case -3:  return STATUS_ACCESS_DENIED;
        case -4:  return STATUS_NO_MEMORY;
        case -5:  return STATUS_INVALID_PARAMETER;
        case -13: return STATUS_ACCESS_DENIED; /* EACCES */
        default:  return STATUS_UNSUCCESSFUL;
    }
}

/* Simple wcslen */
static inline size_t ntdll_wcslen(const WCHAR *s) {
    size_t len = 0;
    if (s) while (s[len]) len++;
    return len;
}

/* Simple wcscpy */
static inline WCHAR *ntdll_wcscpy(WCHAR *dst, const WCHAR *src) {
    WCHAR *d = dst;
    while ((*d++ = *src++));
    return dst;
}

/* char to WCHAR conversion: UTF-8 (kernel paths and names), stray bytes as Latin-1 */
static inline void char_to_wchar(WCHAR *dst, const char *src, int max_wchars) {
    int n = 0, i;
    if (max_wchars <= 0) return;
    while (src[n]) n++;
    i = myos_utf8_to_wide(src, n, dst, max_wchars - 1);
    dst[i] = 0;
}

/* Simple WCHAR to char conversion (ASCII only) */
static inline void wchar_to_char(char *dst, const WCHAR *src, int max_chars) {
    int i = 0;
    while (src[i] && i < max_chars - 1) {
        dst[i] = (src[i] < 128) ? (char)src[i] : '?';
        i++;
    }
    dst[i] = '\0';
}

/* Uppercase a character */
static inline char to_upper(char c) {
    return (c >= 'a' && c <= 'z') ? c - 32 : c;
}

/* Case-insensitive string compare */
static inline int str_icmp(const char *a, const char *b) {
    while (*a && *b) {
        char ca = to_upper(*a), cb = to_upper(*b);
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return to_upper(*a) - to_upper(*b);
}

#endif /* NTDLL_MYOS_HELPERS_H */
