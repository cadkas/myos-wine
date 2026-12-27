/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_env.c — PEB/TEB/Environment: Rtl* env → MyOS syscalls
 *
 * Provides PEB (Process Environment Block) and TEB (Thread Environment Block)
 * initialization, environment variable management, path manipulation,
 * and Unicode/ANSI string operations.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_arch.h"
#include "dll_debug.h"

/* --------------------------------------------------------------------------
 * PEB / TEB structures (simplified)
 * -------------------------------------------------------------------------- */
typedef struct _PEB_LDR_DATA {
    ULONG Length;
    UCHAR Initialized;
    /* ... simplified ... */
} PEB_LDR_DATA;

typedef struct _RTL_USER_PROCESS_PARAMETERS {
    ULONG MaximumLength;
    ULONG Length;
    ULONG Flags;
    ULONG DebugFlags;
    HANDLE ConsoleHandle;
    ULONG ConsoleFlags;
    HANDLE StandardInput;
    HANDLE StandardOutput;
    HANDLE StandardError;
    UNICODE_STRING CurrentDirectory;
    UNICODE_STRING DllPath;
    UNICODE_STRING ImagePathName;
    UNICODE_STRING CommandLine;
    PVOID Environment;
    ULONG StartingX;
    ULONG StartingY;
    ULONG CountX;
    ULONG CountY;
    /* ... */
} RTL_USER_PROCESS_PARAMETERS;

typedef struct _PEB {
    UCHAR InheritedAddressSpace;
    UCHAR ReadImageFileExecOptions;
    UCHAR BeingDebugged;
    UCHAR BitField;
    PVOID Mutant;
    PVOID ImageBaseAddress;
    PEB_LDR_DATA *Ldr;
    RTL_USER_PROCESS_PARAMETERS *ProcessParameters;
    /* ... simplified: only the most-used fields ... */
    ULONG NumberOfProcessors;
    ULONG NtGlobalFlag;
    LARGE_INTEGER CriticalSectionTimeout;
    SIZE_T HeapSegmentReserve;
    SIZE_T HeapSegmentCommit;
    SIZE_T HeapDeCommitTotalFreeThreshold;
    SIZE_T HeapDeCommitFreeBlockThreshold;
    ULONG NumberOfHeaps;
    ULONG MaximumNumberOfHeaps;
    PVOID *ProcessHeaps;
    PVOID GdiSharedHandleTable;
    ULONG OSMajorVersion;
    ULONG OSMinorVersion;
    USHORT OSBuildNumber;
    USHORT OSCSDVersion;
    ULONG OSPlatformId;
    ULONG SessionId;
} PEB;

typedef struct _ANSI_STRING {
    USHORT Length;
    USHORT MaximumLength;
    char *Buffer;
} ANSI_STRING, *PANSI_STRING;

void * __stdcall NtCurrentTeb(void);

/* --------------------------------------------------------------------------
 * RtlGetCurrentPeb
 *
 * Owned by Wine process.c once that file is built into ntdll.dll.
 * -------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------
 * NtCurrentTeb — Return TEB base for MyOS Wine processes
 *
 * Since the SMP work (2026-10-18) the kernel sets IA32_GS_BASE to the
 * current thread's TEB alias (0x20000 + tid*0x10000) on every switch-in, so
 * gs:[0x30] (TEB.Self) is the per-thread TEB.  Page 0 still holds the
 * process leader's TEB for compatibility, but reading *(void **)0x30 there
 * makes every thread look like the leader (wrong thread ids, P19 hangs).
 * -------------------------------------------------------------------------- */
void * __stdcall NtCurrentTeb(void)
{
    void *teb;
    teb = myos_arch_teb_self();
    return teb;
}

/* --------------------------------------------------------------------------
 * RTL Environment Variable Functions
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall RtlCreateEnvironment(UCHAR Inherit, PVOID *Environment)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCreateEnvironment"); DBG_ARG_UINT("Inherit", Inherit); DBG_SEP(); DBG_ARG_HEX("Environment", Environment); DBG_END_ARGS();
    (void)Inherit;
    if (Environment) *Environment = NULL;
    return STATUS_SUCCESS;
}

void __stdcall RtlDestroyEnvironment(PVOID Environment)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlDestroyEnvironment"); DBG_ARG_HEX("Environment", Environment); DBG_END_ARGS();
    (void)Environment;
}

NTSTATUS __stdcall RtlSetEnvironmentVariable(
    PVOID *Environment,
    PUNICODE_STRING Name,
    PUNICODE_STRING Value)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetEnvironmentVariable");
    DBG_ARG_HEX("Environment", Environment);
    DBG_SEP(); DBG_ARG_HEX("Name", Name);
    DBG_SEP(); DBG_ARG_HEX("Value", Value);
    DBG_END_ARGS();
    (void)Environment;
    if (!Name || !Name->Buffer) return STATUS_INVALID_PARAMETER;

    char name_a[256], value_a[1024];
    wchar_to_char(name_a, Name->Buffer, sizeof(name_a));

    if (Value && Value->Buffer) {
        wchar_to_char(value_a, Value->Buffer, sizeof(value_a));
        myos_setenv(name_a, value_a);
    } else {
        myos_setenv(name_a, ""); /* Unset = empty */
    }

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlQueryEnvironmentVariable_U(
    PVOID Environment,
    PUNICODE_STRING Name,
    PUNICODE_STRING Value)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryEnvironmentVariable_U");
    DBG_ARG_HEX("Environment", Environment);
    DBG_SEP(); DBG_ARG_HEX("Name", Name);
    DBG_SEP(); DBG_ARG_HEX("Value", Value);
    DBG_END_ARGS();
    (void)Environment;
    if (!Name || !Name->Buffer || !Value) return STATUS_INVALID_PARAMETER;

    char name_a[256];
    wchar_to_char(name_a, Name->Buffer, sizeof(name_a));

    const char *val = myos_getenv(name_a);
    if (!val) return STATUS_VARIABLE_NOT_FOUND;

    /* Convert to WCHAR */
    size_t len = strlen(val);
    size_t wlen = len * sizeof(WCHAR);

    if (wlen > Value->MaximumLength) {
        Value->Length = (USHORT)wlen;
        return STATUS_BUFFER_TOO_SMALL;
    }

    char_to_wchar(Value->Buffer, val, Value->MaximumLength / sizeof(WCHAR));
    Value->Length = (USHORT)wlen;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlExpandEnvironmentStrings_U(
    PVOID Environment,
    PUNICODE_STRING Source,
    PUNICODE_STRING Destination,
    PULONG ReturnedLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlExpandEnvironmentStrings_U");
    DBG_ARG_HEX("Environment", Environment);
    DBG_SEP(); DBG_ARG_HEX("Source", Source);
    DBG_SEP(); DBG_ARG_HEX("Destination", Destination);
    DBG_SEP(); DBG_ARG_HEX("ReturnedLength", ReturnedLength);
    DBG_END_ARGS();
    (void)Environment;
    if (!Source || !Destination) return STATUS_INVALID_PARAMETER;

    /* Simple copy — no expansion for now */
    USHORT copy_len = Source->Length;
    if (copy_len > Destination->MaximumLength - sizeof(WCHAR))
        copy_len = Destination->MaximumLength - sizeof(WCHAR);

    if (Source->Buffer && Destination->Buffer) {
        memcpy(Destination->Buffer, Source->Buffer, copy_len);
        Destination->Buffer[copy_len / sizeof(WCHAR)] = 0;
    }
    Destination->Length = copy_len;

    if (ReturnedLength) *ReturnedLength = copy_len + sizeof(WCHAR);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * RTL Path Functions
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall RtlGetCurrentDirectory_U(ULONG BufferLength, LPWSTR Buffer)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGetCurrentDirectory_U"); DBG_ARG_UINT("BufferLength", BufferLength); DBG_SEP(); DBG_ARG_WSTR("Buffer", Buffer); DBG_END_ARGS();
    if (!Buffer || BufferLength < 4) return STATUS_BUFFER_TOO_SMALL;

    char cwd[512];
    const char *cwdp = myos_getcwd();
    if (cwdp) { strncpy(cwd, cwdp, sizeof(cwd) - 1); cwd[sizeof(cwd) - 1] = '\0'; }
    else { cwd[0] = 'C'; cwd[1] = ':'; cwd[2] = '\\'; cwd[3] = '\0'; }

    ULONG i = 0;
    while (cwd[i] && (i + 1) * sizeof(WCHAR) < BufferLength) {
        Buffer[i] = (WCHAR)(unsigned char)cwd[i];
        i++;
    }
    Buffer[i] = 0;

    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlSetCurrentDirectory_U(PUNICODE_STRING PathName)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetCurrentDirectory_U"); DBG_ARG_HEX("PathName", PathName); DBG_END_ARGS();
    if (!PathName || !PathName->Buffer) return STATUS_INVALID_PARAMETER;

    char path[512];
    wchar_to_char(path, PathName->Buffer, sizeof(path));
    myos_chdir(path);
    return STATUS_SUCCESS;
}

UCHAR __stdcall RtlDosPathNameToNtPathName_U(
    LPCWSTR DosFileName,
    PUNICODE_STRING NtFileName,
    LPWSTR *FilePart,
    PVOID RelativeName)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlDosPathNameToNtPathName_U");
    DBG_ARG_WSTR("DosFileName", DosFileName);
    DBG_SEP(); DBG_ARG_HEX("NtFileName", NtFileName);
    DBG_SEP(); DBG_ARG_HEX("FilePart", FilePart);
    DBG_SEP(); DBG_ARG_HEX("RelativeName", RelativeName);
    DBG_END_ARGS();
    (void)RelativeName;

    if (!DosFileName || !NtFileName) return 0;

    /* Prepend \??\ to make it an NT path. Normalize forward slashes to
     * backslashes while copying — Win32 accepts either as a path separator,
     * and the rest of the NT plumbing (NtCreateFile path split, FilePart
     * extraction below, etc.) assumes '\' only. Without this, paths like
     * "/*" or "/FONTS" arrive at NtOpenFile as "\??\/..." with the forward
     * slash treated as part of the filename, and the directory-open step
     * fails with an empty MyOS path. */
    static WCHAR nt_buf[1024];
    static const WCHAR prefix[] = { '\\','?','?','\\', 0 };

    int pi = 0;
    while (prefix[pi]) { nt_buf[pi] = prefix[pi]; pi++; }

    int di = 0;
    while (DosFileName[di] && pi < 1020) {
        WCHAR c = DosFileName[di++];
        if (c == '/') c = '\\';
        nt_buf[pi++] = c;
    }
    nt_buf[pi] = 0;

    NtFileName->Buffer = nt_buf;
    NtFileName->Length = (USHORT)(pi * sizeof(WCHAR));
    NtFileName->MaximumLength = sizeof(nt_buf);

    if (FilePart) {
        /* Find last backslash — safe now because we just normalized forward
         * slashes above, so '\' is the only separator. */
        WCHAR *last = NULL;
        for (WCHAR *p = nt_buf; *p; p++) {
            if (*p == '\\') last = p;
        }
        *FilePart = last ? last + 1 : nt_buf;
    }

    return 1;
}

/* --------------------------------------------------------------------------
 * RTL String Functions — REMOVED (now provided by Wine's rtlstr.c / path.c)
 * Removed: RtlDosSearchPath_U, RtlInitUnicodeString, RtlFreeUnicodeString,
 *          RtlCreateUnicodeStringFromAsciiz, RtlUnicodeStringToAnsiString,
 *          RtlAnsiStringToUnicodeString, RtlFreeAnsiString, RtlInitAnsiString,
 *          RtlInitString, RtlFreeString, RtlCompareUnicodeString,
 *          RtlEqualUnicodeString, RtlCopyUnicodeString,
 *          RtlAppendUnicodeStringToString, RtlAppendUnicodeToString
 * -------------------------------------------------------------------------- */

NTSTATUS __stdcall RtlUpcaseUnicodeString(PUNICODE_STRING dest, PCUNICODE_STRING src, UCHAR alloc)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUpcaseUnicodeString");
    DBG_ARG_HEX("dest", dest);
    DBG_SEP(); DBG_ARG_HEX("src", src);
    DBG_SEP(); DBG_ARG_UINT("alloc", alloc);
    DBG_END_ARGS();
    if (!dest || !src) return STATUS_INVALID_PARAMETER;
    if (alloc) {
        dest->Buffer = (WCHAR *)myos_alloc(src->Length + sizeof(WCHAR));
        if (!dest->Buffer) return STATUS_NO_MEMORY;
        dest->MaximumLength = src->Length + sizeof(WCHAR);
    }
    USHORT chars = src->Length / sizeof(WCHAR);
    for (USHORT i = 0; i < chars; i++) {
        WCHAR c = src->Buffer[i];
        dest->Buffer[i] = (c >= 'a' && c <= 'z') ? c - 32 : c;
    }
    dest->Buffer[chars] = 0;
    dest->Length = src->Length;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlDowncaseUnicodeString(PUNICODE_STRING dest, PCUNICODE_STRING src, UCHAR alloc)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlDowncaseUnicodeString");
    DBG_ARG_HEX("dest", dest);
    DBG_SEP(); DBG_ARG_HEX("src", src);
    DBG_SEP(); DBG_ARG_UINT("alloc", alloc);
    DBG_END_ARGS();
    if (!dest || !src) return STATUS_INVALID_PARAMETER;
    if (alloc) {
        dest->Buffer = (WCHAR *)myos_alloc(src->Length + sizeof(WCHAR));
        if (!dest->Buffer) return STATUS_NO_MEMORY;
        dest->MaximumLength = src->Length + sizeof(WCHAR);
    }
    USHORT chars = src->Length / sizeof(WCHAR);
    for (USHORT i = 0; i < chars; i++) {
        WCHAR c = src->Buffer[i];
        dest->Buffer[i] = (c >= 'A' && c <= 'Z') ? c + 32 : c;
    }
    dest->Buffer[chars] = 0;
    dest->Length = src->Length;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlHashUnicodeString(PCUNICODE_STRING str, UCHAR CaseInSensitive,
                                          ULONG HashAlgorithm, PULONG HashValue)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlHashUnicodeString");
    DBG_ARG_HEX("str", str);
    DBG_SEP(); DBG_ARG_UINT("CaseInSensitive", CaseInSensitive);
    DBG_SEP(); DBG_ARG_UINT("HashAlgorithm", HashAlgorithm);
    DBG_SEP(); DBG_ARG_HEX("HashValue", HashValue);
    DBG_END_ARGS();
    (void)HashAlgorithm;
    if (!str || !HashValue) return STATUS_INVALID_PARAMETER;
    ULONG hash = 0;
    USHORT chars = str->Length / sizeof(WCHAR);
    for (USHORT i = 0; i < chars; i++) {
        WCHAR c = str->Buffer[i];
        if (CaseInSensitive && c >= 'a' && c <= 'z') c -= 32;
        hash = hash * 65599 + c;
    }
    *HashValue = hash;
    return STATUS_SUCCESS;
}

/* RtlUnicodeToMultiByteN, RtlMultiByteToUnicodeN — now in ntdll_myos_wine_shim.c */

NTSTATUS __stdcall RtlUnicodeToMultiByteSize(PULONG size, const WCHAR *ustr, ULONG ulen)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUnicodeToMultiByteSize");
    DBG_ARG_HEX("size", size);
    DBG_SEP(); DBG_ARG_WSTR("ustr", ustr);
    DBG_SEP(); DBG_ARG_UINT("ulen", ulen);
    DBG_END_ARGS();
    if (size) *size = ulen / sizeof(WCHAR);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall RtlMultiByteToUnicodeSize(PULONG size, const char *mbstr, ULONG mblen)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlMultiByteToUnicodeSize");
    DBG_ARG_HEX("size", size);
    DBG_SEP(); DBG_ARG_STR("mbstr", mbstr);
    DBG_SEP(); DBG_ARG_UINT("mblen", mblen);
    DBG_END_ARGS();
    (void)mbstr;
    if (size) *size = mblen * sizeof(WCHAR);
    return STATUS_SUCCESS;
}

/* RtlCompareString, RtlEqualString, RtlCopyString, RtlUpperString — now in Wine's rtlstr.c */
