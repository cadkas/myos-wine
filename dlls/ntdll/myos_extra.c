/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* myos_extra.c: functions of ntdll that Wine does not have and programs ask for by their names (WinDbg's engine).  What they answer was measured on Windows 11: build/apptest/apps/ntextra.c.
 * The 32-bit ntdll gets this file through wine/patches/0367. */

#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winnt.h"
#include "winternl.h"
#include "ntdll_misc.h"

#define ACQUIRE_REVERT        1             /* a token the thread has already is put aside */
#define ACQUIRE_PROCESS       2             /* the process's token itself, no copy for this thread */

#define ENVIRONMENT_TRANSLATE 1             /* the source has narrow characters */
#define ENVIRONMENT_FROM_OEM  2             /* .. of the console's code page */
#define ENVIRONMENT_EMPTY     4

struct acquired
{
    HANDLE            token;                /* whose privileges are changed */
    HANDLE            aside;                /* the thread's token from before */
    BOOL              own;                  /* the thread got a token only for this */
    TOKEN_PRIVILEGES *before;
};

/******************************************************************************
 *      RtlReleasePrivilege   (NTDLL.@)
 */
void WINAPI RtlReleasePrivilege( void *state )
{
    struct acquired *a = state;
    HANDLE back = a->aside;

    if (a->before->PrivilegeCount) NtAdjustPrivilegesToken( a->token, FALSE, a->before, 0, NULL, NULL );
    if (a->own || a->aside) NtSetInformationThread( GetCurrentThread(), ThreadImpersonationToken, &back, sizeof(back) );
    if (a->aside) NtClose( a->aside );
    NtClose( a->token );
    RtlFreeHeap( GetProcessHeap(), 0, a );
}

/******************************************************************************
 *      RtlAcquirePrivilege   (NTDLL.@)
 *
 * Switches privileges on until RtlReleasePrivilege: for this thread, which acts with a copy of the process's token meanwhile, or for the process.
 */
NTSTATUS WINAPI RtlAcquirePrivilege( ULONG *privileges, ULONG count, ULONG flags, void **state )
{
    ULONG size = offsetof( TOKEN_PRIVILEGES, Privileges[count ? count : 1] ), len = 0, i;
    TOKEN_PRIVILEGES *wanted;
    struct acquired *a;
    HANDLE none = 0;
    NTSTATUS status;

    if (flags & ~(ACQUIRE_REVERT | ACQUIRE_PROCESS)) return STATUS_INVALID_PARAMETER;
    if (!(a = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*a) + 2 * size ))) return STATUS_NO_MEMORY;
    wanted = (TOKEN_PRIVILEGES *)(a + 1);
    a->before = (TOKEN_PRIVILEGES *)((char *)wanted + size);
    wanted->PrivilegeCount = count;
    for (i = 0; i < count; i++)
    {
        wanted->Privileges[i].Luid.LowPart = privileges[i];
        wanted->Privileges[i].Attributes = SE_PRIVILEGE_ENABLED;
    }

    if (!NtOpenThreadToken( GetCurrentThread(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES | TOKEN_IMPERSONATE, TRUE, &a->token ) && (flags & ACQUIRE_REVERT))
    {
        a->aside = a->token;
        a->token = 0;
        NtSetInformationThread( GetCurrentThread(), ThreadImpersonationToken, &none, sizeof(none) );
    }
    status = STATUS_SUCCESS;
    if (!a->token)
    {
        if (flags & ACQUIRE_PROCESS) status = NtOpenProcessToken( GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &a->token );
        else if (!(status = RtlImpersonateSelf( SecurityImpersonation )))
        {
            a->own = TRUE;
            status = NtOpenThreadToken( GetCurrentThread(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, TRUE, &a->token );
        }
    }
    if (!status) status = NtAdjustPrivilegesToken( a->token, FALSE, wanted, size, a->before, &len );
    if (status == STATUS_NOT_ALL_ASSIGNED) status = STATUS_PRIVILEGE_NOT_HELD;
    if (NT_SUCCESS( status ))
    {
        *state = a;
        return STATUS_SUCCESS;
    }
    if (a->token) RtlReleasePrivilege( a );
    else
    {
        if (a->own || a->aside) NtSetInformationThread( GetCurrentThread(), ThreadImpersonationToken, &a->aside, sizeof(a->aside) );
        if (a->aside) NtClose( a->aside );
        RtlFreeHeap( GetProcessHeap(), 0, a );
    }
    return status;
}

/******************************************************************************
 *      RtlTryAcquirePebLock   (NTDLL.@)
 */
BOOLEAN WINAPI RtlTryAcquirePebLock(void)
{
    return RtlTryEnterCriticalSection( NtCurrentTeb()->Peb->FastPebLock );
}

/******************************************************************************
 *      RtlCreateEnvironmentEx   (NTDLL.@)
 */
NTSTATUS WINAPI RtlCreateEnvironmentEx( void *source, WCHAR **env, ULONG flags )
{
    SIZE_T len = 0;
    WCHAR *block;

    if (flags & ~(ENVIRONMENT_TRANSLATE | ENVIRONMENT_FROM_OEM | ENVIRONMENT_EMPTY)) return STATUS_INVALID_PARAMETER_3;
    if (flags & ENVIRONMENT_EMPTY) return RtlCreateEnvironment( FALSE, env );
    if (!source) return RtlCreateEnvironment( TRUE, env );

    if (flags & ENVIRONMENT_TRANSLATE)
    {
        const char *narrow = source;
        DWORD got = 0;

        while (narrow[len]) len += strlen( narrow + len ) + 1;
        len++;
        if (!(block = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, (len + 1) * sizeof(WCHAR) ))) return STATUS_NO_MEMORY;
        if (flags & ENVIRONMENT_FROM_OEM) RtlOemToUnicodeN( block, len * sizeof(WCHAR), &got, narrow, len );
        else RtlMultiByteToUnicodeN( block, len * sizeof(WCHAR), &got, narrow, len );
    }
    else
    {
        const WCHAR *wide = source;

        while (wide[len]) len += wcslen( wide + len ) + 1;
        len++;
        if (!(block = RtlAllocateHeap( GetProcessHeap(), 0, len * sizeof(WCHAR) ))) return STATUS_NO_MEMORY;
        memcpy( block, wide, len * sizeof(WCHAR) );
    }
    *env = block;
    return STATUS_SUCCESS;
}

/******************************************************************************
 *      RtlSetEnvironmentVar   (NTDLL.@)
 *
 * RtlSetEnvironmentVariable with lengths in characters.  Taking out what is not there is no error.
 */
NTSTATUS WINAPI RtlSetEnvironmentVar( WCHAR **env, const WCHAR *name, SIZE_T name_len, const WCHAR *value, SIZE_T value_len )
{
    UNICODE_STRING nameW, valueW;
    NTSTATUS status;

    if (name_len > 0x7ffe || (value && value_len > 0x7ffe)) return STATUS_INVALID_PARAMETER;
    nameW.Buffer = (WCHAR *)name;
    nameW.Length = nameW.MaximumLength = name_len * sizeof(WCHAR);
    valueW.Buffer = (WCHAR *)value;
    valueW.Length = valueW.MaximumLength = value ? value_len * sizeof(WCHAR) : 0;
    status = RtlSetEnvironmentVariable( env, &nameW, value ? &valueW : NULL );
    return status == STATUS_VARIABLE_NOT_FOUND ? STATUS_SUCCESS : status;
}
