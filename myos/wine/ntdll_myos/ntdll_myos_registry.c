/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_registry.c — Tree-based in-memory registry for Wine on MyOS
 *
 * Replaces the flat-array registry with a proper hierarchical tree structure,
 * inspired by Wine's server/registry.c but without the Wine object system.
 *
 * Features:
 * - Unlimited keys (dynamic allocation via myos_alloc/myos_free)
 * - Unlimited values per key (dynamic array growth)
 * - Binary search on sorted subkeys for O(log n) lookup
 * - Persistence to C:\WINDOWS\SYSTEM32\REGISTRY.DAT
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_transaction.h"

extern int ntdll_get_file_handle_path(HANDLE handle, char *out, size_t out_len);
extern int ntdll_get_dir_handle_path(HANDLE handle, char *out, size_t out_len);
extern int ntdll_get_fd_from_handle(HANDLE handle);
extern NTSTATUS __attribute__((cdecl)) DbgPrint(const char *fmt, ...);

#ifndef MYOS_WINE_REGISTRY_DEBUG
#define MYOS_WINE_REGISTRY_DEBUG 0
#endif

#ifndef MYOS_WINE_HOTPATH_DEBUG
#define MYOS_WINE_HOTPATH_DEBUG 0
#endif

#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
#define REG_DEBUG_LIMIT 520
static int reg_debug_count;

static int reg_debug_take(void)
{
    if (reg_debug_count >= REG_DEBUG_LIMIT) return 0;
    reg_debug_count++;
    return 1;
}

static unsigned long reg_debug_elapsed_ms(uint64_t start_us)
{
    uint64_t now_us = myos_timer_get_monotonic_us();
    if (now_us < start_us) return 0;
    return (unsigned long)((now_us - start_us) / 1000ULL);
}
#endif

static int reg_probe_take(void)
{
#if MYOS_WINE_DEBUG && MYOS_WINE_HOTPATH_DEBUG
    static volatile unsigned long reg_probe_count;
    unsigned long n;

    if (myos_get_pid() != 6 || myos_thread_self() != 6) return 0;
    if (myos_timer_get_monotonic_us() < 7200000ULL) return 0;
    n = __sync_add_and_fetch(&reg_probe_count, 1);
    return n <= 1000;
#else
    return 0;
#endif
}

static int reg_trace_followed(HANDLE h);
static void reg_trace_follow(HANDLE h);
static void reg_probe_wstr(char *out, size_t out_len, const WCHAR *wstr, ULONG bytes)
{
    size_t pos = 0;
    ULONG chars = bytes / sizeof(WCHAR);

    if (!out || !out_len) return;
    out[0] = 0;
    if (!wstr) return;
    for (ULONG i = 0; i < chars && pos + 1 < out_len; ++i) {
        unsigned int ch = (unsigned int)wstr[i];
        out[pos++] = (ch >= 32 && ch < 127) ? (char)ch : '?';
    }
    out[pos] = 0;
}

static void reg_probe_open_begin(const char *op, HANDLE root, PUNICODE_STRING name)
{
#if MYOS_WINE_DEBUG && MYOS_WINE_HOTPATH_DEBUG
    char path[180];

    if (!reg_probe_take()) return;
    reg_probe_wstr(path, sizeof(path), name ? name->Buffer : NULL, name ? name->Length : 0);
    DbgPrint("[REG-PROBE] %s begin pid=%u tid=%u root=%p len=%lu path='%s'\n",
             op, (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             root, name ? (unsigned long)name->Length : 0, path);
#else
    (void)op;
    (void)root;
    (void)name;
#endif
}

static void reg_probe(const char *op, const char *phase, HANDLE handle,
                      unsigned long a, unsigned long b, unsigned long c)
{
#if MYOS_WINE_DEBUG && MYOS_WINE_HOTPATH_DEBUG
    if (!reg_probe_take()) return;
    DbgPrint("[REG-PROBE] %s %s pid=%u tid=%u h=%p a=%lu b=%lu c=%lu\n",
             op, phase, (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             handle, a, b, c);
#else
    (void)op;
    (void)phase;
    (void)handle;
    (void)a;
    (void)b;
    (void)c;
#endif
}

static void reg_probe_value_begin(const char *op, HANDLE handle,
                                  PUNICODE_STRING name, unsigned long info_class,
                                  unsigned long length)
{
#if MYOS_WINE_DEBUG && MYOS_WINE_HOTPATH_DEBUG
    char value_name[160];

    if (!reg_probe_take()) return;
    reg_probe_wstr(value_name, sizeof(value_name),
                   name ? name->Buffer : NULL,
                   name ? name->Length : 0);
    DbgPrint("[REG-PROBE] %s begin pid=%u tid=%u h=%p nlen=%lu class=%lu len=%lu value='%s'\n",
             op, (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
             handle, name ? (unsigned long)name->Length : 0,
             info_class, length, value_name);
#else
    (void)op;
    (void)handle;
    (void)name;
    (void)info_class;
    (void)length;
#endif
}

/* --------------------------------------------------------------------------
 * Key information structures (used by callers)
 * -------------------------------------------------------------------------- */
typedef struct _KEY_BASIC_INFORMATION {
    LARGE_INTEGER LastWriteTime;
    ULONG TitleIndex;
    ULONG NameLength;
    WCHAR Name[1];
} KEY_BASIC_INFORMATION;

typedef struct _KEY_NODE_INFORMATION {
    LARGE_INTEGER LastWriteTime;
    ULONG TitleIndex;
    ULONG ClassOffset;
    ULONG ClassLength;
    ULONG NameLength;
    WCHAR Name[1];
} KEY_NODE_INFORMATION;

typedef struct _KEY_FULL_INFORMATION {
    LARGE_INTEGER LastWriteTime;
    ULONG TitleIndex;
    ULONG ClassOffset;
    ULONG ClassLength;
    ULONG SubKeys;
    ULONG MaxNameLen;
    ULONG MaxClassLen;
    ULONG Values;
    ULONG MaxValueNameLen;
    ULONG MaxValueDataLen;
} KEY_FULL_INFORMATION;

typedef struct _KEY_VALUE_PARTIAL_INFORMATION {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataLength;
    UCHAR Data[1];
} KEY_VALUE_PARTIAL_INFORMATION;

typedef struct _KEY_VALUE_FULL_INFORMATION {
    ULONG TitleIndex;
    ULONG Type;
    ULONG DataOffset;
    ULONG DataLength;
    ULONG NameLength;
    WCHAR Name[1];
} KEY_VALUE_FULL_INFORMATION;

typedef struct _KEY_VALUE_BASIC_INFORMATION {
    ULONG TitleIndex;
    ULONG Type;
    ULONG NameLength;
    WCHAR Name[1];
} KEY_VALUE_BASIC_INFORMATION;

typedef struct _KEY_MULTIPLE_VALUE_INFORMATION {
    PUNICODE_STRING ValueName;
    ULONG DataLength;
    ULONG DataOffset;
    ULONG Type;
} KEY_MULTIPLE_VALUE_INFORMATION;

typedef struct _KEY_WRITE_TIME_INFORMATION {
    LARGE_INTEGER LastWriteTime;
} KEY_WRITE_TIME_INFORMATION;

typedef struct _KEY_WOW64_FLAGS_INFORMATION {
    ULONG Wow64Flags;
} KEY_WOW64_FLAGS_INFORMATION;

typedef struct _KEY_CONTROL_FLAGS_INFORMATION {
    ULONG ControlFlags;
} KEY_CONTROL_FLAGS_INFORMATION;

/* --------------------------------------------------------------------------
 * Tree-based registry data structures
 * -------------------------------------------------------------------------- */

/* Registry value (dynamically allocated) */
struct reg_value {
    WCHAR        *name;       /* NULL for default (unnamed) value */
    unsigned short namelen;   /* in bytes */
    unsigned int   type;      /* REG_SZ, REG_DWORD, etc. */
    unsigned int   len;       /* data length in bytes */
    void          *data;      /* dynamically allocated data */
};

/* Registry key (tree node) */
struct reg_key {
    WCHAR          *name;        /* segment name only (e.g. "FontSubstitutes") */
    unsigned short  namelen;     /* in bytes */
    struct reg_key *parent;      /* parent key (NULL = root) */
    LARGE_INTEGER   last_write_time;
    ULONG           wow64_flags;
    ULONG           control_flags;
    int             last_subkey; /* index of last used subkey (-1 = none) */
    int             nb_subkeys;  /* allocated size of subkeys array */
    struct reg_key **subkeys;    /* sorted array of child keys */
    int             last_value;  /* index of last used value (-1 = none) */
    int             nb_values;   /* allocated size of values array */
    struct reg_value *values;    /* array of values */
};

/* Handle/notify tables grow on demand. */
#define REG_HANDLE_INITIAL_SLOTS  512
/* Registry key handles: [REG_HANDLE_BASE, REG_HANDLE_END), step 4, handed out in sequence; at the end
 * of the range the sequence starts over and skips values that are still open (reg_take_handle_locked).
 * Until 2026-11-29 the sequence began at 0x7FFE0100 and never ended: the 32705th key a process opened
 * got 0x80000000 = HKEY_CLASSES_ROOT, and the ones after it values with bit 31 set, which every other
 * part of ntdll takes for WIN32SRV objects - closing such a key closed the message-queue event of
 * another process's thread (Microsoft 365's setup opens far more keys than that; its service took
 * setup.exe and its own client down this way). */
#define REG_HANDLE_BASE  0x7F000000ULL
#define REG_HANDLE_END   0x7FFE0000ULL
#define REG_NOTIFY_INITIAL_SLOTS 64
#define REG_NOTIFY_INITIAL_PATH_CHARS 512

typedef struct reg_handle_entry {
    HANDLE        handle;
    struct reg_key *key;
    uintptr_t      tx_key;
    int            kernel_id;
    int            kernel_cache_slot;
    ULONG          kernel_path_len;
    WCHAR         *kernel_path;
    ULONG          view64;       /* WoW64: opened in the 64-bit registry view (KEY_WOW64_64KEY) */
    ULONG          view32;       /* a 64-bit program opened it in the 32-bit view (KEY_WOW64_32KEY, or below such a handle) */
    ULONG          wow_fell;     /* opened in the 32-bit view, but only the 64-bit key exists: read here, written to a copy (reg_wow_own_key) */
    ULONG          watched;      /* the kernel watches the key for this handle (reg_kernel_watch) */
} reg_handle_entry_t;

typedef struct reg_tx_snapshot {
    int            used;
    uintptr_t      tx_key;
    struct reg_key *root;
} reg_tx_snapshot_t;

typedef unsigned char BOOLEAN;

#define REG_NOTIFY_CHANGE_NAME       0x01
#define REG_NOTIFY_CHANGE_ATTRIBUTES 0x02
#define REG_NOTIFY_CHANGE_LAST_SET   0x04
#define REG_NOTIFY_CHANGE_SECURITY   0x08
#define REG_NOTIFY_THREAD_AGNOSTIC   0x10000000

typedef struct reg_notify_slot {
    int             used;
    int             completed;
    int             event_id;
    int             asynchronous;
    LONG            generation;
    HANDLE          watched_handle;
    ULONG           filter;
    BOOLEAN         watch_subtree;
    HANDLE          user_event;
    PIO_APC_ROUTINE apc_routine;
    PVOID           apc_context;
    PIO_STATUS_BLOCK io_status_block;
    NTSTATUS        completion_status;
    ULONG_PTR       completion_information;
    ULONG           path_count;
    struct reg_notify_watch_path *paths;
} reg_notify_slot_t;

typedef struct reg_notify_watch_path {
    ULONG           path_len_bytes;
    WCHAR          *path;
} reg_notify_watch_path_t;

static ntdll_myos_slot_table_t reg_handles;
static ntdll_myos_slot_table_t reg_tx_snapshots;
static ntdll_myos_slot_table_t reg_notify_slots;

static ULONG_PTR next_handle = REG_HANDLE_BASE;

/* Root of the registry tree */
static struct reg_key *root_key;
static volatile LONG reg_notify_lock = 0;
static volatile LONG reg_write_time_counter = 1;

/*
 * The imported Wine registry contains many thousands of tiny keys and values.
 * MyOS' public myos_alloc() is page-granular, so using it for each registry
 * node wastes a full page per object and creates heavy alloc/free churn while
 * ntdll is still starting up. Keep registry allocations inside larger chunks.
 */
#define REG_ARENA_CHUNK_SIZE  (64 * 1024)
#define REG_ARENA_ALIGN       16
#define REG_ARENA_MAGIC       0x52454741u  /* "REGA" */

typedef struct reg_arena_chunk
{
    struct reg_arena_chunk *next;
    unsigned int size;
    unsigned int used;
    unsigned char data[1];
} reg_arena_chunk_t;

typedef struct reg_arena_header
{
    unsigned int size;
    unsigned int magic;
} reg_arena_header_t;

static reg_arena_chunk_t *reg_arena_chunks;
static volatile LONG reg_arena_lock;

static unsigned int reg_arena_align(unsigned int value)
{
    return (value + (REG_ARENA_ALIGN - 1)) & ~(REG_ARENA_ALIGN - 1);
}

static void *reg_alloc(unsigned int size)
{
    reg_arena_chunk_t *chunk;
    reg_arena_header_t *hdr;
    unsigned int need;

    if (!size) size = 1;
    if (size > UINT32_MAX - sizeof(*hdr) - sizeof(*chunk) - 2 * REG_ARENA_ALIGN)
        return NULL;
    need = reg_arena_align((unsigned int)sizeof(*hdr) + size);

    /* Open, query and notify can allocate concurrently on different threads. */
    while (__sync_lock_test_and_set(&reg_arena_lock, 1)) myos_task_yield();

    for (chunk = reg_arena_chunks; chunk; chunk = chunk->next)
    {
        if (chunk->size - chunk->used >= need) break;
    }

    if (!chunk)
    {
        unsigned int payload = need > REG_ARENA_CHUNK_SIZE ? need : REG_ARENA_CHUNK_SIZE;
        unsigned int bytes = reg_arena_align((unsigned int)sizeof(*chunk) - 1 + payload);
        chunk = (reg_arena_chunk_t *)myos_alloc(bytes);
        if (!chunk) {
            __sync_lock_release(&reg_arena_lock);
            return NULL;
        }
        chunk->next = reg_arena_chunks;
        chunk->size = payload;
        chunk->used = 0;
        reg_arena_chunks = chunk;
    }

    hdr = (reg_arena_header_t *)(chunk->data + chunk->used);
    chunk->used += need;
    hdr->size = size;
    hdr->magic = REG_ARENA_MAGIC;
    __sync_lock_release(&reg_arena_lock);
    memset(hdr + 1, 0, size);
    return hdr + 1;
}

static void reg_free(void *ptr)
{
    (void)ptr;
    /*
     * Registry memory is process-lifetime data. Individual frees are ignored;
     * all arena chunks disappear when the PE task exits and its user pages are
     * cleaned up.
     */
}

static void *reg_realloc(void *ptr, unsigned int new_size)
{
    reg_arena_header_t *old_hdr;
    unsigned int copy_size;
    void *new_ptr;

    if (!ptr) return reg_alloc(new_size);
    if (!new_size)
    {
        reg_free(ptr);
        return NULL;
    }

    old_hdr = ((reg_arena_header_t *)ptr) - 1;
    if (old_hdr->magic != REG_ARENA_MAGIC) return NULL;

    new_ptr = reg_alloc(new_size);
    if (!new_ptr) return NULL;

    copy_size = old_hdr->size < new_size ? old_hdr->size : new_size;
    memcpy(new_ptr, ptr, copy_size);
    reg_free(ptr);
    return new_ptr;
}

#define myos_alloc(size)        reg_alloc((unsigned int)(size))
#define myos_free(ptr)          reg_free((ptr))
#define myos_realloc(ptr, size) reg_realloc((ptr), (unsigned int)(size))

static int memicmp_w(const WCHAR *a, const WCHAR *b, int len_bytes);

#define REG_QUERY_CACHE_SLOTS       512
#define REG_QUERY_CACHE_NAME_BYTES  256
#define REG_QUERY_CACHE_DATA_BYTES  1024
#define REG_OPEN_CACHE_SLOTS        128
#define REG_OPEN_MISS_CACHE_SLOTS   128
#define REG_OPEN_CACHE_PATH_BYTES   1024
#define REG_OPEN_CACHE_SLOT_NONE    (-1)

typedef struct reg_query_cache_entry
{
    int      used;
    int      key_id;
    ULONG    info_class;
    ULONG    name_len;
    WCHAR    name[REG_QUERY_CACHE_NAME_BYTES / sizeof(WCHAR)];
    NTSTATUS status;
    ULONG    result_len;
    ULONG    data_len;
    unsigned char data[REG_QUERY_CACHE_DATA_BYTES];
} reg_query_cache_entry_t;

static reg_query_cache_entry_t reg_query_cache[REG_QUERY_CACHE_SLOTS];
static unsigned int reg_query_cache_next;

typedef struct reg_open_cache_entry
{
    int          used;
    int          stale;
    int          root_id;
    int          kernel_id;
    ULONG        path_len;
    unsigned int refcount;
    WCHAR        path[REG_OPEN_CACHE_PATH_BYTES / sizeof(WCHAR)];
} reg_open_cache_entry_t;

typedef struct reg_open_miss_cache_entry
{
    int          used;
    int          root_id;
    ULONG        path_len;
    WCHAR        path[REG_OPEN_CACHE_PATH_BYTES / sizeof(WCHAR)];
} reg_open_miss_cache_entry_t;

static reg_open_cache_entry_t reg_open_cache[REG_OPEN_CACHE_SLOTS];
static reg_open_miss_cache_entry_t reg_open_miss_cache[REG_OPEN_MISS_CACHE_SLOTS];
static unsigned int reg_open_cache_next;
static unsigned int reg_open_miss_cache_next;

/* Leaf spinlock protecting reg_query_cache, reg_open_cache, reg_open_miss_cache,
 * and reg_seen_*_generation across concurrent threads. Never call myos_reg_close()
 * or acquire reg_handle_lock while holding reg_cache_lock (lock order is strictly
 * reg_handle_lock -> reg_cache_lock). */
static volatile LONG reg_cache_lock = 0;

static void reg_cache_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&reg_cache_lock, 1)) myos_task_yield();
}

static void reg_cache_lock_release(void)
{
    __sync_lock_release(&reg_cache_lock);
}

/* The slots behind _next were not used since the last clear.  (A memset of the whole tables made 0.8 MB of every Windows
 * program's memory resident at the first registry change.) */
static void reg_query_cache_clear_locked(void)
{
    unsigned int n = reg_query_cache_next < REG_QUERY_CACHE_SLOTS ? reg_query_cache_next : REG_QUERY_CACHE_SLOTS;
    for (unsigned int i = 0; i < n; ++i) reg_query_cache[i].used = 0;
    reg_query_cache_next = 0;
}

static void reg_query_cache_clear(void)
{
    reg_cache_lock_acquire();
    reg_query_cache_clear_locked();
    reg_cache_lock_release();
}

static void reg_open_miss_cache_clear_locked(void)
{
    unsigned int n = reg_open_miss_cache_next < REG_OPEN_MISS_CACHE_SLOTS ? reg_open_miss_cache_next : REG_OPEN_MISS_CACHE_SLOTS;
    for (unsigned int i = 0; i < n; ++i) reg_open_miss_cache[i].used = 0;
    reg_open_miss_cache_next = 0;
}

static void reg_query_cache_clear_key_locked(int key_id)
{
    if (key_id <= 0) return;
    for (unsigned int i = 0; i < REG_QUERY_CACHE_SLOTS; ++i)
    {
        if (reg_query_cache[i].used && reg_query_cache[i].key_id == key_id)
            memset(&reg_query_cache[i], 0, sizeof(reg_query_cache[i]));
    }
}

static void reg_close_kernel_id_list(const int *ids, unsigned int count)
{
    for (unsigned int i = 0; i < count; ++i)
    {
        if (ids[i] > 0)
            myos_reg_close(ids[i]);
    }
}

static unsigned int reg_open_cache_clear_locked(int *close_ids)
{
    unsigned int nclose = 0;
    for (unsigned int i = 0; i < REG_OPEN_CACHE_SLOTS; ++i)
    {
        reg_open_cache_entry_t *entry = &reg_open_cache[i];
        if (!entry->used) continue;
        entry->stale = 1;
        if (!entry->refcount)
        {
            int kid = entry->kernel_id;
            memset(entry, 0, sizeof(*entry));
            if (kid > 0)
            {
                reg_query_cache_clear_key_locked(kid);
                if (close_ids && nclose < REG_OPEN_CACHE_SLOTS)
                    close_ids[nclose++] = kid;
            }
        }
    }
    reg_open_cache_next = 0;
    reg_open_miss_cache_clear_locked();
    return nclose;
}

/* The caches below are per process, and the registry is not: another process sets a value or creates
 * a key while this one has the key open.  The kernel counts every registry change in the KUSER page
 * (+0xF18 any change, +0xF1C changes to the key tree); what was cached under an older count is
 * dropped before a cache is asked.  Until 2026-12-01 nothing told a process about foreign changes: a
 * value stayed "not there" (or old) for as long as the reader kept its key handle - Office's
 * Click-to-Run service never saw the scenario its setup client had just written ("No executing
 * scenario", setup ended with 17002).  A kernel without the counters reads 0 = never changes. */
static unsigned int reg_seen_generation, reg_seen_key_generation;
static unsigned int reg_caches_follow_registry_locked(int *close_ids)
{
    unsigned int g = *(volatile unsigned int *)(uintptr_t)0x7FFE0F18u;
    unsigned int k;
    if (g == reg_seen_generation) return 0;
    k = *(volatile unsigned int *)(uintptr_t)0x7FFE0F1Cu;
    reg_seen_generation = g;
    reg_query_cache_clear_locked();
    if (k != reg_seen_key_generation) {
        reg_seen_key_generation = k;
        return reg_open_cache_clear_locked(close_ids); /* paths that did not exist may exist now, and the other way round */
    }
    return 0;
}

static void reg_query_cache_clear_key(int key_id)
{
    if (key_id <= 0) return;
    reg_cache_lock_acquire();
    reg_query_cache_clear_key_locked(key_id);
    reg_cache_lock_release();
}

static void reg_close_kernel_id(int kernel_id)
{
    if (kernel_id <= 0) return;
    reg_query_cache_clear_key(kernel_id);
    myos_reg_close(kernel_id);
}

static NTSTATUS reg_query_cache_short_status(ULONG info_class, ULONG length)
{
    ULONG fixed;

    switch (info_class)
    {
    case KeyValueBasicInformation:
        fixed = sizeof(KEY_VALUE_BASIC_INFORMATION);
        break;
    case KeyValuePartialInformation:
        fixed = (ULONG)offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data);
        break;
    case KeyValueFullInformation:
        fixed = (ULONG)offsetof(KEY_VALUE_FULL_INFORMATION, Name);
        break;
    default:
        fixed = 0;
        break;
    }

    return (fixed && length < fixed) ? STATUS_BUFFER_TOO_SMALL : STATUS_BUFFER_OVERFLOW;
}

static int reg_query_cache_lookup_replay(int key_id, PUNICODE_STRING value_name,
                                         ULONG info_class, PVOID buffer, ULONG length,
                                         PULONG result_len, NTSTATUS *status_out)
{
    ULONG name_len = value_name ? value_name->Length : 0;
    const WCHAR *name = value_name ? value_name->Buffer : NULL;
    int close_ids[REG_OPEN_CACHE_SLOTS];
    unsigned int nclose = 0;
    int hit = 0;

    if (name_len > REG_QUERY_CACHE_NAME_BYTES) return 0;
    if (name_len && !name) return 0;

    reg_cache_lock_acquire();
    nclose = reg_caches_follow_registry_locked(close_ids);

    for (unsigned int i = 0; i < REG_QUERY_CACHE_SLOTS; ++i)
    {
        reg_query_cache_entry_t *entry = &reg_query_cache[i];
        if (!entry->used || entry->key_id != key_id ||
            entry->info_class != info_class || entry->name_len != name_len)
            continue;
        if (!name_len || memicmp_w(entry->name, name, (int)name_len) == 0)
        {
            ULONG copy_len;
            if (result_len) *result_len = entry->result_len;
            if (entry->status != STATUS_SUCCESS) {
                if (status_out) *status_out = entry->status;
            } else {
                copy_len = entry->data_len;
                if (copy_len > length) copy_len = length;
                if (copy_len && buffer) memcpy(buffer, entry->data, copy_len);
                if (length < entry->result_len) {
                    if (status_out) *status_out = reg_query_cache_short_status(info_class, length);
                } else {
                    if (status_out) *status_out = STATUS_SUCCESS;
                }
            }
            hit = 1;
            break;
        }
    }
    reg_cache_lock_release();
    reg_close_kernel_id_list(close_ids, nclose);
    return hit;
}

static void reg_query_cache_store(int key_id, PUNICODE_STRING value_name, ULONG info_class,
                                  NTSTATUS status, PVOID buffer, ULONG result_len)
{
    reg_query_cache_entry_t *entry;
    ULONG name_len = value_name ? value_name->Length : 0;
    const WCHAR *name = value_name ? value_name->Buffer : NULL;

    if (name_len > REG_QUERY_CACHE_NAME_BYTES) return;
    if (name_len && !name) return;
    if (status != STATUS_SUCCESS && status != STATUS_OBJECT_NAME_NOT_FOUND) return;
    if (status == STATUS_SUCCESS && (!buffer || result_len > REG_QUERY_CACHE_DATA_BYTES)) return;

    reg_cache_lock_acquire();
    entry = &reg_query_cache[reg_query_cache_next++ % REG_QUERY_CACHE_SLOTS];
    memset(entry, 0, sizeof(*entry));
    entry->used = 1;
    entry->key_id = key_id;
    entry->info_class = info_class;
    entry->name_len = name_len;
    if (name_len) memcpy(entry->name, name, name_len);
    entry->status = status;
    entry->result_len = result_len;
    if (status == STATUS_SUCCESS && result_len) {
        entry->data_len = result_len;
        memcpy(entry->data, buffer, result_len);
    }
    reg_cache_lock_release();
}

static int reg_open_cache_path_equals(const reg_open_cache_entry_t *entry,
                                      int root_id, const WCHAR *path,
                                      ULONG path_len)
{
    if (!entry || !entry->used || entry->stale) return 0;
    if (entry->root_id != root_id || entry->path_len != path_len) return 0;
    if (!path_len) return 1;
    return path && memicmp_w(entry->path, path, (int)path_len) == 0;
}

static int reg_open_cache_find(int root_id, const WCHAR *path, ULONG path_len, int *kernel_id_out)
{
    int close_ids[REG_OPEN_CACHE_SLOTS];
    unsigned int nclose = 0;
    int slot = REG_OPEN_CACHE_SLOT_NONE;
    int kid = 0;

    if (kernel_id_out) *kernel_id_out = 0;
    if ((!path && path_len) || path_len > REG_OPEN_CACHE_PATH_BYTES) return REG_OPEN_CACHE_SLOT_NONE;

    reg_cache_lock_acquire();
    nclose = reg_caches_follow_registry_locked(close_ids);
    for (unsigned int i = 0; i < REG_OPEN_CACHE_SLOTS; ++i)
    {
        if (reg_open_cache_path_equals(&reg_open_cache[i], root_id, path, path_len))
        {
            reg_open_cache[i].refcount++;
            kid = reg_open_cache[i].kernel_id;
            slot = (int)i;
            break;
        }
    }
    reg_cache_lock_release();
    reg_close_kernel_id_list(close_ids, nclose);
    if (kernel_id_out) *kernel_id_out = kid;
    return slot;
}

static int reg_open_cache_addref_if_matches(int slot, int kernel_id)
{
    int ok = 0;
    if (slot < 0 || slot >= REG_OPEN_CACHE_SLOTS || kernel_id <= 0) return 0;
    reg_cache_lock_acquire();
    if (reg_open_cache[slot].used && reg_open_cache[slot].kernel_id == kernel_id)
    {
        reg_open_cache[slot].refcount++;
        ok = 1;
    }
    reg_cache_lock_release();
    return ok;
}

static int reg_open_miss_cache_find(int root_id, const WCHAR *path, ULONG path_len)
{
    int close_ids[REG_OPEN_CACHE_SLOTS];
    unsigned int nclose = 0;
    int found = 0;

    if ((!path && path_len) || path_len > REG_OPEN_CACHE_PATH_BYTES) return 0;
    reg_cache_lock_acquire();
    nclose = reg_caches_follow_registry_locked(close_ids);
    for (unsigned int i = 0; i < REG_OPEN_MISS_CACHE_SLOTS; ++i)
    {
        reg_open_miss_cache_entry_t *entry = &reg_open_miss_cache[i];
        if (!entry->used || entry->root_id != root_id || entry->path_len != path_len)
            continue;
        if (!path_len || memicmp_w(entry->path, path, (int)path_len) == 0)
        {
            found = 1;
            break;
        }
    }
    reg_cache_lock_release();
    reg_close_kernel_id_list(close_ids, nclose);
    return found;
}

static void reg_open_miss_cache_clear(void)
{
    reg_cache_lock_acquire();
    reg_open_miss_cache_clear_locked();
    reg_cache_lock_release();
}

static void reg_open_miss_cache_store(int root_id, const WCHAR *path, ULONG path_len)
{
    reg_open_miss_cache_entry_t *entry;

    if ((!path && path_len) || path_len > REG_OPEN_CACHE_PATH_BYTES) return;
    reg_cache_lock_acquire();
    entry = &reg_open_miss_cache[reg_open_miss_cache_next++ % REG_OPEN_MISS_CACHE_SLOTS];
    memset(entry, 0, sizeof(*entry));
    entry->used = 1;
    entry->root_id = root_id;
    entry->path_len = path_len;
    if (path_len) memcpy(entry->path, path, path_len);
    reg_cache_lock_release();
}

static void reg_open_cache_release(int slot)
{
    reg_open_cache_entry_t *entry;
    int close_id = 0;

    if (slot < 0 || slot >= REG_OPEN_CACHE_SLOTS) return;
    reg_cache_lock_acquire();
    entry = &reg_open_cache[slot];
    if (entry->used)
    {
        if (entry->refcount) entry->refcount--;
        if (entry->stale && !entry->refcount)
        {
            close_id = entry->kernel_id;
            memset(entry, 0, sizeof(*entry));
            if (close_id > 0)
                reg_query_cache_clear_key_locked(close_id);
        }
    }
    reg_cache_lock_release();
    if (close_id > 0)
        myos_reg_close(close_id);
}

static void reg_open_cache_clear(void)
{
    int close_ids[REG_OPEN_CACHE_SLOTS];
    unsigned int nclose;

    reg_cache_lock_acquire();
    nclose = reg_open_cache_clear_locked(close_ids);
    reg_cache_lock_release();
    reg_close_kernel_id_list(close_ids, nclose);
}

static int reg_open_cache_store(int root_id, const WCHAR *path, ULONG path_len,
                                int *kernel_id_io)
{
    int slot = REG_OPEN_CACHE_SLOT_NONE;
    int close_id = 0;
    reg_open_cache_entry_t *entry = NULL;

    if (!kernel_id_io || *kernel_id_io <= 0) return REG_OPEN_CACHE_SLOT_NONE;
    if ((!path && path_len) || path_len > REG_OPEN_CACHE_PATH_BYTES)
        return REG_OPEN_CACHE_SLOT_NONE;

    reg_cache_lock_acquire();
    for (unsigned int i = 0; i < REG_OPEN_CACHE_SLOTS; ++i)
    {
        if (reg_open_cache_path_equals(&reg_open_cache[i], root_id, path, path_len))
        {
            close_id = *kernel_id_io;
            reg_open_cache[i].refcount++;
            *kernel_id_io = reg_open_cache[i].kernel_id;
            slot = (int)i;
            if (close_id > 0)
                reg_query_cache_clear_key_locked(close_id);
            reg_cache_lock_release();
            if (close_id > 0)
                myos_reg_close(close_id);
            return slot;
        }
    }

    for (unsigned int i = 0; i < REG_OPEN_CACHE_SLOTS; ++i)
    {
        unsigned int candidate = (reg_open_cache_next + i) % REG_OPEN_CACHE_SLOTS;
        if (!reg_open_cache[candidate].used || reg_open_cache[candidate].refcount == 0)
        {
            slot = (int)candidate;
            break;
        }
    }
    if (slot == REG_OPEN_CACHE_SLOT_NONE)
    {
        reg_cache_lock_release();
        return REG_OPEN_CACHE_SLOT_NONE;
    }

    reg_open_cache_next = ((unsigned int)slot + 1) % REG_OPEN_CACHE_SLOTS;
    entry = &reg_open_cache[slot];
    if (entry->used && entry->kernel_id > 0)
    {
        close_id = entry->kernel_id;
        reg_query_cache_clear_key_locked(close_id);
    }
    memset(entry, 0, sizeof(*entry));
    entry->used = 1;
    entry->root_id = root_id;
    entry->kernel_id = *kernel_id_io;
    entry->path_len = path_len;
    entry->refcount = 1;
    if (path_len) memcpy(entry->path, path, path_len);
    reg_cache_lock_release();
    if (close_id > 0)
        myos_reg_close(close_id);
    return slot;
}

/* --------------------------------------------------------------------------
 * Helper functions
 * -------------------------------------------------------------------------- */

/* Case-insensitive WCHAR comparison with length (in bytes) */
static int memicmp_w(const WCHAR *a, const WCHAR *b, int len_bytes)
{
    int count = len_bytes / (int)sizeof(WCHAR);
    for (int i = 0; i < count; i++) {
        WCHAR ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca += ('a' - 'A');
        if (cb >= 'A' && cb <= 'Z') cb += ('a' - 'A');
        if (ca != cb) return ca - cb;
    }
    return 0;
}

/* Duplicate a WCHAR string given length in bytes */
static WCHAR *wcsdup_n(const WCHAR *s, int len_bytes)
{
    if (len_bytes <= 0) return NULL;
    WCHAR *d = (WCHAR *)myos_alloc(len_bytes + sizeof(WCHAR));
    if (!d) return NULL;
    memcpy(d, s, len_bytes);
    d[len_bytes / sizeof(WCHAR)] = 0;
    return d;
}

static LARGE_INTEGER next_key_write_time(void)
{
    LARGE_INTEGER value;
    value.QuadPart = ++reg_write_time_counter;
    return value;
}

static void reg_key_touch(struct reg_key *key)
{
    if (!key) return;
    key->last_write_time = next_key_write_time();
}

/* Allocate a new key node */
static struct reg_key *alloc_key(struct reg_key *parent, const WCHAR *name, int namelen)
{
    struct reg_key *key = (struct reg_key *)myos_alloc(sizeof(struct reg_key));
    if (!key) return NULL;
    memset(key, 0, sizeof(struct reg_key));
    key->name = wcsdup_n(name, namelen);
    key->namelen = (unsigned short)namelen;
    key->parent = parent;
    key->last_write_time = next_key_write_time();
    key->last_subkey = -1;
    key->nb_subkeys = 0;
    key->subkeys = NULL;
    key->last_value = -1;
    key->nb_values = 0;
    key->values = NULL;
    return key;
}

/* Free a key and all its children recursively */
static void free_key(struct reg_key *key)
{
    if (!key) return;
    /* Free children */
    for (int i = 0; i <= key->last_subkey; i++)
        free_key(key->subkeys[i]);
    if (key->subkeys) myos_free(key->subkeys);
    /* Free values */
    for (int i = 0; i <= key->last_value; i++) {
        if (key->values[i].name) myos_free(key->values[i].name);
        if (key->values[i].data) myos_free(key->values[i].data);
    }
    if (key->values) myos_free(key->values);
    if (key->name) myos_free(key->name);
    myos_free(key);
}

static int grow_subkeys(struct reg_key *key);
static NTSTATUS set_value(struct reg_key *key, const WCHAR *name, int namelen,
                          unsigned int type, const void *data, unsigned int datalen);
static struct reg_key *resolve_path_ex(POBJECT_ATTRIBUTES oa, int create, int *created,
                                       uintptr_t default_tx_key, uintptr_t *resolved_tx_key);
static reg_handle_entry_t *find_reg_handle_entry(HANDLE h);
static int registry_handle_is_kernel(const reg_handle_entry_t *entry);
static uintptr_t find_tx_key_by_handle(HANDLE h);
static void free_handle(HANDLE h);
#if defined(MYOS_HAS_WOW64)
static void reg_wm_drop_handle(HANDLE h);
#else
#define reg_wm_drop_handle(h) ((void)0)
#endif
static int build_key_relative_path(const struct reg_key *root, const struct reg_key *key,
                                   WCHAR *buffer, int buffer_bytes);
static int build_key_relative_path_alloc(const struct reg_key *root, const struct reg_key *key,
                                         WCHAR **path_out, ULONG *path_len_out);
static int registry_file_object_to_path(POBJECT_ATTRIBUTES oa, char *out, size_t out_len);
static void registry_notify_cancel_handle(HANDLE handle, NTSTATUS status);
static void registry_notify_signal_key(const struct reg_key *key, ULONG action);
static void registry_notify_signal_path(const WCHAR *path, ULONG path_len_bytes, ULONG action);
static void registry_notify_cancel_subtree_key(const struct reg_key *key, NTSTATUS status);
extern LONG __stdcall RtlCompareUnicodeStrings(const WCHAR *, SIZE_T, const WCHAR *, SIZE_T, BOOLEAN);

static NTSTATUS kernel_registry_open_handle(HANDLE *KeyHandle,
                                            POBJECT_ATTRIBUTES ObjectAttributes,
                                            int create,
                                            PULONG Disposition);

static void registry_notify_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&reg_notify_lock, 1)) myos_task_yield();
}

static void registry_notify_lock_release(void)
{
    __sync_lock_release(&reg_notify_lock);
}

static reg_handle_entry_t *reg_handle_slot(size_t index)
{
    return (reg_handle_entry_t *)ntdll_myos_slot_table_get(&reg_handles, index);
}

static reg_tx_snapshot_t *reg_tx_snapshot_slot(size_t index)
{
    return (reg_tx_snapshot_t *)ntdll_myos_slot_table_get(&reg_tx_snapshots, index);
}

static reg_notify_slot_t *reg_notify_slot(size_t index)
{
    return (reg_notify_slot_t *)ntdll_myos_slot_table_get(&reg_notify_slots, index);
}

static size_t reg_handle_capacity(void)
{
    return ntdll_myos_slot_table_capacity(&reg_handles);
}

static size_t reg_tx_snapshot_capacity(void)
{
    return ntdll_myos_slot_table_capacity(&reg_tx_snapshots);
}

static size_t reg_notify_capacity(void)
{
    return ntdll_myos_slot_table_capacity(&reg_notify_slots);
}

static int reg_ensure_handle_capacity(size_t index)
{
    return ntdll_myos_slot_table_ensure(&reg_handles, index,
                                        REG_HANDLE_INITIAL_SLOTS,
                                        sizeof(reg_handle_entry_t));
}

static int reg_ensure_notify_capacity(size_t index)
{
    return ntdll_myos_slot_table_ensure(&reg_notify_slots, index,
                                        REG_NOTIFY_INITIAL_SLOTS,
                                        sizeof(reg_notify_slot_t));
}

static int reg_ensure_tx_snapshot_capacity(size_t index)
{
    return ntdll_myos_slot_table_ensure(&reg_tx_snapshots, index,
                                        32,
                                        sizeof(reg_tx_snapshot_t));
}

static WCHAR *reg_dup_wpath(const WCHAR *path, ULONG path_len_bytes)
{
    WCHAR *copy;

    /* Registry paths are counted UTF-16 strings. */
    if ((!path && path_len_bytes) || path_len_bytes > 0xfffe || path_len_bytes % sizeof(WCHAR))
        return NULL;
    copy = (WCHAR *)myos_alloc(path_len_bytes + sizeof(WCHAR));
    if (!copy) return NULL;
    if (path_len_bytes) memcpy(copy, path, path_len_bytes);
    copy[path_len_bytes / sizeof(WCHAR)] = 0;
    return copy;
}

static int reg_handle_entry_active(const reg_handle_entry_t *entry)
{
    return entry && (entry->key || entry->kernel_id);
}

static void reg_clear_handle_entry(reg_handle_entry_t *entry)
{
    if (!entry) return;
    if (entry->kernel_id) {
        if (entry->kernel_cache_slot != REG_OPEN_CACHE_SLOT_NONE)
            reg_open_cache_release(entry->kernel_cache_slot);
        else
            reg_close_kernel_id(entry->kernel_id);
    }
    if (entry->kernel_path) myos_free(entry->kernel_path);
    memset(entry, 0, sizeof(*entry));
    entry->kernel_cache_slot = REG_OPEN_CACHE_SLOT_NONE;
}

static NTSTATUS reg_update_kernel_path(reg_handle_entry_t *entry)
{
    ULONG chars = REG_NOTIFY_INITIAL_PATH_CHARS;

    if (!entry || entry->kernel_id <= 0) return STATUS_INVALID_HANDLE;
    if (chars < 16) chars = 16;
    if (entry->kernel_path) {
        myos_free(entry->kernel_path);
        entry->kernel_path = NULL;
        entry->kernel_path_len = 0;
    }

    for (;;)
    {
        myos_reg_path_req_t path_req;
        WCHAR *path;
        uint32_t path_len = 0;
        NTSTATUS status;

        if (chars > 32768) return STATUS_BUFFER_TOO_SMALL;
        path = (WCHAR *)myos_alloc(chars * sizeof(WCHAR));
        if (!path) return STATUS_INSUFFICIENT_RESOURCES;

        memset(&path_req, 0, sizeof(path_req));
        path_req.key_id = entry->kernel_id;
        path_req.buffer = (uint16_t *)path;
        path_req.length = chars * sizeof(WCHAR);
        path_req.result_length = &path_len;
        status = (NTSTATUS)myos_reg_get_path(&path_req);
        if (status == STATUS_SUCCESS)
        {
            if (path_len >= chars * sizeof(WCHAR))
                path_len = (chars - 1) * sizeof(WCHAR);
            path[path_len / sizeof(WCHAR)] = 0;
            entry->kernel_path = path;
            entry->kernel_path_len = (ULONG)path_len;
            return STATUS_SUCCESS;
        }
        myos_free(path);
        if (status != STATUS_BUFFER_TOO_SMALL) return status;
        chars *= 2;
    }
}

static NTSTATUS reg_ensure_kernel_path(reg_handle_entry_t *entry)
{
    if (!entry || entry->kernel_id <= 0) return STATUS_INVALID_HANDLE;
    if (entry->kernel_path) return STATUS_SUCCESS;
    return reg_update_kernel_path(entry);
}

static int registry_path_equals(const WCHAR *a, ULONG a_len_bytes,
                                const WCHAR *b, ULONG b_len_bytes)
{
    if (a_len_bytes != b_len_bytes) return 0;
    if (!a_len_bytes) return 1;
    return memicmp_w(a, b, (int)a_len_bytes) == 0;
}

static int registry_path_has_prefix(const WCHAR *prefix, ULONG prefix_len_bytes,
                                    const WCHAR *path, ULONG path_len_bytes)
{
    ULONG prefix_chars;

    if (prefix_len_bytes > path_len_bytes) return 0;
    if (!prefix_len_bytes) return 1;
    if (memicmp_w(prefix, path, (int)prefix_len_bytes) != 0) return 0;
    if (prefix_len_bytes == path_len_bytes) return 1;
    prefix_chars = prefix_len_bytes / (ULONG)sizeof(WCHAR);
    return path[prefix_chars] == '\\';
}

static int registry_notify_path_matches(const reg_notify_slot_t *slot,
                                        const WCHAR *path, ULONG path_len_bytes,
                                        ULONG action)
{
    if (!slot || !(slot->filter & action) || !slot->paths || !slot->path_count) return 0;
    for (ULONG i = 0; i < slot->path_count; ++i) {
        const reg_notify_watch_path_t *watch = &slot->paths[i];
        if (registry_path_equals(watch->path, watch->path_len_bytes, path, path_len_bytes)) return 1;
        if (slot->watch_subtree &&
            registry_path_has_prefix(watch->path, watch->path_len_bytes, path, path_len_bytes))
            return 1;
    }
    return 0;
}

/* Asynchronous requests the kernel does not take (reg_kernel_watch): one thread finishes all of them, woken by
 * reg_notify_wake.  They had a thread each until 2026-12-24. */
static int reg_notify_wake = -1;

static void registry_notify_complete_slot_locked(reg_notify_slot_t *slot,
                                                 NTSTATUS status,
                                                 ULONG_PTR information)
{
    if (!slot || !slot->used || slot->completed) return;
    slot->completed = 1;
    slot->completion_status = status;
    slot->completion_information = information;
    if (slot->event_id >= 0) myos_event_set(slot->event_id);
    if (slot->asynchronous && reg_notify_wake >= 0) myos_event_set(reg_notify_wake);
}

static void registry_notify_free_slot_locked(reg_notify_slot_t *slot)
{
    if (!slot || !slot->used) return;
    if (slot->event_id >= 0) myos_event_close(slot->event_id);
    if (slot->paths) myos_free(slot->paths);
    memset(slot, 0, sizeof(*slot));
    slot->event_id = -1;
}

/* async=1: called from the notify worker thread after NtNotifyChangeKey
 * already returned STATUS_PENDING.  The caller's IO_STATUS_BLOCK is usually a
 * stack variable of RegNotifyChangeKeyValue (kernelbase) that is long dead by
 * now, and the APC routine must not run on a foreign thread either.  Wine's
 * server only signals the event in that case, so do the same.  Writing the
 * IOSB late corrupted the caller thread's stack (callee-saved registers came
 * back zeroed after WriteFile - the p23 intermittent crash). */
static void registry_notify_finish_ex(reg_notify_slot_t *completion, int async)
{
    if (!completion || !completion->used) return;
    if (completion->io_status_block && !async) {
        completion->io_status_block->Status = completion->completion_status;
        completion->io_status_block->Information = completion->completion_information;
    }
    if (completion->user_event) {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PLONG);
        NtSetEvent(completion->user_event, NULL);
    }
    if (completion->apc_routine && !async)
        completion->apc_routine(completion->apc_context, completion->io_status_block, 0);
}

static void registry_notify_finish(reg_notify_slot_t *completion)
{
    registry_notify_finish_ex(completion, 0);
}

static void registry_notify_worker(void *arg)
{
    (void)arg;
    for (;;) {
        if (myos_event_wait(reg_notify_wake, -1) != 0) { myos_sleep(1); continue; }
        for (size_t i = 0; i < reg_notify_capacity(); ++i) {
            reg_notify_slot_t completion, *slot;

            completion.used = 0;
            registry_notify_lock_acquire();
            slot = reg_notify_slot(i);
            if (slot && slot->used && slot->completed && slot->asynchronous) {
                completion = *slot;
                registry_notify_free_slot_locked(slot);
            }
            registry_notify_lock_release();
            if (completion.used) registry_notify_finish_ex(&completion, 1);
        }
    }
}

/* (with the notify lock) */
static int registry_notify_worker_start_locked(void)
{
    static int started;

    if (started) return 1;
    if (reg_notify_wake < 0 && (reg_notify_wake = myos_event_create(0 /* auto-reset */, 0)) < 0) return 0;
    if (myos_thread_create(registry_notify_worker, NULL, 64 * 1024) < 0) return 0;
    started = 1;
    return 1;
}

/* Have the kernel tell the program: it watches the key and signals the program's own event when any process changes it.
 * STATUS_NOT_SUPPORTED: not this way (an event of WIN32SRV, an older kernel). */
static NTSTATUS reg_kernel_watch(reg_handle_entry_t *entry, HANDLE key_handle, ULONG filter, BOOLEAN subtree, HANDLE event, int event_id)
{
    myos_reg_watch_req_t req;
    NTSTATUS status;

    memset(&req, 0, sizeof(req));
    req.op = 0;
    req.key_id = entry->kernel_id;
    req.filter = (filter & 0x0F) | (subtree ? 0x80000000u : 0);
    req.cookie = (uint32_t)myos_nth_canon(key_handle);
    if (event_id >= 0) { req.event = event_id; req.flags = 1; }
    else {
        ULONG_PTR h = (ULONG_PTR)event;
        if (!h || h > 0xFFFF) return STATUS_NOT_SUPPORTED;     /* no handle of the kernel's table */
        req.event = (int)h;
    }
    entry->watched = 1;                 /* first: another thread may close the key at once */
    status = (NTSTATUS)myos_reg_watch(&req);
    return status == (NTSTATUS)-1 ? STATUS_NOT_SUPPORTED : status;
}

/* --------------------------------------------------------------------------
 * Tree operations (inspired by Wine server/registry.c)
 * -------------------------------------------------------------------------- */

#define MIN_SUBKEYS  8
#define MIN_VALUES   8

/* Binary search on sorted subkeys — returns subkey if found, else NULL.
 * *index is set to the found position or the insertion point. */
static struct reg_key *find_subkey(const struct reg_key *key,
                                    const WCHAR *name, int namelen, int *index)
{
    int min = 0, max = key->last_subkey;
    while (min <= max) {
        int i = (min + max) / 2;
        int cmplen = key->subkeys[i]->namelen < namelen
                   ? key->subkeys[i]->namelen : namelen;
        int res = memicmp_w(key->subkeys[i]->name, name, cmplen);
        if (!res) res = key->subkeys[i]->namelen - namelen;
        if (!res) { *index = i; return key->subkeys[i]; }
        if (res > 0) max = i - 1;
        else min = i + 1;
    }
    *index = min;  /* insertion point */
    return NULL;
}

/* Grow the subkeys array (50% growth, minimum MIN_SUBKEYS) */
static int grow_subkeys(struct reg_key *key)
{
    int nb = key->nb_subkeys ? key->nb_subkeys + key->nb_subkeys / 2 : MIN_SUBKEYS;
    struct reg_key **p = (struct reg_key **)myos_realloc(key->subkeys,
                                                          nb * sizeof(*p));
    if (!p) return 0;
    key->subkeys = p;
    key->nb_subkeys = nb;
    return 1;
}

/* Grow the values array (50% growth, minimum MIN_VALUES) */
static int grow_values(struct reg_key *key)
{
    int nb = key->nb_values ? key->nb_values + key->nb_values / 2 : MIN_VALUES;
    struct reg_value *p = (struct reg_value *)myos_realloc(key->values,
                                                            nb * sizeof(*p));
    if (!p) return 0;
    /* Zero out new slots */
    memset(p + key->nb_values, 0, (nb - key->nb_values) * sizeof(*p));
    key->values = p;
    key->nb_values = nb;
    return 1;
}

/* Create a new subkey, inserting it in sorted position */
static struct reg_key *create_subkey(struct reg_key *parent,
                                      const WCHAR *name, int namelen)
{
    int index;
    struct reg_key *existing = find_subkey(parent, name, namelen, &index);
    if (existing) return existing;

    /* Need room? */
    if (parent->last_subkey + 1 >= parent->nb_subkeys) {
        if (!grow_subkeys(parent)) return NULL;
    }

    struct reg_key *child = alloc_key(parent, name, namelen);
    if (!child) return NULL;

    /* Shift entries after index to make room */
    for (int i = parent->last_subkey; i >= index; i--)
        parent->subkeys[i + 1] = parent->subkeys[i];
    parent->subkeys[index] = child;
    parent->last_subkey++;
    reg_key_touch(parent);

    return child;
}

/* Get the next path segment; returns length in bytes, advances *path and *pathlen */
static int next_segment(const WCHAR **path, int *pathlen)
{
    const WCHAR *p = *path;
    int len = *pathlen;
    int seglen = 0;

    /* Skip leading backslash */
    while (len > 0 && *p == '\\') { p++; len -= (int)sizeof(WCHAR); }

    *path = p;
    *pathlen = len;

    /* Find end of segment */
    while (seglen < len && p[seglen / (int)sizeof(WCHAR)] != '\\')
        seglen += (int)sizeof(WCHAR);

    return seglen;
}

/* Open an existing path by traversing the tree */
static struct reg_key *open_path(struct reg_key *root_node,
                                  const WCHAR *path, int pathlen)
{
    struct reg_key *key = root_node;
    while (pathlen > 0) {
        int seglen = next_segment(&path, &pathlen);
        if (seglen <= 0) break;
        int index;
        key = find_subkey(key, path, seglen, &index);
        if (!key) return NULL;
        path += seglen / sizeof(WCHAR);
        pathlen -= seglen;
    }
    return key;
}

/* Open or create a path, auto-creating missing segments */
static struct reg_key *create_path(struct reg_key *root_node,
                                    const WCHAR *path, int pathlen,
                                    int *created)
{
    struct reg_key *key = root_node;
    if (created) *created = 0;

    while (pathlen > 0) {
        int seglen = next_segment(&path, &pathlen);
        if (seglen <= 0) break;

        int index;
        struct reg_key *child = find_subkey(key, path, seglen, &index);
        if (!child) {
            child = create_subkey(key, path, seglen);
            if (!child) return NULL;
            if (created) *created = 1;
        }
        key = child;
        path += seglen / sizeof(WCHAR);
        pathlen -= seglen;
    }
    return key;
}

/* --------------------------------------------------------------------------
 * Value operations
 * -------------------------------------------------------------------------- */

/* Find a value by name (case-insensitive). namelen is in bytes. */
static struct reg_value *find_value(struct reg_key *key,
                                     const WCHAR *name, int namelen)
{
    for (int i = 0; i <= key->last_value; i++) {
        struct reg_value *v = &key->values[i];
        /* Default (unnamed) value */
        if (namelen == 0 && v->namelen == 0) return v;
        if (v->namelen == namelen && namelen > 0 &&
            memicmp_w(v->name, name, namelen) == 0)
            return v;
    }
    return NULL;
}

/* Set (or create) a value on a key */
static NTSTATUS set_value(struct reg_key *key, const WCHAR *name, int namelen,
                           unsigned int type, const void *data, unsigned int datalen)
{
    struct reg_value *val = find_value(key, name, namelen);
    if (!val) {
        /* Allocate new slot */
        if (key->last_value + 1 >= key->nb_values) {
            if (!grow_values(key)) return STATUS_INSUFFICIENT_RESOURCES;
        }
        key->last_value++;
        val = &key->values[key->last_value];
        memset(val, 0, sizeof(*val));
        val->name = wcsdup_n(name, namelen);
        val->namelen = (unsigned short)namelen;
    }

    /* Update type and data */
    val->type = type;
    if (val->data) { myos_free(val->data); val->data = NULL; }
    val->len = datalen;
    if (datalen > 0 && data) {
        val->data = myos_alloc(datalen);
        if (!val->data) return STATUS_INSUFFICIENT_RESOURCES;
        memcpy(val->data, data, datalen);
    }
    reg_key_touch(key);
    return STATUS_SUCCESS;
}

/* Delete a value from a key */
static NTSTATUS delete_value(struct reg_key *key, const WCHAR *name, int namelen)
{
    for (int i = 0; i <= key->last_value; i++) {
        struct reg_value *v = &key->values[i];
        int match = 0;
        if (namelen == 0 && v->namelen == 0) match = 1;
        else if (v->namelen == namelen && namelen > 0 &&
                 memicmp_w(v->name, name, namelen) == 0) match = 1;
        if (match) {
            if (v->name) myos_free(v->name);
            if (v->data) myos_free(v->data);
            /* Shift remaining values down */
            for (int j = i; j < key->last_value; j++)
                key->values[j] = key->values[j + 1];
            memset(&key->values[key->last_value], 0, sizeof(struct reg_value));
            key->last_value--;
            reg_key_touch(key);
            return STATUS_SUCCESS;
        }
    }
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* --------------------------------------------------------------------------
 * Handle table
 * -------------------------------------------------------------------------- */

static reg_tx_snapshot_t *find_tx_snapshot_by_key(uintptr_t tx_key)
{
    size_t capacity;

    if (!tx_key) return NULL;
    capacity = reg_tx_snapshot_capacity();
    for (size_t i = 0; i < capacity; ++i) {
        reg_tx_snapshot_t *snapshot = reg_tx_snapshot_slot(i);
        if (snapshot && snapshot->used && snapshot->tx_key == tx_key)
            return snapshot;
    }
    return NULL;
}

static NTSTATUS registry_local_create_path_ascii(const char *path)
{
    WCHAR wpath[160];

    if (!path) return STATUS_INVALID_PARAMETER;
    char_to_wchar(wpath, path, (int)(sizeof(wpath) / sizeof(wpath[0])));
    if (!create_path(root_key, wpath, (int)(ntdll_wcslen(wpath) * sizeof(WCHAR)), NULL))
        return STATUS_INSUFFICIENT_RESOURCES;
    return STATUS_SUCCESS;
}

static NTSTATUS registry_local_ensure_root(void)
{
    static const WCHAR empty[] = {0};
    NTSTATUS status;

    if (root_key) return STATUS_SUCCESS;

    root_key = alloc_key(NULL, empty, 0);
    if (!root_key) return STATUS_INSUFFICIENT_RESOURCES;

    status = registry_local_create_path_ascii("\\Registry\\Machine\\Software");
    if (!NT_SUCCESS(status)) return status;
    status = registry_local_create_path_ascii("\\Registry\\User\\S-1-5-18\\Software");
    if (!NT_SUCCESS(status)) return status;
    return STATUS_SUCCESS;
}

static struct reg_key *clone_key_tree(struct reg_key *src, struct reg_key *parent)
{
    struct reg_key *dst;

    if (!src) return NULL;
    dst = alloc_key(parent, src->name, src->namelen);
    if (!dst) return NULL;

    dst->last_write_time = src->last_write_time;
    dst->wow64_flags = src->wow64_flags;
    dst->control_flags = src->control_flags;

    if (src->nb_subkeys > 0) {
        dst->subkeys = (struct reg_key **)myos_alloc((unsigned int)(src->nb_subkeys * sizeof(*dst->subkeys)));
        if (!dst->subkeys) {
            free_key(dst);
            return NULL;
        }
        memset(dst->subkeys, 0, (size_t)src->nb_subkeys * sizeof(*dst->subkeys));
        dst->nb_subkeys = src->nb_subkeys;
        dst->last_subkey = src->last_subkey;
        for (int i = 0; i <= src->last_subkey; ++i) {
            dst->subkeys[i] = clone_key_tree(src->subkeys[i], dst);
            if (!dst->subkeys[i]) {
                free_key(dst);
                return NULL;
            }
        }
    }

    if (src->nb_values > 0) {
        dst->values = (struct reg_value *)myos_alloc((unsigned int)(src->nb_values * sizeof(*dst->values)));
        if (!dst->values) {
            free_key(dst);
            return NULL;
        }
        memset(dst->values, 0, (size_t)src->nb_values * sizeof(*dst->values));
        dst->nb_values = src->nb_values;
        dst->last_value = src->last_value;
        for (int i = 0; i <= src->last_value; ++i) {
            struct reg_value *sv = &src->values[i];
            struct reg_value *dv = &dst->values[i];

            dv->namelen = sv->namelen;
            dv->type = sv->type;
            dv->len = sv->len;
            if (sv->namelen > 0) {
                dv->name = wcsdup_n(sv->name, sv->namelen);
                if (!dv->name) {
                    free_key(dst);
                    return NULL;
                }
            }
            if (sv->len > 0 && sv->data) {
                dv->data = myos_alloc(sv->len);
                if (!dv->data) {
                    free_key(dst);
                    return NULL;
                }
                memcpy(dv->data, sv->data, sv->len);
            }
        }
    }

    return dst;
}

static reg_tx_snapshot_t *alloc_tx_snapshot_slot(void)
{
    size_t capacity;

    if (!reg_ensure_tx_snapshot_capacity(31)) return NULL;
    capacity = reg_tx_snapshot_capacity();
    for (size_t i = 0; i < capacity; ++i) {
        reg_tx_snapshot_t *slot = reg_tx_snapshot_slot(i);
        if (slot && !slot->used) return slot;
    }

    if (!reg_ensure_tx_snapshot_capacity(capacity)) return NULL;
    return reg_tx_snapshot_slot(capacity);
}

static NTSTATUS registry_tx_snapshot_get_or_create(HANDLE transaction_handle,
                                                   uintptr_t *tx_key_out,
                                                   struct reg_key **root_out)
{
    reg_tx_snapshot_t *snapshot;
    struct reg_key *snapshot_root;
    uintptr_t tx_key;
    NTSTATUS status;

    if (tx_key_out) *tx_key_out = 0;
    if (root_out) *root_out = NULL;
    if (!transaction_handle) return STATUS_NOT_IMPLEMENTED;

    status = ntdll_transaction_require_active(transaction_handle);
    if (!NT_SUCCESS(status)) return status;

    tx_key = ntdll_transaction_get_key(transaction_handle);
    if (!tx_key) return STATUS_INVALID_HANDLE;

    snapshot = find_tx_snapshot_by_key(tx_key);
    if (snapshot) {
        if (tx_key_out) *tx_key_out = tx_key;
        if (root_out) *root_out = snapshot->root;
        return STATUS_SUCCESS;
    }

    status = registry_local_ensure_root();
    if (!NT_SUCCESS(status)) return status;

    status = ntdll_transaction_add_external_ref(transaction_handle, &tx_key);
    if (!NT_SUCCESS(status)) return status;
    if (!tx_key) return STATUS_INVALID_HANDLE;

    snapshot_root = clone_key_tree(root_key, NULL);
    if (!snapshot_root) {
        ntdll_transaction_release_external_ref(tx_key);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    snapshot = alloc_tx_snapshot_slot();
    if (!snapshot) {
        free_key(snapshot_root);
        ntdll_transaction_release_external_ref(tx_key);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->used = 1;
    snapshot->tx_key = tx_key;
    snapshot->root = snapshot_root;
    if (tx_key_out) *tx_key_out = tx_key;
    if (root_out) *root_out = snapshot_root;
    return STATUS_SUCCESS;
}

static NTSTATUS registry_import_kernel_key_values(HANDLE kernel_handle, struct reg_key *dst_key)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(kernel_handle);
    ULONG length = 1024;
    unsigned char *buffer;

    if (!registry_handle_is_kernel(entry) || !dst_key) return STATUS_INVALID_HANDLE;

    buffer = (unsigned char *)myos_alloc(length);
    if (!buffer) return STATUS_INSUFFICIENT_RESOURCES;

    for (ULONG index = 0;; ++index) {
        uint32_t result_len = 0;
        NTSTATUS status;

        for (;;) {
            myos_reg_enum_value_req_t req;

            memset(&req, 0, sizeof(req));
            req.key_id = entry->kernel_id;
            req.index = index;
            req.info_class = KeyValueFullInformation;
            req.buffer = buffer;
            req.length = length;
            req.result_length = &result_len;
            status = (NTSTATUS)myos_reg_enum_value(&req);
            if ((status == STATUS_BUFFER_TOO_SMALL || status == STATUS_BUFFER_OVERFLOW) &&
                (result_len > length || length < 32768)) {
                ULONG new_length = result_len > length ? result_len : length * 2;
                unsigned char *new_buffer;

                if (new_length <= length) new_length = length * 2;
                if (new_length > 65536) return status;
                new_buffer = (unsigned char *)myos_alloc(new_length);
                if (!new_buffer) return STATUS_INSUFFICIENT_RESOURCES;
                buffer = new_buffer;
                length = new_length;
                continue;
            }
            break;
        }

        if (status == STATUS_NO_MORE_ENTRIES) return STATUS_SUCCESS;
        if (!NT_SUCCESS(status)) return status;

        {
            KEY_VALUE_FULL_INFORMATION *info = (KEY_VALUE_FULL_INFORMATION *)buffer;
            const void *data = NULL;

            if (info->DataLength > 0) {
                if (info->DataOffset > length || info->DataLength > length - info->DataOffset)
                    return STATUS_UNSUCCESSFUL;
                data = buffer + info->DataOffset;
            }

            status = set_value(dst_key, info->Name, (int)info->NameLength,
                               info->Type, data, info->DataLength);
            if (!NT_SUCCESS(status)) return status;
        }
    }
}

static int registry_oa_has_tx_root(POBJECT_ATTRIBUTES oa)
{
    return oa && oa->RootDirectory && find_tx_key_by_handle(oa->RootDirectory);
}

static NTSTATUS registry_tx_resolve_key(HANDLE transaction_handle,
                                        POBJECT_ATTRIBUTES object_attributes,
                                        int create,
                                        struct reg_key **key_out,
                                        uintptr_t *tx_key_out,
                                        PULONG disposition_out)
{
    uintptr_t tx_key = 0;
    struct reg_key *key;
    int created = 0;
    NTSTATUS status;

    if (key_out) *key_out = NULL;
    if (tx_key_out) *tx_key_out = 0;
    if (disposition_out) *disposition_out = 0;
    if (!object_attributes || !object_attributes->ObjectName) return STATUS_INVALID_PARAMETER;

    status = registry_tx_snapshot_get_or_create(transaction_handle, &tx_key, NULL);
    if (!NT_SUCCESS(status)) return status;

    key = resolve_path_ex(object_attributes, 0, NULL, tx_key, NULL);
    if (key) {
        if (disposition_out) *disposition_out = 2;
        if (tx_key_out) *tx_key_out = tx_key;
        if (key_out) *key_out = key;
        return STATUS_SUCCESS;
    }

    if (!registry_oa_has_tx_root(object_attributes)) {
        HANDLE kernel_handle = NULL;
        NTSTATUS open_status = kernel_registry_open_handle(&kernel_handle, object_attributes, 0, NULL);

        if (NT_SUCCESS(open_status)) {
            key = resolve_path_ex(object_attributes, 1, &created, tx_key, NULL);
            if (!key) {
                free_handle(kernel_handle);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            status = registry_import_kernel_key_values(kernel_handle, key);
            free_handle(kernel_handle);
            if (!NT_SUCCESS(status)) return status;
            if (disposition_out) *disposition_out = 2;
            if (tx_key_out) *tx_key_out = tx_key;
            if (key_out) *key_out = key;
            return STATUS_SUCCESS;
        }

        if (!create || open_status != STATUS_OBJECT_NAME_NOT_FOUND)
            return open_status;
    } else if (!create) {
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    if (!create) return STATUS_OBJECT_NAME_NOT_FOUND;

    key = resolve_path_ex(object_attributes, 1, &created, tx_key, NULL);
    if (!key) return STATUS_INSUFFICIENT_RESOURCES;
    if (disposition_out) *disposition_out = created ? 1 : 2;
    if (tx_key_out) *tx_key_out = tx_key;
    if (key_out) *key_out = key;
    return STATUS_SUCCESS;
}

static NTSTATUS registry_apply_snapshot_key_to_kernel(struct reg_key *snapshot_root,
                                                      struct reg_key *key)
{
    HANDLE kernel_handle = NULL;
    NTSTATUS status = STATUS_SUCCESS;

    if (!snapshot_root || !key) return STATUS_INVALID_PARAMETER;

    if (key != snapshot_root) {
        WCHAR *path = NULL;
        ULONG path_len = 0;
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES oa;
        reg_handle_entry_t *entry;

        if (build_key_relative_path_alloc(snapshot_root, key, &path, &path_len) < 0)
            return STATUS_INSUFFICIENT_RESOURCES;

        memset(&name, 0, sizeof(name));
        name.Length = (USHORT)path_len;
        name.MaximumLength = (USHORT)(path_len + sizeof(WCHAR));
        name.Buffer = path;
        memset(&oa, 0, sizeof(oa));
        oa.Length = sizeof(oa);
        oa.ObjectName = &name;

        status = kernel_registry_open_handle(&kernel_handle, &oa, 1, NULL);
        if (!NT_SUCCESS(status)) return status;
        entry = find_reg_handle_entry(kernel_handle);
        if (!registry_handle_is_kernel(entry)) {
            free_handle(kernel_handle);
            return STATUS_INVALID_HANDLE;
        }

        for (int i = 0; i <= key->last_value; ++i) {
            myos_reg_set_value_req_t req;
            struct reg_value *value = &key->values[i];

            memset(&req, 0, sizeof(req));
            req.key_id = entry->kernel_id;
            req.name = (const uint16_t *)value->name;
            req.name_len = value->namelen;
            req.type = value->type;
            req.data = value->data;
            req.data_len = value->len;
            status = (NTSTATUS)myos_reg_set_value(&req);
            if (!NT_SUCCESS(status)) {
                free_handle(kernel_handle);
                return status;
            }
            reg_query_cache_clear_key(entry->kernel_id);
        }

        free_handle(kernel_handle);
    }

    for (int i = 0; i <= key->last_subkey; ++i) {
        status = registry_apply_snapshot_key_to_kernel(snapshot_root, key->subkeys[i]);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

static struct reg_key *context_root_for_tx_key(uintptr_t tx_key)
{
    reg_tx_snapshot_t *snapshot;

    if (!tx_key) return root_key;
    snapshot = find_tx_snapshot_by_key(tx_key);
    return snapshot ? snapshot->root : NULL;
}

/* The per-process registry handle table (reg_handles slot table + next_handle)
 * is shared across all threads.  Salamander resolves shell icons concurrently
 * from many threads (NtOpenKey/NtQueryValueKey/NtClose), so without a lock two
 * allocations race on the same free slot and the same next_handle value — one
 * handle then aliases another's entry and a later query returns garbage/failure.
 * That manifests as RANDOM black icons per boot which throws the app into an
 * infinite icon-retry loop (the residual Salamander hang).  Serialize all table
 * mutations and lookups with a recursive spinlock (recursive because
 * get_or_alloc_handle calls alloc_handle).  Slots are stable across grow (chunked
 * table), so only the contents need protecting. */
static volatile LONG reg_handle_lock = 0;
static int reg_handle_lock_owner = 0;
static int reg_handle_lock_depth = 0;

static void reg_handle_lock_acquire(void)
{
    int self = (int)myos_thread_self();
    if (reg_handle_lock_owner == self) { reg_handle_lock_depth++; return; }
    while (__sync_lock_test_and_set(&reg_handle_lock, 1)) myos_task_yield();
    reg_handle_lock_owner = self;
    reg_handle_lock_depth = 1;
}

static void reg_handle_lock_release(void)
{
    if (--reg_handle_lock_depth == 0) {
        reg_handle_lock_owner = 0;
        __sync_lock_release(&reg_handle_lock);
    }
}

static reg_handle_entry_t *find_reg_handle_entry(HANDLE h)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits */
    size_t capacity;
    reg_handle_entry_t *found = NULL;

    if (!h) return NULL;
    reg_handle_lock_acquire();
    capacity = reg_handle_capacity();
    for (size_t i = 0; i < capacity; ++i) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (reg_handle_entry_active(entry) && entry->handle == h) {
            found = entry;
            break;
        }
    }
    reg_handle_lock_release();
    return found;
}

/* The next free handle value; the caller holds reg_handle_lock. */
static int reg_handle_wrapped;

static HANDLE reg_take_handle_locked(void)
{
    for (;;) {
        HANDLE h;
        if (next_handle < REG_HANDLE_BASE || next_handle >= REG_HANDLE_END) {
            if (next_handle >= REG_HANDLE_END) reg_handle_wrapped = 1;
            next_handle = REG_HANDLE_BASE;
        }
        h = (HANDLE)myos_nth_take(&next_handle);
        if (!reg_handle_wrapped) return h;
        {   /* second lap: a value handed out long ago may still be open */
            size_t capacity = reg_handle_capacity(), i;
            for (i = 0; i < capacity; ++i) {
                reg_handle_entry_t *entry = reg_handle_slot(i);
                if (reg_handle_entry_active(entry) && entry->handle == h) break;
            }
            if (i == capacity) return h;
        }
    }
}

static HANDLE alloc_handle(struct reg_key *key, uintptr_t tx_key)
{
    size_t capacity;
    HANDLE result = NULL;

    reg_handle_lock_acquire();
    if (!reg_ensure_handle_capacity(REG_HANDLE_INITIAL_SLOTS - 1)) goto done;
    capacity = reg_handle_capacity();
    for (size_t i = 0; i < capacity; i++) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (entry && !reg_handle_entry_active(entry)) {
            HANDLE h = reg_take_handle_locked();
            entry->handle = h;
            entry->key = key;
            entry->tx_key = tx_key;
            entry->kernel_id = 0;
            entry->kernel_cache_slot = REG_OPEN_CACHE_SLOT_NONE;
            entry->kernel_path_len = 0;
            entry->kernel_path = NULL;
            result = h;
            goto done;
        }
    }
    if (reg_ensure_handle_capacity(capacity)) {
        reg_handle_entry_t *entry = reg_handle_slot(capacity);
        if (entry) {
            HANDLE h = reg_take_handle_locked();
            entry->handle = h;
            entry->key = key;
            entry->tx_key = tx_key;
            entry->kernel_id = 0;
            entry->kernel_cache_slot = REG_OPEN_CACHE_SLOT_NONE;
            entry->kernel_path_len = 0;
            entry->kernel_path = NULL;
            result = h;
        }
    }
done:
    reg_handle_lock_release();
    return result;
}

static HANDLE alloc_kernel_handle_ex(int kernel_id, int cache_slot,
                                     const WCHAR *kernel_path,
                                     ULONG kernel_path_len);

static HANDLE alloc_kernel_handle(int kernel_id)
{
    return alloc_kernel_handle_ex(kernel_id, REG_OPEN_CACHE_SLOT_NONE, NULL, 0);
}

static HANDLE alloc_kernel_handle_ex(int kernel_id, int cache_slot,
                                     const WCHAR *kernel_path,
                                     ULONG kernel_path_len)
{
    size_t capacity;
    HANDLE result = NULL;

    reg_handle_lock_acquire();
    if (!reg_ensure_handle_capacity(REG_HANDLE_INITIAL_SLOTS - 1)) goto done;
    capacity = reg_handle_capacity();
    for (size_t i = 0; i < capacity; i++) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (entry && !reg_handle_entry_active(entry)) {
            HANDLE h = reg_take_handle_locked();

            memset(entry, 0, sizeof(*entry));
            entry->handle = h;
            entry->kernel_id = kernel_id;
            entry->kernel_cache_slot = cache_slot;
            if (kernel_path && kernel_path_len) {
                entry->kernel_path = reg_dup_wpath(kernel_path, kernel_path_len);
                if (entry->kernel_path)
                    entry->kernel_path_len = kernel_path_len;
            }
            result = h;
            goto done;
        }
    }
    if (reg_ensure_handle_capacity(capacity)) {
        reg_handle_entry_t *entry = reg_handle_slot(capacity);
        if (entry) {
            HANDLE h = reg_take_handle_locked();
            memset(entry, 0, sizeof(*entry));
            entry->handle = h;
            entry->kernel_id = kernel_id;
            entry->kernel_cache_slot = cache_slot;
            if (kernel_path && kernel_path_len) {
                entry->kernel_path = reg_dup_wpath(kernel_path, kernel_path_len);
                if (entry->kernel_path)
                    entry->kernel_path_len = kernel_path_len;
            }
            result = h;
        }
    }
done:
    reg_handle_lock_release();
    return result;
}

static HANDLE get_or_alloc_handle(struct reg_key *key, uintptr_t tx_key)
{
    HANDLE result = NULL;

    if (!key) return NULL;
    reg_handle_lock_acquire();
    for (size_t j = 0; j < reg_handle_capacity(); j++) {
        reg_handle_entry_t *entry = reg_handle_slot(j);
        if (entry && entry->key == key && entry->tx_key == tx_key) {
            result = entry->handle;
            goto done;
        }
    }
    result = alloc_handle(key, tx_key);  /* recursive lock — safe */
done:
    reg_handle_lock_release();
    return result;
}

static struct reg_key *find_key_by_handle(HANDLE h)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(h);
    return entry ? entry->key : NULL;
}

static uintptr_t find_tx_key_by_handle(HANDLE h)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(h);
    return entry ? entry->tx_key : 0;
}

static void free_handle(HANDLE h)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits */
    {
        reg_handle_entry_t *entry = find_reg_handle_entry(h);
        if (entry && entry->watched) {  /* closing the key signals the events of its watches */
            myos_reg_watch_req_t req;
            memset(&req, 0, sizeof(req));
            req.op = 1;
            req.cookie = (uint32_t)(ULONG_PTR)h;
            entry->watched = 0;
            myos_reg_watch(&req);
        }
    }
    registry_notify_cancel_handle(h, STATUS_CANCELLED);
    reg_wm_drop_handle(h);
    reg_handle_lock_acquire();
    for (size_t i = 0; i < reg_handle_capacity(); i++) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (entry && entry->handle == h) {
            reg_clear_handle_entry(entry);
            break;
        }
    }
    reg_handle_lock_release();
}

static void clear_handles_for_tx_key(uintptr_t tx_key)
{
    if (!tx_key) return;
    reg_handle_lock_acquire();
    for (size_t i = 0; i < reg_handle_capacity(); ++i) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (entry && entry->key && entry->tx_key == tx_key) {
            memset(entry, 0, sizeof(*entry));
        }
    }
    reg_handle_lock_release();
}

static void adopt_key_contents(struct reg_key *dst, struct reg_key *src);

static void release_tx_snapshot(reg_tx_snapshot_t *snapshot)
{
    uintptr_t tx_key;

    if (!snapshot || !snapshot->used) return;
    tx_key = snapshot->tx_key;
    clear_handles_for_tx_key(tx_key);
    if (snapshot->root) free_key(snapshot->root);
    memset(snapshot, 0, sizeof(*snapshot));
    if (tx_key) ntdll_transaction_release_external_ref(tx_key);
}

NTSTATUS ntdll_registry_transaction_commit(uintptr_t tx_key)
{
    reg_tx_snapshot_t *snapshot = find_tx_snapshot_by_key(tx_key);
    NTSTATUS status;

    if (!snapshot) return STATUS_SUCCESS;
    status = registry_apply_snapshot_key_to_kernel(snapshot->root, snapshot->root);
    if (!NT_SUCCESS(status)) return status;

    if (!root_key) {
        root_key = clone_key_tree(snapshot->root, NULL);
        if (!root_key) return STATUS_INSUFFICIENT_RESOURCES;
    } else {
        adopt_key_contents(root_key, snapshot->root);
    }
    release_tx_snapshot(snapshot);
    return STATUS_SUCCESS;
}

void ntdll_registry_transaction_rollback(uintptr_t tx_key)
{
    reg_tx_snapshot_t *snapshot = find_tx_snapshot_by_key(tx_key);
    if (!snapshot) return;
    release_tx_snapshot(snapshot);
}

static int build_key_relative_path(const struct reg_key *root, const struct reg_key *key,
                                   WCHAR *buffer, int buffer_bytes)
{
    const struct reg_key *inline_segments[64];
    const struct reg_key **segments = inline_segments;
    int segment_capacity = (int)(sizeof(inline_segments) / sizeof(inline_segments[0]));
    int segment_count = 0;
    int total_bytes = 0;
    int pos = 0;

    if (!buffer || buffer_bytes < (int)sizeof(WCHAR) || !root || !key) return -1;
    buffer[0] = 0;
    if (key == root) return 0;

    while (key && key != root) {
        if (segment_count >= segment_capacity) {
            int new_capacity = segment_capacity * 2;
            const struct reg_key **new_segments =
                (const struct reg_key **)myos_alloc((unsigned int)(new_capacity * sizeof(*new_segments)));
            if (!new_segments) return -1;
            memcpy(new_segments, segments, segment_count * sizeof(*new_segments));
            segments = new_segments;
            segment_capacity = new_capacity;
        }
        segments[segment_count++] = key;
        total_bytes += key->namelen;
        if (segment_count > 1) total_bytes += (int)sizeof(WCHAR);
        key = key->parent;
    }
    if (key != root) return -1;
    if (total_bytes + (int)sizeof(WCHAR) > buffer_bytes) return -1;

    for (int i = segment_count - 1; i >= 0; --i) {
        if (pos > 0) {
            buffer[pos / (int)sizeof(WCHAR)] = '\\';
            pos += (int)sizeof(WCHAR);
        }
        if (segments[i]->namelen > 0) {
            memcpy((UCHAR *)buffer + pos, segments[i]->name, segments[i]->namelen);
            pos += segments[i]->namelen;
        }
    }
    buffer[pos / (int)sizeof(WCHAR)] = 0;
    return pos;
}

static int build_key_relative_path_alloc(const struct reg_key *root, const struct reg_key *key,
                                         WCHAR **path_out, ULONG *path_len_out)
{
    ULONG chars = REG_NOTIFY_INITIAL_PATH_CHARS;

    if (path_out) *path_out = NULL;
    if (path_len_out) *path_len_out = 0;
    if (!path_out || !path_len_out) return -1;

    for (;;)
    {
        WCHAR *path;
        int len;

        if (chars > 32768) return -1;
        path = (WCHAR *)myos_alloc(chars * sizeof(WCHAR));
        if (!path) return -1;
        len = build_key_relative_path(root, key, path, (int)(chars * sizeof(WCHAR)));
        if (len >= 0)
        {
            *path_out = path;
            *path_len_out = (ULONG)len;
            return 0;
        }
        chars *= 2;
    }
}

static NTSTATUS registry_notify_register_paths(HANDLE key_handle,
                                               const reg_notify_watch_path_t *watch_paths,
                                               ULONG watch_path_count,
                                               ULONG filter,
                                               BOOLEAN watch_subtree,
                                               HANDLE user_event,
                                               PIO_APC_ROUTINE apc_routine,
                                               PVOID apc_context,
                                               PIO_STATUS_BLOCK io_status_block,
                                               BOOLEAN asynchronous)
{
    reg_notify_slot_t *slot = NULL;
    reg_notify_watch_path_t *slot_paths = NULL;
    int slot_index = -1;
    int event_id;
    NTSTATUS status = STATUS_SUCCESS;

    if (!watch_paths || !watch_path_count || !io_status_block) return STATUS_INVALID_PARAMETER;

    {   /* MYOS_REGNOTIFY_TRACE=1: who asks for change notifications, and where their status block lies */
        extern const char *myos_dbgenv(const char *key);
        static int trace = -1;
        static unsigned int shown;
        if (trace < 0) { const char *e; trace = 0; e = myos_dbgenv("MYOS_REGNOTIFY_TRACE"); trace = (e && *e == '1'); }
        if (trace > 0 && shown < 200) {
            char line[200];
            shown++;
            snprintf(line, sizeof(line), "[REGNOTIFY] tid %u %s handle %p iosb %p (this frame %p) event %p apc %p caller %p\n",
                     (unsigned)myos_thread_self(), asynchronous ? "async" : "SYNC", key_handle, (void *)io_status_block,
                     (void *)&slot_index, user_event, (void *)apc_routine, __builtin_return_address(0));
            myos_print(line);
        }
#if defined(__x86_64__) && !defined(__arm64ec__)
        /* a status block on the caller's own stack: watch it for writes by anyone else */
        if (trace > 0 && asynchronous) {
            extern int myos_debug_watch_write(unsigned long long addr);
            uintptr_t here = (uintptr_t)&slot_index, blk = (uintptr_t)io_status_block;
            if (blk > here && blk - here < 0x100000) myos_debug_watch_write((blk & ~7ULL) | 1);
        }
#endif
    }

    event_id = asynchronous ? -1 : myos_event_create(0 /* auto-reset */, 0 /* nonsignaled */);
    if (event_id < 0 && !asynchronous) return STATUS_INSUFFICIENT_RESOURCES;

    slot_paths = (reg_notify_watch_path_t *)myos_alloc(sizeof(*slot_paths) * watch_path_count);
    if (!slot_paths) {
        if (event_id >= 0) myos_event_close(event_id);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memset(slot_paths, 0, sizeof(*slot_paths) * watch_path_count);
    for (ULONG i = 0; i < watch_path_count; ++i) {
        slot_paths[i].path_len_bytes = watch_paths[i].path_len_bytes;
        slot_paths[i].path = reg_dup_wpath(watch_paths[i].path, watch_paths[i].path_len_bytes);
        if (!slot_paths[i].path) {
            myos_free(slot_paths);
            if (event_id >= 0) myos_event_close(event_id);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    registry_notify_lock_acquire();
    if (!reg_ensure_notify_capacity(REG_NOTIFY_INITIAL_SLOTS - 1) ||
        (asynchronous && !registry_notify_worker_start_locked())) {
        registry_notify_lock_release();
        myos_free(slot_paths);
        if (event_id >= 0) myos_event_close(event_id);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    for (size_t i = 0; i < reg_notify_capacity(); ++i) {
        reg_notify_slot_t *candidate = reg_notify_slot(i);
        if (candidate && !candidate->used) {
            slot = candidate;
            slot_index = (int)i;
            break;
        }
    }
    if (!slot) {
        size_t index = reg_notify_capacity();
        if (index <= 0x7fffffff && reg_ensure_notify_capacity(index)) {
            slot = reg_notify_slot(index);
            slot_index = (int)index;
        }
    }

    if (!slot) {
        registry_notify_lock_release();
        myos_free(slot_paths);
        if (event_id >= 0) myos_event_close(event_id);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    slot->event_id = event_id;
    slot->asynchronous = asynchronous ? 1 : 0;
    slot->generation++;
    if (!slot->generation) slot->generation = 1;
    slot->watched_handle = key_handle;
    slot->filter = filter;
    slot->watch_subtree = watch_subtree;
    slot->user_event = user_event;
    slot->apc_routine = apc_routine;
    slot->apc_context = apc_context;
    slot->io_status_block = io_status_block;
    slot->completion_status = STATUS_PENDING;
    slot->completion_information = 0;
    slot->path_count = watch_path_count;
    slot->paths = slot_paths;
    registry_notify_lock_release();

    /* An asynchronous request leaves the caller's status block alone, as Windows does (it is
     * written at completion only, and ours never is: see registry_notify_finish_ex).  The block
     * is usually a local of RegNotifyChangeKeyValue, and a layer between the program and us may
     * issue the request later than the program's call, from another frame or thread, with that
     * same pointer: Microsoft Office's App-V registry layer does, and the {STATUS_PENDING, 0}
     * written here then landed in whatever frame was at that stack address by then - a saved
     * register and a return address of a thread in NtClose or waiting for the loader lock
     * (Word died at random places, 2026-11-29). */
    if (!asynchronous) {
        io_status_block->Status = STATUS_PENDING;
        io_status_block->Information = 0;
    }

    if (asynchronous) return STATUS_PENDING;

    if (myos_event_wait(event_id, -1) != 0) status = STATUS_UNSUCCESSFUL;

    registry_notify_lock_acquire();
    if (slot->used && slot->completed) {
        reg_notify_slot_t completion = *slot;
        registry_notify_free_slot_locked(slot);
        registry_notify_lock_release();
        registry_notify_finish(&completion);
        return completion.completion_status;
    }
    if (slot->used) registry_notify_free_slot_locked(slot);
    registry_notify_lock_release();
    return status;
}

static NTSTATUS registry_notify_register(HANDLE key_handle,
                                         const struct reg_key *key,
                                         ULONG filter,
                                         BOOLEAN watch_subtree,
                                         HANDLE user_event,
                                         PIO_APC_ROUTINE apc_routine,
                                         PVOID apc_context,
                                         PIO_STATUS_BLOCK io_status_block,
                                         BOOLEAN asynchronous)
{
    reg_notify_watch_path_t watch_path;
    ULONG path_len = 0;

    if (!key) return STATUS_INVALID_PARAMETER;
    memset(&watch_path, 0, sizeof(watch_path));
    if (build_key_relative_path_alloc(root_key, key, &watch_path.path, &path_len) < 0)
        return STATUS_INSUFFICIENT_RESOURCES;
    watch_path.path_len_bytes = path_len;
    return registry_notify_register_paths(key_handle, &watch_path, 1,
                                          filter, watch_subtree, user_event,
                                          apc_routine, apc_context,
                                          io_status_block, asynchronous);
}

static void registry_notify_cancel_handle(HANDLE handle, NTSTATUS status)
{
    if (!handle) return;

    registry_notify_lock_acquire();
    for (size_t i = 0; i < reg_notify_capacity(); ++i) {
        reg_notify_slot_t *slot = reg_notify_slot(i);
        if (slot && slot->used && slot->watched_handle == handle)
            registry_notify_complete_slot_locked(slot, status, 0);
    }
    registry_notify_lock_release();
}

static void registry_notify_signal_path(const WCHAR *path, ULONG path_len_bytes, ULONG action)
{
    if (!path && path_len_bytes) return;

    registry_notify_lock_acquire();
    for (size_t i = 0; i < reg_notify_capacity(); ++i) {
        reg_notify_slot_t *slot = reg_notify_slot(i);
        if (!slot || !slot->used) continue;
        if (registry_notify_path_matches(slot, path, path_len_bytes, action))
            registry_notify_complete_slot_locked(slot, STATUS_SUCCESS, 0);
    }
    registry_notify_lock_release();
}

static void registry_notify_signal_key(const struct reg_key *key, ULONG action)
{
    WCHAR *path = NULL;
    ULONG path_len = 0;

    if (!key) return;
    if (build_key_relative_path_alloc(root_key, key, &path, &path_len) < 0) return;
    registry_notify_signal_path(path, path_len, action);
}

static void registry_notify_cancel_subtree_key(const struct reg_key *key, NTSTATUS status)
{
    WCHAR *path = NULL;
    ULONG path_len = 0;

    if (!key) return;
    if (build_key_relative_path_alloc(root_key, key, &path, &path_len) < 0) return;

    registry_notify_lock_acquire();
    for (size_t i = 0; i < reg_notify_capacity(); ++i) {
        reg_notify_slot_t *slot = reg_notify_slot(i);
        if (!slot || !slot->used) continue;
        for (ULONG j = 0; j < slot->path_count; ++j) {
            if (registry_path_has_prefix(path, path_len,
                                         slot->paths[j].path,
                                         slot->paths[j].path_len_bytes))
            {
                registry_notify_complete_slot_locked(slot, status, 0);
                break;
            }
        }
    }
    registry_notify_lock_release();
}

static int registry_handle_is_kernel(const reg_handle_entry_t *entry)
{
    return entry && entry->kernel_id > 0;
}

static void registry_notify_signal_kernel_key(reg_handle_entry_t *entry, ULONG action)
{
    if (!registry_handle_is_kernel(entry)) return;
    if (!NT_SUCCESS(reg_ensure_kernel_path(entry))) return;
    registry_notify_signal_path(entry->kernel_path, entry->kernel_path_len, action);
}

static void registry_notify_signal_kernel_parent(reg_handle_entry_t *entry, ULONG action)
{
    WCHAR *parent_path;
    ULONG parent_len;
    int chars;

    if (!registry_handle_is_kernel(entry)) return;
    if (!NT_SUCCESS(reg_ensure_kernel_path(entry))) return;
    parent_len = entry->kernel_path_len;
    parent_path = reg_dup_wpath(entry->kernel_path, parent_len);
    if (!parent_path) return;
    chars = (int)(parent_len / sizeof(WCHAR));
    while (chars > 0 && parent_path[chars - 1] != '\\') chars--;
    if (chars > 0) {
        chars--;
        parent_len = (ULONG)(chars * (int)sizeof(WCHAR));
    } else {
        parent_len = 0;
    }
    parent_path[parent_len / sizeof(WCHAR)] = 0;
    registry_notify_signal_path(parent_path, parent_len, action);
}

static void registry_notify_cancel_subtree_path(const WCHAR *path, ULONG path_len_bytes,
                                                NTSTATUS status)
{
    registry_notify_lock_acquire();
    for (size_t i = 0; i < reg_notify_capacity(); ++i) {
        reg_notify_slot_t *slot = reg_notify_slot(i);
        if (!slot || !slot->used) continue;
        for (ULONG j = 0; j < slot->path_count; ++j) {
            if (registry_path_has_prefix(path, path_len_bytes,
                                         slot->paths[j].path,
                                         slot->paths[j].path_len_bytes))
            {
                registry_notify_complete_slot_locked(slot, status, 0);
                break;
            }
        }
    }
    registry_notify_lock_release();
}

static NTSTATUS registry_notify_register_kernel(HANDLE key_handle,
                                                reg_handle_entry_t *entry,
                                                ULONG filter,
                                                BOOLEAN watch_subtree,
                                                HANDLE user_event,
                                                PIO_APC_ROUTINE apc_routine,
                                                PVOID apc_context,
                                                PIO_STATUS_BLOCK io_status_block,
                                                BOOLEAN asynchronous)
{
    reg_notify_watch_path_t watch_path;

    if (!registry_handle_is_kernel(entry)) return STATUS_INVALID_HANDLE;
    if (asynchronous && user_event && !apc_routine) {
        NTSTATUS st = reg_kernel_watch(entry, key_handle, filter, watch_subtree, user_event, -1);
        if (st == STATUS_SUCCESS) return STATUS_PENDING;
        if (st != STATUS_NOT_SUPPORTED) return st;
    } else if (!asynchronous) {
        int event_id = myos_event_create(0 /* auto-reset */, 0);
        if (event_id >= 0) {
            NTSTATUS st = reg_kernel_watch(entry, key_handle, filter, watch_subtree, NULL, event_id);
            int asked = st == STATUS_SUCCESS;
            if (asked) st = myos_event_wait(event_id, -1) == 0 ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
            myos_event_close(event_id);
            if (!asked && st != STATUS_NOT_SUPPORTED) return st;
            if (asked) {
                io_status_block->Status = st;
                io_status_block->Information = 0;
                if (user_event) { extern NTSTATUS __stdcall NtSetEvent(HANDLE, PLONG); NtSetEvent(user_event, NULL); }
                if (apc_routine) apc_routine(apc_context, io_status_block, 0);
                return st;
            }
        }
    }
    if (!NT_SUCCESS(reg_ensure_kernel_path(entry))) return STATUS_INVALID_HANDLE;
    memset(&watch_path, 0, sizeof(watch_path));
    watch_path.path_len_bytes = entry->kernel_path_len;
    watch_path.path = reg_dup_wpath(entry->kernel_path, entry->kernel_path_len);
    if (!watch_path.path) return STATUS_INSUFFICIENT_RESOURCES;
    return registry_notify_register_paths(key_handle, &watch_path, 1,
                                          filter, watch_subtree, user_event,
                                          apc_routine, apc_context,
                                          io_status_block, asynchronous);
}

static void reg_trim_registry_path(const WCHAR **path, ULONG *path_len)
{
    const WCHAR *p;
    ULONG len;

    if (!path || !path_len || !*path) return;
    p = *path;
    len = *path_len;
    while (len >= sizeof(WCHAR) && p[0] == '\\') {
        p++;
        len -= sizeof(WCHAR);
    }
    while (len >= sizeof(WCHAR) && p[(len / sizeof(WCHAR)) - 1] == '\\')
        len -= sizeof(WCHAR);
    *path = p;
    *path_len = len;
}

static int reg_build_open_cache_key(reg_handle_entry_t *root_entry,
                                    int root_id,
                                    const UNICODE_STRING *name,
                                    WCHAR *out,
                                    ULONG out_bytes,
                                    ULONG *out_len,
                                    int *cache_root_id)
{
    const WCHAR *name_buf;
    ULONG name_len;
    int name_absolute;

    if (!name || !out || !out_len || !cache_root_id) return 0;
    name_buf = name->Buffer;
    name_len = name->Length;
    if ((!name_buf && name_len) || name_len > out_bytes) return 0;

    name_absolute = (name_len >= sizeof(WCHAR) && name_buf && name_buf[0] == '\\');
    reg_trim_registry_path(&name_buf, &name_len);

    if (root_entry && root_entry->kernel_path && !name_absolute) {
        const WCHAR *root_path = root_entry->kernel_path;
        ULONG root_len = root_entry->kernel_path_len;
        ULONG need;

        reg_trim_registry_path(&root_path, &root_len);
        need = root_len + (root_len && name_len ? sizeof(WCHAR) : 0) + name_len;
        if (need > out_bytes) return 0;
        if (root_len) memcpy(out, root_path, root_len);
        if (root_len && name_len) out[root_len / sizeof(WCHAR)] = '\\';
        if (name_len) {
            ULONG pos = root_len + (root_len ? sizeof(WCHAR) : 0);
            memcpy((unsigned char *)out + pos, name_buf, name_len);
        }
        *out_len = need;
        *cache_root_id = 0;
        return 1;
    }

    if (name_len > out_bytes) return 0;
    if (name_len) memcpy(out, name_buf, name_len);
    *out_len = name_len;
    *cache_root_id = name_absolute ? 0 : root_id;
    return 1;
}

static NTSTATUS kernel_registry_open_handle(HANDLE *KeyHandle,
                                            POBJECT_ATTRIBUTES ObjectAttributes,
                                            int create,
                                            PULONG Disposition)
{
    myos_reg_open_req_t req;
    int kernel_id = 0;
    uint32_t disposition = 0;
    int root_id = 0;
    NTSTATUS status;
    HANDLE h;
    reg_handle_entry_t *root_entry = NULL;
    WCHAR cache_path[REG_OPEN_CACHE_PATH_BYTES / sizeof(WCHAR)];
    ULONG cache_path_len = 0;
    int cache_root_id = 0;
    int can_cache = 0;
    int cache_slot = REG_OPEN_CACHE_SLOT_NONE;

    if (!KeyHandle || !ObjectAttributes || !ObjectAttributes->ObjectName)
        return STATUS_INVALID_PARAMETER;

    /* HKEY_CURRENT_USER: Wine's RtlFormatCurrentUserKeyPath builds
     * \Registry\User\<token user SID> from the account's real SID (kernel
     * SID table).  The kernel registry gives an account that has no hive
     * yet a copy of S-1-5-18 (the defaults shipped in REGISTRY.DAT) on the
     * first open, so every account has its own HKCU seeded like a new
     * Windows profile; the path is passed through unchanged. */
    {
        static const WCHAR prefix[] = {'\\','R','e','g','i','s','t','r','y','\\','U','s','e','r','\\','S','-'};
        const UNICODE_STRING *name = ObjectAttributes->ObjectName;
        ULONG prefix_chars = sizeof(prefix) / sizeof(WCHAR);
        ULONG name_chars = name->Length / sizeof(WCHAR);
        static int hkcu_logged;
        if (!ObjectAttributes->RootDirectory && name->Buffer && name_chars > prefix_chars &&
            RtlCompareUnicodeStrings(name->Buffer, prefix_chars, prefix, prefix_chars, TRUE) == 0 &&
            hkcu_logged++ < 1)
        {
            char line[200]; ULONG k, n = 0;
            const char *pre = "[NTDLL-REG] HKCU hive: ";
            while (*pre) line[n++] = *pre++;
            for (k = 0; k < name_chars && n < 190; k++) line[n++] = (char)(name->Buffer[k] < 128 ? name->Buffer[k] : '?');
            line[n++] = '\n'; line[n] = 0;
            myos_print(line);
        }
    }

    reg_probe_open_begin(create ? "open-create" : "open",
                         ObjectAttributes->RootDirectory,
                         ObjectAttributes->ObjectName);

    if (ObjectAttributes->RootDirectory) {
        root_entry = find_reg_handle_entry(ObjectAttributes->RootDirectory);
        if (!root_entry) return STATUS_INVALID_HANDLE;
        if (!registry_handle_is_kernel(root_entry)) return STATUS_NOT_SUPPORTED;
        root_id = root_entry->kernel_id;
    }

    if (root_entry && !root_entry->kernel_path)
        (void)reg_ensure_kernel_path(root_entry);

    can_cache = reg_build_open_cache_key(root_entry, root_id,
                                         ObjectAttributes->ObjectName,
                                         cache_path, sizeof(cache_path),
                                         &cache_path_len, &cache_root_id);

    if (can_cache)
    {
        if (!create && reg_open_miss_cache_find(cache_root_id, cache_path, cache_path_len))
            return STATUS_OBJECT_NAME_NOT_FOUND;

        cache_slot = reg_open_cache_find(cache_root_id, cache_path, cache_path_len, &kernel_id);
        if (cache_slot != REG_OPEN_CACHE_SLOT_NONE) {
            reg_probe(create ? "open-create" : "open", "cache",
                      (HANDLE)(uintptr_t)kernel_id, (unsigned long)cache_slot,
                      (unsigned long)cache_path_len, (unsigned long)cache_root_id);
            h = alloc_kernel_handle_ex(kernel_id, cache_slot,
                                       cache_root_id == 0 ? cache_path : NULL,
                                       cache_root_id == 0 ? cache_path_len : 0);
            if (!h) {
                reg_open_cache_release(cache_slot);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            *KeyHandle = h;
            if (Disposition) *Disposition = 2;
            return STATUS_SUCCESS;
        }
    }

    memset(&req, 0, sizeof(req));
    req.root_id = root_id;
    req.path = (const uint16_t *)ObjectAttributes->ObjectName->Buffer;
    req.path_len = ObjectAttributes->ObjectName->Length;
    req.create = create ? 1u : 0u;
    req.key_id = &kernel_id;
    req.disposition = &disposition;

#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
    int dbg_log = reg_debug_take();
    uint64_t dbg_start_us = dbg_log ? myos_timer_get_monotonic_us() : 0;
    ULONG dbg_path_len = ObjectAttributes->ObjectName->Length;
    if (dbg_log)
        DbgPrint("[NTDLL-REG] open begin create=%d root_id=%d path_len=%lu\n",
                 create, root_id, (unsigned long)dbg_path_len);
#endif

    status = (NTSTATUS)myos_reg_open(&req);
    reg_probe(create ? "open-create" : "open", "done",
              (HANDLE)(uintptr_t)kernel_id, (unsigned long)status,
              (unsigned long)disposition, (unsigned long)ObjectAttributes->ObjectName->Length);
#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
    if (dbg_log)
        DbgPrint("[NTDLL-REG] open done create=%d root_id=%d status=0x%lx kernel_id=%d disp=%lu path_len=%lu dt_ms=%lu\n",
                 create, root_id, (unsigned long)status, kernel_id,
                 (unsigned long)disposition, (unsigned long)dbg_path_len,
                 reg_debug_elapsed_ms(dbg_start_us));
#endif
    if (!NT_SUCCESS(status)) {
        if (can_cache && !create && status == STATUS_OBJECT_NAME_NOT_FOUND)
            reg_open_miss_cache_store(cache_root_id, cache_path, cache_path_len);
        return status;
    }

    if (create && disposition == 1)
        reg_open_miss_cache_clear();

    if (can_cache)
        cache_slot = reg_open_cache_store(cache_root_id, cache_path, cache_path_len, &kernel_id);
    h = alloc_kernel_handle_ex(kernel_id, cache_slot,
                               (can_cache && cache_root_id == 0) ? cache_path : NULL,
                               (can_cache && cache_root_id == 0) ? cache_path_len : 0);
    if (!h) {
        if (cache_slot != REG_OPEN_CACHE_SLOT_NONE)
            reg_open_cache_release(cache_slot);
        else
            reg_close_kernel_id(kernel_id);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *KeyHandle = h;
    if (Disposition) *Disposition = disposition;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCloseKey(HANDLE KeyHandle);

/* --------------------------------------------------------------------------
 * WoW64 registry views (x86-64).
 *
 * Windows keeps a second, 32-bit view of HKLM\Software under
 * HKLM\Software\Wow6432Node (COM classes: HKLM\Software\Classes\Wow6432Node).
 * A 32-bit program is sent there unless it asks with KEY_WOW64_64KEY, a
 * 64-bit program only when it asks with KEY_WOW64_32KEY.  wineserver does
 * this in Wine; here it is done on the full path of every open / create:
 *
 *   shared   keys both views see (Windows' list: most of Classes, fonts,
 *            time zones, policies, ...): never redirected.
 *   strict   everything that is not a system key (vendor keys such as
 *            Software\7-Zip): the 32-bit view is Wow6432Node and nothing else.
 *   system   Software\Microsoft, Software\Wine and the per-bitness parts of
 *            Classes (CLSID, Interface, ...): the shipped registry has one
 *            copy of these, so an open that finds nothing under Wow6432Node
 *            falls through to the 64-bit key, and a value missing in a
 *            Wow6432Node key is read from its 64-bit twin (NtQueryValueKey).
 *            Only reading falls through.  The first value written with such a
 *            handle makes the key in the 32-bit half (reg_wow_own_key); what
 *            is deleted there is hidden from this program (reg_gone).  Until
 *            31 December 2026 both hit the 64-bit key: a 32-bit regsvr32 put
 *            its library into the 64-bit class, and /u took the class away.
 *
 * A create always goes to the 32-bit view; missing parent keys are made
 * there when the parent is visible through the 64-bit key.  Paths are
 * normalised first (an explicit ...\Wow6432Node\... names the same key).
 * Enumerating such a key lists both (reg_wm_get: the 32-bit key's entries, then the
 * twin's entries whose names it lacks; NtQueryKey counts them).  HKCU is not redirected.
 *
 * Links: 64-bit programs that ask for the 32-bit view walk through it by name (kernelbase), and on Windows some of the
 * keys on that way are links to others (reg_link_map).
 * -------------------------------------------------------------------------- */
#define REG_KEY_WOW64_64KEY 0x0100
#define REG_KEY_WOW64_32KEY 0x0200
#define REG_WOW_MAX_CHARS   (REG_OPEN_CACHE_PATH_BYTES / sizeof(WCHAR))

enum { REG_WOW_NONE, REG_WOW_SHARED, REG_WOW_SYSTEM, REG_WOW_STRICT };

/* does `path` start with the ASCII `prefix` (case-insensitive), ending at a
 * component boundary?  Returns the characters consumed, 0 = no. */
static ULONG reg_wow_prefix(const WCHAR *path, ULONG chars, const char *prefix)
{
    ULONG n = 0;
    while (prefix[n]) {
        WCHAR c;
        char p = prefix[n];
        if (n >= chars) return 0;
        c = path[n];
        if (c >= 'A' && c <= 'Z') c = (WCHAR)(c + 32);
        if (p >= 'A' && p <= 'Z') p = (char)(p + 32);
        if (c != (WCHAR)(unsigned char)p) return 0;
        n++;
    }
    if (n < chars && path[n] != '\\') return 0;
    return n;
}

static ULONG reg_wow_put(WCHAR *out, ULONG pos, const char *text)
{
    while (*text && pos < REG_WOW_MAX_CHARS) out[pos++] = (WCHAR)(unsigned char)*text++;
    return pos;
}

static ULONG reg_wow_put_w(WCHAR *out, ULONG pos, const WCHAR *text, ULONG chars)
{
    while (chars-- && pos < REG_WOW_MAX_CHARS) out[pos++] = *text++;
    return pos;
}

/* Windows' list of keys below HKLM\Software that both views share */
static const char *const reg_wow_shared[] = {
    "\\Clients", "\\Policies", "\\RegisteredApplications",
    "\\Microsoft\\COM3", "\\Microsoft\\Cryptography\\Calais\\Current", "\\Microsoft\\Cryptography\\Calais\\Readers",
    "\\Microsoft\\Cryptography\\Services", "\\Microsoft\\CTF\\SystemShared", "\\Microsoft\\CTF\\TIP",
    "\\Microsoft\\DFS", "\\Microsoft\\Driver Signing", "\\Microsoft\\EnterpriseCertificates",
    "\\Microsoft\\EventSystem", "\\Microsoft\\MSMQ", "\\Microsoft\\Non-Driver Signing",
    "\\Microsoft\\Notepad\\DefaultFonts", "\\Microsoft\\OLE", "\\Microsoft\\RAS", "\\Microsoft\\RPC",
    "\\Microsoft\\Software\\Microsoft\\Shared Tools\\MSInfo", "\\Microsoft\\SystemCertificates",
    "\\Microsoft\\TermServLicensing", "\\Microsoft\\Transaction Server",
    "\\Microsoft\\Windows\\CurrentVersion\\App Paths",
    "\\Microsoft\\Windows\\CurrentVersion\\Control Panel\\Cursors\\Schemes",
    "\\Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers",
    "\\Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons",
    "\\Microsoft\\Windows\\CurrentVersion\\Explorer\\KindMap",
    "\\Microsoft\\Windows\\CurrentVersion\\Group Policy",
    "\\Microsoft\\Windows\\CurrentVersion\\Policies",
    "\\Microsoft\\Windows\\CurrentVersion\\PreviewHandlers",
    "\\Microsoft\\Windows\\CurrentVersion\\Setup",
    "\\Microsoft\\Windows\\CurrentVersion\\Telephony\\Locations",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Console",
    "\\Microsoft\\Windows NT\\CurrentVersion\\FontDpi",
    "\\Microsoft\\Windows NT\\CurrentVersion\\FontLink",
    "\\Microsoft\\Windows NT\\CurrentVersion\\FontMapper",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Fonts",
    "\\Microsoft\\Windows NT\\CurrentVersion\\FontSubstitutes",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Gre_Initialize",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options",
    "\\Microsoft\\Windows NT\\CurrentVersion\\LanguagePack",
    "\\Microsoft\\Windows NT\\CurrentVersion\\NetworkCards",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Perflib",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Ports",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Print",
    "\\Microsoft\\Windows NT\\CurrentVersion\\ProfileList",
    "\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones",
};

static NTSTATUS reg_wow_open_abs(HANDLE *out, const WCHAR *path, ULONG chars, int create, PULONG disposition)
{
    WCHAR buf[REG_WOW_MAX_CHARS + 2];
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;

    if (chars > REG_WOW_MAX_CHARS) return STATUS_OBJECT_NAME_INVALID;
    buf[0] = '\\';
    memcpy(buf + 1, path, chars * sizeof(WCHAR));
    name.Buffer = buf;
    name.Length = (USHORT)((chars + 1) * sizeof(WCHAR));
    name.MaximumLength = name.Length;
    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.ObjectName = &name;
    *out = NULL;
    return kernel_registry_open_handle(out, &oa, create, disposition);
}

/* Can a name lead through one of the links below?  A quick look for a part of "Wow6432Node", "ControlSet001", "Time Zones". */
static int reg_names_link(const WCHAR *p, ULONG chars)
{
    for (ULONG i = 0; p && i + 3 <= chars; ++i)
        if ((p[i] == '6' && p[i + 1] == '4' && p[i + 2] == '3') || (p[i] == '0' && p[i + 1] == '0' && p[i + 2] == '1') ||
            ((p[i] | 0x20) == 'z' && (p[i + 1] | 0x20) == 'o' && (p[i + 2] | 0x20) == 'n')) return 1;
    return 0;
}

/* Keys that are links on Windows; in the kernel's registry they are plain keys (kernel/registry.c registry_follow_links moved what had
 * been written into them).  path = a full path without the backslash in front; returns the length of the path the link leads to in out,
 * 0 = no link on the way.  wow = 0: not the ones of the 32-bit view, reg_wow_map knows more about them. */
static ULONG reg_link_map(const WCHAR *path, ULONG chars, WCHAR *out, int wow)
{
    static const char *const both_views[] = { "\\AppID", "\\Protocols", "\\TypeLib" };
    static const char wow_node[] = "Registry\\Machine\\Software\\Wow6432Node", classes_wow[] = "Registry\\Machine\\Software\\Classes\\Wow6432Node";
    const WCHAR *rest;
    ULONG n, rc, i;
    int linked = 1;

    if (chars > REG_WOW_MAX_CHARS - 32) return 0;
    if ((n = reg_wow_prefix(path, chars, "Registry\\Machine\\System\\ControlSet001")))
        return reg_wow_put_w(out, reg_wow_put(out, 0, "Registry\\Machine\\System\\CurrentControlSet"), path + n, chars - n);
    if ((n = reg_wow_prefix(path, chars, "Registry\\Machine\\Software\\Microsoft\\Windows\\CurrentVersion\\Time Zones")))
        return reg_wow_put_w(out, reg_wow_put(out, 0, "Registry\\Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones"), path + n, chars - n);
    if (!wow) return 0;

    if ((n = reg_wow_prefix(path, chars, wow_node))) {
        rest = path + n; rc = chars - n;
        if (!(n = reg_wow_prefix(rest, rc, "\\Classes"))) {
            for (i = 0; i < sizeof(reg_wow_shared) / sizeof(reg_wow_shared[0]); i++)
                if (reg_wow_prefix(rest, rc, reg_wow_shared[i]))
                    return reg_wow_put_w(out, reg_wow_put(out, 0, "Registry\\Machine\\Software"), rest, rc);
            return 0;
        }
        rest += n; rc -= n;                                     /* Wow6432Node\Classes -> Classes\Wow6432Node */
    } else {
        if (!(n = reg_wow_prefix(path, chars, classes_wow))) return 0;
        rest = path + n; rc = chars - n;
        linked = 0;
    }
    for (i = 0; i < sizeof(both_views) / sizeof(both_views[0]); i++)
        if (reg_wow_prefix(rest, rc, both_views[i]))
            return reg_wow_put_w(out, reg_wow_put(out, 0, "Registry\\Machine\\Software\\Classes"), rest, rc);
    return linked ? reg_wow_put_w(out, reg_wow_put(out, 0, classes_wow), rest, rc) : 0;
}

#if defined(MYOS_HAS_WOW64)
/* the parts of HKLM\Software\Classes that exist once per view */
static const char *const reg_wow_classes_split[] = {
    "\\CLSID", "\\Interface", "\\DirectShow", "\\Media Type", "\\MediaFoundation",
};

/* Sorts a full key path (no leading backslash) into its view.  native = the
 * path in the 64-bit view, mirror = the path in the 32-bit view (system and
 * strict keys only), mirror_root = length of the Wow6432Node key the mirror
 * path lies under.  All lengths in characters. */
static int reg_wow_map(const WCHAR *path, ULONG chars,
                       WCHAR *native, ULONG *native_chars,
                       WCHAR *mirror, ULONG *mirror_chars, ULONG *mirror_root)
{
    static const char software[] = "Registry\\Machine\\Software";
    const WCHAR *rest, *sub;
    ULONG rc, n, i, pos, sc;
    int in_classes = 0;

    n = reg_wow_prefix(path, chars, software);
    if (!n || chars > REG_WOW_MAX_CHARS - 32) return REG_WOW_NONE;
    rest = path + n;
    rc = chars - n;

    /* an explicit Wow6432Node component names the same key as the plain path */
    if ((n = reg_wow_prefix(rest, rc, "\\Wow6432Node"))) {
        rest += n; rc -= n;
        if (!rc) return REG_WOW_NONE;                       /* the Wow6432Node key itself */
    } else if ((n = reg_wow_prefix(rest, rc, "\\Classes\\Wow6432Node"))) {
        rest += n; rc -= n;
        if (!rc) return REG_WOW_NONE;
        in_classes = 1;
    }
    if (!rc) return REG_WOW_NONE;                           /* HKLM\Software itself */

    if (!in_classes && (n = reg_wow_prefix(rest, rc, "\\Classes"))) {
        rest += n; rc -= n;
        in_classes = 1;
    }

    pos = reg_wow_put(native, 0, software);
    if (in_classes) pos = reg_wow_put(native, pos, "\\Classes");
    *native_chars = reg_wow_put_w(native, pos, rest, rc);

    if (in_classes) {
        for (i = 0; i < sizeof(reg_wow_classes_split) / sizeof(reg_wow_classes_split[0]); i++)
            if (reg_wow_prefix(rest, rc, reg_wow_classes_split[i])) break;
        if (i == sizeof(reg_wow_classes_split) / sizeof(reg_wow_classes_split[0])) return REG_WOW_SHARED;
        pos = reg_wow_put(mirror, 0, software);
        pos = reg_wow_put(mirror, pos, "\\Classes\\Wow6432Node");
        *mirror_root = pos;
        *mirror_chars = reg_wow_put_w(mirror, pos, rest, rc);
        return REG_WOW_SYSTEM;
    }

    for (i = 0; i < sizeof(reg_wow_shared) / sizeof(reg_wow_shared[0]); i++)
        if (reg_wow_prefix(rest, rc, reg_wow_shared[i])) return REG_WOW_SHARED;

    pos = reg_wow_put(mirror, 0, software);
    pos = reg_wow_put(mirror, pos, "\\Wow6432Node");
    *mirror_root = pos;
    *mirror_chars = reg_wow_put_w(mirror, pos, rest, rc);
    sub = rest; sc = rc;
    if (reg_wow_prefix(sub, sc, "\\Microsoft") || reg_wow_prefix(sub, sc, "\\Wine")) return REG_WOW_SYSTEM;
    return REG_WOW_STRICT;
}

static ULONG reg_wow_parent_chars(const WCHAR *path, ULONG chars)
{
    while (chars && path[chars - 1] != '\\') chars--;
    return chars ? chars - 1 : 0;
}

/* What this program deleted in the 32-bit view although only the 64-bit half has it (on Windows the 32-bit half would have had one of its own, and that would be gone).  It is hidden from
 * this program from then on - "delete the first subkey until there is none" comes to its end that way - while the 64-bit half and what other programs see stay as they are.  An entry is the
 * path of a key in the 64-bit half (everything below it is hidden, too), or path + two backslashes + the name of a value.  Guarded by the lock of the handles. */
static struct { WCHAR *text; ULONG chars; } *reg_gone;
static ULONG reg_gone_count, reg_gone_room;

static int reg_gone_hit(const WCHAR *text, ULONG chars)
{
    int hit = 0;
    if (!reg_gone_count) return 0;
    reg_handle_lock_acquire();
    for (ULONG i = 0; i < reg_gone_count && !hit; i++) {
        ULONG n = reg_gone[i].chars;
        hit = n <= chars && (n == chars || text[n] == '\\') && !memicmp_w(reg_gone[i].text, text, (int)(n * sizeof(WCHAR)));
    }
    reg_handle_lock_release();
    return hit;
}

static void reg_gone_add(const WCHAR *text, ULONG chars)
{
    WCHAR *copy;
    if (reg_gone_hit(text, chars) || !(copy = reg_dup_wpath(text, chars * sizeof(WCHAR)))) return;
    reg_handle_lock_acquire();
    for (ULONG i = 0; i < reg_gone_count; ) {            /* what lies below it needs no entry any more */
        if (reg_gone[i].chars > chars && reg_gone[i].text[chars] == '\\' && !memicmp_w(reg_gone[i].text, text, (int)(chars * sizeof(WCHAR)))) {
            myos_free(reg_gone[i].text);
            reg_gone[i] = reg_gone[--reg_gone_count];
        } else i++;
    }
    if (reg_gone_count == reg_gone_room) {
        ULONG room = reg_gone_room ? reg_gone_room * 2 : 32;
        void *more = myos_alloc(room * sizeof(*reg_gone));
        if (more) {
            if (reg_gone) { memcpy(more, reg_gone, reg_gone_count * sizeof(*reg_gone)); myos_free(reg_gone); }
            reg_gone = more;
            reg_gone_room = room;
        }
    }
    if (reg_gone_count < reg_gone_room) { reg_gone[reg_gone_count].text = copy; reg_gone[reg_gone_count++].chars = chars; copy = NULL; }
    reg_handle_lock_release();
    if (copy) myos_free(copy);
}

/* the name of a subkey or a value of the key `path` of the 64-bit half, as it stands in the list; 0 = too long for it */
#define REG_GONE_CHARS (REG_WOW_MAX_CHARS + 520)
static ULONG reg_gone_name(WCHAR *out, const WCHAR *path, ULONG chars, int value, const WCHAR *name, ULONG name_bytes)
{
    ULONG n = name_bytes / sizeof(WCHAR);
    if (chars > REG_WOW_MAX_CHARS || n > 512) return 0;
    memcpy(out, path, chars * sizeof(WCHAR));
    out[chars++] = '\\';
    if (value) out[chars++] = '\\';
    if (n) memcpy(out + chars, name, n * sizeof(WCHAR));
    return chars + n;
}

/* the open with the caller's registry view applied */
static NTSTATUS reg_wow_create(HANDLE *KeyHandle, int kind, const WCHAR *native, ULONG native_chars,
                               const WCHAR *mirror, ULONG mirror_chars, ULONG mirror_root, PULONG Disposition);
static NTSTATUS kernel_registry_open_view(HANDLE *KeyHandle,
                                          POBJECT_ATTRIBUTES ObjectAttributes,
                                          int create,
                                          PULONG Disposition,
                                          ACCESS_MASK access)
{
    WCHAR full[REG_WOW_MAX_CHARS], native[REG_WOW_MAX_CHARS + 1], mirror[REG_WOW_MAX_CHARS + 1];
    ULONG full_len = 0, native_chars = 0, mirror_chars = 0, mirror_root = 0;
    reg_handle_entry_t *root_entry = NULL;
    const WCHAR *path;
    int cache_root_id = 0, kind;
    NTSTATUS status;

    if (ObjectAttributes->RootDirectory)
        root_entry = find_reg_handle_entry(ObjectAttributes->RootDirectory);

    /* A 32-bit program that asks for the 64-bit view (KEY_WOW64_64KEY, or a key below a
     * handle it opened that way) gets the plain key; the handle remembers the view so
     * that NtQueryValueKey does not answer it with the 32-bit folder values.  (An
     * installer in 64-bit mode - Inno Setup with ArchitecturesInstallIn64BitMode -
     * reads ProgramFilesDir like this and must get C:\Program Files.) */
    if (myos_wow64_is_process() &&
        ((access & REG_KEY_WOW64_64KEY) || (root_entry && root_entry->view64))) {
        status = kernel_registry_open_handle(KeyHandle, ObjectAttributes, create, Disposition);
        if (NT_SUCCESS(status)) {
            reg_handle_entry_t *e = find_reg_handle_entry(*KeyHandle);
            if (e) e->view64 = 1;
        }
        return status;
    }
    if (!myos_wow64_is_process() && !(access & REG_KEY_WOW64_32KEY) && !(root_entry && root_entry->view32))
        return kernel_registry_open_handle(KeyHandle, ObjectAttributes, create, Disposition);

    if (root_entry) {
        if (!registry_handle_is_kernel(root_entry))
            return kernel_registry_open_handle(KeyHandle, ObjectAttributes, create, Disposition);
        if (!root_entry->kernel_path) (void)reg_ensure_kernel_path(root_entry);
    }
    if (!reg_build_open_cache_key(root_entry, root_entry ? root_entry->kernel_id : 0,
                                  ObjectAttributes->ObjectName, full, sizeof(full),
                                  &full_len, &cache_root_id) || cache_root_id != 0)
        return kernel_registry_open_handle(KeyHandle, ObjectAttributes, create, Disposition);

    path = full;
    reg_trim_registry_path(&path, &full_len);
    kind = reg_wow_map(path, full_len / sizeof(WCHAR), native, &native_chars, mirror, &mirror_chars, &mirror_root);
    if (kind == REG_WOW_NONE)
        return kernel_registry_open_handle(KeyHandle, ObjectAttributes, create, Disposition);
    if (kind == REG_WOW_SHARED)
        return reg_wow_open_abs(KeyHandle, native, native_chars, create, Disposition);

    status = reg_wow_open_abs(KeyHandle, mirror, mirror_chars, 0, NULL);
    if (NT_SUCCESS(status)) {
        if (Disposition) *Disposition = 2;      /* REG_OPENED_EXISTING_KEY */
        return status;
    }
    if (status != STATUS_OBJECT_NAME_NOT_FOUND) return status;
    if (!create) {
        reg_handle_entry_t *e;
        if (kind != REG_WOW_SYSTEM || reg_gone_hit(native, native_chars)) return status;
        status = reg_wow_open_abs(KeyHandle, native, native_chars, 0, NULL);
        if (NT_SUCCESS(status) && (e = find_reg_handle_entry(*KeyHandle))) e->wow_fell = 1;
        return status;
    }
    return reg_wow_create(KeyHandle, kind, native, native_chars, mirror, mirror_chars, mirror_root, Disposition);
}

/* makes the key in the 32-bit half */
static NTSTATUS reg_wow_create(HANDLE *KeyHandle, int kind, const WCHAR *native, ULONG native_chars,
                               const WCHAR *mirror, ULONG mirror_chars, ULONG mirror_root, PULONG Disposition)
{
    ULONG parent, i;
    int visible;
    HANDLE tmp;
    NTSTATUS status = reg_wow_open_abs(KeyHandle, mirror, mirror_chars, 1, Disposition);

    if (status != STATUS_OBJECT_NAME_NOT_FOUND) return status;

    /* the parent is missing in the 32-bit view: make it when it is the view's root or
     * when the program can see it through the 64-bit key */
    parent = reg_wow_parent_chars(mirror, mirror_chars);
    if (parent < mirror_root) return status;
    visible = (parent == mirror_root);
    if (!visible && kind == REG_WOW_SYSTEM && !reg_gone_hit(native, reg_wow_parent_chars(native, native_chars))) {
        if (NT_SUCCESS(reg_wow_open_abs(&tmp, native, reg_wow_parent_chars(native, native_chars), 0, NULL))) {
            NtCloseKey(tmp);
            visible = 1;
        }
    }
    if (!visible) return status;
    for (i = mirror_root; ; ) {
        NTSTATUS st = reg_wow_open_abs(&tmp, mirror, i, 1, NULL);
        if (!NT_SUCCESS(st)) return st;
        NtCloseKey(tmp);
        if (i >= parent) break;
        for (i++; i < parent && mirror[i] != '\\'; i++) ;
    }
    return reg_wow_open_abs(KeyHandle, mirror, mirror_chars, 1, Disposition);
}

/* A handle of a system key of the 32-bit view: 1 = the key of the 32-bit half itself, 2 = it fell through to the 64-bit key; 0 = another key.  native = its path in the 64-bit half */
static int reg_wow_side(reg_handle_entry_t *entry, WCHAR *native, ULONG *native_chars)
{
    WCHAR mirror[REG_WOW_MAX_CHARS + 1];
    ULONG mirror_chars = 0, mirror_root = 0, len;
    const WCHAR *path;

    if (!entry || entry->view64 || !registry_handle_is_kernel(entry)) return 0;
    if (reg_ensure_kernel_path(entry) != STATUS_SUCCESS || !entry->kernel_path) return 0;
    path = entry->kernel_path;
    len = entry->kernel_path_len;
    reg_trim_registry_path(&path, &len);
    if (reg_wow_map(path, len / sizeof(WCHAR), native, native_chars, mirror, &mirror_chars, &mirror_root) != REG_WOW_SYSTEM) return 0;
    if (entry->wow_fell) return 2;
    return len / sizeof(WCHAR) == mirror_chars && !memicmp_w(path, mirror, (int)len);
}

/* Before something is written: a handle that fell through gets its key in the 32-bit half, and is that key from then on.  Not at the open: most programs open with all rights only to read. */
static NTSTATUS reg_wow_own_key(HANDLE h)
{
    WCHAR native[REG_WOW_MAX_CHARS + 1], mirror[REG_WOW_MAX_CHARS + 1];
    ULONG native_chars = 0, mirror_chars = 0, mirror_root = 0, len;
    reg_handle_entry_t *entry = find_reg_handle_entry(h), *own;
    const WCHAR *path;
    HANDLE tmp = NULL;
    NTSTATUS status;
    int kind;

    if (!entry || !entry->wow_fell) return STATUS_SUCCESS;
    if (reg_ensure_kernel_path(entry) != STATUS_SUCCESS || !entry->kernel_path) return STATUS_INVALID_HANDLE;
    path = entry->kernel_path;
    len = entry->kernel_path_len;
    reg_trim_registry_path(&path, &len);
    if ((kind = reg_wow_map(path, len / sizeof(WCHAR), native, &native_chars, mirror, &mirror_chars, &mirror_root)) != REG_WOW_SYSTEM) return STATUS_SUCCESS;
    status = reg_wow_open_abs(&tmp, mirror, mirror_chars, 0, NULL);          /* somebody may have made it meanwhile */
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
        status = reg_wow_create(&tmp, kind, native, native_chars, mirror, mirror_chars, mirror_root, NULL);
    if (!NT_SUCCESS(status)) return status;
    reg_wm_drop_handle(h);                               /* its lists were those of the other key */
    reg_handle_lock_acquire();
    entry = find_reg_handle_entry(h);
    own = find_reg_handle_entry(tmp);
    if (entry && own && entry->wow_fell) {
        reg_handle_entry_t was = *entry;
        entry->kernel_id = own->kernel_id; entry->kernel_cache_slot = own->kernel_cache_slot;
        entry->kernel_path = own->kernel_path; entry->kernel_path_len = own->kernel_path_len;
        own->kernel_id = was.kernel_id; own->kernel_cache_slot = was.kernel_cache_slot;
        own->kernel_path = was.kernel_path; own->kernel_path_len = was.kernel_path_len;
        entry->wow_fell = 0;
    }
    reg_handle_lock_release();
    NtCloseKey(tmp);
    return STATUS_SUCCESS;
}

/* NtQueryValueKey: the 64-bit twin of a system key in the 32-bit view (NULL = none).
 * The caller closes the handle. */
static HANDLE reg_wow_value_twin(reg_handle_entry_t *entry)
{
    WCHAR native[REG_WOW_MAX_CHARS + 1], mirror[REG_WOW_MAX_CHARS + 1];
    ULONG native_chars = 0, mirror_chars = 0, mirror_root = 0, len;
    const WCHAR *path;
    HANDLE twin = NULL;

    if (!entry || !registry_handle_is_kernel(entry) || !(myos_wow64_is_process() || entry->view32)) return NULL;
    if (entry->view64) return NULL;
    if (reg_ensure_kernel_path(entry) != STATUS_SUCCESS || !entry->kernel_path) return NULL;
    path = entry->kernel_path;
    len = entry->kernel_path_len;
    reg_trim_registry_path(&path, &len);
    if (reg_wow_map(path, len / sizeof(WCHAR), native, &native_chars, mirror, &mirror_chars, &mirror_root) != REG_WOW_SYSTEM)
        return NULL;
    if (len / sizeof(WCHAR) != mirror_chars || memicmp_w(path, mirror, (int)len)) return NULL;   /* not the 32-bit key */
    if (reg_gone_hit(native, native_chars)) return NULL;
    if (!NT_SUCCESS(reg_wow_open_abs(&twin, native, native_chars, 0, NULL))) return NULL;
    return twin;
}

/* ---- merged enumeration of a system key in the 32-bit view (2026-12-09) ----
 * The shipped registry keeps one copy of a system key (the 64-bit one); opens and value reads of
 * the 32-bit view fall through to it, so enumerating must list it too: first the entries of the
 * Wow6432Node key, then the entries of its 64-bit twin whose names it lacks.  One cache entry per
 * handle and kind (subkeys / values), rebuilt when an enumeration starts at index 0, dropped when
 * the handle closes; "no twin" is cached as well. */
#define REG_WM_SLOTS 16
typedef struct {
    HANDLE   handle;           /* NULL = free */
    int      values;           /* 0 subkeys, 1 values */
    int      twin_id;          /* kernel id of the 64-bit twin, 0 = nothing to merge */
    HANDLE   twin;
    uint32_t n32, nextra;      /* entries of the 32-bit key; extra entries from the twin */
    uint32_t *map;             /* twin indices of the extra entries */
} reg_wm_t;
static reg_wm_t reg_wm[REG_WM_SLOTS];
static volatile int reg_wm_lock_word;
static unsigned reg_wm_clock;
static void reg_wm_lock(void) { while (__sync_lock_test_and_set(&reg_wm_lock_word, 1)) myos_task_yield(); }
static void reg_wm_unlock(void) { __sync_lock_release(&reg_wm_lock_word); }

/* name of entry idx of kernel key kid (subkey or value) into buf; 0 = ok, 1 = no more, -1 = error */
static int reg_wm_name(int kid, int values, uint32_t idx, uint8_t *buf, ULONG cap, const WCHAR **name, ULONG *bytes)
{
    uint32_t rl = 0;
    NTSTATUS st;
    if (values) {
        myos_reg_enum_value_req_t r;
        memset(&r, 0, sizeof(r));
        r.key_id = kid; r.index = idx; r.info_class = 0; r.buffer = buf; r.length = cap; r.result_length = &rl;
        st = (NTSTATUS)myos_reg_enum_value(&r);
        if (st == STATUS_NO_MORE_ENTRIES) return 1;
        if (st != STATUS_SUCCESS) return -1;
        *bytes = *(ULONG *)(buf + 8); *name = (const WCHAR *)(buf + 12);
    } else {
        myos_reg_enum_key_req_t r;
        memset(&r, 0, sizeof(r));
        r.key_id = kid; r.index = idx; r.info_class = 0; r.buffer = buf; r.length = cap; r.result_length = &rl;
        st = (NTSTATUS)myos_reg_enum_key(&r);
        if (st == STATUS_NO_MORE_ENTRIES) return 1;
        if (st != STATUS_SUCCESS) return -1;
        *bytes = *(ULONG *)(buf + 12); *name = (const WCHAR *)(buf + 16);
    }
    return 0;
}
static uint32_t reg_wm_hash(const WCHAR *n, ULONG bytes)
{
    uint32_t h = 2166136261u;
    for (ULONG i = 0; i < bytes / sizeof(WCHAR); i++) {
        WCHAR c = n[i];
        if (c >= 'a' && c <= 'z') c = (WCHAR)(c - 32);
        h = (h ^ c) * 16777619u;
    }
    return h;
}

static void reg_wm_free_slot(reg_wm_t *s, HANDLE *close_out)
{
    if (s->map) myos_free(s->map);
    *close_out = s->twin;
    memset(s, 0, sizeof(*s));
}

/* builds (or finds) the merge entry; returns a copy in *out, 0 = merge, -1 = nothing to merge */
static int reg_wm_get(reg_handle_entry_t *entry, int values, int rebuild, reg_wm_t *out)
{
    reg_wm_t *s = NULL, n;
    HANDLE dropped = NULL;
    int fell = entry && entry->wow_fell;                 /* the 64-bit key itself: its lists without what is hidden */
    if (!entry || entry->view64 || (fell ? !reg_gone_count : !(myos_wow64_is_process() || entry->view32))) return -1;
    reg_wm_lock();
    for (int i = 0; i < REG_WM_SLOTS; i++)
        if (reg_wm[i].handle == entry->handle && reg_wm[i].values == values) { s = &reg_wm[i]; break; }
    if (s && !rebuild) {
        *out = *s;
        reg_wm_unlock();
        return s->twin_id ? 0 : -1;
    }
    if (s) reg_wm_free_slot(s, &dropped);
    reg_wm_unlock();
    if (dropped) NtCloseKey(dropped);

    /* build outside the lock */
    memset(&n, 0, sizeof(n));
    n.handle = entry->handle; n.values = values;
    if (!fell) n.twin = reg_wow_value_twin(entry);
    else if (reg_ensure_kernel_path(entry) == STATUS_SUCCESS && entry->kernel_path) {
        const WCHAR *path = entry->kernel_path;
        ULONG len = entry->kernel_path_len;
        reg_trim_registry_path(&path, &len);
        if (!NT_SUCCESS(reg_wow_open_abs(&n.twin, path, len / sizeof(WCHAR), 0, NULL))) n.twin = NULL;
    }
    if (n.twin) {
        reg_handle_entry_t *te = find_reg_handle_entry(n.twin);
        uint8_t *buf = (uint8_t *)myos_alloc(2100);
        uint32_t *hash = NULL, *off = NULL, hcap = 0, ntw = 0, pool_bytes = 0;
        uint8_t *pool = NULL;
        const WCHAR *nm; ULONG nb;
        if (te && buf && registry_handle_is_kernel(te)) {
            n.twin_id = te->kernel_id;
            /* the 32-bit key's names: count, then into a pool (offsets[i]..offsets[i+1]) */
            while (!fell && reg_wm_name(entry->kernel_id, values, n.n32, buf, 2100, &nm, &nb) == 0) { n.n32++; pool_bytes += nb; }
            for (hcap = 64; hcap < 2 * n.n32 + 2; hcap *= 2) ;
            hash = (uint32_t *)myos_alloc(hcap * sizeof(uint32_t));     /* index + 1 of a 32-bit name, 0 = empty */
            off = (uint32_t *)myos_alloc((n.n32 + 1) * sizeof(uint32_t));
            pool = (uint8_t *)myos_alloc(pool_bytes + 2);
            while (reg_wm_name(n.twin_id, values, ntw, buf, 2100, &nm, &nb) == 0) ntw++;
            n.map = ntw ? (uint32_t *)myos_alloc(ntw * sizeof(uint32_t)) : NULL;
            if (hash && off && pool && (n.map || !ntw)) {
                uint32_t used = 0, i;
                memset(hash, 0, hcap * sizeof(uint32_t));
                for (i = 0; i < n.n32; i++) {
                    off[i] = used;
                    if (reg_wm_name(entry->kernel_id, values, i, buf, 2100, &nm, &nb) != 0 || used + nb > pool_bytes) continue;
                    memcpy(pool + used, nm, nb);
                    used += nb;
                    uint32_t k = reg_wm_hash(nm, nb) & (hcap - 1);
                    while (hash[k]) k = (k + 1) & (hcap - 1);
                    hash[k] = i + 1;
                }
                off[n.n32] = used;
                WCHAR *gone = reg_gone_count && reg_ensure_kernel_path(te) == STATUS_SUCCESS ? (WCHAR *)myos_alloc((REG_GONE_CHARS + 2) * sizeof(WCHAR)) : NULL;
                const WCHAR *tp = te->kernel_path;
                ULONG tl = te->kernel_path_len, gl;
                if (gone && tp) reg_trim_registry_path(&tp, &tl);
                for (uint32_t j = 0; j < ntw; j++) {
                    int seen = 0;
                    if (reg_wm_name(n.twin_id, values, j, buf, 2100, &nm, &nb) != 0) continue;
                    if (gone && tp && (gl = reg_gone_name(gone, tp, tl / sizeof(WCHAR), values, nm, nb)) && reg_gone_hit(gone, gl)) continue;
                    for (uint32_t k = reg_wm_hash(nm, nb) & (hcap - 1); hash[k] && !seen; k = (k + 1) & (hcap - 1)) {
                        uint32_t x = hash[k] - 1, xl = off[x + 1] - off[x];
                        if (xl == nb && !memicmp_w((const WCHAR *)(pool + off[x]), nm, (int)nb)) seen = 1;
                    }
                    if (!seen) n.map[n.nextra++] = j;
                }
                if (gone) myos_free(gone);
            } else n.twin_id = 0;
        }
        if (hash) myos_free(hash);
        if (off) myos_free(off);
        if (pool) myos_free(pool);
        if (buf) myos_free(buf);
        if (!n.twin_id) { if (n.map) myos_free(n.map); n.map = NULL; NtCloseKey(n.twin); n.twin = NULL; }
    }
    /* store (evict round robin) */
    reg_wm_lock();
    s = NULL;
    for (int i = 0; i < REG_WM_SLOTS && !s; i++) if (!reg_wm[i].handle) s = &reg_wm[i];
    if (!s) { s = &reg_wm[reg_wm_clock++ % REG_WM_SLOTS]; reg_wm_free_slot(s, &dropped); }
    *s = n;
    *out = n;
    reg_wm_unlock();
    if (dropped) NtCloseKey(dropped);
    return n.twin_id ? 0 : -1;
}
/* a handle closes: its merge entries go (the twin handles are closed outside the lock) */
static void reg_wm_drop_handle(HANDLE h)
{
    HANDLE close_list[REG_WM_SLOTS];
    int nc = 0;
    int any = 0;
    for (int i = 0; i < REG_WM_SLOTS; i++) if (reg_wm[i].handle == h) { any = 1; break; }   /* the usual case: none */
    if (!any) return;
    reg_wm_lock();
    for (int i = 0; i < REG_WM_SLOTS; i++)
        if (reg_wm[i].handle == h) { HANDLE t = NULL; reg_wm_free_slot(&reg_wm[i], &t); if (t) close_list[nc++] = t; }
    reg_wm_unlock();
    for (int i = 0; i < nc; i++) NtCloseKey(close_list[i]);
}

/* is there such a value in the 64-bit key that this program may still see?  text gets its entry for the list */
static int reg_wow_twin_value(HANDLE key, const WCHAR *native, ULONG native_chars, PUNICODE_STRING name, WCHAR *text, ULONG *chars)
{
    myos_reg_query_value_req_t q;
    reg_handle_entry_t *e = find_reg_handle_entry(key);
    uint8_t some[16];
    uint32_t need = 0;

    *chars = reg_gone_name(text, native, native_chars, 1, name ? name->Buffer : NULL, name ? name->Length : 0);
    if (!e || !*chars || reg_gone_hit(text, *chars)) return 0;
    memset(&q, 0, sizeof(q));
    q.key_id = e->kernel_id; q.name = name ? (const uint16_t *)name->Buffer : NULL; q.name_len = name ? name->Length : 0;
    q.info_class = 2; q.buffer = some; q.length = sizeof(some); q.result_length = &need;
    return (NTSTATUS)myos_reg_query_value(&q) != STATUS_OBJECT_NAME_NOT_FOUND;
}

static int reg_wow_value_gone(HANDLE h, PUNICODE_STRING name)
{
    WCHAR native[REG_WOW_MAX_CHARS + 1], *text;
    ULONG native_chars = 0, chars;
    int gone = 0;

    if (!reg_wow_side(find_reg_handle_entry(h), native, &native_chars) || !(text = (WCHAR *)myos_alloc((REG_GONE_CHARS + 2) * sizeof(WCHAR)))) return 0;
    if ((chars = reg_gone_name(text, native, native_chars, 1, name ? name->Buffer : NULL, name ? name->Length : 0))) gone = reg_gone_hit(text, chars);
    myos_free(text);
    return gone;
}

/* NtDeleteValueKey in the 32-bit view: 1 = *status is the answer */
static int reg_wow_delete_value(HANDLE h, PUNICODE_STRING name, NTSTATUS *status)
{
    WCHAR native[REG_WOW_MAX_CHARS + 1], *text;
    ULONG native_chars = 0, chars = 0;
    reg_handle_entry_t *entry = find_reg_handle_entry(h);
    int side = reg_wow_side(entry, native, &native_chars), hidden = 0;
    HANDLE twin = NULL;

    if (!side || (side == 1 && !(twin = reg_wow_value_twin(entry)))) return 0;
    if ((text = (WCHAR *)myos_alloc((REG_GONE_CHARS + 2) * sizeof(WCHAR)))) {
        if (reg_wow_twin_value(side == 2 ? h : twin, native, native_chars, name, text, &chars)) { reg_gone_add(text, chars); hidden = 1; }
        myos_free(text);
    }
    if (twin) NtCloseKey(twin);
    *status = hidden ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
    if (hidden) reg_wm_drop_handle(h);
    return side == 2 || hidden;                          /* (a key of the 32-bit half: its own value is deleted, too) */
}

/* NtDeleteKey in the 32-bit view: 1 = *status is the answer; 0 = delete the key itself, and hide `native` afterwards when it is not empty */
static int reg_wow_delete_key(reg_handle_entry_t *entry, WCHAR *native, ULONG *native_chars, NTSTATUS *status)
{
    int side = reg_wow_side(entry, native, native_chars);
    reg_wm_t wm;
    uint32_t below = 0;

    if (!side) { *native_chars = 0; return 0; }
    if (side == 1) return 0;                             /* (the kernel looks at its own subkeys; what only the twin has goes with it, as if it had never been here) */
    if (reg_wm_get(entry, 0, 1, &wm) == 0) below = wm.n32 + wm.nextra;
    else {
        uint8_t info[64];
        uint32_t need = 0;
        myos_reg_query_key_req_t q;
        memset(&q, 0, sizeof(q));
        q.key_id = entry->kernel_id; q.info_class = 4; q.buffer = info; q.length = sizeof(info); q.result_length = &need;      /* cached information: 12 = subkeys */
        if ((NTSTATUS)myos_reg_query_key(&q) == STATUS_SUCCESS) below = *(ULONG *)(info + 12);
    }
    if (below) { *status = STATUS_ACCESS_DENIED; return 1; }
    reg_gone_add(native, *native_chars);
    *status = STATUS_SUCCESS;
    return 1;
}

#else
#define reg_wow_own_key(h) STATUS_SUCCESS
#define reg_wm_get(e, v, r, o) (-1)
typedef struct { int twin_id; uint32_t n32, nextra; uint32_t *map; } reg_wm_t;
#define kernel_registry_open_view(h, oa, create, disp, access) kernel_registry_open_handle(h, oa, create, disp)
#endif

/* NtOpenKey / NtCreateKey */
static NTSTATUS kernel_registry_open_handle_view(HANDLE *KeyHandle, POBJECT_ATTRIBUTES ObjectAttributes, int create,
                                                 PULONG Disposition, ACCESS_MASK access)
{
    const UNICODE_STRING *name = ObjectAttributes->ObjectName;
    reg_handle_entry_t *root = ObjectAttributes->RootDirectory ? find_reg_handle_entry(ObjectAttributes->RootDirectory) : NULL;
    int by_view = (access & REG_KEY_WOW64_32KEY) != 0;

#if defined(MYOS_HAS_WOW64)
    if (myos_wow64_is_process() && !(access & REG_KEY_WOW64_64KEY) && !(root && root->view64)) by_view = 1;
#endif
    if (root && registry_handle_is_kernel(root) && !root->kernel_path) (void)reg_ensure_kernel_path(root);
    if (name && !(ObjectAttributes->Attributes & 0x100 /* OBJ_OPENLINK */) &&
        (reg_names_link(name->Buffer, name->Length / sizeof(WCHAR)) ||
         (root && root->kernel_path && reg_names_link(root->kernel_path, root->kernel_path_len / sizeof(WCHAR))))) {
        WCHAR full[REG_WOW_MAX_CHARS], target[REG_WOW_MAX_CHARS + 1];
        const WCHAR *path = full;
        ULONG len = 0, chars;
        int root_id = 0;

        if (reg_build_open_cache_key(root, root ? root->kernel_id : 0, name, full, sizeof(full), &len, &root_id) && !root_id) {
            reg_trim_registry_path(&path, &len);
            if ((chars = reg_link_map(path, len / sizeof(WCHAR), target, !by_view)))
                return reg_wow_open_abs(KeyHandle, target, chars, create, Disposition);
        }
    }
#if defined(MYOS_HAS_WOW64)
    if (!myos_wow64_is_process() && ((access & REG_KEY_WOW64_32KEY) || (root && root->view32))) {
        NTSTATUS status = kernel_registry_open_view(KeyHandle, ObjectAttributes, create, Disposition, access);
        reg_handle_entry_t *entry = NT_SUCCESS(status) ? find_reg_handle_entry(*KeyHandle) : NULL;
        if (entry) entry->view32 = 1;
        return status;
    }
#endif
    return kernel_registry_open_view(KeyHandle, ObjectAttributes, create, Disposition, access);
}

static NTSTATUS kernel_registry_load_key(POBJECT_ATTRIBUTES TargetKey,
                                         POBJECT_ATTRIBUTES SourceFile,
                                         HANDLE *RootHandle)
{
    myos_reg_load_path_req_t req;
    reg_handle_entry_t *root_entry = NULL;
    char source_path[512];
    int root_id = 0;
    int kernel_id = 0;
    NTSTATUS status;
    HANDLE h;

    if (RootHandle) *RootHandle = NULL;
    if (!TargetKey || !TargetKey->ObjectName || !SourceFile) return STATUS_INVALID_PARAMETER;
    if (TargetKey->RootDirectory) {
        root_entry = find_reg_handle_entry(TargetKey->RootDirectory);
        if (!root_entry) return STATUS_INVALID_HANDLE;
        if (!registry_handle_is_kernel(root_entry)) return STATUS_NOT_SUPPORTED;
        root_id = root_entry->kernel_id;
    }
    if (registry_file_object_to_path(SourceFile, source_path, sizeof(source_path)) < 0)
        return STATUS_INVALID_PARAMETER;

    memset(&req, 0, sizeof(req));
    req.root_id = root_id;
    req.path = (const uint16_t *)TargetKey->ObjectName->Buffer;
    req.path_len = TargetKey->ObjectName->Length;
    req.source_path = source_path;
    req.key_id = &kernel_id;

    status = (NTSTATUS)myos_reg_load_path(&req);
    if (!NT_SUCCESS(status)) return status;
    reg_query_cache_clear();
    reg_open_cache_clear();

    h = alloc_kernel_handle(kernel_id);
    if (!h) {
        reg_close_kernel_id(kernel_id);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (RootHandle) {
        *RootHandle = h;
    } else {
        reg_handle_entry_t *entry = find_reg_handle_entry(h);
        registry_notify_signal_kernel_parent(entry, REG_NOTIFY_CHANGE_NAME);
        registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET);
        free_handle(h);
    }
    return STATUS_SUCCESS;
}

static struct reg_key *map_handle_key_to_context(const reg_handle_entry_t *entry, uintptr_t context_tx_key)
{
    struct reg_key *source_root;
    struct reg_key *context_root;
    WCHAR *rel_path = NULL;
    ULONG rel_len = 0;

    if (!entry) return NULL;
    context_root = context_root_for_tx_key(context_tx_key);
    if (!context_root) return NULL;
    if (entry->tx_key == context_tx_key) return entry->key;

    source_root = context_root_for_tx_key(entry->tx_key);
    if (!source_root) return NULL;
    if (build_key_relative_path_alloc(source_root, entry->key, &rel_path, &rel_len) < 0)
        return NULL;
    return rel_len > 0 ? open_path(context_root, rel_path, rel_len) : context_root;
}

/* --------------------------------------------------------------------------
 * Resolve ObjectAttributes → tree key
 *
 * Extracts RootDirectory handle + ObjectName, resolves through the tree.
 * -------------------------------------------------------------------------- */
static struct reg_key *resolve_path_ex(POBJECT_ATTRIBUTES oa, int create, int *created,
                                       uintptr_t default_tx_key, uintptr_t *resolved_tx_key)
{
    const WCHAR *path;
    int pathlen;
    uintptr_t context_tx_key = default_tx_key;
    struct reg_key *start;

    if (!oa || !oa->ObjectName) return NULL;

    path = oa->ObjectName->Buffer;
    pathlen = oa->ObjectName->Length;  /* in bytes */

    if (oa->RootDirectory) {
        reg_handle_entry_t *entry = find_reg_handle_entry(oa->RootDirectory);
        if (!entry) return NULL;
        if (!context_tx_key) context_tx_key = entry->tx_key;
        start = map_handle_key_to_context(entry, context_tx_key);
        if (!start) return NULL;
    } else {
        start = context_root_for_tx_key(context_tx_key);
        if (!start) return NULL;
    }

    if (resolved_tx_key) *resolved_tx_key = context_tx_key;
    if (create)
        return create_path(start, path, pathlen, created);
    else
        return open_path(start, path, pathlen);
}

static struct reg_key *resolve_path(POBJECT_ATTRIBUTES oa, int create, int *created)
{
    return resolve_path_ex(oa, create, created, 0, NULL);
}

static int path_is_absolute_local(const char *path)
{
    return path &&
           (path[0] == '\\' || path[0] == '/' ||
            (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
             path[1] == ':'));
}

static void normalize_slashes_local(char *path)
{
    if (!path) return;
    for (int i = 0; path[i]; i++) if (path[i] == '/') path[i] = '\\';
}

static void trim_trailing_slashes_local(char *path)
{
    size_t len;

    if (!path) return;
    len = strlen(path);
    while (len > 1 && (path[len - 1] == '\\' || path[len - 1] == '/')) {
        if (len == 3 && path[1] == ':') break;
        path[--len] = '\0';
    }
}

static int join_paths_local(char *out, size_t out_len, const char *base, const char *child)
{
    size_t pos;

    if (!out || !out_len || !base || !child) return -1;
    if (strlen(base) + strlen(child) + 2 > out_len) return -1;

    strncpy(out, base, out_len - 1);
    out[out_len - 1] = '\0';
    normalize_slashes_local(out);
    trim_trailing_slashes_local(out);
    pos = strlen(out);
    if (pos && out[pos - 1] != '\\') out[pos++] = '\\';
    out[pos] = '\0';
    strncat(out, child, out_len - pos - 1);
    normalize_slashes_local(out);
    trim_trailing_slashes_local(out);
    return 0;
}

static int registry_file_object_to_path(POBJECT_ATTRIBUTES oa, char *out, size_t out_len)
{
    char translated[512];

    if (!oa || !oa->ObjectName || !out || !out_len) return -1;
    if (nt_ustr_to_myos_path(oa->ObjectName, translated, (int)sizeof(translated)) < 0)
        return -1;

    normalize_slashes_local(translated);
    trim_trailing_slashes_local(translated);

    if ((!translated[0] || !path_is_absolute_local(translated)) && oa->RootDirectory) {
        char base[512];
        if (ntdll_get_dir_handle_path(oa->RootDirectory, base, sizeof(base)) == 0) {
            return join_paths_local(out, out_len, base, translated);
        }
        return -1;
    }

    strncpy(out, translated, out_len - 1);
    out[out_len - 1] = '\0';
    return 0;
}

static void clear_handles_for_subtree(struct reg_key *key)
{
    if (!key) return;
    for (size_t i = 0; i < reg_handle_capacity(); i++) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (entry && entry->key == key) {
            memset(entry, 0, sizeof(*entry));
        }
    }
    for (int i = 0; i <= key->last_subkey; i++)
        clear_handles_for_subtree(key->subkeys[i]);
}

static void free_key_contents(struct reg_key *key)
{
    int i;

    if (!key) return;
    for (i = 0; i <= key->last_subkey; i++) free_key(key->subkeys[i]);
    if (key->subkeys) myos_free(key->subkeys);
    key->subkeys = NULL;
    key->last_subkey = -1;
    key->nb_subkeys = 0;

    for (i = 0; i <= key->last_value; i++) {
        if (key->values[i].name) myos_free(key->values[i].name);
        if (key->values[i].data) myos_free(key->values[i].data);
    }
    if (key->values) myos_free(key->values);
    key->values = NULL;
    key->last_value = -1;
    key->nb_values = 0;
}

static void adopt_key_contents(struct reg_key *dst, struct reg_key *src)
{
    int i;

    if (!dst || !src) return;
    for (i = 0; i <= dst->last_subkey; i++) clear_handles_for_subtree(dst->subkeys[i]);
    free_key_contents(dst);

    dst->subkeys = src->subkeys;
    dst->last_subkey = src->last_subkey;
    dst->nb_subkeys = src->nb_subkeys;
    dst->values = src->values;
    dst->last_value = src->last_value;
    dst->nb_values = src->nb_values;
    dst->last_write_time = src->last_write_time;
    dst->wow64_flags = src->wow64_flags;
    dst->control_flags = src->control_flags;

    for (i = 0; i <= dst->last_subkey; i++) {
        if (dst->subkeys[i]) dst->subkeys[i]->parent = dst;
    }

    src->subkeys = NULL;
    src->last_subkey = -1;
    src->nb_subkeys = 0;
    src->values = NULL;
    src->last_value = -1;
    src->nb_values = 0;
}

static int detach_subkey(struct reg_key *key)
{
    struct reg_key *parent;
    int i;

    if (!key || !key->parent) return -1;
    parent = key->parent;
    for (i = 0; i <= parent->last_subkey; i++) {
        if (parent->subkeys[i] != key) continue;
        for (; i < parent->last_subkey; i++) parent->subkeys[i] = parent->subkeys[i + 1];
        parent->subkeys[parent->last_subkey] = NULL;
        parent->last_subkey--;
        key->parent = NULL;
        return 0;
    }
    return -1;
}

static NTSTATUS insert_existing_subkey(struct reg_key *parent, struct reg_key *child)
{
    int index;

    if (!parent || !child) return STATUS_INVALID_PARAMETER;
    if (find_subkey(parent, child->name, child->namelen, &index))
        return STATUS_OBJECT_NAME_COLLISION;
    if (parent->last_subkey + 1 >= parent->nb_subkeys && !grow_subkeys(parent))
        return STATUS_INSUFFICIENT_RESOURCES;

    for (int i = parent->last_subkey; i >= index; i--)
        parent->subkeys[i + 1] = parent->subkeys[i];
    parent->subkeys[index] = child;
    parent->last_subkey++;
    child->parent = parent;
    return STATUS_SUCCESS;
}

static void save_key_recursive(int fd, struct reg_key *key, int depth);

static ULONG align_up_ulong(ULONG value)
{
    return (value + sizeof(ULONG) - 1) & ~(sizeof(ULONG) - 1);
}

static NTSTATUS save_tree_to_path(const char *path, struct reg_key *root)
{
    int fd;

    if (!path || !root) return STATUS_INVALID_PARAMETER;
    fd = myos_fcreate(path);
    if (fd < 0) return myos_err_to_ntstatus(fd);
    {
        NTSTATUS status = STATUS_SUCCESS;
        if (myos_ftruncate(fd, 0) < 0 || myos_fseek(fd, 0, FSEEK_SET) < 0)
            status = STATUS_UNSUCCESSFUL;
        else {
            myos_fwrite(fd, (uint8_t *)"MYOSREG\0", 8);
            {
                uint32_t version = 1, reserved = 0;
                myos_fwrite(fd, (uint8_t *)&version, 4);
                myos_fwrite(fd, (uint8_t *)&reserved, 4);
            }

            if (root == root_key) {
                for (int i = 0; i <= root->last_subkey; i++)
                    save_key_recursive(fd, root->subkeys[i], 0);
            } else {
                save_key_recursive(fd, root, 0);
            }

            {
                uint16_t eof = 0xFFFF;
                myos_fwrite(fd, (uint8_t *)&eof, 2);
            }
        }
        myos_fclose(fd);
        return status;
    }
}

static NTSTATUS save_tree_to_fd(int fd, struct reg_key *root)
{
    if (fd < 0 || !root) return STATUS_INVALID_PARAMETER;
    if (myos_ftruncate(fd, 0) < 0 || myos_fseek(fd, 0, FSEEK_SET) < 0)
        return STATUS_UNSUCCESSFUL;

    myos_fwrite(fd, (uint8_t *)"MYOSREG\0", 8);
    {
        uint32_t version = 1, reserved = 0;
        myos_fwrite(fd, (uint8_t *)&version, 4);
        myos_fwrite(fd, (uint8_t *)&reserved, 4);
    }

    if (root == root_key) {
        for (int i = 0; i <= root->last_subkey; i++)
            save_key_recursive(fd, root->subkeys[i], 0);
    } else {
        save_key_recursive(fd, root, 0);
    }

    {
        uint16_t eof = 0xFFFF;
        myos_fwrite(fd, (uint8_t *)&eof, 2);
    }
    return STATUS_SUCCESS;
}

static int registry_key_stack_ensure(struct reg_key ***stack_ptr, int *capacity, uint32_t needed)
{
    int old_capacity, new_capacity;
    struct reg_key **new_stack;

    if (!stack_ptr || !capacity) return -1;
    if ((uint32_t)*capacity >= needed) return 0;
    old_capacity = *capacity;
    new_capacity = old_capacity ? old_capacity : 64;
    while ((uint32_t)new_capacity < needed)
    {
        if (new_capacity > 0x40000000) return -1;
        new_capacity *= 2;
    }
    new_stack = (struct reg_key **)myos_alloc((uint32_t)((size_t)new_capacity * sizeof(*new_stack)));
    if (!new_stack) return -1;
    memset(new_stack, 0, (size_t)new_capacity * sizeof(*new_stack));
    if (*stack_ptr && old_capacity > 0)
    {
        memcpy(new_stack, *stack_ptr, (size_t)old_capacity * sizeof(*new_stack));
        myos_free(*stack_ptr);
    }
    *stack_ptr = new_stack;
    *capacity = new_capacity;
    return 0;
}

static struct reg_key *load_tree_from_path(const char *path, NTSTATUS *status_out)
{
    int fd;
    struct reg_key *temp_root;
    struct reg_key **stack = NULL;
    int stack_capacity = 0;
    static const WCHAR empty[] = {0};

    if (status_out) *status_out = STATUS_INVALID_PARAMETER;
    if (!path) return NULL;

    fd = myos_fopen(path, 0 /* FMODE_READ */);
    if (fd < 0) {
        if (status_out) *status_out = myos_err_to_ntstatus(fd);
        return NULL;
    }

    temp_root = alloc_key(NULL, empty, 0);
    if (!temp_root) {
        myos_fclose(fd);
        if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
        return NULL;
    }

    do {
        char magic[8];
        uint32_t version, reserved;
        if (myos_fread(fd, (uint8_t *)magic, 8) != 8 ||
            memcmp(magic, "MYOSREG\0", 8) != 0) {
            if (status_out) *status_out = STATUS_OBJECT_TYPE_MISMATCH;
            break;
        }
        if (myos_fread(fd, (uint8_t *)&version, 4) != 4 ||
            myos_fread(fd, (uint8_t *)&reserved, 4) != 4) {
            if (status_out) *status_out = STATUS_UNSUCCESSFUL;
            break;
        }
        if (version != 1) {
            if (status_out) *status_out = STATUS_NOT_SUPPORTED;
            break;
        }

        if (registry_key_stack_ensure(&stack, &stack_capacity, 1) < 0) {
            if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        stack[0] = temp_root;
        for (;;) {
            uint16_t depth, namelen;
            WCHAR *name = NULL;
            struct reg_key *parent, *key;

            if (myos_fread(fd, (uint8_t *)&depth, 2) != 2) {
                if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                break;
            }
            if (depth == 0xFFFF) {
                if (status_out) *status_out = STATUS_SUCCESS;
                myos_fclose(fd);
                if (stack) myos_free(stack);
                return temp_root;
            }
            if (registry_key_stack_ensure(&stack, &stack_capacity, (uint32_t)depth + 2) < 0) {
                if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            if (myos_fread(fd, (uint8_t *)&namelen, 2) != 2) {
                if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                break;
            }
            if (namelen > 0) {
                name = (WCHAR *)myos_alloc(namelen + sizeof(WCHAR));
                if (!name) {
                    if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
                    break;
                }
                if (myos_fread(fd, (uint8_t *)name, namelen) != (int)namelen) {
                    myos_free(name);
                    if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                    break;
                }
                name[namelen / sizeof(WCHAR)] = 0;
            }

            parent = stack[depth];
            if (!parent) {
                if (name) myos_free(name);
                if (status_out) *status_out = STATUS_INVALID_PARAMETER;
                break;
            }
            key = create_subkey(parent, name, namelen);
            if (name) myos_free(name);
            if (!key) {
                if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            stack[depth + 1] = key;

            {
                uint32_t value_count;
                if (myos_fread(fd, (uint8_t *)&value_count, 4) != 4) {
                    if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                    break;
                }

                for (uint32_t v = 0; v < value_count; v++) {
                    uint16_t vnl;
                    WCHAR *vname = NULL;
                    uint32_t type, datalen;
                    void *data = NULL;
                    NTSTATUS status;

                    if (myos_fread(fd, (uint8_t *)&vnl, 2) != 2) {
                        if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                        goto fail;
                    }
                    if (vnl > 0) {
                        vname = (WCHAR *)myos_alloc(vnl + sizeof(WCHAR));
                        if (!vname) {
                            if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
                            goto fail;
                        }
                        if (myos_fread(fd, (uint8_t *)vname, vnl) != (int)vnl) {
                            myos_free(vname);
                            if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                            goto fail;
                        }
                        vname[vnl / sizeof(WCHAR)] = 0;
                    }
                    if (myos_fread(fd, (uint8_t *)&type, 4) != 4 ||
                        myos_fread(fd, (uint8_t *)&datalen, 4) != 4) {
                        if (vname) myos_free(vname);
                        if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                        goto fail;
                    }
                    if (datalen > 0) {
                        data = myos_alloc(datalen);
                        if (!data) {
                            if (vname) myos_free(vname);
                            if (status_out) *status_out = STATUS_INSUFFICIENT_RESOURCES;
                            goto fail;
                        }
                        if (myos_fread(fd, (uint8_t *)data, datalen) != (int)datalen) {
                            myos_free(data);
                            if (vname) myos_free(vname);
                            if (status_out) *status_out = STATUS_UNSUCCESSFUL;
                            goto fail;
                        }
                    }

                    status = set_value(key, vname, vnl, type, data, datalen);
                    if (data) myos_free(data);
                    if (vname) myos_free(vname);
                    if (!NT_SUCCESS(status)) {
                        if (status_out) *status_out = status;
                        goto fail;
                    }
                }
            }
        }
    } while (0);

fail:
    myos_fclose(fd);
    if (stack) myos_free(stack);
    free_key(temp_root);
    return NULL;
}

static struct reg_key *first_loaded_child(struct reg_key *root)
{
    if (!root || root->last_subkey < 0) return NULL;
    return root->subkeys[0];
}

/* --------------------------------------------------------------------------
 * Persistence: save/load to C:\WINDOWS\SYSTEM32\REGISTRY.DAT
 *
 * Binary format:
 *   Header: "MYOSREG\0" (8 bytes) + version:uint32 + reserved:uint32
 *   For each key (DFS traversal):
 *     depth:uint16, namelen:uint16, name:WCHAR[namelen/2],
 *     value_count:uint32
 *     For each value:
 *       vnamelen:uint16, vname:WCHAR[...], type:uint32,
 *       datalen:uint32, data:uint8[datalen]
 *   EOF sentinel: depth=0xFFFF
 * -------------------------------------------------------------------------- */

static void save_key_recursive(int fd, struct reg_key *key, int depth)
{
    /* Write this key (skip unnamed root) */
    if (key->namelen > 0 || key->parent != NULL) {
        uint16_t d = (uint16_t)depth;
        uint16_t nl = (uint16_t)key->namelen;
        myos_fwrite(fd, (uint8_t *)&d, 2);
        myos_fwrite(fd, (uint8_t *)&nl, 2);
        if (nl > 0)
            myos_fwrite(fd, (uint8_t *)key->name, nl);

        /* Values */
        uint32_t vc = (uint32_t)(key->last_value + 1);
        myos_fwrite(fd, (uint8_t *)&vc, 4);
        for (int i = 0; i <= key->last_value; i++) {
            struct reg_value *v = &key->values[i];
            uint16_t vnl = (uint16_t)v->namelen;
            myos_fwrite(fd, (uint8_t *)&vnl, 2);
            if (vnl > 0)
                myos_fwrite(fd, (uint8_t *)v->name, vnl);
            uint32_t t = v->type;
            myos_fwrite(fd, (uint8_t *)&t, 4);
            uint32_t dl = v->len;
            myos_fwrite(fd, (uint8_t *)&dl, 4);
            if (dl > 0 && v->data)
                myos_fwrite(fd, (uint8_t *)v->data, dl);
        }
    }

    /* Recurse children */
    for (int i = 0; i <= key->last_subkey; i++)
        save_key_recursive(fd, key->subkeys[i], depth + 1);
}

static void registry_save(const char *path)
{
    if (!root_key) return;
    int fd = myos_fcreate(path);
    if (fd < 0) return;

    /* Header */
    myos_fwrite(fd, (uint8_t *)"MYOSREG\0", 8);
    uint32_t version = 1, reserved = 0;
    myos_fwrite(fd, (uint8_t *)&version, 4);
    myos_fwrite(fd, (uint8_t *)&reserved, 4);

    /* DFS traversal from root's children */
    for (int i = 0; i <= root_key->last_subkey; i++)
        save_key_recursive(fd, root_key->subkeys[i], 0);

    /* EOF sentinel */
    uint16_t eof = 0xFFFF;
    myos_fwrite(fd, (uint8_t *)&eof, 2);

    myos_fclose(fd);
}

static void registry_load(const char *path)
{
    int fd = myos_fopen(path, 0 /* FMODE_READ */);
    struct reg_key **stack = NULL;
    int stack_capacity = 0;
    if (fd < 0) return;

    /* Validate header */
    char magic[8];
    if (myos_fread(fd, (uint8_t *)magic, 8) != 8 ||
        memcmp(magic, "MYOSREG\0", 8) != 0) {
        myos_fclose(fd);
        return;
    }
    uint32_t version, reserved;
    myos_fread(fd, (uint8_t *)&version, 4);
    myos_fread(fd, (uint8_t *)&reserved, 4);
    if (version != 1) { myos_fclose(fd); return; }

    /* Stack for DFS reconstruction: stack[depth] = parent key */
    if (registry_key_stack_ensure(&stack, &stack_capacity, 1) < 0) goto done;
    stack[0] = root_key;

    for (;;) {
        uint16_t depth;
        if (myos_fread(fd, (uint8_t *)&depth, 2) != 2) break;
        if (depth == 0xFFFF) break;  /* EOF sentinel */
        if (registry_key_stack_ensure(&stack, &stack_capacity, (uint32_t)depth + 2) < 0) break;

        uint16_t namelen;
        if (myos_fread(fd, (uint8_t *)&namelen, 2) != 2) break;

        WCHAR *name = NULL;
        if (namelen > 0) {
            name = (WCHAR *)myos_alloc(namelen + sizeof(WCHAR));
            if (!name) break;
            if (myos_fread(fd, (uint8_t *)name, namelen) != (int)namelen) {
                myos_free(name);
                break;
            }
            name[namelen / sizeof(WCHAR)] = 0;
        }

        /* Find or create the parent at the right depth */
        struct reg_key *parent = stack[depth];
        if (!parent) {
            if (name) myos_free(name);
            break;
        }
        struct reg_key *key = create_subkey(parent, name, namelen);
        if (name) myos_free(name);
        if (!key) break;

        stack[depth + 1] = key;

        /* Read values */
        uint32_t value_count;
        if (myos_fread(fd, (uint8_t *)&value_count, 4) != 4) break;

        for (uint32_t v = 0; v < value_count; v++) {
            uint16_t vnl;
            if (myos_fread(fd, (uint8_t *)&vnl, 2) != 2) goto done;

            WCHAR *vname = NULL;
            if (vnl > 0) {
                vname = (WCHAR *)myos_alloc(vnl + sizeof(WCHAR));
                if (!vname) goto done;
                if (myos_fread(fd, (uint8_t *)vname, vnl) != (int)vnl) {
                    myos_free(vname);
                    goto done;
                }
                vname[vnl / sizeof(WCHAR)] = 0;
            }

            uint32_t type, datalen;
            if (myos_fread(fd, (uint8_t *)&type, 4) != 4) {
                if (vname) myos_free(vname);
                goto done;
            }
            if (myos_fread(fd, (uint8_t *)&datalen, 4) != 4) {
                if (vname) myos_free(vname);
                goto done;
            }

            void *data = NULL;
            if (datalen > 0) {
                data = myos_alloc(datalen);
                if (!data) { if (vname) myos_free(vname); goto done; }
                if (myos_fread(fd, (uint8_t *)data, datalen) != (int)datalen) {
                    myos_free(data);
                    if (vname) myos_free(vname);
                    goto done;
                }
            }

            set_value(key, vname, vnl, type, data, datalen);
            if (data) myos_free(data);
            if (vname) myos_free(vname);
        }
    }
done:
    if (stack) myos_free(stack);
    myos_fclose(fd);
}

/* --------------------------------------------------------------------------
 * Registry initialization
 * -------------------------------------------------------------------------- */

/* Helper: create a subkey from an ASCII name */
static struct reg_key *create_subkey_ascii(struct reg_key *parent, const char *name)
{
    WCHAR wname[128];
    int i = 0;
    while (name[i] && i < 127) { wname[i] = (WCHAR)(unsigned char)name[i]; i++; }
    wname[i] = 0;
    return create_subkey(parent, wname, i * (int)sizeof(WCHAR));
}

static void maybe_set_value_ascii_dword(struct reg_key *key, const char *name, ULONG value)
{
    WCHAR wname[128];
    int chars = 0;

    if (!key || !name) return;
    char_to_wchar(wname, name, (int)(sizeof(wname) / sizeof(wname[0])));
    while (wname[chars]) chars++;
    if (find_value(key, wname, chars * (int)sizeof(WCHAR))) return;

    set_value(key, wname, chars * (int)sizeof(WCHAR), REG_DWORD, &value, sizeof(value));
}

static void maybe_set_value_ascii_sz(struct reg_key *key, const char *name, const char *value)
{
    WCHAR wname[128];
    WCHAR wvalue[128];
    int name_chars = 0;
    int value_chars = 0;

    if (!key || !name || !value) return;
    char_to_wchar(wname, name, (int)(sizeof(wname) / sizeof(wname[0])));
    char_to_wchar(wvalue, value, (int)(sizeof(wvalue) / sizeof(wvalue[0])));
    while (wname[name_chars]) name_chars++;
    while (wvalue[value_chars]) value_chars++;
    if (find_value(key, wname, name_chars * (int)sizeof(WCHAR))) return;

    set_value(key, wname, name_chars * (int)sizeof(WCHAR), REG_SZ,
              wvalue, (unsigned int)((value_chars + 1) * sizeof(WCHAR)));
}

static void registry_seed_license_information(struct reg_key *machine)
{
    struct reg_key *software;
    struct reg_key *wine;
    struct reg_key *license;

    if (!machine) return;

    software = create_subkey_ascii(machine, "Software");
    if (!software) return;
    wine = create_subkey_ascii(software, "Wine");
    if (!wine) return;
    license = create_subkey_ascii(wine, "LicenseInformation");
    if (!license) return;

    /* Match the upstream Wine contract of querying license values from
     * HKLM\Software\Wine\LicenseInformation, while seeding the most common
     * desktop queries with sensible defaults. */
    maybe_set_value_ascii_dword(license, "Kernel-ProductInfo", 0x65);
    maybe_set_value_ascii_sz(license, "Kernel-ProductType", "WinNT");
    maybe_set_value_ascii_dword(license, "Security-SPP-GenuineLocalStatus", 1);
    maybe_set_value_ascii_dword(license, "Microsoft-Windows-Container-License-Mode", 0);
}

/* Forward declaration */
void __cdecl myos_registry_init(void);
void __cdecl myos_registry_shutdown(void);

void __cdecl myos_registry_init(void)
{
}

void __cdecl myos_registry_shutdown(void)
{
    for (size_t i = 0; i < reg_handle_capacity(); ++i) {
        reg_handle_entry_t *entry = reg_handle_slot(i);
        if (entry && reg_handle_entry_active(entry))
            reg_clear_handle_entry(entry);
    }
    reg_query_cache_clear();
    reg_open_cache_clear();
}

/* --------------------------------------------------------------------------
 * NtOpenKey / NtOpenKeyEx
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtOpenKey(
    HANDLE *KeyHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes)
{
    (void)DesiredAccess;
    if (!KeyHandle) return STATUS_INVALID_PARAMETER;
    *KeyHandle = NULL;
    if (!ObjectAttributes || !ObjectAttributes->ObjectName) return STATUS_INVALID_PARAMETER;

    {
        NTSTATUS st = kernel_registry_open_handle_view(KeyHandle, ObjectAttributes, 0, NULL, DesiredAccess);
        /* a handle a traced open returned is followed: opens, enumerations and value queries through
         * it (and through what is opened below it) are logged whatever their own path says */
        /* MYOS_REG_TRACE=1: every open with its result (first 200); MYOS_REG_TRACE=<text>: the opens
         * whose path contains the text, any case (first 400) - environment or C:\MYOS\DEBUG.ENV */
        static int regopen_trace = -1, regopen_trace_n;
        static char regopen_filter[48];
        if (regopen_trace < 0) {
            extern const char *myos_dbgenv(const char *name);
            const char *e = myos_dbgenv("MYOS_REG_TRACE");
            regopen_trace = (e && *e && *e != '0') ? 1 : 0;
            if (regopen_trace && !(e[0] == '1' && !e[1])) {
                unsigned k = 0;
                for (; e[k] && k < sizeof(regopen_filter) - 1; k++)
                    regopen_filter[k] = (e[k] >= 'A' && e[k] <= 'Z') ? e[k] + 32 : e[k];
                regopen_filter[k] = 0;
            }
        }
        if (regopen_trace && regopen_trace_n < (regopen_filter[0] ? 400 : 200)) {
            char p[200]; char line[320];
            reg_probe_wstr(p, sizeof(p), ObjectAttributes->ObjectName->Buffer,
                           (ULONG)ObjectAttributes->ObjectName->Length);
            if (regopen_filter[0]) {
                int hit = reg_trace_followed(ObjectAttributes->RootDirectory);
                for (unsigned i = 0; p[i] && !hit; i++) {
                    unsigned k = 0;
                    while (regopen_filter[k] && p[i + k] &&
                           ((p[i + k] >= 'A' && p[i + k] <= 'Z') ? p[i + k] + 32 : p[i + k]) == regopen_filter[k]) k++;
                    if (!regopen_filter[k]) hit = 1;
                }
                if (!hit) return st;
            }
            regopen_trace_n++;
            if (regopen_filter[0] && st == STATUS_SUCCESS) reg_trace_follow(*KeyHandle);
            snprintf(line, sizeof(line), "[REGOPEN] tid=%u root=%p access=0x%lx path='%s' len=%u -> 0x%lx handle=%p\n",
                     (unsigned)myos_thread_self(), ObjectAttributes->RootDirectory,
                     (unsigned long)DesiredAccess, p, (unsigned)ObjectAttributes->ObjectName->Length,
                     (unsigned long)st, *KeyHandle);
            myos_print(line);
        }
        return st;
    }
}

NTSTATUS __stdcall NtOpenKeyEx(
    HANDLE *KeyHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG OpenOptions)
{
    if (KeyHandle) *KeyHandle = 0;
    (void)OpenOptions;
    return NtOpenKey(KeyHandle, DesiredAccess, ObjectAttributes);
}

/* --------------------------------------------------------------------------
 * NtCreateKey
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtCreateKey(
    HANDLE *KeyHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG TitleIndex,
    PUNICODE_STRING Class,
    ULONG CreateOptions,
    PULONG Disposition)
{
    ULONG kdisposition = 0;
    NTSTATUS status;

    (void)DesiredAccess; (void)TitleIndex; (void)Class;

    if (!KeyHandle) return STATUS_INVALID_PARAMETER;
    *KeyHandle = NULL;
    if (!ObjectAttributes || !ObjectAttributes->ObjectName) return STATUS_INVALID_PARAMETER;

    status = kernel_registry_open_handle_view(KeyHandle, ObjectAttributes, 1, &kdisposition, DesiredAccess);
    if (Disposition) *Disposition = kdisposition;
    if (NT_SUCCESS(status) && kdisposition == 1) {
        reg_handle_entry_t *entry = find_reg_handle_entry(*KeyHandle);
        if ((CreateOptions & 1 /* REG_OPTION_VOLATILE */) && registry_handle_is_kernel(entry)) {        /* never saved: gone with the next start */
            myos_reg_set_key_info_req_t req;
            ULONG yes = 1;
            memset(&req, 0, sizeof(req));
            req.key_id = entry->kernel_id; req.info_class = 0x4D59; req.buffer = &yes; req.length = sizeof(yes);
            (void)myos_reg_set_key_info(&req);
        }
        registry_notify_signal_kernel_parent(entry, REG_NOTIFY_CHANGE_NAME);
    }
    return status;
}

/* MYOS_REG_TRACE=<text>: key handles that are followed (see NtOpenKey) */
static HANDLE reg_trace_handles[32];
static volatile LONG reg_trace_handle_n;
static int reg_trace_followed(HANDLE h)
{
    LONG n = reg_trace_handle_n;
    if (!h || !n) return 0;
    if (n > 32) n = 32;
    for (LONG i = 0; i < n; i++) if (reg_trace_handles[i] == h) return 1;
    return 0;
}
static void reg_trace_follow(HANDLE h)
{
    LONG i;
    if (!h || reg_trace_followed(h)) return;
    i = __sync_fetch_and_add(&reg_trace_handle_n, 1);
    reg_trace_handles[i & 31] = h;
}
static void reg_trace_note(const char *what, HANDLE h, const WCHAR *name, ULONG name_bytes, ULONG a, NTSTATUS st, ULONG result)
{
    char vn[120], line[280];
    reg_probe_wstr(vn, sizeof(vn), name, name_bytes);
    snprintf(line, sizeof(line), "[REGFOLLOW] tid=%u key %p %s '%s' arg %lu -> 0x%lx result %lu\n",
             (unsigned)myos_thread_self(), h, what, vn, (unsigned long)a, (unsigned long)st, (unsigned long)result);
    myos_print(line);
}

NTSTATUS __stdcall NtQueryKey(
    HANDLE KeyHandle,
    KEY_INFORMATION_CLASS KeyInformationClass,
    PVOID KeyInformation,
    ULONG Length,
    PULONG ResultLength)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;

    reg_probe("query-key", "begin", KeyHandle,
              (unsigned long)KeyInformationClass, (unsigned long)Length,
              entry ? (unsigned long)entry->kernel_id : 0);

    if (registry_handle_is_kernel(entry)) {
        myos_reg_query_key_req_t req;
        NTSTATUS status;
        /* KeyNameInformation: the full path of the key with a leading backslash (the
         * kernel does not answer this class and keeps paths without the backslash).
         * Wine's advapi layer reads it and opens the path again when a 64-bit program
         * asks for the 32-bit view (KEY_WOW64_32KEY: msiexec installing a 32-bit
         * package got "could not create key", error 1627). */
        if ((uint32_t)KeyInformationClass == 3 /* KeyNameInformation */)
        {
            const WCHAR *path;
            ULONG path_len, needed;
            if (reg_ensure_kernel_path(entry) != STATUS_SUCCESS || !entry->kernel_path)
                return STATUS_INVALID_HANDLE;
            path = entry->kernel_path;
            path_len = entry->kernel_path_len;
            reg_trim_registry_path(&path, &path_len);
            needed = sizeof(ULONG) + sizeof(WCHAR) + path_len;
            if (ResultLength) *ResultLength = needed;
            if (!KeyInformation || Length < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
            *(ULONG *)KeyInformation = sizeof(WCHAR) + path_len;
            if (Length < needed) return STATUS_BUFFER_OVERFLOW;
            ((WCHAR *)((ULONG *)KeyInformation + 1))[0] = 0x5c;
            memcpy((WCHAR *)((ULONG *)KeyInformation + 1) + 1, path, path_len);
            return STATUS_SUCCESS;
        }
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.info_class = (uint32_t)KeyInformationClass;
        req.buffer = KeyInformation;
        req.length = Length;
        req.result_length = (uint32_t *)ResultLength;
        status = (NTSTATUS)myos_reg_query_key(&req);
        if (status == STATUS_SUCCESS && KeyInformation &&
            ((uint32_t)KeyInformationClass == 2 /* Full */ || (uint32_t)KeyInformationClass == 4 /* Cached */)) {
            /* WoW64: the merged counts of a system key (see reg_wm_get) */
            reg_wm_t wk, wv;
            int k = reg_wm_get(entry, 0, 1, &wk) == 0, v = reg_wm_get(entry, 1, 1, &wv) == 0;
            uint8_t *b = (uint8_t *)KeyInformation;
            ULONG sub_off = (uint32_t)KeyInformationClass == 2 ? 20 : 12, val_off = (uint32_t)KeyInformationClass == 2 ? 32 : 20;
            if (k && Length >= sub_off + 4) *(ULONG *)(b + sub_off) = (entry->wow_fell ? 0 : *(ULONG *)(b + sub_off)) + wk.nextra;
            if (v && Length >= val_off + 4) *(ULONG *)(b + val_off) = (entry->wow_fell ? 0 : *(ULONG *)(b + val_off)) + wv.nextra;
            if ((k || v) && (k ? wk.twin_id : wv.twin_id)) {     /* the longest names and data of both keys */
                uint8_t tb[64]; uint32_t trl = 0;
                myos_reg_query_key_req_t tq;
                memset(&tq, 0, sizeof(tq));
                tq.key_id = k ? wk.twin_id : wv.twin_id; tq.info_class = req.info_class; tq.buffer = tb; tq.length = sizeof(tb); tq.result_length = &trl;
                if ((NTSTATUS)myos_reg_query_key(&tq) == STATUS_SUCCESS) {
                    static const ULONG full_max[] = { 24, 28, 36, 40 }, cached_max[] = { 16, 24, 28 };
                    const ULONG *mx = (uint32_t)KeyInformationClass == 2 ? full_max : cached_max;
                    int nmx = (uint32_t)KeyInformationClass == 2 ? 4 : 3;
                    for (int i = 0; i < nmx; i++)
                        if (Length >= mx[i] + 4 && *(ULONG *)(tb + mx[i]) > *(ULONG *)(b + mx[i])) *(ULONG *)(b + mx[i]) = *(ULONG *)(tb + mx[i]);
                }
            }
        }
        reg_probe("query-key", "done", KeyHandle,
                  (unsigned long)status,
                  ResultLength ? (unsigned long)*ResultLength : 0,
                  entry ? (unsigned long)entry->kernel_id : 0);
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;
    if (!KeyInformation && Length) return STATUS_INVALID_PARAMETER;

    switch (KeyInformationClass) {
    case KeyBasicInformation: {
        ULONG fixed = offsetof(KEY_BASIC_INFORMATION, Name);
        ULONG needed = fixed + key->namelen;
        ULONG copy;
        KEY_BASIC_INFORMATION *info;

        if (ResultLength) *ResultLength = needed;
        if (Length < fixed) return STATUS_BUFFER_TOO_SMALL;
        info = (KEY_BASIC_INFORMATION *)KeyInformation;
        info->LastWriteTime = key->last_write_time;
        info->TitleIndex = 0;
        info->NameLength = key->namelen;
        copy = key->namelen;
        if (fixed + copy > Length)
            copy = Length - fixed;
        if (copy > 0 && key->name) memcpy(info->Name, key->name, copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }

    case KeyNodeInformation: {
        ULONG fixed = offsetof(KEY_NODE_INFORMATION, Name);
        ULONG needed = fixed + key->namelen;
        ULONG copy;
        KEY_NODE_INFORMATION *info;

        if (ResultLength) *ResultLength = needed;
        if (Length < fixed) return STATUS_BUFFER_TOO_SMALL;
        info = (KEY_NODE_INFORMATION *)KeyInformation;
        info->LastWriteTime = key->last_write_time;
        info->TitleIndex = 0;
        info->ClassOffset = (ULONG)-1;
        info->ClassLength = 0;
        info->NameLength = key->namelen;
        copy = key->namelen;
        if (fixed + copy > Length)
            copy = Length - fixed;
        if (copy > 0 && key->name) memcpy(info->Name, key->name, copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }

    case KeyFullInformation: {
        KEY_FULL_INFORMATION *info;
        ULONG needed = sizeof(KEY_FULL_INFORMATION);

        if (ResultLength) *ResultLength = needed;
        if (Length < needed) return STATUS_BUFFER_TOO_SMALL;
        info = (KEY_FULL_INFORMATION *)KeyInformation;
        memset(info, 0, sizeof(*info));
        info->LastWriteTime = key->last_write_time;
        info->ClassOffset = (ULONG)-1;
        info->SubKeys = (ULONG)(key->last_subkey + 1);
        info->Values = (ULONG)(key->last_value + 1);
        for (int i = 0; i <= key->last_value; i++) {
            if (key->values[i].namelen > info->MaxValueNameLen)
                info->MaxValueNameLen = key->values[i].namelen;
            if (key->values[i].len > info->MaxValueDataLen)
                info->MaxValueDataLen = key->values[i].len;
        }
        for (int i = 0; i <= key->last_subkey; i++) {
            if (key->subkeys[i]->namelen > info->MaxNameLen)
                info->MaxNameLen = key->subkeys[i]->namelen;
        }
        return STATUS_SUCCESS;
    }

    default:
        if (ResultLength) *ResultLength = 0;
        return STATUS_INVALID_INFO_CLASS;
    }
}

NTSTATUS __stdcall NtSetInformationKey(
    HANDLE KeyHandle,
    ULONG KeySetInformationClass,
    PVOID KeySetInformation,
    ULONG Length)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;

    reg_probe("set-info", "begin", KeyHandle,
              (unsigned long)KeySetInformationClass, (unsigned long)Length,
              entry ? (unsigned long)entry->kernel_id : 0);

    if (registry_handle_is_kernel(entry)) {
        myos_reg_set_key_info_req_t req;
        NTSTATUS status;

        if (entry->wow_fell) {
            if (!NT_SUCCESS(status = reg_wow_own_key(KeyHandle))) return status;
            entry = find_reg_handle_entry(KeyHandle);
        }
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.info_class = KeySetInformationClass;
        req.buffer = KeySetInformation;
        req.length = Length;
        status = (NTSTATUS)myos_reg_set_key_info(&req);
        if (NT_SUCCESS(status))
            registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_LAST_SET);
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;
    if (!KeySetInformation) return STATUS_INVALID_PARAMETER;

    switch (KeySetInformationClass) {
    case 0: {
        const KEY_WRITE_TIME_INFORMATION *info;
        if (Length < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
        info = (const KEY_WRITE_TIME_INFORMATION *)KeySetInformation;
        key->last_write_time = info->LastWriteTime;
        break;
    }
    case 1: {
        const KEY_WOW64_FLAGS_INFORMATION *info;
        if (Length < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
        info = (const KEY_WOW64_FLAGS_INFORMATION *)KeySetInformation;
        key->wow64_flags = info->Wow64Flags;
        reg_key_touch(key);
        break;
    }
    case 2: {
        const KEY_CONTROL_FLAGS_INFORMATION *info;
        if (Length < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
        info = (const KEY_CONTROL_FLAGS_INFORMATION *)KeySetInformation;
        key->control_flags = info->ControlFlags;
        reg_key_touch(key);
        break;
    }
    default:
        return STATUS_INVALID_INFO_CLASS;
    }

    if (!find_tx_key_by_handle(KeyHandle))
        registry_notify_signal_key(key, REG_NOTIFY_CHANGE_LAST_SET);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtDeleteKey
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtDeleteKey(HANDLE KeyHandle)
{
    if (reg_trace_followed(KeyHandle)) reg_trace_note("DELETE-KEY", KeyHandle, NULL, 0, 0, 0, 0);
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;
    struct reg_key *parent;
    uintptr_t tx_key;
    if (registry_handle_is_kernel(entry)) {
        int have_path = NT_SUCCESS(reg_ensure_kernel_path(entry));
        NTSTATUS status;
#if defined(MYOS_HAS_WOW64)
        WCHAR native[REG_WOW_MAX_CHARS + 1];
        ULONG native_chars = 0;
        if (reg_wow_delete_key(entry, native, &native_chars, &status)) {
            if (NT_SUCCESS(status)) reg_clear_handle_entry(entry);
            return status;
        }
#endif
        status = (NTSTATUS)myos_reg_delete_key(entry->kernel_id);
#if defined(MYOS_HAS_WOW64)
        if (NT_SUCCESS(status) && native_chars) {        /* its 64-bit twin must not show up in its place */
            HANDLE twin = NULL;
            if (NT_SUCCESS(reg_wow_open_abs(&twin, native, native_chars, 0, NULL))) { NtCloseKey(twin); reg_gone_add(native, native_chars); }
        }
#endif
        if (NT_SUCCESS(status) && have_path) {
            registry_notify_signal_kernel_parent(entry, REG_NOTIFY_CHANGE_NAME);
            registry_notify_cancel_subtree_path(entry->kernel_path, entry->kernel_path_len, STATUS_KEY_DELETED);
        }
        if (NT_SUCCESS(status)) {
            reg_query_cache_clear();
            reg_open_cache_clear();
            reg_clear_handle_entry(entry);
        }
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;
    tx_key = find_tx_key_by_handle(KeyHandle);

    /* Only allow deleting leaf keys (no subkeys) */
    if (key->last_subkey >= 0) return STATUS_ACCESS_DENIED;

    /* Remove from parent's subkey array */
    parent = key->parent;
    if (parent) {
        for (int i = 0; i <= parent->last_subkey; i++) {
            if (parent->subkeys[i] == key) {
                for (int j = i; j < parent->last_subkey; j++)
                    parent->subkeys[j] = parent->subkeys[j + 1];
                parent->subkeys[parent->last_subkey] = NULL;
                parent->last_subkey--;
                reg_key_touch(parent);
                break;
            }
        }
    }

    /* Free all handles pointing to this key */
    for (size_t i = 0; i < reg_handle_capacity(); i++) {
        reg_handle_entry_t *handle_entry = reg_handle_slot(i);
        if (handle_entry && handle_entry->key == key) {
            memset(handle_entry, 0, sizeof(*handle_entry));
        }
    }

    if (!tx_key) {
        registry_notify_signal_key(parent ? parent : key, REG_NOTIFY_CHANGE_NAME);
        registry_notify_cancel_subtree_key(key, STATUS_KEY_DELETED);
    }
    free_key(key);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtSetValueKey
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtSetValueKey(
    HANDLE KeyHandle,
    PUNICODE_STRING ValueName,
    ULONG TitleIndex,
    ULONG Type,
    PVOID Data,
    ULONG DataSize)
{
    NTSTATUS status;
    (void)TitleIndex;
    /* MYOS_REG_TRACE=<text>: writes through a followed handle too (who empties a key) */
    if (reg_trace_followed(KeyHandle) && ValueName)
        reg_trace_note("SET-VALUE", KeyHandle, ValueName->Buffer, ValueName->Length, Type, 0, DataSize);
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;

    reg_probe_value_begin("set-value", KeyHandle, ValueName,
                          (unsigned long)Type, (unsigned long)DataSize);

    if (entry && entry->wow_fell) {
        if (!NT_SUCCESS(status = reg_wow_own_key(KeyHandle))) return status;
        entry = find_reg_handle_entry(KeyHandle);
    }
    if (registry_handle_is_kernel(entry)) {
        myos_reg_set_value_req_t req;
#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
        int dbg_log = reg_debug_take();
        uint64_t dbg_start_us = dbg_log ? myos_timer_get_monotonic_us() : 0;
        ULONG dbg_name_len = ValueName ? ValueName->Length : 0;
        if (dbg_log)
            DbgPrint("[NTDLL-REG] set_value begin key_id=%d name_len=%lu type=%lu data_len=%lu\n",
                     entry->kernel_id, (unsigned long)dbg_name_len,
                     (unsigned long)Type, (unsigned long)DataSize);
#endif
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.name = ValueName ? (const uint16_t *)ValueName->Buffer : NULL;
        req.name_len = ValueName ? ValueName->Length : 0;
        req.type = Type;
        req.data = Data;
        req.data_len = DataSize;
        status = (NTSTATUS)myos_reg_set_value(&req);
        reg_probe("set-value", "done", KeyHandle,
                  (unsigned long)status,
                  ValueName ? (unsigned long)ValueName->Length : 0,
                  (unsigned long)DataSize);
#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
        if (dbg_log)
            DbgPrint("[NTDLL-REG] set_value done key_id=%d status=0x%lx name_len=%lu data_len=%lu dt_ms=%lu\n",
                     entry->kernel_id, (unsigned long)status,
                     (unsigned long)dbg_name_len, (unsigned long)DataSize,
                     reg_debug_elapsed_ms(dbg_start_us));
#endif
        if (NT_SUCCESS(status)) {
            reg_query_cache_clear_key(entry->kernel_id);
            registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_LAST_SET);
        }
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;

    const WCHAR *name = ValueName ? ValueName->Buffer : NULL;
    int name_bytes = ValueName ? ValueName->Length : 0;

    status = set_value(key, name, name_bytes, Type, Data, DataSize);
    if (NT_SUCCESS(status)) {
        if (!find_tx_key_by_handle(KeyHandle))
            registry_notify_signal_key(key, REG_NOTIFY_CHANGE_LAST_SET);
    }
    return status;
}

/* --------------------------------------------------------------------------
 * NtQueryValueKey
 * -------------------------------------------------------------------------- */
static int kernel_registry_query_value_cache_replay(int key_id,
                                                    PUNICODE_STRING ValueName,
                                                    ULONG KeyValueInformationClass,
                                                    PVOID KeyValueInformation,
                                                    ULONG Length,
                                                    PULONG ResultLength,
                                                    NTSTATUS *status_out)
{
    return reg_query_cache_lookup_replay(key_id, ValueName, KeyValueInformationClass,
                                         KeyValueInformation, Length, ResultLength,
                                         status_out);
}

static NTSTATUS kernel_registry_query_value_uncached(int key_id,
                                                     PUNICODE_STRING ValueName,
                                                     ULONG KeyValueInformationClass,
                                                     PVOID KeyValueInformation,
                                                     ULONG Length,
                                                     PULONG ResultLength)
{
    myos_reg_query_value_req_t req;
    NTSTATUS status;

    memset(&req, 0, sizeof(req));
    req.key_id = key_id;
    req.name = ValueName ? (const uint16_t *)ValueName->Buffer : NULL;
    req.name_len = ValueName ? ValueName->Length : 0;
    req.info_class = (uint32_t)KeyValueInformationClass;
    req.buffer = KeyValueInformation;
    req.length = Length;
    req.result_length = (uint32_t *)ResultLength;

    status = (NTSTATUS)myos_reg_query_value(&req);
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
        reg_query_cache_store(key_id, ValueName, KeyValueInformationClass, status, NULL, 0);
    else if (status == STATUS_SUCCESS && ResultLength)
        reg_query_cache_store(key_id, ValueName, KeyValueInformationClass, status,
                              KeyValueInformation, *ResultLength);
    return status;
}

static NTSTATUS kernel_registry_query_value_cached(int key_id,
                                                   PUNICODE_STRING ValueName,
                                                   ULONG KeyValueInformationClass,
                                                   PVOID KeyValueInformation,
                                                   ULONG Length,
                                                   PULONG ResultLength)
{
    NTSTATUS cached_status;

    if (kernel_registry_query_value_cache_replay(key_id, ValueName,
                                                 KeyValueInformationClass,
                                                 KeyValueInformation, Length,
                                                 ResultLength, &cached_status))
        return cached_status;
    return kernel_registry_query_value_uncached(key_id, ValueName,
                                                KeyValueInformationClass,
                                                KeyValueInformation, Length,
                                                ResultLength);
}

NTSTATUS __stdcall NtQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName,
                                  KEY_VALUE_INFORMATION_CLASS KeyValueInformationClass,
                                  PVOID KeyValueInformation, ULONG Length, PULONG ResultLength);

static NTSTATUS reg_query_value_key(
    HANDLE KeyHandle,
    PUNICODE_STRING ValueName,
    KEY_VALUE_INFORMATION_CLASS KeyValueInformationClass,
    PVOID KeyValueInformation,
    ULONG Length,
    PULONG ResultLength)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;

    reg_probe_value_begin("query-value", KeyHandle, ValueName,
                          (unsigned long)KeyValueInformationClass,
                          (unsigned long)Length);

#if defined(MYOS_HAS_WOW64)
    /* WoW64: the program directories of a 32-bit program are the x86 ones.  Windows keeps
     * them in the redirected Wow6432Node view; MyOS has one view and answers these two
     * values of ...\Microsoft\Windows\CurrentVersion from their "(x86)" twins (installers
     * such as 7-Zip and NSIS take the target folder from here). */
    if (ValueName && ValueName->Buffer && registry_handle_is_kernel(entry) && myos_wow64_is_process() &&
        !entry->view64)
    {
        static const WCHAR pf[] = L"ProgramFilesDir", cf[] = L"CommonFilesDir";
        static const WCHAR pf86[] = L"ProgramFilesDir (x86)", cf86[] = L"CommonFilesDir (x86)";
        static const WCHAR tail[] = L"\\Microsoft\\Windows\\CurrentVersion";
        static const WCHAR head[] = L"Registry\\Machine\\";   /* the kernel reports paths without the leading backslash */
        const WCHAR *alt = NULL;
        ULONG alt_len = 0;

        if (ValueName->Length == sizeof(pf) - sizeof(WCHAR) && !memicmp_w(ValueName->Buffer, pf, ValueName->Length))
        { alt = pf86; alt_len = sizeof(pf86) - sizeof(WCHAR); }
        else if (ValueName->Length == sizeof(cf) - sizeof(WCHAR) && !memicmp_w(ValueName->Buffer, cf, ValueName->Length))
        { alt = cf86; alt_len = sizeof(cf86) - sizeof(WCHAR); }
        if (alt && reg_ensure_kernel_path(entry) == STATUS_SUCCESS &&
            entry->kernel_path_len > sizeof(tail) - sizeof(WCHAR) + sizeof(head) - sizeof(WCHAR) &&
            !memicmp_w(entry->kernel_path + (entry->kernel_path[0] == '\\'), head, (int)(sizeof(head) - sizeof(WCHAR))) &&
            !memicmp_w((const WCHAR *)((const char *)entry->kernel_path + entry->kernel_path_len - (sizeof(tail) - sizeof(WCHAR))),
                       tail, (int)(sizeof(tail) - sizeof(WCHAR))))
        {
            UNICODE_STRING alt_name;
            NTSTATUS alt_status;
            alt_name.Buffer = (WCHAR *)alt;
            alt_name.Length = (USHORT)alt_len;
            alt_name.MaximumLength = (USHORT)(alt_len + sizeof(WCHAR));
            alt_status = NtQueryValueKey(KeyHandle, &alt_name, KeyValueInformationClass, KeyValueInformation, Length, ResultLength);
            if (alt_status != STATUS_OBJECT_NAME_NOT_FOUND) return alt_status;
        }
    }
#endif

    {   /* REGDIAG: trace which value names Salamander reads in its config loop */
        static int regqv_trace_n;
        if (regqv_trace_n++ < 0) {
            char vn[160]; char line[224];
            reg_probe_wstr(vn, sizeof(vn), ValueName ? ValueName->Buffer : NULL,
                           ValueName ? (ULONG)ValueName->Length : 0);
            snprintf(line, sizeof(line), "[REGQV] tid=%u h=%p value='%s'\n",
                     (unsigned)myos_thread_self(), KeyHandle, vn);
            myos_print(line);
        }
    }

    if (registry_handle_is_kernel(entry)) {
        NTSTATUS status;
        if (kernel_registry_query_value_cache_replay(entry->kernel_id, ValueName,
                                                     (ULONG)KeyValueInformationClass,
                                                     KeyValueInformation, Length,
                                                     ResultLength, &status)) {
            reg_probe("query-value", "cache", KeyHandle,
                      (unsigned long)status,
                      ResultLength ? (unsigned long)*ResultLength : 0,
                      entry ? (unsigned long)entry->kernel_id : 0);
            return status;
        }
#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
        int dbg_log = reg_debug_take();
        uint64_t dbg_start_us = dbg_log ? myos_timer_get_monotonic_us() : 0;
        ULONG dbg_name_len = ValueName ? ValueName->Length : 0;
        if (dbg_log)
            DbgPrint("[NTDLL-REG] query_value begin key_id=%d name_len=%lu class=%u length=%lu\n",
                     entry->kernel_id, (unsigned long)dbg_name_len,
                     (unsigned int)KeyValueInformationClass, (unsigned long)Length);
#endif
        status = kernel_registry_query_value_uncached(entry->kernel_id, ValueName,
                                                      (ULONG)KeyValueInformationClass,
                                                      KeyValueInformation, Length,
                                                      ResultLength);
        if (status == STATUS_SUCCESS &&
            KeyValueInformationClass == KeyValuePartialInformation &&
            KeyValueInformation && Length >= offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data)) {
            KEY_VALUE_PARTIAL_INFORMATION *info = (KEY_VALUE_PARTIAL_INFORMATION *)KeyValueInformation;
            ULONG first = 0;
            if (info->DataLength >= sizeof(first) &&
                Length >= offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(first))
                memcpy(&first, info->Data, sizeof(first));
            reg_probe("query-value-partial", "done", KeyHandle,
                      (unsigned long)info->Type,
                      (unsigned long)info->DataLength,
                      (unsigned long)first);
        }
        reg_probe("query-value", "done", KeyHandle,
                  (unsigned long)status,
                  ResultLength ? (unsigned long)*ResultLength : 0,
                  entry ? (unsigned long)entry->kernel_id : 0);
#if MYOS_WINE_DEBUG && MYOS_WINE_REGISTRY_DEBUG
        if (dbg_log)
            DbgPrint("[NTDLL-REG] query_value done key_id=%d status=0x%lx name_len=%lu result_len=%lu dt_ms=%lu\n",
                     entry->kernel_id, (unsigned long)status,
                     (unsigned long)dbg_name_len,
                     ResultLength ? (unsigned long)*ResultLength : 0,
                     reg_debug_elapsed_ms(dbg_start_us));
#endif
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;

    const WCHAR *name = ValueName ? ValueName->Buffer : NULL;
    int name_bytes = ValueName ? ValueName->Length : 0;

    struct reg_value *val = find_value(key, name, name_bytes);
    if (!val) {
        if (ResultLength) *ResultLength = 0;
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    switch (KeyValueInformationClass) {
    case 0: /* KeyValueBasicInformation */ {
        ULONG needed = sizeof(KEY_VALUE_BASIC_INFORMATION) + val->namelen;
        if (ResultLength) *ResultLength = needed;
        if (Length < sizeof(KEY_VALUE_BASIC_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
        KEY_VALUE_BASIC_INFORMATION *info = (KEY_VALUE_BASIC_INFORMATION *)KeyValueInformation;
        info->TitleIndex = 0;
        info->Type = val->type;
        info->NameLength = val->namelen;
        ULONG copy = val->namelen;
        if (sizeof(KEY_VALUE_BASIC_INFORMATION) + copy > Length)
            copy = Length - sizeof(KEY_VALUE_BASIC_INFORMATION);
        if (copy > 0 && val->name) memcpy(info->Name, val->name, copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    case 2: /* KeyValuePartialInformation */ {
        ULONG needed = offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + val->len;
        if (ResultLength) *ResultLength = needed;
        if (Length < offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data)) return STATUS_BUFFER_TOO_SMALL;
        KEY_VALUE_PARTIAL_INFORMATION *info = (KEY_VALUE_PARTIAL_INFORMATION *)KeyValueInformation;
        info->TitleIndex = 0;
        info->Type = val->type;
        info->DataLength = val->len;
        ULONG copy = val->len;
        if (offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + copy > Length)
            copy = Length - offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data);
        if (copy > 0 && val->data) memcpy(info->Data, val->data, copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    case 1: /* KeyValueFullInformation */ {
        ULONG hdr = offsetof(KEY_VALUE_FULL_INFORMATION, Name);
        ULONG needed = hdr + val->namelen + val->len;
        if (ResultLength) *ResultLength = needed;
        if (Length < hdr) return STATUS_BUFFER_TOO_SMALL;
        KEY_VALUE_FULL_INFORMATION *info = (KEY_VALUE_FULL_INFORMATION *)KeyValueInformation;
        info->TitleIndex = 0;
        info->Type = val->type;
        info->NameLength = val->namelen;
        info->DataLength = val->len;
        info->DataOffset = hdr + val->namelen;
        ULONG avail = Length - hdr;
        ULONG name_copy = val->namelen < avail ? val->namelen : avail;
        if (name_copy > 0 && val->name) memcpy(info->Name, val->name, name_copy);
        avail -= name_copy;
        ULONG data_copy = val->len < avail ? val->len : avail;
        if (data_copy > 0 && val->data) memcpy((UCHAR *)info + info->DataOffset, val->data, data_copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    default:
        return STATUS_INVALID_PARAMETER;
    }
}

NTSTATUS __stdcall NtQueryValueKey(
    HANDLE KeyHandle,
    PUNICODE_STRING ValueName,
    KEY_VALUE_INFORMATION_CLASS KeyValueInformationClass,
    PVOID KeyValueInformation,
    ULONG Length,
    PULONG ResultLength)
{
    NTSTATUS status;
#if defined(MYOS_HAS_WOW64)
    int hidden = reg_gone_count && reg_wow_value_gone(KeyHandle, ValueName);       /* what this program has deleted of the 64-bit key */
    reg_handle_entry_t *fell = hidden ? find_reg_handle_entry(KeyHandle) : NULL;
    if (fell && fell->wow_fell) { if (ResultLength) *ResultLength = 0; return STATUS_OBJECT_NAME_NOT_FOUND; }
#endif
    status = reg_query_value_key(KeyHandle, ValueName, KeyValueInformationClass,
                                 KeyValueInformation, Length, ResultLength);
#if defined(MYOS_HAS_WOW64)
    /* WoW64: a value missing in a system key of the 32-bit view comes from the 64-bit key */
    if (status == STATUS_OBJECT_NAME_NOT_FOUND && !hidden) {
        HANDLE twin = reg_wow_value_twin(find_reg_handle_entry(KeyHandle));
        if (twin) {
            status = reg_query_value_key(twin, ValueName, KeyValueInformationClass,
                                         KeyValueInformation, Length, ResultLength);
            NtCloseKey(twin);
        }
    }
#endif
    {
        /* MYOS_REG_QTRACE=1 (environment or C:\MYOS\DEBUG.ENV): every value query that ends with a
         * buffer status although the caller passed a data buffer (Length 12 = kernelbase's size probe
         * is left out), and every answer whose length is at most the fixed header ("more data" with
         * no data is what programs trip over), first 2000.  =2: every query. */
        extern const char *myos_dbgenv(const char *key);
        static int qtrace = -1, qtrace_n;
        if (reg_trace_followed(KeyHandle))
            reg_trace_note("query-value", KeyHandle, ValueName ? ValueName->Buffer : NULL,
                           ValueName ? (ULONG)ValueName->Length : 0, Length, status, ResultLength ? *ResultLength : 0);
        if (qtrace < 0) {
            const char *e = myos_dbgenv("MYOS_REG_QTRACE");
            qtrace = (e && *e && *e != '0') ? (*e == '2' ? 2 : 1) : 0;
        }
        if (qtrace && qtrace_n < 2000 &&
            (qtrace == 2 || ((status == STATUS_BUFFER_OVERFLOW || status == STATUS_BUFFER_TOO_SMALL) && Length != 12) ||
             (status == STATUS_SUCCESS && ResultLength && *ResultLength <= 12))) {
            char vn[120]; char line[260];
            qtrace_n++;
            reg_probe_wstr(vn, sizeof(vn), ValueName ? ValueName->Buffer : NULL,
                           ValueName ? (ULONG)ValueName->Length : 0);
            snprintf(line, sizeof(line), "[REGQ] pid %d tid %u key %p value '%s' class %u length %lu -> 0x%lx result %lu (caller %p)\n",
                     (int)myos_get_pid(), (unsigned)myos_thread_self(), KeyHandle, vn,
                     (unsigned)KeyValueInformationClass, (unsigned long)Length, (unsigned long)status,
                     ResultLength ? (unsigned long)*ResultLength : 0, __builtin_return_address(0));
            myos_print(line);
        }
    }
    return status;
}

/* --------------------------------------------------------------------------
 * NtDeleteValueKey
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtDeleteValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName)
{
    NTSTATUS status;
    if (reg_trace_followed(KeyHandle) && ValueName)
        reg_trace_note("DELETE-VALUE", KeyHandle, ValueName->Buffer, ValueName->Length, 0, 0, 0);
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;

#if defined(MYOS_HAS_WOW64)
    NTSTATUS hidden = STATUS_OBJECT_NAME_NOT_FOUND;
    if (registry_handle_is_kernel(entry) && reg_wow_delete_value(KeyHandle, ValueName, &hidden) && entry->wow_fell) return hidden;
#endif
    if (registry_handle_is_kernel(entry)) {
        myos_reg_delete_value_req_t req;
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.name = ValueName ? (const uint16_t *)ValueName->Buffer : NULL;
        req.name_len = ValueName ? ValueName->Length : 0;
        status = (NTSTATUS)myos_reg_delete_value(&req);
        if (NT_SUCCESS(status)) {
            reg_query_cache_clear_key(entry->kernel_id);
            registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_LAST_SET);
        }
#if defined(MYOS_HAS_WOW64)
        if (status == STATUS_OBJECT_NAME_NOT_FOUND) status = hidden;
#endif
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;

    const WCHAR *name = ValueName ? ValueName->Buffer : NULL;
    int name_bytes = ValueName ? ValueName->Length : 0;

    status = delete_value(key, name, name_bytes);
    if (NT_SUCCESS(status)) {
        if (!find_tx_key_by_handle(KeyHandle))
            registry_notify_signal_key(key, REG_NOTIFY_CHANGE_LAST_SET);
    }
    return status;
}

/* --------------------------------------------------------------------------
 * NtEnumerateKey — enumerate child keys
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtEnumerateKey(
    HANDLE KeyHandle,
    ULONG Index,
    KEY_INFORMATION_CLASS KeyInformationClass,
    PVOID KeyInformation,
    ULONG Length,
    PULONG ResultLength)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *parent = entry ? entry->key : NULL;

    reg_probe("enum-key", "begin", KeyHandle,
              (unsigned long)Index, (unsigned long)KeyInformationClass,
              (unsigned long)Length);

    if (registry_handle_is_kernel(entry)) {
        myos_reg_enum_key_req_t req;
        NTSTATUS status;
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.index = Index;
        {   /* WoW64: a system key's 64-bit twin adds the subkeys the 32-bit key lacks */
            reg_wm_t wm;
            if (reg_wm_get(entry, 0, Index == 0, &wm) == 0 && Index >= wm.n32) {
                if (Index - wm.n32 >= wm.nextra) { if (ResultLength) *ResultLength = 0; return STATUS_NO_MORE_ENTRIES; }
                req.key_id = wm.twin_id;
                req.index = wm.map[Index - wm.n32];
            }
        }
        req.info_class = (uint32_t)KeyInformationClass;
        req.buffer = KeyInformation;
        req.length = Length;
        req.result_length = (uint32_t *)ResultLength;
        status = (NTSTATUS)myos_reg_enum_key(&req);
        reg_probe("enum-key", "done", KeyHandle,
                  (unsigned long)status,
                  ResultLength ? (unsigned long)*ResultLength : 0,
                  entry ? (unsigned long)entry->kernel_id : 0);
        if (reg_trace_followed(KeyHandle))
            reg_trace_note("enum-key", KeyHandle,
                           (status == STATUS_SUCCESS && KeyInformationClass == 0 && KeyInformation && Length > 16) ? (const WCHAR *)((char *)KeyInformation + 16) : NULL,
                           (status == STATUS_SUCCESS && KeyInformationClass == 0 && KeyInformation && Length > 16) ? *(ULONG *)((char *)KeyInformation + 12) : 0,
                           Index, status, ResultLength ? *ResultLength : 0);
        return status;
    }
    if (!parent) return STATUS_INVALID_HANDLE;

    if ((int)Index > parent->last_subkey) {
        if (ResultLength) *ResultLength = 0;
        return STATUS_NO_MORE_ENTRIES;
    }

    struct reg_key *child = parent->subkeys[Index];

    switch (KeyInformationClass) {
    case 0: /* KeyBasicInformation */ {
        ULONG fixed = offsetof(KEY_BASIC_INFORMATION, Name);
        ULONG needed = fixed + child->namelen;
        if (ResultLength) *ResultLength = needed;
        if (Length < fixed) return STATUS_BUFFER_TOO_SMALL;
        KEY_BASIC_INFORMATION *info = (KEY_BASIC_INFORMATION *)KeyInformation;
        info->LastWriteTime = child->last_write_time;
        info->TitleIndex = 0;
        info->NameLength = child->namelen;
        ULONG copy = child->namelen;
        if (fixed + copy > Length)
            copy = Length - fixed;
        if (copy > 0) memcpy(info->Name, child->name, copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    case 1: /* KeyNodeInformation */ {
        ULONG fixed = offsetof(KEY_NODE_INFORMATION, Name);
        ULONG needed = fixed + child->namelen;
        if (ResultLength) *ResultLength = needed;
        if (Length < fixed) return STATUS_BUFFER_TOO_SMALL;
        KEY_NODE_INFORMATION *info = (KEY_NODE_INFORMATION *)KeyInformation;
        info->LastWriteTime = child->last_write_time;
        info->TitleIndex = 0;
        info->ClassOffset = (ULONG)-1;
        info->ClassLength = 0;
        info->NameLength = child->namelen;
        ULONG copy = child->namelen;
        if (fixed + copy > Length)
            copy = Length - fixed;
        if (copy > 0) memcpy(info->Name, child->name, copy);
        return (needed > Length) ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
    case 2: /* KeyFullInformation */ {
        ULONG needed = sizeof(KEY_FULL_INFORMATION);
        if (ResultLength) *ResultLength = needed;
        if (Length < needed) return STATUS_BUFFER_TOO_SMALL;
        KEY_FULL_INFORMATION *info = (KEY_FULL_INFORMATION *)KeyInformation;
        memset(info, 0, sizeof(*info));
        info->LastWriteTime = child->last_write_time;
        info->SubKeys = (ULONG)(child->last_subkey + 1);
        info->Values = (ULONG)(child->last_value + 1);
        /* Compute max name/data lengths */
        for (int i = 0; i <= child->last_value; i++) {
            if (child->values[i].namelen > info->MaxValueNameLen)
                info->MaxValueNameLen = child->values[i].namelen;
            if (child->values[i].len > info->MaxValueDataLen)
                info->MaxValueDataLen = child->values[i].len;
        }
        for (int i = 0; i <= child->last_subkey; i++) {
            if (child->subkeys[i]->namelen > info->MaxNameLen)
                info->MaxNameLen = child->subkeys[i]->namelen;
        }
        return STATUS_SUCCESS;
    }
    default:
        if (ResultLength) *ResultLength = 0;
        return STATUS_SUCCESS;
    }
}

/* --------------------------------------------------------------------------
 * NtEnumerateValueKey
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtEnumerateValueKey(
    HANDLE KeyHandle,
    ULONG Index,
    KEY_VALUE_INFORMATION_CLASS KeyValueInformationClass,
    PVOID KeyValueInformation,
    ULONG Length,
    PULONG ResultLength)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;

    reg_probe("enum-value", "begin", KeyHandle,
              (unsigned long)Index, (unsigned long)KeyValueInformationClass,
              (unsigned long)Length);

    if (registry_handle_is_kernel(entry)) {
        myos_reg_enum_value_req_t req;
        NTSTATUS status;
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.index = Index;
        {   /* WoW64: a system key's 64-bit twin adds the values the 32-bit key lacks */
            reg_wm_t wm;
            if (reg_wm_get(entry, 1, Index == 0, &wm) == 0 && Index >= wm.n32) {
                if (Index - wm.n32 >= wm.nextra) { if (ResultLength) *ResultLength = 0; return STATUS_NO_MORE_ENTRIES; }
                req.key_id = wm.twin_id;
                req.index = wm.map[Index - wm.n32];
            }
        }
        req.info_class = (uint32_t)KeyValueInformationClass;
        req.buffer = KeyValueInformation;
        req.length = Length;
        req.result_length = (uint32_t *)ResultLength;
        status = (NTSTATUS)myos_reg_enum_value(&req);
        reg_probe("enum-value", "done", KeyHandle,
                  (unsigned long)status,
                  ResultLength ? (unsigned long)*ResultLength : 0,
                  entry ? (unsigned long)entry->kernel_id : 0);
        return status;
    }
    if (!key) return STATUS_INVALID_HANDLE;

    if ((int)Index > key->last_value) {
        if (ResultLength) *ResultLength = 0;
        return STATUS_NO_MORE_ENTRIES;
    }

    struct reg_value *val = &key->values[Index];

    /* Construct a temp UNICODE_STRING and delegate to NtQueryValueKey */
    UNICODE_STRING vs;
    vs.Buffer = val->name;
    vs.Length = (USHORT)val->namelen;
    vs.MaximumLength = (USHORT)val->namelen;
    return NtQueryValueKey(KeyHandle, &vs, KeyValueInformationClass,
                           KeyValueInformation, Length, ResultLength);
}

/* --------------------------------------------------------------------------
 * NtCloseKey
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtCloseKey(HANDLE KeyHandle)
{
    reg_probe("close", "begin", KeyHandle, 0, 0, 0);
    free_handle(KeyHandle);
    return STATUS_SUCCESS;
}

int __cdecl ntdll_registry_handle_in_range(HANDLE KeyHandle)
{
    uintptr_t value = (uintptr_t)KeyHandle;
    return value >= REG_HANDLE_BASE && value < REG_HANDLE_END;
}

/* NtDuplicateObject on a registry key (crypt32's registry-backed
 * certificate stores do this through DuplicateHandle).  The copy gets its own
 * handle-table entry; kernel-backed keys either share the open-cache slot
 * (one more reference) or are re-opened by their absolute path. */
NTSTATUS __cdecl ntdll_registry_duplicate_handle(HANDLE KeyHandle, HANDLE *Out)
{
    HANDLE h = NULL;
    WCHAR *reopen_path = NULL;
    ULONG reopen_path_len = 0, view64 = 0, view32 = 0, wow_fell = 0;     /* the copy sees the registry as the handle does */
    reg_handle_entry_t *copy;

    if (!Out) return STATUS_INVALID_HANDLE;

    reg_handle_lock_acquire();
    {
        reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
        if (!entry) {
            reg_handle_lock_release();
            return STATUS_INVALID_HANDLE;
        }
        view64 = entry->view64; view32 = entry->view32; wow_fell = entry->wow_fell;
        if (registry_handle_is_kernel(entry)) {
            int slot = entry->kernel_cache_slot;
            if (slot != REG_OPEN_CACHE_SLOT_NONE &&
                reg_open_cache_addref_if_matches(slot, entry->kernel_id)) {
                h = alloc_kernel_handle_ex(entry->kernel_id, slot, entry->kernel_path, entry->kernel_path_len);
                if (h && (copy = find_reg_handle_entry(h))) { copy->view64 = view64; copy->view32 = view32; copy->wow_fell = wow_fell; }
                reg_handle_lock_release();
                if (!h) { reg_open_cache_release(slot); return STATUS_INSUFFICIENT_RESOURCES; }
                *Out = h;
                return STATUS_SUCCESS;
            }
            if (!NT_SUCCESS(reg_ensure_kernel_path(entry)) || !entry->kernel_path) {
                reg_handle_lock_release();
                return STATUS_INVALID_HANDLE;
            }
            reopen_path = reg_dup_wpath(entry->kernel_path, entry->kernel_path_len);
            reopen_path_len = entry->kernel_path_len;
        } else {
            h = alloc_handle(entry->key, entry->tx_key);
        }
    }
    reg_handle_lock_release();

    if (reopen_path) {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES attr;
        NTSTATUS st;
        name.Buffer = reopen_path;
        name.Length = (USHORT)reopen_path_len;
        name.MaximumLength = name.Length;
        memset(&attr, 0, sizeof(attr));
        attr.Length = sizeof(attr);
        attr.ObjectName = &name;
        st = kernel_registry_open_handle(Out, &attr, 0, NULL);
        if (NT_SUCCESS(st) && (copy = find_reg_handle_entry(*Out))) { copy->view64 = view64; copy->view32 = view32; copy->wow_fell = wow_fell; }
        myos_free(reopen_path);
        return st;
    }
    if (!h) return STATUS_INSUFFICIENT_RESOURCES;
    *Out = h;
    return STATUS_SUCCESS;
}

NTSTATUS __cdecl ntdll_registry_close_handle(HANDLE KeyHandle)
{
    if (!find_reg_handle_entry(KeyHandle)) return STATUS_INVALID_HANDLE;
    free_handle(KeyHandle);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtFlushKey — persist registry to disk
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtFlushKey(HANDLE KeyHandle)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    reg_probe("flush", "begin", KeyHandle, entry ? (unsigned long)entry->kernel_id : 0, 0, 0);
    if (registry_handle_is_kernel(entry))
        return (NTSTATUS)myos_reg_flush(entry->kernel_id);
    if (find_tx_key_by_handle(KeyHandle)) return STATUS_SUCCESS;
    return STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtNotifyChangeKey(
    HANDLE KeyHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    ULONG CompletionFilter,
    BOOLEAN WatchSubtree,
    PVOID ChangeBuffer,
    ULONG Length,
    BOOLEAN Asynchronous)
{
    struct reg_key *key;
    reg_handle_entry_t *entry;
    ULONG filter = CompletionFilter & ~REG_NOTIFY_THREAD_AGNOSTIC;

    (void)ChangeBuffer;
    (void)Length;
    reg_probe("notify", "begin", KeyHandle,
              (unsigned long)CompletionFilter, (unsigned long)WatchSubtree,
              (unsigned long)Asynchronous);
    if (!IoStatusBlock) return STATUS_INVALID_PARAMETER;

    entry = find_reg_handle_entry(KeyHandle);
    if (registry_handle_is_kernel(entry)) {
        if (!filter) return STATUS_INVALID_PARAMETER;
        if (filter & ~(REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_ATTRIBUTES |
                       REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_SECURITY))
            return STATUS_INVALID_PARAMETER;
        return registry_notify_register_kernel(KeyHandle, entry, filter, WatchSubtree,
                                               Event, ApcRoutine, ApcContext,
                                               IoStatusBlock, Asynchronous);
    }

    if (find_tx_key_by_handle(KeyHandle)) return STATUS_NOT_SUPPORTED;

    key = entry ? entry->key : NULL;
    if (!key) return STATUS_INVALID_HANDLE;

    if (!filter) return STATUS_INVALID_PARAMETER;
    if (filter & ~(REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_ATTRIBUTES |
                   REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_SECURITY))
        return STATUS_INVALID_PARAMETER;

    return registry_notify_register(KeyHandle, key, filter, WatchSubtree,
                                    Event, ApcRoutine, ApcContext,
                                    IoStatusBlock, Asynchronous);
}

NTSTATUS __stdcall NtNotifyChangeMultipleKeys(
    HANDLE MasterKeyHandle,
    ULONG Count,
    OBJECT_ATTRIBUTES *SubordinateObjects,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    ULONG CompletionFilter,
    BOOLEAN WatchTree,
    PVOID ChangeBuffer,
    ULONG Length,
    BOOLEAN Asynchronous)
{
    struct reg_key *master_key;
    reg_handle_entry_t *master_entry;
    reg_notify_watch_path_t *watch_paths = NULL;
    NTSTATUS status;

    (void)ChangeBuffer;
    (void)Length;
    reg_probe("notify-multi", "begin", MasterKeyHandle,
              (unsigned long)Count, (unsigned long)CompletionFilter,
              (unsigned long)Asynchronous);

    if (!IoStatusBlock) return STATUS_INVALID_PARAMETER;
    master_entry = find_reg_handle_entry(MasterKeyHandle);

    if (registry_handle_is_kernel(master_entry)) {
        if (CompletionFilter & ~(REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_ATTRIBUTES |
                                 REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_SECURITY))
            return STATUS_INVALID_PARAMETER;
        if (Count && !SubordinateObjects) return STATUS_INVALID_PARAMETER;
        if (!NT_SUCCESS(reg_ensure_kernel_path(master_entry))) return STATUS_INVALID_HANDLE;

        watch_paths = (reg_notify_watch_path_t *)myos_alloc(sizeof(*watch_paths) * (Count + 1));
        if (!watch_paths) return STATUS_INSUFFICIENT_RESOURCES;
        memset(watch_paths, 0, sizeof(*watch_paths) * (Count + 1));

        watch_paths[0].path_len_bytes = master_entry->kernel_path_len;
        watch_paths[0].path = reg_dup_wpath(master_entry->kernel_path, master_entry->kernel_path_len);
        if (!watch_paths[0].path) {
            myos_free(watch_paths);
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        for (ULONG i = 0; i < Count; ++i) {
            HANDLE tmp_handle = NULL;
            reg_handle_entry_t *tmp_entry;

            if (!SubordinateObjects[i].ObjectName || !SubordinateObjects[i].ObjectName->Buffer) {
                myos_free(watch_paths);
                return STATUS_INVALID_PARAMETER;
            }
            status = kernel_registry_open_handle(&tmp_handle, &SubordinateObjects[i], 0, NULL);
            if (!NT_SUCCESS(status)) {
                myos_free(watch_paths);
                return status;
            }
            tmp_entry = find_reg_handle_entry(tmp_handle);
            if (!registry_handle_is_kernel(tmp_entry)) {
                free_handle(tmp_handle);
                myos_free(watch_paths);
                return STATUS_INVALID_HANDLE;
            }
            if (!NT_SUCCESS(reg_ensure_kernel_path(tmp_entry))) {
                free_handle(tmp_handle);
                myos_free(watch_paths);
                return STATUS_INVALID_HANDLE;
            }
            watch_paths[i + 1].path_len_bytes = tmp_entry->kernel_path_len;
            watch_paths[i + 1].path = reg_dup_wpath(tmp_entry->kernel_path, tmp_entry->kernel_path_len);
            if (!watch_paths[i + 1].path) {
                free_handle(tmp_handle);
                myos_free(watch_paths);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            free_handle(tmp_handle);
        }

        status = registry_notify_register_paths(MasterKeyHandle, watch_paths, Count + 1,
                                                CompletionFilter, WatchTree, Event,
                                                ApcRoutine, ApcContext, IoStatusBlock,
                                                Asynchronous);
        myos_free(watch_paths);
        return status;
    }

    if (find_tx_key_by_handle(MasterKeyHandle)) return STATUS_NOT_SUPPORTED;

    master_key = master_entry ? master_entry->key : NULL;
    if (!master_key) return STATUS_INVALID_HANDLE;

    if (CompletionFilter & ~(REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_ATTRIBUTES |
                             REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_SECURITY))
        return STATUS_INVALID_PARAMETER;
    if (Count && !SubordinateObjects) return STATUS_INVALID_PARAMETER;

    watch_paths = (reg_notify_watch_path_t *)myos_alloc(sizeof(*watch_paths) * (Count + 1));
    if (!watch_paths) return STATUS_INSUFFICIENT_RESOURCES;
    memset(watch_paths, 0, sizeof(*watch_paths) * (Count + 1));

    {
        ULONG path_len = 0;
        if (build_key_relative_path_alloc(root_key, master_key,
                                          &watch_paths[0].path, &path_len) < 0) {
            myos_free(watch_paths);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        watch_paths[0].path_len_bytes = path_len;
    }

    for (ULONG i = 0; i < Count; ++i) {
        struct reg_key *sub_key;
        ULONG path_len = 0;

        if (!SubordinateObjects[i].ObjectName || !SubordinateObjects[i].ObjectName->Buffer) {
            myos_free(watch_paths);
            return STATUS_INVALID_PARAMETER;
        }
        if (SubordinateObjects[i].RootDirectory &&
            find_tx_key_by_handle(SubordinateObjects[i].RootDirectory)) {
            myos_free(watch_paths);
            return STATUS_NOT_SUPPORTED;
        }
        if (SubordinateObjects[i].RootDirectory &&
            !find_reg_handle_entry(SubordinateObjects[i].RootDirectory)) {
            myos_free(watch_paths);
            return STATUS_INVALID_HANDLE;
        }

        sub_key = resolve_path(&SubordinateObjects[i], 0, NULL);
        if (!sub_key) {
            myos_free(watch_paths);
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }

        if (build_key_relative_path_alloc(root_key, sub_key,
                                          &watch_paths[i + 1].path,
                                          &path_len) < 0) {
            myos_free(watch_paths);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        watch_paths[i + 1].path_len_bytes = path_len;
    }

    status = registry_notify_register_paths(MasterKeyHandle, watch_paths, Count + 1,
                                            CompletionFilter, WatchTree, Event,
                                            ApcRoutine, ApcContext, IoStatusBlock,
                                            Asynchronous);
    myos_free(watch_paths);
    return status;
}

/* --------------------------------------------------------------------------
 * Additional registry management APIs
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtRenameKey(HANDLE KeyHandle, PUNICODE_STRING NewName)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;
    struct reg_key *parent;
    WCHAR *new_name;
    WCHAR *old_name;
    WCHAR *old_path = NULL;
    ULONG old_path_len = 0;
    int have_old_path = 0;
    unsigned short old_namelen;
    NTSTATUS status;
    uintptr_t tx_key;

    if (registry_handle_is_kernel(entry)) {
        myos_reg_rename_req_t req;
        WCHAR *old_kernel_path;
        ULONG old_kernel_path_len;

        if (!NewName || !NewName->Buffer) return STATUS_INVALID_PARAMETER;
        if (entry->wow_fell) return STATUS_ACCESS_DENIED;        /* the 32-bit view has no such key of its own */
        if (!NT_SUCCESS(reg_ensure_kernel_path(entry))) return STATUS_INVALID_HANDLE;
        old_kernel_path_len = entry->kernel_path_len;
        old_kernel_path = reg_dup_wpath(entry->kernel_path, old_kernel_path_len);
        if (!old_kernel_path) return STATUS_INSUFFICIENT_RESOURCES;

        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.new_name = (const uint16_t *)NewName->Buffer;
        req.new_name_len = NewName->Length;
        status = (NTSTATUS)myos_reg_rename(&req);
        if (NT_SUCCESS(status)) {
            reg_query_cache_clear();
            reg_open_cache_clear();
            reg_update_kernel_path(entry);

            registry_notify_signal_kernel_parent(entry, REG_NOTIFY_CHANGE_NAME);
            registry_notify_signal_path(old_kernel_path, old_kernel_path_len, REG_NOTIFY_CHANGE_NAME);
            registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_NAME);
        }
        return status;
    }

    if (!key) return STATUS_INVALID_HANDLE;
    if (!NewName || !NewName->Buffer) return STATUS_INVALID_PARAMETER;
    if (!key->parent) return STATUS_ACCESS_DENIED;
    tx_key = find_tx_key_by_handle(KeyHandle);

    parent = key->parent;
    if (!tx_key)
        have_old_path = (build_key_relative_path_alloc(root_key, key, &old_path, &old_path_len) == 0);
    {
        int index;
        struct reg_key *existing = find_subkey(parent, NewName->Buffer, NewName->Length, &index);
        if (existing && existing != key) return STATUS_OBJECT_NAME_COLLISION;
        if (parent->last_subkey + 1 >= parent->nb_subkeys && !grow_subkeys(parent))
            return STATUS_INSUFFICIENT_RESOURCES;
    }

    new_name = wcsdup_n(NewName->Buffer, NewName->Length);
    if (NewName->Length > 0 && !new_name) return STATUS_INSUFFICIENT_RESOURCES;

    old_name = key->name;
    old_namelen = key->namelen;
    if (detach_subkey(key) < 0) {
        if (new_name) myos_free(new_name);
        return STATUS_UNSUCCESSFUL;
    }

    key->name = new_name;
    key->namelen = (unsigned short)NewName->Length;
    status = insert_existing_subkey(parent, key);
    if (!NT_SUCCESS(status)) {
        key->name = old_name;
        key->namelen = old_namelen;
        insert_existing_subkey(parent, key);
        if (new_name) myos_free(new_name);
        return status;
    }

    if (old_name) myos_free(old_name);
    reg_key_touch(parent);
    reg_key_touch(key);
    if (!tx_key) {
        registry_notify_signal_key(parent, REG_NOTIFY_CHANGE_NAME);
        if (have_old_path)
            registry_notify_signal_path(old_path, old_path_len, REG_NOTIFY_CHANGE_NAME);
        registry_notify_signal_key(key, REG_NOTIFY_CHANGE_NAME);
    }
    reg_query_cache_clear();
    reg_open_cache_clear();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryMultipleValueKey(
    HANDLE KeyHandle,
    KEY_MULTIPLE_VALUE_INFORMATION *ValueEntries,
    ULONG EntryCount,
    PVOID ValueBuffer,
    ULONG BufferLength,
    PULONG RequiredBufferLength)
{
    reg_handle_entry_t *handle_entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = handle_entry ? handle_entry->key : NULL;
    ULONG cursor = 0;
    uint32_t needed = 0;

    if (registry_handle_is_kernel(handle_entry)) {
        if (!ValueEntries && EntryCount) return STATUS_INVALID_PARAMETER;
        for (ULONG i = 0; i < EntryCount; i++) {
            KEY_MULTIPLE_VALUE_INFORMATION *entry = &ValueEntries[i];
            KEY_VALUE_PARTIAL_INFORMATION *info;
            unsigned char stack_info[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + REG_QUERY_CACHE_DATA_BYTES];
            uint32_t info_len = 0;
            NTSTATUS status;

            if (!entry->ValueName || !entry->ValueName->Buffer) return STATUS_INVALID_PARAMETER;
            status = kernel_registry_query_value_cached(handle_entry->kernel_id,
                                                        entry->ValueName,
                                                        KeyValuePartialInformation,
                                                        stack_info, sizeof(stack_info),
                                                        (PULONG)&info_len);
            if (status == STATUS_SUCCESS) {
                info = (KEY_VALUE_PARTIAL_INFORMATION *)stack_info;
            } else {
                myos_reg_query_value_req_t req;
                if (status != STATUS_BUFFER_TOO_SMALL && status != STATUS_BUFFER_OVERFLOW)
                    return status;
                info = (KEY_VALUE_PARTIAL_INFORMATION *)myos_alloc(info_len ? info_len : sizeof(*info));
                if (!info) return STATUS_INSUFFICIENT_RESOURCES;
                memset(&req, 0, sizeof(req));
                req.key_id = handle_entry->kernel_id;
                req.name = (const uint16_t *)entry->ValueName->Buffer;
                req.name_len = entry->ValueName->Length;
                req.info_class = KeyValuePartialInformation;
                req.buffer = info;
                req.length = info_len;
                req.result_length = &info_len;
                status = (NTSTATUS)myos_reg_query_value(&req);
                if (NT_SUCCESS(status))
                    reg_query_cache_store(handle_entry->kernel_id, entry->ValueName,
                                          KeyValuePartialInformation, status,
                                          info, info_len);
                if (!NT_SUCCESS(status)) {
                    myos_free(info);
                    return status;
                }
            }
            cursor = align_up_ulong(cursor);
            entry->Type = info->Type;
            entry->DataLength = info->DataLength;
            entry->DataOffset = cursor;
            cursor += info->DataLength;
            if ((void *)info != (void *)stack_info) myos_free(info);
        }

        needed = cursor;
        if (RequiredBufferLength) *RequiredBufferLength = needed;
        if (needed > BufferLength || (!ValueBuffer && needed)) return STATUS_BUFFER_TOO_SMALL;

        for (ULONG i = 0; i < EntryCount; i++) {
            KEY_MULTIPLE_VALUE_INFORMATION *entry = &ValueEntries[i];
            KEY_VALUE_PARTIAL_INFORMATION *info;
            unsigned char stack_info[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + REG_QUERY_CACHE_DATA_BYTES];
            uint32_t info_len = 0;
            NTSTATUS status;

            status = kernel_registry_query_value_cached(handle_entry->kernel_id,
                                                        entry->ValueName,
                                                        KeyValuePartialInformation,
                                                        stack_info, sizeof(stack_info),
                                                        (PULONG)&info_len);
            if (status == STATUS_SUCCESS) {
                info = (KEY_VALUE_PARTIAL_INFORMATION *)stack_info;
            } else {
                myos_reg_query_value_req_t req;
                ULONG alloc_len = offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + entry->DataLength;
                if (status != STATUS_BUFFER_TOO_SMALL && status != STATUS_BUFFER_OVERFLOW)
                    return status;
                if (info_len > alloc_len) alloc_len = info_len;
                info = (KEY_VALUE_PARTIAL_INFORMATION *)myos_alloc(alloc_len ? alloc_len : sizeof(*info));
                if (!info) return STATUS_INSUFFICIENT_RESOURCES;
                memset(&req, 0, sizeof(req));
                req.key_id = handle_entry->kernel_id;
                req.name = (const uint16_t *)entry->ValueName->Buffer;
                req.name_len = entry->ValueName->Length;
                req.info_class = KeyValuePartialInformation;
                req.buffer = info;
                req.length = alloc_len;
                req.result_length = &info_len;
                status = (NTSTATUS)myos_reg_query_value(&req);
                if (NT_SUCCESS(status))
                    reg_query_cache_store(handle_entry->kernel_id, entry->ValueName,
                                          KeyValuePartialInformation, status,
                                          info, info_len);
            }
            if (NT_SUCCESS(status) && info->DataLength)
                memcpy((UCHAR *)ValueBuffer + entry->DataOffset, info->Data, info->DataLength);
            if ((void *)info != (void *)stack_info) myos_free(info);
            if (!NT_SUCCESS(status)) return status;
        }
        return STATUS_SUCCESS;
    }

    if (!key) return STATUS_INVALID_HANDLE;
    if (!ValueEntries && EntryCount) return STATUS_INVALID_PARAMETER;

    for (ULONG i = 0; i < EntryCount; i++) {
        KEY_MULTIPLE_VALUE_INFORMATION *entry = &ValueEntries[i];
        struct reg_value *val;

        if (!entry->ValueName || !entry->ValueName->Buffer) return STATUS_INVALID_PARAMETER;
        val = find_value(key, entry->ValueName->Buffer, entry->ValueName->Length);
        if (!val) {
            if (RequiredBufferLength) *RequiredBufferLength = 0;
            return STATUS_OBJECT_NAME_NOT_FOUND;
        }

        cursor = align_up_ulong(cursor);
        entry->Type = val->type;
        entry->DataLength = val->len;
        entry->DataOffset = cursor;
        cursor += val->len;
    }

    needed = cursor;
    if (RequiredBufferLength) *RequiredBufferLength = needed;
    if (needed > BufferLength || (!ValueBuffer && needed)) return STATUS_BUFFER_TOO_SMALL;

    for (ULONG i = 0; i < EntryCount; i++) {
        KEY_MULTIPLE_VALUE_INFORMATION *entry = &ValueEntries[i];
        struct reg_value *val = find_value(key, entry->ValueName->Buffer, entry->ValueName->Length);
        if (!val) return STATUS_OBJECT_NAME_NOT_FOUND;
        if (val->len > 0 && val->data) {
            memcpy((UCHAR *)ValueBuffer + entry->DataOffset, val->data, val->len);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryLicenseValue(
    const UNICODE_STRING *ValueName,
    ULONG *Type,
    void *Data,
    ULONG DataSize,
    ULONG *ResultDataSize)
{
    static const WCHAR license_pathW[] = {
        '\\','R','e','g','i','s','t','r','y','\\',
        'M','a','c','h','i','n','e','\\',
        'S','o','f','t','w','a','r','e','\\',
        'W','i','n','e','\\','L','i','c','e','n','s','e',
        'I','n','f','o','r','m','a','t','i','o','n',0
    };
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    HANDLE key = NULL;
    uint32_t needed = 0;
    NTSTATUS status;
    unsigned char stack_info[offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) + REG_QUERY_CACHE_DATA_BYTES];
    KEY_VALUE_PARTIAL_INFORMATION *info = (KEY_VALUE_PARTIAL_INFORMATION *)stack_info;

    if (!ValueName || !ValueName->Buffer || !ValueName->Length || !ResultDataSize)
        return STATUS_INVALID_PARAMETER;

    memset(&path, 0, sizeof(path));
    path.Buffer = (WCHAR *)license_pathW;
    path.Length = (USHORT)(ntdll_wcslen(license_pathW) * sizeof(WCHAR));
    path.MaximumLength = path.Length + sizeof(WCHAR);

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.ObjectName = &path;

    status = kernel_registry_open_handle(&key, &oa, 0, NULL);
    if (!NT_SUCCESS(status)) {
        *ResultDataSize = 0;
        return status;
    }

    status = NtQueryValueKey(key, (PUNICODE_STRING)ValueName, KeyValuePartialInformation,
                             stack_info, sizeof(stack_info), (PULONG)&needed);
    if (status == STATUS_BUFFER_TOO_SMALL || status == STATUS_BUFFER_OVERFLOW) {
        info = (KEY_VALUE_PARTIAL_INFORMATION *)myos_alloc(needed ? needed : sizeof(*info));
        if (!info) {
            NtCloseKey(key);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        status = NtQueryValueKey(key, (PUNICODE_STRING)ValueName, KeyValuePartialInformation,
                                 info, needed, (PULONG)&needed);
    }

    if (NT_SUCCESS(status)) {
        if (Type) *Type = info->Type;
        *ResultDataSize = info->DataLength;
        if ((info->DataLength && !Data) || DataSize < info->DataLength)
            status = STATUS_BUFFER_TOO_SMALL;
        else if (info->DataLength)
            memcpy(Data, info->Data, info->DataLength);
    } else {
        *ResultDataSize = 0;
    }

    if ((void *)info != (void *)stack_info) myos_free(info);
    NtCloseKey(key);
    return status;
}

NTSTATUS __stdcall NtSaveKey(HANDLE KeyHandle, HANDLE FileHandle)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;
    int fd;

    if (registry_handle_is_kernel(entry)) {
        myos_reg_fd_req_t req;
        fd = ntdll_get_fd_from_handle(FileHandle);
        if (fd < 0) return STATUS_INVALID_HANDLE;
        req.key_id = entry->kernel_id;
        req.fd = fd;
        return (NTSTATUS)myos_reg_save_fd(&req);
    }
    if (!key) return STATUS_INVALID_HANDLE;
    fd = ntdll_get_fd_from_handle(FileHandle);
    if (fd < 0)
        return STATUS_INVALID_HANDLE;
    return save_tree_to_fd(fd, key);
}

NTSTATUS __stdcall NtRestoreKey(HANDLE KeyHandle, HANDLE FileHandle, ULONG Flags)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(KeyHandle);
    struct reg_key *key = entry ? entry->key : NULL;
    struct reg_key *loaded_root;
    struct reg_key *loaded_key;
    NTSTATUS status;
    char path[512];

    if (registry_handle_is_kernel(entry)) {
        myos_reg_fd_req_t req;
        int fd;
        if (Flags) return STATUS_NOT_IMPLEMENTED;
        fd = ntdll_get_fd_from_handle(FileHandle);
        if (fd < 0) return STATUS_INVALID_HANDLE;
        req.key_id = entry->kernel_id;
        req.fd = fd;
        status = (NTSTATUS)myos_reg_restore_fd(&req);
        if (NT_SUCCESS(status)) {
            reg_query_cache_clear();
            reg_open_cache_clear();
            registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET);
        }
        return status;
    }

    if (!key) return STATUS_INVALID_HANDLE;
    if (Flags) return STATUS_NOT_IMPLEMENTED;
    if (ntdll_get_file_handle_path(FileHandle, path, sizeof(path)) < 0)
        return STATUS_INVALID_HANDLE;

    loaded_root = load_tree_from_path(path, &status);
    if (!loaded_root) return status;
    loaded_key = first_loaded_child(loaded_root);
    if (!loaded_key) {
        free_key(loaded_root);
        return STATUS_UNSUCCESSFUL;
    }

    adopt_key_contents(key, loaded_key);
    free_key(loaded_root);
    reg_query_cache_clear();
    reg_open_cache_clear();
    if (!find_tx_key_by_handle(KeyHandle))
        registry_notify_signal_key(key, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtLoadKey(POBJECT_ATTRIBUTES TargetKey, POBJECT_ATTRIBUTES SourceFile)
{
    if (!TargetKey || !SourceFile) return STATUS_INVALID_PARAMETER;
    return kernel_registry_load_key(TargetKey, SourceFile, NULL);
}

NTSTATUS __stdcall NtLoadKey2(
    POBJECT_ATTRIBUTES TargetKey,
    POBJECT_ATTRIBUTES SourceFile,
    ULONG Flags)
{
    if (Flags) return STATUS_NOT_IMPLEMENTED;
    return NtLoadKey(TargetKey, SourceFile);
}

NTSTATUS __stdcall NtLoadKeyEx(
    POBJECT_ATTRIBUTES TargetKey,
    POBJECT_ATTRIBUTES SourceFile,
    ULONG Flags,
    HANDLE TrustClassKey,
    HANDLE Event,
    ACCESS_MASK DesiredAccess,
    HANDLE *RootHandle,
    PIO_STATUS_BLOCK IoStatusBlock)
{
    NTSTATUS status;

    (void)DesiredAccess;
    if (RootHandle) *RootHandle = NULL;
    if (IoStatusBlock) {
        IoStatusBlock->Status = STATUS_INVALID_PARAMETER;
        IoStatusBlock->Information = 0;
    }

    if ((Flags & 0x10) && !TrustClassKey && !Event) {
        /* REG_APP_HIVE (RegLoadAppKey): a private registry of one program, named by its file.
         * The key lives in the system registry under \Registry\A\<name> and stays there - the file
         * itself is not read or written (so the hive is not carried along with the file, and
         * deleting the file does not empty it).  The first load creates the key, every later one,
         * in any process, opens it.  Visual Studio keeps its configuration in such a hive. */
        static const WCHAR parentW[] = {'\\','R','e','g','i','s','t','r','y','\\','A'};
        ACCESS_MASK access = DesiredAccess ? DesiredAccess : 0xF003F;   /* KEY_ALL_ACCESS */
        HANDLE h = NULL;

        if (!RootHandle || !TargetKey || !TargetKey->ObjectName) {
            status = STATUS_INVALID_PARAMETER;
        } else if ((status = NtOpenKey(&h, access, TargetKey)) != STATUS_SUCCESS) {
            UNICODE_STRING parent;
            OBJECT_ATTRIBUTES pa;
            HANDLE hp = NULL;
            parent.Buffer = (WCHAR *)parentW;
            parent.Length = parent.MaximumLength = sizeof(parentW);
            memset(&pa, 0, sizeof(pa));
            pa.Length = sizeof(pa);
            pa.ObjectName = &parent;
            pa.Attributes = 0x40;                                       /* OBJ_CASE_INSENSITIVE */
            if (NtCreateKey(&hp, access, &pa, 0, NULL, 0, NULL) == STATUS_SUCCESS) NtCloseKey(hp);
            status = NtCreateKey(&h, access, TargetKey, 0, NULL, 0, NULL);
        }
        if (status == STATUS_SUCCESS) *RootHandle = h;
        if (IoStatusBlock) {
            IoStatusBlock->Status = status;
            IoStatusBlock->Information = 0;
        }
        return status;
    } else if (Flags || TrustClassKey || Event) {
        status = STATUS_NOT_IMPLEMENTED;
    } else {
        status = kernel_registry_load_key(TargetKey, SourceFile, RootHandle);
    }

    if (NT_SUCCESS(status) && RootHandle && !*RootHandle) {
        status = kernel_registry_open_handle(RootHandle, TargetKey, 0, NULL);
    }

    if (IoStatusBlock) {
        IoStatusBlock->Status = status;
        IoStatusBlock->Information = 0;
    }
    return status;
}

NTSTATUS __stdcall NtUnloadKey(POBJECT_ATTRIBUTES TargetKey)
{
    reg_handle_entry_t *root_entry = NULL;
    myos_reg_unload_req_t unload_req;
    NTSTATUS status;
    int root_id = 0;

    if (!TargetKey) return STATUS_INVALID_PARAMETER;
    if (TargetKey->RootDirectory) {
        root_entry = find_reg_handle_entry(TargetKey->RootDirectory);
        if (!root_entry) return STATUS_INVALID_HANDLE;
        if (registry_handle_is_kernel(root_entry)) root_id = root_entry->kernel_id;
        else return STATUS_INVALID_HANDLE;
    }

    memset(&unload_req, 0, sizeof(unload_req));
    unload_req.root_id = root_id;
    unload_req.path = TargetKey->ObjectName ? (const uint16_t *)TargetKey->ObjectName->Buffer : NULL;
    unload_req.path_len = TargetKey->ObjectName ? TargetKey->ObjectName->Length : 0;
    status = (NTSTATUS)myos_reg_unload(&unload_req);
    if (NT_SUCCESS(status)) {
        reg_query_cache_clear();
        reg_open_cache_clear();
    }
    return status;
}

NTSTATUS __stdcall NtReplaceKey(
    POBJECT_ATTRIBUTES NewFile,
    HANDLE TargetHandle,
    POBJECT_ATTRIBUTES OldFile)
{
    reg_handle_entry_t *entry = find_reg_handle_entry(TargetHandle);
    struct reg_key *key = entry ? entry->key : NULL;
    struct reg_key *loaded_root;
    struct reg_key *loaded_key;
    NTSTATUS status;
    char new_path[512];
    char old_path[512];

    if (registry_handle_is_kernel(entry)) {
        myos_reg_replace_path_req_t req;
        if (!NewFile) return STATUS_INVALID_PARAMETER;
        if (registry_file_object_to_path(NewFile, new_path, sizeof(new_path)) < 0)
            return STATUS_INVALID_PARAMETER;
        old_path[0] = '\0';
        if (OldFile && registry_file_object_to_path(OldFile, old_path, sizeof(old_path)) < 0)
            return STATUS_INVALID_PARAMETER;
        memset(&req, 0, sizeof(req));
        req.key_id = entry->kernel_id;
        req.new_path = new_path;
        req.old_path = old_path[0] ? old_path : NULL;
        status = (NTSTATUS)myos_reg_replace_path(&req);
        if (NT_SUCCESS(status)) {
            reg_query_cache_clear();
            reg_open_cache_clear();
            registry_notify_signal_kernel_key(entry, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET);
        }
        return status;
    }

    if (!key) return STATUS_INVALID_HANDLE;
    if (!NewFile) return STATUS_INVALID_PARAMETER;

    if (registry_file_object_to_path(NewFile, new_path, sizeof(new_path)) < 0)
        return STATUS_INVALID_PARAMETER;
    if (OldFile) {
        if (registry_file_object_to_path(OldFile, old_path, sizeof(old_path)) < 0)
            return STATUS_INVALID_PARAMETER;
        status = save_tree_to_path(old_path, key);
        if (!NT_SUCCESS(status)) return status;
    }

    loaded_root = load_tree_from_path(new_path, &status);
    if (!loaded_root) return status;
    loaded_key = first_loaded_child(loaded_root);
    if (!loaded_key) {
        free_key(loaded_root);
        return STATUS_UNSUCCESSFUL;
    }

    adopt_key_contents(key, loaded_key);
    free_key(loaded_root);
    reg_query_cache_clear();
    reg_open_cache_clear();
    registry_notify_signal_key(key, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateKeyTransacted(
    HANDLE *KeyHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG TitleIndex,
    PUNICODE_STRING Class,
    ULONG CreateOptions,
    HANDLE TransactionHandle,
    PULONG Disposition)
{
    struct reg_key *key = NULL;
    uintptr_t tx_key = 0;
    ULONG disposition = 0;
    NTSTATUS status;

    (void)DesiredAccess;
    (void)TitleIndex;
    (void)Class;
    (void)CreateOptions;
    if (KeyHandle) *KeyHandle = NULL;
    if (!KeyHandle || !ObjectAttributes || !ObjectAttributes->ObjectName) return STATUS_INVALID_PARAMETER;
    status = registry_tx_resolve_key(TransactionHandle, ObjectAttributes, 1,
                                     &key, &tx_key, &disposition);
    if (!NT_SUCCESS(status)) {
        if (Disposition) *Disposition = 0;
        return status;
    }
    *KeyHandle = get_or_alloc_handle(key, tx_key);
    if (!*KeyHandle) {
        if (Disposition) *Disposition = 0;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (Disposition) *Disposition = disposition;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtOpenKeyTransacted(
    HANDLE *KeyHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    HANDLE TransactionHandle)
{
    struct reg_key *key = NULL;
    uintptr_t tx_key = 0;
    NTSTATUS status;

    (void)DesiredAccess;
    if (KeyHandle) *KeyHandle = NULL;
    if (!KeyHandle || !ObjectAttributes || !ObjectAttributes->ObjectName) return STATUS_INVALID_PARAMETER;
    status = registry_tx_resolve_key(TransactionHandle, ObjectAttributes, 0,
                                     &key, &tx_key, NULL);
    if (!NT_SUCCESS(status)) return status;
    *KeyHandle = get_or_alloc_handle(key, tx_key);
    return *KeyHandle ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS __stdcall NtOpenKeyTransactedEx(
    HANDLE *KeyHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    ULONG OpenOptions,
    HANDLE TransactionHandle)
{
    if (KeyHandle) *KeyHandle = 0;
    (void)OpenOptions;
    return NtOpenKeyTransacted(KeyHandle, DesiredAccess, ObjectAttributes, TransactionHandle);
}

/* for NtQuerySecurityObject / NtSetSecurityObject: is this an open registry key?  (The kernel
 * registry keeps no descriptors; a descriptor set on a key lives with the handle.) */
int ntdll_myos_is_registry_handle(HANDLE h)
{
    return find_reg_handle_entry(h) != NULL;
}

/* the account whose part of the registry a key lies in (\Registry\User\S-1-5-21-a-b-c-d...), as a SID of 28 bytes; 0 = nobody's */
int ntdll_myos_registry_account(HANDLE h, unsigned char sid[28])
{
    static const char begin[] = "Registry\\User\\S-1-5-21-";
    static const unsigned char head[12] = { 1, 5, 0, 0, 0, 0, 0, 5, 21, 0, 0, 0 };
    reg_handle_entry_t *entry = find_reg_handle_entry(h);
    const WCHAR *p;

    if (!entry || !registry_handle_is_kernel(entry) || !NT_SUCCESS(reg_ensure_kernel_path(entry))) return 0;
    p = entry->kernel_path;
    if (*p == '\\') p++;
    for (int i = 0; begin[i]; i++, p++)
        if ((*p | (begin[i] >= 'A' ? 0x20 : 0)) != (begin[i] | (begin[i] >= 'A' ? 0x20 : 0))) return 0;
    memcpy(sid, head, sizeof(head));
    for (int i = 0; i < 4; i++) {
        uint32_t v = 0;
        if (*p < '0' || *p > '9') return 0;
        while (*p >= '0' && *p <= '9') v = v * 10 + (uint32_t)(*p++ - '0');
        memcpy(sid + 12 + 4 * i, &v, 4);
        if (i < 3 && *p++ != '-') return 0;
    }
    return !*p || *p == '\\' || *p == '_';
}
