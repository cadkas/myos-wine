/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * crt_support.c — Minimal CRT functions for win32u_myos.dll
 *
 * Provides memset/memcpy/memmove/memcmp/abs/malloc/free/calloc/realloc
 * and math stubs needed by Wine GDI code compiled with -nostdlib.
 */

#include <stdint.h>
#include "../ntdll_myos/ntdll_myos_arch.h"
#include <stddef.h>
/* thread id from TEB.ClientId.UniqueThread (gs:0x48) without a syscall; 0 if unset */
static inline int myos_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    return (int)v;
}

/* Import myos_print for debug output */
__declspec(dllimport) void myos_print(const char *str);

/* Assert fail handler — prints message and continues (non-fatal for porting) */
void __cdecl myos_assert_fail(const char *expr, const char *file, int line)
{
    myos_print("[win32u_myos] ASSERT FAIL: ");
    myos_print(expr);
    myos_print(" in ");
    myos_print(file);
    myos_print("\n");
}

/* Forward-declare NtAllocateVirtualMemory/NtFreeVirtualMemory from stubs */
typedef long NTSTATUS;
typedef void* HANDLE;
typedef unsigned long ULONG;
typedef unsigned long long SIZE_T_LOCAL;
typedef unsigned long long ULONG_PTR_LOCAL;

extern NTSTATUS NtAllocateVirtualMemory( HANDLE process, void **addr,
    ULONG_PTR_LOCAL zero_bits, SIZE_T_LOCAL *size, ULONG type, ULONG protect );
extern NTSTATUS NtFreeVirtualMemory( HANDLE process, void **addr,
    SIZE_T_LOCAL *size, ULONG type );

#define MEM_COMMIT  0x1000
#define MEM_RESERVE 0x2000
#define MEM_RELEASE 0x8000
#define PAGE_READWRITE 0x04

/* ========================================================================
 * Memory functions
 * ======================================================================== */

/* Every GDI operation of every Wine program goes through these (dibdrv blits and fills, window
 * surface flushes, glyph copies): the old byte loops took 90 % of a GL program's CPU time in a
 * full-screen present (kernel profiler, 2026-11-19).  Implementation: ../myos_fastmem.h. */
#include "../myos_fastmem.h"

void *memset(void *dest, int c, size_t n) { return myos_fast_memset(dest, c, n); }
void *memcpy(void *dest, const void *src, size_t n) { return myos_fast_memmove(dest, src, n); }
void *memmove(void *dest, const void *src, size_t n) { return myos_fast_memmove(dest, src, n); }
int memcmp(const void *a, const void *b, size_t n) { return myos_fast_memcmp(a, b, n); }

/* ========================================================================
 * Heap functions — routed to MyOS malloc
 * ======================================================================== */

/*
 * Multi-arena bump allocator using VirtualAlloc pages.
 * Wine's win32u needs significant heap space for GDI, user, classes, etc.
 */
#if 0
#define ARENA_CHUNK_SIZE (8 * 1024 * 1024)  /* 8 MB per chunk */

typedef struct arena_desc {
    char  *base;
    size_t used;
    size_t size;
    struct arena_desc *next;
} arena_desc_t;

static arena_desc_t *arena_head = NULL;
static arena_desc_t *arena_tail = NULL;
static int arena_count = 0;

static arena_desc_t *arena_alloc_desc(void)
{
    void *addr = NULL;
    SIZE_T_LOCAL sz = 4096;
    NtAllocateVirtualMemory( (HANDLE)-1, &addr, 0, &sz,
                              MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
    return (arena_desc_t *)addr;
}

static arena_desc_t *arena_alloc_new(void)
{
    void *addr = NULL;
    arena_desc_t *arena;
    SIZE_T_LOCAL sz = ARENA_CHUNK_SIZE;
    NtAllocateVirtualMemory( (HANDLE)-1, &addr, 0, &sz,
                              MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE );
    if (!addr) return NULL;
    if (!(arena = arena_alloc_desc())) return NULL;
    arena->base = (char *)addr;
    arena->used = 0;
    arena->size = ARENA_CHUNK_SIZE;
    arena->next = NULL;
    if (arena_tail) arena_tail->next = arena;
    else arena_head = arena;
    arena_tail = arena;
    arena_count++;
    return arena;
}

static void arena_init(void)
{
    if (arena_tail) return;
    arena_alloc_new();
}

void *malloc(size_t size)
{
    arena_init();
    if (!arena_tail) return NULL;

    /* Align to 16 bytes */
    size = (size + 15) & ~(size_t)15;
    /* Store size before the allocation for realloc/free */
    size_t total = size + 16;

    /* Try current arena first, then allocate new one */
    arena_desc_t *arena = arena_tail;
    if (arena->used + total > arena->size) {
        arena = arena_alloc_new();
        if (!arena) return NULL;
    }

    char *p = arena->base + arena->used;
    *(size_t *)p = size;
    arena->used += total;
    return p + 16;
}

void free(void *ptr)
{
    /* Bump allocator — free is a no-op */
    (void)ptr;
}

void *calloc(size_t nmemb, size_t size)
{
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size)
{
    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }

    /* Read old size from header */
    size_t old_size = *(size_t *)((char *)ptr - 16);
    void *newp = malloc(size);
    if (newp) {
        size_t copy = old_size < size ? old_size : size;
        memcpy(newp, ptr, copy);
    }
    return newp;
}

#endif

/*
 * Small reusable heap backed by NtAllocateVirtualMemory chunks.
 * win32u creates and destroys many short-lived GDI/user objects; a bump
 * allocator makes those frees permanent and eventually starves DC/bitmap
 * creation during larger paint bursts.
 */
#define HEAP_CHUNK_SIZE   (8 * 1024 * 1024)
#define HEAP_ALIGN        16
#define HEAP_MIN_SPLIT    32
#define HEAP_BLOCK_MAGIC  0x57334850u  /* W3HP */
#define HEAP_CANARY_VALUE 0xCA11ED9EBADC0DE5ULL  /* heap-overrun redzone marker */
#define HEAP_MAX_CHUNKS   256

typedef struct heap_block {
    size_t size;              /* aligned payload capacity */
    size_t requested;         /* caller-visible size for realloc copies */
    struct heap_block *prev;
    struct heap_block *next;
    struct heap_block *free_prev;
    struct heap_block *free_next;
    unsigned int magic;
    unsigned int is_free;
    size_t reserved;          /* keep the header 16-byte aligned */
} heap_block_t;

typedef struct heap_chunk {
    char *base;
    size_t size;
} heap_chunk_t;

static heap_block_t *heap_blocks;
static heap_block_t *heap_blocks_tail;
static heap_block_t *heap_free_list;
static volatile long heap_lock_value;
static heap_chunk_t heap_chunks[HEAP_MAX_CHUNKS];
static unsigned int heap_chunk_count;
static unsigned int heap_corruption_log_count;

static size_t heap_align_up(size_t value, size_t align)
{
    return (value + align - 1) & ~(align - 1);
}

extern int  myos_thread_self( void );
extern void myos_task_yield( void );
extern int  myos_task_alive( unsigned int pid );
extern int  snprintf( char *, unsigned long long, const char *, ... );

static volatile int heap_lock_owner = -1;   /* myos_thread_self() of holder, -1 = free */
static int          heap_lock_recursion;
static volatile int heap_lock_waiters;      /* threads blocked on heap_lock_event */
static volatile int heap_lock_event = -1;   /* lazily created auto-reset kernel event */
extern int  myos_event_create( int manual_reset, int initial_state );
extern int  myos_event_set( int event_id );
extern int  myos_event_wait( int event_id, int timeout_ms );
extern int  myos_event_close( int event_id );
static int heap_lock_wake_event(void)
{
    int ev = heap_lock_event;
    if (ev >= 0) return ev;
    ev = myos_event_create( 0, 0 );
    if (ev < 0) return -1;
    if (!__sync_bool_compare_and_swap( &heap_lock_event, -1, ev )) {
        myos_event_close( ev );
        ev = heap_lock_event;
    }
    return ev;
}

/* The win32u CRT heap lock must be:
 *  - RECURSIVE: a callback / signal that re-enters malloc/free while this thread
 *    already holds the lock would otherwise spin forever on its own lock
 *    (self-deadlock -> whole-system livelock, the salamand.exe freeze).
 *  - YIELDING: a plain busy-spin burns 100% CPU and starves the lock holder;
 *    yield so a runnable holder can make progress and release.
 * If it ever spins a long time it logs the holder, so a true cross-thread
 * deadlock (holder blocked elsewhere while holding the heap lock) is visible. */
static void heap_lock(void)
{
    int self = myos_fast_tid();
    if (self <= 0) self = myos_thread_self();
    unsigned long spins = 0;

    if (heap_lock_owner == self) {   /* recursive re-entry by the same thread */
        heap_lock_recursion++;
        return;
    }
    while (__sync_lock_test_and_set(&heap_lock_value, 1)) {
        int owner = heap_lock_owner;

        /* If the lock holder has died/exited without releasing it (e.g. a
         * thread crash inside malloc/free, which we have seen via PE-EXIT
         * code=-1), the lock would stay held forever and every heap user would
         * spin forever -> whole-system freeze.  Detect a dead owner and steal
         * the lock so the heap stays usable. */
        if (owner >= 0 && owner != self && !myos_task_alive((unsigned int)owner)) {
            char b[112];
            snprintf( b, sizeof(b),
                      "[win32u_heap] stealing heap lock from dead owner=%d self=%d\n",
                      owner, self );
            myos_print( b );
            heap_lock_owner = self;
            heap_lock_recursion = 0;
            heap_lock_value = 1;   /* keep it held, now owned by us */
            return;
        }

        if (++spins >= 100000UL) {
            static int spin_log;
            if (spin_log++ < 12) {
                char b[112];
                snprintf( b, sizeof(b),
                          "[win32u_heap] long lock spin self=%d owner=%d alive=%d\n",
                          self, owner,
                          owner >= 0 ? myos_task_alive((unsigned int)owner) : -1 );
                myos_print( b );
            }
            spins = 0;
        }
        /* Block instead of yield-spinning: short spin for the common "holder
         * is between two instructions" case, then a bounded wait on the event
         * that heap_unlock() signals when waiters exist. */
        {
            int i, ev, got = 0;
            for (i = 0; i < 64 && !got; i++) {
                if (heap_lock_value == 0 && !__sync_lock_test_and_set( &heap_lock_value, 1 )) got = 1;
                else myos_arch_pause();
            }
            if (got) break;
            ev = heap_lock_wake_event();
            if (ev < 0) { myos_task_yield(); continue; }
            __sync_fetch_and_add( &heap_lock_waiters, 1 );
            if (heap_lock_value == 0 && !__sync_lock_test_and_set( &heap_lock_value, 1 )) {
                __sync_fetch_and_sub( &heap_lock_waiters, 1 );
                break;
            }
            myos_event_wait( ev, 10 );
            __sync_fetch_and_sub( &heap_lock_waiters, 1 );
        }
    }
    heap_lock_owner = self;
    heap_lock_recursion = 0;
}

static void heap_unlock(void)
{
    if (heap_lock_recursion > 0) { heap_lock_recursion--; return; }
    heap_lock_owner = -1;
    __sync_lock_test_and_set( &heap_lock_value, 0 );   /* xchg: full barrier before reading waiters */
    if (heap_lock_waiters > 0 && heap_lock_event >= 0) myos_event_set( heap_lock_event );
}

static int heap_blocks_touch(heap_block_t *left, heap_block_t *right)
{
    return (char *)(left + 1) + left->size == (char *)right;
}

static void heap_note_corruption(const char *where)
{
    if (heap_corruption_log_count++ >= 16) return;
    myos_print("[win32u_myos] heap metadata corruption ignored at ");
    myos_print(where ? where : "?");
    myos_print("\n");
}

static int heap_register_chunk(void *base, size_t size)
{
    if (!base || size <= sizeof(heap_block_t)) return 0;
    if (heap_chunk_count >= HEAP_MAX_CHUNKS) return 0;
    heap_chunks[heap_chunk_count].base = (char *)base;
    heap_chunks[heap_chunk_count].size = size;
    heap_chunk_count++;
    return 1;
}

static int heap_ptr_in_chunk(const void *ptr, size_t size, unsigned int *chunk_idx)
{
    uintptr_t p = (uintptr_t)ptr;
    unsigned int i;
    /* Locality cache: heap walks (find_free, header validation) hit the same
     * chunk repeatedly.  Checking the last match first turns the common case
     * O(1) instead of O(chunks).  Safe as a static: heap ops are serialized by
     * heap_lock. */
    static unsigned int last_hit;

    if (!ptr) return 0;
    if (last_hit < heap_chunk_count) {
        uintptr_t start = (uintptr_t)heap_chunks[last_hit].base;
        uintptr_t end = start + heap_chunks[last_hit].size;
        if (end >= start && p >= start && p <= end && size <= end - p) {
            if (chunk_idx) *chunk_idx = last_hit;
            return 1;
        }
    }
    for (i = 0; i < heap_chunk_count; i++) {
        uintptr_t start = (uintptr_t)heap_chunks[i].base;
        uintptr_t end = start + heap_chunks[i].size;

        if (end < start) continue;
        if (p >= start && p <= end && size <= end - p) {
            if (chunk_idx) *chunk_idx = i;
            last_hit = i;
            return 1;
        }
    }
    return 0;
}

static int heap_block_header_valid(heap_block_t *block)
{
    if (!heap_ptr_in_chunk(block, sizeof(*block), NULL)) return 0;
    if (((uintptr_t)block & (HEAP_ALIGN - 1)) != 0) return 0;
    if (block->magic != HEAP_BLOCK_MAGIC) return 0;
    if (!heap_ptr_in_chunk(block + 1, block->size, NULL)) return 0;
    return 1;
}

static heap_block_t *heap_next_physical(heap_block_t *block)
{
    unsigned int chunk_idx;
    char *next;
    char *end;

    if (!heap_block_header_valid(block)) return NULL;
    if (!heap_ptr_in_chunk(block, sizeof(*block), &chunk_idx)) return NULL;

    next = (char *)(block + 1) + block->size;
    end = heap_chunks[chunk_idx].base + heap_chunks[chunk_idx].size;
    if (next == end) return NULL;
    if (next < heap_chunks[chunk_idx].base || next > end - (ptrdiff_t)sizeof(heap_block_t))
        return NULL;

    block = (heap_block_t *)next;
    return heap_block_header_valid(block) ? block : NULL;
}

static __attribute__((unused)) heap_block_t *heap_prev_physical(heap_block_t *block)
{
    unsigned int chunk_idx;
    heap_block_t *scan;

    if (!heap_block_header_valid(block)) return NULL;
    if (!heap_ptr_in_chunk(block, sizeof(*block), &chunk_idx)) return NULL;

    scan = (heap_block_t *)heap_chunks[chunk_idx].base;
    while (heap_block_header_valid(scan)) {
        heap_block_t *next = heap_next_physical(scan);

        if (next == block) return scan;
        if (!next || next <= scan) break;
        scan = next;
    }
    return NULL;
}

static void heap_free_list_insert(heap_block_t *block)
{
    if (!heap_block_header_valid(block)) {
        heap_note_corruption("free_list_insert");
        return;
    }
    block->is_free = 1;
    block->free_prev = NULL;
    block->free_next = heap_block_header_valid(heap_free_list) ? heap_free_list : NULL;
    if (heap_free_list && !block->free_next)
        heap_note_corruption("free_list_head");
    if (block->free_next) block->free_next->free_prev = block;
    heap_free_list = block;
}

static void heap_free_list_remove(heap_block_t *block)
{
    heap_block_t *prev;
    heap_block_t *next;

    if (!heap_block_header_valid(block)) {
        heap_note_corruption("free_list_remove");
        return;
    }

    prev = heap_block_header_valid(block->free_prev) ? block->free_prev : NULL;
    next = heap_block_header_valid(block->free_next) ? block->free_next : NULL;

    if (block->free_prev && !prev) heap_note_corruption("free_prev");
    if (block->free_next && !next) heap_note_corruption("free_next");

    if (prev && prev->free_next == block) prev->free_next = next;
    else if (heap_free_list == block) heap_free_list = next;
    else if (heap_free_list && !heap_block_header_valid(heap_free_list)) heap_free_list = NULL;

    if (next && next->free_prev == block) next->free_prev = prev;
    block->free_prev = NULL;
    block->free_next = NULL;
    block->is_free = 0;
}

static heap_block_t *heap_find_free(size_t size)
{
    heap_block_t *block;
    heap_block_t *prev = NULL;
    unsigned int i;
    unsigned int guard = 0;

    /* The free list holds every free block; first-fit over it is O(free blocks).
     * A full PHYSICAL walk of the heap used to run as a "fallback" whenever the
     * free list yielded no fit — but during Salamander's allocation-heavy plugin
     * load the free list is usually empty (allocations dominate frees), so that
     * walk ran on EVERY malloc over the whole, still-growing heap: O(total
     * blocks) per malloc = O(n^2) over the run.  That is exactly where tid 7 was
     * caught spinning (heap_next_physical / heap_block_header_valid / ptr_in_chunk
     * dominated the CPU samples) until the UI froze.  A free-list miss now simply
     * grows the heap via heap_add_chunk (O(1) amortized); the physical walk is
     * gone.  (If free() ever fails to return a block to the free list that is a
     * separate leak, not a hang.) */
    (void)i;
    for (block = heap_free_list; block; prev = block, block = block->free_next) {
        if (guard++ >= 65536) break;                /* cycle in free list */
        if (!heap_block_header_valid(block)) break;  /* corrupt free node */
        if (block->is_free == 1 && block->size >= size)
            return block;
    }
    /* A clean NULL end just means "no block big enough" (benign). Only a
     * non-NULL node with a bad header, or a cycle, is real corruption — dump
     * the bad node and its overwritten bytes to identify the overwrite. */
    if (block || guard >= 65536) {
        static int n;
        if (n++ < 8) {
            int inck = block && heap_ptr_in_chunk(block, sizeof(*block), NULL);
            char buf[224];
            snprintf( buf, sizeof(buf),
                      "[heap-corrupt] find_free bad=%p in_chunk=%d magic=0x%x is_free=%d "
                      "size=0x%lx next=%p prev=%p prev_alloc_ra=0x%lx guard=%u\n",
                      (void *)block, inck,
                      inck ? block->magic : 0u,
                      inck ? block->is_free : -1,
                      inck ? (unsigned long)block->size : 0,
                      inck ? (void *)block->free_next : (void *)0,
                      (void *)prev,
                      prev ? (unsigned long)prev->reserved : 0,
                      guard );
            myos_print( buf );
        }
    }
    return NULL;
}

static heap_block_t *heap_add_chunk(size_t min_payload)
{
    void *addr = NULL;
    heap_block_t *block;
    SIZE_T_LOCAL sz;
    size_t needed = heap_align_up(sizeof(heap_block_t) + min_payload, 4096);

    sz = needed > HEAP_CHUNK_SIZE ? (SIZE_T_LOCAL)needed : (SIZE_T_LOCAL)HEAP_CHUNK_SIZE;
    if (NtAllocateVirtualMemory((HANDLE)-1, &addr, 0, &sz,
                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) < 0 || !addr)
        return NULL;
    if (sz <= sizeof(heap_block_t)) return NULL;
    if (!heap_register_chunk(addr, (size_t)sz)) {
        NtFreeVirtualMemory((HANDLE)-1, &addr, &sz, MEM_RELEASE);
        return NULL;
    }

    block = (heap_block_t *)addr;
    block->size = (size_t)sz - sizeof(heap_block_t);
    block->requested = 0;
    block->prev = heap_blocks_tail;
    block->next = NULL;
    block->free_prev = NULL;
    block->free_next = NULL;
    block->magic = HEAP_BLOCK_MAGIC;
    block->is_free = 0;
    block->reserved = 0;

    if (heap_block_header_valid(heap_blocks_tail)) heap_blocks_tail->next = block;
    else heap_blocks = block;
    heap_blocks_tail = block;

    heap_free_list_insert(block);
    return block;
}

static void heap_split_block(heap_block_t *block, size_t size)
{
    heap_block_t *split;
    size_t remain;

    if (block->size < size + sizeof(heap_block_t) + HEAP_MIN_SPLIT) return;

    remain = block->size - size - sizeof(heap_block_t);
    split = (heap_block_t *)((char *)(block + 1) + size);
    split->size = remain;
    split->requested = 0;
    split->prev = block;
    split->next = block->next;
    split->free_prev = NULL;
    split->free_next = NULL;
    split->magic = HEAP_BLOCK_MAGIC;
    split->is_free = 0;
    split->reserved = 0;

    split->next = heap_next_physical(split);
    if (split->next) split->next->prev = split;
    else heap_blocks_tail = split;
    block->next = split;
    block->size = size;

    heap_free_list_insert(split);
}

static heap_block_t *heap_coalesce_next(heap_block_t *block)
{
    heap_block_t *next = heap_next_physical(block);

    if (!next || next->is_free != 1 || !heap_blocks_touch(block, next))
        return block;

    heap_free_list_remove(next);
    block->size += sizeof(heap_block_t) + next->size;
    block->next = heap_next_physical(block);
    if (block->next) block->next->prev = block;
    else heap_blocks_tail = block;
    next->magic = 0;
    next->is_free = 0;
    next->prev = NULL;
    next->next = NULL;
    return block;
}

/* Place the redzone canary just past the caller-visible bytes.  MUST be
 * re-called after any change to block->requested (malloc AND the in-place
 * realloc paths) — otherwise free()'s canary check reads stale data and
 * reports a bogus "[heap-overrun]".  Guard mirrors free()'s room check so the
 * write and the check agree on whether a canary exists for this block. */
static void heap_write_canary(heap_block_t *block)
{
    if (block->size >= block->requested + 8)
        *(unsigned long long *)((char *)(block + 1) + block->requested) =
            HEAP_CANARY_VALUE;
}

/* Small blocks go round and round (lists of parents, regions, DCs, texts - some thousand a second while a program paints): a freed one waits for
 * the next request of its size, without being joined with its neighbours and cut out again.  is_free is 2 for them, so nobody joins them either. */
#define QUICK_LARGEST 2048
#define QUICK_MOST    64
static heap_block_t *quick_blocks[QUICK_LARGEST / HEAP_ALIGN + 1];
static unsigned char quick_count[QUICK_LARGEST / HEAP_ALIGN + 1];

static heap_block_t *quick_take(size_t size)
{
    heap_block_t *block;

    if (size > QUICK_LARGEST || !(block = quick_blocks[size / HEAP_ALIGN])) return NULL;
    if (block->magic != HEAP_BLOCK_MAGIC || block->is_free != 2 || block->size != size)     /* somebody has written over it */
    {
        heap_note_corruption("quick");
        quick_blocks[size / HEAP_ALIGN] = NULL;
        quick_count[size / HEAP_ALIGN] = 0;
        return NULL;
    }
    quick_blocks[size / HEAP_ALIGN] = block->free_next;
    quick_count[size / HEAP_ALIGN]--;
    block->free_next = NULL;
    block->is_free = 0;
    return block;
}

static int quick_keep(heap_block_t *block)
{
    const size_t i = block->size / HEAP_ALIGN;

    if (block->size > QUICK_LARGEST || quick_count[i] >= QUICK_MOST) return 0;
    block->is_free = 2;
    block->free_prev = NULL;
    block->free_next = quick_blocks[i];
    quick_blocks[i] = block;
    quick_count[i]++;
    return 1;
}

static void *heap_malloc_locked(size_t requested)
{
    heap_block_t *block;
    size_t size;

    if (!requested) requested = 1;
    if (requested > ((size_t)-1) - (HEAP_ALIGN - 1) - 8) return NULL;
    size = heap_align_up(requested + 8, HEAP_ALIGN);   /* +8 redzone canary */

    if ((block = quick_take(size))) {
        block->requested = requested;
        heap_write_canary(block);
        return block + 1;
    }
    if (!(block = heap_find_free(size))) {
        if (!heap_add_chunk(size)) return NULL;
        if (!(block = heap_find_free(size))) return NULL;
    }

    heap_free_list_remove(block);
    block->requested = requested;
    heap_split_block(block, size);
    /* Redzone canary right after the caller-visible bytes: an overrun that
     * corrupts heap metadata (the recurring win32u heap corruption) trashes
     * this first; free() checks it and logs the allocating caller. */
    heap_write_canary(block);
    return block + 1;
}

/* Identify a runaway loop that hammers the heap: every N calls log the caller
 * of malloc/free.  Under a heap-churn livelock one (or a few) call sites
 * dominate, which points straight at the offending win32u loop. */
static void heap_caller_sample(void *ra)
{
    static unsigned long n;
    static int logged;
    if (++n >= 1000000UL) {
        n = 0;
        if (logged++ < 60) {
            char b[80];
            snprintf( b, sizeof(b), "[heap-caller] ra=%p\n", ra );
            myos_print( b );
        }
    }
}

void *malloc(size_t size)
{
    void *ptr;
    void *ra = __builtin_return_address(0);

    heap_lock();
    ptr = heap_malloc_locked(size);
    if (ptr) (((heap_block_t *)ptr) - 1)->reserved = (size_t)ra;
    heap_unlock();
    return ptr;
}

void free(void *ptr)
{
    heap_block_t *block;

    if (!ptr) return;

    heap_lock();
    block = ((heap_block_t *)ptr) - 1;
    if (!heap_block_header_valid(block) || block->is_free) {
        heap_note_corruption("free");
        heap_unlock();
        return;
    }

    /* Redzone check: if the canary just past the caller-visible bytes is
     * trashed, this allocation was overrun -> log who allocated it. */
    if (block->size >= block->requested + 8 &&
        *(unsigned long long *)((char *)ptr + block->requested) != HEAP_CANARY_VALUE) {
        static int overrun_log;
        if (overrun_log++ < 40) {
            char buf[128];
            snprintf( buf, sizeof(buf),
                      "[heap-overrun] req=%lu size=%lu alloc_ra=0x%lx (canary trashed)\n",
                      (unsigned long)block->requested, (unsigned long)block->size,
                      (unsigned long)block->reserved );
            myos_print( buf );
        }
    }

    block->requested = 0;
    if (quick_keep(block)) {
        heap_unlock();
        return;
    }
    heap_free_list_insert(block);
    block = heap_coalesce_next(block);
    {
        /* Backward-coalesce with the physically-previous block.  block->prev IS
         * the physical predecessor within the chunk (maintained by split/coalesce),
         * so this is O(1) — the old heap_prev_physical() rescanned the whole chunk
         * from its base on EVERY free, which is O(n) per free / O(n^2) over an
         * allocation-heavy run and made the win32u heap (hence Salamander's main
         * thread) crawl to a standstill.  The heap_blocks_touch() guard rejects the
         * cross-chunk first-block case where prev points at another chunk's tail. */
        heap_block_t *prev = block->prev;
        if (prev && heap_block_header_valid(prev) && prev->is_free == 1 &&
            heap_blocks_touch(prev, block))
            heap_coalesce_next(prev);
    }
    heap_unlock();
}

/* Memory that was never used is zeros already and has no frame yet: a table of 3 MB that is cleared without looking is 3 MB
 * of main memory in every Windows program.  Only pages with something in them are written. */
static void heap_zero(void *ptr, size_t n)
{
    char *p = ptr, *end = p + n;

    if (n < 16384) { memset(p, 0, n); return; }
    while (p < end) {
        char *stop = (char *)(((uintptr_t)p + 4096) & ~(uintptr_t)4095);
        if (stop > end) stop = end;
        while (p < stop && ((uintptr_t)p & 7)) if (*p++) { p--; break; }
        while (p + 8 <= stop && !*(const unsigned long long *)p) p += 8;
        if (p < stop) memset(p, 0, stop - p);
        p = stop;
    }
}

void *calloc(size_t nmemb, size_t size)
{
    size_t total;
    void *p;

    if (nmemb && size > ((size_t)-1) / nmemb) return NULL;
    total = nmemb * size;
    p = malloc(total);
    if (p) heap_zero(p, total);
    return p;
}

void *realloc(void *ptr, size_t size)
{
    heap_block_t *block;
    size_t aligned;
    size_t old_size;
    void *newp;

    if (!ptr) return malloc(size);
    if (size == 0) { free(ptr); return NULL; }
    if (size > ((size_t)-1) - (HEAP_ALIGN - 1) - 8) return NULL;
    aligned = heap_align_up(size + 8, HEAP_ALIGN);   /* +8 redzone canary, like malloc */

    heap_lock();
    block = ((heap_block_t *)ptr) - 1;
    if (!heap_block_header_valid(block) || block->is_free) {
        heap_note_corruption("realloc");
        heap_unlock();
        return NULL;
    }

    old_size = block->requested ? block->requested : block->size;
    if (aligned <= block->size) {
        block->requested = size;
        heap_split_block(block, aligned);
        heap_write_canary(block);   /* re-establish canary at new end */
        {
            heap_block_t *next = heap_next_physical(block);
            if (next && next->is_free == 1) heap_coalesce_next(next);
        }
        heap_unlock();
        return ptr;
    }

    {
        heap_block_t *next = heap_next_physical(block);
        if (next && next->is_free == 1 &&
            heap_blocks_touch(block, next) &&
            block->size + sizeof(heap_block_t) + next->size >= aligned) {
        heap_coalesce_next(block);
        block->requested = size;
        heap_split_block(block, aligned);
        heap_write_canary(block);   /* re-establish canary at new end */
        heap_unlock();
        return ptr;
        }
    }
    heap_unlock();

    newp = malloc(size);
    if (newp) {
        size_t copy = old_size < size ? old_size : size;
        memcpy(newp, ptr, copy);
        free(ptr);
    }
    return newp;
}

char *strdup(const char *src)
{
    size_t len = 0;
    char *copy;

    if (!src) return NULL;
    while (src[len]) len++;
    if (!(copy = malloc(len + 1))) return NULL;
    memcpy(copy, src, len + 1);
    return copy;
}

/* ========================================================================
 * Integer math
 * ======================================================================== */

int abs(int x)
{
    return x < 0 ? -x : x;
}

long labs(long x)
{
    return x < 0 ? -x : x;
}

/* ========================================================================
 * Floating-point math — GCC builtins
 * ======================================================================== */

/*
 * Math functions — implemented using x86 SSE/FPU intrinsics.
 * Cannot use __builtin_* because with -ffreestanding they
 * compile to calls to the same function → infinite loop.
 */

#if defined(__x86_64__)
double floor(double x) {
    double r;
    unsigned short cw_old, cw_new;
    __asm__ __volatile__ ("fnstcw %0" : "=m"(cw_old));
    cw_new = (cw_old & 0xF3FF) | 0x0400;  /* round toward -inf */
    __asm__ __volatile__ (
        "fldcw  %1\n\t"
        "fldl   %2\n\t"
        "frndint\n\t"
        "fstpl  %0\n\t"
        : "=m"(r) : "m"(cw_new), "m"(x)
    );
    __asm__ __volatile__ ("fldcw %0" : : "m"(cw_old));
    return r;
}
double ceil(double x) {
    double r;
    unsigned short cw_old, cw_new;
    __asm__ __volatile__ ("fnstcw %0" : "=m"(cw_old));
    cw_new = (cw_old & 0xF3FF) | 0x0800;  /* round toward +inf */
    __asm__ __volatile__ (
        "fldcw  %1\n\t"
        "fldl   %2\n\t"
        "frndint\n\t"
        "fstpl  %0\n\t"
        : "=m"(r) : "m"(cw_new), "m"(x)
    );
    __asm__ __volatile__ ("fldcw %0" : : "m"(cw_old));
    return r;
}
double sqrt(double x) {
    double r;
    __asm__ ("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}
double fabs(double x)    { return x < 0 ? -x : x; }
double fmod(double x, double y) {
    if (y == 0.0) return 0.0;
    return x - (double)(long long)(x / y) * y;
}
double round(double x) {
    if (x >= 0.0) return floor(x + 0.5);
    return ceil(x - 0.5);
}
double trunc(double x) {
    return (double)(long long)x;
}
double copysign(double x, double y) {
    union { double d; unsigned long long u; } ux = {x}, uy = {y};
    ux.u = (ux.u & 0x7FFFFFFFFFFFFFFFULL) | (uy.u & 0x8000000000000000ULL);
    return ux.d;
}
double hypot(double x, double y) { return sqrt(x*x + y*y); }

/* Trig/transcendental via x87 FPU */
double sin(double x) {
    double r;
    __asm__ ("fldl %1; fsin; fstpl %0" : "=m"(r) : "m"(x));
    return r;
}
double cos(double x) {
    double r;
    __asm__ ("fldl %1; fcos; fstpl %0" : "=m"(r) : "m"(x));
    return r;
}
double tan(double x) {
    double r;
    __asm__ ("fldl %1; fptan; fstp %%st(0); fstpl %0" : "=m"(r) : "m"(x));
    return r;
}
double atan2(double y, double x) {
    double r;
    __asm__ ("fldl %1; fldl %2; fpatan; fstpl %0" : "=m"(r) : "m"(y), "m"(x));
    return r;
}
double log(double x) {
    double r;
    __asm__ ("fld1; fldl %1; fyl2x; fldln2; fmulp; fstpl %0" : "=m"(r) : "m"(x));
    return r;
}
double exp(double x) {
    double r;
    /* exp(x) = 2^(x*log2(e)): fldl2e, fmul, split int/frac, f2xm1+1, fscale */
    __asm__ (
        "fldl %1\n\t"
        "fldl2e\n\t"
        "fmulp\n\t"
        "fld %%st(0)\n\t"
        "frndint\n\t"
        "fxch %%st(1)\n\t"
        "fsub %%st(1), %%st(0)\n\t"
        "f2xm1\n\t"
        "fld1\n\t"
        "faddp\n\t"
        "fscale\n\t"
        "fstp %%st(1)\n\t"
        "fstpl %0"
        : "=m"(r) : "m"(x)
    );
    return r;
}
double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    if (x == 0.0) return 0.0;
    return exp(y * log(x));
}

float sqrtf(float x) {
    float r;
    __asm__ ("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}
#else /* __aarch64__: portable C implementations (userland/portmath.h) */
#include "../../userland/portmath.h"
double floor(double x)    { return pm_floor(x); }
double ceil(double x)     { return -pm_floor(-x); }
double sqrt(double x)     { return pm_sqrt(x); }
double fabs(double x)     { return pm_fabs(x); }
double fmod(double x, double y) { return pm_fmod(x, y); }
double round(double x)    { return x >= 0.0 ? pm_floor(x + 0.5) : -pm_floor(-x + 0.5); }
double trunc(double x)    { return (double)(long long)x; }
double copysign(double x, double y) {
    union { double d; unsigned long long u; } ux = {x}, uy = {y};
    ux.u = (ux.u & 0x7FFFFFFFFFFFFFFFULL) | (uy.u & 0x8000000000000000ULL);
    return ux.d;
}
double hypot(double x, double y) { return pm_sqrt(x*x + y*y); }
double sin(double x)      { return pm_sin(x); }
double cos(double x)      { return pm_cos(x); }
double tan(double x)      { return pm_tan(x); }
double atan2(double y, double x) { return pm_atan2(y, x); }
double log(double x)      { return pm_log(x); }
double exp(double x)      { return pm_exp(x); }
double pow(double x, double y) {
    if (y == 0.0) return 1.0;
    if (x == 0.0) return 0.0;
    if (x < 0.0 && y == (double)(long long)y) {
        double r = pm_exp(y * pm_log(-x));
        return (((long long)y) & 1) ? -r : r;
    }
    return pm_exp(y * pm_log(x));
}
float sqrtf(float x)      { return pm_sqrtf(x); }
#endif
float floorf(float x) {
    return (float)floor((double)x);
}
float ceilf(float x) {
    return (float)ceil((double)x);
}
float fabsf(float x) { return x < 0.0f ? -x : x; }
