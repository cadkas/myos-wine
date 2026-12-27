/*
 * MyOS: the "kernel side" of WoW64 that Wine keeps in its Unix library.
 *
 * A 32-bit Windows program runs in a 64-bit process: this ntdll, wow64.dll,
 * wow64cpu.dll and wow64win.dll are 64-bit, everything else (the 32-bit
 * ntdll from C:\windows\syswow64, kernel32, ..., the program) is 32-bit code
 * that reaches the system through wow64cpu's far jump into 64-bit mode.
 * Wine's 64-bit loader (loader.c init_wow64) and wow64.dll expect a few
 * things to exist before they run; on Linux ntdll.so prepares them, here
 * this file does:
 *
 *   - the 32-bit TEB next to the 64-bit one (TEB + 0x2000), the 32-bit PEB
 *     with its process parameters, the 32-bit stack and the CPU area that
 *     holds the thread's 32-bit register context
 *   - FS selecting the 32-bit TEB (kernel: myos_wow64_ctl)
 *   - the 32-bit ntdll mapped and LdrSystemDllInitBlock filled with its
 *     entry points
 *   - the thread context calls behind RtlWow64Get/SetThreadContext
 *
 * The kernel part (32-bit code segment, TEB segment per thread, address
 * space below 2 GB, second stack) is in kernel/gdt.c, thread.c, pe_loader.c.
 */

#if defined(MYOS_HAS_WOW64)

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#include "ntdll_misc.h"

extern unsigned long long myos_wow64_ctl( unsigned long long op, unsigned long long arg );
extern int myos_print( const char *str );
extern int myos_get_pid( void );

#define WOW_TEB_OFFSET  0x2000   /* TEB32 = TEB + 0x2000 (Wine's teb_offset) */
#define WOW_CPU_OFFSET  0x4000   /* WOW64_CPURESERVED + I386_CONTEXT of the thread */
#define WOW_PEB_OFFSET  0x6000   /* first thread only: PEB32 followed by WOW64INFO */

extern SYSTEM_DLL_INIT_BLOCK LdrSystemDllInitBlock;   /* loader.c */

static PEB32 *wow_peb;
static USHORT cs32_sel, fs32_sel, ds_sel;
static ULONG stack_reserve32 = 0x100000;
static int is_wow = -1;

static void wow_log( const char *fmt, ... )
{
    char buf[256];
    va_list args;

    va_start( args, fmt );
    _vsnprintf( buf, sizeof(buf) - 1, fmt, args );
    buf[sizeof(buf) - 1] = 0;
    va_end( args );
    myos_print( buf );
}

/* 1 if this process runs a 32-bit program */
BOOL myos_wow64_is_process(void)
{
    if (is_wow < 0) is_wow = myos_wow64_ctl( 3, 0 ) == 1;
    return is_wow;
}

/* 1 if process `pid` runs a 32-bit program (0 = this one) */
BOOL myos_wow64_is_pid( ULONG pid )
{
    if (!pid || pid == (ULONG)myos_get_pid()) return myos_wow64_is_process();
    return myos_wow64_ctl( 3, pid ) == 1;
}

void *myos_wow64_peb32(void)
{
    return wow_peb;
}

/* the 32-bit PEB of another 32-bit process: it lies behind the TEB of that process's first thread,
 * like ours (init_wow64: first TEB + WOW_PEB_OFFSET), and the first thread's id is the process id.
 * NULL when the kernel does not know the thread or the address would not be a 32-bit one. */
void *myos_wow64_peb32_of( ULONG pid )
{
    unsigned long long teb = myos_wow64_ctl( 4, pid );

    if (!teb || teb + WOW_PEB_OFFSET + sizeof(PEB32) > 0x100000000ULL) return NULL;
    return (void *)(ULONG_PTR)(teb + WOW_PEB_OFFSET);
}

static I386_CONTEXT *get_cpu_context( TEB *teb )
{
    WOW64_CPURESERVED *cpu = teb->TlsSlots[WOW64_TLS_CPURESERVED];

    if (!cpu || cpu->Machine != IMAGE_FILE_MACHINE_I386) return NULL;
    return (I386_CONTEXT *)(cpu + 1);
}

static void dup_string32( const UNICODE_STRING *src, WCHAR **dst, UNICODE_STRING32 *str )
{
    str->Buffer = PtrToUlong( *dst );
    str->Length = src->Length;
    str->MaximumLength = src->MaximumLength;
    if (src->MaximumLength && src->Buffer) memcpy( *dst, src->Buffer, src->MaximumLength );
    *dst += (src->MaximumLength + 1) / sizeof(WCHAR);
}

/* cf. build_wow64_parameters in Wine's unix/env.c */
static RTL_USER_PROCESS_PARAMETERS32 *build_params32( const RTL_USER_PROCESS_PARAMETERS *params )
{
    RTL_USER_PROCESS_PARAMETERS32 *p32 = NULL;
    WCHAR *dst;
    SIZE_T env_size = params->EnvironmentSize;
    SIZE_T size;

    if (!env_size && params->Environment)
    {
        const WCHAR *e = params->Environment;
        while (*e) e += wcslen( e ) + 1;
        env_size = (e + 1 - (const WCHAR *)params->Environment) * sizeof(WCHAR);
    }
    size = sizeof(*p32) + params->CurrentDirectory.DosPath.MaximumLength + params->DllPath.MaximumLength +
           params->ImagePathName.MaximumLength + params->CommandLine.MaximumLength +
           params->WindowTitle.MaximumLength + params->Desktop.MaximumLength +
           params->ShellInfo.MaximumLength + ((params->RuntimeInfo.MaximumLength + 1) & ~1) + env_size + 64;

    /* below 2 GB: 32-bit code reads it (ZeroBits as a mask, the way wow64.dll passes it) */
    if (NtAllocateVirtualMemory( NtCurrentProcess(), (void **)&p32, 0x7fffffff, &size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE ))
        return NULL;

    p32->AllocationSize  = size;
    p32->Size            = size;
    p32->Flags           = params->Flags;
    p32->DebugFlags      = params->DebugFlags;
    p32->ConsoleHandle   = HandleToULong( params->ConsoleHandle );
    p32->ConsoleFlags    = params->ConsoleFlags;
    p32->hStdInput       = HandleToULong( params->hStdInput );
    p32->hStdOutput      = HandleToULong( params->hStdOutput );
    p32->hStdError       = HandleToULong( params->hStdError );
    p32->dwX             = params->dwX;
    p32->dwY             = params->dwY;
    p32->dwXSize         = params->dwXSize;
    p32->dwYSize         = params->dwYSize;
    p32->dwXCountChars   = params->dwXCountChars;
    p32->dwYCountChars   = params->dwYCountChars;
    p32->dwFillAttribute = params->dwFillAttribute;
    p32->dwFlags         = params->dwFlags;
    p32->wShowWindow     = params->wShowWindow;
    p32->ProcessGroupId  = params->ProcessGroupId;

    dst = (WCHAR *)(p32 + 1);
    dup_string32( &params->CurrentDirectory.DosPath, &dst, &p32->CurrentDirectory.DosPath );
    dup_string32( &params->DllPath, &dst, &p32->DllPath );
#if defined(__aarch64__)
    {
        /* The 64-bit side of an ARM64 process finds its system DLLs in C:\ARM64\WINDOWS\SYSTEM32
         * (the image carries both architectures).  32-bit code must not look there - it would
         * find ARM64 files and stop with "invalid image format" - but in the system directory
         * every 32-bit program knows, which wow64.dll redirects to C:\windows\syswow64. */
        static const WCHAR armdir[] = L"C:\\ARM64\\WINDOWS\\SYSTEM32";
        static const WCHAR sysdir[] = L"C:\\windows\\system32";
        WCHAR *buf = ULongToPtr( p32->DllPath.Buffer );
        unsigned int len = p32->DllPath.Length / sizeof(WCHAR), alen = ARRAY_SIZE(armdir) - 1, slen = ARRAY_SIZE(sysdir) - 1, i;

        for (i = 0; buf && i + alen <= len; i++)
        {
            if (_wcsnicmp( buf + i, armdir, alen )) continue;
            memcpy( buf + i, sysdir, slen * sizeof(WCHAR) );
            memmove( buf + i + slen, buf + i + alen, (len - i - alen + 1) * sizeof(WCHAR) );
            len -= alen - slen;
            p32->DllPath.Length = len * sizeof(WCHAR);
        }
    }
#endif
    dup_string32( &params->ImagePathName, &dst, &p32->ImagePathName );
    dup_string32( &params->CommandLine, &dst, &p32->CommandLine );
    dup_string32( &params->WindowTitle, &dst, &p32->WindowTitle );
    dup_string32( &params->Desktop, &dst, &p32->Desktop );
    dup_string32( &params->ShellInfo, &dst, &p32->ShellInfo );
    dup_string32( &params->RuntimeInfo, &dst, &p32->RuntimeInfo );

    p32->Environment = PtrToUlong( dst );
    p32->EnvironmentSize = env_size;
    if (env_size) memcpy( dst, params->Environment, env_size );
    return p32;
}

/* Wine's debug channel table for the 32-bit ntdll: entries { flags, name[15] }
 * sorted by name, closed by an entry with an empty name whose flags are the
 * default classes (1 fixme, 2 err, 4 warn, 8 trace).  WINEDEBUG in the
 * environment selects channels like on Linux: "+rpc,warn+module,-heap",
 * "+all" / "-all" change the default. */
static void init_debug_channels( char *table, const WCHAR *env )
{
    struct chan { unsigned char flags; char name[15]; } *chans = (struct chan *)table;
    unsigned int count = 0, max = 0x1000 / sizeof(struct chan) - 1, i, j;
    unsigned char default_flags = 3;
    const WCHAR *p = NULL;

    memset( table, 0, 0x1000 );
    {
        extern const WCHAR *myos_winedebug_string( const WCHAR *env );   /* thread.c: environment or WINEDEBUG.CFG */
        p = myos_winedebug_string( env );
    }
    while (p && *p)
    {
        unsigned char set = 0xf, clear = 0;
        char name[15];
        unsigned int n = 0;

        if (!wcsncmp( p, L"trace", 5 )) { p += 5; }
        else if (!wcsncmp( p, L"warn", 4 )) { set = 7; p += 4; }
        else if (!wcsncmp( p, L"fixme", 5 )) { set = 1; p += 5; }
        else if (!wcsncmp( p, L"err", 3 )) { set = 2; p += 3; }
        if (*p == '-') { clear = set; set = 0; p++; }
        else if (*p == '+') p++;
        while (*p && *p != ',' && n < sizeof(name) - 1) name[n++] = (char)*p++;
        name[n] = 0;
        while (*p && *p != ',') p++;
        if (*p == ',') p++;
        if (!n) continue;
        if (!strcmp( name, "all" )) { default_flags = (default_flags | set) & ~clear; continue; }
        for (i = 0; i < count && strcmp( chans[i].name, name ) < 0; i++) ;
        if (i == count || strcmp( chans[i].name, name ))
        {
            if (count >= max) break;
            for (j = count; j > i; j--) chans[j] = chans[j - 1];
            memset( &chans[i], 0, sizeof(chans[i]) );
            strcpy( chans[i].name, name );
            chans[i].flags = default_flags;
            count++;
        }
        chans[i].flags = (chans[i].flags | set) & ~clear;
    }
    chans[count].flags = default_flags;
}

static void init_peb32(void)
{
    TEB *teb = NtCurrentTeb();
    PEB *peb = teb->Peb;
    IMAGE_NT_HEADERS32 *nt;

    wow_peb = (PEB32 *)((char *)teb + WOW_PEB_OFFSET);
    memset( wow_peb, 0, 0x1000 );

    wow_peb->ImageBaseAddress                = PtrToUlong( peb->ImageBaseAddress );
    wow_peb->ProcessParameters               = PtrToUlong( build_params32( peb->ProcessParameters ));
    wow_peb->NumberOfProcessors              = peb->NumberOfProcessors;
    wow_peb->NtGlobalFlag                    = peb->NtGlobalFlag;
    wow_peb->CriticalSectionTimeout.QuadPart = peb->CriticalSectionTimeout.QuadPart;
    wow_peb->HeapSegmentReserve              = peb->HeapSegmentReserve;
    wow_peb->HeapSegmentCommit               = peb->HeapSegmentCommit;
    wow_peb->HeapDeCommitTotalFreeThreshold  = peb->HeapDeCommitTotalFreeThreshold;
    wow_peb->HeapDeCommitFreeBlockThreshold  = peb->HeapDeCommitFreeBlockThreshold;
    wow_peb->OSMajorVersion                  = peb->OSMajorVersion;
    wow_peb->OSMinorVersion                  = peb->OSMinorVersion;
    wow_peb->OSBuildNumber                   = peb->OSBuildNumber;
    wow_peb->OSPlatformId                    = peb->OSPlatformId;
    wow_peb->ImageSubSystem                  = peb->ImageSubSystem;
    wow_peb->ImageSubSystemMajorVersion      = peb->ImageSubSystemMajorVersion;
    wow_peb->ImageSubSystemMinorVersion      = peb->ImageSubSystemMinorVersion;
    wow_peb->SessionId                       = peb->SessionId;
    wow_peb->ApiSetMap                       = PtrToUlong( peb->ApiSetMap );

    wow_log( "[WOW64] PEB32 %p, parameters %x, API set map %p, 64-bit heap %p\n", wow_peb,
             (UINT)wow_peb->ProcessParameters, peb->ApiSetMap, peb->ProcessHeap );
    /* Wine's debug channel table follows the PEB (one page further for the
     * 32-bit ntdll): an empty list whose end entry carries the default
     * classes - errors and fixmes, like on Linux */
    init_debug_channels( (char *)wow_peb + 0x1000, peb->ProcessParameters->Environment );

    /* the EXE's own stack size is the default for its threads */
    nt = (IMAGE_NT_HEADERS32 *)((char *)peb->ImageBaseAddress + ((IMAGE_DOS_HEADER *)peb->ImageBaseAddress)->e_lfanew);
    if (nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        if (nt->OptionalHeader.SizeOfStackReserve >= 0x10000) stack_reserve32 = nt->OptionalHeader.SizeOfStackReserve;
        if (!wow_peb->ImageSubSystem) wow_peb->ImageSubSystem = nt->OptionalHeader.Subsystem;
        wow_peb->ImageSubSystemMajorVersion = nt->OptionalHeader.MajorSubsystemVersion;
        wow_peb->ImageSubSystemMinorVersion = nt->OptionalHeader.MinorSubsystemVersion;
    }
}

/* ---- the 32-bit ntdll ---- */

static IMAGE_NT_HEADERS32 *nt_headers32( void *module )
{
    IMAGE_DOS_HEADER *dos = module;
    IMAGE_NT_HEADERS32 *nt;

    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    nt = (IMAGE_NT_HEADERS32 *)((char *)module + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC) return NULL;
    return nt;
}

static NTSTATUS relocate32( void *module, IMAGE_NT_HEADERS32 *nt )
{
    const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    LONG delta = (LONG)((ULONG_PTR)module - nt->OptionalHeader.ImageBase);
    IMAGE_BASE_RELOCATION *rel, *end;
    void *addr = module;
    SIZE_T size = nt->OptionalHeader.SizeOfImage;
    ULONG old;

    if (!delta) return STATUS_SUCCESS;
    if (!dir->VirtualAddress || !dir->Size) return STATUS_CONFLICTING_ADDRESSES;

    NtProtectVirtualMemory( NtCurrentProcess(), &addr, &size, PAGE_EXECUTE_READWRITE, &old );
    rel = (IMAGE_BASE_RELOCATION *)((char *)module + dir->VirtualAddress);
    end = (IMAGE_BASE_RELOCATION *)((char *)rel + dir->Size);
    while (rel < end && rel->SizeOfBlock >= sizeof(*rel))
    {
        USHORT *entry = (USHORT *)(rel + 1);
        UINT i, count = (rel->SizeOfBlock - sizeof(*rel)) / sizeof(USHORT);
        char *page = (char *)module + rel->VirtualAddress;

        for (i = 0; i < count; i++)
        {
            if ((entry[i] >> 12) == IMAGE_REL_BASED_HIGHLOW) *(LONG *)(page + (entry[i] & 0xfff)) += delta;
            else if ((entry[i] >> 12) != IMAGE_REL_BASED_ABSOLUTE) return STATUS_INVALID_IMAGE_FORMAT;
        }
        rel = (IMAGE_BASE_RELOCATION *)((char *)rel + rel->SizeOfBlock);
    }
    nt->OptionalHeader.ImageBase = PtrToUlong( module );
    return STATUS_SUCCESS;
}

static ULONG find_export32( void *module, const char *name )
{
    IMAGE_NT_HEADERS32 *nt = nt_headers32( module );
    const IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const IMAGE_EXPORT_DIRECTORY *exports;
    const DWORD *names, *funcs;
    const WORD *ordinals;
    int min, max;

    if (!dir->VirtualAddress) return 0;
    exports  = (const IMAGE_EXPORT_DIRECTORY *)((char *)module + dir->VirtualAddress);
    names    = (const DWORD *)((char *)module + exports->AddressOfNames);
    funcs    = (const DWORD *)((char *)module + exports->AddressOfFunctions);
    ordinals = (const WORD *)((char *)module + exports->AddressOfNameOrdinals);
    min = 0;
    max = exports->NumberOfNames - 1;
    while (min <= max)
    {
        int pos = (min + max) / 2;
        int res = strcmp( (const char *)module + names[pos], name );
        if (!res) return PtrToUlong( (char *)module + funcs[ordinals[pos]] );
        if (res > 0) max = pos - 1;
        else min = pos + 1;
    }
    return 0;
}

/* handle of the 32-bit ntdll's Unix library: a marker the dispatcher
 * (ntdll_myos_clib.c) compares with */
static const char ntdll32_unix_marker;
void *myos_wow64_ntdll_unix_handle(void) { return (void *)&ntdll32_unix_marker; }

/* Unix calls of the 32-bit ntdll (unix_call_wow64_funcs in Wine's unix/loader.c) */
NTSTATUS myos_wow64_ntdll_unix_call( unsigned int code, void *args )
{
    switch (code)
    {
    case 2:  /* wine_dbg_write */
    {
        struct { ULONG str; UINT len; } *params = args;
        const char *src = ULongToPtr( params->str );
        UINT remaining = params->len;
        char chunk[256];

        while (remaining)
        {
            UINT n = min( remaining, sizeof(chunk) - 1 );
            memcpy( chunk, src, n );
            chunk[n] = 0;
            myos_print( chunk );
            src += n;
            remaining -= n;
        }
        return params->len;
    }
    case 0:  /* load_so_dll */
        return STATUS_INVALID_IMAGE_FORMAT;
    case 7:  /* system_time_precise: the 32-bit RtlGetSystemTimePrecise (GetSystemTimePreciseAsFileTime) passes
              * a LONGLONG it returns as it finds it - without this case every 32-bit program got stack garbage
              * as "precise" time (Bitvise stored its update-check times in the year 5986, 2026-12-21) */
    {
        LARGE_INTEGER t;
        if (!args) return STATUS_INVALID_PARAMETER;
        NtQuerySystemTime( &t );
        *(LONGLONG *)args = t.QuadPart;
        return STATUS_SUCCESS;
    }
    default: /* unwind_builtin_dll, wine_server_call, fd/handle conversions, spawnvp */
        return STATUS_UNSUCCESSFUL;
    }
}

static void load_ntdll32(void)
{
    static WCHAR pathW[] = L"\\??\\C:\\windows\\syswow64\\ntdll.dll";
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attr;
    IO_STATUS_BLOCK io;
    HANDLE file, section;
    void *module = NULL;
    SIZE_T size = 0;
    NTSTATUS status;
    IMAGE_NT_HEADERS32 *nt;
    ULONG64 *handle_ptr;
    ULONG block32;

    RtlInitUnicodeString( &name, pathW );
    InitializeObjectAttributes( &attr, &name, OBJ_CASE_INSENSITIVE, 0, NULL );
    if ((status = NtOpenFile( &file, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE )))
    {
        wow_log( "[WOW64] cannot open the 32-bit ntdll (C:\\windows\\syswow64\\ntdll.dll): status %x\n", (UINT)status );
        NtTerminateProcess( GetCurrentProcess(), status );
    }
    status = NtCreateSection( &section, STANDARD_RIGHTS_REQUIRED | SECTION_QUERY | SECTION_MAP_READ | SECTION_MAP_EXECUTE,
                              NULL, NULL, PAGE_EXECUTE_READ, SEC_IMAGE, file );
    NtClose( file );
    if (!status)
    {
        status = NtMapViewOfSection( section, NtCurrentProcess(), &module, 0, 0, NULL, &size,
                                     ViewShare, 0, PAGE_EXECUTE_READ );
        NtClose( section );
    }
    if ((status && status != STATUS_IMAGE_NOT_AT_BASE) || !module || !(nt = nt_headers32( module )) ||
        nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386)
    {
        wow_log( "[WOW64] cannot map the 32-bit ntdll: status %x module %p\n", (UINT)status, module );
        NtTerminateProcess( GetCurrentProcess(), status ? status : STATUS_INVALID_IMAGE_FORMAT );
    }
    if ((status = relocate32( module, nt )))
    {
        wow_log( "[WOW64] cannot relocate the 32-bit ntdll: status %x\n", (UINT)status );
        NtTerminateProcess( GetCurrentProcess(), status );
    }

    LdrSystemDllInitBlock.ntdll_handle = (ULONG_PTR)module;
#define GET_FUNC(name) LdrSystemDllInitBlock.p##name = find_export32( module, #name )
    GET_FUNC( KiUserApcDispatcher );
    GET_FUNC( KiUserCallbackDispatcher );
    GET_FUNC( KiUserExceptionDispatcher );
    GET_FUNC( LdrInitializeThunk );
    GET_FUNC( LdrSystemDllInitBlock );
    GET_FUNC( RtlUserThreadStart );
    GET_FUNC( RtlpFreezeTimeBias );
    GET_FUNC( RtlpQueryProcessDebugInformationRemote );
#undef GET_FUNC

    if ((handle_ptr = ULongToPtr( find_export32( module, "__wine_unixlib_handle" ))))
        *handle_ptr = (ULONG_PTR)myos_wow64_ntdll_unix_handle();

    /* the 32-bit ntdll has a block of its own */
    if ((block32 = (ULONG)LdrSystemDllInitBlock.pLdrSystemDllInitBlock))
        memcpy( ULongToPtr( block32 ), &LdrSystemDllInitBlock, sizeof(LdrSystemDllInitBlock) );

    wow_log( "[WOW64] 32-bit ntdll at %p, LdrInitializeThunk %x, RtlUserThreadStart %x\n", module,
             (UINT)LdrSystemDllInitBlock.pLdrInitializeThunk, (UINT)LdrSystemDllInitBlock.pRtlUserThreadStart );
    if (!LdrSystemDllInitBlock.pLdrInitializeThunk || !LdrSystemDllInitBlock.pRtlUserThreadStart)
        NtTerminateProcess( GetCurrentProcess(), STATUS_INVALID_IMAGE_FORMAT );
}

/* ---- per-thread setup ---- */

/* the empty activation context stack of a 32-bit TEB; one that is there already stays as it is */
static void init_actctx_stack32( TEB32 *teb32 )
{
    if (!teb32->ActivationContextStack.FrameListCache.Flink)
        teb32->ActivationContextStack.FrameListCache.Flink =
            teb32->ActivationContextStack.FrameListCache.Blink =
                PtrToUlong( &teb32->ActivationContextStack.FrameListCache );
    teb32->ActivationContextStackPointer = PtrToUlong( &teb32->ActivationContextStack );
}

/* A thread of this process that has been created suspended.  kernelbase's CreateRemoteThreadEx pushes the creator's
 * activation context onto the new thread's stack of contexts before the thread runs; its 32-bit TEB was filled by the thread
 * itself only, so every 32-bit program that started a thread with a context active died there (KeePass, 2026-12-23). */
void myos_wow64_thread_created( ULONG tid )
{
    ULONG64 teb = myos_wow64_ctl( 4, tid );

    if (teb && teb != ~(ULONG64)0) init_actctx_stack32( (TEB32 *)(ULONG_PTR)(teb + WOW_TEB_OFFSET) );
}

/* Prepare the calling thread to run 32-bit code that starts at `entry( arg )`
 * (through the 32-bit RtlUserThreadStart).  The first call also builds the
 * process-wide parts. */
void myos_wow64_thread_setup( ULONG_PTR entry, ULONG_PTR arg, ULONG stack_size )
{
    TEB *teb = NtCurrentTeb();
    TEB32 *teb32 = (TEB32 *)((char *)teb + WOW_TEB_OFFSET);
    WOW64_CPURESERVED *cpu = (WOW64_CPURESERVED *)((char *)teb + WOW_CPU_OFFSET);
    I386_CONTEXT *ctx = (I386_CONTEXT *)(cpu + 1);
    XSAVE_FORMAT *fpux = (XSAVE_FORMAT *)ctx->ExtendedRegisters;
    ACTIVATION_CONTEXT_STACK32 act;
    ULONG64 stack;

    if (!cs32_sel)
    {
        ULONG64 sels = myos_wow64_ctl( 0, 0 );
        cs32_sel = (USHORT)sels;
        fs32_sel = (USHORT)(sels >> 16);
        ds_sel   = (USHORT)(sels >> 32);
    }
    if (!wow_peb)
    {
        /* ntdll's own DLL entry installs the Unix call dispatcher; the 64-bit
         * loader never attaches DLLs in a 32-bit process (it hands over to
         * wow64.dll first), and wow64cpu copies the dispatcher pointer early */
        extern BOOL WINAPI DllMainCRTStartup( HANDLE dll, DWORD reason, void *reserved );
        DllMainCRTStartup( NULL, DLL_PROCESS_ATTACH, NULL );
        init_peb32();
        load_ntdll32();
        {
            extern void myos_wow64_register_remote_thread_entry(void);   /* ntdll_myos_thread.c */
            myos_wow64_register_remote_thread_entry();
        }
    }

    if (stack_size < 0x10000) stack_size = stack_reserve32;
    stack_size = (stack_size + 0xffff) & ~0xffffu;
    if (!(stack = myos_wow64_ctl( 2, stack_size )))
    {
        wow_log( "[WOW64] no memory for a 32-bit stack of %x bytes\n", (UINT)stack_size );
        NtTerminateThread( GetCurrentThread(), STATUS_NO_MEMORY );
    }

    act = teb32->ActivationContextStack;        /* what the creator has pushed (myos_wow64_thread_created), else zeros */
    memset( teb32, 0, sizeof(*teb32) );
    teb32->Tib.ExceptionList = ~0u;
    teb32->Tib.StackBase     = (ULONG)(stack + stack_size);
    teb32->Tib.StackLimit    = (ULONG)(stack + stack_size - 0x10000);
    teb32->Tib.Self          = PtrToUlong( teb32 );
    teb32->DeallocationStack = (ULONG)stack;
    teb32->Peb               = PtrToUlong( wow_peb );
    teb32->ClientId.UniqueProcess = HandleToULong( teb->ClientId.UniqueProcess );
    teb32->ClientId.UniqueThread  = HandleToULong( teb->ClientId.UniqueThread );
    teb32->CurrentLocale     = teb->CurrentLocale;
    teb32->ActivationContextStack = act;
    init_actctx_stack32( teb32 );
    teb32->StaticUnicodeString.Buffer = PtrToUlong( teb32->StaticUnicodeBuffer );
    teb32->StaticUnicodeString.MaximumLength = sizeof(teb32->StaticUnicodeBuffer);
    teb32->GdiBatchCount = PtrToUlong( teb );
    teb32->WowTebOffset  = -WOW_TEB_OFFSET;

    teb->WowTebOffset = WOW_TEB_OFFSET;
    teb->Tib.ExceptionList = (void *)teb32;

    memset( cpu, 0, sizeof(*cpu) + sizeof(*ctx) );
    cpu->Machine = IMAGE_FILE_MACHINE_I386;
    teb->TlsSlots[WOW64_TLS_CPURESERVED] = cpu;

    /* FS = the 32-bit TEB from here on, in 64-bit code too (wow64cpu reads the selector) */
    myos_wow64_ctl( 1, (ULONG_PTR)teb32 );

    ctx->ContextFlags = CONTEXT_I386_ALL;
    ctx->Eax    = (ULONG)entry;
    ctx->Ebx    = (arg == (ULONG_PTR)teb->Peb) ? PtrToUlong( wow_peb ) : (ULONG)arg;
    ctx->Esp    = teb32->Tib.StackBase - 16;
    ctx->Eip    = (ULONG)LdrSystemDllInitBlock.pRtlUserThreadStart;
    ctx->SegCs  = cs32_sel;
    ctx->SegDs  = ds_sel;
    ctx->SegEs  = ds_sel;
    ctx->SegFs  = fs32_sel;
    ctx->SegGs  = ds_sel;
    ctx->SegSs  = ds_sel;
    ctx->EFlags = 0x202;
    ctx->FloatSave.ControlWord = 0x27f;
    fpux->ControlWord = 0x27f;
    fpux->MxCsr       = 0x1f80;
    fpux->MxCsr_Mask  = 0xffff;
}

/* ---- thread context (NtQuery/SetInformationThread ThreadWow64Context) ---- */

static void fpux_to_fpu( I386_FLOATING_SAVE_AREA *fpu, const XSAVE_FORMAT *fpux )
{
    unsigned int i, tag, stack_top;

    fpu->ControlWord   = fpux->ControlWord | 0xffff0000;
    fpu->StatusWord    = fpux->StatusWord | 0xffff0000;
    fpu->ErrorOffset   = fpux->ErrorOffset;
    fpu->ErrorSelector = fpux->ErrorSelector | (fpux->ErrorOpcode << 16);
    fpu->DataOffset    = fpux->DataOffset;
    fpu->DataSelector  = fpux->DataSelector;
    fpu->Cr0NpxState   = fpux->StatusWord | 0xffff0000;

    stack_top = (fpux->StatusWord >> 11) & 7;
    fpu->TagWord = 0xffff0000;
    for (i = 0; i < 8; i++)
    {
        memcpy( &fpu->RegisterArea[10 * i], &fpux->FloatRegisters[i], 10 );
        if (!(fpux->TagWord & (1 << i))) tag = 3;  /* empty */
        else
        {
            const M128A *reg = &fpux->FloatRegisters[(i - stack_top) & 7];
            if ((reg->High & 0x7fff) == 0x7fff) tag = 2;  /* special */
            else if (!(reg->High & 0x7fff)) tag = reg->Low ? 2 : 1;
            else tag = (reg->Low >> 63) ? 0 : 2;
        }
        fpu->TagWord |= tag << (2 * i);
    }
}

static void fpu_to_fpux( XSAVE_FORMAT *fpux, const I386_FLOATING_SAVE_AREA *fpu )
{
    unsigned int i;

    fpux->ControlWord   = fpu->ControlWord;
    fpux->StatusWord    = fpu->StatusWord;
    fpux->ErrorOffset   = fpu->ErrorOffset;
    fpux->ErrorSelector = fpu->ErrorSelector;
    fpux->ErrorOpcode   = fpu->ErrorSelector >> 16;
    fpux->DataOffset    = fpu->DataOffset;
    fpux->DataSelector  = fpu->DataSelector;
    fpux->TagWord       = 0;
    for (i = 0; i < 8; i++)
    {
        if (((fpu->TagWord >> (i * 2)) & 3) != 3) fpux->TagWord |= 1 << i;
        memcpy( &fpux->FloatRegisters[i], &fpu->RegisterArea[10 * i], 10 );
    }
}

/* The 32-bit registers of a thread live in its CPU area while it is inside a
 * system call (64-bit code).  Another thread that was stopped in 32-bit code
 * (suspended or preempted there) has them in its kernel frame instead:
 * other_thread_regs() fetches that frame and tells by its code segment which
 * of the two holds the 32-bit state.  The FPU / SSE state of another thread
 * is the copy in its CPU area (the kernel's save area is not exposed). */
extern int myos_dbg_get_regs( int tid, unsigned long long *regs );
extern int myos_dbg_set_regs( int tid, const unsigned long long *regs );
enum { KR_RAX, KR_RBX, KR_RCX, KR_RDX, KR_RSI, KR_RDI, KR_RBP, KR_RSP, KR_RIP, KR_RFLAGS, KR_CS = 18, KR_COUNT = 24 };

static BOOL other_thread_regs( TEB *teb, unsigned long long *regs )
{
    memset( regs, 0, KR_COUNT * sizeof(*regs) );
#if !defined(__x86_64__)
    /* the 32-bit registers of a thread only exist in the emulator's CPU area */
    return FALSE;
#endif
    if (teb == NtCurrentTeb()) return FALSE;
    if (myos_dbg_get_regs( HandleToULong( teb->ClientId.UniqueThread ), regs )) return FALSE;
    return cs32_sel && (regs[KR_CS] & 0xfff8) == (cs32_sel & 0xfff8);
}

NTSTATUS myos_wow64_get_context( TEB *teb, I386_CONTEXT *context, ULONG size )
{
    I386_CONTEXT *frame;
    DWORD needed;
    BOOL self = (teb == NtCurrentTeb());
    unsigned long long regs[KR_COUNT];

    if (size != sizeof(I386_CONTEXT)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!teb || !(frame = get_cpu_context( teb ))) return STATUS_INVALID_PARAMETER;
    needed = context->ContextFlags & ~CONTEXT_i386;

    if (other_thread_regs( teb, regs ))
    {
        if (needed & CONTEXT_I386_INTEGER)
        {
            context->Eax = (DWORD)regs[KR_RAX];
            context->Ebx = (DWORD)regs[KR_RBX];
            context->Ecx = (DWORD)regs[KR_RCX];
            context->Edx = (DWORD)regs[KR_RDX];
            context->Esi = (DWORD)regs[KR_RSI];
            context->Edi = (DWORD)regs[KR_RDI];
        }
        if (needed & CONTEXT_I386_CONTROL)
        {
            context->Esp    = (DWORD)regs[KR_RSP];
            context->Ebp    = (DWORD)regs[KR_RBP];
            context->Eip    = (DWORD)regs[KR_RIP];
            context->EFlags = (DWORD)regs[KR_RFLAGS];
            context->SegCs  = cs32_sel;
            context->SegSs  = ds_sel;
        }
        needed &= ~(CONTEXT_I386_INTEGER | CONTEXT_I386_CONTROL);
    }
    if (needed & CONTEXT_I386_INTEGER)
    {
        context->Eax = frame->Eax;
        context->Ebx = frame->Ebx;
        context->Ecx = frame->Ecx;
        context->Edx = frame->Edx;
        context->Esi = frame->Esi;
        context->Edi = frame->Edi;
    }
    if (needed & CONTEXT_I386_CONTROL)
    {
        context->Esp    = frame->Esp;
        context->Ebp    = frame->Ebp;
        context->Eip    = frame->Eip;
        context->EFlags = frame->EFlags;
        context->SegCs  = LOWORD(frame->SegCs);
        context->SegSs  = LOWORD(frame->SegSs);
    }
    if (needed & CONTEXT_I386_SEGMENTS)
    {
        context->SegDs = ds_sel;
        context->SegEs = ds_sel;
        context->SegFs = fs32_sel;
        context->SegGs = ds_sel;
    }
    if (needed & CONTEXT_I386_DEBUG_REGISTERS)
    {
        context->Dr0 = context->Dr1 = context->Dr2 = context->Dr3 = 0;
        context->Dr6 = context->Dr7 = 0;
    }
    if (needed & (CONTEXT_I386_EXTENDED_REGISTERS | CONTEXT_I386_FLOATING_POINT))
    {
        DECLSPEC_ALIGN(16) XSAVE_FORMAT fx;

#if defined(__x86_64__)
        if (self) __asm__ volatile( "fxsave %0" : "=m" (fx) );
        else
#endif
        fx = *(XSAVE_FORMAT *)frame->ExtendedRegisters;
        if (needed & CONTEXT_I386_EXTENDED_REGISTERS) memcpy( context->ExtendedRegisters, &fx, sizeof(fx) );
        if (needed & CONTEXT_I386_FLOATING_POINT) fpux_to_fpu( &context->FloatSave, &fx );
    }
    return STATUS_SUCCESS;
}

NTSTATUS myos_wow64_set_context( TEB *teb, const I386_CONTEXT *context, ULONG size )
{
    I386_CONTEXT *frame;
    DWORD flags;
    BOOL self = (teb == NtCurrentTeb());
    unsigned long long regs[KR_COUNT];

    if (size != sizeof(I386_CONTEXT)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!teb || !(frame = get_cpu_context( teb ))) return STATUS_INVALID_PARAMETER;
    flags = context->ContextFlags & ~CONTEXT_i386;

    if (other_thread_regs( teb, regs ))
    {
        /* stopped in 32-bit code: the kernel frame is what the thread resumes with */
        if (flags & CONTEXT_I386_INTEGER)
        {
            regs[KR_RAX] = context->Eax;
            regs[KR_RBX] = context->Ebx;
            regs[KR_RCX] = context->Ecx;
            regs[KR_RDX] = context->Edx;
            regs[KR_RSI] = context->Esi;
            regs[KR_RDI] = context->Edi;
        }
        if (flags & CONTEXT_I386_CONTROL)
        {
            regs[KR_RSP] = context->Esp;
            regs[KR_RBP] = context->Ebp;
            regs[KR_RIP] = context->Eip;
            /* only the flags a program may change: carry .. overflow, direction, trap */
            regs[KR_RFLAGS] = (regs[KR_RFLAGS] & ~0xdd5ull) | (context->EFlags & 0xdd5);
        }
        if ((flags & (CONTEXT_I386_INTEGER | CONTEXT_I386_CONTROL)) &&
            myos_dbg_set_regs( HandleToULong( teb->ClientId.UniqueThread ), regs ))
            return STATUS_ACCESS_DENIED;
        flags &= ~(CONTEXT_I386_INTEGER | CONTEXT_I386_CONTROL);
    }
    if (flags & CONTEXT_I386_INTEGER)
    {
        frame->Eax = context->Eax;
        frame->Ebx = context->Ebx;
        frame->Ecx = context->Ecx;
        frame->Edx = context->Edx;
        frame->Esi = context->Esi;
        frame->Edi = context->Edi;
    }
    if (flags & CONTEXT_I386_CONTROL)
    {
        WOW64_CPURESERVED *cpu = teb->TlsSlots[WOW64_TLS_CPURESERVED];

        frame->Esp    = context->Esp;
        frame->Ebp    = context->Ebp;
        frame->Eip    = context->Eip;
        frame->EFlags = context->EFlags;
        frame->SegCs  = cs32_sel;
        frame->SegSs  = ds_sel;
        cpu->Flags |= WOW64_CPURESERVED_FLAG_RESET_STATE;
    }
    if (flags & CONTEXT_I386_SEGMENTS)
    {
        frame->SegDs = ds_sel;
        frame->SegEs = ds_sel;
        frame->SegFs = fs32_sel;
        frame->SegGs = ds_sel;
    }
    if (flags & (CONTEXT_I386_EXTENDED_REGISTERS | CONTEXT_I386_FLOATING_POINT))
    {
        DECLSPEC_ALIGN(16) XSAVE_FORMAT fx;

        if (flags & CONTEXT_I386_EXTENDED_REGISTERS) memcpy( &fx, context->ExtendedRegisters, sizeof(fx) );
        else
        {
#if defined(__x86_64__)
            if (self) __asm__ volatile( "fxsave %0" : "=m" (fx) );
            else
#endif
            fx = *(XSAVE_FORMAT *)frame->ExtendedRegisters;
            fpu_to_fpux( &fx, &context->FloatSave );
        }
        fx.MxCsr &= 0xffff;   /* a reserved MXCSR bit would fault in fxrstor */
        if (!fx.MxCsr_Mask) fx.MxCsr_Mask = 0xffff;
        memcpy( frame->ExtendedRegisters, &fx, sizeof(fx) );
#if defined(__x86_64__)
        if (self)
        {
            /* xmm8-15 do not exist for 32-bit code: they keep the values of the 64-bit callers */
            DECLSPEC_ALIGN(16) XSAVE_FORMAT cur;
            __asm__ volatile( "fxsave %0" : "=m" (cur) );
            memcpy( &fx.XmmRegisters[8], &cur.XmmRegisters[8], 8 * sizeof(M128A) );
            __asm__ volatile( "fxrstor %0" : : "m" (fx) );
        }
#else
        (void)self;
#endif
    }
    return STATUS_SUCCESS;
}

#endif  /* MYOS_HAS_WOW64 */
