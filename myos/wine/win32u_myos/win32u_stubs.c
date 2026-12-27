/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * win32u_stubs.c - Stubs for unresolved symbols in win32u_myos.dll
 *
 * Only provides stubs for functions NOT exported by ntdll_myos.dll.
 * All Nt and Rtl functions exported by ntdll_myos are imported at runtime.
 *
 * IMPORTANT: Do NOT add stubs here for functions in ntdll_myos/ntdll.def -
 * local .o definitions shadow import library symbols, causing broken behavior.
 */

#include <stdint.h>
#include "../ntdll_myos/ntdll_myos_arch.h"
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winternl.h"
#include "wine/gdi_driver.h"
#include "ntuser.h"

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

#include "../../kernel/syscall_abi.h"

enum myos_syscall_nr {
#define SYSCALL_ENTRY(id, name, handler) id,
#include "../../kernel/syscall_list.h"
#undef SYSCALL_ENTRY
};

#define MYOS_FONT_MAX_PATH 260u

typedef struct {
    const char *path;
    void **section_ptr;
    unsigned long long *section_size;
} myos_font_section_req_t;

/* ========================================================================
 * Nt stubs — only for functions NOT exported by ntdll_myos.dll
 * ======================================================================== */

__declspec(dllimport) int myos_print(const char *str);

/* create_default_sysmenu_popup removed — LoadSysMenu now handled by user32 callback */

int wine_dbg_printf( const char *fmt, ... )
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && fmt) myos_print( fmt );
    return 0;
}

#ifdef WINE_MESSAGE
#undef WINE_MESSAGE
#endif
int WINE_MESSAGE( const char *fmt, ... )
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && fmt) myos_print( fmt );
    return 0;
}

/* Direct syscall print - works even if myos.dll imports aren't resolved yet */
static void stubs_direct_print(const char *str)
{
    long long ret;
    if (!MYOS_WINE_DEBUG || !MYOS_WINE_DEBUG_OUTPUT) return;
    ret = myos_arch_syscall(0 /* NR_PRINT */, (long long)(uintptr_t)str, 0, 0, 0);
    (void)ret;
}

#if 0
NTSTATUS WINAPI NtOpenSection( HANDLE *h, ACCESS_MASK a, const OBJECT_ATTRIBUTES *oa )
{
    (void)a;
    /* Check for __wine_session section name */
    if (oa && oa->ObjectName && oa->ObjectName->Buffer && oa->ObjectName->Length > 0) {
        static const WCHAR needle[] = {'w','i','n','e','_','s','e','s','s','i','o','n'};
        int nlen = sizeof(needle)/sizeof(WCHAR);
        int slen = oa->ObjectName->Length / sizeof(WCHAR);
        for (int i = 0; i <= slen - nlen; i++) {
            int match = 1;
            for (int j = 0; j < nlen; j++) {
                WCHAR c1 = oa->ObjectName->Buffer[i+j];
                WCHAR c2 = needle[j];
                if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
                if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
                if (c1 != c2) { match = 0; break; }
            }
            if (match) {
                if (h) *h = WINE_SESSION_HANDLE;
                stubs_direct_print("[w32u] NtOpenSection: __wine_session -> sentinel\n");
                return 0;
            }
        }
    }
    if (h) *h = NULL;
    stubs_direct_print("[w32u] NtOpenSection: UNHANDLED section → STATUS_NOT_IMPLEMENTED\n");
    return 0xC0000002; /* STATUS_NOT_IMPLEMENTED */
}

NTSTATUS WINAPI NtMapViewOfSection( HANDLE sec, HANDLE proc, PVOID *a,
    ULONG_PTR z, SIZE_T c, const LARGE_INTEGER *o, SIZE_T *s,
    SECTION_INHERIT i, ULONG al, ULONG pr )
{
    (void)proc;(void)z;(void)c;(void)i;(void)al;(void)pr;
    if (!a || !s) return 0xC0000022; /* STATUS_ACCESS_DENIED */

    if (sec == WINE_SESSION_HANDLE) {
        void *base = myos_get_session_mem_base();
        size_t sz = myos_get_session_mem_size();
        if (!base || !sz) return 0xC0000002;

        uint64_t off = o ? o->QuadPart : 0;
        size_t view_sz = *s ? *s : (sz - (size_t)off);
        if (off + view_sz > sz) view_sz = sz - (size_t)off;

        *a = (PVOID)((unsigned char *)base + off);
        *s = view_sz;
        stubs_direct_print("[w32u] NtMapViewOfSection: __wine_session mapped\n");
        return 0;
    }

    stubs_direct_print("[w32u] NtMapViewOfSection: UNHANDLED → STATUS_NOT_IMPLEMENTED\n");
    return 0xC0000002; /* STATUS_NOT_IMPLEMENTED */
}

NTSTATUS WINAPI NtUnmapViewOfSection( HANDLE p, PVOID a )
{ (void)p;(void)a; return 0; }
#endif

/* --- Nt functions NOT exported by ntdll_myos.dll --- */

NTSTATUS WINAPI NtQueryInformationAtom( RTL_ATOM atom, ATOM_INFORMATION_CLASS ic,
    PVOID info, ULONG len, ULONG *ret )
{ (void)atom;(void)ic;(void)info;(void)len;(void)ret; return 0xC0000002; }

NTSTATUS WINAPI NtAddAtom( const WCHAR *name, ULONG len, RTL_ATOM *atom )
{ (void)name;(void)len; if(atom) *atom=0; return 0xC0000002; }

NTSTATUS WINAPI NtAllocateLocallyUniqueId( LUID *luid )
{
    static volatile long next_luid = 100;
    if (luid) {
        luid->LowPart = __sync_fetch_and_add(&next_luid, 1);
        luid->HighPart = 0;
    }
    return 0;
}

NTSTATUS WINAPI NtCompareObjects( HANDLE a, HANDLE b )
{ (void)a;(void)b; return 0xC0000019; }

NTSTATUS WINAPI NtCreateUserProcess( HANDLE *a, HANDLE *b, ACCESS_MASK c, ACCESS_MASK d,
    OBJECT_ATTRIBUTES *e, OBJECT_ATTRIBUTES *f, ULONG g, ULONG h,
    RTL_USER_PROCESS_PARAMETERS *i, PS_CREATE_INFO *j, PS_ATTRIBUTE_LIST *k )
{ (void)a;(void)b;(void)c;(void)d;(void)e;(void)f;(void)g;(void)h;(void)i;(void)j;(void)k; return 0xC0000002; }

NTSTATUS WINAPI NtOpenDirectoryObject( HANDLE *h, ACCESS_MASK a, const OBJECT_ATTRIBUTES *oa )
{ (void)h;(void)a;(void)oa; return 0xC0000002; }

/* NtDeviceIoControlFile is ntdll's: a stub here kept win32u's D3DKMT bridge (dxghost.c) from reaching the driver host */

/* NtGetNlsSectionPtr is ntdll's (code page tables).  A stub here answered "not
 * implemented": win32u found no code page, so no character of a bitmap font (System,
 * Fixedsys - .fon files have no Unicode map) had a glyph and all their text was drawn
 * with the linked outline font instead. */

NTSTATUS WINAPI NtInitializeNlsFiles( void **ptr, LCID *lcid, LARGE_INTEGER *li )
{ (void)ptr; if(lcid)*lcid=0x0409; (void)li; return 0xC0000002; }

/* NtQueryFullAttributesFile is ntdll's: with a stub here a font that is known by its file only
 * (font.c alloc_gdi_font) had neither a file nor a time, and could not be loaded */

/* ntdll directory stubs.  Wine's font.c falls back to "<data dir>\fonts\<file>" when a font is
 * not in C:\windows\fonts, so the data dir must be a real WCHAR path (NULL crashed wcscpy). */
const WCHAR *ntdll_get_build_dir( void ) { return NULL; }
const WCHAR *ntdll_get_data_dir( void )
{
    static const WCHAR data_dir[] = { 'C',':','\\','w','i','n','d','o','w','s',0 };
    return data_dir;
}

/* ================================================================
 * POSIX file I/O for freetype.c font scanning — MyOS syscall backend
 * ================================================================ */

#if defined(__aarch64__)
static inline long long posix_sc1(int nr, long long a1) { return myos_arch_syscall(nr, a1, 0, 0, 0); }
static inline long long posix_sc2(int nr, long long a1, long long a2) { return myos_arch_syscall(nr, a1, a2, 0, 0); }
static inline long long posix_sc3(int nr, long long a1, long long a2, long long a3) { return myos_arch_syscall(nr, a1, a2, a3, 0); }
static inline long long posix_sc4(int nr, long long a1, long long a2, long long a3, long long a4) { return myos_arch_syscall(nr, a1, a2, a3, a4); }
#else
static inline long long posix_sc1(int nr, long long a1)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc) : "rcx","r11","memory");
    return ret;
}
static inline long long posix_sc2(int nr, long long a1, long long a2)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2) : "rcx","r11","memory");
    return ret;
}
static inline long long posix_sc3(int nr, long long a1, long long a2, long long a3)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    register long long r8 __asm__("r8") = a3;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2), "r"(r8) : "rcx","r11","memory");
    return ret;
}
static inline long long posix_sc4(int nr, long long a1, long long a2, long long a3, long long a4)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    register long long r8 __asm__("r8") = a3;
    register long long r9 __asm__("r9") = a4;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2), "r"(r8), "r"(r9) : "rcx","r11","memory");
    return ret;
}
#endif

#define INITIAL_POSIX_FD_PATH_SLOTS 64
static struct
{
    int fd;
    char path[MYOS_FONT_MAX_PATH];
} *posix_fd_paths;
static unsigned int posix_fd_path_capacity;

static int posix_ensure_fd_path_capacity( unsigned int needed )
{
    unsigned int new_capacity;
    void *new_paths;

    if (posix_fd_path_capacity >= needed) return 1;
    new_capacity = posix_fd_path_capacity ? posix_fd_path_capacity : INITIAL_POSIX_FD_PATH_SLOTS;
    while (new_capacity < needed) new_capacity *= 2;
    new_paths = realloc( posix_fd_paths, (size_t)new_capacity * sizeof(*posix_fd_paths) );
    if (!new_paths) return 0;
    memset( (char *)new_paths + (size_t)posix_fd_path_capacity * sizeof(*posix_fd_paths), 0,
            (size_t)(new_capacity - posix_fd_path_capacity) * sizeof(*posix_fd_paths) );
    posix_fd_paths = new_paths;
    posix_fd_path_capacity = new_capacity;
    return 1;
}

static char posix_upper_ascii( char ch )
{
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 'A';
    return ch;
}

static int posix_font_root_path( const char *path )
{
    static const char root[] = "C:\\WINDOWS\\FONTS\\";
    unsigned int i;

    if (!path) return 0;
    if (path[0] == '\\' && path[1] == '?' && path[2] == '?' &&
        (path[3] == '\\' || path[3] == '/'))
        path += 4;

    for (i = 0; root[i]; i++)
    {
        char ch = path[i];
        if (ch == '/') ch = '\\';
        if (posix_upper_ascii( ch ) != root[i]) return 0;
    }
    return path[i] != 0;
}

static void posix_remember_fd_path( int fd, const char *path )
{
    unsigned int slot;
    unsigned int i, j;

    if (fd < 0 || !path) return;
    if (!posix_font_root_path( path )) return;
    if (!posix_ensure_fd_path_capacity( posix_fd_path_capacity ? posix_fd_path_capacity : 1 )) return;

retry:
    slot = posix_fd_path_capacity;
    for (i = 0; i < posix_fd_path_capacity; i++)
    {
        if (posix_fd_paths[i].fd == fd)
        {
            slot = i;
            break;
        }
        if (slot == posix_fd_path_capacity && posix_fd_paths[i].fd == 0)
            slot = i;
    }
    if (slot == posix_fd_path_capacity)
    {
        if (posix_ensure_fd_path_capacity( posix_fd_path_capacity + 1 )) goto retry;
        return;
    }

    posix_fd_paths[slot].fd = fd;
    for (j = 0; j + 1 < MYOS_FONT_MAX_PATH && path[j]; j++)
        posix_fd_paths[slot].path[j] = path[j];
    posix_fd_paths[slot].path[j] = 0;
}

static const char *posix_get_fd_path( int fd )
{
    unsigned int i;

    if (fd < 0) return NULL;
    for (i = 0; i < posix_fd_path_capacity; i++)
        if (posix_fd_paths[i].fd == fd)
            return posix_fd_paths[i].path;
    return NULL;
}

static void posix_forget_fd_path( int fd )
{
    unsigned int i;

    if (fd < 0) return;
    for (i = 0; i < posix_fd_path_capacity; i++)
    {
        if (posix_fd_paths[i].fd == fd)
        {
            posix_fd_paths[i].fd = 0;
            posix_fd_paths[i].path[0] = 0;
            return;
        }
    }
}

int open( const char *path, int flags, ... )
{
    int myos_mode;
    int fd;

    if (!path) return -1;
    myos_mode = (flags & 0x0001) ? 1 : 0;
    fd = (int)posix_sc2(NR_FOPEN, (long long)(uintptr_t)path, (long long)myos_mode);
    if (fd >= 0) posix_remember_fd_path( fd, path );
    return fd;
}

int fstat( int fd, struct stat *buf )
{
    if (fd < 0 || !buf) return -1;
    /* Get file size via seek-to-end + tell + restore */
    long pos = (long)posix_sc1(NR_FTELL, (long long)fd);
    posix_sc3(NR_FSEEK, (long long)fd, 0LL, 2LL); /* SEEK_END */
    long size = (long)posix_sc1(NR_FTELL, (long long)fd);
    posix_sc3(NR_FSEEK, (long long)fd, (long long)pos, 0LL); /* SEEK_SET */

    static unsigned long fstat_ino_counter = 1;
    memset(buf, 0, sizeof(struct stat));
    buf->st_size = size;
    buf->st_mode = 0100644; /* S_IFREG | rw-r--r-- */
    buf->st_dev = 1;
    buf->st_ino = fstat_ino_counter++;  /* unique per file — prevents map_font_file dedup */
    return 0;
}

int close( int fd )
{
    if (fd < 0) return -1;
    posix_forget_fd_path( fd );
    return (int)posix_sc1(NR_FCLOSE, (long long)fd);
}

/* While the list of the installed fonts is made (font.c, load_installed_fonts) a font file is read into memory of this
 * process and given back.  The kernel's shared copy of a file stays for good once somebody asked for it, and most fonts
 * are never used.  The faces of a collection follow each other: the last file is kept for the next call. */
int myos_font_scan;
static struct { char path[MYOS_FONT_MAX_PATH]; void *mem; size_t len; } scan_file;
static void scan_file_free( void )
{
    if (scan_file.mem) posix_sc2( NR_MUNMAP, (long long)(uintptr_t)scan_file.mem, (long long)((scan_file.len + 0xFFF) & ~(size_t)0xFFF) );
    scan_file.mem = NULL;
}
void myos_font_scan_end( void )
{
    scan_file_free();
    myos_font_scan = 0;
}
static void *scan_file_map( const char *path, size_t len, int fd )
{
    size_t total = 0;
    unsigned int i;
    void *p;

    for (i = 0; path[i] && path[i] == scan_file.path[i]; i++) ;
    if (scan_file.mem && scan_file.len == len && path[i] == scan_file.path[i]) return scan_file.mem;
    scan_file_free();
    p = (void *)(uintptr_t)posix_sc4( NR_MMAP, 0LL, (long long)((len + 0xFFF) & ~(size_t)0xFFF), 0x3LL/*PROT_RW*/, 0x22LL/*MAP_PRIVATE|MAP_ANON*/ );
    if (!p || (uintptr_t)p >= 0xFFFFFFFFF0000000ULL) return (void *)-1;
    scan_file.mem = p;
    scan_file.len = len;
    for (i = 0; path[i]; i++) scan_file.path[i] = path[i];
    scan_file.path[i] = 0;
    while (total < len) {
        int n = (int)posix_sc3( NR_FREAD, (long long)fd, (long long)(uintptr_t)((char *)p + total), (long long)(len - total) );
        if (n <= 0) { scan_file_free(); return (void *)-1; }
        total += (size_t)n;
    }
    return p;
}

/* An installed font (a file of C:\WINDOWS\FONTS) the way the kernel shares it with every process, NULL = none.  A sandboxed
 * process that may open no file at all gets it too, as on Windows (freetype.c, map_font_file). */
void *myos_font_section( const char *path, size_t *len )
{
    void *section = NULL;
    unsigned long long size = 0;
    myos_font_section_req_t req;

    if (myos_font_scan || !posix_font_root_path( path )) return NULL;
    req.path = path;
    req.section_ptr = &section;
    req.section_size = &size;
    if (posix_sc1( NR_FONT_GET_SECTION, (long long)(uintptr_t)&req ) || !section) return NULL;
    *len = (size_t)size;
    return section;
}

void *mmap( void *addr, size_t len, int prot, int flags, int fd, long off )
{
    if (fd >= 0) {
        const char *path = posix_get_fd_path( fd );

        if (path && off == 0 && myos_font_scan) return scan_file_map( path, len, fd );
        if (path && off == 0) {
            size_t section_size;
            void *section = myos_font_section( path, &section_size );
            if (section && section_size >= len) return section;
        }

        /* File-backed mapping: allocate anonymous memory + read file */
        size_t alloc_len = (len + 0xFFF) & ~(size_t)0xFFF;
        void *p = (void *)(uintptr_t)posix_sc4(NR_MMAP,
            0LL, (long long)alloc_len, 0x3LL/*PROT_RW*/, 0x22LL/*MAP_PRIVATE|MAP_ANON*/);
        if (!p || (uintptr_t)p >= 0xFFFFFFFFF0000000ULL) return (void *)-1;

        /* Seek to offset and read entire file content */
        if (off > 0) posix_sc3(NR_FSEEK, (long long)fd, (long long)off, 0LL);
        size_t total = 0;
        while (total < len) {
            int n = (int)posix_sc3(NR_FREAD, (long long)fd,
                (long long)(uintptr_t)((char *)p + total), (long long)(len - total));
            if (n <= 0) break;
            total += (size_t)n;
        }
        return p;
    }
    /* Anonymous mapping */
    void *p = (void *)(uintptr_t)posix_sc4(NR_MMAP,
        (long long)(uintptr_t)addr, (long long)len, (long long)prot,
        (long long)(flags | 0x20)/*MAP_ANONYMOUS*/);
    if (!p || (uintptr_t)p >= 0xFFFFFFFFF0000000ULL) return (void *)-1;
    return p;
}

int munmap( void *addr, size_t len )
{
    /* Font data stays resident — intentional leak for MyOS */
    (void)addr; (void)len;
    return 0;
}

int read( int fd, void *buf, size_t count )
{
    if (fd < 0 || !buf) return -1;
    return (int)posix_sc3(NR_FREAD, (long long)fd,
        (long long)(uintptr_t)buf, (long long)count);
}

int access( const char *path, int mode ) { (void)path; (void)mode; return -1; }
int unlink( const char *path ) { (void)path; return -1; }

/* ntdll path conversion stubs for freetype.c */
NTSTATUS ntdll_get_unix_file_name( const WCHAR *dos, char **unix_name_ret, UINT disposition )
{
    (void)disposition;
    if (!dos || !unix_name_ret) return 0xC000000DL; /* STATUS_INVALID_PARAMETER */

    /* On MyOS there's no Unix/Windows distinction — convert WCHAR NT path to char path.
     * Strip \??\ prefix if present, then simple WCHAR→ASCII conversion. */
    const WCHAR *src = dos;
    if (src[0] == '\\' && src[1] == '?' && src[2] == '?' && src[3] == '\\')
        src += 4;

    /* Calculate length */
    int len = 0;
    while (src[len]) len++;

    char *out = malloc(len + 1);
    if (!out) return 0xC0000017L; /* STATUS_NO_MEMORY */

    for (int i = 0; i < len; i++)
        out[i] = (src[i] < 128) ? (char)src[i] : '?';
    out[len] = '\0';

    *unix_name_ret = out;
    return 0; /* STATUS_SUCCESS */
}
NTSTATUS ntdll_get_dos_file_name( const char *unix_name, UNICODE_STRING *nt_name, BOOL flags )
{ (void)unix_name; (void)nt_name; (void)flags; return 0xC0000002; }

/* Wine debug helpers for freetype.c */
const char *debugstr_fourcc( unsigned int cc )
{
    static char buf[8];
    buf[0] = (char)(cc & 0xff);
    buf[1] = (char)((cc >> 8) & 0xff);
    buf[2] = (char)((cc >> 16) & 0xff);
    buf[3] = (char)((cc >> 24) & 0xff);
    buf[4] = 0;
    return buf;
}

__declspec(dllimport) uint32_t myos_uptime(void);
#define NtGetTickCount NtGetTickCount_legacy_wrong
#undef NtGetTickCount
__declspec(dllimport) uint64_t myos_timer_get_monotonic_us(void);
static ULONG myos_fast_tick_count(void)
{
    volatile unsigned char *page = (volatile unsigned char *)(uintptr_t)0x7ffe0000ULL;
    int32_t high1, high2;
    uint32_t low;

    do {
        high1 = *(volatile int32_t *)(page + 0x324);
        low = *(volatile uint32_t *)(page + 0x320);
        high2 = *(volatile int32_t *)(page + 0x328);
    } while (high1 != high2);

    if (!high1 && !low) return (ULONG)myos_uptime() * 10;
    return (ULONG)low;
}

ULONG WINAPI NtGetTickCount( void ) { return myos_fast_tick_count(); }
#define NtGetTickCount NtGetTickCount_legacy_wrong
ULONG WINAPI NtGetTickCount( void ) { return (ULONG)myos_uptime() * 1000; /* seconds → ms */ }

/*
 * KeUserModeCallback — dispatch kernel→user callbacks inline.
 *
 * In real Wine, this traps into ntdll which dispatches to user32's callback
 * table. Since we don't have user32.dll, we handle the critical callbacks
 * directly here.
 *
 * Callback IDs (from ALL_USER32_CALLBACKS enum in ntuser.h):
 *   0 = NtUserCallDispatchCallback
 *   1 = NtUserCallEnumDisplayMonitor
 *   2 = NtUserCallSendAsyncCallback
 *   3 = NtUserCallWinEventHook
 *   4 = NtUserCallWinProc          ← dispatches ALL window procedures
 *   5 = NtUserCallWindowsHook
 *  13 = NtUserInitBuiltinClasses
 */

/* KeUserModeCallback and NtCallbackReturn are handled entirely by ntdll.
 * ntdll's version uses setjmp/longjmp + PEB->KernelCallbackTable (set by user32.dll).
 * No local implementation needed — win32u imports them from ntdll at link time. */

/* KeUserModeCallback is no longer defined here — imported from ntdll at link time.
 * ntdll's implementation handles PEB->KernelCallbackTable dispatch with proper
 * setjmp/longjmp for NtCallbackReturn. user32.dll must be loaded to set up the table. */

#if 0  /* REMOVED — all callback dispatch now goes through ntdll */

    /* Fallback: inline handlers for when user32 isn't loaded yet */

    /* NtUserCallWinProc (id=4) — dispatch window procedure */
    if (id == 4)
    {
        struct win_proc_params *params = (struct win_proc_params *)a;
        if (!params) return 0xC0000002; /* STATUS_NOT_IMPLEMENTED */

        /* Pick a REAL callable function pointer (not a Wine WNDPROC handle).
         *
         * Wine's get_winproc_params() resolves params->func (a Wine handle
         * with HIWORD=0xFFFF) into procA/procW.  For a class registered with
         * only one variant (e.g. RegisterClassA), one of procA/procW will be
         * the real function pointer and the other will be set to params->func
         * (the handle itself) as a fallback.  We must NOT call the handle —
         * it's not executable code.  Pick whichever is a real pointer. */
#define IS_WINPROC_HANDLE(p) ((p) && ((ULONG_PTR)(p) >> 16) == 0xFFFF)

        WNDPROC proc = NULL;
        if (params->procA && !IS_WINPROC_HANDLE(params->procA))
            proc = params->procA;
        else if (params->procW && !IS_WINPROC_HANDLE(params->procW))
            proc = params->procW;
        else if (params->func && !IS_WINPROC_HANDLE(params->func))
            proc = params->func;

        if (!proc) {
            stubs_direct_print("[CB4] no callable proc, returning 0\n");
            keucb_result = 0;
            if (o) *o = &keucb_result;
            if (ol) *ol = sizeof(keucb_result);
            return 0;
        }

        if (params->msg != 0x0112)
        {
            cb4_last_syscmd_valid = 0;
        }

        if (params->msg == 0x0112 &&
            cb4_syscmd_depth > 0 &&
            cb4_syscmd_hwnd == params->hwnd &&
            cb4_syscmd_msg == params->msg &&
            cb4_syscmd_wparam == params->wparam &&
            cb4_syscmd_lparam == params->lparam)
        {
            stubs_direct_print("[CB4] suppress nested WM_SYSCOMMAND\n");
            keucb_result = 0;
            if (o) *o = &keucb_result;
            if (ol) *ol = sizeof(keucb_result);
            return 0;
        }

        if (params->msg == 0x0112 &&
            cb4_last_syscmd_valid &&
            cb4_last_syscmd_hwnd == params->hwnd &&
            cb4_last_syscmd_msg == params->msg &&
            cb4_last_syscmd_wparam == params->wparam &&
            cb4_last_syscmd_lparam == params->lparam)
        {
            stubs_direct_print("[CB4] suppress repeated WM_SYSCOMMAND\n");
            keucb_result = 0;
            if (o) *o = &keucb_result;
            if (ol) *ol = sizeof(keucb_result);
            return 0;
        }

        /* Debug trace */
        {
            char dbg[96] = "[CB4] hwnd=";
            int dp = 11;
            unsigned long long hv = (unsigned long long)(uintptr_t)params->hwnd;
            char ht[20]; int hi = 0;
            do { ht[hi++] = "0123456789abcdef"[hv & 0xf]; hv >>= 4; } while (hv);
            while (hi > 0) dbg[dp++] = ht[--hi];
            dbg[dp++] = ' '; dbg[dp++] = 'm'; dbg[dp++] = 's'; dbg[dp++] = 'g'; dbg[dp++] = '=';
            unsigned mv = (unsigned)params->msg;
            char mt[12]; int mi = 0;
            do { mt[mi++] = "0123456789abcdef"[mv & 0xf]; mv >>= 4; } while (mv);
            while (mi > 0) dbg[dp++] = mt[--mi];
            dbg[dp++] = ' '; dbg[dp++] = 'p'; dbg[dp++] = '=';
            unsigned long long pv = (unsigned long long)(uintptr_t)proc;
            char pt[20]; int pi = 0;
            do { pt[pi++] = "0123456789abcdef"[pv & 0xf]; pv >>= 4; } while (pv);
            while (pi > 0) dbg[dp++] = pt[--pi];
            dbg[dp++] = '\n'; dbg[dp] = '\0';
            stubs_direct_print(dbg);
        }

        /* Call the window procedure directly.
         * params->lparam already points to valid data (same process) —
         * no need to unpack WM_CREATE/WM_NCCREATE CREATESTRUCT. */
        if (params->msg == 0x0112)
        {
            cb4_syscmd_hwnd = params->hwnd;
            cb4_syscmd_msg = params->msg;
            cb4_syscmd_wparam = params->wparam;
            cb4_syscmd_lparam = params->lparam;
            cb4_syscmd_depth++;
            keucb_result = proc( params->hwnd, params->msg,
                                 params->wparam, params->lparam );
            cb4_syscmd_depth--;
            if (!cb4_syscmd_depth)
            {
                cb4_syscmd_hwnd = 0;
                cb4_syscmd_msg = 0;
                cb4_syscmd_wparam = 0;
                cb4_syscmd_lparam = 0;
                cb4_last_syscmd_hwnd = params->hwnd;
                cb4_last_syscmd_msg = params->msg;
                cb4_last_syscmd_wparam = params->wparam;
                cb4_last_syscmd_lparam = params->lparam;
                cb4_last_syscmd_valid = 1;
            }
        }
        else
        {
            keucb_result = proc( params->hwnd, params->msg,
                                 params->wparam, params->lparam );
        }

        stubs_direct_print("[CB4] done\n");

        if (o) *o = &keucb_result;
        if (ol) *ol = sizeof(keucb_result);
        return 0; /* STATUS_SUCCESS */
    }

    /* NtUserInitBuiltinClasses (id=13) — just succeed */
    if (id == 13)
    {
        if (o) *o = NULL;
        if (ol) *ol = 0;
        return 0;
    }

    /* NtUserCallDispatchCallback (id=0) — generic dispatch */
    if (id == 0)
    {
        /* The callback field holds a function pointer.
         * For now, just call it as a simple void->NTSTATUS func. */
        if (a && al >= sizeof(struct dispatch_callback_params))
        {
            const struct dispatch_callback_params *dcp =
                (const struct dispatch_callback_params *)a;
            if (dcp->callback)
            {
                /* dispatch_callback_params has a UINT64 callback field that
                 * is a function pointer. Call it with args pointer + len. */
                typedef NTSTATUS (*dispatch_func_t)( void *args, ULONG size );
                dispatch_func_t fn = (dispatch_func_t)(uintptr_t)dcp->callback;
                return fn( (void *)a, al );
            }
        }
        return 0xC0000002;
    }

    /* LoadImage (id=15) — return NULL handle (no image loaded, but not fatal) */
    if (id == 15)
    {
        stubs_direct_print("[CB4] LoadImage stub -> NULL\n");
        keucb_result = 0;
        if (o) *o = &keucb_result;
        if (ol) *ol = sizeof(keucb_result);
        return 0;
    }

    /* LoadSysMenu (id=16) */
    if (id == 16)
    {
        const struct load_sys_menu_params *params = (const struct load_sys_menu_params *)a;
        HMENU menu = create_default_sysmenu_popup( params ? params->mdi : FALSE );
        stubs_direct_print(menu ? "[CB4] LoadSysMenu -> popup\n"
                                : "[CB4] LoadSysMenu -> NULL\n");
        keucb_result = (ULONG_PTR)menu;
        if (o) *o = &keucb_result;
        if (ol) *ol = sizeof(keucb_result);
        return 0;
    }

    /* DrawNonClientButton (id=7) — just succeed */
    if (id == 7)
    {
        keucb_result = 0;
        if (o) *o = &keucb_result;
        if (ol) *ol = sizeof(keucb_result);
        return 0;
    }

    /* DrawScrollBar (id=8) — just succeed */
    if (id == 8)
    {
        keucb_result = 0;
        if (o) *o = &keucb_result;
        if (ol) *ol = sizeof(keucb_result);
        return 0;
    }

    /* DrawText (id=9) — just succeed */
    /* NtUserDrawText (id=9) — minimal inline implementation.
     * Handles DT_SINGLELINE text by calling NtGdiExtTextOutW directly.
     * Full DrawText would need user32, but this covers title bars etc. */
    if (id == 9)
    {
        struct {
            HDC hdc;
            int count;
            RECT rect;
            UINT flags;
            WCHAR str[1];
        } *dtp = (void *)a;
        static struct { int height; RECT rect; } dt_result;

        if (dtp && dtp->count > 0 && dtp->hdc)
        {
            /* DT_CALCRECT = 0x400: just measure, don't draw */
            int calcrect = (dtp->flags & 0x400);
            RECT r = dtp->rect;
            int x = r.left, y = r.top;
            int h = r.bottom - r.top;

            /* Get text metrics for vertical centering */
            TEXTMETRICW tm;
            NtGdiGetTextMetricsW( dtp->hdc, &tm, 0 );
            int th = tm.tmHeight;

            /* DT_VCENTER (0x4) — center vertically for DT_SINGLELINE */
            if ((dtp->flags & 0x4) && (dtp->flags & 0x20))
                y = r.top + (h - th) / 2;

            /* DT_CENTER (0x1) — center horizontally */
            if (dtp->flags & 0x1)
            {
                SIZE sz;
                NtGdiGetTextExtentExW( dtp->hdc, dtp->str, dtp->count, 0, NULL, NULL, &sz, 0 );
                x = r.left + ((r.right - r.left) - sz.cx) / 2;
            }
            /* DT_RIGHT (0x2) */
            else if (dtp->flags & 0x2)
            {
                SIZE sz;
                NtGdiGetTextExtentExW( dtp->hdc, dtp->str, dtp->count, 0, NULL, NULL, &sz, 0 );
                x = r.right - sz.cx;
            }

            if (!calcrect)
            {
                NtGdiExtTextOutW( dtp->hdc, x, y, 0, NULL,
                                  dtp->str, dtp->count, NULL, 0 );
            }

            dt_result.height = th;
            dt_result.rect = r;
        }
        else
        {
            dt_result.height = 0;
            dt_result.rect = dtp ? dtp->rect : (RECT){0,0,0,0};
        }
        if (o) *o = &dt_result;
        if (ol) *ol = sizeof(dt_result);
        return 0;
    }

    /* Other callbacks — log and return SUCCESS (not STATUS_NOT_IMPLEMENTED)
     * to prevent Wine from crashing on unhandled callbacks. */
    {
        char buf[64] = "[STUB] KeUserModeCallback id=";
        int pos = 29;
        unsigned n = (unsigned)id;
        char tmp[12]; int ti = 0;
        do { tmp[ti++] = '0' + (n % 10); n /= 10; } while (n > 0);
        while (ti > 0) buf[pos++] = tmp[--ti];
        buf[pos++] = '\n'; buf[pos] = '\0';
        stubs_direct_print(buf);
    }
    (void)al;
    keucb_result = 0;
    if (o) *o = &keucb_result;
    if (ol) *ol = sizeof(keucb_result);
    return 0; /* Return success instead of crashing */
}
#endif  /* REMOVED — KeUserModeCallback now from ntdll */

/* ========================================================================
 * Rtl stubs — only for functions NOT exported by ntdll_myos.dll
 * ======================================================================== */

WCHAR WINAPI RtlUpcaseUnicodeChar( WCHAR ch )
{ return (ch >= 'a' && ch <= 'z') ? ch - 32 : ch; }

WCHAR WINAPI RtlDowncaseUnicodeChar( WCHAR ch )
{ return (ch >= 'A' && ch <= 'Z') ? ch + 32 : ch; }

NTSTATUS WINAPI RtlUTF8ToUnicodeN( WCHAR *dest, ULONG destlen, ULONG *reslen,
    const char *src, ULONG srclen )
{
    ULONG i, len = 0;
    if(dest && destlen) {
        ULONG maxch = destlen / sizeof(WCHAR);
        for(i=0; i<srclen && len<maxch; i++,len++)
            dest[len] = (unsigned char)src[i];
    } else {
        len = srclen;
    }
    if(reslen) *reslen = len * sizeof(WCHAR);
    return 0;
}

void WINAPI RtlInitCodePageTable( USHORT *data, CPTABLEINFO *info )
{
    if (!info) return;
    memset(info, 0, sizeof(*info));
    if (!data) return;

    /* UTF-8 codepage: data[1] == CP_UTF8 (65001) — special case from Wine */
    if (data[1] == 65001) {
        info->CodePage = 65001;
        info->MaximumCharacterSize = 4;
        info->DefaultChar = '?';
        info->UniDefaultChar = 0xfffd;
        info->TransDefaultChar = '?';
        info->TransUniDefaultChar = '?';
        return;
    }

    /* Real NLS codepage table: data[0] = header_size, data[1] = CodePage, ... */
    {
        USHORT hdr_size = data[0];
        info->CodePage             = data[1];
        info->MaximumCharacterSize = data[2];
        info->DefaultChar          = data[3];
        info->UniDefaultChar       = data[4];
        info->TransDefaultChar     = data[5];
        info->TransUniDefaultChar  = data[6];
        memcpy(info->LeadByte, data + 7, sizeof(info->LeadByte));
        data += hdr_size;

        info->WideCharTable = data + data[0] + 1;
        info->MultiByteTable = ++data;
        data += 256;
        if (*data++) data += 256;  /* glyph table */
        info->DBCSRanges = data;
        if (*data) {
            info->DBCSCodePage = 1;
            info->DBCSOffsets  = data + 1;
        } else {
            info->DBCSCodePage = 0;
            info->DBCSOffsets  = NULL;
        }
    }
}

NTSTATUS WINAPI RtlCustomCPToUnicodeN( CPTABLEINFO *cp, WCHAR *dst, DWORD dstlen,
    DWORD *reslen, const char *src, DWORD srclen )
{
    DWORD i, len = srclen < (dstlen/sizeof(WCHAR)) ? srclen : (dstlen/sizeof(WCHAR));
    (void)cp;
    for(i=0; i<len; i++) dst[i] = (unsigned char)src[i];
    if(reslen) *reslen = len * sizeof(WCHAR);
    return 0;
}

NTSTATUS WINAPI RtlUnicodeToCustomCPN( CPTABLEINFO *cp, char *dst, DWORD dstlen,
    DWORD *reslen, const WCHAR *src, DWORD srclen )
{
    DWORD i, wlen = srclen / sizeof(WCHAR);
    DWORD len = wlen < dstlen ? wlen : dstlen;
    (void)cp;
    for(i=0; i<len; i++) dst[i] = (char)(src[i] & 0xFF);
    if(reslen) *reslen = len;
    return 0;
}

NTSTATUS WINAPI RtlUnicodeToUTF8N( LPSTR dst, DWORD dstlen, LPDWORD reslen,
    LPCWSTR src, DWORD srclen )
{
    DWORD i, wlen = srclen / sizeof(WCHAR);
    DWORD len = wlen < dstlen ? wlen : dstlen;
    for(i=0; i<len; i++) dst[i] = (char)(src[i] & 0x7F);
    if(reslen) *reslen = len;
    return 0;
}

/* ========================================================================
 * NtGdi stubs (only for functions NOT in compiled Wine sources)
 * ======================================================================== */

/* ========================================================================
 * Wine internal stubs (only for functions NOT in compiled Wine sources)
 * ======================================================================== */

/* opengl.c is still not compiled in our build */
void opengl_drawable_release( void *drawable ) { (void)drawable; }
void release_opengl_drawables( void *drawables ) { (void)drawables; }
BOOL set_dc_pixel_format_internal( HDC hdc, int format, void *drawables )
{ (void)hdc; (void)format; (void)drawables; return FALSE; }

/* ntdll functions not compiled in our build */
int ntdll_wcstoumbs( const WCHAR *src, int srclen, char *dst, int dstlen, BOOL lossy )
{ int i,n=srclen<dstlen?srclen:dstlen; (void)lossy; for(i=0;i<n;i++) dst[i]=(char)(src[i]&0xFF); return n; }

/* zero_bits from syscall.c (not compiled) */
ULONG_PTR zero_bits = 0;

/* ========================================================================
 * C runtime functions
 * ======================================================================== */

size_t strlen( const char *s ) { const char *p=s; while(*p)p++; return p-s; }
int strcmp( const char *a, const char *b ) { while(*a&&*a==*b){a++;b++;} return *(unsigned char*)a-*(unsigned char*)b; }
int strncmp( const char *a, const char *b, size_t n ) { while(n--&&*a&&*a==*b){a++;b++;} return n==(size_t)-1?0:*(unsigned char*)a-*(unsigned char*)b; }
char *strcpy( char *d, const char *s ) { char *r=d; while((*d++=*s++)); return r; }
char *strrchr( const char *s, int c ) { const char *r=NULL; while(*s){if(*s==(char)c)r=s;s++;} return (char*)r; }
char *strstr( const char *h, const char *n ) {
    if(!*n) return (char*)h;
    for(;*h;h++){ const char *a=h,*b=n; while(*a&&*b&&*a==*b){a++;b++;} if(!*b)return(char*)h; }
    return NULL;
}

int isspace( int c ) { return c==' '||c=='\t'||c=='\n'||c=='\r'||c=='\f'||c=='\v'; }
int toupper( int c ) { return (c>='a'&&c<='z') ? c-32 : c; }

/* Minimal vsnprintf supporting %d %u %x %X %s %c %p %ld %lu %lx %lld %llu %llx %% */
static int fmt_uint( char *buf, size_t n, size_t pos, unsigned long long val, int base, int upper )
{
    char tmp[24]; int i = 0;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (val == 0) tmp[i++] = '0';
    else while (val) { tmp[i++] = digits[val % base]; val /= base; }
    int wrote = 0;
    while (i > 0) { if (pos < n - 1) buf[pos] = tmp[--i]; else --i; pos++; wrote++; }
    return wrote;
}

int vsnprintf( char *buf, size_t n, const char *fmt, va_list ap )
{
    size_t pos = 0;
    if (!buf || n == 0) return 0;

    while (*fmt) {
        if (*fmt != '%') {
            if (pos < n - 1) buf[pos] = *fmt;
            pos++; fmt++;
            continue;
        }
        fmt++; /* skip '%' */
        if (*fmt == '%') { if (pos < n - 1) buf[pos] = '%'; pos++; fmt++; continue; }

        /* Flags */
        int zero_pad = 0, left = 0;
        char pad_char = ' ';
        while (*fmt == '0' || *fmt == '-') {
            if (*fmt == '0') { zero_pad = 1; pad_char = '0'; }
            if (*fmt == '-') left = 1;
            fmt++;
        }
        /* Width */
        int width = 0;
        if (*fmt == '*') { width = va_arg(ap, int); fmt++; }
        else while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        /* Precision (skip) */
        int has_prec = 0, prec = -1;
        if (*fmt == '.') { has_prec = 1; fmt++; prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else while (*fmt >= '0' && *fmt <= '9') { prec = prec * 10 + (*fmt - '0'); fmt++; }
        }
        /* Length */
        int is_long = 0, is_longlong = 0;
        if (*fmt == 'l') { is_long = 1; fmt++; if (*fmt == 'l') { is_longlong = 1; fmt++; } }
        else if (*fmt == 'z') { is_longlong = 1; fmt++; }  /* size_t */
        else if (*fmt == 'I') {  /* MSVC I64 */
            fmt++;
            if (fmt[0] == '6' && fmt[1] == '4') { is_longlong = 1; fmt += 2; }
        }

        char tmp[80]; int tlen = 0;
        switch (*fmt) {
        case 'd': case 'i': {
            long long val;
            if (is_longlong) val = va_arg(ap, long long);
            else if (is_long) val = va_arg(ap, long);
            else val = va_arg(ap, int);
            int neg = val < 0;
            unsigned long long uv = neg ? (unsigned long long)(-val) : (unsigned long long)val;
            if (neg) tmp[tlen++] = '-';
            tlen += fmt_uint(tmp, sizeof(tmp), tlen, uv, 10, 0);
            break;
        }
        case 'u': {
            unsigned long long val;
            if (is_longlong) val = va_arg(ap, unsigned long long);
            else if (is_long) val = va_arg(ap, unsigned long);
            else val = va_arg(ap, unsigned int);
            tlen = fmt_uint(tmp, sizeof(tmp), 0, val, 10, 0);
            break;
        }
        case 'x': case 'X': {
            unsigned long long val;
            if (is_longlong) val = va_arg(ap, unsigned long long);
            else if (is_long) val = va_arg(ap, unsigned long);
            else val = va_arg(ap, unsigned int);
            tlen = fmt_uint(tmp, sizeof(tmp), 0, val, 16, *fmt == 'X');
            break;
        }
        case 'p': {
            uintptr_t val = (uintptr_t)va_arg(ap, void *);
            tlen = fmt_uint(tmp, sizeof(tmp), 0, val, 16, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int slen = 0; while (s[slen]) slen++;
            if (has_prec && prec >= 0 && prec < slen) slen = prec;
            /* Pad left */
            if (!left && width > slen) for (int j = 0; j < width - slen; j++) { if (pos < n - 1) buf[pos] = ' '; pos++; }
            for (int j = 0; j < slen; j++) { if (pos < n - 1) buf[pos] = s[j]; pos++; }
            if (left && width > slen) for (int j = 0; j < width - slen; j++) { if (pos < n - 1) buf[pos] = ' '; pos++; }
            fmt++;
            continue;
        }
        case 'c': {
            int c = va_arg(ap, int);
            if (pos < n - 1) buf[pos] = (char)c;
            pos++; fmt++;
            continue;
        }
        case 'n': {
            int *p = va_arg(ap, int *);
            if (p) *p = (int)pos;
            fmt++;
            continue;
        }
        default:
            if (pos < n - 1) buf[pos] = *fmt;
            pos++; fmt++;
            continue;
        }
        tmp[tlen] = '\0';
        /* Apply width padding */
        if (!left && width > tlen) for (int j = 0; j < width - tlen; j++) { if (pos < n - 1) buf[pos] = pad_char; pos++; }
        for (int j = 0; j < tlen; j++) { if (pos < n - 1) buf[pos] = tmp[j]; pos++; }
        if (left && width > tlen) for (int j = 0; j < width - tlen; j++) { if (pos < n - 1) buf[pos] = ' '; pos++; }
        fmt++;
    }
    buf[pos < n ? pos : n - 1] = '\0';
    return (int)pos;
}

int snprintf( char *buf, size_t n, const char *fmt, ... )
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return ret;
}

int sprintf( char *buf, const char *fmt, ... )
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, (size_t)-1, fmt, ap);
    va_end(ap);
    return ret;
}

int _vsnprintf( char *buf, size_t n, const char *fmt, va_list ap )
{
    return vsnprintf(buf, n, fmt, ap);
}

int _snprintf( char *buf, size_t n, const char *fmt, ... )
{
    va_list ap;
    va_start(ap, fmt);
    int ret = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return ret;
}

int vsprintf( char *buf, const char *fmt, va_list ap )
{
    return vsnprintf(buf, (size_t)-1, fmt, ap);
}

void qsort( void *base, size_t nmemb, size_t size, int(*compar)(const void*,const void*) )
{
    char *b = (char*)base;
    char tmp[256];
    if(size > sizeof(tmp)) return;
    for(size_t i=0; i<nmemb; i++)
        for(size_t j=i+1; j<nmemb; j++)
            if(compar(b+i*size, b+j*size) > 0) {
                memcpy(tmp, b+i*size, size);
                memcpy(b+i*size, b+j*size, size);
                memcpy(b+j*size, tmp, size);
            }
}

/* Wide string functions */
size_t wcslen( const WCHAR *s ) { const WCHAR *p=s; while(*p)p++; return p-s; }
WCHAR *wcscpy( WCHAR *d, const WCHAR *s ) { WCHAR *r=d; while((*d++=*s++)); return r; }
WCHAR *wcscat( WCHAR *d, const WCHAR *s ) { WCHAR *r=d; while(*d)d++; while((*d++=*s++)); return r; }
WCHAR *wcschr( const WCHAR *s, WCHAR c ) { while(*s){if(*s==c)return(WCHAR*)s;s++;} return c?NULL:(WCHAR*)s; }
WCHAR *wcsrchr( const WCHAR *s, WCHAR c ) { const WCHAR *r=NULL; while(*s){if(*s==c)r=s;s++;} return (WCHAR*)r; }
int wcscmp( const WCHAR *a, const WCHAR *b ) { while(*a&&*a==*b){a++;b++;} return *a-*b; }
int _wcsicmp( const WCHAR *a, const WCHAR *b ) {
    while(*a&&*b){ WCHAR ca=(*a>='A'&&*a<='Z')?*a+32:*a; WCHAR cb=(*b>='A'&&*b<='Z')?*b+32:*b;
    if(ca!=cb) return ca-cb; a++;b++; } return *a-*b; }
int wcsnicmp( const WCHAR *a, const WCHAR *b, size_t n ) {
    while(n--&&*a&&*b){ WCHAR ca=(*a>='A'&&*a<='Z')?*a+32:*a; WCHAR cb=(*b>='A'&&*b<='Z')?*b+32:*b;
    if(ca!=cb) return ca-cb; a++;b++; } return 0; }
long wcstol( const WCHAR *s, WCHAR **end, int base ) {
    long v=0; int neg=0; while(*s==' ')s++;
    if(*s=='-'){neg=1;s++;} else if(*s=='+')s++;
    if(base==0){base=10; if(*s=='0'){s++;base=8;if(*s=='x'||*s=='X'){s++;base=16;}}}
    while(*s){ int d=-1;
        if(*s>='0'&&*s<='9')d=*s-'0'; else if(*s>='a'&&*s<='f')d=*s-'a'+10; else if(*s>='A'&&*s<='F')d=*s-'A'+10;
        if(d<0||d>=base)break; v=v*base+d; s++; }
    if(end)*end=(WCHAR*)s; return neg?-v:v; }
unsigned long wcstoul( const WCHAR *s, WCHAR **end, int base ) {
    return (unsigned long)wcstol(s, end, base); }

float roundf( float x ) {
    if (x >= 0.0f) return (float)(int)(x + 0.5f);
    return (float)(int)(x - 0.5f);
}
