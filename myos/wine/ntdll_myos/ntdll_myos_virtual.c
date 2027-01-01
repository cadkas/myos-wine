/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_virtual.c — Virtual memory: Nt* memory → MyOS syscalls
 *
 * Maps NT virtual memory to MyOS mmap:
 *   NtAllocateVirtualMemory → myos_mmap
 *   NtFreeVirtualMemory     → myos_munmap
 *   NtProtectVirtualMemory  → myos_mprotect
 *   NtCreateSection         → myos_create_file_mapping
 *   NtMapViewOfSection      → myos_mmap
 */
#include "../../lib/knowndlls.h"
#include "ntdll_myos_helpers.h"
#include "../../kernel/child_vm.h"
#include "../../kernel/rangetree.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_arch.h"
#include "ntdll_myos_wineserver.h"
#include "dll_debug.h"
#include "../wine_src/dlls/win32u/win32syscalls.h"
extern int ntdll_fast_tid(void);   /* TEB based thread id, ntdll_myos_thread.c */

extern NTSTATUS __cdecl DbgPrint(const char *fmt, ...);
extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
/* myos_print() (always-on serial writer; DbgPrint is suppressed in this build)
 * is declared in myos.h, which this file already includes. */
extern void *__stdcall NtCurrentTeb(void);

#define MYOS_NT_FILE_HANDLE_BASE    0x10000  /* + (fd << 2), A4 step 2 (ntdll_myos_handles.h) */
#define MYOS_NT_FILE_HANDLE_LIMIT   (0x10000 + (0xB000 << 2) - 1)
#define MYOS_MAX_SECTION_HANDLES    MYOS_NTH_SECTION_MAX_IDS /* dynamic two-level meta table; matches ntdll_myos_handles.h */
#define MYOS_FSEEK_SET              0
#define MYOS_FSEEK_CUR              1
#define MYOS_FSEEK_END              2
#define MYOS_USER_BASE              0x10000000ULL
#define MYOS_USER_END               0x7FFF00000000ULL
#define MYOS_ALLOCATION_GRANULARITY 0x10000ULL
#define MYOS_INITIAL_PRIVATE_ALLOCS 32
#define MYOS_INITIAL_IMAGE_VIEWS    32
#define MYOS_INITIAL_MAPPED_VIEWS   32

#ifndef MYOS_WINE_SERVER_BACKEND_WINESERVER
#define MYOS_WINE_SERVER_BACKEND_WINESERVER 0
#endif

#ifndef FIELD_OFFSET
#define FIELD_OFFSET(type, field) ((LONG)offsetof(type, field))
#endif

typedef struct _SECTION_BASIC_INFORMATION {
    PVOID BaseAddress;
    ULONG Attributes;
    LARGE_INTEGER Size;
} SECTION_BASIC_INFORMATION, *PSECTION_BASIC_INFORMATION;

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

typedef struct _MYOS_SECTION_META {
    int used;
    uint32_t generation;   /* kernel mapping generation this meta belongs to */
    uint64_t size;
    ULONG attributes;
    ULONG allows;          /* the page protections of the sections made under this number (one for all sections of a file) */
    ULONG access;          /* SECTION_MAP_* its handles were asked for */
    SECTION_IMAGE_INFORMATION image_info;
    char path[512];
    char name[260];
} myos_section_meta_t;

#define SECTION_MAY_WRITE   0x2u       /* SECTION_MAP_WRITE, _READ, _EXECUTE */
#define SECTION_MAY_READ    0x4u
#define SECTION_MAY_EXECUTE 0x8u
#define SECTION_MAY_ALL     0xEu

/* the protections memory may have whose first protection (a view) or whose section's protections are `most`; measured: viewprot.c */
static ULONG myos_prot_within(ULONG most)
{
    ULONG all = 0;
    if (most & (0x02 | 0x08 | 0x04 | 0x20 | 0x80 | 0x40)) all |= 0x02 | 0x08;      /* PAGE_READONLY, PAGE_WRITECOPY */
    if (most & (0x04 | 0x40)) all |= 0x04;                                         /* PAGE_READWRITE */
    if (most & 0xF0) all |= 0x10;                                                  /* PAGE_EXECUTE */
    if (most & (0x20 | 0x80 | 0x40)) all |= 0x20 | 0x80;                           /* PAGE_EXECUTE_READ, _WRITECOPY */
    if (most & 0x40) all |= 0x40;                                                  /* PAGE_EXECUTE_READWRITE */
    return all | 0x01;
}

#ifndef STATUS_SECTION_PROTECTION
#define STATUS_SECTION_PROTECTION ((NTSTATUS)0xC000004E)
#endif

static ULONG myos_section_access(ULONG desired)
{
    if (desired & 0x10000000u) return SECTION_MAY_ALL;                             /* GENERIC_ALL */
    return (desired & SECTION_MAY_ALL) | ((desired & 0x80000000u) ? SECTION_MAY_READ : 0) | ((desired & 0x40000000u) ? SECTION_MAY_WRITE : 0) |
           ((desired & 0x20000000u) ? SECTION_MAY_EXECUTE : 0);
}

typedef struct _MYOS_IMAGE_DATA_DIRECTORY {
    ULONG VirtualAddress;
    ULONG Size;
} MYOS_IMAGE_DATA_DIRECTORY;

/* Dynamic 2-level on-demand section metadata table: 256 L1 * 512 L2 * 256 entries = 33.5M section IDs
 * with only 2 KB BSS (no fixed 4096 cap; allocates ~220 KB chunks on demand via myos_mmap). */
#define MYOS_SEC_META_CHUNK_SHIFT 8u   /* 256 entries per chunk */
#define MYOS_SEC_META_CHUNK_SIZE  (1u << MYOS_SEC_META_CHUNK_SHIFT)
#define MYOS_SEC_META_L2_SHIFT    9u   /* 512 chunk pointers per 4 KB L2 page */
#define MYOS_SEC_META_L2_SIZE     (1u << MYOS_SEC_META_L2_SHIFT)
#define MYOS_SEC_META_L1_SIZE     256u
static myos_section_meta_t **myos_sec_meta_l1[MYOS_SEC_META_L1_SIZE];

static myos_section_meta_t *myos_sec_meta_get(int id)
{
    if (id < 0 || (uint32_t)id >= MYOS_MAX_SECTION_HANDLES) return NULL;
    uint32_t chunk = (uint32_t)id >> MYOS_SEC_META_CHUNK_SHIFT;
    uint32_t l1 = chunk >> MYOS_SEC_META_L2_SHIFT;
    uint32_t l2 = chunk & (MYOS_SEC_META_L2_SIZE - 1u);
    if (l1 >= MYOS_SEC_META_L1_SIZE) return NULL;
    myos_section_meta_t **dir = __atomic_load_n(&myos_sec_meta_l1[l1], __ATOMIC_ACQUIRE);
    if (!dir) return NULL;
    myos_section_meta_t *arr = __atomic_load_n(&dir[l2], __ATOMIC_ACQUIRE);
    if (!arr) return NULL;
    return &arr[(uint32_t)id & (MYOS_SEC_META_CHUNK_SIZE - 1u)];
}

static myos_section_meta_t *myos_sec_meta_ensure(int id)
{
    if (id < 0 || (uint32_t)id >= MYOS_MAX_SECTION_HANDLES) return NULL;
    uint32_t chunk = (uint32_t)id >> MYOS_SEC_META_CHUNK_SHIFT;
    uint32_t l1 = chunk >> MYOS_SEC_META_L2_SHIFT;
    uint32_t l2 = chunk & (MYOS_SEC_META_L2_SIZE - 1u);
    if (l1 >= MYOS_SEC_META_L1_SIZE) return NULL;
    myos_section_meta_t **dir = __atomic_load_n(&myos_sec_meta_l1[l1], __ATOMIC_ACQUIRE);
    if (!dir) {
        size_t dsz = MYOS_SEC_META_L2_SIZE * sizeof(myos_section_meta_t *);
        myos_section_meta_t **ndir = (myos_section_meta_t **)myos_mmap(NULL, dsz, MYOS_PROT_READ | MYOS_PROT_WRITE, 0);
        if (!ndir) return NULL;
        memset(ndir, 0, dsz);
        myos_section_meta_t **exp = NULL;
        if (!__atomic_compare_exchange_n(&myos_sec_meta_l1[l1], &exp, ndir, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            myos_munmap(ndir, dsz);
            dir = exp;
        } else {
            dir = ndir;
        }
    }
    myos_section_meta_t *arr = __atomic_load_n(&dir[l2], __ATOMIC_ACQUIRE);
    if (!arr) {
        size_t csz = ((MYOS_SEC_META_CHUNK_SIZE * sizeof(myos_section_meta_t)) + 0xFFFULL) & ~0xFFFULL;
        myos_section_meta_t *narr = (myos_section_meta_t *)myos_mmap(NULL, csz, MYOS_PROT_READ | MYOS_PROT_WRITE, 0);
        if (!narr) return NULL;
        memset(narr, 0, csz);
        myos_section_meta_t *exp = NULL;
        if (!__atomic_compare_exchange_n(&dir[l2], &exp, narr, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            myos_munmap(narr, csz);
            arr = exp;
        } else {
            arr = narr;
        }
    }
    return &arr[(uint32_t)id & (MYOS_SEC_META_CHUNK_SIZE - 1u)];
}

static int myos_update_section_meta_from_mapping(int mapping_id, ULONG attributes)
{
    myos_file_mapping_info_t info;
    myos_section_meta_t *m;

    if (mapping_id < 0 || mapping_id >= (int)MYOS_MAX_SECTION_HANDLES)
        return 0;
    if (myos_query_file_mapping(mapping_id, &info) < 0)
        return 0;
    m = myos_sec_meta_ensure(mapping_id);
    if (!m) return 0;

    m->used = 1;
    m->generation = info.generation;
    m->size = info.size;
    m->attributes = attributes;
    m->allows = info.protect & 0xffff;
    m->access = SECTION_MAY_ALL;
    memset(&m->image_info, 0, sizeof(m->image_info));
    m->path[0] = '\0';
    m->name[0] = '\0';
    return 1;
}

/* Record the kernel generation for a mapping whose meta was filled in by a
 * local create/open path (attributes, image info, path set by the caller). */
static void myos_section_meta_stamp(int mapping_id)
{
    myos_file_mapping_info_t info;
    myos_section_meta_t *m = myos_sec_meta_get(mapping_id);

    if (!m) return;
    if (myos_query_file_mapping(mapping_id, &info) < 0) return;
    m->generation = info.generation;
}

/* Kernel mapping ids are reused once a mapping is destroyed, but the meta
 * table was never invalidated.  A content process that had loaded a DLL
 * image section with id N and closed it kept attributes=SEC_IMAGE for N;
 * when the parent later created shared memory that got id N and sent it
 * over IPC, NtQuerySection reported SEC_IMAGE and Firefox aborted with
 * "Shared memory PlatformHandle is not safe to map".  So: meta is only
 * trusted while its generation matches the live kernel mapping. */
static int myos_section_meta_is_current(int mapping_id)
{
    myos_file_mapping_info_t info;
    myos_section_meta_t *m = myos_sec_meta_get(mapping_id);

    if (!m || !m->used) return 0;
    if (myos_query_file_mapping(mapping_id, &info) < 0) {
        m->used = 0;
        return 0;
    }
    if (info.generation != m->generation) {
        m->used = 0;
        return 0;
    }
    return 1;
}

/* What stands for a thing with a kernel object of its own on Windows is a section here, and says so when it is asked for its kind: the browser behind web views
 * (WebView2 from version 159 on) takes a composition visual from its host only when NtQueryObject calls it "Composition" - WhatsApp's window stayed empty.
 * dcomp.dll makes such a section with a flag Windows does not know (SECTION_KIND_*); the kernel keeps it above the protection, so every copy in every process
 * has it.  Measured: build/apptest/apps/objkind.c */
#define SECTION_KIND_FLAGS       0x00300000u
#define SECTION_KIND_COMPOSITION 0x00100000u    /* a visual two programs share */
#define SECTION_KIND_SURFACE     0x00200000u    /* the place for the pictures of a swap chain (DCompositionCreateSurfaceHandle) */
#define SECTION_KIND_OF(protect) (((protect) << 4) & SECTION_KIND_FLAGS)

const WCHAR *ntdll_section_type_name(HANDLE handle)
{
    myos_file_mapping_info_t info;

    if (myos_query_file_mapping(myos_nth_section_id(handle), &info) < 0) return L"Section";
    switch (SECTION_KIND_OF(info.protect))
    {
        case SECTION_KIND_COMPOSITION: return L"Composition";
        case SECTION_KIND_SURFACE:     return L"DxgkCompositionObject";
    }
    return L"Section";
}

static void myos_section_meta_set_name(int mapping_id, const char *name)
{
    myos_section_meta_t *m;
    if (!name) return;
    m = myos_sec_meta_ensure(mapping_id);
    if (!m) return;
    strncpy(m->name, name, sizeof(m->name) - 1);
    m->name[sizeof(m->name) - 1] = '\0';
}

static char virtual_ascii_tolower(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static int virtual_ascii_icontains(const char *str, const char *needle)
{
    size_t i, j;
    if (!str || !needle || !needle[0]) return 0;
    for (i = 0; str[i]; ++i)
    {
        for (j = 0; needle[j]; ++j)
            if (virtual_ascii_tolower(str[i + j]) != virtual_ascii_tolower(needle[j]))
                break;
        if (!needle[j]) return 1;
    }
    return 0;
}

static void virtual_debug_salmon_section(const char *op, const char *name, int a, int b)
{
    if (MYOS_WINE_DEBUG && virtual_ascii_icontains(name, "salmon"))
        DbgPrint("[SALMON-SECTION] %s name='%s' a=%d b=%d\n",
                 op ? op : "?", name ? name : "", a, b);
}

typedef struct _MYOS_IMAGE_VIEW {
    void *base;
    uint64_t size;
    int mapping_id;
    char path[512];
    int used;
    int exception_registered;
    uint32_t page_count;
    USHORT *page_prot;   /* PAGE_* incl. PAGE_GUARD (0x100) */
    int shared_fmap_id;  /* >= 0: copy-on-write view of the shared image mapping (see myos_map_sec_image_view_shared) */
} myos_image_view_t;

static myos_image_view_t *myos_image_views;
static uint32_t myos_image_views_capacity;

typedef struct _MYOS_MAPPED_VIEW {
    int used;
    void *base;
    uint64_t size;
    int mapping_id;
    char path[512];
    ULONG allocation_protect;
    int private_copy; /* 0=file mapping, 1=private mmap, 2=shared cache view */
    int resv;         /* view of a SEC_RESERVE section: the kernel knows which pages are committed */
    uint64_t section_offset;   /* where the view starts in its section */
} myos_mapped_view_t;

static myos_mapped_view_t *myos_mapped_views;
static uint32_t myos_mapped_views_capacity;

typedef struct _MYOS_PRIVATE_ALLOC {
    int used;
    void *base;
    uint64_t size;
    ULONG allocation_protect;
    uint32_t page_count;
    USHORT *page_prot;   /* PAGE_* incl. PAGE_GUARD (0x100); one block with `committed`, which lies behind it */
    UCHAR *committed;
    rt_node_t *node;     /* in myos_private_tree; its `user` is the place in this table */
    UCHAR write_watch_enabled;
} myos_private_alloc_t;

static myos_private_alloc_t *myos_private_allocs;
static uint32_t myos_private_allocs_capacity;
static uint32_t myos_private_allocs_free;       /* no free place below this one */
static rt_tree_t myos_private_tree;             /* the allocations in the order of their addresses (virtual_meta_lock) */

static volatile int virtual_meta_lock_owner;
static unsigned int virtual_meta_lock_depth;

/* for NtSuspendThread: does this thread hold the lock right now? */
int ntdll_myos_virtual_lock_held_by(int tid)
{
    return tid > 0 && __atomic_load_n(&virtual_meta_lock_owner, __ATOMIC_ACQUIRE) == tid;
}

static void virtual_meta_lock_acquire(void)
{
    int tid = ntdll_fast_tid();

    if (tid <= 0) tid = (int)myos_get_pid();
    /* The owner is the lock word. NtSuspendThread must see ownership even
     * when it stops this thread immediately after the successful exchange. */
    if (__atomic_load_n(&virtual_meta_lock_owner, __ATOMIC_RELAXED) == tid) {
        virtual_meta_lock_depth++;
        return;
    }
    while (!__sync_bool_compare_and_swap(&virtual_meta_lock_owner, 0, tid))
        myos_task_yield();
}

static void virtual_meta_lock_release(void)
{
    if (virtual_meta_lock_depth) {
        virtual_meta_lock_depth--;
        return;
    }
    __atomic_store_n(&virtual_meta_lock_owner, 0, __ATOMIC_RELEASE);
}

#define MYOS_PE_BASE_CACHE_SIZE 32

typedef struct _MYOS_PE_BASE_CACHE {
    uintptr_t base;
    uintptr_t end;
    uint32_t image_size;
    uint32_t generation;
} myos_pe_base_cache_t;

static myos_pe_base_cache_t myos_pe_base_cache[MYOS_PE_BASE_CACHE_SIZE];
static uint32_t myos_pe_base_cache_generation = 1;
static uint32_t myos_pe_base_cache_next;

/* Ranges known NOT to belong to any PE image.  A window is valid while both generations are the ones it
 * was recorded with: the positive cache's (bumped when a view or an allocation goes away) and
 * myos_pe_neg_generation (bumped when an image, a view or an allocation appears, when protections change,
 * and after every kernel-loader myos_dlopen - ntdll_myos_image_layout_changed).  Without this every
 * VirtualQuery on a heap/stack address rescanned up to 2048 pages backwards, one syscall each - Delphi
 * programs (PDFEdit) call VirtualQuery constantly and took minutes to start. */
#define MYOS_PE_NEG_CACHE_SIZE 32
static struct { uintptr_t lo, hi; uint32_t generation, ngen; } myos_pe_neg_cache[MYOS_PE_NEG_CACHE_SIZE];
static uint32_t myos_pe_neg_cache_next;
static uint32_t myos_pe_neg_generation = 1;

static void myos_pe_neg_cache_drop(void)
{
    if (!++myos_pe_neg_generation)
    {
        myos_pe_neg_generation = 1;
        memset(myos_pe_neg_cache, 0, sizeof(myos_pe_neg_cache));
    }
}

/* the kernel loader mapped an image this ntdll keeps no record of (myos_dlopen) */
void ntdll_myos_image_layout_changed(void)
{
    myos_pe_neg_cache_drop();
}

static int myos_pe_neg_valid(uint32_t k)
{
    return myos_pe_neg_cache[k].generation == myos_pe_base_cache_generation &&
           myos_pe_neg_cache[k].ngen == myos_pe_neg_generation;
}

static void myos_pe_base_cache_invalidate(void)
{
    myos_pe_base_cache_generation++;
    if (!myos_pe_base_cache_generation)
    {
        myos_pe_base_cache_generation = 1;
        memset(myos_pe_base_cache, 0, sizeof(myos_pe_base_cache));
        memset(myos_pe_neg_cache, 0, sizeof(myos_pe_neg_cache));
    }
}

static void *myos_pe_base_cache_lookup(uintptr_t target, uint32_t *image_size_out)
{
    for (uint32_t i = 0; i < MYOS_PE_BASE_CACHE_SIZE; i++)
    {
        if (myos_pe_base_cache[i].generation != myos_pe_base_cache_generation)
            continue;
        if (target >= myos_pe_base_cache[i].base && target < myos_pe_base_cache[i].end)
        {
            if (image_size_out) *image_size_out = myos_pe_base_cache[i].image_size;
            return (void *)myos_pe_base_cache[i].base;
        }
    }
    return NULL;
}

static void myos_pe_base_cache_store(uintptr_t base, uint32_t image_size)
{
    uintptr_t end;
    uint32_t slot;

    if (!base || !image_size) return;
    end = base + (uintptr_t)image_size;
    if (end <= base) return;

    slot = myos_pe_base_cache_next++ % MYOS_PE_BASE_CACHE_SIZE;
    myos_pe_base_cache[slot].base = base;
    myos_pe_base_cache[slot].end = end;
    myos_pe_base_cache[slot].image_size = image_size;
    myos_pe_base_cache[slot].generation = myos_pe_base_cache_generation;
}

#define MYOS_KERNEL_HOLE_START 0x80000000ULL    /* = MMAP_USER_HOLE_START / _END in kernel/mmap.h */
#define MYOS_KERNEL_HOLE_END   0xE0000000ULL   /* picture windows up to 8K since 2026-12-16 */
#define MYOS_LIBRARY_HOLE_START 0x7C000000ULL   /* = PERM_DLL_START / _END: libraries the kernel loads for everybody (MyOS' own, this ntdll); x86 kernel only */
#define MYOS_LIBRARY_HOLE_END   0x7E000000ULL
/* Ranges no program gets, whatever it asks for (what is mapped there is an image or a picture): 1 = `at` lies in one, its bounds in *start and *end;
 * 0 = no, *start = where the next one begins (0 = none) */
static int kernel_hole(uintptr_t at, uintptr_t *start, uintptr_t *end)
{
#if defined(__x86_64__) && !defined(MYOS_ARM64EC)
    if (at < MYOS_LIBRARY_HOLE_END) {
        *start = MYOS_LIBRARY_HOLE_START; *end = MYOS_LIBRARY_HOLE_END;
        return at >= MYOS_LIBRARY_HOLE_START;
    }
#endif
    *start = at < MYOS_KERNEL_HOLE_END ? MYOS_KERNEL_HOLE_START : 0; *end = MYOS_KERNEL_HOLE_END;
    return *start && at >= *start;
}
#ifndef MEM_FREE
#define MEM_FREE    0x00010000
#define MEM_PRIVATE 0x00020000
#define MEM_MAPPED  0x00040000
#define MEM_IMAGE   0x01000000
#endif

#ifndef MEM_WRITE_WATCH
#define MEM_WRITE_WATCH 0x00200000
#endif

#ifndef WRITE_WATCH_FLAG_RESET
#define WRITE_WATCH_FLAG_RESET 0x00000001
#endif

#ifndef STATUS_INVALID_ADDRESS
#define STATUS_INVALID_ADDRESS ((NTSTATUS)0xC0000141L)
#endif

#ifndef STATUS_MEMORY_NOT_ALLOCATED
#define STATUS_MEMORY_NOT_ALLOCATED ((NTSTATUS)0xC00000A0L)
#endif

#ifndef STATUS_SECTION_NOT_IMAGE
#define STATUS_SECTION_NOT_IMAGE ((NTSTATUS)0xC0000049L)
#endif

#define MYOS_PTE_DIRTY (1ULL << 6)

typedef enum _MEMORY_INFORMATION_CLASS {
    MemoryBasicInformation = 0,
    MemoryWorkingSetInformation = 1,
    MemoryMappedFilenameInformation = 2,
    MemoryRegionInformation = 3,
    MemoryWorkingSetExInformation = 4,
    MemorySharedCommitInformation = 5,
    MemoryImageInformation = 6,
    MemoryWineLoadUnixLib = 1000,
    MemoryWineLoadUnixLibWow64,
    MemoryWineLoadUnixLibByName,
    MemoryWineLoadUnixLibByNameWow64,
    MemoryWineUnloadUnixLib,
} MEMORY_INFORMATION_CLASS;

typedef struct _MEMORY_SECTION_NAME {
    UNICODE_STRING SectionFileName;
} MEMORY_SECTION_NAME, *PMEMORY_SECTION_NAME;

typedef union _MEMORY_WORKING_SET_EX_BLOCK {
    ULONG_PTR Flags;
    struct {
        ULONG_PTR Valid : 1;
        ULONG_PTR ShareCount : 3;
        ULONG_PTR Win32Protection : 11;
        ULONG_PTR Shared : 1;
        ULONG_PTR Node : 6;
        ULONG_PTR Locked : 1;
        ULONG_PTR LargePage : 1;
        ULONG_PTR Reserved : (sizeof(ULONG_PTR) * 8) - 24;
    };
} MEMORY_WORKING_SET_EX_BLOCK, *PMEMORY_WORKING_SET_EX_BLOCK;

typedef struct _MEMORY_WORKING_SET_EX_INFORMATION {
    PVOID VirtualAddress;
    MEMORY_WORKING_SET_EX_BLOCK VirtualAttributes;
} MEMORY_WORKING_SET_EX_INFORMATION, *PMEMORY_WORKING_SET_EX_INFORMATION;

typedef struct _MEMORY_REGION_INFORMATION {
    PVOID AllocationBase;
    ULONG AllocationProtect;
    union {
        ULONG RegionType;
        struct {
            ULONG Private : 1;
            ULONG MappedDataFile : 1;
            ULONG MappedImage : 1;
            ULONG MappedPageFile : 1;
            ULONG MappedPhysical : 1;
            ULONG DirectMapped : 1;
            ULONG Reserved : 26;
        };
    };
    SIZE_T RegionSize;
    SIZE_T CommitSize;
    ULONG_PTR PartitionId;
    ULONG_PTR NodePreference;
} MEMORY_REGION_INFORMATION, *PMEMORY_REGION_INFORMATION;

typedef struct _MEMORY_IMAGE_INFORMATION {
    PVOID ImageBase;
    SIZE_T SizeOfImage;
    union {
        ULONG ImageFlags;
        struct {
            ULONG ImagePartialMap : 1;
            ULONG ImageNotExecutable : 1;
            ULONG ImageSigningLevel : 4;
            ULONG Reserved : 26;
        };
    };
} MEMORY_IMAGE_INFORMATION, *PMEMORY_IMAGE_INFORMATION;

extern void myos_register_exception_info(uint64_t base, uint32_t size, void *pdata, uint32_t count);
extern void myos_unregister_exception_info(uint64_t base);

static int myos_find_image_view(void *base);
extern int ntdll_get_file_handle_path(HANDLE handle, char *out, size_t out_len);

#define SEC_IMAGE 0x01000000
#define IMAGE_DOS_SIGNATURE 0x5A4D
#define IMAGE_NT_SIGNATURE  0x00004550
#define IMAGE_FILE_DLL      0x2000
#define IMAGE_NT_OPTIONAL_HDR32_MAGIC 0x10b
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC 0x20b
#define IMAGE_DIRECTORY_ENTRY_EXCEPTION 3
#define MYOS_IMAGE_SCN_MEM_EXECUTE 0x20000000u
#define MYOS_IMAGE_SCN_MEM_READ    0x40000000u
#define MYOS_IMAGE_SCN_MEM_WRITE   0x80000000u
#define MYOS_IMAGE_SCN_MEM_FLAGS   (MYOS_IMAGE_SCN_MEM_EXECUTE | MYOS_IMAGE_SCN_MEM_READ | MYOS_IMAGE_SCN_MEM_WRITE)
#define MYOS_FAST_IMAGE_MAX_SECTIONS 96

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
    ULONG  SizeOfHeapReserve;
    ULONG  SizeOfHeapCommit;
    ULONG  LoaderFlags;
    ULONG  NumberOfRvaAndSizes;
    MYOS_IMAGE_DATA_DIRECTORY DataDirectory[16];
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
    ULONGLONG SizeOfHeapReserve;
    ULONGLONG SizeOfHeapCommit;
    ULONG  LoaderFlags;
    ULONG  NumberOfRvaAndSizes;
    MYOS_IMAGE_DATA_DIRECTORY DataDirectory[16];
} MYOS_IMAGE_OPTIONAL_HEADER64_MIN;

typedef struct {
    ULONG Signature;
    MYOS_IMAGE_FILE_HEADER FileHeader;
} MYOS_IMAGE_NT_HEADERS_PREFIX;

typedef struct {
    UCHAR Name[8];
    union {
        ULONG PhysicalAddress;
        ULONG VirtualSize;
    } Misc;
    ULONG VirtualAddress;
    ULONG SizeOfRawData;
    ULONG PointerToRawData;
    ULONG PointerToRelocations;
    ULONG PointerToLinenumbers;
    USHORT NumberOfRelocations;
    USHORT NumberOfLinenumbers;
    ULONG Characteristics;
} MYOS_IMAGE_SECTION_HEADER;
#pragma pack(pop)

static uint32_t myos_align_up(uint32_t value, uint32_t align)
{
    if (!align) return value;
    return (value + align - 1) & ~(align - 1);
}

static uint64_t myos_align_down64(uint64_t value, uint64_t align)
{
    if (!align) return value;
    return value & ~(align - 1);
}

static int myos_pe_section_name_starts(const UCHAR name[8], const char *prefix)
{
    uint32_t i;

    for (i = 0; prefix[i]; i++)
    {
        if (i >= 8) return 0;
        if (name[i] != (UCHAR)prefix[i]) return 0;
    }
    return 1;
}

static int myos_pe_section_is_debug(const MYOS_IMAGE_SECTION_HEADER *sec)
{
    /* a name of more than 8 characters: debug data when it may be discarded, else the program's own (.qtmetadata: VLC) */
    if (sec->Name[0] == '/') return !!(sec->Characteristics & 0x02000000u /* IMAGE_SCN_MEM_DISCARDABLE */);
    return myos_pe_section_name_starts(sec->Name, ".debug") ||
           myos_pe_section_name_starts(sec->Name, ".zdebug");
}

static int myos_pe_section_is_runtime(const MYOS_IMAGE_SECTION_HEADER *sec)
{
    if (!(sec->Characteristics & MYOS_IMAGE_SCN_MEM_FLAGS)) return 0;
    if (myos_pe_section_is_debug(sec)) return 0;
    return 1;
}

static int myos_path_equal_ci(const char *a, const char *b);

static int myos_is_shell32_system_path(const char *path)
{
    return myos_path_equal_ci(path, "C:\\windows\\system32\\shell32.dll");
}

typedef struct
{
    int valid;
    int loading;
    char path[512];
    uint32_t raw_size;
    uint32_t image_size;
    uint8_t *image;
} myos_image_template_cache_t;

static myos_image_template_cache_t shell32_image_template;
static int myos_register_image_view(void *base, uint32_t size, int mapping_id);
static void myos_image_view_apply(int view);
static void myos_ensure_main_image_view(void);
static void myos_ensure_module_view_for(void *addr);
static int myos_is_own_ntdll_code(void *base, SIZE_T size);
static int myos_find_image_view_range(void *base, uint32_t size, uint32_t *page_index, uint32_t *page_count);
static void myos_register_image_exception_info(void *base, uint32_t image_size);
static int myos_file_read_exact_at(int fd, uint32_t offset, void *buf, uint32_t size);

typedef struct
{
    int valid;
    int loading;
    char path[512];
    uint32_t raw_size;
    uint8_t *data;
} myos_raw_file_template_cache_t;

static myos_raw_file_template_cache_t shell32_raw_file_template;
static uint32_t shell32_raw_file_shared_hit_logs;

static int myos_cached_image_matches(const char *path, uint32_t raw_size)
{
    return shell32_image_template.valid &&
           shell32_image_template.image &&
           shell32_image_template.raw_size == raw_size &&
           myos_path_equal_ci(shell32_image_template.path, path);
}

static void myos_maybe_cache_shell32_image(const char *path, uint32_t raw_size,
                                           const uint8_t *image, uint32_t image_size)
{
    uint8_t *copy;

    if (!path || !image || !image_size) return;
    if (!myos_is_shell32_system_path(path)) return;
    if (shell32_image_template.valid || shell32_image_template.loading) return;

    shell32_image_template.loading = 1;
    copy = (uint8_t *)myos_alloc(image_size);
    if (copy)
    {
        memcpy(copy, image, image_size);
        shell32_image_template.image = copy;
        shell32_image_template.raw_size = raw_size;
        shell32_image_template.image_size = image_size;
        strncpy(shell32_image_template.path, path, sizeof(shell32_image_template.path) - 1);
        shell32_image_template.path[sizeof(shell32_image_template.path) - 1] = '\0';
        shell32_image_template.valid = 1;
    DbgPrint("[NTDLL-CACHE] shell32 image template stored\n");
    }
    shell32_image_template.loading = 0;
}

static NTSTATUS myos_map_cached_shell32_image(const char *path, uint32_t raw_size,
                                              int mapping_id, PVOID *BaseAddress,
                                              PSIZE_T ViewSize)
{
    uint8_t *image;
    void *requested_base;
    uint32_t mmap_flags = 0;
    uint32_t image_size;

    if (!myos_cached_image_matches(path, raw_size)) return STATUS_NOT_SUPPORTED;
    DbgPrint("[NTDLL-CACHE] shell32 image template hit\n");

    image_size = shell32_image_template.image_size;
    requested_base = BaseAddress ? *BaseAddress : NULL;
    if (requested_base) mmap_flags |= MYOS_MAP_FIXED;

    image = (uint8_t *)myos_mmap(requested_base, image_size,
                                 MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC,
                                 mmap_flags);
    if (!image)
        return requested_base ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;

    memcpy(image, shell32_image_template.image, image_size);
    {
        const int view = myos_register_image_view(image, image_size, mapping_id);
        if (view < 0)
        {
            myos_munmap(image, image_size);
            return STATUS_NO_MEMORY;
        }
        myos_register_image_exception_info(image, image_size);
        myos_image_view_apply(view);
    }
#if 1 /* [IMG-MAP] module-map trace — ENABLED for recursion diagnosis */
    {
        myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
        char _imb[160];
        snprintf(_imb, sizeof(_imb),
                 "[IMG-MAP] base=%p size=0x%x id=%d path='%s'\n",
                 image, (unsigned)image_size, mapping_id,
                 sm ? sm->path : "");
        myos_print(_imb);
    }
#endif
    *BaseAddress = image;
    *ViewSize = image_size;
    return STATUS_SUCCESS;
}

static int myos_ensure_shell32_raw_file_cache(const char *path, uint32_t raw_size)
{
    uint8_t *copy;
    int fd;

    if (!path || !raw_size) return 0;
    if (!myos_is_shell32_system_path(path)) return 0;
    if (shell32_raw_file_template.valid &&
        shell32_raw_file_template.data &&
        shell32_raw_file_template.raw_size >= raw_size &&
        myos_path_equal_ci(shell32_raw_file_template.path, path))
        return 1;
    if (shell32_raw_file_template.loading) return 0;

    shell32_raw_file_template.loading = 1;
    copy = (uint8_t *)myos_mmap(NULL, myos_align_up(raw_size, 0x1000),
                                MYOS_PROT_READ | MYOS_PROT_WRITE, 0);
    if (!copy) goto fail;

    fd = myos_fopen(path, 0);
    if (fd < 0)
    {
        myos_munmap(copy, myos_align_up(raw_size, 0x1000));
        goto fail;
    }
    if (myos_file_read_exact_at(fd, 0, copy, raw_size) < 0)
    {
        myos_fclose(fd);
        myos_munmap(copy, myos_align_up(raw_size, 0x1000));
        goto fail;
    }
    myos_fclose(fd);

    if (shell32_raw_file_template.data)
        myos_munmap(shell32_raw_file_template.data,
                    myos_align_up(shell32_raw_file_template.raw_size, 0x1000));
    shell32_raw_file_template.data = copy;
    shell32_raw_file_template.raw_size = raw_size;
    strncpy(shell32_raw_file_template.path, path,
            sizeof(shell32_raw_file_template.path) - 1);
    shell32_raw_file_template.path[sizeof(shell32_raw_file_template.path) - 1] = '\0';
    shell32_raw_file_template.valid = 1;
    shell32_raw_file_template.loading = 0;
    DbgPrint("[NTDLL-CACHE] shell32 raw file cache stored\n");
    return 1;

fail:
    shell32_raw_file_template.loading = 0;
    return 0;
}

static int myos_file_read_exact_at(int fd, uint32_t offset, void *buf, uint32_t size)
{
    uint32_t done = 0;

    if (!size) return 0;
    if (myos_fseek(fd, (int32_t)offset, MYOS_FSEEK_SET) < 0) return -1;
    while (done < size)
    {
        int ret = myos_fread(fd, (uint8_t *)buf + done, size - done);
        if (ret <= 0) return -1;
        done += (uint32_t)ret;
    }
    return 0;
}

static uint64_t myos_align_up64(uint64_t value, uint64_t align)
{
    if (!align) return value;
    return (value + align - 1) & ~(align - 1);
}

/* Growing one of the bookkeeping tables: the bigger table is filled and published while the old
 * one stays mapped (it is never freed).  Many readers walk these tables without the lock - with
 * myos_realloc the old block was unmapped before the new pointer was published, and a reader on
 * another CPU that had just loaded the old pointer faulted inside ntdll (Firefox on the 8-CPU
 * Surface: access violation in NtAllocateVirtualMemory's MEM_RESET loop, 2026-12-02).  The tables
 * double, so everything left behind is smaller than the live table. */
static void *myos_table_grow(const void *old, size_t old_bytes, size_t new_bytes)
{
    void *t = myos_alloc(new_bytes);
    if (!t) return NULL;
    if (old && old_bytes) memcpy(t, old, old_bytes);          /* the rest is zero: fresh memory, and it costs nothing until it is used */
    return t;
}

/* Small zeroed blocks for the records of an allocation - 3 bytes for each of its pages, and its place in the tree.  A reservation of 64 KB took
 * two pages from the kernel for them, which cost more than the reservation itself.  virtual_meta_lock is held. */
#define META_SIZES 4                            /* 64, 256, 1024, 4096 bytes; more than that comes from the kernel */
#define META_SLAB  65536
static void *meta_free[META_SIZES];
static uint8_t *meta_next;
static size_t meta_left;

static int meta_size_of(size_t bytes)
{
    int c = 0;
    while (c < META_SIZES && bytes > ((size_t)64 << (2 * c))) c++;
    return c;
}

static void *meta_take(size_t bytes)
{
    const int c = meta_size_of(bytes);
    const size_t size = (size_t)64 << (2 * c);
    void *p;

    if (c == META_SIZES) return myos_alloc(bytes);
    if ((p = meta_free[c]))
    {
        meta_free[c] = *(void **)p;
        memset(p, 0, size);
        return p;
    }
    if (meta_left < size)
    {
        uint8_t *slab = (uint8_t *)myos_alloc(META_SLAB);
        if (!slab) return NULL;
        meta_next = slab;
        meta_left = META_SLAB;
    }
    p = meta_next;
    meta_next += size;
    meta_left -= size;
    return p;
}

static void meta_give(void *p, size_t bytes)
{
    const int c = meta_size_of(bytes);

    if (!p) return;
    if (c == META_SIZES) { myos_free(p); return; }
    *(void **)p = meta_free[c];
    meta_free[c] = p;
}

static int myos_private_allocs_ensure_capacity(void)
{
    if (myos_private_allocs) return 1;

    myos_private_allocs_capacity = MYOS_INITIAL_PRIVATE_ALLOCS;
    myos_private_allocs = (myos_private_alloc_t *)myos_alloc(
        myos_private_allocs_capacity * sizeof(myos_private_alloc_t));
    if (!myos_private_allocs) {
        myos_private_allocs_capacity = 0;
        return 0;
    }
    memset(myos_private_allocs, 0,
           myos_private_allocs_capacity * sizeof(myos_private_alloc_t));
    return 1;
}

static int myos_private_allocs_reserve_slot(void)
{
    uint32_t old_capacity, new_capacity;
    myos_private_alloc_t *new_allocs;

    if (!myos_private_allocs_ensure_capacity()) return -1;

    for (uint32_t i = myos_private_allocs_free; i < myos_private_allocs_capacity; i++)
        if (!myos_private_allocs[i].used) { myos_private_allocs_free = i; return (int)i; }

    old_capacity = myos_private_allocs_capacity;
    new_capacity = old_capacity ? old_capacity * 2 : MYOS_INITIAL_PRIVATE_ALLOCS;
    new_allocs = (myos_private_alloc_t *)myos_table_grow(
        myos_private_allocs, old_capacity * sizeof(myos_private_alloc_t),
        new_capacity * sizeof(myos_private_alloc_t));
    if (!new_allocs) return -1;

    myos_private_allocs = new_allocs;
    myos_private_allocs_capacity = new_capacity;
    myos_private_allocs_free = old_capacity;
    return (int)old_capacity;
}

static void myos_private_alloc_free_slot(int slot)
{
    virtual_meta_lock_acquire();
    if (!myos_private_allocs || slot < 0 || (uint32_t)slot >= myos_private_allocs_capacity)
        goto done;

    {
        const myos_private_alloc_t gone = myos_private_allocs[slot];
        memset(&myos_private_allocs[slot], 0, sizeof(myos_private_allocs[slot]));
        if (gone.used) rt_remove(&myos_private_tree, gone.node);
        meta_give(gone.node, sizeof(rt_node_t));
        meta_give(gone.page_prot, (size_t)gone.page_count * 3);
        if ((uint32_t)slot < myos_private_allocs_free) myos_private_allocs_free = (uint32_t)slot;
    }
done:
    virtual_meta_lock_release();
}

static int myos_image_views_ensure_capacity(void)
{
    if (myos_image_views) return 1;

    myos_image_views_capacity = MYOS_INITIAL_IMAGE_VIEWS;
    myos_image_views = (myos_image_view_t *)myos_alloc(
        myos_image_views_capacity * sizeof(myos_image_view_t));
    if (!myos_image_views) {
        myos_image_views_capacity = 0;
        return 0;
    }
    memset(myos_image_views, 0, myos_image_views_capacity * sizeof(myos_image_view_t));
    return 1;
}

static int myos_image_views_reserve_slot(void)
{
    uint32_t old_capacity, new_capacity;
    myos_image_view_t *new_views;

    if (!myos_image_views_ensure_capacity()) return -1;

    for (uint32_t i = 0; i < myos_image_views_capacity; i++)
        if (!myos_image_views[i].used) return (int)i;

    old_capacity = myos_image_views_capacity;
    new_capacity = old_capacity ? old_capacity * 2 : MYOS_INITIAL_IMAGE_VIEWS;
    new_views = (myos_image_view_t *)myos_table_grow(
        myos_image_views, old_capacity * sizeof(myos_image_view_t),
        new_capacity * sizeof(myos_image_view_t));
    if (!new_views) return -1;

    myos_image_views = new_views;
    myos_image_views_capacity = new_capacity;
    return (int)old_capacity;
}

static void myos_image_view_free_slot(int slot)
{
    virtual_meta_lock_acquire();
    if (!myos_image_views || slot < 0 || (uint32_t)slot >= myos_image_views_capacity)
        goto done;

    if (myos_image_views[slot].page_prot) {
        myos_free(myos_image_views[slot].page_prot);
        myos_image_views[slot].page_prot = NULL;
    }
    memset(&myos_image_views[slot], 0, sizeof(myos_image_views[slot]));
    myos_image_views[slot].mapping_id = -1;
    myos_image_views[slot].shared_fmap_id = -1;
    myos_pe_base_cache_invalidate();
done:
    virtual_meta_lock_release();
}

static int myos_mapped_views_ensure_capacity(void)
{
    if (myos_mapped_views) return 1;

    myos_mapped_views_capacity = MYOS_INITIAL_MAPPED_VIEWS;
    myos_mapped_views = (myos_mapped_view_t *)myos_alloc(
        myos_mapped_views_capacity * sizeof(myos_mapped_view_t));
    if (!myos_mapped_views) {
        myos_mapped_views_capacity = 0;
        return 0;
    }
    memset(myos_mapped_views, 0, myos_mapped_views_capacity * sizeof(myos_mapped_view_t));
    return 1;
}

static int myos_mapped_views_reserve_slot(void)
{
    uint32_t old_capacity, new_capacity;
    myos_mapped_view_t *new_views;

    if (!myos_mapped_views_ensure_capacity()) return -1;

    for (uint32_t i = 0; i < myos_mapped_views_capacity; i++)
        if (!myos_mapped_views[i].used) return (int)i;

    old_capacity = myos_mapped_views_capacity;
    new_capacity = old_capacity ? old_capacity * 2 : MYOS_INITIAL_MAPPED_VIEWS;
    new_views = (myos_mapped_view_t *)myos_table_grow(
        myos_mapped_views, old_capacity * sizeof(myos_mapped_view_t),
        new_capacity * sizeof(myos_mapped_view_t));
    if (!new_views) return -1;

    myos_mapped_views = new_views;
    myos_mapped_views_capacity = new_capacity;
    return (int)old_capacity;
}

static void myos_mapped_view_free_slot(int slot)
{
    virtual_meta_lock_acquire();
    if (!myos_mapped_views || slot < 0 || (uint32_t)slot >= myos_mapped_views_capacity)
        goto done;

    memset(&myos_mapped_views[slot], 0, sizeof(myos_mapped_views[slot]));
    myos_mapped_views[slot].mapping_id = -1;
    myos_pe_base_cache_invalidate();
done:
    virtual_meta_lock_release();
}

static ULONG_PTR myos_get_zero_bits_limit(ULONG_PTR zero_bits)
{
    unsigned int shift;

    if (zero_bits == 0) return 0;

    if (zero_bits < 32) shift = 32 + zero_bits;
    else
    {
        shift = 63;
        if (zero_bits >> 32) { shift -= 32; zero_bits >>= 32; }
        if (zero_bits >> 16) { shift -= 16; zero_bits >>= 16; }
        if (zero_bits >> 8) { shift -= 8; zero_bits >>= 8; }
        if (zero_bits >> 4) { shift -= 4; zero_bits >>= 4; }
        if (zero_bits >> 2) { shift -= 2; zero_bits >>= 2; }
        if (zero_bits >> 1) { shift -= 1; }
    }
    return (~(uint64_t)0) >> shift;
}

static NTSTATUS myos_validate_zero_bits(ULONG_PTR zero_bits, NTSTATUS invalid_status, ULONG_PTR *limit)
{
    if (limit) *limit = 0;
    if (!zero_bits) return STATUS_SUCCESS;
    if (zero_bits > 21 && zero_bits < 32) return invalid_status;
    if (limit) *limit = myos_get_zero_bits_limit(zero_bits);
    return STATUS_SUCCESS;
}

static int myos_address_satisfies_zero_bits(uint64_t addr, ULONG_PTR zero_bits)
{
    ULONG_PTR limit = 0;
    if (myos_validate_zero_bits(zero_bits, STATUS_INVALID_PARAMETER, &limit) != STATUS_SUCCESS)
        return 0;
    if (!limit) return 1;
    return addr <= limit;
}

static uint64_t myos_zero_bits_limit_end(ULONG_PTR zero_limit)
{
    if (!zero_limit || (uint64_t)zero_limit >= MYOS_USER_END - 1)
        return 0;
    return (uint64_t)zero_limit + 1;
}

static int myos_find_private_alloc_slot(void *addr)
{
    uintptr_t target = (uintptr_t)addr;
    int result = -1;

    const rt_node_t *n;

    virtual_meta_lock_acquire();
    n = rt_overlap(&myos_private_tree, target, target + 1);
    if (n) result = (int)n->user;
    virtual_meta_lock_release();
    return result;
}

static int myos_register_private_alloc(void *base, SIZE_T size, ULONG allocation_protect,
                                       ULONG initial_protect, int commit_all,
                                       int write_watch_enabled)
{
    uint32_t pages = (uint32_t)(size >> 12);
    int slot = -1;

    if (!base || !size || pages == 0) return -1;

    virtual_meta_lock_acquire();
    myos_pe_neg_cache_drop();        /* a new allocation base: image-free windows may be stale */
    slot = myos_private_allocs_reserve_slot();
    if (slot < 0) goto done;

    myos_private_allocs[slot].page_count = pages;
    myos_private_allocs[slot].page_prot = (USHORT *)meta_take((size_t)pages * 3);
    myos_private_allocs[slot].node = (rt_node_t *)meta_take(sizeof(rt_node_t));
    if (!myos_private_allocs[slot].page_prot || !myos_private_allocs[slot].node) {
        myos_private_alloc_free_slot(slot);
        slot = -1;
        goto done;
    }

    myos_private_allocs[slot].committed = (UCHAR *)(myos_private_allocs[slot].page_prot + pages);
    myos_private_allocs[slot].base = base;
    myos_private_allocs[slot].size = size;
    myos_private_allocs[slot].allocation_protect = allocation_protect;
    myos_private_allocs[slot].write_watch_enabled = write_watch_enabled ? 1 : 0;
    myos_private_allocs[slot].node->user = (uint32_t)slot;
    rt_insert(&myos_private_tree, myos_private_allocs[slot].node, (uint64_t)(uintptr_t)base, (uint64_t)(uintptr_t)base + size);
    myos_private_allocs[slot].used = 1;
    /* Both tables are zero already: fresh pages, or cleared small ones.  Never write them here - a program that reserves
     * address space by the ten gigabytes (Chromium's pools, V8's cage) got 3 bytes of real memory per reserved page that
     * way: 110..150 MB in each of its processes, 3 GB for a browser with five tabs (AMD desktop, 2026-12-22). */
    if (commit_all)
    {
        for (uint32_t p = 0; p < pages; p++)
        {
            myos_private_allocs[slot].committed[p] = 1;
            myos_private_allocs[slot].page_prot[p] = (USHORT)(initial_protect & 0x1ff);
        }
    }
done:
    virtual_meta_lock_release();
    return slot;
}

static void myos_unregister_private_alloc(void *base)
{
    const rt_node_t *n;

    virtual_meta_lock_acquire();
    n = rt_at(&myos_private_tree, (uint64_t)(uintptr_t)base);
    if (n)
    {
        myos_private_alloc_free_slot((int)n->user);
        myos_pe_base_cache_invalidate();
    }
    virtual_meta_lock_release();
}

static int myos_private_range_pages(int slot, void *addr, SIZE_T size,
                                    uint32_t *start_page, uint32_t *page_count)
{
    uintptr_t base, target, end;
    myos_private_alloc_t *alloc;

    if (!myos_private_allocs || slot < 0 || (uint32_t)slot >= myos_private_allocs_capacity ||
        !myos_private_allocs[slot].used || !size)
        return 0;

    alloc = &myos_private_allocs[slot];
    base = (uintptr_t)alloc->base;
    target = (uintptr_t)addr;
    end = target + size;
    if (target < base || end > base + alloc->size || end < target) return 0;

    if (start_page) *start_page = (uint32_t)((target - base) >> 12);
    if (page_count) *page_count = (uint32_t)((myos_align_up64(end - base, 0x1000) >> 12) -
                                             ((target - base) >> 12));
    return 1;
}

static int myos_private_range_all_committed(int slot, void *addr, SIZE_T size)
{
    uint32_t start_page, page_count;
    myos_private_alloc_t *alloc;

    if (!myos_private_range_pages(slot, addr, size, &start_page, &page_count)) return 0;
    alloc = &myos_private_allocs[slot];

    for (uint32_t p = 0; p < page_count; p++)
        if (!alloc->committed[start_page + p]) return 0;
    return 1;
}

/* A consumed guard page (first access already faulted) is a normal page in
 * the MMU; drop PAGE_GUARD from our bookkeeping when the kernel no longer
 * reports it so VirtualQuery/VirtualProtect return the Windows answer. */
static ULONG myos_sync_guard_state(USHORT *stored, uintptr_t page)
{
    if (stored && (*stored & PAGE_GUARD)) {
        int kprot = myos_vm_page_prot((const void *)page);
        if (kprot >= 0 && !(kprot & MYOS_PROT_GUARD)) *stored = (USHORT)(*stored & ~PAGE_GUARD);
    }
    return stored ? *stored : PAGE_NOACCESS;
}

static void myos_private_update_pages(int slot, void *addr, SIZE_T size, int committed, ULONG protect)
{
    uint32_t start_page, page_count;
    myos_private_alloc_t *alloc;

    if (!myos_private_range_pages(slot, addr, size, &start_page, &page_count)) return;
    alloc = &myos_private_allocs[slot];

    for (uint32_t p = 0; p < page_count; p++)
    {
        UCHAR on = committed ? 1 : 0;
        USHORT prot = committed ? (USHORT)(protect & 0x1ff) : 0;
        /* only what changes is written: an untouched piece of the tables costs no memory */
        if (alloc->committed[start_page + p] != on) alloc->committed[start_page + p] = on;
        if (alloc->page_prot[start_page + p] != prot) alloc->page_prot[start_page + p] = prot;
    }
}

static int myos_private_write_watch_range(int slot, void *addr, SIZE_T size,
                                          uint32_t *start_page, uint32_t *page_count)
{
    if (!myos_private_allocs || slot < 0 || (uint32_t)slot >= myos_private_allocs_capacity ||
        !myos_private_allocs[slot].used || !myos_private_allocs[slot].write_watch_enabled)
        return 0;

    return myos_private_range_pages(slot, addr, size, start_page, page_count);
}

static void myos_private_reset_write_watch_pages(int slot, uint32_t start_page, uint32_t page_count)
{
    myos_private_alloc_t *alloc;

    if (!myos_private_allocs || slot < 0 || (uint32_t)slot >= myos_private_allocs_capacity ||
        !myos_private_allocs[slot].used)
        return;

    alloc = &myos_private_allocs[slot];
    for (uint32_t p = 0; p < page_count && (start_page + p) < alloc->page_count; p++)
    {
        uintptr_t page;

        if (!alloc->committed[start_page + p]) continue;
        page = (uintptr_t)alloc->base + (((uintptr_t)start_page + p) << 12);
        if (!(myos_vmm_get_page_flags((uint64_t)page) & MYOS_PTE_DIRTY)) continue;      /* (to take it back costs a message to every processor that runs the program) */
        myos_vmm_clear_dirty((uint64_t)page);
    }
}

static void myos_private_reset_write_watch_committed_range(int slot, void *addr, SIZE_T size)
{
    uint32_t start_page = 0, page_count = 0;

    if (!myos_private_write_watch_range(slot, addr, size, &start_page, &page_count)) return;
    myos_private_reset_write_watch_pages(slot, start_page, page_count);
}

/* Control Flow Guard bit: PAGE_TARGETS_INVALID with VirtualAlloc, PAGE_TARGETS_NO_UPDATE with
 * VirtualProtect (same value).  MyOS has no CFG, so like Wine it is accepted and dropped - V8
 * (Node.js, claude.exe) commits every code page with PAGE_EXECUTE_READWRITE | PAGE_TARGETS_INVALID
 * on Windows 10+ and stops with "Check failed: 1455L == error" when that fails. */
#define MYOS_PAGE_TARGETS_INVALID 0x40000000UL
#define MYOS_PAGE_ENCLAVE_NO_CHANGE 0x20000000UL        /* VirtualProtect only, with any protection (WriteProcessMemory passes both) */
static int myos_is_valid_private_protect(ULONG protect)
{
    if ((protect & MYOS_PAGE_TARGETS_INVALID) && !(protect & 0xf0)) return 0;   /* only with execute access */
    protect &= ~MYOS_PAGE_TARGETS_INVALID;
    if (protect & ~(0xffUL | PAGE_GUARD | 0x200UL | 0x400UL)) return 0;
    if ((protect & 0x700UL) && (protect & 0xff) == PAGE_NOACCESS) return 0;
    if ((protect & 0x600UL) && ((protect & PAGE_GUARD) || (protect & 0x600UL) == 0x600UL)) return 0;       /* PAGE_NOCACHE, PAGE_WRITECOMBINE: alone */
    switch (protect & 0xff)
    {
        case PAGE_NOACCESS:
        case PAGE_READONLY:
        case PAGE_READWRITE:
        case PAGE_WRITECOPY:
        case PAGE_EXECUTE:
        case PAGE_EXECUTE_READ:
        case PAGE_EXECUTE_READWRITE:
        case 0x80: /* PAGE_EXECUTE_WRITECOPY */
            return 1;
        default:
            return 0;
    }
}

/* only a view of a section or an image can be copy-on-write; asked after the range has been looked at, as on Windows */
static int myos_is_writecopy(ULONG protect)
{
    return (protect & 0xff) == PAGE_WRITECOPY || (protect & 0xff) == 0x80;      /* PAGE_EXECUTE_WRITECOPY */
}

static int myos_find_mapped_view(void *base);
static ULONG myos_vmq_protect(unsigned long long f);
static int nt_prot_to_myos(ULONG protect);

/* what a page allows now, and how many bytes from there on up to `end` allow the same; `otherwise`: for a page that is not there */
static ULONG myos_pages_protect(uintptr_t page, uintptr_t end, ULONG otherwise, SIZE_T *run)
{
    extern int ntdll_myos_current_process_id(void);
    unsigned long long q[6];
    uintptr_t at = page;
    ULONG protect = otherwise;

    if (run) *run = end - page;
    if (myos_vm_query_remote(ntdll_myos_current_process_id(), page, q) < 0 || !(q[0] & MYOS_VMQ_PRESENT)) return protect;
    protect = myos_vmq_protect(q[0]);
    if (!run) return protect;
    while ((at += q[4] ? (uintptr_t)q[4] : 0x1000) < end)
        if (myos_vm_query_remote(ntdll_myos_current_process_id(), at, q) < 0 || !(q[0] & MYOS_VMQ_PRESENT) || myos_vmq_protect(q[0]) != protect) break;
    if (at < end) *run = at - page;
    return protect;
}

static ULONG myos_mapped_view_protect(int view, uintptr_t page, SIZE_T *run)
{
    const myos_mapped_view_t *v = &myos_mapped_views[view];
    const uintptr_t end = ((uintptr_t)v->base + v->size + 0xfff) & ~(uintptr_t)0xfff;
    if (v->private_copy == 2) { if (run) *run = end - page; return v->allocation_protect; }        /* the one copy of shell32's file every view of it shares */
    return myos_pages_protect(page, end, v->allocation_protect, run);
}

/* a page of a program or a DLL; one that may be written and has not been is write-copy */
static ULONG myos_image_view_protect(int view, uintptr_t page, SIZE_T *run)
{
    const myos_image_view_t *v = &myos_image_views[view];
    const uintptr_t index = (page - (uintptr_t)v->base) >> 12;
    return myos_pages_protect(page, ((uintptr_t)v->base + v->size + 0xfff) & ~(uintptr_t)0xfff,
                              index < v->page_count ? v->page_prot[index] : PAGE_EXECUTE_READWRITE, run);
}

/* An image that was not mapped by the kernel's section code (a private copy, the program itself) is one piece of memory for reading, writing and
 * executing: its pages get the protections of their sections here (viewprot.c, imgprot.c: code and constants cannot be written on Windows). */
static void myos_image_view_apply(int view)
{
    myos_image_view_t *v = &myos_image_views[view];
    const uint8_t *img = (const uint8_t *)v->base;
    const uint32_t nt = *(const uint32_t *)(img + 0x3c);
    if (nt > 0x1000 - 0x120 || *(const uint32_t *)(img + nt + 24 + 32) < 0x1000) return;            /* sections that share pages: as they are */
    for (uint32_t p = 0, n; p < v->page_count; p += n) {
        const USHORT prot = v->page_prot[p];
        for (n = 1; p + n < v->page_count && v->page_prot[p + n] == prot; n++) { }
        if (prot != PAGE_EXECUTE_READWRITE) (void)myos_mprotect((uint8_t *)v->base + ((uintptr_t)p << 12), (SIZE_T)n << 12, (uint32_t)nt_prot_to_myos(prot));
    }
}

/* A page the header probe may read: mapped and not a guard page (a guard page is present
 * with the user bit cleared - reading it raises STATUS_GUARD_PAGE_VIOLATION; the ARM kernel
 * keeps one below every stack it makes, and FEX queries the whole address space). */
static int myos_pe_probe_readable(uintptr_t va)
{
#if defined(__aarch64__)
    uint64_t f = myos_vmm_get_page_flags(va);        /* one call: present (bit 0) and guard (bit 9) */
    return (f & 1) && !(f & (1ULL << 9));
#else
    uint64_t f;
    if (!myos_vmm_is_mapped(va)) return 0;
    f = myos_vmm_get_page_flags(va);
    if ((f & 1) && !(f & 4)) return 0;      /* there, but not for us: another program's window picture (2026-12-23) */
    return !(f & (1ULL << 9));
#endif
}

static void *myos_pe_allocation_base_from_candidate(uintptr_t candidate, uintptr_t target,
                                                    uint32_t *image_size_out)
{
    MYOS_IMAGE_DOS_HEADER *dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;
    uint32_t image_size = 0;
    uint32_t nt_offset;
    uintptr_t image_end;
    USHORT magic;

    if (!myos_pe_probe_readable(candidate)) return NULL;

    dos = (MYOS_IMAGE_DOS_HEADER *)candidate;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 0x1000)
        return NULL;

    nt_offset = (uint32_t)dos->e_lfanew;
    if (!myos_pe_probe_readable(candidate + nt_offset + sizeof(MYOS_IMAGE_NT_HEADERS_PREFIX)))
        return NULL;

    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(candidate + nt_offset);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;

    magic = *(USHORT *)(candidate + nt_offset + sizeof(*nt));
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        image_size = ((MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)(candidate + nt_offset + sizeof(*nt)))->SizeOfImage;
    else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        image_size = ((MYOS_IMAGE_OPTIONAL_HEADER32_MIN *)(candidate + nt_offset + sizeof(*nt)))->SizeOfImage;
    else
        return NULL;

    image_end = candidate + (uintptr_t)image_size;
    if (!image_size || image_end <= candidate) return NULL;
    if (target < candidate || target >= image_end) return NULL;

    myos_pe_base_cache_store(candidate, image_size);
    if (image_size_out) *image_size_out = image_size;
    return (void *)candidate;
}

/* Walk the PEB loader list (InLoadOrderModuleList) - exact and syscall-free
 * for every module ntdll loaded itself.  Raw offsets (x86_64): TEB->Peb 0x60,
 * PEB->LdrData 0x18, PEB_LDR_DATA->InLoadOrderModuleList 0x10,
 * LDR_DATA_TABLE_ENTRY: InLoadOrderLinks 0x00, DllBase 0x30, SizeOfImage 0x40. */
static void *myos_ldr_list_find(uintptr_t target, uint32_t *image_size_out)
{
    uint8_t *teb, *peb, *ldr, *head, *link;
    int guard = 0;
    teb = (uint8_t *)myos_arch_teb_self();
    if (!teb) return NULL;
    peb = *(uint8_t **)(teb + 0x60);
    if (!peb) return NULL;
    ldr = *(uint8_t **)(peb + 0x18);
    if (!ldr) return NULL;
    head = ldr + 0x10;
    for (link = *(uint8_t **)head; link && link != head && guard++ < 512; link = *(uint8_t **)link)
    {
        uintptr_t base = *(uintptr_t *)(link + 0x30);
        uint32_t size = *(uint32_t *)(link + 0x40);
        if (base && size && target >= base && target < base + size)
        {
            myos_pe_base_cache_store(base, size);
            if (image_size_out) *image_size_out = size;
            return (void *)base;
        }
    }
    return NULL;
}

static void *myos_find_pe_allocation_base(void *addr, uint32_t *image_size_out)
{
    uintptr_t target = (uintptr_t)addr;
    uintptr_t page = target & ~(uintptr_t)0xFFF;
    uintptr_t lowest;
    void *cached;

#ifndef __aarch64__
    if (page >= MYOS_KERNEL_HOLE_START && page < MYOS_KERNEL_HOLE_END) return NULL;      /* window pictures, no images (ntdll itself lies in the libraries' range) */
#endif
    if (!myos_vmm_is_mapped(page)) return NULL;

    cached = myos_pe_base_cache_lookup(target, image_size_out);
    if (cached) return cached;

    cached = myos_ldr_list_find(target, image_size_out);
    if (cached) return cached;

    for (uint32_t i = 0; i < MYOS_PE_NEG_CACHE_SIZE; i++)
        if (myos_pe_neg_valid(i) && target >= myos_pe_neg_cache[i].lo && target <= myos_pe_neg_cache[i].hi)
            return NULL;

    lowest = page;
    for (uint32_t i = 0; i < 2048 && page >= 0x1000; i++, page -= 0x1000)
    {
        void *base;
        int known = -1;
        /* A candidate inside a window already known to be image-free: an image that starts there
         * and contains this (higher) target would contain that window's own target too, and would
         * have been found when the window was recorded.  Skip the window's candidates - same
         * answer, and a run of untracked pages no longer rescans 2048 pages per VirtualQuery
         * (8-20 s for one walk over the address space under QEMU). */
        for (uint32_t k = 0; k < MYOS_PE_NEG_CACHE_SIZE; k++)
            if (myos_pe_neg_valid(k) && page >= myos_pe_neg_cache[k].lo && page <= myos_pe_neg_cache[k].hi)
            { known = (int)k; break; }
        if (known >= 0)
        {
            uintptr_t lo = myos_pe_neg_cache[known].lo & ~(uintptr_t)0xFFF;
            uint32_t skip = (uint32_t)((page - lo) >> 12);     /* the candidates lo .. page */
            lowest = lo;
            if (lo < 0x1000 || i + skip + 1 >= 2048) break;
            i += skip;
            page = lo;                                         /* the loop step goes on below lo */
            continue;
        }
#if defined(__aarch64__)
        /* Every image this ntdll maps starts on a 64 KB boundary and is found through its
         * records before this scan; what is left are the few DLLs the kernel loads itself,
         * at any page.  Page by page only near the address, 64 KB steps beyond: the x86
         * emulator asks about every region of the address space, and 2 x 2048 system calls
         * per question took minutes once a program had many DLLs. */
        if (i >= 32 && (page & 0xFFFF)) continue;
#endif
        base = myos_pe_allocation_base_from_candidate(page, target, image_size_out);
        if (base) return base;
        lowest = page;
    }
    {
        uint32_t slot = myos_pe_neg_cache_next++ % MYOS_PE_NEG_CACHE_SIZE;
        /* any image containing an address in [lowest, target] would have been
         * found by the scan, so the whole window is image-free until the next
         * map/unmap bumps the generation */
        myos_pe_neg_cache[slot].lo = lowest;
        myos_pe_neg_cache[slot].hi = (target & ~(uintptr_t)0xFFF) + 0xFFF;
        myos_pe_neg_cache[slot].generation = myos_pe_base_cache_generation;
        myos_pe_neg_cache[slot].ngen = myos_pe_neg_generation;
    }
    return NULL;
}

static int myos_register_image_view(void *base, uint32_t size, int mapping_id)
{
    int slot = -1;
    uint32_t pages;

    virtual_meta_lock_acquire();
    myos_pe_neg_cache_drop();        /* a new image */
    slot = myos_image_views_reserve_slot();
    if (slot < 0) goto done;

    pages = (size + 0xFFF) >> 12;
    myos_image_views[slot].page_prot = (USHORT *)myos_alloc((pages ? pages : 1) * sizeof(USHORT));
    if (!myos_image_views[slot].page_prot) {
        myos_image_view_free_slot(slot);
        slot = -1;
        goto done;
    }

    myos_image_views[slot].used = 1;
    myos_image_views[slot].base = base;
    myos_image_views[slot].size = size;
    myos_image_views[slot].mapping_id = mapping_id;
    {
        myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
        if (sm && sm->used && sm->path[0])
        {
            strncpy(myos_image_views[slot].path, sm->path,
                    sizeof(myos_image_views[slot].path) - 1);
            myos_image_views[slot].path[sizeof(myos_image_views[slot].path) - 1] = '\0';
        }
        else
            myos_image_views[slot].path[0] = '\0';
    }
    myos_image_views[slot].exception_registered = 0;
    myos_image_views[slot].shared_fmap_id = -1;
    myos_image_views[slot].page_count = pages;
    for (uint32_t p = 0; p < pages; p++) myos_image_views[slot].page_prot[p] = PAGE_EXECUTE_READWRITE;
#ifdef MYOS_ARM64EC
    /* x86-64 process on ARM: the ARM64EC code of the module goes into the process's code bitmap
     * (signal_arm64ec.c) - ntdll and the emulator tell native code from x86-64 code by it */
    if (pages && myos_vmm_is_mapped((uint64_t)(uintptr_t)base)) {
        extern void myos_ec_image_mapped(void *module, size_t size, int mapped);
        myos_ec_image_mapped(base, size, 1);
    }
#endif
    /* The protection a program is told (VirtualQuery, the old value of
     * VirtualProtect) follows the section table, as on Windows: headers and
     * read-only data PAGE_READONLY, code PAGE_EXECUTE_READ, data
     * PAGE_READWRITE.  Every page of a DLL used to read as
     * PAGE_EXECUTE_READWRITE; Chromium's renderer CHECKs that its protected
     * data section is read-only before it opens it for a write.  The pages
     * themselves: kernel/kimg.c, or myos_image_view_apply. */
    if (pages && myos_vmm_is_mapped((uint64_t)(uintptr_t)base))
    {
        uint8_t *img = (uint8_t *)base;
        MYOS_IMAGE_DOS_HEADER *dos = (MYOS_IMAGE_DOS_HEADER *)img;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 0x1000 - 0x120)
        {
            MYOS_IMAGE_NT_HEADERS_PREFIX *nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(img + dos->e_lfanew);
            USHORT magic = *(USHORT *)((uint8_t *)nt + sizeof(*nt));
            unsigned nsec = nt->FileHeader.NumberOfSections;
            MYOS_IMAGE_SECTION_HEADER *sec = (MYOS_IMAGE_SECTION_HEADER *)((uint8_t *)nt + sizeof(*nt) + nt->FileHeader.SizeOfOptionalHeader);
            if (nt->Signature == IMAGE_NT_SIGNATURE && (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC || magic == 0x10b) &&
                nsec && nsec <= 96 && (uint8_t *)(sec + nsec) <= img + 0x1000)
            {
                for (uint32_t p = 0; p < pages; p++) myos_image_views[slot].page_prot[p] = PAGE_READONLY;
                for (unsigned i = 0; i < nsec; i++)
                {
                    uint32_t vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
                    uint32_t first = sec[i].VirtualAddress >> 12, last = (sec[i].VirtualAddress + vsize + 0xFFF) >> 12;
                    USHORT prot = (sec[i].Characteristics & 0x20000000) ?
                                      ((sec[i].Characteristics & 0x80000000) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ) :
                                      ((sec[i].Characteristics & 0x80000000) ? PAGE_READWRITE : PAGE_READONLY);
                    for (uint32_t p = first; p < last && p < pages; p++) myos_image_views[slot].page_prot[p] = prot;
                }
            }
        }
    }
    myos_pe_base_cache_store((uintptr_t)base, size);
done:
    virtual_meta_lock_release();
    return slot;
}

static void myos_register_image_exception_info(void *base, uint32_t image_size)
{
    MYOS_IMAGE_DOS_HEADER *dos = (MYOS_IMAGE_DOS_HEADER *)base;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;
    ULONG exc_rva = 0, exc_size = 0;
    int image_view;

    if (!base || image_size < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0)
        return;
    if ((uint32_t)dos->e_lfanew + sizeof(*nt) + sizeof(USHORT) > image_size)
        return;

    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)((uint8_t *)base + (uint32_t)dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    if (*(USHORT *)((uint8_t *)nt + sizeof(*nt)) == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt =
            (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)((uint8_t *)nt + sizeof(*nt));
        if (nt->FileHeader.SizeOfOptionalHeader < sizeof(*opt)) return;
        if (opt->NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) return;
        exc_rva = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress;
        exc_size = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size;
    }
    else if (*(USHORT *)((uint8_t *)nt + sizeof(*nt)) == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        MYOS_IMAGE_OPTIONAL_HEADER32_MIN *opt =
            (MYOS_IMAGE_OPTIONAL_HEADER32_MIN *)((uint8_t *)nt + sizeof(*nt));
        if (nt->FileHeader.SizeOfOptionalHeader < sizeof(*opt)) return;
        if (opt->NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) return;
        exc_rva = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].VirtualAddress;
        exc_size = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION].Size;
    }
    else return;

    if (!exc_rva || !exc_size) return;
    if (exc_rva >= image_size || exc_size > image_size - exc_rva) return;

    myos_register_exception_info((uint64_t)(uintptr_t)base, image_size,
                                 (uint8_t *)base + exc_rva, exc_size / sizeof(uint32_t[3]));
    virtual_meta_lock_acquire();
    image_view = myos_find_image_view(base);
    if (image_view >= 0) myos_image_views[image_view].exception_registered = 1;
    virtual_meta_lock_release();
}

static int myos_find_image_view(void *base)
{
    uintptr_t addr = (uintptr_t)base;
    int result = -1;

    virtual_meta_lock_acquire();
    if (!myos_image_views) goto done;

    for (uint32_t i = 0; i < myos_image_views_capacity; i++)
    {
        uintptr_t view_start, view_end;

        if (!myos_image_views[i].used) continue;
        view_start = (uintptr_t)myos_image_views[i].base;
        view_end = view_start + myos_image_views[i].size;
        if (view_end <= view_start) continue;
        if (addr >= view_start && addr < view_end)
        {
            result = (int)i;
            break;
        }
    }
done:
    virtual_meta_lock_release();
    return result;
}

/* The main EXE is mapped by the kernel loader, not through a section, so it had no image
 * view: NtProtectVirtualMemory reported PAGE_NOACCESS as the old protection of its pages
 * and NtQueryVirtualMemory did not know them.  Wine's loader protects the IAT page
 * read-write for the import fixups and then restores the "old" protection - with
 * PAGE_NOACCESS the second import DLL's fixup faulted (Notepad++ / SumatraPDF,
 * 2026-11-09).  Register the main image as a view on first use, with the protection of
 * each page taken from its section (headers read-only). */
static int main_image_view_done;
static void myos_ensure_main_image_view(void)
{
    uint8_t *teb, *peb, *base;
    MYOS_IMAGE_DOS_HEADER *dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;
    MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt;
    uint32_t image_size, pages;
    int slot;

    if (main_image_view_done) return;
    teb = (uint8_t *)NtCurrentTeb();
    if (!teb) return;
    peb = *(uint8_t **)(teb + 0x60);                        /* TEB.Peb */
    if (!peb || !(base = *(uint8_t **)(peb + 0x10))) return; /* PEB.ImageBaseAddress */
    dos = (MYOS_IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 0x1000) return;
    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    /* PE32 (a 32-bit program under WoW64) as well: SizeOfImage and the section table sit
     * at the same places.  Without a view the old protection of its pages read as "no
     * access" and the 32-bit loader, which restores it after writing the import table,
     * left a writable .idata read-only (Delphi / Inno Setup programs write there). */
    { USHORT magic_ = *(USHORT *)((uint8_t *)nt + sizeof(*nt));
      if (magic_ != IMAGE_NT_OPTIONAL_HDR64_MAGIC && magic_ != 0x10b) return; }
    opt = (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)((uint8_t *)nt + sizeof(*nt));
    image_size = opt->SizeOfImage;
    if (!image_size) return;
    if (!__sync_bool_compare_and_swap(&main_image_view_done, 0, 1)) return;
    /* already there (a section view of the same range)? */
    if (myos_find_image_view_range(base, 0x1000, NULL, NULL) >= 0) return;
    slot = myos_register_image_view(base, image_size, -1);
    if (slot < 0) return;
    pages = (image_size + 0xFFF) >> 12;
    virtual_meta_lock_acquire();
    if (myos_image_views[slot].used && myos_image_views[slot].base == base)
    {
        MYOS_IMAGE_SECTION_HEADER *sec = (MYOS_IMAGE_SECTION_HEADER *)((uint8_t *)opt + nt->FileHeader.SizeOfOptionalHeader);
        for (uint32_t p = 0; p < pages; p++) myos_image_views[slot].page_prot[p] = PAGE_READONLY;
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            uint32_t vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
            uint32_t first = sec[i].VirtualAddress >> 12, last = (sec[i].VirtualAddress + vsize + 0xFFF) >> 12;
            USHORT prot = (sec[i].Characteristics & 0x20000000) ?
                              ((sec[i].Characteristics & 0x80000000) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ) :
                              ((sec[i].Characteristics & 0x80000000) ? PAGE_READWRITE : PAGE_READONLY);
            for (uint32_t p = first; p < last && p < pages; p++) myos_image_views[slot].page_prot[p] = prot;
        }
        strncpy(myos_image_views[slot].path, "(main image)", sizeof(myos_image_views[slot].path) - 1);
        if (myos_image_view_protect(slot, (uintptr_t)myos_image_views[slot].base, NULL) != PAGE_READONLY) myos_image_view_apply(slot);     /* else the kernel has mapped it so */
    }
    virtual_meta_lock_release();
}

/* The DLL copies the kernel loader maps itself (ntdll, FREETYPE in wine mode) have no
 * image view either: NtProtectVirtualMemory reported PAGE_NOACCESS as their old
 * protection, and Firefox's function interceptor, which restores the old protection after
 * writing its trampolines into ntdll, left LdrLoadDll in its `jmp $-2` guard state - the
 * launcher spun there (2026-11-09).  When a protection call touches such a module, the
 * Ldr module list names it and it is registered like the main image, section protections
 * taken from its headers. */
static int myos_register_module_view_from_headers(uint8_t *base, const char *tag)
{
    MYOS_IMAGE_DOS_HEADER *dos = (MYOS_IMAGE_DOS_HEADER *)base;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;
    MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt;
    uint32_t image_size, pages;
    int slot;

    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 0x1000) return -1;
    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return -1;
    { USHORT magic_ = *(USHORT *)((uint8_t *)nt + sizeof(*nt));
      if (magic_ != IMAGE_NT_OPTIONAL_HDR64_MAGIC && magic_ != 0x10b) return -1; }
    opt = (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)((uint8_t *)nt + sizeof(*nt));
    image_size = opt->SizeOfImage;
    if (!image_size) return -1;
    slot = myos_register_image_view(base, image_size, -1);
    if (slot < 0) return -1;
    pages = (image_size + 0xFFF) >> 12;
    virtual_meta_lock_acquire();
    if (myos_image_views[slot].used && myos_image_views[slot].base == base)
    {
        MYOS_IMAGE_SECTION_HEADER *sec = (MYOS_IMAGE_SECTION_HEADER *)((uint8_t *)opt + nt->FileHeader.SizeOfOptionalHeader);
        for (uint32_t p = 0; p < pages; p++) myos_image_views[slot].page_prot[p] = PAGE_READONLY;
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++)
        {
            uint32_t vsize = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
            uint32_t first = sec[i].VirtualAddress >> 12, last = (sec[i].VirtualAddress + vsize + 0xFFF) >> 12;
            USHORT prot = (sec[i].Characteristics & 0x20000000) ?
                              ((sec[i].Characteristics & 0x80000000) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ) :
                              ((sec[i].Characteristics & 0x80000000) ? PAGE_READWRITE : PAGE_READONLY);
            for (uint32_t p = first; p < last && p < pages; p++) myos_image_views[slot].page_prot[p] = prot;
        }
        strncpy(myos_image_views[slot].path, tag, sizeof(myos_image_views[slot].path) - 1);
    }
    virtual_meta_lock_release();
    return 0;
}

extern NTSTATUS __stdcall LdrFindEntryForAddress(const void *addr, void **pmod);
/* Firefox's function interceptor (and other hooking code) rewrites the prologues of
 * ntdll functions after making their pages writable.  Our ntdll is not built with
 * hot-patchable prologues, and the kernel maps it itself, so until 2026-11-09 the
 * VirtualProtect simply failed and the interceptor backed off.  Now that protection
 * changes on kernel-mapped images work, writable code pages of this ntdll are refused
 * explicitly (STATUS_INVALID_PAGE_PROTECTION, which the callers handle); data pages and
 * every other module are unaffected. */
#ifndef PAGE_EXECUTE_WRITECOPY
#define PAGE_EXECUTE_WRITECOPY 0x80
#endif
static int myos_is_own_ntdll_code(void *base, SIZE_T size)
{
    static void *ntdll_base, *ntdll_end;
    if (!ntdll_base)
    {
        void *mod = NULL;
        if (LdrFindEntryForAddress( (const void *)myos_is_own_ntdll_code, &mod ) == STATUS_SUCCESS && mod)
        {
            uint8_t *b = *(uint8_t **)((uint8_t *)mod + 0x30);          /* DllBase */
            ULONG sz = *(ULONG *)((uint8_t *)mod + 0x40);                /* SizeOfImage */
            if (b && sz) { ntdll_end = b + sz; ntdll_base = b; }
        }
        if (!ntdll_base) return 0;
    }
    if ((uint8_t *)base < (uint8_t *)ntdll_base || (uint8_t *)base + size > (uint8_t *)ntdll_end) return 0;
    {
        uint32_t page_index = 0, page_count = 0;
        int view;
        myos_ensure_module_view_for( base );
        view = myos_find_image_view_range( base, (uint32_t)size, &page_index, &page_count );
        if (view < 0) return 1;                                          /* unknown layout: refuse */
        for (uint32_t p = page_index; p < page_index + page_count && p < myos_image_views[view].page_count; p++)
        {
            USHORT cur = myos_image_views[view].page_prot[p];
            if (cur == PAGE_EXECUTE_READ || cur == PAGE_EXECUTE || cur == PAGE_EXECUTE_READWRITE || cur == PAGE_EXECUTE_WRITECOPY)
                return 1;
        }
    }
    return 0;
}

static void myos_ensure_module_view_for(void *addr)
{
    void *mod = NULL, *dll_base;
    if (LdrFindEntryForAddress(addr, &mod) != STATUS_SUCCESS || !mod) return;
    dll_base = *(void **)((uint8_t *)mod + 0x30);           /* LDR_DATA_TABLE_ENTRY.DllBase */
    if (!dll_base) return;
    if (myos_find_image_view_range(dll_base, 0x1000, NULL, NULL) >= 0) return;
    myos_register_module_view_from_headers((uint8_t *)dll_base, "(kernel-mapped module)");
}

static int myos_find_image_view_range(void *base, uint32_t size, uint32_t *page_index, uint32_t *page_count)
{
    uintptr_t start = (uintptr_t)base;
    uintptr_t end = start + size;
    int result = -1;

    if (!main_image_view_done) myos_ensure_main_image_view();
    virtual_meta_lock_acquire();
    if (!myos_image_views) goto done;

    for (uint32_t i = 0; i < myos_image_views_capacity; i++)
    {
        if (!myos_image_views[i].used) continue;
        uintptr_t view_start = (uintptr_t)myos_image_views[i].base;
        uintptr_t view_end = view_start + myos_image_views[i].size;
        if (start >= view_start && end <= view_end)
        {
            if (page_index) *page_index = (uint32_t)((start - view_start) >> 12);
            if (page_count) *page_count = (size + 0xFFF) >> 12;
            result = (int)i;
            break;
        }
    }
done:
    virtual_meta_lock_release();
    return result;
}

static int myos_register_mapped_view(void *base, uint64_t size, int mapping_id,
                                     ULONG allocation_protect, int private_copy)
{
    int slot = -1;

    virtual_meta_lock_acquire();
    myos_pe_neg_cache_drop();        /* a new view (it may hold an image's bytes) */
    slot = myos_mapped_views_reserve_slot();
    if (slot < 0) goto done;

    myos_mapped_views[slot].used = 1;
    myos_mapped_views[slot].base = base;
    myos_mapped_views[slot].size = size;
    myos_mapped_views[slot].mapping_id = mapping_id;
    {
        myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
        if (sm && sm->used && sm->path[0])
        {
            strncpy(myos_mapped_views[slot].path, sm->path,
                    sizeof(myos_mapped_views[slot].path) - 1);
            myos_mapped_views[slot].path[sizeof(myos_mapped_views[slot].path) - 1] = '\0';
        }
        else
            myos_mapped_views[slot].path[0] = '\0';
    }
    myos_mapped_views[slot].allocation_protect = allocation_protect;
    myos_mapped_views[slot].private_copy = private_copy;
done:
    virtual_meta_lock_release();
    return slot;
}

static NTSTATUS myos_map_cached_shell32_raw_file(int mapping_id, uint32_t offset,
                                                 uint32_t size, void *requested_base,
                                                 int prot, ULONG allocation_protect,
                                                 PVOID *BaseAddress, PSIZE_T ViewSize)
{
    const char *path;
    uint32_t raw_size;
    myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);

    if (!sm || !sm->used)
        return STATUS_NOT_SUPPORTED;
    path = sm->path;
    raw_size = sm->size;
    if (!path[0] || !myos_is_shell32_system_path(path))
        return STATUS_NOT_SUPPORTED;
    if (!myos_section_meta_is_current(mapping_id))   /* the id belongs to another section now */
        return STATUS_NOT_SUPPORTED;
    if (!raw_size || offset > raw_size || size > raw_size - offset)
        return STATUS_NOT_SUPPORTED;
    if (offset != 0 || size != raw_size || requested_base)
        return STATUS_NOT_SUPPORTED;
    if (!myos_ensure_shell32_raw_file_cache(path, raw_size))
        return STATUS_NOT_SUPPORTED;

    (void)prot;
    if (myos_register_mapped_view(shell32_raw_file_template.data, raw_size,
                                  mapping_id, allocation_protect, 2) < 0)
        return STATUS_NO_MEMORY;

    if (shell32_raw_file_shared_hit_logs++ == 0)
        DbgPrint("[NTDLL-CACHE] shell32 raw file cache shared hit\n");
    *BaseAddress = shell32_raw_file_template.data;
    *ViewSize = size;
    return STATUS_SUCCESS;
}

static int myos_find_mapped_view(void *base)
{
    uintptr_t addr = (uintptr_t)base;
    int result = -1;

    virtual_meta_lock_acquire();
    if (!myos_mapped_views) goto done;

    for (uint32_t i = 0; i < myos_mapped_views_capacity; i++)
    {
        uintptr_t view_start, view_end;

        if (!myos_mapped_views[i].used) continue;
        view_start = (uintptr_t)myos_mapped_views[i].base;
        view_end = view_start + myos_mapped_views[i].size;
        if (view_end <= view_start) continue;
        if (addr >= view_start && addr < view_end)
        {
            result = (int)i;
            break;
        }
    }
done:
    virtual_meta_lock_release();
    return result;
}

static int myos_find_mapped_view_range(void *base, uint32_t size)
{
    uintptr_t start = (uintptr_t)base;
    uintptr_t end = start + size;
    int result = -1;

    virtual_meta_lock_acquire();
    if (!myos_mapped_views) goto done;

    for (uint32_t i = 0; i < myos_mapped_views_capacity; i++)
    {
        uintptr_t view_start, view_end;

        if (!myos_mapped_views[i].used) continue;
        view_start = (uintptr_t)myos_mapped_views[i].base;
        /* a view covers whole pages: its last page counts although the section ends inside it
         * (callers pass page-rounded ranges) */
        view_end = (view_start + myos_mapped_views[i].size + 0xfff) & ~(uintptr_t)0xfff;
        if (start >= view_start && end <= view_end)
        {
            result = (int)i;
            break;
        }
    }
done:
    virtual_meta_lock_release();
    return result;
}

/* ---- Shared copy-on-write DLL images ---------------------------------------
 * Every process used to read each DLL into private memory (xul.dll alone is 165 MB; a second
 * firefox.exe cost ~250 MB before running any code, and youtube.com ran a 2 GB machine out of memory).
 * The laid-out image of a DLL now lives in the kernel's shared image of the file
 * (myos_image_map_shared, kernel/kimg.c): the kernel fills it from the file - with this process's
 * right to read the file checked - relocated for the address the first process got, and maps it here
 * copy-on-write: pages stay shared until a process writes to them (relocations, IAT, .data), then that
 * page is copied.  Until 2026-11-23 ntdll filled a named mapping "simg:<size>:<path>" itself, in user
 * mode, and every process could open that mapping and write into it - code that SYSTEM services and
 * other accounts ran.  The kernel no longer lets user processes create or open "simg:" / "kimg:"
 * names.  Any failure falls back to the private copy in myos_map_sec_image_view_from_file. */
#define MYOS_SHIMG_KERNEL (-2)   /* myos_image_views[].shared_fmap_id: a kernel shared view (no reference held) */

static int myos_shimg_disabled;   /* MYOS_SHARED_IMAGES=0 */

static NTSTATUS myos_map_sec_image_view_shared(int mapping_id, PVOID *BaseAddress, PSIZE_T ViewSize)
{
    myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
    const char *path = sm ? sm->path : "";
    void *requested_base = BaseAddress ? *BaseAddress : NULL;
    myos_image_map_t r;
    uint8_t *image;
    int rc, slot;

    {
        static int env_checked;
        if (!env_checked)
        {
            const char *e = myos_getenv("MYOS_SHARED_IMAGES");
            if (e && e[0] == '0') myos_shimg_disabled = 1;
            env_checked = 1;
        }
    }
    if (myos_shimg_disabled || !sm || !path[0] || !sm->size) return STATUS_NOT_SUPPORTED;
    memset(&r, 0, sizeof(r));
    rc = myos_image_map_shared(path, (uint64_t)(uintptr_t)requested_base, 0, &r);
    if (rc == -2) return STATUS_CONFLICTING_ADDRESSES;
    if (rc != 0 || !r.base || !r.image_size) return STATUS_NOT_SUPPORTED;
    image = (uint8_t *)(uintptr_t)r.base;
    /* the view must start with the image's PE header (a Firefox child once got a shared kernel32 whose
     * first page was zero and crashed in load_dll on RtlImageNtHeader() == NULL): else a private copy */
    {
        const uint16_t *mz = (const uint16_t *)image;
        uint32_t lfanew = *(const uint32_t *)(image + 0x3c);
        if (*mz != 0x5A4D || lfanew < 0x40 || lfanew > 0x1000 - 4 ||
            *(const uint32_t *)(image + lfanew) != 0x00004550)
        {
            char _b[220];
            snprintf(_b, sizeof(_b), "[NTDLL-SHIMG] shared image '%s' at %p has no PE header "
                     "(first qwords %016llx %016llx) - private copy\n", path, image,
                     (unsigned long long)*(const uint64_t *)image, (unsigned long long)*(const uint64_t *)(image + 8));
            myos_print(_b);
            myos_unmap_view_of_file(r.base);
            return STATUS_NOT_SUPPORTED;
        }
    }

    slot = myos_register_image_view(image, r.image_size, mapping_id);
    if (slot < 0) { myos_unmap_view_of_file(r.base); return STATUS_NO_MEMORY; }
    virtual_meta_lock_acquire();
    if (myos_image_views && (uint32_t)slot < myos_image_views_capacity && myos_image_views[slot].base == image)
        myos_image_views[slot].shared_fmap_id = MYOS_SHIMG_KERNEL;
    virtual_meta_lock_release();
    myos_register_image_exception_info(image, r.image_size);
    if (!(r.flags & MYOS_IMAGE_PROTECTED)) myos_image_view_apply(slot);
#if 1 /* [IMG-MAP] module-map trace */
    {
        char _imb[200];
        snprintf(_imb, sizeof(_imb),
                 "[IMG-MAP] base=%p size=0x%x id=%d shared=k %s path='%s'\n",
                 image, (unsigned)r.image_size, mapping_id,
                 (r.flags & MYOS_IMAGE_FILLED) ? "filled" : (r.flags & MYOS_IMAGE_AT_RELOC) ? "reused@pref" : "reused",
                 path);
        myos_print(_imb);
    }
#endif
    *BaseAddress = image;
    *ViewSize = r.image_size;
    return STATUS_SUCCESS;
}

static NTSTATUS myos_map_sec_image_view_from_file(int mapping_id, PVOID *BaseAddress, PSIZE_T ViewSize)
{
    MYOS_IMAGE_SECTION_HEADER sections[MYOS_FAST_IMAGE_MAX_SECTIONS];
    MYOS_IMAGE_DOS_HEADER dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX nt;
    uint32_t raw_size, image_size = 0, headers_size = 0, mapped_image_size;
    uint32_t opt_offset, opt_size, section_offset, section_count, min_headers_size;
    uint8_t *image = NULL;
    USHORT magic;
    void *requested_base;
    uint32_t mmap_flags = 0;
    NTSTATUS status = STATUS_INVALID_IMAGE_FORMAT;
    int fd;

    myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
    if (!sm || !sm->path[0]) return STATUS_NOT_SUPPORTED;
    raw_size = sm->size;
    {
        NTSTATUS shared = myos_map_sec_image_view_shared(mapping_id, BaseAddress, ViewSize);
        if (shared != STATUS_NOT_SUPPORTED) return shared;
    }
    {
        NTSTATUS cached = myos_map_cached_shell32_image(sm->path,
                                                        raw_size, mapping_id,
                                                        BaseAddress, ViewSize);
        if (cached != STATUS_NOT_SUPPORTED) return cached;
    }

    fd = myos_fopen(sm->path, 0);
    if (fd < 0) return STATUS_NOT_SUPPORTED;

    if (raw_size < sizeof(dos)) goto done;
    if (myos_file_read_exact_at(fd, 0, &dos, sizeof(dos)) < 0) goto done;
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) goto done;
    if ((uint32_t)dos.e_lfanew > raw_size - sizeof(nt)) goto done;

    if (myos_file_read_exact_at(fd, (uint32_t)dos.e_lfanew, &nt, sizeof(nt)) < 0) goto done;
    if (nt.Signature != IMAGE_NT_SIGNATURE) goto done;

    section_count = nt.FileHeader.NumberOfSections;
    opt_size = nt.FileHeader.SizeOfOptionalHeader;
    if (!section_count || section_count > MYOS_FAST_IMAGE_MAX_SECTIONS)
    {
        status = STATUS_NOT_SUPPORTED;
        goto done;
    }

    opt_offset = (uint32_t)dos.e_lfanew + sizeof(nt);
    if (opt_size < sizeof(magic) || opt_offset > raw_size || opt_size > raw_size - opt_offset) goto done;
    if (myos_file_read_exact_at(fd, opt_offset, &magic, sizeof(magic)) < 0) goto done;

    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        MYOS_IMAGE_OPTIONAL_HEADER64_MIN opt;
        if (opt_size < sizeof(opt)) goto done;
        if (myos_file_read_exact_at(fd, opt_offset, &opt, sizeof(opt)) < 0) goto done;
        image_size = opt.SizeOfImage;
        headers_size = opt.SizeOfHeaders;
    }
    else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        MYOS_IMAGE_OPTIONAL_HEADER32_MIN opt;
        if (opt_size < sizeof(opt)) goto done;
        if (myos_file_read_exact_at(fd, opt_offset, &opt, sizeof(opt)) < 0) goto done;
        image_size = opt.SizeOfImage;
        headers_size = opt.SizeOfHeaders;
    }
    else goto done;

    section_offset = opt_offset + opt_size;
    if (section_count > (0xffffffffu - section_offset) / sizeof(MYOS_IMAGE_SECTION_HEADER)) goto done;
    min_headers_size = section_offset + section_count * sizeof(MYOS_IMAGE_SECTION_HEADER);
    if (min_headers_size > raw_size) goto done;
    if (myos_file_read_exact_at(fd, section_offset, sections,
                                section_count * sizeof(MYOS_IMAGE_SECTION_HEADER)) < 0)
        goto done;
    if (headers_size < min_headers_size) headers_size = min_headers_size;

    int sections_skipped = 0;
    mapped_image_size = headers_size;
    for (uint32_t i = 0; i < section_count; i++)
    {
        uint32_t va, span, end;

        if (!myos_pe_section_is_runtime(&sections[i])) { sections_skipped = 1; continue; }
        va = sections[i].VirtualAddress;
        span = sections[i].Misc.VirtualSize ? sections[i].Misc.VirtualSize : sections[i].SizeOfRawData;
        if (!va || !span) continue;
        if (va > 0xffffffffu - span || va + span > 0xffffffffu - 0xfff) goto done;
        end = myos_align_up(va + span, 0x1000);
        if (end > mapped_image_size) mapped_image_size = end;
    }

    if (!image_size) image_size = myos_align_up(raw_size, 0x1000);
    if (image_size > 0xffffffffu - 0xfff) goto done;
    image_size = myos_align_up(image_size, 0x1000);
    /* only an image with sections that are not mapped (debug data) gets smaller: a size that is
     * no longer a multiple of the section alignment is a bad image for the .NET runtime */
    if (sections_skipped && mapped_image_size && mapped_image_size < image_size) image_size = mapped_image_size;

    requested_base = BaseAddress ? *BaseAddress : NULL;
    if (requested_base) mmap_flags |= MYOS_MAP_FIXED;
    image = (uint8_t *)myos_mmap(requested_base, image_size,
                                 MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC,
                                 mmap_flags);
    if (!image)
    {
        status = requested_base ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
        goto done;
    }

    if (headers_size > raw_size) headers_size = raw_size;
    if (headers_size > image_size) headers_size = image_size;
    if (myos_file_read_exact_at(fd, 0, image, headers_size) < 0) goto fail_unmap;
    /* The mapping only covers the runtime sections (Wine DLLs carry huge
     * .debug_* sections).  Publish that size in the mapped header too:
     * Wine's loader takes LDR SizeOfImage from it, and a larger value made
     * modules overlap in its address tree (RtlPcToFileHeader on a mozglue
     * address returned kernelbase, which broke Firefox's GetNtLoaderAPI). */
    if (opt_offset + 60 <= headers_size)
        *(uint32_t *)(image + opt_offset + 56) = image_size;   /* OptionalHeader.SizeOfImage */

    for (uint32_t i = 0; i < section_count; i++)
    {
        uint32_t va = sections[i].VirtualAddress;
        uint32_t raw_off = sections[i].PointerToRawData;
        uint32_t copy = sections[i].SizeOfRawData;

        if (!myos_pe_section_is_runtime(&sections[i])) continue;
        if (!va || va >= image_size || !copy) continue;
        if (raw_off >= raw_size) continue;
        if (copy > raw_size - raw_off) copy = raw_size - raw_off;
        if (copy > image_size - va) copy = image_size - va;
        if (myos_file_read_exact_at(fd, raw_off, image + va, copy) < 0) goto fail_unmap;
    }

    {
        const int view = myos_register_image_view(image, image_size, mapping_id);
        if (view < 0)
        {
            status = STATUS_NO_MEMORY;
            goto fail_unmap;
        }
        myos_register_image_exception_info(image, image_size);
        myos_maybe_cache_shell32_image(sm->path, raw_size,
                                       image, image_size);
        myos_image_view_apply(view);
    }
#if 1 /* [IMG-MAP] module-map trace — ENABLED for recursion diagnosis */
    {
        myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
        char _imb[160];
        snprintf(_imb, sizeof(_imb),
                 "[IMG-MAP] base=%p size=0x%x id=%d path='%s'\n",
                 image, (unsigned)image_size, mapping_id,
                 sm ? sm->path : "");
        myos_print(_imb);
    }
#endif
    *BaseAddress = image;
    *ViewSize = image_size;
    status = STATUS_SUCCESS;
    goto done;

fail_unmap:
    myos_munmap(image, image_size);
done:
    myos_fclose(fd);
    return status;
}

static NTSTATUS myos_map_sec_image_view(int mapping_id, PVOID *BaseAddress, PSIZE_T ViewSize)
{
    uint32_t raw_size, image_size = 0, headers_size = 0, mapped_image_size;
    uint64_t raw_view_addr;
    uint8_t *raw, *image;
    MYOS_IMAGE_DOS_HEADER *dos;
    MYOS_IMAGE_NT_HEADERS_PREFIX *nt;
    MYOS_IMAGE_SECTION_HEADER *sec;
    USHORT magic;
    uint32_t opt_size;
    uint32_t section_count;
    uint32_t min_headers_size;
    void *requested_base;
    uint32_t mmap_flags = 0;
    NTSTATUS fast_status;

    myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
    if (!sm) return STATUS_INVALID_HANDLE;
    fast_status = myos_map_sec_image_view_from_file(mapping_id, BaseAddress, ViewSize);
    if (fast_status != STATUS_NOT_SUPPORTED) return fast_status;

    raw_size = sm->size;
    raw_view_addr = myos_map_view_of_file(mapping_id, 0, raw_size);
    if (!raw_view_addr) return STATUS_NO_MEMORY;

    raw = (uint8_t *)(uintptr_t)raw_view_addr;
    dos = (MYOS_IMAGE_DOS_HEADER *)raw;
    if (raw_size < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        (uint32_t)dos->e_lfanew + sizeof(*nt) + sizeof(USHORT) > raw_size)
    {
        myos_unmap_view_of_file(raw_view_addr);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    nt = (MYOS_IMAGE_NT_HEADERS_PREFIX *)(raw + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
    {
        myos_unmap_view_of_file(raw_view_addr);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    section_count = nt->FileHeader.NumberOfSections;
    opt_size = nt->FileHeader.SizeOfOptionalHeader;
    if ((uint32_t)dos->e_lfanew + sizeof(*nt) + opt_size > raw_size)
    {
        myos_unmap_view_of_file(raw_view_addr);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    magic = *(USHORT *)(raw + dos->e_lfanew + sizeof(*nt));
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
    {
        MYOS_IMAGE_OPTIONAL_HEADER64_MIN *opt = (MYOS_IMAGE_OPTIONAL_HEADER64_MIN *)(raw + dos->e_lfanew + sizeof(*nt));
        image_size = opt->SizeOfImage;
        headers_size = opt->SizeOfHeaders;
    }
    else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
    {
        MYOS_IMAGE_OPTIONAL_HEADER32_MIN *opt = (MYOS_IMAGE_OPTIONAL_HEADER32_MIN *)(raw + dos->e_lfanew + sizeof(*nt));
        image_size = opt->SizeOfImage;
        headers_size = opt->SizeOfHeaders;
    }
    else
    {
        myos_unmap_view_of_file(raw_view_addr);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    min_headers_size = (uint32_t)dos->e_lfanew + sizeof(*nt) + opt_size +
                       section_count * sizeof(MYOS_IMAGE_SECTION_HEADER);
    if (headers_size < min_headers_size) headers_size = min_headers_size;

    sec = (MYOS_IMAGE_SECTION_HEADER *)(raw + dos->e_lfanew + sizeof(*nt) + opt_size);
    int sections_skipped = 0;
    mapped_image_size = headers_size;
    for (uint32_t i = 0; i < section_count; i++)
    {
        uint32_t va, span, end;

        if (!myos_pe_section_is_runtime(&sec[i])) { sections_skipped = 1; continue; }
        va = sec[i].VirtualAddress;
        span = sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData;
        if (!va || !span) continue;
        if (va > 0xffffffffu - span || va + span > 0xffffffffu - 0xfff)
        {
            myos_unmap_view_of_file(raw_view_addr);
            return STATUS_INVALID_IMAGE_FORMAT;
        }
        end = myos_align_up(va + span, 0x1000);
        if (end > mapped_image_size) mapped_image_size = end;
    }

    if (!image_size) image_size = myos_align_up(raw_size, 0x1000);
    image_size = myos_align_up(image_size, 0x1000);
    /* only an image with sections that are not mapped (debug data) gets smaller: a size that is
     * no longer a multiple of the section alignment is a bad image for the .NET runtime */
    if (sections_skipped && mapped_image_size && mapped_image_size < image_size) image_size = mapped_image_size;
    requested_base = BaseAddress ? *BaseAddress : NULL;
    if (requested_base) mmap_flags |= MYOS_MAP_FIXED;
    image = (uint8_t *)myos_mmap(requested_base, image_size,
                                 MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC,
                                 mmap_flags);
    if (!image)
    {
        myos_unmap_view_of_file(raw_view_addr);
        return requested_base ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
    }

    if (headers_size > raw_size) headers_size = raw_size;
    memcpy(image, raw, headers_size);
    {   /* see the file-read variant: keep header SizeOfImage == mapped size */
        uint32_t opt_off = (uint32_t)dos->e_lfanew + (uint32_t)sizeof(*nt);
        if (opt_off + 60 <= headers_size)
            *(uint32_t *)(image + opt_off + 56) = image_size;
    }

    for (uint32_t i = 0; i < section_count; i++)
    {
        uint32_t va = sec[i].VirtualAddress;
        uint32_t raw_off = sec[i].PointerToRawData;
        uint32_t copy = sec[i].SizeOfRawData;
        if (!myos_pe_section_is_runtime(&sec[i])) continue;
        if (!va || va >= image_size || !copy) continue;
        if (raw_off >= raw_size) continue;
        if (copy > raw_size - raw_off) copy = raw_size - raw_off;
        if (copy > image_size - va) copy = image_size - va;
        memcpy(image + va, raw + raw_off, copy);
    }
    myos_icache_sync((uint64_t)(uintptr_t)image, image_size);   /* private image copy: sync I-cache */

    myos_unmap_view_of_file(raw_view_addr);
    {
        const int view = myos_register_image_view(image, image_size, mapping_id);
        if (view < 0)
        {
            myos_munmap(image, image_size);
            return STATUS_NO_MEMORY;
        }
        myos_register_image_exception_info(image, image_size);
        myos_image_view_apply(view);
    }
#if 1 /* [IMG-MAP] module-map trace — ENABLED for recursion diagnosis */
    {
        myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
        char _imb[160];
        snprintf(_imb, sizeof(_imb),
                 "[IMG-MAP] base=%p size=0x%x id=%d path='%s'\n",
                 image, (unsigned)image_size, mapping_id,
                 sm ? sm->path : "");
        myos_print(_imb);
    }
#endif
    *BaseAddress = image;
    *ViewSize = image_size;
    return STATUS_SUCCESS;
}

static HANDLE myos_section_to_nt_handle(int handle)
{
    if (handle < 0) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_section(handle, 0);
}

/* The handle NtCreateSection / NtOpenSection return, with the creator's OBJ_INHERIT recorded
 * (CreateFileMapping with an inheritable SECURITY_ATTRIBUTES): NtCreateUserProcess hands such
 * sections to children.  Only SetHandleInformation set the flag before - busybox ash's pipeline
 * stages ("sh --fs HANDLE": the shell's data in an inherited section the parent closes right
 * after the start) mapped a section that was already gone and crashed. */
static HANDLE myos_section_handle_out(int handle, const OBJECT_ATTRIBUTES *attr)
{
    extern int ntdll_section_handle_set_inherit(HANDLE h, int inherit);
    HANDLE nt = myos_section_to_nt_handle(handle);
    if (handle >= 0) ntdll_section_handle_set_inherit(nt, attr && (attr->Attributes & OBJ_INHERIT));
    return nt;
}

/* Section handles: 0x40000 + (mapping id << 3) (full access) and + 4, a read-only alias produced
 * by DuplicateHandle without write access (ntdll_myos_handles.h).  Chromium checks a received
 * shared-memory handle's GrantedAccess against the expected mode ("PlatformHandle is not safe to
 * map"), so the access must be visible per handle value. */
static int nt_handle_to_myos_section(HANDLE handle)
{
    return myos_nth_section_id(handle);
}

int ntdll_section_handle_is_readonly(HANDLE handle)
{
    return myos_nth_section_readonly(handle);
}

int ntdll_get_section_handle_path(HANDLE handle, char *out, size_t out_len)
{
    int mapping_id = nt_handle_to_myos_section(handle);
    myos_section_meta_t *sm;

    if (!out || !out_len)
        return -1;
    sm = myos_sec_meta_get(mapping_id);
    if (!sm || !sm->used || !sm->path[0])
        return -1;

    strncpy(out, sm->path, out_len - 1);
    out[out_len - 1] = '\0';
    return 0;
}

static int nt_handle_to_myos_fd(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NT_FILE_HANDLE_BASE, MYOS_NTH_FILE_FDS);   /* tag bits ignored */
}

static int myos_is_current_process_handle(HANDLE handle)
{
    intptr_t value = (intptr_t)handle;
    return !handle || value == -1 || handle == INVALID_HANDLE_VALUE;
}

static int myos_virtual_user_range_mapped(const void *ptr, size_t size)
{
    uintptr_t start, end, page, last_page;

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

static ULONG myos_prot_to_nt(uint32_t prot)
{
    if ((prot & (MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC)) ==
        (MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC))
        return PAGE_EXECUTE_READWRITE;
    if ((prot & (MYOS_PROT_READ | MYOS_PROT_EXEC)) == (MYOS_PROT_READ | MYOS_PROT_EXEC))
        return PAGE_EXECUTE_READ;
    if ((prot & MYOS_PROT_EXEC) && !(prot & (MYOS_PROT_READ | MYOS_PROT_WRITE)))
        return PAGE_EXECUTE;
    if (prot & MYOS_PROT_WRITE)
        return PAGE_READWRITE;
    if (prot & MYOS_PROT_READ)
        return PAGE_READONLY;
    return PAGE_NOACCESS;
}

static int myos_unicode_to_ascii_path(PUNICODE_STRING us, char *out, int out_len)
{
    int i, wlen;
    if (!us || !us->Buffer || !out || out_len <= 0) return -1;
    wlen = us->Length / 2;
    if (wlen >= out_len) wlen = out_len - 1;
    for (i = 0; i < wlen; i++)
    {
        WCHAR ch = us->Buffer[i];
        out[i] = (ch >= 32 && ch < 127) ? (char)ch : '?';
    }
    out[wlen] = 0;
    return 0;
}

static int myos_normalize_section_name(PUNICODE_STRING us, char *out, int out_len)
{
    static const char named_prefix[] = "BaseNamedObjects\\";
    char raw[260];
    const char *name = raw;
    int i, len;

    if (myos_unicode_to_ascii_path(us, raw, sizeof(raw)) < 0) return -1;

    for (i = 0; raw[i]; i++)
    {
        int match = 1;
        for (len = 0; named_prefix[len]; len++)
        {
            if (raw[i + len] != named_prefix[len]) { match = 0; break; }
        }
        if (match) {
            name = raw + i + len;
            break;
        }
    }

    while (*name == '\\') name++;
    for (len = 0; name[len] && len < out_len - 1; len++) out[len] = name[len];
    out[len] = 0;
    return len > 0 ? 0 : -1;
}

static uint64_t myos_get_fd_size(int fd)
{
    if (fd < 0) return 0;
    uint64_t sz64 = 0;
    if (myos_fsize64(fd, &sz64) == 0) return sz64;

    int old_pos = myos_ftell(fd);
    if (old_pos < 0) old_pos = 0;
    if (myos_fseek(fd, 0, MYOS_FSEEK_END) < 0) return 0;

    int end_pos = myos_ftell(fd);
    if (end_pos < 0) {
        myos_fseek(fd, old_pos, MYOS_FSEEK_SET);
        return 0;
    }

    myos_fseek(fd, old_pos, MYOS_FSEEK_SET);
    return (uint64_t)(uint32_t)end_pos;
}

/* .NET assemblies: the CLR header (data directory 14) decides how the loader treats an image.
 * Like wineserver's get_image_params: LoaderFlags != 0 = there is a CLR header; ImageFlags bit 1
 * (ComPlusILOnly) = IL only, bit 0 (ComPlusNativeReady) = an IL-only PE32 file that may run in a
 * 64-bit process, bit 5 = prefers 32 bit.  Without these the loader took an IL-only PE32
 * library of a .NET (Core) program for an ordinary DLL of the process's machine: it read its
 * 32-bit header as a 64-bit one, resolved "imports" from garbage and called the entry stub
 * (x86 `jmp [abs]`) as x86-64 code. */
static void myos_fill_section_clr_info(int fd, uint32_t nt_off, SECTION_IMAGE_INFORMATION *info)
{
    uint8_t fh[24], opt[2], dd[8], sec[40];
    uint32_t opt_off = nt_off + 24, dir_off, rva, size, i, nsec, sec_off;
    struct { uint32_t cb; uint16_t major, minor; uint32_t meta_rva, meta_size, flags; } cor;

    if (myos_fseek(fd, (int)nt_off, MYOS_FSEEK_SET) < 0 || myos_fread(fd, fh, 24) != 24) return;
    nsec = fh[6] | (fh[7] << 8);
    sec_off = opt_off + (fh[20] | (fh[21] << 8));
    if (myos_fseek(fd, (int)opt_off, MYOS_FSEEK_SET) < 0 || myos_fread(fd, opt, 2) != 2) return;
    if (opt[0] == 0x0b && opt[1] == 0x01) dir_off = opt_off + 96;          /* PE32 */
    else if (opt[0] == 0x0b && opt[1] == 0x02) dir_off = opt_off + 112;    /* PE32+ */
    else return;
    if (dir_off + 15 * 8 > sec_off) return;
    if (myos_fseek(fd, (int)(dir_off + 14 * 8), MYOS_FSEEK_SET) < 0 || myos_fread(fd, dd, 8) != 8) return;
    rva = dd[0] | (dd[1] << 8) | (dd[2] << 16) | ((uint32_t)dd[3] << 24);
    size = dd[4] | (dd[5] << 8) | (dd[6] << 16) | ((uint32_t)dd[7] << 24);
    if (!rva || size < sizeof(cor)) return;
    for (i = 0; i < nsec && i < 96; i++) {
        uint32_t va, vsize, raw, rawsize;
        if (myos_fseek(fd, (int)(sec_off + i * 40), MYOS_FSEEK_SET) < 0 || myos_fread(fd, sec, 40) != 40) return;
        vsize = sec[8] | (sec[9] << 8) | (sec[10] << 16) | ((uint32_t)sec[11] << 24);
        va = sec[12] | (sec[13] << 8) | (sec[14] << 16) | ((uint32_t)sec[15] << 24);
        rawsize = sec[16] | (sec[17] << 8) | (sec[18] << 16) | ((uint32_t)sec[19] << 24);
        raw = sec[20] | (sec[21] << 8) | (sec[22] << 16) | ((uint32_t)sec[23] << 24);
        if (rva < va || rva - va >= (vsize > rawsize ? vsize : rawsize)) continue;
        if (myos_fseek(fd, (int)(raw + (rva - va)), MYOS_FSEEK_SET) < 0 ||
            myos_fread(fd, (uint8_t *)&cor, sizeof(cor)) != (int)sizeof(cor)) return;
        info->LoaderFlags = 1;
        if (cor.flags & 0x1) {                                   /* COMIMAGE_FLAGS_ILONLY */
            info->ImageFlags |= 0x02;                            /* ComPlusILOnly */
            if (opt[1] == 0x01 && (cor.major > 2 || (cor.major == 2 && cor.minor >= 5)) &&
                !(cor.flags & 0x2))                              /* not COMIMAGE_FLAGS_32BITREQUIRED */
                info->ImageFlags |= 0x01;                        /* ComPlusNativeReady */
            if (cor.flags & 0x20000) info->ImageFlags |= 0x20;   /* ComPlusPrefer32bit */
        }
        return;
    }
}

static void myos_fill_section_image_info(int fd, uint32_t file_size, SECTION_IMAGE_INFORMATION *info)
{
    if (!info) return;
    memset(info, 0, sizeof(*info));
    info->ImageFileSize = file_size;

    if (fd < 0 || file_size < sizeof(MYOS_IMAGE_DOS_HEADER)) return;

    int old_pos = myos_ftell(fd);
    if (old_pos < 0) old_pos = 0;

    MYOS_IMAGE_DOS_HEADER dos;
    if (myos_fseek(fd, 0, MYOS_FSEEK_SET) < 0 ||
        myos_fread(fd, (uint8_t *)&dos, sizeof(dos)) != (int)sizeof(dos) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < 0)
    {
        myos_fseek(fd, old_pos, MYOS_FSEEK_SET);
        return;
    }

    MYOS_IMAGE_NT_HEADERS_PREFIX nt;
    if (myos_fseek(fd, dos.e_lfanew, MYOS_FSEEK_SET) < 0 ||
        myos_fread(fd, (uint8_t *)&nt, sizeof(nt)) != (int)sizeof(nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE)
    {
        myos_fseek(fd, old_pos, MYOS_FSEEK_SET);
        return;
    }

    info->Machine = nt.FileHeader.Machine;
    info->ImageCharacteristics = nt.FileHeader.Characteristics;
    info->ImageContainsCode = 1;

    if (myos_fseek(fd, dos.e_lfanew + sizeof(nt), MYOS_FSEEK_SET) >= 0) {
        USHORT magic = 0;
        if (myos_fread(fd, (uint8_t *)&magic, sizeof(magic)) == (int)sizeof(magic) &&
            myos_fseek(fd, dos.e_lfanew + sizeof(nt), MYOS_FSEEK_SET) >= 0)
        {
            if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
                MYOS_IMAGE_OPTIONAL_HEADER64_MIN opt64;
                if (myos_fread(fd, (uint8_t *)&opt64, sizeof(opt64)) == (int)sizeof(opt64)) {
                    info->TransferAddress = (PVOID)(uintptr_t)opt64.AddressOfEntryPoint;
                    info->MaximumStackSize = (SIZE_T)opt64.SizeOfStackReserve;
                    info->CommittedStackSize = (SIZE_T)opt64.SizeOfStackCommit;
                    info->SubSystemType = opt64.Subsystem;
                    info->MinorSubsystemVersion = opt64.MinorSubsystemVersion;
                    info->MajorSubsystemVersion = opt64.MajorSubsystemVersion;
                    info->MajorOperatingSystemVersion = opt64.MajorOperatingSystemVersion;
                    info->MinorOperatingSystemVersion = opt64.MinorOperatingSystemVersion;
                    info->DllCharacteristics = opt64.DllCharacteristics;
                    info->CheckSum = opt64.CheckSum;
                    if (!opt64.SizeOfCode) info->ImageContainsCode = 0;
                }
            } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
                MYOS_IMAGE_OPTIONAL_HEADER32_MIN opt32;
                if (myos_fread(fd, (uint8_t *)&opt32, sizeof(opt32)) == (int)sizeof(opt32)) {
                    info->TransferAddress = (PVOID)(uintptr_t)opt32.AddressOfEntryPoint;
                    info->MaximumStackSize = (SIZE_T)opt32.SizeOfStackReserve;
                    info->CommittedStackSize = (SIZE_T)opt32.SizeOfStackCommit;
                    info->SubSystemType = opt32.Subsystem;
                    info->MinorSubsystemVersion = opt32.MinorSubsystemVersion;
                    info->MajorSubsystemVersion = opt32.MajorSubsystemVersion;
                    info->MajorOperatingSystemVersion = opt32.MajorOperatingSystemVersion;
                    info->MinorOperatingSystemVersion = opt32.MinorOperatingSystemVersion;
                    info->DllCharacteristics = opt32.DllCharacteristics;
                    info->CheckSum = opt32.CheckSum;
                    if (!opt32.SizeOfCode) info->ImageContainsCode = 0;
                }
            }
        }
    }

    myos_fill_section_clr_info(fd, (uint32_t)dos.e_lfanew, info);
    myos_fseek(fd, old_pos, MYOS_FSEEK_SET);
}

static int myos_query_private_allocation(void *addr, void **alloc_base, SIZE_T *alloc_size,
                                         ULONG *protect, ULONG *state, SIZE_T *region_size,
                                         ULONG *allocation_protect)
{
    int slot = myos_find_private_alloc_slot(addr);
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)0xFFF;
    uintptr_t scan = page;
    uint32_t prot = 0; uint64_t size = 0;

    if (slot >= 0)
    {
        myos_private_alloc_t *alloc = &myos_private_allocs[slot];
        uintptr_t base = (uintptr_t)alloc->base;
        uint32_t page_index = (uint32_t)((page - base) >> 12);
        int committed = alloc->committed[page_index] != 0;
        ULONG page_protect = committed ? myos_sync_guard_state(&alloc->page_prot[page_index], page) : 0;      /* reserved: none */
        uint32_t run_end = page_index + 1;

        while (run_end < alloc->page_count)
        {
            if ((alloc->committed[run_end] != 0) != committed) break;
            if (committed && myos_sync_guard_state(&alloc->page_prot[run_end], base + ((uintptr_t)run_end << 12)) != page_protect) break;
            run_end++;
        }

        if (alloc_base) *alloc_base = alloc->base;
        if (alloc_size) *alloc_size = alloc->size;
        if (protect) *protect = page_protect;
        if (state) *state = committed ? MEM_COMMIT : MEM_RESERVE;
        if (region_size) *region_size = ((uintptr_t)run_end << 12) - (page - base);
        if (allocation_protect) *allocation_protect = alloc->allocation_protect;
        return 1;
    }

    if (!myos_vmm_is_mapped(page)) return 0;
    if (myos_mquery((void *)page, &prot, &size) == 0
#ifndef MYOS_ARM64EC
        && !(prot & CHILD_VM_REGION_MASK)
#endif
    ) {
        uintptr_t end = scan + (uintptr_t)size;

        if (alloc_base) *alloc_base = (void *)scan;
        if (alloc_size) *alloc_size = size;
        if (protect) *protect = myos_prot_to_nt(prot);
        if (state) *state = MEM_COMMIT;
        if (region_size) *region_size = end > page ? end - page : 0x1000;
        if (allocation_protect) *allocation_protect = myos_prot_to_nt(prot);
        return 1;
    }

    return 0;
}

static SIZE_T myos_private_allocation_commit_size(int slot)
{
    SIZE_T size = 0;
    myos_private_alloc_t *alloc;

    if (!myos_private_allocs || slot < 0 || (uint32_t)slot >= myos_private_allocs_capacity ||
        !myos_private_allocs[slot].used)
        return 0;

    alloc = &myos_private_allocs[slot];
    for (uint32_t i = 0; i < alloc->page_count; i++)
        if (alloc->committed[i]) size += 0x1000;
    return size;
}

static int myos_query_current_page_protect(void *addr, ULONG *protect)
{
    uint32_t prot = 0; uint64_t size = 0;
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)0xFFF;
    uint32_t page_index = 0, page_count = 0;
    int image_view;

    if (!protect) return 0;

    image_view = myos_find_image_view_range((void *)page, 1, &page_index, &page_count);
    if (image_view >= 0 && page_index < myos_image_views[image_view].page_count)
    {
        *protect = myos_image_view_protect(image_view, page, NULL);
        return 1;
    }

    if (myos_mquery((void *)page, &prot, &size) == 0)
    {
        *protect = myos_prot_to_nt(prot);
        return 1;
    }

    *protect = PAGE_NOACCESS;
    return 0;
}

static const char *myos_get_section_path_for_mapping(int mapping_id)
{
    myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
    if (!sm || !sm->used || !sm->path[0]) return NULL;
    return sm->path;
}

static const char *myos_get_address_section_path(void *addr)
{
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)0xFFF;
    uint32_t page_index = 0, page_count = 0;
    int image_view, mapped_view;

    image_view = myos_find_image_view_range((void *)page, 1, &page_index, &page_count);
    if (image_view >= 0)
    {
        if (myos_image_views[image_view].path[0]) return myos_image_views[image_view].path;
        return myos_get_section_path_for_mapping(myos_image_views[image_view].mapping_id);
    }

    mapped_view = myos_find_mapped_view_range((void *)page, 1);
    if (mapped_view >= 0)
    {
        if (myos_mapped_views[mapped_view].path[0]) return myos_mapped_views[mapped_view].path;
        return myos_get_section_path_for_mapping(myos_mapped_views[mapped_view].mapping_id);
    }

    return NULL;
}

static int myos_path_char_equal_ci(char a, char b)
{
    if (a == '/') a = '\\';
    if (b == '/') b = '\\';
    if (a >= 'A' && a <= 'Z') a = (char)(a + ('a' - 'A'));
    if (b >= 'A' && b <= 'Z') b = (char)(b + ('a' - 'A'));
    return a == b;
}

static int myos_path_equal_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b)
    {
        if (!myos_path_char_equal_ci(*a, *b)) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

int ntdll_myos_mapped_files_same(PVOID addr1, PVOID addr2)
{
    uintptr_t page1 = (uintptr_t)addr1 & ~(uintptr_t)0xFFF;
    uintptr_t page2 = (uintptr_t)addr2 & ~(uintptr_t)0xFFF;
    uint32_t page_index = 0, page_count = 0;
    int image1, image2, mapped1, mapped2;
    int mapping1 = -1, mapping2 = -1;
    const char *path1 = NULL, *path2 = NULL;

    image1 = myos_find_image_view_range((void *)page1, 1, &page_index, &page_count);
    if (image1 >= 0)
    {
        mapping1 = myos_image_views[image1].mapping_id;
        path1 = myos_image_views[image1].path[0] ? myos_image_views[image1].path : NULL;
    }
    else
    {
        mapped1 = myos_find_mapped_view_range((void *)page1, 1);
        if (mapped1 >= 0)
        {
            mapping1 = myos_mapped_views[mapped1].mapping_id;
            path1 = myos_mapped_views[mapped1].path[0] ? myos_mapped_views[mapped1].path : NULL;
        }
    }

    image2 = myos_find_image_view_range((void *)page2, 1, &page_index, &page_count);
    if (image2 >= 0)
    {
        mapping2 = myos_image_views[image2].mapping_id;
        path2 = myos_image_views[image2].path[0] ? myos_image_views[image2].path : NULL;
    }
    else
    {
        mapped2 = myos_find_mapped_view_range((void *)page2, 1);
        if (mapped2 >= 0)
        {
            mapping2 = myos_mapped_views[mapped2].mapping_id;
            path2 = myos_mapped_views[mapped2].path[0] ? myos_mapped_views[mapped2].path : NULL;
        }
    }

    if (path1 && path2) return myos_path_equal_ci(path1, path2) ? 1 : 0;
    /* a section number alone proves nothing: the loader closes a section once it is mapped, and the next
     * one gets the number (gdiplus.dll was "the same file" as HLINK.DLL).  Different numbers of live
     * sections do not either.  The caller compares the images' headers. */
    (void)mapping1; (void)mapping2;
    return -1;
}

static void myos_fill_region_information(MEMORY_REGION_INFORMATION *info, SIZE_T len,
                                         void *allocation_base, ULONG allocation_protect,
                                         SIZE_T region_size, SIZE_T commit_size)
{
    SIZE_T clear = (len < sizeof(*info)) ? len : sizeof(*info);

    if (clear) memset(info, 0, clear);

    info->AllocationBase = allocation_base;
    info->AllocationProtect = allocation_protect;
    info->RegionType = 0;
    info->RegionSize = region_size;

    if (len >= FIELD_OFFSET(MEMORY_REGION_INFORMATION, PartitionId))
        info->CommitSize = commit_size;
    if (len >= FIELD_OFFSET(MEMORY_REGION_INFORMATION, NodePreference))
        info->PartitionId = 0;
    if (len >= sizeof(*info))
        info->NodePreference = 0;
}

static NTSTATUS myos_query_region_information(HANDLE process_handle, void *base_address,
                                              MEMORY_REGION_INFORMATION *info,
                                              SIZE_T len, SIZE_T *res_len)
{
    uintptr_t page;
    int mapped_view, image_view, slot;
    void *alloc_base = NULL;
    SIZE_T alloc_size = 0, commit_size = 0;
    ULONG alloc_protect = PAGE_NOACCESS;
    ULONG protect = PAGE_NOACCESS;
    ULONG state = MEM_FREE;
    ULONG region_protect = PAGE_NOACCESS;
    SIZE_T region_size = 0;
    uint32_t page_index = 0, page_count = 0, image_size = 0;

    if (len < FIELD_OFFSET(MEMORY_REGION_INFORMATION, CommitSize))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (!info) return STATUS_ACCESS_VIOLATION;
    if (!myos_is_current_process_handle(process_handle))
        return STATUS_INVALID_HANDLE;

    page = (uintptr_t)base_address & ~(uintptr_t)0xFFF;
    mapped_view = myos_find_mapped_view_range((void *)page, 1);
    if (mapped_view >= 0)
    {
        if (!myos_query_current_page_protect((void *)page, &region_protect))
            region_protect = myos_mapped_views[mapped_view].allocation_protect;
        myos_fill_region_information(info, len, myos_mapped_views[mapped_view].base,
                                     myos_mapped_views[mapped_view].allocation_protect,
                                     myos_mapped_views[mapped_view].size,
                                     myos_mapped_views[mapped_view].size);
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    image_view = myos_find_image_view_range((void *)page, 1, &page_index, &page_count);
    if (image_view >= 0)
    {
        myos_fill_region_information(info, len, myos_image_views[image_view].base,
                                     0x80 /* PAGE_EXECUTE_WRITECOPY */, myos_image_views[image_view].size,
                                     myos_image_views[image_view].size);
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    if (myos_query_private_allocation((void *)page, &alloc_base, &alloc_size, &protect, &state,
                                      &region_size, &alloc_protect))
    {
        slot = myos_find_private_alloc_slot((void *)page);
        commit_size = (slot >= 0) ? myos_private_allocation_commit_size(slot)
                                  : (state == MEM_COMMIT ? alloc_size : 0);
        myos_fill_region_information(info, len, alloc_base, alloc_protect, alloc_size, commit_size);
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    alloc_base = myos_find_pe_allocation_base((void *)page, &image_size);
    if (alloc_base)
    {
        myos_fill_region_information(info, len, alloc_base, PAGE_EXECUTE_READWRITE,
                                     image_size, image_size);
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    if (!myos_vmm_is_mapped(page)) return STATUS_INVALID_ADDRESS;
    if (!myos_query_private_allocation((void *)page, &alloc_base, &alloc_size, &protect, &state,
                                       &region_size, &alloc_protect))
        return STATUS_INVALID_ADDRESS;

    myos_fill_region_information(info, len, alloc_base, alloc_protect, alloc_size,
                                 state == MEM_COMMIT ? alloc_size : 0);
    if (res_len) *res_len = sizeof(*info);
    return STATUS_SUCCESS;
}

static NTSTATUS myos_query_image_information(HANDLE process_handle, void *base_address,
                                             MEMORY_IMAGE_INFORMATION *info,
                                             SIZE_T len, SIZE_T *res_len)
{
    uintptr_t page;
    uint32_t page_index = 0, page_count = 0, image_size = 0;
    int image_view, mapped_view, private_slot;
    void *image_base;

    if (len < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!info) return STATUS_ACCESS_VIOLATION;
    if (!myos_is_current_process_handle(process_handle))
        return STATUS_INVALID_HANDLE;

    memset(info, 0, sizeof(*info));
    page = (uintptr_t)base_address & ~(uintptr_t)0xFFF;

    image_view = myos_find_image_view_range((void *)page, 1, &page_index, &page_count);
    if (image_view >= 0)
    {
        int mapping_id = myos_image_views[image_view].mapping_id;

        info->ImageBase = myos_image_views[image_view].base;
        info->SizeOfImage = myos_image_views[image_view].size;
        {
            myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
            if (sm && sm->used && sm->size < myos_image_views[image_view].size)
                info->ImagePartialMap = 1;
        }
        info->ImageSigningLevel = 12;
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    mapped_view = myos_find_mapped_view_range((void *)page, 1);
    if (mapped_view >= 0)
    {
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    private_slot = myos_find_private_alloc_slot((void *)page);
    if (private_slot >= 0)
    {
        image_base = myos_pe_allocation_base_from_candidate(
            (uintptr_t)myos_private_allocs[private_slot].base, page, &image_size);
        if (image_base)
        {
            info->ImageBase = image_base;
            info->SizeOfImage = image_size;
            info->ImageSigningLevel = 12;
        }
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    image_base = myos_find_pe_allocation_base((void *)page, &image_size);
    if (image_base)
    {
        info->ImageBase = image_base;
        info->SizeOfImage = image_size;
        info->ImageSigningLevel = 12;
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    if (myos_vmm_is_mapped(page))
    {
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    if (myos_query_private_allocation((void *)page, NULL, NULL, NULL, NULL, NULL, NULL))
    {
        if (res_len) *res_len = sizeof(*info);
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_ADDRESS;
}

static NTSTATUS myos_query_mapped_filename_information(HANDLE process_handle, void *base_address,
                                                       MEMORY_SECTION_NAME *info,
                                                       SIZE_T len, SIZE_T *res_len)
{
    const char *path;
    SIZE_T chars, total;

    if (!info) return STATUS_ACCESS_VIOLATION;
    if (!myos_is_current_process_handle(process_handle))
        return STATUS_INVALID_HANDLE;

    path = myos_get_address_section_path(base_address);
    if (!path) return STATUS_INVALID_ADDRESS;

    chars = strlen(path);
    total = sizeof(*info) + chars * sizeof(WCHAR) + sizeof(WCHAR);
    if (res_len) *res_len = total;
    if (len < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
    if (len < total) return STATUS_BUFFER_OVERFLOW;

    info->SectionFileName.Buffer = (WCHAR *)(info + 1);
    info->SectionFileName.Length = (USHORT)(chars * sizeof(WCHAR));
    info->SectionFileName.MaximumLength = (USHORT)(info->SectionFileName.Length + sizeof(WCHAR));
    for (SIZE_T i = 0; i < chars; i++)
    {
        char ch = path[i];
        if (ch == '/') ch = '\\';
        info->SectionFileName.Buffer[i] = (WCHAR)(unsigned char)ch;
    }
    info->SectionFileName.Buffer[chars] = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS myos_query_working_set_ex_information(HANDLE process_handle,
                                                      MEMORY_WORKING_SET_EX_INFORMATION *info,
                                                      SIZE_T len, SIZE_T *res_len)
{
    SIZE_T count, i;

    if (len < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
    if (!info) return STATUS_ACCESS_VIOLATION;
    if (!myos_is_current_process_handle(process_handle))
        return STATUS_INVALID_INFO_CLASS;

    count = len / sizeof(*info);
    for (i = 0; i < count; i++)
    {
        uintptr_t page = (uintptr_t)info[i].VirtualAddress & ~(uintptr_t)0xFFF;
        uint32_t page_index = 0, page_count = 0;
        ULONG protect = PAGE_NOACCESS;
        ULONG state = MEM_FREE;
        int image_view, mapped_view;

        info[i].VirtualAttributes.Flags = 0;
        image_view = myos_find_image_view_range((void *)page, 1, &page_index, &page_count);
        if (image_view >= 0)
        {
            protect = (page_index < myos_image_views[image_view].page_count)
                    ? myos_image_view_protect(image_view, page, NULL)
                    : PAGE_NOACCESS;
            info[i].VirtualAttributes.Shared = 1;
            info[i].VirtualAttributes.Valid = (protect != PAGE_NOACCESS);
            if (info[i].VirtualAttributes.Valid)
            {
                info[i].VirtualAttributes.Win32Protection = protect;
                info[i].VirtualAttributes.ShareCount = 1;
            }
            continue;
        }

        mapped_view = myos_find_mapped_view_range((void *)page, 1);
        if (mapped_view >= 0)
        {
            if (!myos_query_current_page_protect((void *)page, &protect))
                protect = myos_mapped_views[mapped_view].allocation_protect;
            info[i].VirtualAttributes.Shared = 1;
            info[i].VirtualAttributes.Valid = myos_vmm_is_mapped(page) && protect != PAGE_NOACCESS;
            if (info[i].VirtualAttributes.Valid)
            {
                info[i].VirtualAttributes.Win32Protection = protect;
                info[i].VirtualAttributes.ShareCount = 1;
            }
            continue;
        }

        if (myos_query_private_allocation((void *)page, NULL, NULL, &protect, &state, NULL, NULL))
        {
            info[i].VirtualAttributes.Valid = (state == MEM_COMMIT && protect != PAGE_NOACCESS);
            if (info[i].VirtualAttributes.Valid)
                info[i].VirtualAttributes.Win32Protection = protect;
            continue;
        }

        if (myos_query_current_page_protect((void *)page, &protect) && protect != PAGE_NOACCESS)
        {
            info[i].VirtualAttributes.Valid = 1;
            info[i].VirtualAttributes.Win32Protection = protect;
        }
    }

    if (res_len) *res_len = len;
    return STATUS_SUCCESS;
}

NTSTATUS myos_query_section_info(HANDLE handle, ULONG cls, PVOID buf, ULONG len, ULONG *rlen)
{
    int mapping_id = nt_handle_to_myos_section(handle);
    myos_section_meta_t *sm;
    if (!myos_section_meta_is_current(mapping_id))
        myos_update_section_meta_from_mapping(mapping_id, 0);
    sm = myos_sec_meta_get(mapping_id);
    if (!sm || !sm->used) {
        char line[128];
        _snprintf(line, sizeof(line), "[NTDLL-SECTION] NtQuerySection failed handle=%p id=%d used=%d\n",
                  handle, mapping_id, sm ? sm->used : -1);
        myos_print(line);
        return STATUS_INVALID_HANDLE;
    }

    if (cls == 0) {
        SECTION_BASIC_INFORMATION *info;
        if (len < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!buf) return STATUS_ACCESS_VIOLATION;
        info = (SECTION_BASIC_INFORMATION *)buf;
        memset(info, 0, sizeof(*info));
        info->Attributes = sm->attributes;
        info->Size.QuadPart = sm->size;
        if (rlen) *rlen = sizeof(*info);
        return STATUS_SUCCESS;
    }

    if (cls == 1) {
        if (len < sizeof(SECTION_IMAGE_INFORMATION)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!buf) return STATUS_ACCESS_VIOLATION;
        if (!(sm->attributes & SEC_IMAGE))
            return STATUS_SECTION_NOT_IMAGE;
        memcpy(buf, &sm->image_info, sizeof(SECTION_IMAGE_INFORMATION));
        if (rlen) *rlen = sizeof(SECTION_IMAGE_INFORMATION);
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_IMPLEMENTED;
}

/* --------------------------------------------------------------------------
 * Convert NT page protection to MyOS protection flags
 * -------------------------------------------------------------------------- */
static int nt_prot_to_myos(ULONG protect) {
    int prot = 0;
    ULONG base = protect & 0xFF;

    switch (base) {
        case PAGE_NOACCESS:          prot = 0; break;
        case PAGE_READONLY:          prot = MYOS_PROT_READ; break;
        case PAGE_READWRITE:         prot = MYOS_PROT_READ | MYOS_PROT_WRITE; break;
        case PAGE_WRITECOPY:         prot = MYOS_PROT_READ | MYOS_PROT_WRITE; break;
        case PAGE_EXECUTE:           prot = MYOS_PROT_EXEC; break;
        case PAGE_EXECUTE_READ:      prot = MYOS_PROT_READ | MYOS_PROT_EXEC; break;
        case PAGE_EXECUTE_READWRITE: prot = MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC; break;
        case 0x80: /* PAGE_EXECUTE_WRITECOPY */
                                     prot = MYOS_PROT_READ | MYOS_PROT_WRITE | MYOS_PROT_EXEC; break;
        default:                     prot = MYOS_PROT_READ | MYOS_PROT_WRITE; break;
    }
    if (protect & PAGE_GUARD) prot |= MYOS_PROT_GUARD;
    return prot;
}

/* --------------------------------------------------------------------------
 * NtAllocateVirtualMemory — Allocate virtual memory
 * -------------------------------------------------------------------------- */
/* Diagnostics: an address whose release / protection change is reported with the caller
 * (set by code that hands memory to someone else and wants to know who takes it away). */
uintptr_t myos_vm_watch;

static void myos_freed_note(void *base, SIZE_T size);

static void vm_watch(const char *what, PVOID *base, PSIZE_T size, unsigned long arg, void *caller)
{
    uintptr_t b, s;
    char buf[200];
    if (!myos_vm_watch || !base || !*base) return;
    b = (uintptr_t)*base; s = size ? (uintptr_t)*size : 0;
    if (b > myos_vm_watch || (s ? myos_vm_watch >= b + s : myos_vm_watch - b >= 0x100000)) return;
    snprintf(buf, sizeof(buf), "[VM-WATCH] %s base=%p size=0x%llx arg=0x%lx covers %p (caller %p)\n",
             what, (void *)b, (unsigned long long)s, arg, (void *)myos_vm_watch, caller);
    myos_print(buf);
}

/* Freshly committed pages are zero when the kernel hands them out.  On ARM64 a big commit
 * is lazy (every page maps one shared zero page until it is written, like on Windows);
 * zeroing it again from here would touch - and so really allocate - every page: the x86
 * emulator commits 150 MB of tables per thread.  x86-64 keeps the extra pass it always had. */
/* Memory that may be written gets its protection with the commit.  Any other is committed writable - then it has no memory of its own until somebody
 * writes; the kernel gives fresh pages of zeros - and gets its protection in a second step. */
static uint32_t myos_commit_prot(int prot)
{
    return (prot & MYOS_PROT_WRITE) && !(prot & (MYOS_PROT_GUARD | MYOS_PROT_COW)) ? (uint32_t)prot : MYOS_PROT_READ | MYOS_PROT_WRITE;
}

static void vm_alloc_fail_trace(const char *step, void *base, unsigned long long size,
                                unsigned long type, unsigned long protect)
{
    char buf[200];
    static int probes, others;
    /* a certain address that is taken is an answer, not a failure: Firefox' allocator asks for hundreds of them */
    if (step[0] == 'r' && strstr(step, "fixed") ? probes++ >= 3 : others++ >= 200) return;
    snprintf(buf, sizeof(buf), "[NTDLL-VM] NtAllocateVirtualMemory failed (%s): base=%p size=0x%llx type=0x%lx prot=0x%lx\n",
             step, base, size, type, protect);
    myos_print(buf);
}

static int placeholder_region_find(uintptr_t base, SIZE_T size);
/* the private allocation nearest below an address whose commit failed, and whether a placeholder
 * region holds it (diagnostics: what did the program reserve there?) */
static void vm_commit_fail_context(uintptr_t addr, SIZE_T size)
{
    uintptr_t best = 0, best_end = 0;
    int found = -1;
    char buf[220];
    virtual_meta_lock_acquire();
    for (uint32_t i = 0; myos_private_allocs && i < myos_private_allocs_capacity; i++) {
        uintptr_t b;
        if (!myos_private_allocs[i].used) continue;
        b = (uintptr_t)myos_private_allocs[i].base;
        if (b <= addr && b >= best) { best = b; best_end = b + myos_private_allocs[i].size; found = (int)i; }
    }
    virtual_meta_lock_release();
    snprintf(buf, sizeof(buf), "[NTDLL-VM]   commit %p+0x%llx: allocation below %p..%p (slot %d), placeholder region %d\n",
             (void *)addr, (unsigned long long)size, (void *)best, (void *)best_end, found,
             placeholder_region_find(addr, 1));
    myos_print(buf);
}

/* 1 when [base, base + size) lies in the calling thread's own stack [DeallocationStack, StackBase)
 * (64-bit TEB +0x1478 / +0x08; a WoW64 thread's 32-bit stack: TEB32 at WowTebOffset, +0xE0C / +0x04).
 * The stack is the kernel's reservation, so ntdll has no record of it. */
static int myos_range_in_own_stack(uintptr_t base, SIZE_T size)
{
    uint8_t *teb = (uint8_t *)myos_arch_teb_self();
    uintptr_t end = base + size, b, d;
    int wow;

    if (!teb || !size || end < base) return 0;
    b = *(uintptr_t *)(teb + 0x08);
    d = *(uintptr_t *)(teb + 0x1478);
    if (b && d && d < b && base >= d && end <= b) return 1;
    wow = *(int *)(teb + 0x180c);
    if (wow > 0 && wow < 0x10000)
    {
        uint8_t *teb32 = teb + wow;
        b = *(uint32_t *)(teb32 + 0x04);
        d = *(uint32_t *)(teb32 + 0xe0c);
        if (b && d && d < b && base >= d && end <= b) return 1;
    }
    return 0;
}

#ifndef MYOS_ARM64EC
static NTSTATUS child_vm_status(int rc)
{
    switch (rc) {
    case 0: return STATUS_SUCCESS;
    case CHILD_VM_INVALID_HANDLE: return STATUS_INVALID_HANDLE;
    case CHILD_VM_ACCESS_DENIED: return STATUS_ACCESS_DENIED;
    case CHILD_VM_INVALID_PARAMETER: return STATUS_INVALID_PARAMETER;
    case CHILD_VM_CONFLICT: return STATUS_CONFLICTING_ADDRESSES;
    case CHILD_VM_NO_MEMORY: return STATUS_NO_MEMORY;
    case CHILD_VM_NOT_RESERVED: return STATUS_MEMORY_NOT_ALLOCATED;
    case CHILD_VM_BAD_BUFFER: return STATUS_ACCESS_VIOLATION;
    case CHILD_VM_NOT_COMMITTED: return STATUS_NOT_COMMITTED;
    default: return STATUS_UNSUCCESSFUL;
    }
}

__declspec(dllimport) int myos_child_vm_section(uint32_t handle, child_vm_view_args_t *req);

static NTSTATUS child_vm_section(HANDLE process, child_vm_view_args_t *req)
{
    if ((intptr_t)process <= 0 || (intptr_t)process > INT32_MAX)
        return STATUS_INVALID_HANDLE;
    return child_vm_status(myos_child_vm_section((uint32_t)(uintptr_t)process, req));
}

static int child_vm_reservation(HANDLE process, PVOID *base, PSIZE_T size, uint64_t extra, unsigned flags)
{
    if ((intptr_t)process <= 0 || (intptr_t)process > INT32_MAX)
        return CHILD_VM_INVALID_HANDLE;
    return myos_child_vm_reservation((int)(intptr_t)process, (uint64_t *)base, (uint64_t *)size, extra, flags);
}

/* A protection the child path has no flags for (child_vm_data_flags = 0): every protection a
 * private allocation can have is passed to the kernel, so what is left is what Windows refuses
 * too (PAGE_NOACCESS | PAGE_GUARD).  Handle and range are checked first, so a bad handle or
 * range keeps its own status, as on Windows. */
static NTSTATUS child_vm_commit_refused(HANDLE process, PVOID *base, PSIZE_T size, uint64_t limit)
{
    int rc = child_vm_reservation(process, base, size, limit, CHILD_VM_CHECK_COMMIT);
    return rc == 0 ? STATUS_INVALID_PAGE_PROTECTION : child_vm_status(rc);
}

static unsigned int child_vm_data_flags(ULONG protect)
{
    unsigned int guard = (protect & PAGE_GUARD) ? CHILD_VM_GUARD : 0;
    switch (protect & ~PAGE_GUARD) {
    case PAGE_READONLY: return CHILD_VM_COMMIT_READ | guard;
    case PAGE_READWRITE: return CHILD_VM_COMMIT_WRITE | guard;
    case PAGE_NOACCESS: return guard ? 0 : CHILD_VM_COMMIT_NOACCESS;
    /* Executable pages, guarded or not.  PAGE_EXECUTE is readable, as on x86 Windows. */
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ: return CHILD_VM_COMMIT_READ | CHILD_VM_EXEC | guard;
    case PAGE_EXECUTE_READWRITE: return CHILD_VM_COMMIT_WRITE | CHILD_VM_EXEC | guard;
    default: return 0;
    }
}

static int child_vm_change_own(PVOID *base, PSIZE_T size, uint64_t extra, unsigned int flags)
{
    return myos_child_vm_reservation(0, (uint64_t *)base, (uint64_t *)size, extra, flags);
}

static NTSTATUS child_vm_allocate(HANDLE process, PVOID *base, ULONG_PTR zero_bits, PSIZE_T size,
                                  ULONG type, ULONG protect)
{
    const BOOL reserve = (type & MEM_RESERVE) != 0;
    const BOOL commit = (type & MEM_COMMIT) != 0;
    const BOOL reset = type == MEM_RESET;
    unsigned int flags = child_vm_data_flags(protect);
    ULONG_PTR zero_limit;

    if (!reset && ((type != MEM_COMMIT && !reserve) ||
                   (type & ~(MEM_RESERVE | MEM_COMMIT | MEM_TOP_DOWN))))
        return STATUS_INVALID_HANDLE;
    if (!myos_is_valid_private_protect(protect)) return STATUS_INVALID_PAGE_PROTECTION;
    if (reserve && !flags && !commit) return STATUS_INVALID_HANDLE;

    NTSTATUS status = myos_validate_zero_bits(zero_bits, STATUS_INVALID_PARAMETER_3, &zero_limit);
    if (status != STATUS_SUCCESS) return status;

    uint64_t limit = myos_zero_bits_limit_end(zero_limit);
    if (reset) {
        status = child_vm_status(child_vm_reservation(process, base, size, limit, CHILD_VM_RESET));
    } else if (flags) {
        if (reserve) {
            flags |= commit ? CHILD_VM_RESERVE_COMMIT : CHILD_VM_RESERVE_DATA;
            if (type & MEM_TOP_DOWN) flags |= CHILD_VM_TOP_DOWN;
        }
        status = child_vm_status(child_vm_reservation(process, base, size, limit, flags));
    } else {
        status = child_vm_commit_refused(process, base, size, limit);
    }

    if (myos_getenv("MYOS_SANDBOX_TRACE")) {
        char msg[96];
        snprintf(msg, sizeof(msg), "[%s] child address %s status=0x%08lx\n",
                 reset ? "VM-RESET" : commit ? "VM-COMMIT" : "VM-RESERVE",
                 reset ? "reset" : commit ? "commit" : "reservation",
                 (unsigned long)(uint32_t)status);
        myos_log_write(msg);
    }
    return status;
}
#endif

NTSTATUS __stdcall NtAllocateVirtualMemory(
    HANDLE ProcessHandle,
    PVOID *BaseAddress,
    uintptr_t ZeroBits,
    PSIZE_T RegionSize,
    ULONG AllocationType,
    ULONG Protect)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAllocateVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("ZeroBits", ZeroBits);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_UINT("AllocationType", AllocationType);
    DBG_SEP(); DBG_ARG_UINT("Protect", Protect);
    DBG_END_ARGS();
    /* Who asks for very much memory at once: "[NTDLL-VM-BIG] pid size type prot: return addresses" for the
     * first 12 requests of 256 MB or more that commit (set MYOS_VM_BIG_TRACE=1 is not needed - they are rare). */
#if defined(__x86_64__) && !defined(__arm64ec__)
    if (RegionSize && *RegionSize >= 0x10000000 && (AllocationType & 0x1000 /* MEM_COMMIT */))
    {
        static LONG big_seen;
        if (__sync_add_and_fetch(&big_seen, 1) <= 12)
        {
            extern USHORT __stdcall RtlCaptureStackBackTrace(ULONG, ULONG, PVOID *, ULONG *);
            PVOID fr[12];
            char line[420];
            USHORT got = RtlCaptureStackBackTrace(1, 12, fr, NULL);
            int n = snprintf(line, sizeof(line), "[NTDLL-VM-BIG] pid %d size 0x%llx type 0x%lx prot 0x%lx:",
                             (int)myos_get_pid(), (unsigned long long)*RegionSize, (unsigned long)AllocationType, (unsigned long)Protect);
            for (USHORT i = 0; i < got && n < 380; i++) n += snprintf(line + n, sizeof(line) - n, " %p", fr[i]);
            snprintf(line + n, sizeof(line) - n, "\n");
            myos_print(line);
        }
    }
#endif
    NTSTATUS status;
    ULONG_PTR zero_limit = 0;
    SIZE_T aligned_size, requested_size;
    uintptr_t requested_addr, alloc_start = 0, alloc_end = 0;
    void *hint, *result;
    int prot, top_down, reserve, commit, reset, write_watch;
    uint32_t mmap_flags;
    int fixed_hint = 0;
    int slot;

    if (!myos_is_current_process_handle(ProcessHandle)) {
#ifndef MYOS_ARM64EC
        return child_vm_allocate(ProcessHandle, BaseAddress, ZeroBits, RegionSize, AllocationType, Protect);
#else
        return STATUS_INVALID_HANDLE;
#endif
    }

    if (!BaseAddress || !RegionSize || *RegionSize == 0)
        return STATUS_INVALID_PARAMETER;
    if (AllocationType & ~(MEM_COMMIT | MEM_RESERVE | MEM_TOP_DOWN | MEM_RESET | MEM_WRITE_WATCH))
        return STATUS_INVALID_PARAMETER;
    if (!(AllocationType & (MEM_COMMIT | MEM_RESERVE | MEM_RESET)))
        return STATUS_INVALID_PARAMETER;
    if (!myos_is_valid_private_protect(Protect))
        return STATUS_INVALID_PAGE_PROTECTION;
    Protect &= ~MYOS_PAGE_TARGETS_INVALID;

    status = myos_validate_zero_bits(ZeroBits, STATUS_INVALID_PARAMETER_3, &zero_limit);
    if (status != STATUS_SUCCESS) return status;

    requested_size = *RegionSize;
    aligned_size = myos_align_up64(requested_size, 0x1000);
    if (!aligned_size) return STATUS_INVALID_PARAMETER;

    requested_addr = (uintptr_t)(*BaseAddress);
    reserve = (AllocationType & MEM_RESERVE) != 0;
    commit = (AllocationType & MEM_COMMIT) != 0;
    reset = (AllocationType & MEM_RESET) != 0;
    top_down = (AllocationType & MEM_TOP_DOWN) != 0;
    write_watch = (AllocationType & MEM_WRITE_WATCH) != 0;

    if (write_watch && !reserve)
        return STATUS_INVALID_PARAMETER;

#ifndef MYOS_ARM64EC
    if (requested_addr && (AllocationType == MEM_COMMIT || AllocationType == MEM_RESET) &&
        myos_find_private_alloc_slot(*BaseAddress) < 0) {
        unsigned int flags = AllocationType == MEM_RESET ? CHILD_VM_RESET : child_vm_data_flags(Protect);
        if (flags) {
            int rc = child_vm_change_own(BaseAddress, RegionSize, myos_zero_bits_limit_end(zero_limit), flags);
            if (rc != CHILD_VM_NOT_RESERVED) return child_vm_status(rc);
        }
    }
#endif

    if (reset)
    {
        /* only whole pages: what lies beside the range must not be lost (every other type takes the pages it touches) */
        void *reset_addr = (void *)myos_align_up64(requested_addr, 0x1000);
        SIZE_T reset_size = myos_align_down64(requested_addr + requested_size, 0x1000);
        reset_size = reset_size > (uintptr_t)reset_addr ? reset_size - (uintptr_t)reset_addr : 0;
        slot = myos_find_private_alloc_slot(reset_size ? reset_addr : *BaseAddress);
        if (slot >= 0 && !reset_size) return STATUS_CONFLICTING_ADDRESSES;
        if (slot < 0 && reset_size <= 0xffffffffu &&
            myos_find_mapped_view_range(reset_addr, (uint32_t)reset_size) >= 0)
        {
            /* A view of a section: Windows accepts MEM_RESET on pagefile-backed views ("the
             * contents are of no interest any more").  Chromium's discardable shared memory
             * purges a segment this way (DiscardVirtualMemory first, which refuses views, then
             * VirtualAlloc(MEM_RESET) with a CHECK on the result - the browser died on its
             * first purge).  The pages are shared with other processes, so nothing is thrown
             * away here; keeping the contents is one of the allowed outcomes. */
            *BaseAddress = reset_addr;
            *RegionSize = reset_size;
            return STATUS_SUCCESS;
        }
        /* Reserved but uncommitted pages inside the range are skipped, not refused: V8's
         * OS::DiscardSystemPages resets the free part of its 8 GB pointer cage that way
         * (MEM_RESET 0x...00100000+0x1fff00000 in an allocation of 0x200000000, most of it never
         * committed) and CHECKs the result - VS Code's V8Worker threads died with int3; ud2. */
        if (slot < 0 || !myos_private_range_pages(slot, reset_addr, reset_size, NULL, NULL)) {
            /* V8 (Electron, VS Code) and PartitionAlloc CHECK the result of
             * VirtualAlloc(MEM_RESET) after DiscardVirtualMemory: a refusal kills the process
             * with int3; ud2 in a GC thread.  Say what was refused and why. */
            static int reset_fail_logs;
            if (reset_fail_logs < 16) {
                char line[240];
                uintptr_t abase = 0, asize = 0;
                if (slot >= 0 && myos_private_allocs && (uint32_t)slot < myos_private_allocs_capacity) {
                    abase = (uintptr_t)myos_private_allocs[slot].base;
                    asize = (uintptr_t)myos_private_allocs[slot].size;
                }
                reset_fail_logs++;
                _snprintf(line, sizeof(line),
                          "[NTDLL-VM-RESET] pid %d MEM_RESET %p+0x%llx refused: %s (allocation %p+0x%llx)\n",
                          (int)myos_get_pid(), reset_addr, (unsigned long long)reset_size,
                          slot < 0 ? "no private allocation there"
                                   : (abase + asize < (uintptr_t)reset_addr + reset_size
                                          ? "range runs past the allocation"
                                          : "range not all committed"),
                          (void *)abase, (unsigned long long)asize);
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
            return STATUS_INVALID_PARAMETER;
        }
        /* MEM_RESET: contents become undefined. Wine (madvise MADV_DONTNEED)
         * effectively zero-fills, and the harness expects that, so discard the
         * contents here too. Read-only pages are unprotected temporarily so the
         * discard cannot fault. */
        {
            uint32_t start_page = 0, page_count = 0;
            if (myos_private_range_pages(slot, reset_addr, reset_size, &start_page, &page_count)) {
                for (uint32_t p = 0; p < page_count; p++) {
                    void *page_addr = (void *)((uintptr_t)reset_addr + ((uintptr_t)p << 12));
                    ULONG page_prot = myos_private_allocs[slot].page_prot[start_page + p];
                    int writable = (page_prot & (PAGE_READWRITE | PAGE_WRITECOPY |
                                                 PAGE_EXECUTE_READWRITE)) != 0;
                    if (!myos_private_allocs[slot].committed[start_page + p]) continue;   /* only reserved */
                    if (!writable && myos_mprotect(page_addr, 0x1000, MYOS_PROT_READ | MYOS_PROT_WRITE) < 0)
                        continue;
                    memset(page_addr, 0, 0x1000);
                    if (!writable)
                        myos_mprotect(page_addr, 0x1000, (uint32_t)nt_prot_to_myos(page_prot));
                }
            }
        }
        *BaseAddress = reset_addr;
        *RegionSize = reset_size;
        return STATUS_SUCCESS;
    }

    if (requested_addr)
    {
        alloc_start = reserve
                    ? myos_align_down64(requested_addr, MYOS_ALLOCATION_GRANULARITY)
                    : myos_align_down64(requested_addr, 0x1000);
        alloc_end = myos_align_up64(requested_addr + requested_size, 0x1000);        /* every page the range touches, no more */
        aligned_size = alloc_end - alloc_start;
        if (!myos_address_satisfies_zero_bits(alloc_start, ZeroBits))
            return STATUS_CONFLICTING_ADDRESSES;
    }

    if (reserve && myos_is_writecopy(Protect)) return STATUS_INVALID_PAGE_PROTECTION;
    prot = nt_prot_to_myos(Protect);

    /* Commit into an existing reservation without remapping the whole range. */
    if (commit && !reserve && requested_addr)
    {
        uint32_t start_page = 0, page_count = 0;
        uintptr_t base = myos_align_down64(requested_addr, 0x1000);
        SIZE_T commit_size = aligned_size;

        slot = myos_find_private_alloc_slot((void *)base);
        if (slot < 0 && myos_range_in_own_stack(base, commit_size))
        {
            /* the calling thread's own stack (the kernel's reservation): HotSpot commits the bottom
             * pages of every Java thread's stack and makes them guard pages, for StackOverflowError -
             * this failed ("Attempt to allocate stack guard pages failed.").  The kernel commits only
             * pages that have no memory yet (the live stack is never touched); StackLimit stays. */
            if (!myos_mmap((void *)base, commit_size, MYOS_PROT_READ | MYOS_PROT_WRITE,
                           MYOS_MAP_FIXED | MYOS_MAP_COMMIT))
            {
                vm_alloc_fail_trace("commit-own-stack", (void *)base, commit_size, AllocationType, Protect);
                return STATUS_NO_MEMORY;
            }
            if ((Protect & 0xff) != PAGE_READWRITE && myos_mprotect((void *)base, commit_size, (uint32_t)prot) < 0)
                return STATUS_UNSUCCESSFUL;
            *BaseAddress = (void *)base;
            *RegionSize = commit_size;
            return STATUS_SUCCESS;
        }
        int commit_view = -1;
        if (slot < 0 && commit_size <= 0xffffffffu && AllocationType == MEM_COMMIT &&
            (commit_view = myos_find_mapped_view_range((void *)base, (uint32_t)commit_size)) >= 0)
        {
            /* MEM_COMMIT inside a view of a section (SEC_RESERVE sections commit their pages this way:
             * the Chromium sandbox broker in Firefox fills a shared section page by page).  MyOS
             * sections are backed in full, so the pages have memory already; for a SEC_RESERVE
             * section the kernel notes the commit, which VirtualQuery reports in every process.  They get
             * the protection asked for, within what the view allows. */
            const ULONG first_prot = myos_mapped_views[commit_view].allocation_protect;
            if (!((Protect & 0xff) & myos_prot_within(first_prot))) return STATUS_SECTION_PROTECTION;
            if (Protect != first_prot &&
                myos_mprotect((void *)base, commit_size, (uint32_t)(prot | (myos_is_writecopy(Protect) ? MYOS_PROT_COW : 0))) < 0)
                return STATUS_NO_MEMORY;
            if (myos_mapped_views[commit_view].resv)
            {
                uintptr_t vb = (uintptr_t)myos_mapped_views[commit_view].base;
                uint64_t first = (myos_mapped_views[commit_view].section_offset + (base - vb)) >> 12;
                (void)myos_fmap_commit(myos_mapped_views[commit_view].mapping_id, MYOS_FMAP_COMMIT_COMMIT,
                                       (unsigned int)first, (unsigned int)((commit_size + 0xfff) >> 12));
            }
            *BaseAddress = (void *)base;
            *RegionSize = commit_size;
            return STATUS_SUCCESS;
        }
        if (slot < 0 || !myos_private_range_pages(slot, (void *)base, commit_size, &start_page, &page_count))
        {
            /* V8 (Node.js) CHECKs that a failed commit means ERROR_COMMITMENT_LIMIT: say which */
            static LONG commit_fail_logged;
            if (__sync_add_and_fetch(&commit_fail_logged, 1) <= 16) {
                vm_alloc_fail_trace(slot < 0 ? "commit-no-allocation" : "commit-beyond-allocation",
                                    (void *)base, commit_size, AllocationType, Protect);
                vm_commit_fail_context(base, commit_size);
            }
            return STATUS_CONFLICTING_ADDRESSES;            /* ERROR_INVALID_ADDRESS */
        }
        if (write_watch && !myos_private_allocs[slot].write_watch_enabled)
            return STATUS_INVALID_PARAMETER;
        if (myos_is_writecopy(Protect)) return STATUS_INVALID_PAGE_PROTECTION;
        const uint32_t commit_prot = myos_commit_prot(prot);
        if (!myos_mmap((void *)base, commit_size, commit_prot, MYOS_MAP_FIXED | MYOS_MAP_COMMIT))
        {
            vm_alloc_fail_trace("commit-mmap", (void *)base, commit_size, AllocationType, Protect);
            return STATUS_NO_MEMORY;
        }

        for (uint32_t p = 0; p < page_count; p++)
        {
            if (!myos_private_allocs[slot].committed[start_page + p] && myos_private_allocs[slot].write_watch_enabled)
                myos_vmm_clear_dirty(base + ((uintptr_t)p << 12));
            myos_private_allocs[slot].committed[start_page + p] = 1;
            myos_private_allocs[slot].page_prot[start_page + p] = (USHORT)(Protect & 0x1ff);
        }

        if (commit_prot != (uint32_t)prot && myos_mprotect((void *)base, commit_size, (uint32_t)prot) < 0)
            return STATUS_UNSUCCESSFUL;

        *BaseAddress = (void *)base;
        *RegionSize = commit_size;
        DBG_ENTER("NTDLL-RET", "NtAllocateVirtualMemory");
        DBG_ARG_HEX("BaseAddress", base);
        DBG_SEP(); DBG_ARG_HEX("RegionSize", commit_size);
        DBG_SEP(); DBG_ARG_HEX("Status", STATUS_SUCCESS);
        DBG_END_ARGS();
        return STATUS_SUCCESS;
    }

    hint = NULL;
    mmap_flags = 0;
    if (*BaseAddress)
    {
        hint = (void *)(uintptr_t)alloc_start;
        mmap_flags |= MYOS_MAP_FIXED;
        fixed_hint = 1;
    }
    else
    {
        uint64_t limit_end = myos_zero_bits_limit_end(zero_limit);
        if (top_down) mmap_flags |= MYOS_MAP_TOP_DOWN;
        if (limit_end)
        {
            mmap_flags |= MYOS_MAP_LIMIT;
            hint = (void *)(uintptr_t)limit_end;
        }
    }
    if (reserve && !commit) mmap_flags |= MYOS_MAP_RESERVE;
    result = myos_mmap(hint, aligned_size, reserve && !commit ? MYOS_PROT_READ : myos_commit_prot(prot), mmap_flags);

    if (!result || result == (void *)(intptr_t)-1)
    {
        vm_alloc_fail_trace(fixed_hint ? "reserve-mmap-fixed" : "reserve-mmap", hint, aligned_size, AllocationType, Protect);
        return fixed_hint ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
    }
    if (commit && myos_commit_prot(prot) != (uint32_t)prot) myos_mprotect(result, aligned_size, (uint32_t)prot);

    if (!myos_address_satisfies_zero_bits((uint64_t)(uintptr_t)result, ZeroBits))
    {
        myos_munmap(result, aligned_size);
        vm_alloc_fail_trace("zero-bits", result, aligned_size, AllocationType, Protect);
        return STATUS_NO_MEMORY;
    }

    slot = myos_register_private_alloc(result, aligned_size, Protect, Protect,
                                       commit ? 1 : 0, write_watch);
    if (slot < 0)
    {
        myos_munmap(result, aligned_size);
        vm_alloc_fail_trace("register", result, aligned_size, AllocationType, Protect);
        return STATUS_NO_MEMORY;
    }

    if (commit && write_watch) myos_private_reset_write_watch_committed_range(slot, result, aligned_size);

    *BaseAddress = result;
    *RegionSize = aligned_size;
    DBG_ENTER("NTDLL-RET", "NtAllocateVirtualMemory");
    DBG_ARG_HEX("BaseAddress", result);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", aligned_size);
    DBG_SEP(); DBG_ARG_HEX("Status", STATUS_SUCCESS);
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtFreeVirtualMemory — Free virtual memory
 * -------------------------------------------------------------------------- */
/* --------------------------------------------------------------------------
 * Placeholders (VirtualAlloc2 / VirtualFree with MEM_*_PLACEHOLDER)
 *
 * V8's sandbox (Chrome's renderer) reserves its address space - more than a
 * terabyte - as one placeholder, splits pieces off it (VirtualFree
 * MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER), turns pieces into memory
 * (VirtualAlloc2 MEM_REPLACE_PLACEHOLDER) and back.
 *
 * A placeholder is a bare kernel reservation recorded in myos_ph_regions; it
 * is NOT a private allocation, because those keep three bytes of state per
 * page (a first version did that: 1 GB of bookkeeping for the 1.3 TB
 * placeholder, the renderer was the first victim of the OOM killer).  Only a
 * piece that replaces a placeholder becomes a private allocation of its own,
 * registered over the existing reservation:
 *   reserve placeholder         = kernel reservation + region record
 *   split (preserve, no memory) = nothing to do
 *   replace placeholder         = register the piece (+ commit when asked)
 *   back to placeholder / release of a piece
 *                               = decommit and unregister the piece; the
 *                                 address range stays reserved
 *   coalesce                    = nothing to do
 *   release of the whole region = unmap it
 * VirtualQuery reports the untouched part of a placeholder as free.  Mapping a
 * section into a placeholder (MapViewOfFile3) is not supported yet.
 * -------------------------------------------------------------------------- */
#define MYOS_MEM_COALESCE_PLACEHOLDERS 0x00000001
#define MYOS_MEM_PRESERVE_PLACEHOLDER  0x00000002
#define MYOS_MEM_REPLACE_PLACEHOLDER   0x00004000
#define MYOS_MEM_RESERVE_PLACEHOLDER   0x00040000
#define MYOS_PLACEHOLDER_REGIONS 64
static struct { uintptr_t base; SIZE_T size; } myos_ph_regions[MYOS_PLACEHOLDER_REGIONS];

static void placeholder_trace(const char *what, void *base, unsigned long long size, unsigned long type, NTSTATUS status)
{
    static LONG logged;
    char buf[200];
    if (status == STATUS_SUCCESS && __sync_add_and_fetch(&logged, 1) > 12) return;
    _snprintf(buf, sizeof(buf) - 1, "[NTDLL-PLACEHOLDER] pid %d %s base=%p size=0x%llx type=0x%lx -> 0x%08lx\n",
              (int)myos_get_pid(), what, base, size, type, (unsigned long)status);
    buf[sizeof(buf) - 1] = 0;
    myos_print(buf);
}

/* index of the placeholder region that contains [base, base + size), -1 = none */
static int placeholder_region_find(uintptr_t base, SIZE_T size)
{
    int found = -1;
    virtual_meta_lock_acquire();
    for (int i = 0; i < MYOS_PLACEHOLDER_REGIONS; i++) {
        if (!myos_ph_regions[i].size) continue;
        if (base >= myos_ph_regions[i].base && base - myos_ph_regions[i].base < myos_ph_regions[i].size &&
            size <= myos_ph_regions[i].size - (base - myos_ph_regions[i].base)) { found = i; break; }
    }
    virtual_meta_lock_release();
    return found;
}

NTSTATUS __stdcall NtFreeVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress, PSIZE_T RegionSize, ULONG FreeType);

/* a piece of a placeholder that was turned into memory goes back: decommit, drop the record */
static void placeholder_piece_drop(HANDLE process, void *base)
{
    void *alloc_base = NULL;
    SIZE_T alloc_size = 0;
    if (myos_find_private_alloc_slot(base) < 0 ||
        !myos_query_private_allocation(base, &alloc_base, &alloc_size, NULL, NULL, NULL, NULL)) return;
    {
        PVOID b = alloc_base; SIZE_T sz = alloc_size;
        (void)NtFreeVirtualMemory(process, &b, &sz, MEM_DECOMMIT);
    }
    myos_unregister_private_alloc(alloc_base);
}

/* NtAllocateVirtualMemoryEx with a placeholder flag */
NTSTATUS ntdll_myos_placeholder_allocate(HANDLE process, PVOID *base, SIZE_T *size, ULONG type, ULONG protect)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG plain = type & ~(MYOS_MEM_RESERVE_PLACEHOLDER | MYOS_MEM_REPLACE_PLACEHOLDER);
    SIZE_T aligned;

    if (!base || !size || !*size) return STATUS_INVALID_PARAMETER;
    if (!myos_is_current_process_handle(process)) return STATUS_INVALID_HANDLE;
    aligned = myos_align_up64(*size, 0x1000);

    if (type & MYOS_MEM_RESERVE_PLACEHOLDER) {
        void *result;
        int slot = -1;
        /* a new placeholder: must be reserve-only and inaccessible */
        if ((plain & ~MEM_TOP_DOWN) != MEM_RESERVE || protect != PAGE_NOACCESS) return STATUS_INVALID_PARAMETER;
        virtual_meta_lock_acquire();
        for (int i = 0; i < MYOS_PLACEHOLDER_REGIONS; i++)
            if (!myos_ph_regions[i].size) { slot = i; myos_ph_regions[i].size = 1; myos_ph_regions[i].base = 0; break; }
        virtual_meta_lock_release();
        if (slot < 0) return STATUS_NO_MEMORY;
        result = myos_mmap(*base, aligned, MYOS_PROT_READ,
                           MYOS_MAP_RESERVE | (*base ? MYOS_MAP_FIXED : 0) | ((plain & MEM_TOP_DOWN) ? MYOS_MAP_TOP_DOWN : 0));
        if (!result || result == (void *)(intptr_t)-1) {
            myos_ph_regions[slot].size = 0;
            status = *base ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
            placeholder_trace("reserve", *base, aligned, type, status);
            return status;
        }
        myos_ph_regions[slot].base = (uintptr_t)result;
        myos_ph_regions[slot].size = aligned;
        *base = result;
        *size = aligned;
        placeholder_trace("reserve", result, aligned, type, STATUS_SUCCESS);
        return STATUS_SUCCESS;
    }

    /* replace: the range must lie in a placeholder */
    if (!*base || ((uintptr_t)*base & 0xFFF) || placeholder_region_find((uintptr_t)*base, aligned) < 0) {
        placeholder_trace("replace (no placeholder there)", *base, *size, type, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }
    if (myos_find_private_alloc_slot(*base) < 0 &&
        myos_register_private_alloc(*base, aligned, protect, protect, 0, 0) < 0) {
        placeholder_trace("replace (no memory for the record)", *base, aligned, type, STATUS_NO_MEMORY);
        return STATUS_NO_MEMORY;
    }
    if (plain & MEM_COMMIT)
        status = NtAllocateVirtualMemory(process, base, 0, size, MEM_COMMIT, protect);
    placeholder_trace("replace", *base, *size, type, status);
    return status;
}

/* NtFreeVirtualMemory inside a placeholder region; -1 = not a placeholder call */
static int placeholder_free(HANDLE process, PVOID *base, PSIZE_T size_ptr, ULONG type, NTSTATUS *status)
{
    SIZE_T size = size_ptr ? *size_ptr : 0;
    uintptr_t b = (uintptr_t)*base;
    int region;

    if (!(type & MEM_RELEASE)) return -1;
    region = placeholder_region_find(b, size ? size : 1);
    if (region < 0) {
        if (!(type & (MYOS_MEM_PRESERVE_PLACEHOLDER | MYOS_MEM_COALESCE_PLACEHOLDERS))) return -1;
        *status = STATUS_INVALID_PARAMETER;
        placeholder_trace("free (no placeholder there)", *base, size, type, *status);
        return 0;
    }
    if (type & MYOS_MEM_COALESCE_PLACEHOLDERS) {
        *status = STATUS_SUCCESS;
        return 0;
    }
    if (type & MYOS_MEM_PRESERVE_PLACEHOLDER) {
        /* a split of untouched placeholder space, or memory that becomes a placeholder again */
        placeholder_piece_drop(process, *base);
        *status = STATUS_SUCCESS;
        placeholder_trace("preserve", *base, size, type, *status);
        return 0;
    }
    /* plain MEM_RELEASE */
    if (b == myos_ph_regions[region].base && (!size || size == myos_ph_regions[region].size)) {
        /* the whole placeholder: pieces first, then the reservation */
        uintptr_t end = b + myos_ph_regions[region].size;
        SIZE_T whole = myos_ph_regions[region].size;
        for (int guard = 0; guard < 4096; guard++) {
            void *piece = NULL;
            virtual_meta_lock_acquire();
            {
                const rt_node_t *n = rt_from(&myos_private_tree, b);
                if (n && n->addr < end) piece = (void *)(uintptr_t)n->addr;
            }
            virtual_meta_lock_release();
            if (!piece) break;
            placeholder_piece_drop(process, piece);
        }
        myos_munmap((void *)b, whole);
        myos_ph_regions[region].size = 0;
        placeholder_trace("release region", *base, whole, type, STATUS_SUCCESS);
    } else {
        /* a piece that was split off: its memory goes, the address range stays reserved */
        placeholder_piece_drop(process, *base);
        placeholder_trace("release piece", *base, size, type, STATUS_SUCCESS);
    }
    *base = NULL;
    if (size_ptr) *size_ptr = 0;
    *status = STATUS_SUCCESS;
    return 0;
}

/* MYOS_FREE_TRACE=1 (environment or C:\MYOS\DEBUG.ENV): the last 256 ranges released with
 * MEM_RELEASE are kept with the releasing thread and its call stack; an access violation inside
 * one of them names who took the memory away ("[NTDLL-FREED] ...", myos_log_nt_exception) - a
 * use after free shows only an empty address otherwise. */
#define FREED_RING 256
typedef struct { uintptr_t base, size; unsigned int tid; void *frames[6]; } freed_rec_t;
static freed_rec_t *freed_ring;
static volatile LONG freed_next;
static int freed_trace = -1;
extern const char *myos_dbgenv(const char *key);

static void myos_freed_note(void *base, SIZE_T size)
{
    extern USHORT __stdcall RtlCaptureStackBackTrace(ULONG, ULONG, PVOID *, ULONG *);
    freed_rec_t *r;
    if (freed_trace < 0) {
        const char *v = myos_dbgenv("MYOS_FREE_TRACE");
        freed_trace = v && v[0] == '1';
        if (freed_trace) {
            void *p = NULL; SIZE_T sz = FREED_RING * sizeof(freed_rec_t);
            if (NtAllocateVirtualMemory((HANDLE)(intptr_t)-1, &p, 0, &sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) freed_trace = 0;
            else freed_ring = p;
        }
    }
    if (!freed_trace || !freed_ring) return;
    r = &freed_ring[(unsigned)__sync_add_and_fetch(&freed_next, 1) % FREED_RING];
    r->base = 0;
    r->size = size;
    r->tid = (unsigned)myos_thread_self();
    memset(r->frames, 0, sizeof(r->frames));
    RtlCaptureStackBackTrace(1, 6, r->frames, NULL);
    r->base = (uintptr_t)base;
}

void myos_freed_lookup(uintptr_t addr)
{
    char buf[256];
    if (!freed_ring) return;
    for (int i = 0; i < FREED_RING; i++) {
        freed_rec_t *r = &freed_ring[i];
        if (!r->base || addr < r->base || addr - r->base >= r->size) continue;
        snprintf(buf, sizeof(buf), "[NTDLL-FREED] %p lies in %p+0x%llx, released by tid %u from %p %p %p %p %p %p\n",
                 (void *)addr, (void *)r->base, (unsigned long long)r->size, r->tid,
                 r->frames[0], r->frames[1], r->frames[2], r->frames[3], r->frames[4], r->frames[5]);
        myos_print(buf);
    }
}

#ifdef MYOS_ARM64EC
/* ARM64EC: memory that goes away is no ARM64EC code any more.  The emulator frees its buffers of
 * translated code (allocated with MEM_EXTENDED_PARAMETER_EC_CODE, marked in the code map) and the
 * program gets the addresses for its own x86-64 code later; with the stale mark the emulator
 * jumped into that code natively (seen with Chrome: an endless row of execute faults at one
 * address in every process). */
static NTSTATUS __stdcall myos_free_virtual_memory_impl(HANDLE ProcessHandle, PVOID *BaseAddress, PSIZE_T RegionSize, ULONG FreeType);
NTSTATUS __stdcall NtFreeVirtualMemory(HANDLE ProcessHandle, PVOID *BaseAddress, PSIZE_T RegionSize, ULONG FreeType)
{
    extern void myos_ec_unmark_code(void *base, size_t size);
    NTSTATUS status = myos_free_virtual_memory_impl(ProcessHandle, BaseAddress, RegionSize, FreeType);
    if (!status && (FreeType & MEM_RELEASE) && ProcessHandle == (HANDLE)(intptr_t)-1 && BaseAddress && RegionSize && *RegionSize)
        myos_ec_unmark_code(*BaseAddress, *RegionSize);
    return status;
}
static NTSTATUS __stdcall myos_free_virtual_memory_impl(
#else
NTSTATUS __stdcall NtFreeVirtualMemory(
#endif
    HANDLE ProcessHandle,
    PVOID *BaseAddress,
    PSIZE_T RegionSize,
    ULONG FreeType)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtFreeVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_UINT("FreeType", FreeType);
    DBG_END_ARGS();
#define MYOS_STATUS_FREE_VM_NOT_AT_BASE ((NTSTATUS)0xC000009FL)
    vm_watch("NtFreeVirtualMemory", BaseAddress, RegionSize, FreeType, __builtin_return_address(0));
    if (!myos_is_current_process_handle(ProcessHandle)) {
#ifndef MYOS_ARM64EC
        if (FreeType == MEM_RELEASE || FreeType == MEM_DECOMMIT) {
            unsigned int flags = FreeType == MEM_RELEASE ? CHILD_VM_RELEASE : CHILD_VM_DECOMMIT;
            return child_vm_status(child_vm_reservation(ProcessHandle, BaseAddress, RegionSize, 0, flags));
        }
#endif
        return STATUS_INVALID_HANDLE;
    }

    if (!BaseAddress || !*BaseAddress)
        return STATUS_INVALID_PARAMETER;
    {
        NTSTATUS ph_status = STATUS_SUCCESS;
        if (placeholder_free(ProcessHandle, BaseAddress, RegionSize, FreeType, &ph_status) == 0)
            return ph_status;
    }

    SIZE_T size = RegionSize ? *RegionSize : 0;
    int slot = myos_find_private_alloc_slot(*BaseAddress);

#ifndef MYOS_ARM64EC
    if (slot < 0 && RegionSize && (FreeType == MEM_RELEASE || FreeType == MEM_DECOMMIT)) {
        unsigned int flags = FreeType == MEM_RELEASE ? CHILD_VM_RELEASE : CHILD_VM_DECOMMIT;
        int rc = child_vm_change_own(BaseAddress, RegionSize, 0, flags);
        if (rc != CHILD_VM_NOT_RESERVED) return child_vm_status(rc);
    }
#endif

    if (FreeType & MEM_RELEASE) {
        void *alloc_base = NULL;
        SIZE_T alloc_size = 0;
        if (slot >= 0) {
            if (!myos_query_private_allocation(*BaseAddress, &alloc_base, &alloc_size,
                                               NULL, NULL, NULL, NULL) ||
                (uintptr_t)alloc_base != myos_align_down64((uintptr_t)*BaseAddress, 0x1000))
                return MYOS_STATUS_FREE_VM_NOT_AT_BASE;
            if (size && size != alloc_size) return STATUS_INVALID_PARAMETER;
            size = alloc_size;
            *BaseAddress = alloc_base;
        }
        int rc = myos_munmap(*BaseAddress, size);
        if (rc < 0) { vm_alloc_fail_trace("release-munmap", *BaseAddress, size, FreeType, 0); return STATUS_UNSUCCESSFUL; }
        if (slot >= 0) myos_unregister_private_alloc(alloc_base ? alloc_base : *BaseAddress);
        myos_freed_note(*BaseAddress, size);
        /* like Windows: the base stays, the size is what was released (wow64.dll hands both
         * to the x86 emulator, which drops its record of exactly that range - with 0 / 0 it
         * forgot every executable range of the process) */
        if (RegionSize) *RegionSize = myos_align_up64(size, 0x1000);
    } else if (FreeType & MEM_DECOMMIT) {
        void *base;
        if (slot < 0 && size && myos_range_in_own_stack((uintptr_t)*BaseAddress, size))
        {
            /* pages of the calling thread's own stack (the kernel's reservation): HotSpot decommits the
             * guard zone it committed at the bottom of a Java thread's stack when the thread ends ("Attempt
             * to deallocate stack guard pages failed" for every thread otherwise).  The pages stay
             * committed (the stack goes with the thread); their guard attribute goes, so a later stack
             * use of them is a plain access. */
            base = (void *)myos_align_down64((uintptr_t)*BaseAddress, 0x1000);
            size = myos_align_up64((uintptr_t)*BaseAddress + size, 0x1000) - (uintptr_t)base;
            if (myos_vmm_is_mapped((uintptr_t)base))
                myos_mprotect(base, size, MYOS_PROT_READ | MYOS_PROT_WRITE);
            *BaseAddress = base;
            if (RegionSize) *RegionSize = size;
            return STATUS_SUCCESS;
        }
        if (slot < 0) { vm_alloc_fail_trace("decommit-no-record", *BaseAddress, size, FreeType, 0); return STATUS_INVALID_PARAMETER; }
        base = (void *)myos_align_down64((uintptr_t)*BaseAddress, 0x1000);
        if (size == 0)
        {
            void *alloc_base = NULL;
            SIZE_T alloc_size = 0;
            if (!myos_query_private_allocation(base, &alloc_base, &alloc_size,
                                               NULL, NULL, NULL, NULL))
            { vm_alloc_fail_trace("decommit-query", base, size, FreeType, 0); return STATUS_INVALID_PARAMETER; }
            if (alloc_base != base) return MYOS_STATUS_FREE_VM_NOT_AT_BASE;     /* size 0 = the whole allocation, from its start */
            size = alloc_size;
        }
        else size += (uintptr_t)*BaseAddress - (uintptr_t)base;                 /* every page the range touches */
        size = myos_align_up64(size, 0x1000);
        if (!myos_private_range_pages(slot, base, size, NULL, NULL))
        {
            vm_alloc_fail_trace("decommit-range", base, size, FreeType, 0);
            { char _b[160]; snprintf(_b, sizeof(_b), "[NTDLL-VM]   record %d: base=%p size=0x%lx\n", slot,
                       myos_private_allocs[slot].base, (unsigned long)myos_private_allocs[slot].size); myos_print(_b); }
            return STATUS_INVALID_PARAMETER;
        }
        if (!myos_mmap(base, size, 0,
                       MYOS_MAP_FIXED | MYOS_MAP_DECOMMIT))
        { vm_alloc_fail_trace("decommit-mmap", base, size, FreeType, 0); return STATUS_UNSUCCESSFUL; }
        myos_private_update_pages(slot, base, size, 0, 0);
        *BaseAddress = base;
        if (RegionSize) *RegionSize = size;
    }

    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtProtectVirtualMemory — Change page protection
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtProtectVirtualMemory(
    HANDLE ProcessHandle,
    PVOID *BaseAddress,
    PSIZE_T RegionSize,
    ULONG NewProtect,
    PULONG OldProtect)
{
    vm_watch("NtProtectVirtualMemory", BaseAddress, RegionSize, NewProtect, __builtin_return_address(0));
    NewProtect &= ~MYOS_PAGE_ENCLAVE_NO_CHANGE;
    if (!myos_is_current_process_handle(ProcessHandle)) {
#ifndef MYOS_ARM64EC
        if (!myos_is_valid_private_protect(NewProtect)) return STATUS_INVALID_PAGE_PROTECTION;
        NewProtect &= ~MYOS_PAGE_TARGETS_INVALID;
        unsigned int flags = child_vm_data_flags(NewProtect);
#ifdef __x86_64__
        if (NewProtect == PAGE_WRITECOPY) flags = CHILD_VM_STUB_WRITE_COPY;
        if (NewProtect == 0x80 /* PAGE_EXECUTE_WRITECOPY */) flags = CHILD_VM_COMMIT_WRITE | CHILD_VM_EXEC;
#endif
        if (flags)
            return child_vm_status(child_vm_reservation(ProcessHandle, BaseAddress, RegionSize,
                                                        (uintptr_t)OldProtect, flags | CHILD_VM_PROTECT));
#endif
        return STATUS_INVALID_HANDLE;
    }

    if (!BaseAddress || !*BaseAddress || !RegionSize)
        return STATUS_INVALID_PARAMETER;

    if (*RegionSize == 0)
    {
        if (OldProtect) *OldProtect = PAGE_NOACCESS;
        return STATUS_SUCCESS;
    }
    if (!myos_is_valid_private_protect(NewProtect))
        return STATUS_INVALID_PAGE_PROTECTION;
#ifndef MYOS_ARM64EC
    if (myos_find_private_alloc_slot(*BaseAddress) < 0) {
        unsigned int flags = child_vm_data_flags(NewProtect);
        if (flags) {
            ULONG ignored_protect;
            PULONG old = OldProtect ? OldProtect : &ignored_protect;
            int rc = child_vm_change_own(BaseAddress, RegionSize, (uintptr_t)old, flags | CHILD_VM_PROTECT);
            if (rc != CHILD_VM_NOT_RESERVED && rc != CHILD_VM_CONFLICT) return child_vm_status(rc);
        }
    }
#endif
    NewProtect &= ~MYOS_PAGE_TARGETS_INVALID;
    myos_pe_neg_cache_drop();        /* a page the PE-header probe could not read may become readable */

    int prot = nt_prot_to_myos(NewProtect);
    void *base = (void *)myos_align_down64((uintptr_t)*BaseAddress, 0x1000);
    if ((NewProtect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
        myos_is_own_ntdll_code(base, myos_align_up64((uintptr_t)*BaseAddress + *RegionSize, 0x1000) - (uintptr_t)base))
    {
        /* A program makes ntdll's code writable to patch function entries (Detours-style hooking).
         * Refused until 2026-11-29 (see myos_is_own_ntdll_code); Microsoft Office's App-V layer
         * redirects every file and registry call that way and fails without it, and the Nt* exports
         * are system call stubs of Windows' shape, which such code knows how to patch.  The pages
         * are the process's own copy from the first write on (copy-on-write).
         * MYOS_NTDLL_CODE_RO=1 (environment or C:\MYOS\DEBUG.ENV) keeps the old refusal. */
        extern const char *myos_dbgenv(const char *key);
        static int ro = -1, said;
        if (ro < 0) {
            const char *e = myos_dbgenv("MYOS_NTDLL_CODE_RO");
            ro = (e && *e && *e != '0') ? 1 : 0;
        }
        if (ro) return STATUS_INVALID_PAGE_PROTECTION;
        /* The kernel maps one ntdll image into every process: writable means copy-on-write here,
         * or the patch of one process is in all of them (QEMU test: the others jumped into the
         * patching process's hook address and died). */
        prot |= MYOS_PROT_COW;
        if (__sync_add_and_fetch(&said, 1) <= 4) {
            char line[160];
            _snprintf(line, sizeof(line) - 1, "[NTDLL-VM] pid %d makes ntdll code writable at %p (+%u bytes, protection 0x%x; caller %p)\n",
                      (int)myos_get_pid(), *BaseAddress, (unsigned)*RegionSize, (unsigned)NewProtect, __builtin_return_address(0));
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    /* the range covers every page the caller's [addr, addr + size) touches: a 32-byte
     * IAT run that starts 16 bytes before a page boundary needs two pages (Wine's
     * import fixups of Notepad++ faulted on the second page, 2026-11-09) */
    SIZE_T size = myos_align_up64((uintptr_t)*BaseAddress + *RegionSize, 0x1000) - (uintptr_t)base;
    if (OldProtect)
    {
        uint32_t page_index = 0, page_count = 0;
        int image_view = myos_find_image_view_range(base, (uint32_t)size, &page_index, &page_count);
        if (image_view < 0 && myos_find_private_alloc_slot(base) < 0)
        {
            myos_ensure_module_view_for(base);
            image_view = myos_find_image_view_range(base, (uint32_t)size, &page_index, &page_count);
        }
        if (image_view >= 0 && page_index < myos_image_views[image_view].page_count)
            *OldProtect = myos_image_view_protect(image_view, (uintptr_t)base, NULL);
        else if (!myos_query_private_allocation(base, NULL, NULL, OldProtect, NULL, NULL, NULL))
            *OldProtect = PAGE_NOACCESS;
    }

    {
        int slot = myos_find_private_alloc_slot(base);
        if (slot >= 0)
        {
            if (!myos_private_range_pages(slot, base, size, NULL, NULL)) return STATUS_CONFLICTING_ADDRESSES;
            if (myos_is_writecopy(NewProtect)) return STATUS_INVALID_PAGE_PROTECTION;
            if (!myos_private_range_all_committed(slot, base, size))
                return STATUS_NOT_COMMITTED;
            if (myos_mprotect(base, size, (uint32_t)prot) < 0)
                return STATUS_UNSUCCESSFUL;
            myos_private_update_pages(slot, base, size, 1, NewProtect);
            *BaseAddress = base;
            *RegionSize = size;
            return STATUS_SUCCESS;
        }
    }

    {
        const int view = myos_find_mapped_view(base);
        if (view >= 0)
        {
            const myos_mapped_view_t *v = &myos_mapped_views[view];
            const uintptr_t at = (uintptr_t)base - (uintptr_t)v->base;
            if (at + size > ((v->size + 0xfff) & ~0xfffULL)) return STATUS_CONFLICTING_ADDRESSES;
            if (v->resv)            /* every page must have been committed */
            {
                int run = myos_fmap_commit(v->mapping_id, MYOS_FMAP_COMMIT_QUERY, (unsigned int)((v->section_offset + at) >> 12), (unsigned int)(size >> 12));
                if (run >= 0 && !((run & 1) && ((SIZE_T)(run >> 1) << 12) >= size)) return STATUS_NOT_COMMITTED;
            }
            if (OldProtect) *OldProtect = PAGE_NOACCESS;
            if (!((NewProtect & 0xff) & myos_prot_within(v->allocation_protect))) return STATUS_SECTION_PROTECTION;
            if (OldProtect) *OldProtect = myos_mapped_view_protect(view, (uintptr_t)base, NULL);
            if (myos_is_writecopy(NewProtect)) prot |= MYOS_PROT_COW;
            if (myos_mprotect(base, size, (uint32_t)prot) < 0) return STATUS_NO_MEMORY;
            *BaseAddress = base;
            *RegionSize = size;
            return STATUS_SUCCESS;
        }
    }

    int rc = myos_mprotect(base, size, (uint32_t)prot);
    if (rc >= 0)
    {
        /* like Windows: the caller gets the page-rounded range back (a loop that walks a
         * module page by page with the returned size spun forever on the old size:
         * Firefox's launcher after image-page protection started to succeed, 2026-11-09) */
        *BaseAddress = base;
        *RegionSize = size;
        uint32_t page_index = 0, page_count = 0;
        int image_view = myos_find_image_view_range(base, (uint32_t)size, &page_index, &page_count);
        if (image_view >= 0)
        {
            uint32_t limit = myos_image_views[image_view].page_count;
            for (uint32_t i = 0; i < page_count && (page_index + i) < limit; i++)
                myos_image_views[image_view].page_prot[page_index + i] = (USHORT)(NewProtect & 0x1ff);
        }
    }
    return (rc >= 0) ? STATUS_SUCCESS : STATUS_CONFLICTING_ADDRESSES;      /* nothing is there */
}

/* --------------------------------------------------------------------------
 * NtQueryVirtualMemory — Query memory information (simplified)
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtGetWriteWatch(
    HANDLE ProcessHandle,
    ULONG Flags,
    PVOID BaseAddress,
    SIZE_T RegionSize,
    PVOID *UserAddresses,
    PULONG_PTR Count,
    PULONG Granularity)
{
    uintptr_t base, end, page;
    ULONG_PTR max_count, pos = 0;
    int slot;
    myos_private_alloc_t *alloc;

    if (!myos_is_current_process_handle(ProcessHandle))
        return STATUS_INVALID_HANDLE;

    if (!Count || !Granularity) return STATUS_ACCESS_VIOLATION;
    if (!myos_virtual_user_range_mapped(Count, sizeof(*Count)) ||
        !myos_virtual_user_range_mapped(Granularity, sizeof(*Granularity)))
        return STATUS_ACCESS_VIOLATION;

    max_count = *(volatile ULONG_PTR *)Count;
    if (!max_count || !RegionSize) return STATUS_INVALID_PARAMETER;
    if (!UserAddresses) return STATUS_ACCESS_VIOLATION;
    if (Flags & ~WRITE_WATCH_FLAG_RESET) return STATUS_INVALID_PARAMETER;
    if (max_count > SIZE_MAX / sizeof(*UserAddresses)) return STATUS_ACCESS_VIOLATION;
    if (!myos_virtual_user_range_mapped(UserAddresses, (size_t)max_count * sizeof(*UserAddresses)))
        return STATUS_ACCESS_VIOLATION;

    base = myos_align_down64((uintptr_t)BaseAddress, 0x1000);
    end = myos_align_up64((uintptr_t)BaseAddress + RegionSize, 0x1000);
    if (end <= base) return STATUS_INVALID_PARAMETER;

    slot = myos_find_private_alloc_slot((void *)base);
    if (!myos_private_write_watch_range(slot, (void *)base, end - base, NULL, NULL))
        return STATUS_INVALID_PARAMETER;

    alloc = &myos_private_allocs[slot];
    for (page = base; page < end && pos < max_count; page += 0x1000)
    {
        uint32_t page_index = (uint32_t)(((page - (uintptr_t)alloc->base) >> 12));
        uint64_t page_flags;

        if (page_index >= alloc->page_count || !alloc->committed[page_index]) continue;
        page_flags = myos_vmm_get_page_flags((uint64_t)page);
        if (!(page_flags & MYOS_PTE_DIRTY)) continue;
        UserAddresses[pos++] = (PVOID)page;
        /* Only what is told of is forgotten, at once.  The whole range used to be reset at the end: whatever another thread wrote in between into a page that had been clean when it was looked at was
         * never told, and the collectors of .NET that work beside the program threw objects away that were in use (a program for Windows 10 started with an empty window, one time in three;
         * build/apptest/apps/wwrace.c). */
        if (Flags & WRITE_WATCH_FLAG_RESET) myos_vmm_clear_dirty((uint64_t)page);
    }

    *Count = pos;
    *Granularity = 0x1000;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtResetWriteWatch(
    HANDLE ProcessHandle,
    PVOID BaseAddress,
    SIZE_T RegionSize)
{
    uintptr_t base, end;
    int slot;

    if (!myos_is_current_process_handle(ProcessHandle))
        return STATUS_INVALID_HANDLE;
    if (!RegionSize) return STATUS_INVALID_PARAMETER;

    base = myos_align_down64((uintptr_t)BaseAddress, 0x1000);
    end = myos_align_up64((uintptr_t)BaseAddress + RegionSize, 0x1000);
    if (end <= base) return STATUS_INVALID_PARAMETER;

    slot = myos_find_private_alloc_slot((void *)base);
    if (!myos_private_write_watch_range(slot, (void *)base, end - base, NULL, NULL))
        return STATUS_INVALID_PARAMETER;

    myos_private_reset_write_watch_committed_range(slot, (void *)base, end - base);
    return STATUS_SUCCESS;
}

typedef struct _MEMORY_BASIC_INFORMATION {
    PVOID  BaseAddress;
    PVOID  AllocationBase;
    ULONG  AllocationProtect;
    SIZE_T RegionSize;
    ULONG  State;
    ULONG  Protect;
    ULONG  Type;
} MEMORY_BASIC_INFORMATION;

typedef uint64_t unixlib_handle_t;
typedef NTSTATUS (__attribute__((stdcall)) *wine_unix_lib_init_fn)(void);
extern void * __attribute__((stdcall)) RtlFindExportedRoutineByName(void *ImageBase, const char *Name);
extern NTSTATUS __attribute__((stdcall)) LdrLoadDll(const WCHAR *path_name, ULONG *flags,
                                                    const UNICODE_STRING *libname, HANDLE *hmod);
extern int __attribute__((stdcall)) KeAddSystemServiceTable(ULONG_PTR *funcs, ULONG_PTR *counters,
                                                            ULONG limit, unsigned char *arguments, ULONG index);
extern void __attribute__((stdcall)) ntdll_add_syscall_debug_info(unsigned int idx, const char **syscall_names,
                                                                  const char **user_names);

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

static ULONG_PTR myos_win32u_syscalls[] =
{
#define SYSCALL_ENTRY(id,name,args) 0,
    ALL_SYSCALLS
#undef SYSCALL_ENTRY
};

static unsigned char myos_win32u_arguments[] =
{
#define SYSCALL_ENTRY(id,name,args) args,
    ALL_SYSCALLS
#undef SYSCALL_ENTRY
};

static const char *myos_win32u_syscall_names[] =
{
#define SYSCALL_ENTRY(id,name,args) #name,
    ALL_SYSCALLS
#undef SYSCALL_ENTRY
};

static const char *myos_win32u_usercall_names[] = { NULL };

#define MYOS_WIN32U_RAW_ID_NtGdiCreateCompatibleDC 0x10ae
#define MYOS_WIN32U_RAW_ID_NtGdiGetDeviceCaps 0x11f4
#define MYOS_WIN32U_RAW_ID_NtGdiOpenDCW 0x1246
#define MYOS_WIN32U_RAW_ID_NtUserGetDpiForMonitor 0x13f7
#define MYOS_WIN32U_RAW_ID_NtUserGetIconSize 0x1404
#define MYOS_WIN32U_RAW_ID_NtUserGetProcessDpiAwarenessContext 0x1435
#define MYOS_WIN32U_RAW_ID_NtUserGetSystemDpiForProcess 0x144b
#define MYOS_WIN32U_RAW_ID_NtUserInitializeClientPfnArrays 0x147a
#define MYOS_WIN32U_RAW_ID_NtUserSetCursor 0x1546
#define MYOS_WIN32U_RAW_ID_NtUserSetCursorIconData 0x1548
#define MYOS_WIN32U_RAW_ID_NtUserSetProcessDpiAwarenessContext 0x1577
#define MYOS_WIN32U_RAW_ID_NtUserCallOneParam 0x133d
#define MYOS_WIN32U_RAW_ID_NtUserDestroyCursor 0x137f
#define MYOS_WIN32U_RAW_ID_NtUserFindExistingCursorIcon 0x13c5
#define MYOS_WIN32U_RAW_ID_NtUserGetCursor 0x13e7

#define MYOS_WIN32U_ORD_NtUserCallOneParam \
    (MYOS_WIN32U_RAW_ID_NtUserCallOneParam & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserDestroyCursor \
    (MYOS_WIN32U_RAW_ID_NtUserDestroyCursor & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserFindExistingCursorIcon \
    (MYOS_WIN32U_RAW_ID_NtUserFindExistingCursorIcon & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserGetCursor \
    (MYOS_WIN32U_RAW_ID_NtUserGetCursor & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserGetDpiForMonitor \
    (MYOS_WIN32U_RAW_ID_NtUserGetDpiForMonitor & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserGetIconSize \
    (MYOS_WIN32U_RAW_ID_NtUserGetIconSize & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserGetProcessDpiAwarenessContext \
    (MYOS_WIN32U_RAW_ID_NtUserGetProcessDpiAwarenessContext & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserGetSystemDpiForProcess \
    (MYOS_WIN32U_RAW_ID_NtUserGetSystemDpiForProcess & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserInitializeClientPfnArrays \
    (MYOS_WIN32U_RAW_ID_NtUserInitializeClientPfnArrays & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserSetCursor \
    (MYOS_WIN32U_RAW_ID_NtUserSetCursor & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserSetCursorIconData \
    (MYOS_WIN32U_RAW_ID_NtUserSetCursorIconData & 0x0fff)
#define MYOS_WIN32U_ORD_NtUserSetProcessDpiAwarenessContext \
    (MYOS_WIN32U_RAW_ID_NtUserSetProcessDpiAwarenessContext & 0x0fff)
#define MYOS_WIN32U_ORD_NtGdiCreateCompatibleDC \
    (MYOS_WIN32U_RAW_ID_NtGdiCreateCompatibleDC & 0x0fff)
#define MYOS_WIN32U_ORD_NtGdiGetDeviceCaps \
    (MYOS_WIN32U_RAW_ID_NtGdiGetDeviceCaps & 0x0fff)
#define MYOS_WIN32U_ORD_NtGdiOpenDCW \
    (MYOS_WIN32U_RAW_ID_NtGdiOpenDCW & 0x0fff)

typedef void *HINSTANCE;
typedef HANDLE HMONITOR;
typedef unsigned int UINT;
typedef intptr_t LONG_PTR;
typedef void (*myos_ntuser_client_func_ptr[sizeof(uint64_t) / sizeof(void *)])(void);

#define MYOS_USER_DEFAULT_SCREEN_DPI 96u
#define MYOS_NTUSER_DPI_SYSTEM_AWARE_CONTEXT ((LONG)0x00006011)

static const myos_ntuser_client_func_ptr *myos_client_procsA;
static const myos_ntuser_client_func_ptr *myos_client_procsW;
static const myos_ntuser_client_func_ptr *myos_client_workers;
static HINSTANCE myos_user32_module;
static LONG myos_process_dpi_awareness_context = MYOS_NTUSER_DPI_SYSTEM_AWARE_CONTEXT;

#define MYOS_CURSOR_SLOTS 64
#define MYOS_CURSOR_HANDLE_BASE 0x70000u
#define MYOS_GDI_DC_HANDLE_BASE 0x71000u
#define MYOS_GDI_DC_SLOTS 32

/* ---- Wine GDI Shared Handle Table (mirrors Wine's ntgdi.h) ---- */
#define GDI_MAX_HANDLE_COUNT  0x10000   /* 65536 entries */
#define GDI_FIRST_HANDLE      32        /* first allocatable index */
#define NTGDI_HANDLE_TYPE_SHIFT 16

/* GDI object types (ExtType values, shifted left by 16 in handles) */
#define NTGDI_OBJ_DC     0x01
#define NTGDI_OBJ_MEMDC  0x41

typedef struct _GDI_HANDLE_ENTRY {
    ULONGLONG Object;          /* 0x00: pointer to gdi_obj_header (kernel-side) */
    union {                 /* 0x08 */
        struct {
            USHORT ProcessId;
            USHORT LockCount;
        };
        ULONG OwnerValue;
    } Owner;
    union {                 /* 0x0C */
        struct {
            UCHAR ExtType;      /* 0x0C: 7-bit type + 1-bit stock flag */
            UCHAR Generation;   /* 0x0D: generation counter */
        };
        USHORT Unique;          /* 0x0C: combined (for handle encoding) */
    };
    UCHAR Type;             /* 0x0E: low 5 bits of ExtType */
    UCHAR Flags;            /* 0x0F */
    ULONGLONG UserPointer;     /* 0x10: client-side pointer (DC_ATTR* for DCs) */
} GDI_HANDLE_ENTRY;         /* sizeof = 0x18 (24 bytes) */

typedef struct _GDI_SHARED_MEMORY {
    GDI_HANDLE_ENTRY Handles[GDI_MAX_HANDLE_COUNT];
} GDI_SHARED_MEMORY;       /* sizeof = 24 * 65536 = 1,572,864 bytes */

static GDI_SHARED_MEMORY *myos_gdi_shared;
static UINT myos_gdi_next_unused = GDI_FIRST_HANDLE;

/* PEB offset for GdiSharedHandleTable (x86_64) */
#define PEB_GDI_SHARED_HANDLE_TABLE_OFFSET 0xF8

enum
{
    MYOS_GDI_HORZRES    = 8,
    MYOS_GDI_VERTRES    = 10,
    MYOS_GDI_LOGPIXELSX = 88,
    MYOS_GDI_LOGPIXELSY = 90,
    MYOS_GDI_DESKTOPHORZRES = 118,
    MYOS_GDI_DESKTOPVERTRES = 117,
};

typedef struct myos_cursor_slot
{
    UINT used;
    UINT is_icon;
    LONG width;
    LONG height;
} myos_cursor_slot;

static myos_cursor_slot myos_cursor_slots[MYOS_CURSOR_SLOTS];
static HANDLE myos_current_cursor;
static unsigned char myos_gdi_dc_slots[MYOS_GDI_DC_SLOTS];

enum
{
    MYOS_NtUserCallOneParam_CreateCursorIcon = 0,
    MYOS_NtUserCallOneParam_EnableDC,
    MYOS_NtUserCallOneParam_EnableThunkLock,
    MYOS_NtUserCallOneParam_GetIconParam,
    MYOS_NtUserCallOneParam_GetMenuItemCount,
    MYOS_NtUserCallOneParam_GetPrimaryMonitorRect,
    MYOS_NtUserCallOneParam_GetSysColor,
    MYOS_NtUserCallOneParam_GetSysColorBrush,
    MYOS_NtUserCallOneParam_GetSysColorPen,
    MYOS_NtUserCallOneParam_GetSystemMetrics,
    MYOS_NtUserCallOneParam_GetVirtualScreenRect,
    MYOS_NtUserCallOneParam_SetKeyboardAutoRepeat,
    MYOS_NtUserCallOneParam_SetThreadDpiAwarenessContext,
    MYOS_NtUserCallOneParam_D3DKMTOpenAdapterFromGdiDisplayName,
    MYOS_NtUserCallOneParam_GetAsyncKeyboardState,
    MYOS_NtUserCallOneParam_GetDeskPattern,
};

enum
{
    MYOS_SM_CXICON   = 11,
    MYOS_SM_CYICON   = 12,
    MYOS_SM_CXCURSOR = 13,
    MYOS_SM_CYCURSOR = 14,
    MYOS_SM_CXSMICON = 49,
    MYOS_SM_CYSMICON = 50,
};

/* Allocate the GDI shared handle table and store in PEB->GdiSharedHandleTable.
 * This replicates Wine's init_gdi_shared() from win32u/gdiobj.c which normally
 * runs on the Unix side (win32u.so) and never executes on MyOS. */
static void myos_init_gdi_shared_memory(void)
{
    SIZE_T size = sizeof(GDI_SHARED_MEMORY);
    PVOID addr = NULL;
    NTSTATUS status;
    UCHAR *peb;

    if (myos_gdi_shared) return;  /* already initialized */

    status = NtAllocateVirtualMemory((HANDLE)(LONG_PTR)-1, &addr, 0, &size,
                                     0x3000 /* MEM_RESERVE|MEM_COMMIT */,
                                     0x04   /* PAGE_READWRITE */);
    if (status != 0 || !addr)
    {
        DbgPrint("[NTDLL-WINE] GDI shared memory alloc FAILED status=0x%lx\n",
                 (unsigned long)status);
        return;
    }

    myos_gdi_shared = (GDI_SHARED_MEMORY *)addr;
    myos_gdi_next_unused = GDI_FIRST_HANDLE;

    /* Store in PEB->GdiSharedHandleTable (offset 0xF8 on x86_64) */
    peb = (UCHAR *)(ULONG_PTR)(*(ULONGLONG *)((UCHAR *)NtCurrentTeb() + 0x60));
    if (peb)
        *(ULONGLONG *)(peb + PEB_GDI_SHARED_HANDLE_TABLE_OFFSET) = (ULONGLONG)(ULONG_PTR)addr;

    DbgPrint("[NTDLL-WINE] GDI shared memory at %p (%lu bytes), PEB+0xF8 set\n",
             addr, (unsigned long)size);
}

/* Allocate a GDI handle in the shared table.  Returns encoded HGDIOBJ. */
static HANDLE myos_alloc_gdi_handle(UCHAR ext_type)
{
    GDI_HANDLE_ENTRY *entry;
    UINT idx;

    if (!myos_gdi_shared) return 0;

    if (myos_gdi_next_unused >= GDI_MAX_HANDLE_COUNT) return 0;
    idx = myos_gdi_next_unused++;
    entry = &myos_gdi_shared->Handles[idx];

    entry->Object = 0;              /* no kernel object */
    entry->Owner.OwnerValue = 0;
    entry->ExtType = ext_type;
    entry->Generation = 1;
    entry->Type = ext_type & 0x1f;  /* low 5 bits */
    entry->Flags = 0;
    entry->UserPointer = 0;         /* no DC_ATTR yet */

    /* Handle = index | (Unique << 16) */
    return (HANDLE)(ULONG_PTR)(idx | ((UINT)entry->Unique << NTGDI_HANDLE_TYPE_SHIFT));
}

static HANDLE myos_cursor_make_handle(UINT slot)
{
    return (HANDLE)(uintptr_t)(MYOS_CURSOR_HANDLE_BASE + slot);
}

static HANDLE myos_gdi_dc_make_handle(UINT slot)
{
    return (HANDLE)(uintptr_t)(MYOS_GDI_DC_HANDLE_BASE + slot);
}

static UINT myos_cursor_handle_to_slot(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;
    if (value < MYOS_CURSOR_HANDLE_BASE) return MYOS_CURSOR_SLOTS;
    value -= MYOS_CURSOR_HANDLE_BASE;
    if (value >= MYOS_CURSOR_SLOTS) return MYOS_CURSOR_SLOTS;
    return (UINT)value;
}

static UINT myos_gdi_dc_handle_to_slot(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;
    if (value < MYOS_GDI_DC_HANDLE_BASE) return MYOS_GDI_DC_SLOTS;
    value -= MYOS_GDI_DC_HANDLE_BASE;
    if (value >= MYOS_GDI_DC_SLOTS) return MYOS_GDI_DC_SLOTS;
    return (UINT)value;
}

static HANDLE __stdcall myos_win32u_open_dc(void *device, const void *devmode, void *output,
                                            ULONG type, BOOL is_display, HANDLE hspool,
                                            void *driver_info, void *pdev)
{
    HANDLE ret;

    DBG_ENTER("NTDLL-WINE", "NtGdiOpenDCW-myos");
    DBG_ARG_HEX("device", device);
    DBG_SEP(); DBG_ARG_HEX("devmode", devmode);
    DBG_SEP(); DBG_ARG_HEX("output", output);
    DBG_SEP(); DBG_ARG_UINT("type", type);
    DBG_SEP(); DBG_ARG_BOOL("is_display", is_display);
    DBG_SEP(); DBG_ARG_HEX("hspool", hspool);
    DBG_SEP(); DBG_ARG_HEX("driver_info", driver_info);
    DBG_SEP(); DBG_ARG_HEX("pdev", pdev);
    DBG_END_ARGS();

    ret = myos_alloc_gdi_handle(is_display ? NTGDI_OBJ_DC : NTGDI_OBJ_MEMDC);
    DbgPrint("[NTDLL-WINE] NtGdiOpenDCW-myos → handle=%p\n", ret);
    return ret;
}

static HANDLE __stdcall myos_win32u_create_compatible_dc(HANDLE hdc)
{
    HANDLE ret;

    DBG_ENTER("NTDLL-WINE", "NtGdiCreateCompatibleDC-myos");
    DBG_ARG_HEX("hdc", hdc);
    DBG_END_ARGS();

    ret = myos_alloc_gdi_handle(NTGDI_OBJ_MEMDC);
    DbgPrint("[NTDLL-WINE] NtGdiCreateCompatibleDC-myos → handle=%p\n", ret);
    return ret;
}

static BOOL myos_gdi_handle_valid(HANDLE hdc)
{
    UINT idx = (UINT)(ULONG_PTR)hdc & 0xFFFF;
    if (!myos_gdi_shared || idx >= GDI_MAX_HANDLE_COUNT) return FALSE;
    return myos_gdi_shared->Handles[idx].Type != 0;
}

static int __stdcall myos_win32u_get_device_caps(HANDLE hdc, int cap)
{
    if (!myos_gdi_handle_valid(hdc))
    {
        DBG_ENTER("NTDLL-WINE", "NtGdiGetDeviceCaps-myos-invalid");
        DBG_ARG_HEX("hdc", hdc);
        DBG_SEP(); DBG_ARG_INT("cap", cap);
        DBG_END_ARGS();
        return 0;
    }

    switch (cap)
    {
    case MYOS_GDI_HORZRES:
    case MYOS_GDI_DESKTOPHORZRES:
        return (int)myos_gfx_width();
    case MYOS_GDI_VERTRES:
    case MYOS_GDI_DESKTOPVERTRES:
        return (int)myos_gfx_height();
    case MYOS_GDI_LOGPIXELSX:
    case MYOS_GDI_LOGPIXELSY:
        return 96;
    default:
        DBG_ENTER("NTDLL-WINE", "NtGdiGetDeviceCaps-myos");
        DBG_ARG_HEX("hdc", hdc);
        DBG_SEP(); DBG_ARG_INT("cap", cap);
        DBG_END_ARGS();
        return 0;
    }
}

static HANDLE __stdcall myos_win32u_call_one_param(ULONG_PTR arg, ULONG code)
{
    UINT i;

    DBG_ENTER("NTDLL-WINE", "NtUserCallOneParam-myos");
    DBG_ARG_HEX("arg", arg);
    DBG_SEP(); DBG_ARG_UINT("code", code);
    DBG_END_ARGS();

    switch (code)
    {
    case MYOS_NtUserCallOneParam_CreateCursorIcon:
        for (i = 0; i < MYOS_CURSOR_SLOTS; i++)
        {
            if (!myos_cursor_slots[i].used)
            {
                myos_cursor_slots[i].used = 1;
                myos_cursor_slots[i].is_icon = !!arg;
                myos_cursor_slots[i].width = 32;
                myos_cursor_slots[i].height = 32;
                return myos_cursor_make_handle(i);
            }
        }
        return 0;

    case MYOS_NtUserCallOneParam_GetSystemMetrics:
        switch ((int)arg)
        {
        case MYOS_SM_CXICON:
        case MYOS_SM_CYICON:
        case MYOS_SM_CXCURSOR:
        case MYOS_SM_CYCURSOR:
            return (HANDLE)(uintptr_t)32;
        case MYOS_SM_CXSMICON:
        case MYOS_SM_CYSMICON:
            return (HANDLE)(uintptr_t)16;
        default:
            return 0;
        }

    default:
        DBG_ENTER("NTDLL-WINE", "NtUserCallOneParam-unhandled");
        DBG_ARG_UINT("code", code);
        DBG_END_ARGS();
        return 0;
    }
}

static BOOL __stdcall myos_win32u_destroy_cursor(HANDLE cursor, ULONG arg)
{
    UINT slot = myos_cursor_handle_to_slot(cursor);
    (void)arg;
    if (slot < MYOS_CURSOR_SLOTS)
        memset(&myos_cursor_slots[slot], 0, sizeof(myos_cursor_slots[slot]));
    return TRUE;
}

static HANDLE __stdcall myos_win32u_find_existing_cursor_icon(void *module, void *res_name, void *desc)
{
    DBG_ENTER("NTDLL-WINE", "NtUserFindExistingCursorIcon-myos");
    DBG_ARG_HEX("module", module);
    DBG_SEP(); DBG_ARG_HEX("res_name", res_name);
    DBG_SEP(); DBG_ARG_HEX("desc", desc);
    DBG_END_ARGS();
    return 0;
}

static HANDLE __stdcall myos_win32u_get_cursor(void)
{
    return myos_current_cursor;
}

static BOOL __stdcall myos_win32u_get_icon_size(HANDLE handle, UINT step, LONG *width, LONG *height)
{
    UINT slot = myos_cursor_handle_to_slot(handle);
    (void)step;
    if (slot >= MYOS_CURSOR_SLOTS || !myos_cursor_slots[slot].used) return FALSE;
    if (width) *width = myos_cursor_slots[slot].width;
    if (height) *height = myos_cursor_slots[slot].height;
    return TRUE;
}

static HANDLE __stdcall myos_win32u_set_cursor(HANDLE cursor)
{
    HANDLE previous = myos_current_cursor;
    myos_current_cursor = cursor;
    return previous;
}

static BOOL __stdcall myos_win32u_set_cursor_icon_data(HANDLE cursor, void *module, void *res_name, void *desc)
{
    UINT slot = myos_cursor_handle_to_slot(cursor);

    DBG_ENTER("NTDLL-WINE", "NtUserSetCursorIconData-myos");
    DBG_ARG_HEX("cursor", cursor);
    DBG_SEP(); DBG_ARG_HEX("module", module);
    DBG_SEP(); DBG_ARG_HEX("res_name", res_name);
    DBG_SEP(); DBG_ARG_HEX("desc", desc);
    DBG_END_ARGS();

    if (slot >= MYOS_CURSOR_SLOTS || !myos_cursor_slots[slot].used) return FALSE;
    myos_cursor_slots[slot].width = 32;
    myos_cursor_slots[slot].height = 32;
    return TRUE;
}

static ULONG __stdcall myos_win32u_get_system_dpi_for_process(HANDLE process)
{
    DBG_ENTER("NTDLL-WINE", "NtUserGetSystemDpiForProcess-myos");
    DBG_ARG_HEX("process", process);
    DBG_END_ARGS();
    return MYOS_USER_DEFAULT_SCREEN_DPI;
}

static LONG_PTR __stdcall myos_win32u_get_process_dpi_awareness_context(HANDLE process)
{
    DBG_ENTER("NTDLL-WINE", "NtUserGetProcessDpiAwarenessContext-myos");
    DBG_ARG_HEX("process", process);
    DBG_SEP(); DBG_ARG_HEX("context", myos_process_dpi_awareness_context);
    DBG_END_ARGS();
    return myos_process_dpi_awareness_context;
}

static BOOL __stdcall myos_win32u_get_dpi_for_monitor(HMONITOR monitor, UINT type, UINT *x, UINT *y)
{
    if (x) *x = MYOS_USER_DEFAULT_SCREEN_DPI;
    if (y) *y = MYOS_USER_DEFAULT_SCREEN_DPI;

    DBG_ENTER("NTDLL-WINE", "NtUserGetDpiForMonitor-myos");
    DBG_ARG_HEX("monitor", monitor);
    DBG_SEP(); DBG_ARG_UINT("type", type);
    DBG_SEP(); DBG_ARG_HEX("x", x);
    DBG_SEP(); DBG_ARG_HEX("y", y);
    DBG_END_ARGS();
    return TRUE;
}

static BOOL __stdcall myos_win32u_set_process_dpi_awareness_context(LONG_PTR context, ULONG unknown)
{
    if (!context) return FALSE;
    myos_process_dpi_awareness_context = (LONG)context;

    DBG_ENTER("NTDLL-WINE", "NtUserSetProcessDpiAwarenessContext-myos");
    DBG_ARG_HEX("context", context);
    DBG_SEP(); DBG_ARG_HEX("unknown", unknown);
    DBG_END_ARGS();
    return TRUE;
}

static NTSTATUS __stdcall myos_win32u_initialize_client_pfn_arrays(
    const myos_ntuser_client_func_ptr *client_procsA,
    const myos_ntuser_client_func_ptr *client_procsW,
    const myos_ntuser_client_func_ptr *client_workers,
    HINSTANCE user_module)
{
    myos_client_procsA = client_procsA;
    myos_client_procsW = client_procsW;
    myos_client_workers = client_workers;
    myos_user32_module = user_module;

    DBG_ENTER("NTDLL-WINE", "NtUserInitializeClientPfnArrays-myos");
    DBG_ARG_HEX("client_procsA", client_procsA);
    DBG_SEP(); DBG_ARG_HEX("client_procsW", client_procsW);
    DBG_SEP(); DBG_ARG_HEX("client_workers", client_workers);
    DBG_SEP(); DBG_ARG_HEX("user_module", user_module);
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

static NTSTATUS __stdcall wine_syscall_not_implemented(void)
{
    void *ret_addr = __builtin_return_address(0);
    char buf[120];
#if defined(__aarch64__)
    /* the ARM64 dispatcher branches here with the syscall id still in x8 */
    register unsigned long id_x8 __asm__("x8");
    __asm__ volatile("" : "=r"(id_x8));
    snprintf(buf, sizeof(buf), "[WINE-STUB] unimpl syscall id=0x%lx caller=%p\n", id_x8, ret_addr);
    myos_print(buf);
#else
    snprintf(buf, sizeof(buf), "[WINE-STUB] unimpl syscall caller=%p\n", ret_addr);
    myos_wine_debug_print(buf);
#endif
    return (NTSTATUS)0xC0000002; /* STATUS_NOT_IMPLEMENTED */
}

static NTSTATUS myos_wine_register_win32u_syscalls(void *module)
{
    size_t i;
    void *sample;

    sample = RtlFindExportedRoutineByName(module, "NtGdiCreateSolidBrush");
    if (!sample) sample = RtlFindExportedRoutineByName(module, "NtUserCreateWindowEx");
    if (!sample) return STATUS_ENTRYPOINT_NOT_FOUND;

    /* Initialize GDI shared handle table (replicates Wine's init_gdi_shared
     * which normally runs on the Unix side in win32u.so). */
    myos_init_gdi_shared_memory();

    /* Pre-fill all entries with a generic stub that returns STATUS_NOT_IMPLEMENTED.
     * This way the kernel always finds a valid function pointer and never hits
     * the "MISSING" path.  Real implementations overwrite these below. */
    for (i = 0; i < ARRAY_SIZE(myos_win32u_syscalls); i++)
        myos_win32u_syscalls[i] = (ULONG_PTR)wine_syscall_not_implemented;

    /* Try to load WIN32U_MYOS.DLL which contains real Wine win32u
     * implementations (not syscall stubs).  Resolve each exported function
     * and store its address in the service table so the syscall dispatcher
     * jumps directly to the real code. */
    {
        static const WCHAR w32u_myos_name[] = { 'W','I','N','3','2','U','_','M','Y','O','S','.','D','L','L',0 };
        UNICODE_STRING us;
        HANDLE w32u_myos_mod = NULL;
        ULONG resolved = 0;

        us.Buffer = (WCHAR *)w32u_myos_name;
        us.Length = sizeof(w32u_myos_name) - sizeof(WCHAR);
        us.MaximumLength = sizeof(w32u_myos_name);

        if (NT_SUCCESS(LdrLoadDll(NULL, NULL, &us, &w32u_myos_mod)) && w32u_myos_mod)
        {
            /* Iterate ALL_SYSCALLS and resolve each name from win32u_myos.dll */
            static const struct { ULONG id; const char *name; } w32u_entries[] = {
#define SYSCALL_ENTRY(id,name,args) { id, #name },
                ALL_SYSCALLS
#undef SYSCALL_ENTRY
            };

            for (i = 0; i < ARRAY_SIZE(w32u_entries); i++)
            {
                ULONG ordinal = w32u_entries[i].id & 0x0fff;
                void *func = RtlFindExportedRoutineByName(w32u_myos_mod, w32u_entries[i].name);
#ifdef MYOS_ARM64EC
                {   /* the export is an x86-64 thunk; the dispatcher branches to the function */
                    extern void *myos_ec_redirect_in(void *module, void *ptr);
                    func = myos_ec_redirect_in(w32u_myos_mod, func);
                }
#endif
                if (func && ordinal < ARRAY_SIZE(myos_win32u_syscalls))
                {
                    myos_win32u_syscalls[ordinal] = (ULONG_PTR)func;
                    resolved++;
                }
            }

            {
                ULONG unresolved_ntgdi = 0, unresolved_ntuser = 0;
                for (i = 0; i < ARRAY_SIZE(w32u_entries); i++) {
                    ULONG ord = w32u_entries[i].id & 0x0fff;
                    if (ord < ARRAY_SIZE(myos_win32u_syscalls)
                        && myos_win32u_syscalls[ord] == (ULONG_PTR)wine_syscall_not_implemented) {
                        if (w32u_entries[i].name[0] == 'N' && w32u_entries[i].name[2] == 'G')
                            unresolved_ntgdi++;
                        else if (w32u_entries[i].name[0] == 'N' && w32u_entries[i].name[2] == 'U')
                            unresolved_ntuser++;
                    }
                }
    #if defined(__aarch64__)
            { char rb[96]; snprintf(rb, sizeof(rb), "[NTDLL-WINE-ARM] win32u_myos.dll syscalls resolved: %lu/%lu\n",
                                    (unsigned long)resolved, (unsigned long)ARRAY_SIZE(w32u_entries)); myos_print(rb); }
#endif
            DbgPrint("[NTDLL-WINE] win32u_myos.dll loaded: %lu/%lu syscalls resolved"
                         " (%lu NtGdi + %lu NtUser unresolved, stubbed)\n",
                         (unsigned long)resolved, (unsigned long)ARRAY_SIZE(w32u_entries),
                         (unsigned long)unresolved_ntgdi, (unsigned long)unresolved_ntuser);
            }
        }
        else
        {
            DbgPrint("[NTDLL-WINE] WIN32U_MYOS.DLL not found (using individual shims + stubs)\n");
        }
    }

    /* Fallback: hand-crafted shims for functions not in win32u_myos.dll.
     * Only overwrite if the slot still holds the generic stub. */
#define SHIM_IF_STUB(ord, func) \
    if ((ord) < ARRAY_SIZE(myos_win32u_syscalls) \
        && myos_win32u_syscalls[(ord)] == (ULONG_PTR)wine_syscall_not_implemented) \
        myos_win32u_syscalls[(ord)] = (ULONG_PTR)(func)

    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserGetDpiForMonitor, myos_win32u_get_dpi_for_monitor);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtGdiCreateCompatibleDC, myos_win32u_create_compatible_dc);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtGdiGetDeviceCaps, myos_win32u_get_device_caps);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtGdiOpenDCW, myos_win32u_open_dc);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserGetIconSize, myos_win32u_get_icon_size);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserGetProcessDpiAwarenessContext, myos_win32u_get_process_dpi_awareness_context);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserGetSystemDpiForProcess, myos_win32u_get_system_dpi_for_process);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserCallOneParam, myos_win32u_call_one_param);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserDestroyCursor, myos_win32u_destroy_cursor);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserFindExistingCursorIcon, myos_win32u_find_existing_cursor_icon);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserGetCursor, myos_win32u_get_cursor);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserInitializeClientPfnArrays, myos_win32u_initialize_client_pfn_arrays);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserSetCursor, myos_win32u_set_cursor);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserSetCursorIconData, myos_win32u_set_cursor_icon_data);
    SHIM_IF_STUB(MYOS_WIN32U_ORD_NtUserSetProcessDpiAwarenessContext, myos_win32u_set_process_dpi_awareness_context);
#undef SHIM_IF_STUB

    if (!KeAddSystemServiceTable(myos_win32u_syscalls, NULL, (ULONG)ARRAY_SIZE(myos_win32u_syscalls),
                                 myos_win32u_arguments, 1))
        return STATUS_UNSUCCESSFUL;

    ntdll_add_syscall_debug_info(1, myos_win32u_syscall_names, myos_win32u_usercall_names);
    DBG_ENTER("NTDLL-WINE", "win32u-syscalls");
    DBG_ARG_HEX("module", module);
    DBG_SEP(); DBG_ARG_HEX("sample", sample);
    DBG_SEP(); DBG_ARG_UINT("count", ARRAY_SIZE(myos_win32u_syscalls));
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

/* Generic unix libraries: handle == address of the module's exported
 * __wine_unix_call_funcs[] table (see myos_wine_init_unixlib_for_module).
 * The dispatcher asks here whether a handle is such a table. */
#define MYOS_GENERIC_UNIXLIB_MAX 32
static const void *myos_generic_unixlibs[MYOS_GENERIC_UNIXLIB_MAX];
static int myos_generic_unixlib_count;

void myos_generic_unixlib_register(const void *funcs)
{
    int i;
    for (i = 0; i < myos_generic_unixlib_count; i++)
        if (myos_generic_unixlibs[i] == funcs) return;
    if (myos_generic_unixlib_count < MYOS_GENERIC_UNIXLIB_MAX)
        myos_generic_unixlibs[myos_generic_unixlib_count++] = funcs;
}

int myos_generic_unixlib_is_handle(const void *handle)
{
    int i;
    for (i = 0; i < myos_generic_unixlib_count; i++)
        if (myos_generic_unixlibs[i] == handle) return 1;
    return 0;
}

static NTSTATUS myos_wine_init_unixlib_for_module(void *module, unixlib_handle_t *handle_out)
{
    wine_unix_lib_init_fn init;
    NTSTATUS status = STATUS_SUCCESS;
    unixlib_handle_t handle;

    if (!module) return STATUS_INVALID_PARAMETER;

    {
        /* ws2_32.dll: its Unix side (getaddrinfo & co) is served by ntdll_myos_afd.c */
        extern int ntdll_afd_module_is_ws2_32(void *module);
        extern void *ntdll_afd_unix_handle(void);
        if (ntdll_afd_module_is_ws2_32(module)) {
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_afd_unix_handle();
            return STATUS_SUCCESS;
        }
        /* secur32.dll: schannel TLS on BearSSL (ntdll_myos_schannel.c) */
        {
            extern int ntdll_schannel_module_is_secur32(void *module);
            extern void *ntdll_schannel_unix_handle(void);
            if (ntdll_schannel_module_is_secur32(module)) {
                if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_schannel_unix_handle();
                return STATUS_SUCCESS;
            }
        }
        /* bcrypt.dll: public-key math on BearSSL (ntdll_myos_bcrypt.c) */
        {
            extern int ntdll_bcrypt_module_is_bcrypt(void *module);
            extern void *ntdll_bcrypt_unix_handle(void);
            if (ntdll_bcrypt_module_is_bcrypt(module)) {
                if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_bcrypt_unix_handle();
                return STATUS_SUCCESS;
            }
        }
        /* dwrite.dll: glyph rasterisation on FreeType (ntdll_myos_dwrite.c) */
        {
            extern int ntdll_dwrite_module_is_dwrite(void *module);
            extern void *ntdll_dwrite_unix_handle(void);
            if (ntdll_dwrite_module_is_dwrite(module)) {
                if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_dwrite_unix_handle();
                return STATUS_SUCCESS;
            }
        }
        /* crypt32.dll: root certificate store (ntdll_myos_crypt32.c) */
        {
            extern int ntdll_crypt32_module_is_crypt32(void *module);
            extern void *ntdll_crypt32_unix_handle(void);
            if (ntdll_crypt32_module_is_crypt32(module)) {
                if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_crypt32_unix_handle();
                return STATUS_SUCCESS;
            }
        }
    }

    /* dnsapi.dll: DNS servers / search list / queries (ntdll_myos_nsi.c); the handle is its
     * function table, dispatched like a generic unix library */
    {
        extern int ntdll_dnsapi_module_is_dnsapi(void *module);
        extern void *ntdll_dnsapi_unix_handle(void);
        if (ntdll_dnsapi_module_is_dnsapi(module)) {
            myos_generic_unixlib_register(ntdll_dnsapi_unix_handle());
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_dnsapi_unix_handle();
            return STATUS_SUCCESS;
        }
    }

    /* msv1_0.dll: no NTLM helper here, but the package must exist (ntdll_myos_nsi.c) */
    {
        extern int ntdll_msv1_0_module_is_msv1_0(void *module);
        extern void *ntdll_msv1_0_unix_handle(void);
        if (ntdll_msv1_0_module_is_msv1_0(module)) {
            myos_generic_unixlib_register(ntdll_msv1_0_unix_handle());
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_msv1_0_unix_handle();
            return STATUS_SUCCESS;
        }
    }

    /* winspool.drv: the printers of the machine (ntdll_myos_winspool.c) */
    {
        extern int ntdll_winspool_module_is_winspool(void *module);
        extern void *ntdll_winspool_unix_handle(void);
        if (ntdll_winspool_module_is_winspool(module)) {
            myos_generic_unixlib_register(ntdll_winspool_unix_handle());
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_winspool_unix_handle();
            return STATUS_SUCCESS;
        }
    }

    /* winegstreamer.dll, winedmo.dll: sound and film files (ntdll_myos_media.c, myosmedia.dll) */
    {
        extern const void *ntdll_media_unix_handle(void *module, int wow64);
        const void *funcs = ntdll_media_unix_handle(module, 0);
        if (funcs) {
            myos_generic_unixlib_register(funcs);
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)funcs;
            return STATUS_SUCCESS;
        }
    }

    /* qcap.dll / avicap32.dll: the camera (ntdll_myos_qcap.c) */
    {
        extern int ntdll_qcap_module_is_qcap(void *module), ntdll_avicap_module_is_avicap(void *module);
        extern void *ntdll_qcap_unix_handle(void), *ntdll_avicap_unix_handle(void);
        if (ntdll_avicap_module_is_avicap(module)) {
            myos_generic_unixlib_register(ntdll_avicap_unix_handle());
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_avicap_unix_handle();
            return STATUS_SUCCESS;
        }
        if (ntdll_qcap_module_is_qcap(module)) {
            myos_generic_unixlib_register(ntdll_qcap_unix_handle());
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)ntdll_qcap_unix_handle();
            return STATUS_SUCCESS;
        }
    }

    /* Generic unix library built as a MyOS PE DLL (e.g. winemyos.drv for
     * mmdevapi): it exports its __wine_unix_call_funcs[] table.  The table
     * becomes the handle and the dispatcher (ntdll_myos_clib.c) indexes it. */
    {
        const void *funcs = RtlFindExportedRoutineByName(module, "__wine_unix_call_funcs");
        if (funcs && !RtlFindExportedRoutineByName(module, "NtGdiCreateSolidBrush") &&
            !RtlFindExportedRoutineByName(module, "wglCreateContext"))
        {
            init = (wine_unix_lib_init_fn)RtlFindExportedRoutineByName(module, "__wine_unix_lib_init");
            if (init && !NT_SUCCESS(status = init())) return status;
            myos_generic_unixlib_register(funcs);
            if (handle_out) *handle_out = (unixlib_handle_t)(uintptr_t)funcs;
            return STATUS_SUCCESS;
        }
    }

    init = (wine_unix_lib_init_fn)RtlFindExportedRoutineByName(module, "__wine_unix_lib_init");

    /* FEX's CPU DLLs (xtajit64 = libarm64ecfex, xtajit = libwow64fex) ask for "their" Unix library
     * with their own image base (FEXUnixLib.cpp, the old Wine method).  MyOS has no Unix side for
     * them; answering with the module as handle made FEX call into it at start (GetPID, CPU
     * features) and stop on an assertion (hlt): every x86-64 program on the ARM kernel ended with
     * 0xc000001d right after "FEX: Loaded FEXUnixLib". */
    if (!init && RtlFindExportedRoutineByName(module, "BeginSimulation"))
        return STATUS_DLL_NOT_FOUND;

    handle = (unixlib_handle_t)(uintptr_t)(init ? (void *)init : module);

    DBG_ENTER("NTDLL-WINE", "MemoryWineLoadUnixLib");
    DBG_ARG_HEX("module", module);
    DBG_SEP(); DBG_ARG_HEX("init", init);
    DBG_SEP(); DBG_ARG_HEX("handle", (HANDLE)(uintptr_t)handle);
    DBG_END_ARGS();

    if (init)
    {
        status = init();
        DBG_ENTER("NTDLL-WINE", "MemoryWineLoadUnixLib-init");
        DBG_ARG_HEX("module", module);
        DBG_SEP(); DBG_ARG_HEX("status", status);
        DBG_END_ARGS();
        if (!NT_SUCCESS(status)) return status;
    }
    else
    {
        status = myos_wine_register_win32u_syscalls(module);
        if (NT_SUCCESS(status))
        {
            DBG_ENTER("NTDLL-WINE", "MemoryWineLoadUnixLib-fallback");
            DBG_ARG_HEX("module", module);
            DBG_SEP(); DBG_ARG_HEX("status", status);
            DBG_END_ARGS();
        }
    }

    if (handle_out) *handle_out = handle;
    return STATUS_SUCCESS;
}

#define MYOS_USER_SPACE_LIMIT 0x7FFFFFFF0000ULL

/* Size of the free region starting at `page`: up to the next tracked
 * allocation (private alloc / mapped view / image view) or the next mapped
 * page found by probing at 64 KB granularity (bounded to 256 MB per call so
 * VirtualQuery walks stay cheap while still terminating). */
static SIZE_T myos_free_region_size(uintptr_t page)
{
    uintptr_t limit = MYOS_USER_SPACE_LIMIT;
    uintptr_t probe_limit;
    uintptr_t p;

    virtual_meta_lock_acquire();
    {
        const rt_node_t *n = rt_from(&myos_private_tree, (uint64_t)page + 1);
        if (n && n->addr < limit) limit = (uintptr_t)n->addr;
    }
    virtual_meta_lock_release();
    for (uint32_t i = 0; i < myos_mapped_views_capacity; i++) {
        uintptr_t b = (uintptr_t)myos_mapped_views[i].base;
        if (myos_mapped_views[i].used && b > page && b < limit) limit = b;
    }
    for (uint32_t i = 0; i < myos_image_views_capacity; i++) {
        uintptr_t b = (uintptr_t)myos_image_views[i].base;
        if (myos_image_views[i].used && b > page && b < limit) limit = b;
    }

    /* Ask the kernel for the next present page (skips whole empty page-table
     * ranges) instead of probing page by page. */
    p = (uintptr_t)myos_vmm_next_mapped((uint64_t)(page + 0x1000), (uint64_t)limit);
    if (p > page && p < limit) limit = p;
    probe_limit = limit;
    if (probe_limit <= page) return 0x1000;
    return (SIZE_T)(probe_limit - page);
}

/* Report the calling thread's stack (TEB StackBase/StackLimit/DeallocationStack)
 * as Windows does: AllocationBase = reserve base, committed region from
 * StackLimit to StackBase, the rest reserved.  Returns 0 when page is not
 * inside this thread's stack. */
static int myos_query_thread_stack_region(uintptr_t page, MEMORY_BASIC_INFORMATION *mbi)
{
    uint8_t *teb;
    uintptr_t base, limit, dealloc;

    teb = (uint8_t *)myos_arch_teb_self();
    if (!teb) return 0;
    base = *(uintptr_t *)(teb + 0x08);
    limit = *(uintptr_t *)(teb + 0x10);
    dealloc = *(uintptr_t *)(teb + 0x1478);
    if (!base || !dealloc || dealloc >= base || limit < dealloc || limit > base || page < dealloc || page >= base)
    {
        /* a 32-bit program's thread runs on a second stack, described by its 32-bit TEB
         * (WowTebOffset behind the 64-bit one: StackBase +4, StackLimit +8, DeallocationStack
         * +0xE0C).  Mono's garbage collector takes a thread's stack bounds from VirtualQuery of a
         * local variable; answered as a single page, every thread's stack pointer was "outside".
         * (sgen-stw.c assertion at the first collection with more than one thread). */
        int wow = *(int *)(teb + 0x180c);
        uint8_t *teb32 = wow ? teb + wow : NULL;
        if (!teb32) return 0;
        base = *(uint32_t *)(teb32 + 0x04);
        limit = *(uint32_t *)(teb32 + 0x08);
        dealloc = *(uint32_t *)(teb32 + 0xe0c);
        if (!base || !dealloc || dealloc >= base || limit < dealloc || limit > base) return 0;
        if (page < dealloc || page >= base) return 0;
        /* the kernel grows this stack on first touch; a page that has memory is committed
         * whatever the limit recorded in the TEB says */
        if (page < limit && myos_vmm_is_mapped(page)) limit = page;
    }
    mbi->BaseAddress = (void *)page;
    mbi->AllocationBase = (void *)dealloc;
    mbi->AllocationProtect = PAGE_READWRITE;
    mbi->Type = MEM_PRIVATE;
    if (page >= limit)
    {
        mbi->RegionSize = base - page;
        mbi->State = MEM_COMMIT;
        mbi->Protect = PAGE_READWRITE;
    }
    else
    {
        /* below the committed part: the guard page the kernel keeps right below StackLimit (it moves
         * it down as the stack grows - kernel/thread.c thread_try_stack_guard), pages committed below
         * the recorded limit, or reserved address space (kernel page flags: bit 0 present, bit 9
         * PTE_GUARD on a present page) */
        uint64_t f = myos_vmm_get_page_flags((uint64_t)page);
        uint64_t want = f & ((1ULL << 9) | 1ULL);
        uintptr_t end = page + 0x1000;
        int steps = 0;
        if (!(f & 1ULL)) want = 0;
        while (end < limit && steps++ < 256 &&
               (myos_vmm_get_page_flags((uint64_t)end) & ((1ULL << 9) | 1ULL)) == want)
            end += 0x1000;
        if (end < limit && steps >= 256 && !want) end = limit;   /* a long reserved stretch */
        mbi->RegionSize = end - page;
        if (want) {
            mbi->State = MEM_COMMIT;
            mbi->Protect = (want & (1ULL << 9)) ? (PAGE_READWRITE | PAGE_GUARD) : PAGE_READWRITE;
        } else {
            mbi->State = MEM_RESERVE;
            mbi->Protect = 0;
        }
    }
    return 1;
}

/* MemoryBasicInformation of another process, from the kernel's view of it (myos_vm_query_remote).
 * kernelbase's WriteProcessMemory asks VirtualQueryEx for the target page before it writes - the
 * Cygwin / MSYS2 runtime's fork() copies its stack into the child that way, and a foreign handle was
 * refused ("child_copy: stack write copy failed, ... Win32 error 6").  A page with memory is
 * committed with the protection of its page-table entry, a page of a block without memory reserved,
 * anything else free; RegionSize = the run of pages that look the same.  Type is always MEM_PRIVATE
 * (the kernel does not know which views are images).  *own = 1: the handle names this process - the
 * caller answers from its own bookkeeping. */
#ifndef STATUS_PROCESS_IS_TERMINATING
#define STATUS_PROCESS_IS_TERMINATING ((NTSTATUS)0xC000010AL)
#endif

static ULONG myos_vmq_protect(unsigned long long f)
{
    ULONG p;
    if (!(f & (MYOS_VMQ_USER | MYOS_VMQ_GUARD))) return PAGE_NOACCESS;
    if (f & MYOS_VMQ_WRITE) p = (f & MYOS_VMQ_EXEC) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    else if (f & MYOS_VMQ_COW) p = (f & MYOS_VMQ_EXEC) ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY;
    else p = (f & MYOS_VMQ_XONLY) ? PAGE_EXECUTE : (f & MYOS_VMQ_EXEC) ? PAGE_EXECUTE_READ : PAGE_READONLY;
    if (f & MYOS_VMQ_GUARD) p |= PAGE_GUARD;
    return p;
}

static ULONG myos_vmq_mmap_protect(unsigned int prot)   /* MMAP_PROT_READ 1, WRITE 2, EXEC 4 */
{
#ifndef MYOS_ARM64EC
    if (prot & CHILD_VM_REGION_MASK) {
        if ((prot & CHILD_VM_SECTION_VIEW) && (prot & 0x10)) return PAGE_WRITECOPY;
        ULONG access = (prot & 2) ? PAGE_READWRITE : (prot & 1) ? PAGE_READONLY : PAGE_NOACCESS;
        return (prot & 8) ? access | PAGE_GUARD : access;
    }
#endif
    if (prot & 4) return (prot & 2) ? PAGE_EXECUTE_READWRITE : (prot & 1) ? PAGE_EXECUTE_READ : PAGE_EXECUTE;
    if (prot & 2) return PAGE_READWRITE;
    if (prot & 1) return PAGE_READONLY;
    return PAGE_READWRITE;            /* a reservation made without access: committed read/write later */
}

static void myos_fill_kernel_basic_information(uintptr_t page, const unsigned long long q[6],
                                               MEMORY_BASIC_INFORMATION *mbi, PSIZE_T ret_len)
{
    unsigned int kind = (unsigned int)(q[3] & 0xFF);
    memset(mbi, 0, sizeof(*mbi));
    mbi->BaseAddress = (void *)page;
    mbi->RegionSize = q[4] ? (SIZE_T)q[4] : 0x1000;
    if (kind && q[2]) {
        mbi->AllocationBase = (void *)(uintptr_t)q[1];
        mbi->AllocationProtect = kind == 3 ? myos_vmq_mmap_protect((unsigned int)((q[3] >> 8) & 0xFF))
                                           : PAGE_READWRITE;
        mbi->Type = (kind == 3 && ((q[3] >> 8) & CHILD_VM_SECTION_VIEW)) ? MEM_MAPPED : MEM_PRIVATE;
    }
    if (q[0] & MYOS_VMQ_PRESENT) {
        mbi->State = MEM_COMMIT;
        mbi->Protect = myos_vmq_protect(q[0]);
        if (!mbi->AllocationBase) {
            mbi->AllocationBase = (void *)page;
            mbi->AllocationProtect = mbi->Protect & ~PAGE_GUARD;
            mbi->Type = MEM_PRIVATE;
        } else if (kind != 3) {
            mbi->AllocationProtect = mbi->Protect & ~PAGE_GUARD;
        }
    } else if (mbi->AllocationBase) {
        mbi->State = MEM_RESERVE;
        mbi->Protect = 0;
    } else {
        mbi->State = MEM_FREE;
        mbi->Protect = PAGE_NOACCESS;
    }
    if (ret_len) *ret_len = sizeof(*mbi);
}

#ifndef MYOS_ARM64EC
static int myos_query_own_child_vm(uintptr_t page, MEMORY_BASIC_INFORMATION *mbi, PSIZE_T ret_len)
{
    extern int ntdll_myos_current_process_id(void);
    unsigned long long q[6];
    if (myos_vm_query_remote(ntdll_myos_current_process_id(), page, q) < 0 ||
        (q[3] & 0xff) != 3u || !((q[3] >> 8) & CHILD_VM_REGION_MASK))
        return 0;

    myos_fill_kernel_basic_information(page, q, mbi, ret_len);
    return 1;
}
#endif

static NTSTATUS myos_query_foreign_basic_information(HANDLE process, void *addr, MEMORY_BASIC_INFORMATION *mbi,
                                                     PSIZE_T ret_len, int *own)
{
    unsigned long long q[6] = { 0, 0, 0, 0, 0, 0 };
    uintptr_t page = (uintptr_t)addr & ~(uintptr_t)0xFFF;
    int pid = 0, rc;

    *own = 0;
    /* only a real process handle - a kernel task handle (NtOpenProcess, NtCreateUserProcess): the
     * general resolver also takes a plain number for a process id, and an invalid handle must be
     * STATUS_INVALID_HANDLE (WWTEST P16 passes (HANDLE)0x1234) */
    if ((intptr_t)process <= 0 || (intptr_t)process > 0x7FFFFFFF ||
        myos_handle_get_type((int)(intptr_t)process) != MYOS_HANDLE_TYPE_TASK)
        return STATUS_INVALID_HANDLE;
    pid = myos_handle_get_id((int)(intptr_t)process);
    if (pid <= 0) return STATUS_INVALID_HANDLE;
    if (pid == (int)myos_get_pid()) { *own = 1; return STATUS_SUCCESS; }
    if ((uintptr_t)addr >= MYOS_USER_SPACE_LIMIT) return STATUS_INVALID_PARAMETER;
    rc = myos_vm_query_remote(pid, (unsigned long long)page, q);
    if (rc == -2) return STATUS_PROCESS_IS_TERMINATING;
    if (rc != 0) return STATUS_ACCESS_DENIED;
    myos_fill_kernel_basic_information(page, q, mbi, ret_len);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryVirtualMemory(
    HANDLE ProcessHandle,
    PVOID BaseAddress,
    MEMORY_INFORMATION_CLASS MemoryInformationClass,
    PVOID MemoryInformation,
    SIZE_T MemoryInformationLength,
    PSIZE_T ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("MemoryInformationClass", MemoryInformationClass);
    DBG_SEP(); DBG_ARG_HEX("MemoryInformation", MemoryInformation);
    DBG_SEP(); DBG_ARG_UINT("MemoryInformationLength", MemoryInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    if (MemoryInformationClass == MemoryWineLoadUnixLib ||
        MemoryInformationClass == MemoryWineLoadUnixLibWow64)
    {
        unixlib_handle_t handle = 0;

        if (!MemoryInformation || MemoryInformationLength != sizeof(handle))
            return STATUS_INFO_LENGTH_MISMATCH;

        if (ProcessHandle != (HANDLE)(intptr_t)-1 && ProcessHandle != INVALID_HANDLE_VALUE)
            return STATUS_INVALID_HANDLE;
        if (MemoryInformationClass == MemoryWineLoadUnixLibWow64)
        {
            /* a 32-bit DLL: its calls carry 32-bit structures (ntdll_myos_wow64_unix.c) */
#if defined(MYOS_HAS_WOW64)
            extern NTSTATUS ntdll_wow64_unixlib_for_module(void *module, uint64_t *handle);
            uint64_t h = 0;
            NTSTATUS st = ntdll_wow64_unixlib_for_module(BaseAddress, &h);
            if (st) return st;
            *(unixlib_handle_t *)MemoryInformation = h;
            if (ReturnLength) *ReturnLength = sizeof(handle);
            return STATUS_SUCCESS;
#else
            return STATUS_DLL_NOT_FOUND;
#endif
        }

        {
            NTSTATUS status = myos_wine_init_unixlib_for_module(BaseAddress, &handle);
            if (!NT_SUCCESS(status)) return status;
        }

        *(unixlib_handle_t *)MemoryInformation = handle;
        if (ReturnLength) *ReturnLength = sizeof(handle);
        return STATUS_SUCCESS;
    }

    if (MemoryInformationClass == MemoryWineLoadUnixLibByName ||
        MemoryInformationClass == MemoryWineLoadUnixLibByNameWow64)
    {
        HANDLE module = NULL;
        uint64_t *res = (uint64_t *)MemoryInformation;
        unixlib_handle_t handle = 0;
        NTSTATUS status;

        if (!BaseAddress || !MemoryInformation || MemoryInformationLength < sizeof(uint64_t))
            return STATUS_INFO_LENGTH_MISMATCH;

        if (ProcessHandle != (HANDLE)(intptr_t)-1 && ProcessHandle != INVALID_HANDLE_VALUE)
            return STATUS_INVALID_HANDLE;
        if (MemoryInformationClass == MemoryWineLoadUnixLibByNameWow64)
        {
            /* a 32-bit DLL asks for a Unix library by name (mmdevapi: "winemyos.drv").
             * No 32-bit module exists for it: the 64-bit DLL of system32 is loaded
             * and its table of 32-bit entry points becomes the handle. */
            const void *funcs;
            status = LdrLoadDll(NULL, NULL, (const UNICODE_STRING *)BaseAddress, &module);
            if (!NT_SUCCESS(status)) return status;
            funcs = RtlFindExportedRoutineByName(module, "__wine_unix_call_wow64_funcs");
            if (!funcs) return STATUS_DLL_NOT_FOUND;
            myos_generic_unixlib_register(funcs);
            res[0] = (uint64_t)(uintptr_t)module;
            if (MemoryInformationLength >= sizeof(uint64_t) * 2) res[1] = (uint64_t)(uintptr_t)funcs;
            if (ReturnLength) *ReturnLength = (MemoryInformationLength >= sizeof(uint64_t) * 2)
                                            ? sizeof(uint64_t) * 2 : sizeof(uint64_t);
            return STATUS_SUCCESS;
        }

        status = LdrLoadDll(NULL, NULL, (const UNICODE_STRING *)BaseAddress, &module);
        if (!NT_SUCCESS(status)) return status;

        status = myos_wine_init_unixlib_for_module(module, &handle);
        if (!NT_SUCCESS(status)) return status;

        res[0] = (uint64_t)(uintptr_t)module;
        if (MemoryInformationLength >= sizeof(uint64_t) * 2) res[1] = handle;
        if (ReturnLength) *ReturnLength = (MemoryInformationLength >= sizeof(uint64_t) * 2)
                                        ? sizeof(uint64_t) * 2 : sizeof(uint64_t);
        return STATUS_SUCCESS;
    }

    if (MemoryInformationClass == MemoryWineUnloadUnixLib)
    {
        if (ProcessHandle != (HANDLE)(intptr_t)-1 && ProcessHandle != INVALID_HANDLE_VALUE)
            return STATUS_INVALID_HANDLE;
        if (ReturnLength) *ReturnLength = 0;
        return STATUS_SUCCESS;
    }

    if (MemoryInformationClass == MemoryMappedFilenameInformation)
        return myos_query_mapped_filename_information(ProcessHandle, BaseAddress,
                                                      (MEMORY_SECTION_NAME *)MemoryInformation,
                                                      MemoryInformationLength, ReturnLength);

    if (MemoryInformationClass == MemoryRegionInformation)
        return myos_query_region_information(ProcessHandle, BaseAddress,
                                             (MEMORY_REGION_INFORMATION *)MemoryInformation,
                                             MemoryInformationLength, ReturnLength);

    if (MemoryInformationClass == MemoryWorkingSetExInformation)
        return myos_query_working_set_ex_information(ProcessHandle,
                                                     (MEMORY_WORKING_SET_EX_INFORMATION *)MemoryInformation,
                                                     MemoryInformationLength, ReturnLength);

    if (MemoryInformationClass == MemoryImageInformation)
        return myos_query_image_information(ProcessHandle, BaseAddress,
                                            (MEMORY_IMAGE_INFORMATION *)MemoryInformation,
                                            MemoryInformationLength, ReturnLength);

    if (MemoryInformationClass != MemoryBasicInformation)
        return STATUS_INVALID_INFO_CLASS;

    if (MemoryInformationLength < sizeof(MEMORY_BASIC_INFORMATION))
        return STATUS_BUFFER_TOO_SMALL;
    if (!myos_is_current_process_handle(ProcessHandle)) {
        int own = 0;
        NTSTATUS st = myos_query_foreign_basic_information(ProcessHandle, BaseAddress,
                                                           (MEMORY_BASIC_INFORMATION *)MemoryInformation,
                                                           ReturnLength, &own);
        if (!own) return st;
        /* a real handle of this process: answered like the pseudo handle */
    }
    /* Addresses above the user address space are invalid (Wine: same), so
     * VirtualQuery walks over the address space terminate. */
    if ((uintptr_t)BaseAddress >= MYOS_USER_SPACE_LIMIT)
        return STATUS_INVALID_PARAMETER;

    MEMORY_BASIC_INFORMATION *mbi = (MEMORY_BASIC_INFORMATION *)MemoryInformation;
    uintptr_t page = (uintptr_t)BaseAddress & ~(uintptr_t)0xFFF;
    void *private_base = NULL;
    SIZE_T private_size = 0;
    ULONG private_protect = PAGE_NOACCESS;
    ULONG private_state = MEM_FREE;
    int ph_region = -1;
    ULONG private_alloc_protect = PAGE_NOACCESS;
    SIZE_T private_region_size = 0;
    uint32_t page_index = 0, page_count = 0;
    int image_view = myos_find_image_view_range((void *)page, 1, &page_index, &page_count);
    int mapped_view = myos_find_mapped_view_range((void *)page, 1);
    uint32_t image_size = 0;
    void *alloc_base = NULL;
    memset(mbi, 0, sizeof(*mbi));

    if (myos_query_thread_stack_region(page, mbi))
    {
        /* current thread's stack: one reservation [DeallocationStack, StackBase),
         * committed from StackLimit up.  Must come first: the generic code below
         * only sees the committed run and reported a tiny allocation, which made
         * Firefox's MOZ_RELEASE_ASSERT(stackSize >= 1 MB) fire. */
    }
    else if (mapped_view >= 0)
    {
        uintptr_t view_base = (uintptr_t)myos_mapped_views[mapped_view].base;
        /* a region ends on a page boundary: a view whose size is no multiple of the page size
         * was reported with less than a page for its last page, and a program that walks an
         * allocation region by region (Inno Setup 6.3+: base + RegionSize) never left that page */
        uintptr_t view_end = (view_base + myos_mapped_views[mapped_view].size + 0xfff) & ~(uintptr_t)0xfff;

        mbi->BaseAddress = (void *)page;
        mbi->AllocationBase = myos_mapped_views[mapped_view].base;
        mbi->AllocationProtect = myos_mapped_views[mapped_view].allocation_protect;
        mbi->State = MEM_COMMIT;
        mbi->Protect = myos_mapped_view_protect(mapped_view, page, &mbi->RegionSize);
        mbi->Type = MEM_MAPPED;
        if (myos_mapped_views[mapped_view].resv)
        {
            /* SEC_RESERVE section: a region is a run of pages of one commit state (the section's,
             * shared by every view of every process); reserved pages have no protection.  Programs
             * decide with this whether a shared heap was set up yet (Outlook's MAPI shared memory
             * took the fresh section for an initialized heap and failed with
             * MAPI_E_NOT_ENOUGH_RESOURCES). */
            uint64_t first = (myos_mapped_views[mapped_view].section_offset + (page - view_base)) >> 12;
            uint64_t pages = (view_end - page) >> 12;
            int run = myos_fmap_commit(myos_mapped_views[mapped_view].mapping_id, MYOS_FMAP_COMMIT_QUERY,
                                       (unsigned int)first, pages > 0x3FFFFFFFu ? 0x3FFFFFFFu : (unsigned int)pages);
            if (run > 1)
            {
                if (!(run & 1) || ((SIZE_T)(run >> 1) << 12) < mbi->RegionSize) mbi->RegionSize = (SIZE_T)(run >> 1) << 12;
                if (!(run & 1))
                {
                    mbi->State = MEM_RESERVE;
                    mbi->Protect = 0;
                }
            }
        }
    }
    else if (image_view >= 0)
    {
        mbi->BaseAddress = (void *)page;
        mbi->AllocationBase = myos_image_views[image_view].base;
        mbi->AllocationProtect = 0x80 /* PAGE_EXECUTE_WRITECOPY, whatever its sections allow */;
        mbi->State = MEM_COMMIT;
        mbi->Protect = myos_image_view_protect(image_view, page, &mbi->RegionSize);    /* a region is a run of pages with one protection */
        mbi->Type = MEM_IMAGE;
    }
    else if (myos_query_private_allocation((void *)page, &private_base, &private_size,
                                           &private_protect, &private_state, &private_region_size,
                                           &private_alloc_protect))
    {
        mbi->BaseAddress = (void *)page;
        mbi->AllocationBase = private_base;
        mbi->AllocationProtect = private_alloc_protect;
        mbi->RegionSize = private_region_size ? private_region_size : 0x1000;
        mbi->State = private_state;
        mbi->Protect = private_protect;
        mbi->Type = MEM_PRIVATE;
    }
    else if ((alloc_base = myos_find_pe_allocation_base(BaseAddress, &image_size)) != NULL)
    {
        uintptr_t image_end = (uintptr_t)alloc_base + image_size;
        mbi->BaseAddress = (void *)page;
        mbi->AllocationBase = alloc_base;
        mbi->AllocationProtect = PAGE_EXECUTE_READWRITE;
        mbi->RegionSize = image_end > page ? image_end - page : 0x1000;
        mbi->State = MEM_COMMIT;
        mbi->Protect = PAGE_EXECUTE_READWRITE;
        mbi->Type = MEM_IMAGE;
    }
    else if (myos_vmm_is_mapped(page))
    {
#ifndef MYOS_ARM64EC
        if (myos_query_own_child_vm(page, mbi, ReturnLength)) return STATUS_SUCCESS;
#endif
        mbi->BaseAddress = (void *)page;
        mbi->AllocationBase = (void *)page;
        mbi->AllocationProtect = PAGE_READWRITE;
        mbi->RegionSize = 0x1000;
        mbi->State = MEM_COMMIT;
        mbi->Protect = PAGE_READWRITE;
        mbi->Type = MEM_PRIVATE;
    }
    else if ((ph_region = placeholder_region_find(page, 0x1000)) >= 0)
    {
        /* a placeholder (VirtualAlloc2 MEM_RESERVE_PLACEHOLDER) that nothing replaced here: reserved
         * address space of one allocation.  Reported as free it had no allocation base, and the
         * x86-64 emulator - which asks for the allocation around an address that is being freed -
         * took everything from address 0 to the end of the "free region" as released: all its
         * knowledge of executable code below V8's cage was gone (execute faults in kernelbase). */
        mbi->BaseAddress = (void *)page;
        mbi->AllocationBase = (void *)myos_ph_regions[ph_region].base;
        mbi->AllocationProtect = PAGE_NOACCESS;
        mbi->RegionSize = myos_ph_regions[ph_region].base + myos_ph_regions[ph_region].size - page;
        mbi->State = MEM_RESERVE;
        mbi->Protect = 0;
        mbi->Type = MEM_PRIVATE;
    }
    else
    {
        mbi->BaseAddress = (void *)page;
#ifndef MYOS_ARM64EC
        uint64_t region_base = page, region_size = 0;
        int rc = myos_child_vm_reservation(0, &region_base, &region_size, 0, CHILD_VM_QUERY);
        if (rc == 0 && region_base) {
            if (myos_query_own_child_vm(page, mbi, ReturnLength)) return STATUS_SUCCESS;
            mbi->AllocationBase = (void *)(uintptr_t)region_base;
            mbi->AllocationProtect = PAGE_NOACCESS;
            mbi->RegionSize = region_base + region_size - page;
            mbi->State = MEM_RESERVE;
            mbi->Protect = 0;
            mbi->Type = MEM_PRIVATE;
            if (ReturnLength) *ReturnLength = sizeof(*mbi);
            return STATUS_SUCCESS;
        }
#endif
        /* The kernel keeps some ranges for itself (window canvases shared with the window
         * manager, the frame buffer window, its libraries: kernel/mmap.h) and refuses every
         * allocation there.  It is reserved memory, not free: code that walks the address space for
         * a free place near a module (Detours' trampoline allocator in Office's App-V layer) tried
         * each of its 12000 64-KB places, twice (2026-11-29; probe hookprobe.c). */
        uintptr_t hole_start, hole_end;
        if (kernel_hole(page, &hole_start, &hole_end))
        {
            if (hole_start == MYOS_LIBRARY_HOLE_START)            /* up to the next library: they begin at 64-KB steps */
            {
                uintptr_t to = (page & ~(uintptr_t)0xFFFF) + 0x10000;
                while (to < hole_end && !myos_vmm_is_mapped(to)) to += 0x10000;
                hole_end = to;
            }
            mbi->AllocationBase = (void *)hole_start;
            mbi->AllocationProtect = PAGE_NOACCESS;
            mbi->RegionSize = hole_end - page;
            mbi->State = MEM_RESERVE;
            mbi->Protect = 0;
            mbi->Type = MEM_PRIVATE;
            if (ReturnLength) *ReturnLength = sizeof(*mbi);
            return STATUS_SUCCESS;
        }
        mbi->AllocationBase = NULL;
        mbi->AllocationProtect = 0;
        mbi->RegionSize = myos_free_region_size(page);
#ifndef MYOS_ARM64EC
        if (!rc && region_size && region_size < mbi->RegionSize) mbi->RegionSize = region_size;
#endif
        if (hole_start && page + mbi->RegionSize > hole_start)
            mbi->RegionSize = hole_start - page;                  /* a free region ends where the next one begins */
        mbi->State = MEM_FREE;
        mbi->Protect = PAGE_NOACCESS;
        mbi->Type = 0;
    }

    if (ReturnLength) *ReturnLength = sizeof(*mbi);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtCreateSection — Create a section object (file mapping)
 * -------------------------------------------------------------------------- */
/* A section's security descriptor for the kernel: self-relative (RtlMakeSelfRelativeSD for an absolute
 * one, into myos_alloc memory: *heap_out is set then and the caller frees it with myos_free). */
static const void *section_sd_relative(const void *sd, ULONG *len, void **heap_out)
{
    extern NTSTATUS __attribute__((stdcall)) RtlMakeSelfRelativeSD(void *, void *, DWORD *);
    const uint8_t *s = (const uint8_t *)sd;
    DWORD need = 0;
    void *buf;
    *len = 0;
    *heap_out = NULL;
    if (!s || s[0] != 1) return NULL;
    if (s[3] & 0x80) {                      /* SE_SELF_RELATIVE: the end of its furthest part */
        ULONG l = 20;
        for (int k = 0; k < 4; k++) {
            ULONG off = *(const ULONG *)(s + 4 + 4 * k);
            ULONG pl;
            if (!off) continue;
            pl = k < 2 ? 8 + 4u * s[off + 1] : (ULONG)(s[off + 2] | (s[off + 3] << 8));
            if (off + pl > l) l = off + pl;
        }
        *len = l;
        return sd;
    }
    if (RtlMakeSelfRelativeSD((void *)sd, NULL, &need) != STATUS_BUFFER_TOO_SMALL || !need) return NULL;
    buf = myos_alloc(need);
    if (!buf) return NULL;
    if (RtlMakeSelfRelativeSD((void *)sd, buf, &need) != STATUS_SUCCESS) { myos_free(buf); return NULL; }
    *len = need;
    *heap_out = buf;
    return buf;
}

NTSTATUS __stdcall NtCreateSection(
    HANDLE *SectionHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    PLARGE_INTEGER MaximumSize,
    ULONG SectionPageProtection,
    ULONG AllocationAttributes,
    HANDLE FileHandle)
{
    if (SectionHandle) *SectionHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateSection");
    DBG_ARG_HEX("SectionHandle", SectionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("MaximumSize", MaximumSize);
    DBG_SEP(); DBG_ARG_UINT("SectionPageProtection", SectionPageProtection);
    DBG_SEP(); DBG_ARG_UINT("AllocationAttributes", AllocationAttributes);
    DBG_SEP(); DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_END_ARGS();
    (void)DesiredAccess; (void)SectionPageProtection;
    (void)AllocationAttributes;

    if (!SectionHandle) return STATUS_INVALID_PARAMETER;
    {
        const ULONG p = SectionPageProtection & ~0x600u;       /* PAGE_NOCACHE, PAGE_WRITECOMBINE */
        if (p < 0x02 || p > 0x80 || (p & (p - 1))) return STATUS_INVALID_PAGE_PROTECTION;
    }

    char name[260] = {0};
    int has_name = ObjectAttributes && ObjectAttributes->ObjectName &&
                   myos_normalize_section_name(ObjectAttributes->ObjectName, name, sizeof(name)) == 0;

    if (has_name) {
        virtual_debug_salmon_section("NtCreateSection", name, 0, 0);
        int existing = myos_fmap_open_ex(name, DesiredAccess);
        if (existing == -2) return STATUS_ACCESS_DENIED;   /* another account's name (its descriptor) */
        {
            static int created_logged, created_cap = -1;
            if (created_cap < 0) { extern const char *myos_dbgenv(const char *n); const char *e = myos_dbgenv("MYOS_FILE_TRACE"); created_cap = (e && *e) ? 600 : 40; }
            if (created_logged < created_cap) {
                char line[400];
                created_logged++;
                _snprintf(line, sizeof(line) - 1, "[NTDLL-NAMEDSEC] pid=%d create '%s' size=%llu -> %s id %d\n",
                          (int)myos_get_pid(), name,
                          (unsigned long long)(MaximumSize ? (uint64_t)MaximumSize->QuadPart : 0),
                          existing >= 0 ? "existing" : "new", existing);
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }
        if (existing >= 0) {
            virtual_debug_salmon_section("NtCreateSection existing", name, existing, 0);
            if (!myos_section_meta_is_current(existing))
                myos_update_section_meta_from_mapping(existing, 0);
            else {
                myos_section_meta_t *sm = myos_sec_meta_get(existing);
                if (sm) sm->access |= myos_section_access(DesiredAccess);
            }
            myos_section_meta_set_name(existing, name);
            *SectionHandle = myos_section_handle_out(existing, ObjectAttributes);
            return STATUS_OBJECT_NAME_EXISTS;
        }
    }

    int fd = (FileHandle == INVALID_HANDLE_VALUE || FileHandle == NULL)
           ? -1 : nt_handle_to_myos_fd(FileHandle);
    if (fd < 0 && FileHandle && FileHandle != INVALID_HANDLE_VALUE) {      /* a folder is no file to map (it gave 64 KB of zeros) */
        extern int ntdll_is_open_dir_handle(HANDLE h);
        if (ntdll_is_open_dir_handle(FileHandle)) return (NTSTATUS)0xC0000020 /* STATUS_INVALID_FILE_FOR_SECTION */;
    }
    uint64_t size = MaximumSize ? (uint64_t)MaximumSize->QuadPart : 0;
    if (size == 0 && fd >= 0) size = myos_get_fd_size(fd);
    if (size == 0) size = 0x10000;
    int prot = (int)(SectionPageProtection & 0xff);
    if (fd >= 0 && !(AllocationAttributes & SEC_IMAGE)) {      /* the file must have been opened for what the section is to allow */
        extern int ntdll_myos_file_granted_access(HANDLE handle, ACCESS_MASK *access);
        const ULONG need = ((prot & 0x44) ? 2u : 0) | ((prot & 0xF0) ? 0x20u : 0) | (prot != PAGE_EXECUTE ? 1u : 0);     /* FILE_WRITE_DATA, _EXECUTE, _READ_DATA */
        ACCESS_MASK has;
        if (ntdll_myos_file_granted_access(FileHandle, &has) && (has & need) != need) return STATUS_ACCESS_DENIED;
    }

    /* A writable data section larger than its file makes the file that large at once (Windows:
     * CreateFileMapping extends the file; GetFileSize and ReadFile see the new end before any view
     * is written).  Here the file only grew when the mapping was written back.  Failure is not
     * fatal: the write-back still grows it, as before. */
    if (fd >= 0 && MaximumSize && !(AllocationAttributes & SEC_IMAGE) &&
        (prot == PAGE_READWRITE || prot == PAGE_EXECUTE_READWRITE))
    {
        uint64_t have = 0;
        if (myos_fsize64(fd, &have) == 0 && size > have)
            (void)myos_ftruncate64(fd, size);
    }

    DBG_ENTER("NTDLL-RET", "NtCreateSection-pre");
    DBG_ARG_HEX("decoded_fd", (HANDLE)(intptr_t)fd);
    DBG_SEP(); DBG_ARG_UINT("size", size);
    DBG_SEP(); DBG_ARG_UINT("prot", prot);
    DBG_END_ARGS();

    /* Named sections must bump the file-mapping refcount on open/close.  A named one carries the
     * creator's security descriptor (none: only the creator's account opens it). */
    int h;
    if (has_name) {
        myos_fmap_create_args_t ca;
        void *sd_heap = NULL;
        ULONG sd_len = 0;
        const void *sd = section_sd_relative(ObjectAttributes->SecurityDescriptor, &sd_len, &sd_heap);
        ca.name = name; ca.fd = fd; ca.protect = prot; ca.max_size = size;
        ca.sd = sd; ca.sd_len = sd ? (uint32_t)sd_len : 0; ca.desired = DesiredAccess;
        h = myos_fmap_create_ex(&ca);
        if (sd_heap) myos_free(sd_heap);
        if (h == -2) return STATUS_ACCESS_DENIED;
    } else
        h = myos_create_file_mapping(NULL, fd, fd < 0 ? prot | (int)((AllocationAttributes & SECTION_KIND_FLAGS) >> 4) : prot, size);
    if (has_name) virtual_debug_salmon_section("NtCreateSection create", name, h, (int)size);
    /* SEC_RESERVE, pagefile-backed: every page starts reserved (see NtQueryVirtualMemory) */
    if (h >= 0 && fd < 0 && (AllocationAttributes & 0x04000000u) && !(AllocationAttributes & SEC_IMAGE))
        (void)myos_fmap_commit(h, MYOS_FMAP_COMMIT_RESERVE, 0, 0);
    if (h < 0) {
        if (FileHandle && fd >= 0) {
            extern int ntdll_get_file_handle_path(HANDLE h, char *out, size_t len);
            static int logged;
            char path[260], line[400];
            if (logged++ < 20) {
                if (ntdll_get_file_handle_path(FileHandle, path, sizeof(path)) != 0) path[0] = 0;
                _snprintf(line, sizeof(line) - 1, "[SECTION-FAIL] NtCreateSection file-backed '%s' fd=%d size=%u prot=0x%x -> STATUS_UNSUCCESSFUL tid=%d\n",
                          path, fd, (unsigned)size, (unsigned)prot, (int)myos_thread_self());
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }
        DBG_ENTER("NTDLL-RET", "NtCreateSection-fail");
        DBG_ARG_HEX("decoded_fd", (HANDLE)(intptr_t)fd);
        DBG_SEP(); DBG_ARG_UINT("size", size);
        DBG_SEP(); DBG_ARG_UINT("prot", prot);
        DBG_SEP(); DBG_ARG_HEX("mapping_id", (HANDLE)(intptr_t)h);
        DBG_END_ARGS();
        return STATUS_UNSUCCESSFUL;
    }

    *SectionHandle = myos_section_handle_out(h, ObjectAttributes);
    {
        const int before = myos_section_meta_is_current(h);     /* another section of the same file: one kernel mapping, one number */
        myos_section_meta_t *sm = myos_sec_meta_ensure(h);
        if (sm) {
            const ULONG allows = before ? sm->allows : 0, access = before ? sm->access : 0;
            /* a reused kernel id: nothing of the entry's previous section may survive.  An anonymous
             * section kept the path of an earlier shell32 section with the same id, and
             * NtMapViewOfSection served it from the shell32 raw-file cache instead of mapping it - Open
             * Salamander's task list (shared memory) at an address with nothing behind it, a crash on
             * every second start (soak test, 2026-11-21) */
            memset(sm, 0, sizeof(*sm));
            sm->used = 1;
            myos_section_meta_stamp(h);
            sm->size = size;
            sm->attributes = AllocationAttributes & ~SECTION_KIND_FLAGS;
            sm->allows = allows | (ULONG)prot;
            sm->access = access | myos_section_access(DesiredAccess);
            if (has_name) myos_section_meta_set_name(h, name);
            if ((AllocationAttributes & SEC_IMAGE) || size <= 0x7FFFFFFFULL)
                myos_fill_section_image_info(fd, size > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)size, &sm->image_info);
            if (fd >= 0 && ntdll_get_file_handle_path(FileHandle, sm->path, sizeof(sm->path)) < 0)
                sm->path[0] = '\0';
        }
    }
    DBG_ENTER("NTDLL-RET", "NtCreateSection");
    DBG_ARG_HEX("decoded_fd", (HANDLE)(intptr_t)fd);
    DBG_SEP(); DBG_ARG_HEX("mapping_id", (HANDLE)(intptr_t)h);
    DBG_SEP(); DBG_ARG_HEX("returned_handle", *SectionHandle);
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

/* Sentinel handle for __wine_session shared memory section */
#define WINE_SESSION_SECTION_HANDLE ((HANDLE)(LONG_PTR)0x7FFF0001)

/* Shared session memory — set by win32u_myos.dll's server_shim via
 * myos_ntdll_set_session_mem() during initialization */
static void *session_mem_base = NULL;
static size_t session_mem_size = 0;

void __cdecl myos_ntdll_set_session_mem(void *base, size_t size)
{
    session_mem_base = base;
    session_mem_size = size;
}

static int virtual_backend_name_is(const char *value, const char *name)
{
    size_t i;

    if (!value || !name) return 0;
    for (i = 0; value[i] && name[i]; i++)
    {
        char a = value[i];
        char b = name[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
    }
    return value[i] == '\0' && name[i] == '\0';
}

static int virtual_use_wineserver_session_backend(void)
{
    /* cached: this selector runs on every request and getenv is a syscall (222k calls per Firefox load) */
    static const char *override_cached;
    static int override_known;
    if (!override_known) { override_cached = myos_getenv("MYOS_WINE_SERVER_BACKEND"); override_known = 1; }
    const char *override = override_cached;

    if (override && override[0])
    {
        if (virtual_backend_name_is(override, "wineserver")) return 1;
        if (virtual_backend_name_is(override, "shim")) return 0;
    }

#if MYOS_WINE_SERVER_BACKEND_WINESERVER
    return 1;
#else
    return 0;
#endif
}

static NTSTATUS open_wineserver_session_section(HANDLE *SectionHandle, ACCESS_MASK DesiredAccess)
{
    static const unsigned short session_name[] =
    {
        '\\','K','e','r','n','e','l','O','b','j','e','c','t','s','\\',
        '_','_','w','i','n','e','_','s','e','s','s','i','o','n',0
    };
    void *server_handle = NULL;
    unsigned long long mapping_size = 0;
    int fd = -1;
    int h;
    unsigned int status;

    status = myos_wineserver_transport_open_mapping(session_name, sizeof(session_name),
                                                    (unsigned int)DesiredAccess,
                                                    &server_handle, &fd, &mapping_size);
    if (status != STATUS_SUCCESS) return (NTSTATUS)status;
    if (!mapping_size) mapping_size = 0x10000;
    if (mapping_size > 0xffffffffULL) mapping_size = 0xffffffffULL;

    h = myos_create_file_mapping(NULL, fd, PAGE_READONLY, (uint32_t)mapping_size);
    if (fd >= 0) myos_fclose(fd);
    if (h < 0) return STATUS_UNSUCCESSFUL;

    *SectionHandle = myos_section_to_nt_handle(h);
    {
        myos_section_meta_t *sm = myos_sec_meta_ensure(h);
        if (sm)
        {
            sm->used = 1;
            myos_section_meta_stamp(h);
            sm->size = mapping_size;
            sm->attributes = 0;
            sm->allows = PAGE_READONLY;
            sm->access = SECTION_MAY_READ;
            myos_section_meta_set_name(h, "KernelObjects\\__wine_session");
            memset(&sm->image_info, 0, sizeof(sm->image_info));
            sm->path[0] = '\0';
        }
    }

    (void)server_handle;
    myos_wine_debug_print("[ntdll] NtOpenSection: __wine_session -> wineserver mapping\n");
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtOpenSection(
    HANDLE *SectionHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    if (SectionHandle) *SectionHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenSection");
    DBG_ARG_HEX("SectionHandle", SectionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    (void)DesiredAccess;
    if (!SectionHandle) return STATUS_INVALID_PARAMETER;
    if (!ObjectAttributes || !ObjectAttributes->ObjectName || !ObjectAttributes->ObjectName->Buffer)
        return STATUS_INVALID_PARAMETER;

    /* Check for __wine_session section */
    {
        UNICODE_STRING *uname = ObjectAttributes->ObjectName;
        /* Match \KernelObjects\__wine_session (case-insensitive check for "wine_session") */
        const WCHAR *buf = uname->Buffer;
        int len = uname->Length / sizeof(WCHAR);
        /* Search for "wine_session" substring */
        for (int i = 0; i + 12 <= len; i++) {
            if ((buf[i] == 'w' || buf[i] == 'W') &&
                buf[i+1] == 'i' && buf[i+2] == 'n' && buf[i+3] == 'e' &&
                buf[i+4] == '_' && buf[i+5] == 's' && buf[i+6] == 'e' &&
                buf[i+7] == 's' && buf[i+8] == 's' && buf[i+9] == 'i' &&
                buf[i+10] == 'o' && buf[i+11] == 'n') {
                if (virtual_use_wineserver_session_backend())
                    return open_wineserver_session_section(SectionHandle, DesiredAccess);

                /* This is the Wine shared session section */
                *SectionHandle = WINE_SESSION_SECTION_HANDLE;
                myos_wine_debug_print("[ntdll] NtOpenSection: __wine_session -> sentinel handle\n");
                return STATUS_SUCCESS;
            }
        }
    }

    char name[260];
    char path[320];
    if (myos_normalize_section_name(ObjectAttributes->ObjectName, name, sizeof(name)) < 0 || !name[0])
        return STATUS_OBJECT_NAME_NOT_FOUND;
    virtual_debug_salmon_section("NtOpenSection", name, 0, 0);

    {
        int existing = myos_fmap_open_ex(name, DesiredAccess);
        {   /* MYOS_FILE_TRACE: named section opens with their result (first 400) */
            static int st_on = -1, st_n;
            if (st_on < 0) { extern const char *myos_dbgenv(const char *n); const char *e = myos_dbgenv("MYOS_FILE_TRACE"); st_on = (e && *e) ? 1 : 0; }
            if (st_on && st_n < 400) {
                char line[400];
                st_n++;
                _snprintf(line, sizeof(line) - 1, "[FTRACE] tid %u open-section '%s' access 0x%lx -> id %d\n",
                          (unsigned)myos_thread_self(), name, (unsigned long)DesiredAccess, existing);
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }
        virtual_debug_salmon_section("NtOpenSection result", name, existing, 0);
        if (existing == -2) return STATUS_ACCESS_DENIED;   /* another account's name (its descriptor) */
        if (existing >= 0) {
            if (!myos_update_section_meta_from_mapping(existing, 0))
                return STATUS_UNSUCCESSFUL;
            myos_section_meta_set_name(existing, name);
            {
                myos_section_meta_t *sm = myos_sec_meta_get(existing);
                virtual_debug_salmon_section("NtOpenSection info", name,
                                             sm ? (int)sm->size : 0,
                                             sm ? (int)sm->attributes : 0);
            }
            *SectionHandle = myos_section_handle_out(existing, ObjectAttributes);
            return STATUS_SUCCESS;
        }
    }

    /* \KnownDlls is a short fixed list, as on Windows: only these libraries always come from the
     * system directory.  Every other one is looked for in the program's own folder first, then in
     * the system directory (the loader's normal search) - a program that brings its own
     * opengl32.dll (Mesa), d3dcompiler, sqlite3, version.dll ... gets its copy.  Before, every
     * file of the system directory counted as known and a program's own copy was never used.
     * The list is lib/knowndlls.h.  `set MYOS_KNOWNDLLS=all` brings the old behaviour back for one program. */
    {
        extern const char *myos_getenv(const char *key);
        static int all_known = -1;
        int found;
        if (all_known < 0) { const char *e = myos_getenv("MYOS_KNOWNDLLS"); all_known = (e && (e[0] == 'a' || e[0] == 'A')); }
        found = myos_is_known_dll(name);
        if (!all_known && !found) return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    int p = 0;
    const char *prefix = MYOS_WINE_SYSTEM32_DIR;      /* KnownDlls live in the system directory */
    while (prefix[p] && p < (int)sizeof(path) - 1) { path[p] = prefix[p]; p++; }
    for (int i = 0; name[i] && p < (int)sizeof(path) - 1; i++) path[p++] = name[i];
    path[p] = 0;

    int fd = myos_fopen(path, 0);
    if (fd < 0) {
        DBG_ENTER("NTDLL-RET", "NtOpenSection-fail");
        DBG_ARG_STR("path", path);
        DBG_SEP(); DBG_ARG_HEX("status", (HANDLE)(intptr_t)STATUS_OBJECT_NAME_NOT_FOUND);
        DBG_END_ARGS();
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    uint64_t size = myos_get_fd_size(fd);
    int prot = PAGE_EXECUTE_READ;
    int h = myos_create_file_mapping(NULL, fd, prot, size);
    if (h < 0) {
        myos_fclose(fd);
        return STATUS_UNSUCCESSFUL;
    }

    *SectionHandle = myos_section_handle_out(h, ObjectAttributes);
    {
        myos_section_meta_t *sm = myos_sec_meta_ensure(h);
        if (sm) {
            memset(sm, 0, sizeof(*sm));   /* reused id: no stale name */
            sm->used = 1;
            myos_section_meta_stamp(h);
            sm->size = size;
            sm->attributes = SEC_IMAGE;
            sm->allows = PAGE_EXECUTE_READ;
            sm->access = SECTION_MAY_ALL;
            myos_fill_section_image_info(fd, size, &sm->image_info);
            strncpy(sm->path, path, sizeof(sm->path) - 1);
            sm->path[sizeof(sm->path) - 1] = '\0';
        }
    }
    myos_fclose(fd);
    DBG_ENTER("NTDLL-RET", "NtOpenSection");
    DBG_ARG_STR("path", path);
    DBG_SEP(); DBG_ARG_HEX("returned_handle", *SectionHandle);
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

#ifndef MYOS_ARM64EC
static NTSTATUS child_vm_map_data_view(HANDLE section, HANDLE process, PVOID *base,
                                       uintptr_t zero_bits, PLARGE_INTEGER offset, PSIZE_T size,
                                       SECTION_INHERIT inherit, ULONG type, ULONG protect)
{
    int id = nt_handle_to_myos_section(section);
    ULONG_PTR limit;
    if (id < 0 || id >= MYOS_MAX_SECTION_HANDLES) return STATUS_INVALID_HANDLE;
    if (!base || !size) return STATUS_INVALID_PARAMETER;
    if (inherit != ViewShare && inherit != ViewUnmap) return STATUS_INVALID_PARAMETER;
    if (type & ~MEM_TOP_DOWN) return STATUS_NOT_SUPPORTED;

    /* PAGE_* values go to the kernel as they are (CHILD_VM_DATA_* match them); executable
     * views: the Chromium sandbox broker in Firefox maps a PAGE_EXECUTE_READ section into its
     * suspended child.  PAGE_EXECUTE is mapped readable, as for private memory. */
    if (protect == PAGE_EXECUTE) protect = PAGE_EXECUTE_READ;
    if (protect != PAGE_READONLY && protect != PAGE_READWRITE && protect != PAGE_WRITECOPY &&
        protect != PAGE_EXECUTE_READ && protect != PAGE_EXECUTE_READWRITE)
        return STATUS_NOT_SUPPORTED;
    if ((protect == PAGE_READWRITE || protect == PAGE_EXECUTE_READWRITE) &&
        ntdll_section_handle_is_readonly(section))
        return STATUS_ACCESS_DENIED;

    if (!myos_section_meta_is_current(id)) myos_update_section_meta_from_mapping(id, 0);
    {
        myos_section_meta_t *sm = myos_sec_meta_get(id);
        if (sm && (sm->attributes & SEC_IMAGE)) return STATUS_NOT_SUPPORTED;
    }
    NTSTATUS status = myos_validate_zero_bits(zero_bits, STATUS_INVALID_PARAMETER_4, &limit);
    if (status != STATUS_SUCCESS) return status;

    child_vm_view_args_t req = {
        .limit = myos_zero_bits_limit_end(limit),
        .base_ptr = (uintptr_t)base, .size_ptr = (uintptr_t)size, .offset_ptr = (uintptr_t)offset,
        .mapping = (uint32_t)id, .protect = protect,
        .flags = (type & MEM_TOP_DOWN) ? CHILD_VM_VIEW_TOP_DOWN : 0
    };
    return child_vm_section(process, &req);
}
#endif

static NTSTATUS NtMapViewOfSection_impl(
    HANDLE SectionHandle,
    HANDLE ProcessHandle,
    PVOID *BaseAddress,
    uintptr_t ZeroBits,
    SIZE_T CommitSize,
    PLARGE_INTEGER SectionOffset,
    PSIZE_T ViewSize,
    SECTION_INHERIT InheritDisposition,
    ULONG AllocationType,
    ULONG Win32Protect)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtMapViewOfSection");
    DBG_ARG_HEX("SectionHandle", SectionHandle);
    DBG_SEP(); DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("ZeroBits", ZeroBits);
    DBG_SEP(); DBG_ARG_UINT("CommitSize", CommitSize);
    DBG_SEP(); DBG_ARG_HEX("SectionOffset", SectionOffset);
    DBG_SEP(); DBG_ARG_HEX("ViewSize", ViewSize);
    DBG_SEP(); DBG_ARG_UINT("InheritDisposition", InheritDisposition);
    DBG_SEP(); DBG_ARG_UINT("AllocationType", AllocationType);
    DBG_SEP(); DBG_ARG_UINT("Win32Protect", Win32Protect);
    DBG_END_ARGS();
    NTSTATUS status;
    ULONG_PTR zero_limit = 0;
    int top_down;

    if (!myos_is_current_process_handle(ProcessHandle)) {
#ifndef MYOS_ARM64EC
        return child_vm_map_data_view(SectionHandle, ProcessHandle, BaseAddress, ZeroBits,
                                      SectionOffset, ViewSize, InheritDisposition, AllocationType, Win32Protect);
#else
        return STATUS_INVALID_HANDLE;
#endif
    }

    if (!BaseAddress || !ViewSize) return STATUS_INVALID_PARAMETER;
    if (InheritDisposition != ViewShare && InheritDisposition != ViewUnmap)
        return STATUS_INVALID_PARAMETER;
    int replace_ph = (AllocationType & MYOS_MEM_REPLACE_PLACEHOLDER) != 0;
    if (AllocationType & ~(MEM_TOP_DOWN | MYOS_MEM_REPLACE_PLACEHOLDER))
        return STATUS_INVALID_PARAMETER;

    status = myos_validate_zero_bits(ZeroBits, STATUS_INVALID_PARAMETER_4, &zero_limit);
    if (status != STATUS_SUCCESS) return status;
    top_down = (AllocationType & MEM_TOP_DOWN) != 0;

    /* Handle __wine_session sentinel */
    if (SectionHandle == WINE_SESSION_SECTION_HANDLE) {
        void *base = session_mem_base;
        size_t sz = session_mem_size;
        if (!base || !sz) return STATUS_UNSUCCESSFUL;

        /* Calculate view within the session block */
        uint64_t off = SectionOffset ? SectionOffset->QuadPart : 0;
        size_t view_sz = *ViewSize ? *ViewSize : (sz - (size_t)off);
        if (off + view_sz > sz) view_sz = sz - (size_t)off;

        *BaseAddress = (PVOID)((unsigned char *)base + off);
        *ViewSize = view_sz;
        myos_wine_debug_print("[ntdll] NtMapViewOfSection: __wine_session mapped\n");
        return STATUS_SUCCESS;
    }

    if (nt_handle_to_myos_section(SectionHandle) < 0) return STATUS_INVALID_HANDLE;

    if (!myos_is_valid_private_protect(Win32Protect)) return STATUS_INVALID_PAGE_PROTECTION;
    Win32Protect &= ~MYOS_PAGE_TARGETS_INVALID;
    int prot = nt_prot_to_myos(Win32Protect);
    uint64_t offset64 = SectionOffset ? (uint64_t)SectionOffset->QuadPart : 0;
    uint64_t offset = offset64;
    uint64_t size = ViewSize ? (uint64_t)*ViewSize : 0;
    int mapping_id = nt_handle_to_myos_section(SectionHandle);
    if (!myos_section_meta_is_current(mapping_id))
        myos_update_section_meta_from_mapping(mapping_id, 0);
    myos_section_meta_t *sm = myos_sec_meta_get(mapping_id);
    uint64_t mapped;
    void *requested_base = BaseAddress ? *BaseAddress : NULL;
    uint64_t total = sm ? sm->size : 0;
    int debug_salmon = sm && virtual_ascii_icontains(sm->name, "salmon");

    if (debug_salmon) {
        DbgPrint("[SALMON-SECTION] NtMapView begin name='%s' id=%d offset=%llu view_in=%llu total=%llu protect=0x%lx base=%p\n",
                 sm->name, mapping_id, (unsigned long long)offset,
                 (unsigned long long)(ViewSize ? *ViewSize : 0), (unsigned long long)total,
                 (unsigned long)Win32Protect, requested_base);
    }

    uint64_t align_mask = replace_ph ? 0xFFFULL : (uint64_t)(MYOS_ALLOCATION_GRANULARITY - 1);
    if (offset64 & align_mask) {
        if (debug_salmon)
            DbgPrint("[SALMON-SECTION] NtMapView fail alignment offset=%llu\n",
                     (unsigned long long)offset64);
        return STATUS_MAPPED_ALIGNMENT;
    }
    if (total && offset64 >= total) {
        if (debug_salmon)
            DbgPrint("[SALMON-SECTION] NtMapView fail offset total=%llu offset=%llu\n",
                     (unsigned long long)total, (unsigned long long)offset64);
        return STATUS_INVALID_PARAMETER;
    }
    if (requested_base && ((uintptr_t)requested_base & (uintptr_t)align_mask)) {
        if (debug_salmon)
            DbgPrint("[SALMON-SECTION] NtMapView fail base alignment base=%p\n", requested_base);
        return STATUS_MAPPED_ALIGNMENT;
    }

    if (size == 0 && sm) {
        size = (offset < total) ? (total - offset) : 0;
    }
    else if (total && (uint64_t)offset + size > total) {
        if (debug_salmon)
            DbgPrint("[SALMON-SECTION] NtMapView fail view range total=%u offset=%u size=%u\n",
                     total, offset, size);
        return STATUS_INVALID_PARAMETER;
    }
    if (size == 0) {
        if (debug_salmon)
            DbgPrint("[SALMON-SECTION] NtMapView fail zero size total=%u\n", total);
        return STATUS_INVALID_PARAMETER;
    }

    (void)top_down;
    (void)zero_limit;
    if (requested_base && !myos_address_satisfies_zero_bits((uint64_t)(uintptr_t)requested_base, ZeroBits))
        return STATUS_CONFLICTING_ADDRESSES;

    if (sm && (sm->attributes & SEC_IMAGE))
    {
        if (requested_base) *BaseAddress = requested_base;
        NTSTATUS status = myos_map_sec_image_view(mapping_id, BaseAddress, ViewSize);
#if defined(__x86_64__) || defined(__aarch64__)
        /* an image of another machine was mapped (a PE32 file in a 64-bit process that is not a
         * 32-bit program's): say so, as Windows does - the loader then accepts only what it can
         * use (an IL-only .NET library, whose header it turns into a 64-bit one) */
        if (status == STATUS_SUCCESS && sm->image_info.Machine == 0x014c &&
            !*(int *)((char *)myos_arch_teb_self() + 0x180c) /* WowTebOffset */)
            return (NTSTATUS)0x4000000E;   /* STATUS_IMAGE_MACHINE_TYPE_MISMATCH */
#endif
        if (status == STATUS_SUCCESS)
        {
            DBG_ENTER("NTDLL-RET", "NtMapViewOfSection");
            DBG_ARG_HEX("mapping_id", (HANDLE)(intptr_t)mapping_id);
            DBG_SEP(); DBG_ARG_HEX("mapped_base", *BaseAddress);
            DBG_SEP(); DBG_ARG_UINT("size", (uint32_t)*ViewSize);
            DBG_SEP(); DBG_ARG_STR("kind", "sec_image");
            DBG_END_ARGS();
        }
        return status;
    }

    {   /* first what the handle was asked for, then what the section allows (viewprot.c) */
        const ULONG p = Win32Protect & 0xff;
        const ULONG need = (p & 0x44) ? SECTION_MAY_WRITE | ((p & 0x40) ? SECTION_MAY_EXECUTE : 0)
                         : p == PAGE_EXECUTE ? SECTION_MAY_EXECUTE : SECTION_MAY_READ | ((p & 0xA0) ? SECTION_MAY_EXECUTE : 0);
        ULONG has = sm ? sm->access : SECTION_MAY_ALL;
        if (ntdll_section_handle_is_readonly(SectionHandle)) has &= ~SECTION_MAY_WRITE;
        if ((has & need) != need) return STATUS_ACCESS_DENIED;
        if (sm && !(p & myos_prot_within(sm->allows))) return STATUS_SECTION_PROTECTION;
    }

    if (sm)
    {
        NTSTATUS cached = myos_map_cached_shell32_raw_file(
            mapping_id, offset, size, requested_base, prot,
            Win32Protect, BaseAddress, ViewSize);
        if (cached != STATUS_NOT_SUPPORTED) return cached;
    }

    uint64_t ph_sz = 0;
    if (replace_ph) {
        ph_sz = myos_align_up64(size, 0x1000);
        if (!requested_base || placeholder_region_find((uintptr_t)requested_base, ph_sz) < 0)
            return STATUS_INVALID_PARAMETER;
        myos_munmap(requested_base, ph_sz);
    }

    mapped = myos_fmap_view(mapping_id, (Win32Protect & 0xff) | (top_down && !requested_base ? MYOS_VIEW_DOWN : 0), offset, size,
                            (uint64_t)(uintptr_t)requested_base);
    if (mapped <= 1) {
        if (replace_ph)
            myos_mmap(requested_base, ph_sz, MYOS_PROT_READ, MYOS_MAP_RESERVE | MYOS_MAP_FIXED);
        if (debug_salmon)
            DbgPrint("[SALMON-SECTION] NtMapView fail kernel map id=%d offset=%u size=%u base=%p\n",
                     mapping_id, offset, size, requested_base);
        if (mapped == 1) return STATUS_ACCESS_DENIED;
        return requested_base ? STATUS_CONFLICTING_ADDRESSES : STATUS_NO_MEMORY;
    }

    if ((Win32Protect & PAGE_GUARD) &&
        myos_mprotect((void *)(uintptr_t)mapped, size, (uint32_t)(prot | (myos_is_writecopy(Win32Protect) ? MYOS_PROT_COW : 0))) < 0)
    {
        myos_unmap_view_of_file(mapped);
        return STATUS_NO_MEMORY;
    }

    if (myos_register_mapped_view((void *)(uintptr_t)mapped, size, mapping_id, Win32Protect, 0) < 0)
    {
        myos_unmap_view_of_file(mapped);
        return STATUS_NO_MEMORY;
    }

    *BaseAddress = (PVOID)(uintptr_t)mapped;
    *ViewSize = size;
    {
        /* a SEC_RESERVE section (whoever created it): VirtualQuery asks the kernel for the pages'
         * commit state, VirtualAlloc(MEM_COMMIT) records it there */
        int vslot = myos_find_mapped_view((void *)(uintptr_t)mapped);
        if (vslot >= 0 && myos_fmap_commit(mapping_id, MYOS_FMAP_COMMIT_QUERY, 0, 1) >= 0)
        {
            myos_mapped_views[vslot].section_offset = offset;
            myos_mapped_views[vslot].resv = 1;
        }
    }
    if (debug_salmon) {
        const uint32_t *d = (const uint32_t *)(uintptr_t)mapped;
        DbgPrint("[SALMON-SECTION] NtMapView ok name='%s' base=%p size=%u dwords=%08x %08x %08x %08x %08x %08x %08x %08x\n",
                 sm ? sm->name : "", *BaseAddress, size,
                 d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
    }
    DBG_ENTER("NTDLL-RET", "NtMapViewOfSection");
    DBG_ARG_HEX("mapping_id", (HANDLE)(intptr_t)mapping_id);
    DBG_SEP(); DBG_ARG_HEX("mapped_base", *BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("size", size);
    DBG_END_ARGS();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtUnmapViewOfSection(HANDLE ProcessHandle, PVOID BaseAddress)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtUnmapViewOfSection"); DBG_ARG_HEX("ProcessHandle", ProcessHandle); DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress); DBG_END_ARGS();
    if (!myos_is_current_process_handle(ProcessHandle)) {
#ifndef MYOS_ARM64EC
        if (!BaseAddress) return STATUS_INVALID_PARAMETER;
        child_vm_view_args_t req = { .base = (uintptr_t)BaseAddress, .flags = CHILD_VM_VIEW_UNMAP };
        return child_vm_section(ProcessHandle, &req);
#else
        return STATUS_INVALID_HANDLE;
#endif
    }
    if (!BaseAddress) return STATUS_INVALID_PARAMETER;
    int image_view = myos_find_image_view(BaseAddress);
    if (image_view >= 0)
    {
        void *view_base = myos_image_views[image_view].base;
        uint32_t size = myos_image_views[image_view].size;
        int shared_id = myos_image_views[image_view].shared_fmap_id;
        if (myos_image_views[image_view].exception_registered)
            myos_unregister_exception_info((uint64_t)(uintptr_t)view_base);
        {
            /* who unmaps an image: a DLL that vanishes under running code (svchost lost
             * ucrtbase's pages, 2026-11-15) must be attributable (first 40 per process) */
            static int img_unmap_logged;
            if (img_unmap_logged < 40)
            {
                char l[200];
                img_unmap_logged++;
                snprintf(l, sizeof(l) - 1, "[IMG-UNMAP] pid %d base=%p size=0x%x shared=%d asked=%p caller=%p\n",
                          (int)myos_get_pid(), view_base, size, shared_id, BaseAddress, __builtin_return_address(0));
                l[sizeof(l) - 1] = 0;
                myos_print(l);
            }
        }
#ifdef MYOS_ARM64EC
        { extern void myos_ec_image_mapped(void *module, size_t size, int mapped);
          myos_ec_image_mapped(myos_image_views[image_view].base, myos_image_views[image_view].size, 0); }
#endif
        myos_image_view_free_slot(image_view);
        if (shared_id >= 0 || shared_id == MYOS_SHIMG_KERNEL)
        {
            /* Copy-on-write view of a shared image: unmapping through the mapping
             * frees only this process's private copies; the shared pages stay for
             * the other processes.  A kernel shared image (myos_image_map_shared) holds
             * no reference of ours - the view was the only one. */
            int rc = myos_unmap_view_of_file((uint64_t)(uintptr_t)view_base);
            if (shared_id >= 0) myos_close_file_mapping(shared_id);
            return (rc >= 0) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        }
        return (myos_munmap(view_base, size) >= 0) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }
    {
        int mapped_view = myos_find_mapped_view(BaseAddress);
        if (mapped_view >= 0)
        {
            void *view_base = myos_mapped_views[mapped_view].base;
            uint32_t size = myos_mapped_views[mapped_view].size;
            int private_copy = myos_mapped_views[mapped_view].private_copy;
            myos_mapped_view_free_slot(mapped_view);
            if (private_copy == 2)
                return STATUS_SUCCESS;
            if (private_copy)
                return (myos_munmap(view_base, size) >= 0)
                     ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
            return (myos_unmap_view_of_file((uint64_t)(uintptr_t)view_base) >= 0)
                 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        }
    }
    return (myos_unmap_view_of_file((uint64_t)(uintptr_t)BaseAddress) >= 0) ? STATUS_SUCCESS
                                                                             : STATUS_INVALID_PARAMETER;
}

NTSTATUS ntdll_myos_unmap_view_ex(HANDLE ProcessHandle, PVOID BaseAddress, ULONG Flags)
{
    void *ph_base = NULL;
    uint64_t ph_sz = 0;
    if ((Flags & 2 /* MEM_UNMAP_WITH_TRANSIENT_BOOST / MEM_PRESERVE_PLACEHOLDER */) &&
        myos_is_current_process_handle(ProcessHandle) && BaseAddress) {
        int mv = myos_find_mapped_view(BaseAddress);
        if (mv >= 0) {
            ph_base = myos_mapped_views[mv].base;
            ph_sz = myos_align_up64(myos_mapped_views[mv].size, 0x1000);
        }
    }
    NTSTATUS st = NtUnmapViewOfSection(ProcessHandle, BaseAddress);
    if (st == STATUS_SUCCESS && ph_base && ph_sz &&
        placeholder_region_find((uintptr_t)ph_base, ph_sz) >= 0) {
        myos_mmap(ph_base, ph_sz, MYOS_PROT_READ, MYOS_MAP_RESERVE | MYOS_MAP_FIXED);
    }
    return st;
}

NTSTATUS __stdcall NtFlushVirtualMemory(
    HANDLE ProcessHandle,
    PVOID *BaseAddress,
    PSIZE_T RegionSize,
    PIO_STATUS_BLOCK IoStatusBlock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtFlushVirtualMemory");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_HEX("RegionSize", RegionSize);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_END_ARGS();
    NTSTATUS status = STATUS_SUCCESS;

    if (!myos_is_current_process_handle(ProcessHandle))
        return STATUS_INVALID_HANDLE;
    if (!BaseAddress || !*BaseAddress || !RegionSize)
        status = STATUS_INVALID_PARAMETER;
    else if (myos_find_private_alloc_slot(*BaseAddress) >= 0)
        status = STATUS_SUCCESS;
    else if (myos_flush_view_of_file((uint64_t)(uintptr_t)*BaseAddress,
                                     RegionSize ? (uint64_t)*RegionSize : 0) < 0 &&
             !myos_vmm_is_mapped((uint64_t)(uintptr_t)*BaseAddress))
        status = STATUS_NOT_MAPPED_DATA;

    if (IoStatusBlock) IoStatusBlock->Status = status;
    return status;
}

#ifndef STATUS_IMAGE_NOT_AT_BASE
#define STATUS_IMAGE_NOT_AT_BASE ((NTSTATUS)0x40000003L)
#endif
/* Failures of NtMapViewOfSection are rare and expensive for callers (Firefox:
 * "IPDL protocol error: failed to map DataPipe shared memory region" ->
 * MOZ_CRASH of the parent), so log them (max 20). */
NTSTATUS __stdcall NtMapViewOfSection(
    HANDLE SectionHandle, HANDLE ProcessHandle, PVOID *BaseAddress, uintptr_t ZeroBits,
    SIZE_T CommitSize, PLARGE_INTEGER SectionOffset, PSIZE_T ViewSize,
    SECTION_INHERIT InheritDisposition, ULONG AllocationType, ULONG Win32Protect)
{
    NTSTATUS st = NtMapViewOfSection_impl(SectionHandle, ProcessHandle, BaseAddress, ZeroBits, CommitSize,
                                          SectionOffset, ViewSize, InheritDisposition, AllocationType, Win32Protect);
    /* A 32-bit image that did not get the address its header names: Wine's
     * (unmodified) 32-bit loader applies the relocations when told so. */
    if (st == STATUS_SUCCESS && BaseAddress && *BaseAddress && myos_find_image_view(*BaseAddress) >= 0)
    {
        const uint8_t *img = (const uint8_t *)*BaseAddress;
        uint32_t lfanew = *(const uint32_t *)(img + 0x3c);
        if (*(const uint16_t *)img == 0x5A4D && lfanew < 0x1000 - 0x40 &&
            *(const uint32_t *)(img + lfanew) == 0x00004550 &&
            *(const uint16_t *)(img + lfanew + 24) == IMAGE_NT_OPTIONAL_HDR32_MAGIC &&
            *(const uint32_t *)(img + lfanew + 24 + 28) != (uint32_t)(uintptr_t)img)
            st = STATUS_IMAGE_NOT_AT_BASE;
    }
    if (st >= 0 && BaseAddress && *BaseAddress) {
        /* named data sections (shared memory between processes): which mapping went where - the
         * soak test found Open Salamander's second instance reading its task-list view at an address
         * the kernel had no view for (2026-11-21) */
        static int named_logged;
        int id = nt_handle_to_myos_section(SectionHandle);
        myos_section_meta_t *sm = myos_sec_meta_get(id);
        if (named_logged < 60 && sm && sm->name[0] &&
            myos_find_image_view(*BaseAddress) < 0) {
            char line[400];
            named_logged++;
            _snprintf(line, sizeof(line) - 1, "[NTDLL-NAMEDVIEW] pid=%d section=%p id=%d '%s' -> %p size=%llu st=0x%x\n",
                      (int)myos_get_pid(), SectionHandle, id, sm->name, *BaseAddress,
                      (unsigned long long)(ViewSize ? *ViewSize : 0), (unsigned)st);
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    if (st < 0 && st != STATUS_IMAGE_NOT_AT_BASE) {
        static int logged;
        if (logged < 20) {
            char line[220];
            int id = nt_handle_to_myos_section(SectionHandle);
            myos_section_meta_t *sm = myos_sec_meta_get(id);
            logged++;
            _snprintf(line, sizeof(line) - 1,
                      "[NTDLL-MAPVIEW] FAIL status=0x%x section=%p id=%d proc=%p offset=%lld view=%llu commit=%llu prot=0x%lx total=%u pid=%d\n",
                      (unsigned)st, SectionHandle, id, ProcessHandle,
                      (long long)(SectionOffset ? SectionOffset->QuadPart : -1),
                      (unsigned long long)(ViewSize ? *ViewSize : 0), (unsigned long long)CommitSize,
                      (unsigned long)Win32Protect,
                      sm ? (unsigned)sm->size : 0u,
                      (int)myos_get_pid());
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    return st;
}
