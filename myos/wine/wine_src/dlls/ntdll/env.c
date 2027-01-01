/*
 * Ntdll environment functions
 *
 * Copyright 1996, 1998 Alexandre Julliard
 * Copyright 2003       Eric Pouech
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <assert.h>
#include <stdarg.h>
#include <sys/types.h>

#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"
#include "wine/debug.h"
#include "ntdll_misc.h"
#include "winnt.h"

WINE_DEFAULT_DEBUG_CHANNEL(environ);

extern NTSTATUS __cdecl DbgPrint(const char *fmt, ...);

static WCHAR empty[] = L"";
static const UNICODE_STRING empty_str = { 0, sizeof(empty), empty };
static const UNICODE_STRING null_str = { 0, 0, NULL };

static const BOOL is_win64 = (sizeof(void *) > sizeof(int));

static int myos_env_debug_tolower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int myos_env_debug_unistr_contains(const UNICODE_STRING *str, const char *needle)
{
    size_t needle_len, count;

    if (!str || !str->Buffer || !needle) return 0;
    needle_len = strlen(needle);
    if (!needle_len) return 1;

    count = str->Length / sizeof(WCHAR);
    for (size_t pos = 0; pos < count; pos++)
    {
        size_t i;

        for (i = 0; i < needle_len; i++)
        {
            if (pos + i >= count) return 0;
            if (myos_env_debug_tolower((int)str->Buffer[pos + i]) !=
                myos_env_debug_tolower((unsigned char)needle[i]))
                break;
        }
        if (i == needle_len) return 1;
    }
    return 0;
}

static void myos_env_debug_copy_unistr(char *dst, size_t dst_len, const UNICODE_STRING *src)
{
    size_t pos = 0, count;

    if (!dst || !dst_len) return;
    dst[0] = 0;
    if (!src || !src->Buffer) return;

    count = src->Length / sizeof(WCHAR);
    while (pos + 1 < dst_len && pos < count)
    {
        WCHAR c = src->Buffer[pos];
        dst[pos++] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    dst[pos] = 0;
}

static inline SIZE_T get_env_length( const WCHAR *env )
{
    const WCHAR *end = env;
    while (*end) end += wcslen(end) + 1;
    return end + 1 - env;
}

static UNICODE_STRING *get_machine_name( USHORT machine, UNICODE_STRING *str )
{
    switch (machine)
    {
    case IMAGE_FILE_MACHINE_I386:  RtlInitUnicodeString( str, L"x86" ); break;
    case IMAGE_FILE_MACHINE_AMD64: RtlInitUnicodeString( str, L"AMD64" ); break;
    case IMAGE_FILE_MACHINE_ARMNT: RtlInitUnicodeString( str, L"ARM" ); break;
    case IMAGE_FILE_MACHINE_ARM64: RtlInitUnicodeString( str, L"ARM64" ); break;
    default:                       RtlInitUnicodeString( str, L"Unknown" ); break;
    }
    return str;
}

/***********************************************************************
 *           set_wow64_environment
 *
 * Set the environment variables that change across 32/64/Wow64.
 */
static void set_wow64_environment( WCHAR **env )
{
    WCHAR buf[256];
    UNICODE_STRING arch_strW = RTL_CONSTANT_STRING( L"PROCESSOR_ARCHITECTURE" );
    UNICODE_STRING arch6432_strW = RTL_CONSTANT_STRING( L"PROCESSOR_ARCHITEW6432" );
    UNICODE_STRING valW = { 0, sizeof(buf), buf };
    UNICODE_STRING nameW;
    USHORT machine = RtlImageNtHeader( NtCurrentTeb()->Peb->ImageBaseAddress )->FileHeader.Machine;

    /* set the PROCESSOR_ARCHITECTURE variable */

    RtlSetEnvironmentVariable( env, &arch_strW, get_machine_name( current_machine, &nameW ));
    if (!is_win64 && NtCurrentTeb()->WowTebOffset)
    {
        RtlWow64GetProcessMachines( GetCurrentProcess(), NULL, &machine );
        RtlSetEnvironmentVariable( env, &arch6432_strW, get_machine_name( machine, &nameW ));
    }
    else RtlSetEnvironmentVariable( env, &arch6432_strW, NULL );

    /* set the ProgramFiles variables */

    RtlInitUnicodeString( &nameW, is_win64 ? L"ProgramW6432" : L"ProgramFiles(x86)" );
    if (!RtlQueryEnvironmentVariable_U( *env, &nameW, &valW ))
    {
        RtlInitUnicodeString( &nameW, L"ProgramFiles" );
        RtlSetEnvironmentVariable( env, &nameW, &valW );
    }

    /* set the CommonProgramFiles variables */

    RtlInitUnicodeString( &nameW, is_win64 ? L"CommonProgramW6432" : L"CommonProgramFiles(x86)" );
    if (!RtlQueryEnvironmentVariable_U( *env, &nameW, &valW ))
    {
        RtlInitUnicodeString( &nameW, L"CommonProgramFiles" );
        RtlSetEnvironmentVariable( env, &nameW, &valW );
    }

    RtlReAllocateHeap( GetProcessHeap(), HEAP_REALLOC_IN_PLACE_ONLY, *env,
                       get_env_length(*env) * sizeof(WCHAR) );
}


/******************************************************************************
 *  RtlAcquirePebLock		[NTDLL.@]
 */
void WINAPI RtlAcquirePebLock(void)
{
    RtlEnterCriticalSection( NtCurrentTeb()->Peb->FastPebLock );
}

/******************************************************************************
 *  RtlReleasePebLock		[NTDLL.@]
 */
void WINAPI RtlReleasePebLock(void)
{
    RtlLeaveCriticalSection( NtCurrentTeb()->Peb->FastPebLock );
}

/******************************************************************************
 *  RtlCreateEnvironment		[NTDLL.@]
 */
NTSTATUS WINAPI RtlCreateEnvironment(BOOLEAN inherit, PWSTR* env)
{
    SIZE_T size;

    TRACE("(%u,%p)!\n", inherit, env);

    if (inherit)
    {
        RtlAcquirePebLock();
        size = get_env_length( NtCurrentTeb()->Peb->ProcessParameters->Environment ) * sizeof(WCHAR);
        if ((*env = RtlAllocateHeap( GetProcessHeap(), 0, size )))
            memcpy( *env, NtCurrentTeb()->Peb->ProcessParameters->Environment, size );
        RtlReleasePebLock();
    }
    else *env = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(WCHAR) );

    return *env ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

/******************************************************************************
 *  RtlDestroyEnvironment		[NTDLL.@]
 */
NTSTATUS WINAPI RtlDestroyEnvironment(PWSTR env) 
{
    RtlFreeHeap( GetProcessHeap(), 0, env );
    return STATUS_SUCCESS;
}

static LPCWSTR ENV_FindVariable(PCWSTR var, PCWSTR name, unsigned namelen)
{
    while (*var)
    {
        /* match var names, but avoid setting a var with a name including a '='
         * (a starting '=' is valid though)
         */
        unsigned int len = wcslen( var );
        if (len > namelen &&
            var[namelen] == '=' &&
            !RtlCompareUnicodeStrings( var, namelen, name, namelen, TRUE ) &&
            wcschr(var + 1, '=') == var + namelen)
        {
            return var + namelen + 1;
        }
        var += len + 1;
    }
    return NULL;
}

#ifdef MYOS_WINE
extern const char *myos_getenv( const char *key );

#define MYOS_ENV_CACHE_SLOTS     64
#define MYOS_ENV_CACHE_NAME_MAX  128
#define MYOS_ENV_CACHE_VALUE_MAX 512

struct myos_env_cache_entry
{
    BOOL valid;
    BOOL found;
    char name[MYOS_ENV_CACHE_NAME_MAX];
    char value[MYOS_ENV_CACHE_VALUE_MAX];
    SIZE_T value_len;
};

static RTL_CRITICAL_SECTION myos_env_cache_section;
static RTL_CRITICAL_SECTION_DEBUG myos_env_cache_critsect_debug =
{
    0, 0, &myos_env_cache_section,
    { &myos_env_cache_critsect_debug.ProcessLocksList, &myos_env_cache_critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": myos_env_cache_section") }
};
static RTL_CRITICAL_SECTION myos_env_cache_section = { &myos_env_cache_critsect_debug, -1, 0, 0, 0, 0 };
static struct myos_env_cache_entry myos_env_cache[MYOS_ENV_CACHE_SLOTS];
static unsigned int myos_env_cache_next;

static BOOL myos_env_name_equals( const char *a, const char *b )
{
    while (*a || *b)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return FALSE;
        if (*a) a++;
        if (*b) b++;
    }
    return TRUE;
}

static BOOL myos_env_cache_lookup( const char *name, BOOL *found, char *value,
                                   SIZE_T value_max, SIZE_T *value_len )
{
    BOOL cached = FALSE;

    RtlEnterCriticalSection( &myos_env_cache_section );
    for (unsigned int i = 0; i < MYOS_ENV_CACHE_SLOTS; i++)
    {
        struct myos_env_cache_entry *entry = &myos_env_cache[i];
        if (!entry->valid || !myos_env_name_equals( entry->name, name )) continue;

        *found = entry->found;
        *value_len = entry->value_len;
        if (entry->found && value && value_max)
        {
            SIZE_T copy = entry->value_len < value_max - 1 ? entry->value_len : value_max - 1;
            memcpy( value, entry->value, copy );
            value[copy] = 0;
        }
        cached = TRUE;
        break;
    }
    RtlLeaveCriticalSection( &myos_env_cache_section );
    return cached;
}

static void myos_env_cache_store( const char *name, const char *value, SIZE_T value_len )
{
    struct myos_env_cache_entry *entry;
    unsigned int slot;

    if (value && value_len >= MYOS_ENV_CACHE_VALUE_MAX) return;

    RtlEnterCriticalSection( &myos_env_cache_section );
    slot = myos_env_cache_next++ % MYOS_ENV_CACHE_SLOTS;
    entry = &myos_env_cache[slot];
    memset( entry, 0, sizeof(*entry) );
    for (unsigned int i = 0; name[i] && i < MYOS_ENV_CACHE_NAME_MAX - 1; i++)
        entry->name[i] = name[i];
    entry->found = !!value;
    entry->value_len = value ? value_len : 0;
    if (value)
    {
        memcpy( entry->value, value, value_len );
        entry->value[value_len] = 0;
    }
    entry->valid = TRUE;
    RtlLeaveCriticalSection( &myos_env_cache_section );
}

static NTSTATUS query_myos_environment_variable( const WCHAR *name, unsigned namelen,
                                                 UNICODE_STRING *value )
{
    char name_a[128];
    char cached_value[MYOS_ENV_CACHE_VALUE_MAX];
    const char *var;
    SIZE_T len = 0;
    unsigned int i;
    BOOL cached_found;

    if (namelen >= sizeof(name_a)) return STATUS_VARIABLE_NOT_FOUND;
    for (i = 0; i < namelen; i++)
    {
        if (name[i] > 0x7f) return STATUS_VARIABLE_NOT_FOUND;
        name_a[i] = (char)name[i];
    }
    name_a[namelen] = 0;

    if (myos_env_cache_lookup( name_a, &cached_found, cached_value,
                               sizeof(cached_value), &len ))
    {
        if (!cached_found) return STATUS_VARIABLE_NOT_FOUND;
        var = cached_value;
    }
    else
    {
        if (!(var = myos_getenv( name_a )))
        {
            myos_env_cache_store( name_a, NULL, 0 );
            return STATUS_VARIABLE_NOT_FOUND;
        }
        while (var[len]) len++;
        myos_env_cache_store( name_a, var, len );
    }
    while (var[len]) len++;

    value->Length = len * sizeof(WCHAR);
    if (value->Length > value->MaximumLength) return STATUS_BUFFER_TOO_SMALL;

    if (value->Buffer && value->MaximumLength)
    {
        SIZE_T max = value->MaximumLength / sizeof(WCHAR);
        SIZE_T copy = len < max ? len : max;
        for (i = 0; i < copy; i++) value->Buffer[i] = (unsigned char)var[i];
        if (copy < max) value->Buffer[copy] = 0;
    }
    return STATUS_SUCCESS;
}
#endif

/******************************************************************
 *		RtlQueryEnvironmentVariable_U   [NTDLL.@]
 *
 * NOTES: when the buffer is too small, the string is not written, but if the
 *      terminating null char is the only char that cannot be written, then
 *      all chars (except the null) are written and success is returned
 *      (behavior of Win2k at least)
 */
NTSTATUS WINAPI RtlQueryEnvironmentVariable_U(PWSTR env,
                                              PUNICODE_STRING name,
                                              PUNICODE_STRING value)
{
    NTSTATUS    nts = STATUS_VARIABLE_NOT_FOUND;
    PCWSTR      var;
    unsigned    namelen;

    TRACE("%p %s %p\n", env, debugstr_us(name), value);

    value->Length = 0;
    namelen = name->Length / sizeof(WCHAR);
    if (!namelen) return nts;

    if (!env)
    {
        RtlAcquirePebLock();
        var = NtCurrentTeb()->Peb->ProcessParameters->Environment;
    }
    else var = env;

    var = ENV_FindVariable(var, name->Buffer, namelen);
    if (var != NULL)
    {
        value->Length = wcslen(var) * sizeof(WCHAR);

        if (value->Length <= value->MaximumLength)
        {
            memmove(value->Buffer, var, min(value->Length + sizeof(WCHAR), value->MaximumLength));
            nts = STATUS_SUCCESS;
        }
        else nts = STATUS_BUFFER_TOO_SMALL;
    }

    if (!env) RtlReleasePebLock();

#ifdef MYOS_WINE
    if (nts == STATUS_VARIABLE_NOT_FOUND && !env)
        nts = query_myos_environment_variable( name->Buffer, namelen, value );
#endif

    return nts;
}


/******************************************************************
 *		RtlQueryEnvironmentVariable   [NTDLL.@]
 */
NTSTATUS WINAPI RtlQueryEnvironmentVariable( WCHAR *env, const WCHAR *name, SIZE_T namelen,
                                             WCHAR *value, SIZE_T value_length, SIZE_T *return_length )
{
    NTSTATUS nts = STATUS_VARIABLE_NOT_FOUND;
    SIZE_T len = 0;
    const WCHAR *var;

    if (!namelen) return nts;

    if (!env)
    {
        RtlAcquirePebLock();
        var = NtCurrentTeb()->Peb->ProcessParameters->Environment;
    }
    else var = env;

    var = ENV_FindVariable(var, name, namelen);
    if (var != NULL)
    {
        len = wcslen(var);
        if (len <= value_length)
        {
            memcpy(value, var, min(len + 1, value_length) * sizeof(WCHAR));
            nts = STATUS_SUCCESS;
        }
        else
        {
            len++;
            nts = STATUS_BUFFER_TOO_SMALL;
        }
    }
    *return_length = len;

    if (!env) RtlReleasePebLock();

    return nts;
}

/******************************************************************
 *		RtlSetCurrentEnvironment        [NTDLL.@]
 *
 */
void WINAPI RtlSetCurrentEnvironment(PWSTR new_env, PWSTR* old_env)
{
    WCHAR *prev;

    TRACE("(%p %p)\n", new_env, old_env);

    RtlAcquirePebLock();

    prev = NtCurrentTeb()->Peb->ProcessParameters->Environment;
    NtCurrentTeb()->Peb->ProcessParameters->Environment = new_env;
    NtCurrentTeb()->Peb->ProcessParameters->EnvironmentSize = RtlSizeHeap( GetProcessHeap(), 0, new_env );

    RtlReleasePebLock();

    if (old_env)
        *old_env = prev;
    else
        RtlDestroyEnvironment( prev );
}


#ifdef MYOS_WINE
/* A program deletes a variable: RtlQueryEnvironmentVariable_U asks the kernel's list for names the process does not have, and found
 * it there again.  The Epic Games launcher deletes one "while it exists" and never got any further (2026-12-23). */
static void myos_forget_environment_variable( const WCHAR *name, int namelen )
{
    extern int myos_setenv( const char *name, const char *value );
    char name_a[128];
    int i;

    if (namelen >= (int)sizeof(name_a)) return;
    for (i = 0; i < namelen; i++)
    {
        if (name[i] > 0x7f) return;
        name_a[i] = (char)name[i];
    }
    name_a[namelen] = 0;
    myos_setenv( name_a, NULL );
    RtlEnterCriticalSection( &myos_env_cache_section );
    for (i = 0; i < MYOS_ENV_CACHE_SLOTS; i++)
        if (myos_env_cache[i].valid && myos_env_name_equals( myos_env_cache[i].name, name_a )) myos_env_cache[i].valid = FALSE;
    RtlLeaveCriticalSection( &myos_env_cache_section );
}
#endif

/******************************************************************************
 *  RtlSetEnvironmentVariable		[NTDLL.@]
 */
NTSTATUS WINAPI RtlSetEnvironmentVariable(PWSTR* penv, PUNICODE_STRING name, 
                                          PUNICODE_STRING value)
{
    INT varlen, len, old_size;
    LPWSTR      p, env;
    NTSTATUS    nts = STATUS_SUCCESS;

    TRACE("(%p, %s, %s)\n", penv, debugstr_us(name), debugstr_us(value));

    if (!name || !name->Buffer || !name->Length)
        return STATUS_INVALID_PARAMETER_1;

    len = name->Length / sizeof(WCHAR);

#ifdef MYOS_WINE
    if (!penv && !value) myos_forget_environment_variable( name->Buffer, len );
#endif

    /* variable names can't contain a '=' except as a first character */
    for (p = name->Buffer + 1; p < name->Buffer + len; p++)
        if (*p == '=') return STATUS_INVALID_PARAMETER;

    if (!penv)
    {
        RtlAcquirePebLock();
        env = NtCurrentTeb()->Peb->ProcessParameters->Environment;
    } else env = *penv;

    old_size = get_env_length( env );

    /* Find a place to insert the string */
    for (p = env; *p; p += varlen + 1)
    {
        varlen = wcslen(p);
        if (varlen > len && p[len] == '=' &&
            !RtlCompareUnicodeStrings( name->Buffer, len, p, len, TRUE )) break;
    }
    if (!value && !*p) goto done;  /* Value to remove doesn't exist */

    /* Realloc the buffer */
    len = value ? len + value->Length / sizeof(WCHAR) + 2 : 0;
    if (*p) len -= wcslen(p) + 1;  /* The name already exists */

    if (len < 0)
    {
        LPWSTR next = p + wcslen(p) + 1;  /* We know there is a next one */
        memmove(next + len, next, (old_size - (next - env)) * sizeof(WCHAR));
    }

    if ((old_size + len) * sizeof(WCHAR) > RtlSizeHeap( GetProcessHeap(), 0, env ))
    {
        SIZE_T new_size = (old_size + len) * sizeof(WCHAR);
        LPWSTR new_env = RtlAllocateHeap( GetProcessHeap(), 0, new_size );

        if (!new_env)
        {
            nts = STATUS_NO_MEMORY;
            goto done;
        }
        memcpy(new_env, env, (p - env) * sizeof(WCHAR));
        memcpy(new_env + (p - env) + len, p, (old_size - (p - env)) * sizeof(WCHAR));
        p = new_env + (p - env);

        RtlDestroyEnvironment(env);
        if (!penv)
        {
            NtCurrentTeb()->Peb->ProcessParameters->Environment = new_env;
            NtCurrentTeb()->Peb->ProcessParameters->EnvironmentSize = new_size;
        }
        else *penv = new_env;
    }
    else
    {
        if (len > 0) memmove(p + len, p, (old_size - (p - env)) * sizeof(WCHAR));
    }

    /* Set the new string */
    if (value)
    {
        memcpy( p, name->Buffer, name->Length );
        p += name->Length / sizeof(WCHAR);
        *p++ = '=';
        memcpy( p, value->Buffer, value->Length );
        p[value->Length / sizeof(WCHAR)] = 0;
    }

done:
    if (!penv) RtlReleasePebLock();

    return nts;
}

/******************************************************************************
 *		RtlExpandEnvironmentStrings (NTDLL.@)
 */
NTSTATUS WINAPI RtlExpandEnvironmentStrings( const WCHAR *renv, WCHAR *src, SIZE_T src_len,
                                             WCHAR *dst, SIZE_T count, SIZE_T *plen )
{
    SIZE_T len, copy, total_size = 1;  /* 1 for terminating '\0' */
    LPCWSTR env, var;

    if (!renv)
    {
        RtlAcquirePebLock();
        env = NtCurrentTeb()->Peb->ProcessParameters->Environment;
    }
    else env = renv;

    while (src_len)
    {
        if (*src != '%')
        {
            for (len = 0; len < src_len; len++) if (src[len] == '%') break;
            var = src;
            src += len;
            src_len -= len;
            copy = len;
        }
        else  /* we are at the start of a variable */
        {
            for (len = 1; len < src_len; len++) if (src[len] == '%') break;
            if (len < src_len)
            {
                if ((var = ENV_FindVariable( env, src + 1, len - 1 )))
                {
                    src += len + 1;  /* Skip the variable name */
                    src_len -= len + 1;
                    len = wcslen(var);
                    copy = len;
                    if (count <= copy) /* Either copy the entire value, or nothing at all */
                        copy = 0;
                    if (count && dst)  /* When the variable is the last thing that fits into dst, the string is null terminated */
                       dst[copy] = 0;  /* Either right after, or if it doesn't fit, where it would start */
                }
                else
                {
                    var = src;  /* Copy original name instead */
                    len++;
                    src += len;
                    src_len -= len;
                    copy = len;
                }
            }
            else  /* unfinished variable name, ignore it */
            {
                var = src;
                src += len;
                src_len = 0;
                copy = len;
            }
        }
        total_size += len;
        if (count && dst)
        {
            if (count < len) len = count;
            if (count <= copy) copy = count - 1; /* If the buffer is too small, we copy one character less */
            memcpy(dst, var, copy * sizeof(WCHAR));
            count -= len;
            dst += copy;
        }
    }

    if (!renv) RtlReleasePebLock();

    if (count && dst) *dst = '\0';
    if (plen) *plen = total_size;

    return (count) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

/******************************************************************
 *		RtlExpandEnvironmentStrings_U (NTDLL.@)
 */
NTSTATUS WINAPI RtlExpandEnvironmentStrings_U( const WCHAR *env, const UNICODE_STRING *src,
                                               UNICODE_STRING *dst, ULONG *plen )
{
    SIZE_T len;
    NTSTATUS ret;

    ret = RtlExpandEnvironmentStrings( env, src->Buffer, src->Length / sizeof(WCHAR),
                                       dst->Buffer, dst->MaximumLength / sizeof(WCHAR), &len );
    if (plen) *plen = len * sizeof(WCHAR);  /* FIXME: check for overflow? */
    if (len > UNICODE_STRING_MAX_CHARS) ret = STATUS_BUFFER_TOO_SMALL;
    if (!ret) dst->Length = (len - 1) * sizeof(WCHAR);
    return ret;
}

static inline void normalize( void *base, WCHAR **ptr )
{
    if (*ptr) *ptr = (WCHAR *)((char *)base + (UINT_PTR)*ptr);
}

/******************************************************************************
 *  RtlNormalizeProcessParams  [NTDLL.@]
 */
PRTL_USER_PROCESS_PARAMETERS WINAPI RtlNormalizeProcessParams( RTL_USER_PROCESS_PARAMETERS *params )
{
    if (params && !(params->Flags & PROCESS_PARAMS_FLAG_NORMALIZED))
    {
        normalize( params, &params->CurrentDirectory.DosPath.Buffer );
        normalize( params, &params->DllPath.Buffer );
        normalize( params, &params->ImagePathName.Buffer );
        normalize( params, &params->CommandLine.Buffer );
        normalize( params, &params->WindowTitle.Buffer );
        normalize( params, &params->Desktop.Buffer );
        normalize( params, &params->ShellInfo.Buffer );
        normalize( params, &params->RuntimeInfo.Buffer );
        params->Flags |= PROCESS_PARAMS_FLAG_NORMALIZED;
    }
    return params;
}


static inline void denormalize( const void *base, WCHAR **ptr )
{
    if (*ptr) *ptr = (WCHAR *)(UINT_PTR)((char *)*ptr - (const char *)base);
}

/******************************************************************************
 *  RtlDeNormalizeProcessParams  [NTDLL.@]
 */
PRTL_USER_PROCESS_PARAMETERS WINAPI RtlDeNormalizeProcessParams( RTL_USER_PROCESS_PARAMETERS *params )
{
    if (params && (params->Flags & PROCESS_PARAMS_FLAG_NORMALIZED))
    {
        denormalize( params, &params->CurrentDirectory.DosPath.Buffer );
        denormalize( params, &params->DllPath.Buffer );
        denormalize( params, &params->ImagePathName.Buffer );
        denormalize( params, &params->CommandLine.Buffer );
        denormalize( params, &params->WindowTitle.Buffer );
        denormalize( params, &params->Desktop.Buffer );
        denormalize( params, &params->ShellInfo.Buffer );
        denormalize( params, &params->RuntimeInfo.Buffer );
        params->Flags &= ~PROCESS_PARAMS_FLAG_NORMALIZED;
    }
    return params;
}


#define ROUND_SIZE(size,align) (((size) + (align) - 1) & ~((align) - 1))

/* append a unicode string to the process params data; helper for RtlCreateProcessParameters */
static void append_unicode_string( void **data, const UNICODE_STRING *src,
                                   UNICODE_STRING *dst, size_t align )
{
    dst->Length = src->Length;
    dst->MaximumLength = src->MaximumLength;
    if (dst->MaximumLength)
    {
        dst->Buffer = *data;
        memcpy( dst->Buffer, src->Buffer, dst->Length );
        *data = (char *)dst->Buffer + ROUND_SIZE( dst->MaximumLength, align );
    }
    else dst->Buffer = NULL;
}

static RTL_USER_PROCESS_PARAMETERS *alloc_process_params( size_t align,
                                                          const UNICODE_STRING *image,
                                                          const UNICODE_STRING *dllpath,
                                                          const UNICODE_STRING *curdir,
                                                          const UNICODE_STRING *cmdline,
                                                          const WCHAR *env,
                                                          const UNICODE_STRING *title,
                                                          const UNICODE_STRING *desktop,
                                                          const UNICODE_STRING *shell,
                                                          const UNICODE_STRING *runtime )
{
    RTL_USER_PROCESS_PARAMETERS *params;
    SIZE_T size, env_size = 0;
    void *ptr;

    if (env) env_size = get_env_length( env ) * sizeof(WCHAR);

    size = (sizeof(RTL_USER_PROCESS_PARAMETERS)
            + ROUND_SIZE( image->MaximumLength, align )
            + ROUND_SIZE( dllpath->MaximumLength, align )
            + ROUND_SIZE( curdir->MaximumLength, align )
            + ROUND_SIZE( cmdline->MaximumLength, align )
            + ROUND_SIZE( title->MaximumLength, align )
            + ROUND_SIZE( desktop->MaximumLength, align )
            + ROUND_SIZE( shell->MaximumLength, align )
            + ROUND_SIZE( runtime->MaximumLength, align ));

    if (!(ptr = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, size + ROUND_SIZE( env_size, align ))))
        return NULL;

    params = ptr;
    params->AllocationSize  = size;
    params->Size            = size;
    params->Flags           = PROCESS_PARAMS_FLAG_NORMALIZED;
    params->EnvironmentSize = ROUND_SIZE( env_size, align );
    /* all other fields are zero */

    ptr = params + 1;
    append_unicode_string( &ptr, curdir, &params->CurrentDirectory.DosPath, align );
    append_unicode_string( &ptr, dllpath, &params->DllPath, align );
    append_unicode_string( &ptr, image, &params->ImagePathName, align );
    append_unicode_string( &ptr, cmdline, &params->CommandLine, align );
    append_unicode_string( &ptr, title, &params->WindowTitle, align );
    append_unicode_string( &ptr, desktop, &params->Desktop, align );
    append_unicode_string( &ptr, shell, &params->ShellInfo, align );
    append_unicode_string( &ptr, runtime, &params->RuntimeInfo, align );
    if (env) params->Environment = memcpy( ptr, env, env_size );
    return params;
}


/******************************************************************************
 *  RtlCreateProcessParametersEx  [NTDLL.@]
 */
NTSTATUS WINAPI RtlCreateProcessParametersEx( RTL_USER_PROCESS_PARAMETERS **result,
                                              const UNICODE_STRING *ImagePathName,
                                              const UNICODE_STRING *DllPath,
                                              const UNICODE_STRING *CurrentDirectoryName,
                                              const UNICODE_STRING *CommandLine,
                                              PWSTR Environment,
                                              const UNICODE_STRING *WindowTitle,
                                              const UNICODE_STRING *Desktop,
                                              const UNICODE_STRING *ShellInfo,
                                              const UNICODE_STRING *RuntimeInfo,
                                              ULONG flags )
{
    UNICODE_STRING curdir;
    const RTL_USER_PROCESS_PARAMETERS *cur_params;
    NTSTATUS status = STATUS_SUCCESS;
    static int create_params_log_count;
    BOOL debug_salmon = myos_env_debug_unistr_contains(ImagePathName, "salmon") ||
                        myos_env_debug_unistr_contains(CommandLine, "salmon");

    if (debug_salmon || create_params_log_count < 16)
    {
        char image_buf[260], cmd_buf[260];
        myos_env_debug_copy_unistr(image_buf, sizeof(image_buf), ImagePathName);
        myos_env_debug_copy_unistr(cmd_buf, sizeof(cmd_buf), CommandLine);
        DbgPrint(debug_salmon
                 ? "[SALMON-PARAMS] create begin image='%s' cmd='%s' flags=0x%lx\n"
                 : "[RTL-PARAMS] create begin image='%s' cmd='%s' flags=0x%lx\n",
                 image_buf, cmd_buf, (unsigned long)flags);
        if (!debug_salmon) create_params_log_count++;
    }

    RtlAcquirePebLock();
    cur_params = NtCurrentTeb()->Peb->ProcessParameters;
    if (!DllPath) DllPath = &null_str;
    if (!CurrentDirectoryName)
    {
        if (NtCurrentTeb()->Tib.SubSystemTib)  /* FIXME: hack */
            curdir = ((WIN16_SUBSYSTEM_TIB *)NtCurrentTeb()->Tib.SubSystemTib)->curdir.DosPath;
        else
            curdir = cur_params->CurrentDirectory.DosPath;
    }
    else curdir = *CurrentDirectoryName;
    curdir.MaximumLength = MAX_PATH * sizeof(WCHAR);

    if (!CommandLine) CommandLine = ImagePathName;
    if (!Environment && cur_params) Environment = cur_params->Environment;
    if (!WindowTitle) WindowTitle = &empty_str;
    if (!Desktop) Desktop = &empty_str;
    if (!ShellInfo) ShellInfo = &empty_str;
    if (!RuntimeInfo) RuntimeInfo = &null_str;

    if ((*result = alloc_process_params( sizeof(void *), ImagePathName, DllPath, &curdir, CommandLine,
                                         Environment, WindowTitle, Desktop, ShellInfo, RuntimeInfo )))
    {
        if (cur_params) (*result)->ConsoleFlags = cur_params->ConsoleFlags;
        if (!(flags & PROCESS_PARAMS_FLAG_NORMALIZED)) RtlDeNormalizeProcessParams( *result );
    }
    else status = STATUS_NO_MEMORY;

    RtlReleasePebLock();
    if (debug_salmon)
    {
        char image_buf[260], cmd_buf[260];
        myos_env_debug_copy_unistr(image_buf, sizeof(image_buf),
                                   (*result) ? &(*result)->ImagePathName : NULL);
        myos_env_debug_copy_unistr(cmd_buf, sizeof(cmd_buf),
                                   (*result) ? &(*result)->CommandLine : NULL);
        DbgPrint("[SALMON-PARAMS] create done status=0x%lx params=%p image='%s' cmd='%s'\n",
                 status, *result, image_buf, cmd_buf);
    }
    return status;
}


/******************************************************************************
 *  RtlCreateProcessParameters  [NTDLL.@]
 */
NTSTATUS WINAPI RtlCreateProcessParameters( RTL_USER_PROCESS_PARAMETERS **result,
                                            const UNICODE_STRING *image,
                                            const UNICODE_STRING *dllpath,
                                            const UNICODE_STRING *curdir,
                                            const UNICODE_STRING *cmdline,
                                            PWSTR env,
                                            const UNICODE_STRING *title,
                                            const UNICODE_STRING *desktop,
                                            const UNICODE_STRING *shellinfo,
                                            const UNICODE_STRING *runtime )
{
    return RtlCreateProcessParametersEx( result, image, dllpath, curdir, cmdline,
                                         env, title, desktop, shellinfo, runtime, 0 );
}


/******************************************************************************
 *  RtlDestroyProcessParameters  [NTDLL.@]
 */
void WINAPI RtlDestroyProcessParameters( RTL_USER_PROCESS_PARAMETERS *params )
{
    RtlFreeHeap( GetProcessHeap(), 0, params );
}


#ifdef MYOS_WINE
static int myos_hex_digit( WCHAR c )
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* MyOS: the kernel builds a child's process parameters itself and has no field for the
 * creator's STARTUPINFO.lpReserved2 = RuntimeInfo (the C runtime's inherited fd table of a
 * _spawn* call - busybox-w32's ash passes its pipeline pipes that way -, Cygwin/MSYS2's
 * child_info).  The creator's ntdll hands it over as the hidden environment variable
 * "=MyOSRuntimeInfo=<hex>" (process_env_add_runtime in ntdll_myos_process.c); take it out of
 * the environment block and return it, GetStartupInfo then reports it from RuntimeInfo. */
static void myos_take_runtime_info( WCHAR *env, UNICODE_STRING *runtime, void **buffer )
{
    static const WCHAR prefix[] = {'=','M','y','O','S','R','u','n','t','i','m','e','I','n','f','o','='};
    const size_t plen = ARRAY_SIZE(prefix);
    WCHAR *p, *next, *end;

    if (!env) return;
    for (p = env; *p; p = next)
    {
        size_t len = wcslen( p ), n, i;
        unsigned char *buf;

        next = p + len + 1;
        if (len <= plen || memcmp( p, prefix, sizeof(prefix) )) continue;
        n = (len - plen) / 2;
        if (n && n <= 0xfffe && (buf = RtlAllocateHeap( GetProcessHeap(), 0, n )))
        {
            for (i = 0; i < n; i++)
            {
                int hi = myos_hex_digit( p[plen + 2 * i] ), lo = myos_hex_digit( p[plen + 2 * i + 1] );
                if (hi < 0 || lo < 0) break;
                buf[i] = (unsigned char)((hi << 4) | lo);
            }
            if (i == n)
            {
                runtime->Buffer = (WCHAR *)buf;
                runtime->Length = runtime->MaximumLength = (USHORT)n;
                *buffer = buf;
                DbgPrint( "[WINE-RTINFO] %u bytes of STARTUPINFO.lpReserved2 from the creator\n", (unsigned)n );
            }
            else RtlFreeHeap( GetProcessHeap(), 0, buf );
        }
        /* drop the entry: move the rest of the block down, its final NUL included */
        for (end = next; *end; end += wcslen( end ) + 1) ;
        memmove( p, next, (end - next + 1) * sizeof(WCHAR) );
        return;
    }
}

/* MyOS: sockets inherited from the creator (handles of ntdll_myos_afd.c's table - the kernel
 * knows nothing about their values) arrive as the hidden variable "=MyOSSockets=<spec>"
 * (process_env_add_sockets in ntdll_myos_process.c).  Install them under the same handle values,
 * take the variable out of the environment and return the std handles that are sockets
 * (Win32-OpenSSH starts sshd-session.exe with the client socket as stdin/stdout). */
extern int ntdll_afd_inherit_install( const char *spec, ULONG_PTR std_out[3] );
/* ntdll_myos_console.c: a redirected stdout/stderr becomes a pipe handle, not the console */
extern void ntdll_console_redirect_std( HANDLE *in, HANDLE *out, HANDLE *err );
static void myos_take_socket_info( WCHAR *env, ULONG_PTR std_out[3] )
{
    static const WCHAR prefix[] = {'=','M','y','O','S','S','o','c','k','e','t','s','='};
    const size_t plen = ARRAY_SIZE(prefix);
    WCHAR *p, *next, *end;

    std_out[0] = std_out[1] = std_out[2] = 0;
    if (!env) return;
    for (p = env; *p; p = next)
    {
        size_t len = wcslen( p ), i;
        char *spec;

        next = p + len + 1;
        if (len <= plen || memcmp( p, prefix, sizeof(prefix) )) continue;
        if ((spec = RtlAllocateHeap( GetProcessHeap(), 0, len - plen + 1 )))
        {
            for (i = 0; i < len - plen; i++) spec[i] = (p[plen + i] < 0x80) ? (char)p[plen + i] : '?';
            spec[i] = 0;
            ntdll_afd_inherit_install( spec, std_out );
            RtlFreeHeap( GetProcessHeap(), 0, spec );
        }
        for (end = next; *end; end += wcslen( end ) + 1) ;
        memmove( p, next, (end - next + 1) * sizeof(WCHAR) );
        return;
    }
}
#endif

#ifdef MYOS_WINE
/* MyOS: the ids of the sections inherited from the creator arrive as "=MyOSSections=<id>,..."
 * (process_env_add_sections in ntdll_myos_process.c): they stay inheritable here, like on Windows,
 * so this process hands them on to its own children (Git Bash's fork child to the program it execs). */
extern void ntdll_section_inherit_install( const char *spec );
static void myos_take_section_info( WCHAR *env )
{
    static const WCHAR prefix[] = {'=','M','y','O','S','S','e','c','t','i','o','n','s','='};
    const size_t plen = ARRAY_SIZE(prefix);
    WCHAR *p, *next, *end;

    if (!env) return;
    for (p = env; *p; p = next)
    {
        size_t len = wcslen( p ), i;
        char spec[2048];

        next = p + len + 1;
        if (len <= plen || memcmp( p, prefix, sizeof(prefix) )) continue;
        for (i = 0; i < len - plen && i < sizeof(spec) - 1; i++) spec[i] = (p[plen + i] < 0x80) ? (char)p[plen + i] : '?';
        spec[i] = 0;
        ntdll_section_inherit_install( spec );
        for (end = next; *end; end += wcslen( end ) + 1) ;
        memmove( p, next, (end - next + 1) * sizeof(WCHAR) );
        return;
    }
}
#endif

#ifdef MYOS_WINE
/* MyOS: how this process was started - its console, STARTUPINFO's numbers and title - arrives as "=MyOSStart=..."
 * (process_env_add_start in ntdll_myos_process.c); ntdll_console_start (ntdll_myos_console.c) sets the console up */
extern HANDLE ntdll_console_start( int kind, int window_program, int no_std, HANDLE std[3], ULONG *flags, const ULONG *num );
extern void ntdll_console_first_title( const WCHAR *title, int chars );
struct myos_start_info
{
    int kind, no_std;
    ULONG console_flags, num[9];
    UNICODE_STRING title;
    WCHAR title_buf[261];
};
static void myos_take_start_info( WCHAR *env, struct myos_start_info *st )
{
    static const WCHAR prefix[] = {'=','M','y','O','S','S','t','a','r','t','='};
    const size_t plen = ARRAY_SIZE(prefix);
    WCHAR *p, *next, *end;

    memset( st, 0, sizeof(*st) );
    for (p = env; *p; p = next)
    {
        size_t len = wcslen( p );
        ULONG v[11];
        const WCHAR *s;
        int i, d;

        next = p + len + 1;
        if (len <= plen + 1 || memcmp( p, prefix, sizeof(prefix) )) continue;
        s = p + plen + 1;
        for (i = 0; i < 11 && *s == ','; i++)
            for (v[i] = 0, s++; (d = myos_hex_digit( *s )) >= 0; s++) v[i] = (v[i] << 4) | d;
        if (i == 11 && *s == ',')
        {
            st->kind = p[plen];
            st->no_std = v[0];
            st->console_flags = v[1];
            memcpy( st->num, v + 2, sizeof(st->num) );
            for (i = 0, s++; s[i] && i < ARRAY_SIZE(st->title_buf) - 1; i++) st->title_buf[i] = s[i];
            st->title_buf[i] = 0;
            st->title.Buffer = st->title_buf;
            st->title.Length = i * sizeof(WCHAR);
            st->title.MaximumLength = (i + 1) * sizeof(WCHAR);
        }
        for (end = next; *end; end += wcslen( end ) + 1) ;
        memmove( p, next, (end - next + 1) * sizeof(WCHAR) );
        return;
    }
}

/* MyOS: the folder the creator named with SetDllDirectory arrives as "=MyOSDllFolder=<path>" (process_env_add_dll_folder in ntdll_myos_process.c) */
static void myos_take_dll_folder( WCHAR *env, UNICODE_STRING *folder, WCHAR **buffer )
{
    static const WCHAR prefix[] = {'=','M','y','O','S','D','l','l','F','o','l','d','e','r','='};
    const size_t plen = ARRAY_SIZE(prefix);
    WCHAR *p, *next, *end;

    for (p = env; *p; p = next)
    {
        size_t len = wcslen( p );

        next = p + len + 1;
        if (len <= plen || memcmp( p, prefix, sizeof(prefix) )) continue;
        if ((*buffer = RtlAllocateHeap( GetProcessHeap(), 0, (len - plen + 1) * sizeof(WCHAR) )))
        {
            memcpy( *buffer, p + plen, (len - plen + 1) * sizeof(WCHAR) );
            RtlInitUnicodeString( folder, *buffer );
        }
        for (end = next; *end; end += wcslen( end ) + 1) ;
        memmove( p, next, (end - next + 1) * sizeof(WCHAR) );
        return;
    }
}

/* The kernel's own copy of the environment goes to the native programs this process starts and from there to their Windows
 * children: what was meant for this process alone must not travel on. */
static void myos_drop_start_variables(void)
{
    extern int myos_setenv( const char *name, const char *value );
    static const char * const names[] = { "=MyOSStart", "=MyOSRuntimeInfo", "=MyOSSockets", "=MyOSSections", "=MyOSDllFolder" };
    unsigned int i;
    for (i = 0; i < ARRAY_SIZE(names); i++) myos_setenv( names[i], NULL );
}
#endif

/***********************************************************************
 *           init_user_process_params
 *
 * Fill the initial RTL_USER_PROCESS_PARAMETERS structure from the server.
 */
void init_user_process_params(void)
{
    WCHAR *env;
    SIZE_T size = 0, env_size;
    RTL_USER_PROCESS_PARAMETERS *new_params, *params = NtCurrentTeb()->Peb->ProcessParameters;
    UNICODE_STRING curdir, initial_curdir;
    UNICODE_STRING runtime = params->RuntimeInfo, dll_path = params->DllPath;
    void *runtime_buf = NULL;
    WCHAR *folder_buf = NULL;
#ifdef MYOS_WINE
    ULONG_PTR socket_std[3] = { 0, 0, 0 };
    struct myos_start_info start = { 0 };
    int had_hidden = 0;
#endif

    /* environment needs to be a separate memory block */
    env_size = params->EnvironmentSize;
    if ((env = RtlAllocateHeap( GetProcessHeap(), 0, max( env_size, sizeof(WCHAR) ))))
    {
        if (env_size) memcpy( env, params->Environment, env_size );
        else env[0] = 0;
    }
#ifdef MYOS_WINE
    if (env_size)
    {
        const WCHAR *e;
        for (e = env; *e && !had_hidden; e += wcslen( e ) + 1) had_hidden = e[0] == '=' && e[1] == 'M' && e[2] == 'y' && e[3] == 'O' && e[4] == 'S';
    }
    if (had_hidden)
    {
        myos_take_runtime_info( env, &runtime, &runtime_buf );
        myos_take_socket_info( env, socket_std );
        myos_take_section_info( env );
        myos_take_start_info( env, &start );
        myos_take_dll_folder( env, &dll_path, &folder_buf );
        myos_drop_start_variables();
    }
    if (!start.kind) start.title = params->WindowTitle.Length ? params->WindowTitle : params->ImagePathName;
#endif

    initial_curdir = params->CurrentDirectory.DosPath;
    if (initial_curdir.MaximumLength < initial_curdir.Length + sizeof(WCHAR))
        initial_curdir.MaximumLength = initial_curdir.Length + sizeof(WCHAR);
    if (initial_curdir.MaximumLength < MAX_PATH * sizeof(WCHAR))
        initial_curdir.MaximumLength = MAX_PATH * sizeof(WCHAR);

    new_params = alloc_process_params( 1, &params->ImagePathName, &dll_path,
                                       &initial_curdir, &params->CommandLine,
#ifdef MYOS_WINE
                                       NULL, &start.title, &params->Desktop,
#else
                                       NULL, &params->WindowTitle, &params->Desktop,
#endif
                                       &params->ShellInfo, &runtime );
    if (runtime_buf) RtlFreeHeap( GetProcessHeap(), 0, runtime_buf );   /* copied into new_params */
    RtlFreeHeap( GetProcessHeap(), 0, folder_buf );
    if (!new_params) return;

    new_params->Environment     = env;
    new_params->DebugFlags      = params->DebugFlags;
    new_params->ConsoleHandle   = params->ConsoleHandle;
    new_params->ConsoleFlags    = params->ConsoleFlags;
    new_params->hStdInput       = params->hStdInput;
    new_params->hStdOutput      = params->hStdOutput;
    new_params->hStdError       = params->hStdError;
#ifdef MYOS_WINE
    /* inherited sockets as std handles (the kernel's std-handle fields take 16-bit values only) */
    if (socket_std[0]) new_params->hStdInput  = (HANDLE)socket_std[0];
    if (socket_std[1]) new_params->hStdOutput = (HANDLE)socket_std[1];
    if (socket_std[2]) new_params->hStdError  = (HANDLE)socket_std[2];
    /* the console handles the kernel set while stdout/stderr go into a pipe or a file (REMOTE, a
     * pipeline, "> file") become pipe handles, as on Windows: Git for Windows took the console for
     * a terminal (pager, colours) and the CRT's isatty() said yes (2026-11-23) */
    ntdll_console_redirect_std( &new_params->hStdInput, &new_params->hStdOutput, &new_params->hStdError );
#endif
    new_params->dwX             = params->dwX;
    new_params->dwY             = params->dwY;
    new_params->dwXSize         = params->dwXSize;
    new_params->dwYSize         = params->dwYSize;
    new_params->dwXCountChars   = params->dwXCountChars;
    new_params->dwYCountChars   = params->dwYCountChars;
    new_params->dwFillAttribute = params->dwFillAttribute;
    new_params->dwFlags         = params->dwFlags;
    new_params->wShowWindow     = params->wShowWindow;
#ifdef MYOS_WINE
    if (start.kind)
    {
        new_params->dwX             = start.num[0];
        new_params->dwY             = start.num[1];
        new_params->dwXSize         = start.num[2];
        new_params->dwYSize         = start.num[3];
        new_params->dwXCountChars   = start.num[4];
        new_params->dwYCountChars   = start.num[5];
        new_params->dwFillAttribute = start.num[6];
        new_params->dwFlags         = start.num[7];
        new_params->wShowWindow     = start.num[8];
        new_params->ConsoleFlags   |= start.console_flags;
    }
    {
        const IMAGE_NT_HEADERS *nt = RtlImageNtHeader( NtCurrentTeb()->Peb->ImageBaseAddress );
        HANDLE std[3] = { new_params->hStdInput, new_params->hStdOutput, new_params->hStdError };
        new_params->ConsoleHandle = ntdll_console_start( start.kind, nt && nt->OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI,
                                                         start.no_std, std, &new_params->ConsoleFlags, start.kind ? start.num : NULL );
        new_params->hStdInput  = std[0];
        new_params->hStdOutput = std[1];
        new_params->hStdError  = std[2];
        if (start.kind == 'P')
            ntdll_console_first_title( new_params->WindowTitle.Buffer, new_params->WindowTitle.Length / sizeof(WCHAR) );
    }
#endif
    new_params->ProcessGroupId  = params->ProcessGroupId;

    NtCurrentTeb()->Peb->ProcessParameters = new_params;
    NtFreeVirtualMemory( GetCurrentProcess(), (void **)&params, &size, MEM_RELEASE );

    if (RtlSetCurrentDirectory_U( &new_params->CurrentDirectory.DosPath ))
    {
        MESSAGE("wine: could not open working directory %s, starting in the Windows directory.\n",
                debugstr_w( new_params->CurrentDirectory.DosPath.Buffer ));
        RtlInitUnicodeString( &curdir, windows_dir );
        RtlSetCurrentDirectory_U( &curdir );
    }
    set_wow64_environment( &new_params->Environment );
    new_params->EnvironmentSize = RtlSizeHeap( GetProcessHeap(), 0, new_params->Environment );
}
