/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_file.c — File I/O: Nt* file functions → MyOS syscalls
 *
 * Maps NT file operations to MyOS filesystem API:
 *   NtCreateFile    → myos_fopen / myos_fcreate
 *   NtReadFile      → myos_fread
 *   NtWriteFile     → myos_fwrite
 *   NtClose         → myos_fclose / myos_handle_close
 *   NtDeleteFile    → myos_delete
 *   NtQueryInformationFile → myos_fseek64 / myos_fsize64 (64-bit positions)
 *   NtQueryDirectoryFile   → myos_list_dir
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_arch.h"
extern volatile LONG ntdll_evstat_created, ntdll_evstat_closed, ntdll_evstat_close_fail;
#include "ntdll_myos_job.h"
#include "ntdll_myos_debug.h"
#include "ntdll_myos_transaction.h"
#include "ntdll_myos_win32srv.h"
#include "ntdll_myos_gfxsrv.h"
#include "dll_debug.h"
extern const char *myos_dbgenv(const char *key);   /* environment, else C:\\MYOS\\DEBUG.ENV */
extern int ntdll_fast_tid(void);   /* TEB based thread id, ntdll_myos_thread.c */

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
#ifndef MYOS_IPC_HDR_TRACE
#define MYOS_IPC_HDR_TRACE 0
#endif

/* Ring log of the most recent named-pipe read completions of this process
 * (handle, bytes, first 48 bytes).  Dumped by the exception path on a
 * second-chance crash so an IPC stream problem can be seen without any
 * printing in the hot path. */
#define NPIPE_RLOG_DATA 4096
typedef struct { uint32_t seq; uint32_t tid; uintptr_t h; int n; int len; uint8_t data[NPIPE_RLOG_DATA]; } npipe_rlog_t;
#define NPIPE_RLOG_N 64
static npipe_rlog_t npipe_rlog[NPIPE_RLOG_N];
static volatile uint32_t npipe_rlog_seq;
extern int myos_thread_self(void);
static void npipe_rlog_add(uintptr_t h, int n, int len, const void *buf)
{
    uint32_t s = __sync_fetch_and_add(&npipe_rlog_seq, 1);
    npipe_rlog_t *e = &npipe_rlog[s % NPIPE_RLOG_N];
    e->seq = s; e->tid = (uint32_t)ntdll_fast_tid(); e->h = h; e->n = n; e->len = len;
    if (buf && n > 0) memcpy(e->data, buf, (size_t)(n < NPIPE_RLOG_DATA ? n : NPIPE_RLOG_DATA));
}
void ntdll_npipe_dump_rlog(void)
{
    extern void myos_print(const char *s);
    uint32_t total = npipe_rlog_seq;
    /* only the last 32 reads with one hex line each: the whole ring (hundreds of KB of [RD]
     * lines) overran the kernel log on the Surface and the exception report before it was lost */
    uint32_t first = total > 32 ? total - 32 : 0;
    char line[260];
    snprintf(line, sizeof(line), "[NPIPE-RLOG] pid=%d reads=%u (showing %u..%u)\n", myos_get_pid(), total, first, total);
    myos_print(line);
    for (uint32_t s = first; s < total; s++) {
        npipe_rlog_t *e = &npipe_rlog[s % NPIPE_RLOG_N];
        if (e->seq != s) continue;
        snprintf(line, sizeof(line), "[NPIPE-RLOG] %u tid=%u h=%lx n=%d len=%d\n",
                 e->seq, e->tid, (unsigned long)e->h, e->n, e->len);
        myos_print(line);
        {
            static const char hx[] = "0123456789abcdef";
            int lim = e->n < NPIPE_RLOG_DATA ? e->n : NPIPE_RLOG_DATA;
            if (lim > 64) lim = 64;
            for (int off = 0; off < lim; off += 64) {
                char hl[160]; int p = 0;
                hl[p++] = '['; hl[p++] = 'R'; hl[p++] = 'D'; hl[p++] = ']';
                for (int k = off; k < off + 64 && k < lim; k++) {
                    hl[p++] = hx[e->data[k] >> 4]; hl[p++] = hx[e->data[k] & 15];
                }
                hl[p++] = '\n'; hl[p] = 0;
                myos_print(hl);
            }
        }
    }
}
extern NTSTATUS __cdecl DbgPrint(const char *fmt, ...);

#ifndef MYOS_WINE_HOTPATH_DEBUG
#define MYOS_WINE_HOTPATH_DEBUG 0
#endif

#ifndef MYOS_WINE_FILEPATH_DEBUG
#define MYOS_WINE_FILEPATH_DEBUG MYOS_WINE_HOTPATH_DEBUG
#endif

static void myos_wine_filepath_debug_print(const char *str)
{
    if (MYOS_WINE_FILEPATH_DEBUG) myos_wine_debug_print(str);
}

static int file_debug_ascii_tolower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

static int file_debug_icontains(const char *str, const char *needle)
{
    size_t needle_len;

    if (!str || !needle) return 0;
    needle_len = strlen(needle);
    if (!needle_len) return 1;

    for (; *str; str++)
    {
        size_t i;

        for (i = 0; i < needle_len; i++)
        {
            if (!str[i]) return 0;
            if (file_debug_ascii_tolower((unsigned char)str[i]) !=
                file_debug_ascii_tolower((unsigned char)needle[i]))
                break;
        }
        if (i == needle_len) return 1;
    }
    return 0;
}

static int file_debug_salmon_path(const char *path)
{
    return file_debug_icontains(path, "salmon");
}

#ifndef STATUS_FILE_LOCK_CONFLICT
#define STATUS_FILE_LOCK_CONFLICT ((NTSTATUS)0xC0000054L)
#endif
#ifndef STATUS_LOCK_NOT_GRANTED
#define STATUS_LOCK_NOT_GRANTED   ((NTSTATUS)0xC0000055L)
#endif
#ifndef STATUS_RANGE_NOT_LOCKED
#define STATUS_RANGE_NOT_LOCKED   ((NTSTATUS)0xC000007EL)
#endif

/* --------------------------------------------------------------------------
 * Console handle support (from ntdll_myos_console.c)
 * -------------------------------------------------------------------------- */
extern int console_is_handle(HANDLE h);
extern int console_is_input(HANDLE h);
extern int console_is_output(HANDLE h);
extern int console_is_std_pipe(HANDLE h);   /* redirected stdout/stderr: a pipe, not the console */
extern NTSTATUS console_std_pipe_query(HANDLE h, PIO_STATUS_BLOCK io, PVOID info, ULONG len, ULONG cls);
extern NTSTATUS console_read(HANDLE h, PVOID Buffer, ULONG Length, PIO_STATUS_BLOCK IoStatusBlock);
extern NTSTATUS console_write(HANDLE h, const void *Buffer, ULONG Length, PIO_STATUS_BLOCK IoStatusBlock);
extern int ntdll_win32srv_handle_release(HANDLE handle);
extern int ntdll_keyed_event_handle_in_range(HANDLE handle);
extern NTSTATUS ntdll_keyed_event_close_handle(HANDLE handle);
extern NTSTATUS ntdll_myos_apc_reserve_close_handle(HANDLE handle);
extern int ntdll_iocp_handle_in_range(HANDLE handle);
extern NTSTATUS ntdll_iocp_close_handle(HANDLE handle);
extern int ntdll_lpc_handle_in_range(HANDLE handle);
extern NTSTATUS ntdll_lpc_close_handle(HANDLE handle);
extern int ntdll_wait_packet_handle_in_range(HANDLE handle);
extern NTSTATUS ntdll_wait_packet_close_handle(HANDLE handle);
extern int ntdll_timer_is_handle(HANDLE handle);
extern NTSTATUS ntdll_timer_close_handle(HANDLE handle);
extern int ntdll_registry_handle_in_range(HANDLE handle);
extern NTSTATUS ntdll_registry_close_handle(HANDLE handle);
extern int ntdll_sync_close_named_handle(HANDLE handle);
extern void ntdll_myos_forget_handle_security(HANDLE handle);

/* NT value = the old number << 2 (A4 step 2, ntdll_myos_handles.h) */
#define CONSOLE_HANDLE_INPUT   (0xFFF0 << 2)
#define CONSOLE_HANDLE_OUTPUT  (0xFFF1 << 2)
#define CONSOLE_HANDLE_ERROR   (0xFFF2 << 2)
#define MYOS_NT_PIPE_DEVICE_HANDLE (0xFFF3 << 2)
#define CONSOLE_HANDLE_REF     MYOS_NTH_CONSOLE_REF
#define MYOS_NT_FILE_HANDLE_BASE    0x10000  /* + (fd << 2); kernel handle-table values are below it */
#define MYOS_NT_FILE_HANDLE_LIMIT   (0x10000 + (0xB000 << 2) - 1)
#define MYOS_DIR_HANDLE_INITIAL_SLOTS   64
#define MYOS_DIR_HANDLE_MAX_SLOTS       0x1000
#define MYOS_FILE_TRACK_INITIAL_SLOTS   1024
#define MYOS_FILE_TRACK_MAX_SLOTS       0xB000      /* every file descriptor number that has a handle value */
#define MYOS_NPIPE_TRACK_MAX_SLOTS      0x10000
/* Kernel handle ids are < MAX_HANDLES_PER_TASK (1024); sizing the table for
 * all of them up front means it never has to grow while other threads use it. */
#define MYOS_NPIPE_TRACK_INITIAL_SLOTS  1024

#define FILE_SUPERSEDED   0
#define FILE_OPENED       1
#define FILE_CREATED      2
#define FILE_OVERWRITTEN  3

/* ---- path metadata: one kernel walk, kept while nothing on any volume changed ----------------
 * A file open asked the kernel up to six times about the same path (attributes, size, link check,
 * then file index, link count and times for the information classes), each a walk from the root
 * under the volume lock: about a third of Firefox's start on the Surface (2026-12-02 profile).
 * myos_path_stat answers all of it at once, and the answer is kept in a small table while the
 * kernel's file-system change counter (KUSER +0xF20, moved by every block-cache write, mount,
 * unmount and format) stands still - any change anywhere drops all of it.  Negative answers ("not
 * there") are kept the same way: DLL searches probe the same missing names again and again.  An
 * older kernel without the counter reads 0: nothing is kept. */
#define MSC_ENTRIES 512
#define MSC_PATH    260
typedef struct {
    unsigned int gen, hash, stamp;
    int rc;
    char path[MSC_PATH];
    myos_path_stat_t st;
} msc_entry_t;
static msc_entry_t msc_table[MSC_ENTRIES];
static volatile LONG msc_lock;
static volatile unsigned int msc_hits, msc_misses;

static unsigned int msc_hash(const char *p, size_t *len)
{
    unsigned int h = 2166136261u;
    size_t n = 0;
    for (; p[n]; n++) h = (h ^ (unsigned char)p[n]) * 16777619u;
    *len = n;
    return h;
}

/* Network drives (2026-12-19).  The change counter only sees what THIS machine changes; on a share
 * other machines change files too, so an answer about a path on a network drive is trusted for
 * two seconds only.  Which letters are network drives is asked once a second. */
static unsigned int msc_now(void) { return *(volatile unsigned int *)(uintptr_t)0x7FFE0008u; }   /* interrupt time, 100 ns */
static int msc_letter_is_net(char letter)
{
    static volatile unsigned char kind[26];              /* 1 = no network drive, 2 = network drive, 0 = not asked */
    static volatile unsigned int kind_at[26];
    int i = (letter >= 'a' && letter <= 'z') ? letter - 'a' : letter - 'A';
    unsigned int now = msc_now();
    myos_volume_info_t vi;

    if (i < 0 || i >= 26) return 0;
    if (!kind[i] || now - kind_at[i] > 10000000u) {
        kind[i] = (myos_volume_info((char)('A' + i), &vi) == 0 && (vi.flags & 16 /* MYOS_VOL_NETWORK */)) ? 2 : 1;
        kind_at[i] = now;
    }
    return kind[i] == 2;
}

/* \\server\share\rest -> X:\rest when that share is connected as a network drive (the list is asked
 * once a second).  Everything behind this works on drive letters: volume information, the path
 * table, current directories. */
void ntdll_myos_unc_map(char *path, int cap)
{
    static struct { char letter; char unc[200]; } drv[8];
    static volatile int ndrv;
    static volatile unsigned int at;
    static volatile LONG lock;
    unsigned int now = msc_now();
    int plen, i;

    if (!path || path[0] != '\\' || path[1] != '\\' || !path[2]) return;
    while (__sync_lock_test_and_set(&lock, 1)) myos_task_yield();
    if (!at || now - at > 10000000u) {
        static myos_netuse_t rq;
        int n = 0;
        memset(&rq, 0, sizeof(rq));
        rq.size = sizeof(rq);
        for (rq.index = 0; n < 8 && myos_netuse(0 /* list */, &rq, 0, 0) == 0; rq.index++) {
            size_t l = strlen(rq.server);
            if (l >= sizeof(drv[0].unc)) continue;
            drv[n].letter = rq.letter;
            memcpy(drv[n].unc, rq.server, l + 1);
            n++;
        }
        ndrv = n;
        at = now ? now : 1;
    }
    plen = (int)strlen(path);
    for (i = 0; i < ndrv; i++) {
        int ul = (int)strlen(drv[i].unc), k, same = 1;
        if (plen < ul || (path[ul] && path[ul] != '\\')) continue;
        for (k = 0; k < ul && same; k++) {
            char a = path[k], b = drv[i].unc[k];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) same = 0;
        }
        if (!same) continue;
        if (plen - ul + 4 < cap) {                         /* "X:" + the rest (or "X:\" for the share itself) */
            const char *rest = path + ul;
            int rl = plen - ul;
            char tmp[1024];
            if (rl >= (int)sizeof(tmp)) break;
            memcpy(tmp, rest, (size_t)rl + 1);
            path[0] = drv[i].letter; path[1] = ':';
            if (!rl) { path[2] = '\\'; path[3] = 0; }
            else memcpy(path + 2, tmp, (size_t)rl + 1);
        }
        break;
    }
    if (i >= ndrv) {                                       /* named, but not connected: says so a few times */
        static volatile LONG noted;
        if (noted < 6) {
            noted++;
            myos_print("[UNC] no network drive is connected for ");
            myos_print(path);
            myos_print(ndrv ? " (other shares are)\n" : " (no network drive at all)\n");
        }
    }
    __sync_lock_release(&lock);
}

static int myos_path_stat_cached(const char *path, myos_path_stat_t *st)
{
    unsigned int gen = *(volatile unsigned int *)(uintptr_t)0x7FFE0F20u, h;
    size_t len;
    msc_entry_t *e;
    int rc;
    int net = path && path[0] && path[1] == ':' && msc_letter_is_net(path[0]);
    unsigned int now = net ? msc_now() : 0;

    if (!path || !path[0]) return -1;
    h = msc_hash(path, &len);
    if (!gen || len >= MSC_PATH) return myos_path_stat(path, st);
    e = &msc_table[h % MSC_ENTRIES];
    while (__sync_lock_test_and_set(&msc_lock, 1)) myos_task_yield();
    if (e->gen == gen && e->hash == h && !strcmp(e->path, path) && (!net || now - e->stamp < 20000000u)) {
        rc = e->rc;
        if (rc == 0) memcpy(st, &e->st, sizeof(*st));
        __sync_lock_release(&msc_lock);
        msc_hits++;
        return rc;
    }
    __sync_lock_release(&msc_lock);
    msc_misses++;
    rc = myos_path_stat(path, st);          /* kept under the count read BEFORE the walk: a change during it outdates the entry */
    while (__sync_lock_test_and_set(&msc_lock, 1)) myos_task_yield();
    e->gen = gen; e->hash = h; e->rc = rc; e->stamp = now;
    memcpy(e->path, path, len + 1);
    if (rc == 0) memcpy(&e->st, st, sizeof(*st));
    __sync_lock_release(&msc_lock);
    return rc;
}

/* MYOS_STATCACHE=0 (environment or C:\MYOS\DEBUG.ENV): the queries go to the kernel one by one as
 * before 2026-12-02 - for A/B measurements and as a way back if the table ever answers wrongly */
static int msc_off(void)
{
    static int off = -1;
    if (off < 0) {
        extern const char *myos_dbgenv(const char *key);
        const char *v = myos_dbgenv("MYOS_STATCACHE");
        off = (v && v[0] == '0') ? 1 : 0;
    }
    return off;
}
static int msc_get_attrib(const char *path, uint8_t *attrib)
{
    myos_path_stat_t st;
    if (msc_off()) return myos_get_attrib(path, attrib);
    if (myos_path_stat_cached(path, &st) != 0) return -1;
    *attrib = st.fi.attrib;
    return 0;
}
static int msc_file_info(const char *path, myos_file_info_t *fi)
{
    myos_path_stat_t st;
    if (msc_off()) return myos_file_info(path, fi);
    if (myos_path_stat_cached(path, &st) != 0) return -1;
    memcpy(fi, &st.fi, sizeof(*fi));
    return 0;
}
static int msc_file_times_get(const char *path, uint64_t *t4)
{
    myos_path_stat_t st;
    if (msc_off()) return myos_file_times_get(path, t4);
    if (myos_path_stat_cached(path, &st) != 0 || !(st.flags & 1)) return -1;
    memcpy(t4, st.t, sizeof(st.t));
    return 0;
}
/* Directory listings: myos_dir_stat gives a folder's entries with all their metadata in one call.
 * The callers below ask myos_list_dir twice (size, then text); the first call fetches the records,
 * builds the old "T name size\n" text, keeps it for the second call of the same thread (while the
 * change counter stands still), and puts every entry's metadata into the table above - the
 * directory query asks about each entry next, and programs usually open what they listed. */
static struct {
    volatile LONG lock;
    unsigned int gen;
    long tid;
    char path[512];
    char only[260];
    char *text;
    int len;
} msc_dl;

static void msc_put(const char *path, unsigned int gen, const myos_path_stat_t *st)
{
    size_t len;
    unsigned int h = msc_hash(path, &len);
    msc_entry_t *e;
    if (!gen || len >= MSC_PATH) return;
    e = &msc_table[h % MSC_ENTRIES];
    while (__sync_lock_test_and_set(&msc_lock, 1)) myos_task_yield();
    e->gen = gen; e->hash = h; e->rc = 0;
    memcpy(e->path, path, len + 1);
    memcpy(&e->st, st, sizeof(*st));
    __sync_lock_release(&msc_lock);
}

/* the records of `path` as listing text (myos_alloc'ed, NUL-terminated); its length, -1 = no folder */
static int msc_dir_text(const char *path, const char *only, char **out)
{
    unsigned int gen = *(volatile unsigned int *)(uintptr_t)0x7FFE0F20u;
    uint32_t cap = 65536;
    uint8_t *rec = 0;
    char *text, child[MSC_PATH];
    int rc, len = 0;
    size_t base;

    for (int tries = 0; tries < 3; tries++) {
        rec = (uint8_t *)myos_alloc(cap);
        if (!rec) return -1;
        rc = myos_dir_stat(path, rec, cap, only);
        if (rc < 0) { myos_free(rec); return -1; }
        if (!(rc & 0x40000000)) break;
        cap = ((uint32_t)rc & 0x3FFFFFFFu) + 4096;
        myos_free(rec); rec = 0;
    }
    if (!rec || (rc & 0x40000000)) { if (rec) myos_free(rec); return -1; }
    text = (char *)myos_alloc((uint32_t)rc + 64);     /* each record is longer than its text line */
    if (!text) { myos_free(rec); return -1; }
    base = strlen(path);
    if (base >= MSC_PATH - 2) base = MSC_PATH - 2;
    memcpy(child, path, base);
    for (size_t i = 0; i < base; i++) if (child[i] == '/') child[i] = '\\';
    while (base && child[base - 1] == '\\') base--;
    child[base++] = '\\';
    for (int off = 0; off + MYOS_DIRSTAT_HDR + (int)sizeof(myos_path_stat_t) < rc; ) {
        const uint8_t *r = rec + off;
        int rl = r[0] | r[1] << 8, nl = r[2] | r[3] << 8;
        myos_path_stat_t st;
        const char *name = (const char *)(r + MYOS_DIRSTAT_HDR + sizeof(myos_path_stat_t));
        uint64_t size;
        char num[24];
        int k = 0;
        if (rl <= 0) break;
        memcpy(&st, r + MYOS_DIRSTAT_HDR, sizeof(st));
        size = (st.fi.attrib & 0x10) ? 0 : ((uint64_t)st.fi.size_hi << 32 | st.fi.file_size);
        text[len++] = (st.fi.attrib & 0x10) ? 'D' : 'F';
        text[len++] = ' ';
        memcpy(text + len, name, (size_t)nl); len += nl;
        text[len++] = ' ';
        do { num[k++] = (char)('0' + size % 10); size /= 10; } while (size);
        while (k) text[len++] = num[--k];
        text[len++] = '\n';
        if (base + (size_t)nl < MSC_PATH) {
            memcpy(child + base, name, (size_t)nl + 1);
            if (!msc_off()) msc_put(child, gen, &st);
        }
        off += rl;
    }
    text[len] = 0;
    myos_free(rec);
    *out = text;
    return len;
}

/* the exact name the current directory query of a thread looks for (no wildcards) - set by the query
 * just around its two list calls (dir_query_exact below), per thread: slots by thread id; a thread
 * that finds its slot taken by another one lists without the name (complete, only slower) */
#define MSC_ONLY_SLOTS 32
static struct { volatile LONG tid; char name[260]; } msc_only_slot[MSC_ONLY_SLOTS];
static char *msc_only_claim(void)
{
    LONG me = (LONG)myos_arch_fast_tid();
    unsigned int i = (unsigned int)me % MSC_ONLY_SLOTS;
    if (me <= 0) return 0;
    if (msc_only_slot[i].tid == me) return msc_only_slot[i].name;
    if (__sync_val_compare_and_swap(&msc_only_slot[i].tid, 0, me) == 0) return msc_only_slot[i].name;
    return 0;
}
static const char *msc_only_get(void)
{
    LONG me = (LONG)myos_arch_fast_tid();
    unsigned int i = (unsigned int)me % MSC_ONLY_SLOTS;
    if (me > 0 && msc_only_slot[i].tid == me && msc_only_slot[i].name[0]) return msc_only_slot[i].name;
    return 0;
}
static void msc_only_clear(void)
{
    LONG me = (LONG)myos_arch_fast_tid();
    unsigned int i = (unsigned int)me % MSC_ONLY_SLOTS;
    if (me > 0 && msc_only_slot[i].tid == me) { msc_only_slot[i].name[0] = 0; __sync_lock_release(&msc_only_slot[i].tid); }
}

#undef myos_list_dir
static int msc_list_dir(const char *path, char *buf, uint32_t max)
{
    const char *only = msc_only_get();
    char only_copy[260];
    long tid = (long)myos_arch_fast_tid();
    unsigned int gen = *(volatile unsigned int *)(uintptr_t)0x7FFE0F20u;
    char *text = 0;
    int len;

    /* A copy of the name: the second call clears the slot before it may have to list again (the
     * text of the first call is not used when the file-system change counter moved in between).
     * Until 2026-12-19 that listing then asked the kernel for the entry named "" and the query
     * answered "no such file" for a file that was there - now and then, in any program. */
    if (only) { size_t ol = strlen(only); if (ol >= sizeof(only_copy)) ol = sizeof(only_copy) - 1; memcpy(only_copy, only, ol); only_copy[ol] = 0; only = only_copy[0] ? only_copy : 0; }
    if (!path || !path[0] || msc_off()) return myos_list_dir(path, buf, max);
    if (buf && max) {                                       /* the second call: the text the first one built */
        while (__sync_lock_test_and_set(&msc_dl.lock, 1)) myos_task_yield();
        if (msc_dl.text && msc_dl.tid == tid && msc_dl.gen == gen && !strcmp(msc_dl.path, path) && !strcmp(msc_dl.only, only ? only : "")) {
            text = msc_dl.text; len = msc_dl.len;
            msc_dl.text = 0;
        }
        __sync_lock_release(&msc_dl.lock);
        msc_only_clear();                                   /* the mask belongs to this pair of calls only */
        if (!text && (len = msc_dir_text(path, only, &text)) < 0) return -1;
        {
            uint32_t n = (uint32_t)len < max - 1 ? (uint32_t)len : max - 1;
            memcpy(buf, text, n);
            buf[n] = 0;
            myos_free(text);
            return (int)n;
        }
    }
    if ((len = msc_dir_text(path, only, &text)) < 0) return -1;
    if (strlen(path) < sizeof(msc_dl.path)) {
        char *old;
        while (__sync_lock_test_and_set(&msc_dl.lock, 1)) myos_task_yield();
        old = msc_dl.text;
        msc_dl.text = text; msc_dl.len = len; msc_dl.tid = tid; msc_dl.gen = gen;
        { const char *o = only ? only : ""; memcpy(msc_dl.only, o, strlen(o) + 1); }
        memcpy(msc_dl.path, path, strlen(path) + 1);
        __sync_lock_release(&msc_dl.lock);
        if (old) myos_free(old);
    } else myos_free(text);
    return len + 1;                                         /* the size with the NUL, like the kernel's answer */
}

/* The list a directory scan goes through ("T name size" lines, "." and ".." in front): taken once, at the scan's first query,
 * and kept with the handle.  0; -1 = no such folder, -2 = no memory. */
typedef struct { unsigned int serial, gen, pos, index; char text[8]; } dir_snap_t;
static int msc_snapshot(const char *path, const char *only, dir_snap_t **out)
{
    /* Windows lists "." and ".." in every folder but a volume's root.  Without them FindFirstFileW on an EMPTY folder fails
     * with ERROR_NO_MORE_FILES, which callers treat as an error: Firefox's QuotaManager could not enumerate its (empty)
     * origin directories and every localStorage / IndexedDB request failed. */
    static const char dots[] = "D . 0\nD .. 0\n";
    size_t dl = strlen(path);
    int dn = dl <= 1 || (dl <= 3 && path[1] == ':') ? 0 : (int)sizeof(dots) - 1, len;
    unsigned int gen = *(volatile unsigned int *)(uintptr_t)0x7FFE0F20u;
    char *text = 0;
    dir_snap_t *s;

    if (!path[0] || msc_off()) {
        int need = myos_list_dir(path, 0, 0);
        if (need < 0) return -1;
        need += 4096;                                       /* another program may add files between the two calls */
        if (!(text = (char *)myos_alloc((uint32_t)need))) return -2;
        if ((len = myos_list_dir(path, text, (uint32_t)need)) < 0) { myos_free(text); return -1; }
        len = (int)strlen(text);
    } else if ((len = msc_dir_text(path, only, &text)) < 0) return -1;
    s = (dir_snap_t *)myos_alloc((uint32_t)(sizeof(*s) + (size_t)dn + (size_t)len));
    if (!s) { myos_free(text); return -2; }
    s->gen = gen; s->pos = s->index = s->serial = 0;
    memcpy(s->text, dots, (size_t)dn);
    memcpy(s->text + dn, text, (size_t)len);
    s->text[dn + len] = 0;
    myos_free(text);
    *out = s;
    return 0;
}

/* the directory query's mask as the exact name to look for (UTF-8, as stored names compare), when it
 * has no wildcard; "" otherwise.  The listing then reads the metadata of that entry only. */
static void dir_query_exact_set(const WCHAR *w, unsigned int n)
{
    char u[260], *slot;
    int len;
    if (!w || !n || n > 255) return;
    for (unsigned int i = 0; i < n; i++)
        if (w[i] == '*' || w[i] == '?' || w[i] == '<' || w[i] == '>' || w[i] == '"' || w[i] == '\\' || w[i] == '/') return;
    if (n == 1 && w[0] == '.') return;
    if (n == 2 && w[0] == '.' && w[1] == '.') return;
    len = myos_wide_to_utf8(w, (int)n, u, (int)sizeof(u) - 1);
    if (len <= 0 || len >= (int)sizeof(u)) return;
    u[len] = 0;
    if ((slot = msc_only_claim()) != 0) memcpy(slot, u, (size_t)len + 1);
}

/* every query in this file below goes through the table */
#define myos_list_dir       msc_list_dir
#define myos_get_attrib     msc_get_attrib
#define myos_file_info      msc_file_info
#define myos_file_times_get msc_file_times_get

typedef struct _MYOS_DIR_HANDLE {
    int used;
    unsigned int scan_index;
    int query_started;
    ACCESS_MASK desired_access;
    ULONG share_access;
    ULONG create_options;
    uint8_t hold_times;               /* the times held still for what is done through this handle (1 last write, 2 last change) */
    uint8_t inherit;                  /* HANDLE_FLAG_INHERIT; children do not get folder handles */
    int delete_on_close;
    int object;                       /* number + 1 of what all copies of the handle share (ntdll_dir_object), 0 = none yet */
    /* Search mask persisted from the first NtQueryDirectoryFile call
     * (Windows semantics: later calls without FileName keep the mask). */
    int mask_len;
    unsigned int snap_serial;               /* names the scan its list belongs to */
    dir_snap_t *snap;                       /* the list (msc_snapshot); a query takes it out while it works with it */
    char mask[260];
    char path[512];
} myos_dir_handle_t;

/* Set-information classes not present in the FILE_INFORMATION_CLASS enum */
#define FileRenameInformation_NPF          10
#define FileLinkInformation_NPF            11
#define FileValidDataLengthInformation_NPF 39
#define FileIoPriorityHintInformation_NPF  43
#define FileDispositionInformationEx_NPF   64
#define FileRenameInformationEx_NPF        65
#define FileLinkInformationEx_NPF          72
#define FILE_RENAME_REPLACE_IF_EXISTS_NPF  0x00000001
#define FILE_DISPOSITION_DELETE_NPF        0x00000001
#ifndef STATUS_DIRECTORY_NOT_EMPTY
#define STATUS_DIRECTORY_NOT_EMPTY ((NTSTATUS)0xC0000101L)
#endif

typedef struct _FILE_RENAME_INFORMATION_NPF {
    union {
        UCHAR ReplaceIfExists;
        ULONG Flags;
    };
    HANDLE RootDirectory;
    ULONG FileNameLength;
    WCHAR FileName[1];
} FILE_RENAME_INFORMATION_NPF;

typedef struct _FILE_DISPOSITION_INFORMATION_NPF {
    UCHAR DoDeleteFile;
} FILE_DISPOSITION_INFORMATION_NPF;

typedef struct _FILE_DISPOSITION_INFORMATION_EX_NPF {
    ULONG Flags;
} FILE_DISPOSITION_INFORMATION_EX_NPF;

typedef struct _MYOS_FILE_TRACK {
    int used;
    ACCESS_MASK desired_access;
    ULONG share_access;
    ULONG create_options;
    ULONG io_completion_flags;
    HANDLE completion_port;
    ULONG_PTR completion_key;
    uint8_t hold_times;               /* as above */
    int delete_on_close;
    int read_cache_candidate;
    uint32_t read_cache_pos;
    /* the open file ("file object") this handle belongs to: a number per NtCreateFile, shared by the
     * copies NtDuplicateObject makes.  Byte-range locks belong to it, not to one handle. */
    uint32_t file_object;
    char path[512];
} myos_file_track_t;

typedef struct _MYOS_NPIPE_TRACK {
    int used;
    int endpoint_id;
    ACCESS_MASK desired_access;
    ULONG share_access;
    ULONG create_options;
    ULONG read_mode;
    ULONG completion_mode;
    HANDLE completion_port;         /* IOCP association (CreateIoCompletionPort) */
    ULONG_PTR completion_key;
    ULONG io_completion_flags;      /* FILE_SKIP_COMPLETION_PORT_ON_SUCCESS ... */
    volatile LONG unsignalled;      /* the signal of the open pipe itself (npipe_signal): 1 = a request on it is on its way */
    volatile LONG wait_event;       /* the same as a kernel event (handle), made when somebody waits for the pipe handle */
    char name[256];
} myos_npipe_track_t;

static myos_dir_handle_t *myos_dir_handles;
static size_t myos_dir_handle_capacity;
static myos_file_track_t *myos_file_tracks;
static size_t myos_file_track_capacity;
static myos_npipe_track_t *myos_npipe_tracks;
static size_t myos_npipe_track_capacity;

static int myos_dir_handle_valid(int index);
static void myos_free_dir_handle(int index);
static myos_file_track_t *get_file_track(int fd);

/* The track tables are read and written lock-free from every thread (NtClose, NtReadFile, ...), so
 * they do not move: address space for the whole table is reserved at the first use and memory is added
 * at its end as it grows.  (Until 2026-12-23 a bigger copy replaced the table; a file that another thread
 * opened while it was being copied was written into the old one and had no record any more.)  A 32-bit
 * process has little address space and reserves an eighth; only beyond that - 5632 open files - its
 * table moves to a bigger place. */
static volatile long track_grow_lock;

#if defined(MYOS_ARM64EC)
#define myos_wow64_is_process() 0          /* an ARM64EC process is a 64-bit one */
#else
extern int myos_wow64_is_process(void);
#endif
static int grow_array_to(void **array, size_t *capacity, size_t *reserved, size_t needed,
                         size_t initial, size_t max, size_t elem_size)
{
    size_t new_capacity, room, old_end, new_end;
    char *base;
    int ret = 0;

    if (needed < *capacity) return 1;
    if (needed >= max) return 0;

    while (__sync_lock_test_and_set(&track_grow_lock, 1))
        myos_task_yield();

    if (needed < *capacity) { ret = 1; goto done; }
    new_capacity = *capacity ? *capacity : initial;
    while (new_capacity <= needed) new_capacity *= 2;
    if (new_capacity > max) new_capacity = max;
    base = *array;
    old_end = (*capacity * elem_size + 0xFFF) & ~(size_t)0xFFF;
    new_end = (new_capacity * elem_size + 0xFFF) & ~(size_t)0xFFF;
    if (!base || new_capacity > *reserved) {
        room = myos_wow64_is_process() ? max / 8 : max;
        if (room < new_capacity) room = new_capacity * 2 < max ? new_capacity * 2 : max;
        base = myos_mmap(NULL, (room * elem_size + 0xFFF) & ~(size_t)0xFFF, MYOS_PROT_READ | MYOS_PROT_WRITE, MYOS_MAP_RESERVE);
        if (!base) goto done;
        if (!myos_mmap(base, new_end, MYOS_PROT_READ | MYOS_PROT_WRITE, MYOS_MAP_FIXED | MYOS_MAP_COMMIT)) {
            myos_munmap(base, (room * elem_size + 0xFFF) & ~(size_t)0xFFF);
            goto done;
        }
        if (*array) memcpy(base, *array, *capacity * elem_size);      /* the old place stays: readers may be in it */
        *reserved = room;
    } else if (new_end > old_end && !myos_mmap(base + old_end, new_end - old_end, MYOS_PROT_READ | MYOS_PROT_WRITE,
                                               MYOS_MAP_FIXED | MYOS_MAP_COMMIT))
        goto done;
    /* Publish the table before its capacity so readers never index past it. */
    *array = base;
    __sync_synchronize();
    *capacity = new_capacity;
    ret = 1;
done:
    __sync_lock_release(&track_grow_lock);
    return ret;
}

static int ensure_dir_handle_capacity(size_t index)
{
    static size_t reserved;
    return grow_array_to((void **)&myos_dir_handles, &myos_dir_handle_capacity, &reserved,
                         index, MYOS_DIR_HANDLE_INITIAL_SLOTS, MYOS_DIR_HANDLE_MAX_SLOTS,
                         sizeof(*myos_dir_handles));
}

static int ensure_file_track_capacity(size_t index)
{
    static size_t reserved;
    return grow_array_to((void **)&myos_file_tracks, &myos_file_track_capacity, &reserved,
                         index, MYOS_FILE_TRACK_INITIAL_SLOTS, MYOS_FILE_TRACK_MAX_SLOTS,
                         sizeof(*myos_file_tracks));
}

static int ensure_npipe_track_capacity(size_t index)
{
    static size_t reserved;
    return grow_array_to((void **)&myos_npipe_tracks, &myos_npipe_track_capacity, &reserved,
                         index, MYOS_NPIPE_TRACK_INITIAL_SLOTS, MYOS_NPIPE_TRACK_MAX_SLOTS,
                         sizeof(*myos_npipe_tracks));
}

static int nt_handle_to_tracked_npipe(HANDLE handle)
{
    intptr_t value = (intptr_t)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    if (value <= 0 || value > 0x7fffffff) return -1;
    return (int)value;
}

#ifndef FILE_SKIP_COMPLETION_PORT_ON_SUCCESS
#define FILE_SKIP_COMPLETION_PORT_ON_SUCCESS 0x1
#endif
#ifndef FILE_SYNCHRONOUS_IO_ALERT
#define FILE_SYNCHRONOUS_IO_ALERT 0x00000010
#endif
static NTSTATUS map_npipe_io_failure(int endpoint_id, NTSTATUS fallback);
static NTSTATUS map_npipe_write_failure(int endpoint_id);
static NTSTATUS npipe_zero_read_status(HANDLE handle, int endpoint_id);
NTSTATUS ntdll_npipe_read(int endpoint_id, void *buffer, ULONG length, int *bytes);
void ntdll_file_locks_release_handle(HANDLE handle);

/* MYOS_NPIPE_TRACE=1: one line per named-pipe I/O (Chromium IPC debugging). */
static int npipe_trace_state; /* 0 unknown, 1 on, -1 off */
static int npipe_trace_dump_on;
static int npipe_trace_on(void)
{
    if (!npipe_trace_state) {
        extern const char *myos_getenv(const char *name);
        const char *v = myos_dbgenv("MYOS_NPIPE_TRACE");
        npipe_trace_state = (v && (v[0] == '1' || v[0] == '2')) ? 1 : -1;
        npipe_trace_dump_on = (v && v[0] == '2');
    }
    return npipe_trace_state == 1;
}
/* MYOS_NPIPE_TRACE=2: also the first bytes of every write of 16..2048 bytes (message headers
 * of the IPC layer on top: which kind of message went out right before the peer gave up) */
static void npipe_trace_dump(const void *data, unsigned len)
{
    extern void myos_print(const char *s);
    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
    static const char hex[] = "0123456789abcdef";
    const unsigned char *b = data;
    unsigned off, k, m = len > 720 ? 720 : len;
    int tid = myos_thread_self();
    if (!npipe_trace_dump_on || len < 16 || len > 2048 || !data) return;
    /* rows of 96 bytes: a longer line is cut by the console path; the thread id and the offset
     * let build/_npdump.py put the rows of one write together again */
    for (off = 0; off < m; off += 96) {
        char line[40 + 96 * 2 + 4];
        unsigned n = (unsigned)_snprintf(line, 40, "[NPDUMP] %d %03x ", tid, off);
        for (k = off; k < m && k < off + 96; k++) { line[n++] = hex[b[k] >> 4]; line[n++] = hex[b[k] & 15]; }
        line[n++] = 10; line[n] = 0;
        myos_print(line);
    }
}
static myos_npipe_track_t *get_npipe_track(HANDLE handle);
static void npipe_trace(const char *op, HANDLE handle, int endpoint, unsigned len, long result, unsigned status)
{
    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
    extern void myos_print(const char *s);
    char buf[160];
    if (!npipe_trace_on()) return;
    _snprintf(buf, sizeof(buf), "[NPIPE] pid=%d tid=%d %s h=%p ep=%d len=%u -> %ld status=0x%x\n",
              myos_get_pid(), myos_thread_self(), op, handle, endpoint, len, result, status);
    myos_print(buf);
}
void ntdll_register_named_pipe_handle(HANDLE handle, int endpoint_id,
                                      ACCESS_MASK desired_access, ULONG share_access,
                                      ULONG create_options, ULONG read_mode,
                                      ULONG completion_mode, const char *name);

static myos_npipe_track_t *get_npipe_track(HANDLE handle)
{
    int id = nt_handle_to_tracked_npipe(handle);
    if (id < 0) return NULL;
    if (id < (int)MYOS_NTH_KERNEL_END && (size_t)id < myos_npipe_track_capacity && myos_npipe_tracks[id].used &&
        myos_handle_get_id(id) >= 0 /* closed (-1): the close path still needs the record */ &&
        myos_handle_get_id(id) != myos_npipe_tracks[id].endpoint_id) {
        /* The record is keyed by the handle number, but the kernel handle behind that number is
         * not the pipe end the record names any more: another process closed it here
         * (DuplicateHandle with DUPLICATE_CLOSE_SOURCE - Chromium's broker takes handles out of
         * its children that way) and later put a new pipe into this process which got the same
         * number.  All pipe calls go by the endpoint id of the record, so the renderer read and
         * wrote a pipe end of the *browser* (the endpoint id had been reused as well), two
         * processes read one end, and the poller of one of them sat in a read for ever - no
         * message reached the renderer after that ("Page Unresponsive").  Forget the record and
         * register what the handle is now. */
        static volatile LONG stale_log;
        if (__sync_add_and_fetch(&stale_log, 1) <= 12) {
            extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
            extern void myos_print(const char *s);
            char line[160];
            _snprintf(line, sizeof(line), "[NPIPE-STALE] pid %d handle %p: record says endpoint %d, the kernel handle is endpoint %d now\n",
                      myos_get_pid(), handle, myos_npipe_tracks[id].endpoint_id, myos_handle_get_id(id));
            myos_print(line);
        }
        memset(&myos_npipe_tracks[id], 0, sizeof(myos_npipe_tracks[id]));
    }
    if ((size_t)id >= myos_npipe_track_capacity || !myos_npipe_tracks[id].used) {
        /* A kernel NPIPE handle this ntdll never opened itself: inherited from
         * the parent process (Firefox passes its IPC pipe end to content
         * processes this way).  Register it on first use. */
        if (id < (int)MYOS_NTH_KERNEL_END && myos_handle_get_type(id) == MYOS_HANDLE_TYPE_NPIPE) {   /* kernel range */
            int endpoint = myos_handle_get_id(id);
            myos_npipe_info_t info;
            if (endpoint >= 0) {
                memset(&info, 0, sizeof(info));
                myos_npipe_query(endpoint, &info);
                /* what this end may do follows from the direction of the pipe (0 = the client writes) */
                ntdll_register_named_pipe_handle(handle, endpoint,
                                                 (info.pipe_configuration & 3) == 2 ? GENERIC_READ | GENERIC_WRITE :
                                                 ((info.pipe_configuration & 3) == 0) == (info.pipe_end == MYOS_NPIPE_END_SERVER)
                                                 ? GENERIC_READ | FILE_WRITE_ATTRIBUTES : GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0,
                                                 /* .NET asks a copied handle whether it is a synchronous one and throws when the
                                                  * answer differs from the original's ("dotnet run") */
                                                 (info.pipe_configuration & MYOS_NPIPE_CONFIG_SYNC) ? FILE_SYNCHRONOUS_IO_NONALERT : 0,
                                                 info.read_mode,
                                                 info.completion_mode, NULL);
                if ((size_t)id < myos_npipe_track_capacity && myos_npipe_tracks[id].used) {
                    /* the kernel knows the pipe's name: with it the [NPIPE]/[NPASYNC] traces and the
                     * cubeb statistics work in the content process too */
                    myos_npipe_get_name(endpoint, myos_npipe_tracks[id].name, sizeof(myos_npipe_tracks[id].name));
                    return &myos_npipe_tracks[id];
                }
            }
        }
        return NULL;
    }
    return &myos_npipe_tracks[id];
}

/* ---- Asynchronous named-pipe I/O ----------------------------------------
 * Pipes opened without FILE_SYNCHRONOUS_IO_* (FILE_FLAG_OVERLAPPED), or used
 * with an event / APC / completion port, must not block the caller: a read on
 * an empty pipe returns STATUS_PENDING and a helper thread completes the
 * IOSB, event, APC and completion-port packet later.  Chromium/Firefox IPC
 * (ChannelWin + MessagePumpForIO) depends on exactly this. */
typedef struct {
    int nt_handle;          /* kernel handle index (waitable) */
    int endpoint_id;
    void *buffer;
    ULONG length;
    HANDLE event;
    PIO_APC_ROUTINE apc;
    PVOID apc_ctx;
    PIO_STATUS_BLOCK iosb;
    int origin_tid;
    volatile int cancel;    /* set by NtCancelIoFile(Ex) / handle close */
    HANDLE port;            /* completion port captured at issue time */
    ULONG_PTR key;
    volatile int claimed;   /* taken by a pool worker */
    int is_write;           /* asynchronous WRITE (completed by a pool worker, never by the poller) */
    int mail;               /* a read of a mailslot (ntdll_myos_mailslot.h) ... */
    uint64_t deadline;      /* ... that waits until then (monotonic us), 0 = for ever */
    int late;               /* its time is over */
    uint32_t seq;           /* which came first (npipe_submit_async) */
} npipe_async_ctx_t;

/* Registry of in-flight asynchronous pipe reads so they can be cancelled
 * (Chromium's ChannelWin::Close() calls CancelIo() and then waits for the
 * completion packet of the outstanding read; without cancellation the IPC
 * I/O thread blocked there forever and every other channel starved). */
/* (The list grows.  It had 256 places, and a read that found none was never completed and nobody was told.) */
static npipe_async_ctx_t *npipe_pending_first[128], **npipe_pending = npipe_pending_first;
static int npipe_pending_max = 128;
#define NPIPE_PENDING_MAX npipe_pending_max
static volatile LONG npipe_pending_lock;
static uint32_t npipe_pending_seq;

static void npipe_pending_lock_acquire(void)
{
    while (__sync_val_compare_and_swap(&npipe_pending_lock, 0, 1) != 0) myos_task_yield();
}
static void npipe_pending_lock_release(void) { __sync_lock_release(&npipe_pending_lock); }

/* twice as many places; the lock is held (nobody reads the list without it) */
static int npipe_pending_grow(void)
{
    size_t old = (size_t)npipe_pending_max * sizeof(*npipe_pending);
    npipe_async_ctx_t **more = (npipe_async_ctx_t **)myos_alloc(old * 2);
    if (!more) return 0;
    memset(more, 0, old * 2);
    memcpy(more, npipe_pending, old);
    if (npipe_pending != npipe_pending_first) myos_free(npipe_pending);
    npipe_pending = more;
    npipe_pending_max *= 2;
    return 1;
}
/* the read that has waited longest on a pipe (handle), or on a mailslot of this process (end, any of its ends): several may wait, and what
 * comes belongs to the first of them.  The lock is held; it is the caller's now. */
static npipe_async_ctx_t *npipe_claim_first(int handle, int end)
{
    npipe_async_ctx_t *first = NULL;
    for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
        npipe_async_ctx_t *c = npipe_pending[i];
        if (!c || c->claimed || c->is_write || (handle ? c->nt_handle != handle : !c->mail || (c->endpoint_id | 1) != (end | 1))) continue;
        if (!first || (int32_t)(c->seq - first->seq) < 0) first = c;
    }
    if (first) first->claimed = 1;
    return first;
}
static void npipe_pending_remove(npipe_async_ctx_t *c)
{
    npipe_pending_lock_acquire();
    for (int i = 0; i < NPIPE_PENDING_MAX; i++)
        if (npipe_pending[i] == c) { npipe_pending[i] = NULL; break; }
    npipe_pending_lock_release();
}

static void npipe_complete_io(myos_npipe_track_t *track, HANDLE event, PIO_APC_ROUTINE apc,
                              PVOID apc_ctx, PIO_STATUS_BLOCK iosb, NTSTATUS status,
                              ULONG_PTR information, int synchronous, int origin_tid);

static int npipe_cancel_match(const npipe_async_ctx_t *c, HANDLE handle, int tid, void *iosb)
{
    if (!c || c->nt_handle != (int)(intptr_t)handle) return 0;
    if (tid && c->origin_tid != tid) return 0;
    if (iosb && myos_iosb_async_user(c->iosb) != (void *)iosb) return 0;
    return 1;
}

/* Cancel pending reads/writes on a pipe handle.  tid: only requests issued by that thread
 * (NtCancelIoFile), 0 = all (NtCancelIoFileEx / close).  iosb: only the request with that IOSB,
 * NULL = all.  Returns the number of requests cancelled.
 * Like Windows (a cancelled pipe request is complete when CancelIo returns): a request nobody is
 * working on is completed here, in the caller's thread - IOSB, event, APC to the issuer, port
 * packet; one a worker or the poller is completing right now is waited for (bounded, with no
 * lock held - the completing thread needs npipe_pending_lock).  Before, a cancel only marked the
 * request and the poller completed it later: Win32-OpenSSH's sshd (CancelIo, SleepEx(0, TRUE),
 * CloseHandle, free) had freed the OVERLAPPED by then, the poller wrote STATUS_CANCELLED into the
 * heap's free list and the next RtlAllocateHeap faulted at 0xC0000128. */
static int npipe_cancel_begin(HANDLE handle, int tid, void *iosb, NTSTATUS why, int *busy_out);
static void npipe_cancel_wait(HANDLE handle, int tid, void *iosb);
static void npipe_signal(myos_npipe_track_t *track, int endpoint, int on);
int ntdll_named_pipe_cancel_io(HANDLE handle, int tid, void *iosb)
{
    int busy, n = npipe_cancel_begin(handle, tid, iosb, STATUS_CANCELLED, &busy);
    if (busy) npipe_cancel_wait(handle, tid, iosb);
    return n;
}
int ntdll_named_pipe_end_io(HANDLE handle, NTSTATUS why)
{
    int busy, n = npipe_cancel_begin(handle, 0, NULL, why, &busy);
    if (busy) npipe_cancel_wait(handle, 0, NULL);
    return n;
}
/* The signal of an open pipe (Windows' file object): a request clears it, the end of one that has no event of its own sets it.  Whoever
 * waits for the handle itself waits for that - GetOverlappedResult does when the OVERLAPPED has no event.  A wait for a pipe handle used to
 * end when there was something to read, which has nothing to do with it (build/apptest/apps/pipewait.c = Windows 11).  Most pipes are never
 * waited for that way: they only have the number, the kernel event is made for the first who asks. */
static void npipe_signal(myos_npipe_track_t *track, int endpoint, int on)
{
    extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
    extern NTSTATUS __stdcall NtResetEvent(HANDLE, PVOID);
    LONG event;

    if (!track || track->endpoint_id != endpoint) return;           /* closed meanwhile; the number is another pipe's */
    __sync_lock_test_and_set(&track->unsignalled, on ? 0 : 1);
    __sync_synchronize();
    if (!(event = track->wait_event)) return;
    if (on) NtSetEvent((HANDLE)(intptr_t)event, NULL); else NtResetEvent((HANDLE)(intptr_t)event, NULL);
}
void ntdll_named_pipe_signal(HANDLE handle, int endpoint, int on) { npipe_signal(get_npipe_track(handle), endpoint, on); }

/* what to wait for instead of a pipe handle: 1 = *mapped, 0 = this is no pipe */
int ntdll_named_pipe_wait_handle(HANDLE handle, HANDLE *mapped, int (*always)(HANDLE *))
{
    int id = nt_handle_to_tracked_npipe(handle), made;
    myos_npipe_track_t *track;

    /* (a pipe this process has not used yet stays unknown here: every wait would have to ask the kernel what its handle is) */
    if (id < 0 || (size_t)id >= myos_npipe_track_capacity || !myos_npipe_tracks[id].used || !(track = get_npipe_track(handle))) return 0;
    if (track->create_options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)) return always(mapped);
    if (!track->wait_event) {
        if ((id = myos_event_create(1 /* manual reset */, 1 /* set */)) < 0) return 0;
        if ((made = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, id)) <= 0) { myos_event_close(id); return 0; }
        if (!__sync_bool_compare_and_swap(&track->wait_event, 0, made)) { myos_handle_close(made); myos_event_close(id); }
        else if (track->unsignalled) myos_event_reset(id);          /* a request on its way; one that ends right now sets the event behind us: */
        __sync_synchronize();
        if (!track->unsignalled) { extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID); NtSetEvent((HANDLE)(intptr_t)track->wait_event, NULL); }
    }
    *mapped = (HANDLE)(intptr_t)track->wait_event;
    return 1;
}

/* marks the requests and completes those nobody works on; *busy_out = those being completed right now */
static int npipe_cancel_begin(HANDLE handle, int tid, void *iosb, NTSTATUS why, int *busy_out)
{
    extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
    npipe_async_ctx_t *now[32];
    int n = 0, nnow = 0, busy = 0;

    npipe_pending_lock_acquire();
    for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
        npipe_async_ctx_t *c = npipe_pending[i];
        if (!npipe_cancel_match(c, handle, tid, iosb)) continue;
        c->cancel = 1;
        n++;
        if (!c->claimed && nnow < 32) {            /* nobody completes it: it is ours now */
            c->claimed = 1;
            npipe_pending[i] = NULL;
            now[nnow++] = c;
        } else busy++;
    }
    npipe_pending_lock_release();

    for (int k = 0; k < nnow; k++) {
        npipe_async_ctx_t *c = now[k];
        NTSTATUS said = c->mail && why == STATUS_PIPE_BROKEN ? (NTSTATUS)0xC00000B6 /* STATUS_FILE_FORCED_CLOSED */ : why;
        npipe_trace(c->is_write ? "async-write-cancelled" : "async-read-cancelled", (HANDLE)(intptr_t)c->nt_handle,
                    c->endpoint_id, (unsigned)c->length, 0, (unsigned)said);
        npipe_complete_io(NULL, c->event, c->apc, c->apc_ctx, c->iosb, said, 0, 0, c->origin_tid);
        if (!c->event) ntdll_named_pipe_signal(handle, c->endpoint_id, 1);
        if (c->port && c->apc_ctx)
            NtSetIoCompletion(c->port, c->key, (ULONG_PTR)c->apc_ctx, said, 0);
        myos_free(c);
    }

    *busy_out = busy;
    return n;
}
/* being completed by a worker / the poller: it leaves the list after its completion.  Only marked requests
 * count: the handle number may belong to a new pipe already (close) */
static void npipe_cancel_wait(HANDLE handle, int tid, void *iosb)
{
    extern uint64_t myos_timer_get_monotonic_us(void);
    uint64_t t0 = myos_timer_get_monotonic_us();
    for (;;) {
        int left = 0;
        npipe_pending_lock_acquire();
        for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
            npipe_async_ctx_t *c = npipe_pending[i];
            if (npipe_cancel_match(c, handle, tid, iosb) && c->cancel && c->claimed) left++;
        }
        npipe_pending_lock_release();
        if (!left || myos_timer_get_monotonic_us() - t0 > 300000) break;
        myos_sleep(1);
    }
}

/* Thread exit (NtTerminateThread of the calling thread, 2026-11-25): the pipe requests this thread issued
 * on handles not bound to a completion port are cancelled now, in this thread, while its stack is still
 * there (Windows' thread rundown, IoCancelThreadIo).  Before, a read stayed pending and the poller wrote
 * its data and status into the dead thread's freed - or reused - stack later.  No completion routine (a
 * terminated thread gets no user APC); requests a worker or the poller is completing now are waited for. */
int ntdll_named_pipe_thread_rundown(int tid)
{
    extern uint64_t myos_timer_get_monotonic_us(void);
    npipe_async_ctx_t *now[32];
    int n = 0, nnow = 0, busy = 0;
    if (tid <= 0) return 0;
    npipe_pending_lock_acquire();
    for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
        npipe_async_ctx_t *c = npipe_pending[i];
        if (!c || c->origin_tid != tid || c->port) continue;
        c->cancel = 1;
        n++;
        if (!c->claimed && nnow < 32) {
            c->claimed = 1;
            npipe_pending[i] = NULL;
            now[nnow++] = c;
        } else busy++;
    }
    npipe_pending_lock_release();
    for (int k = 0; k < nnow; k++) {
        npipe_async_ctx_t *c = now[k];
        npipe_trace(c->is_write ? "async-write-rundown" : "async-read-rundown", (HANDLE)(intptr_t)c->nt_handle,
                    c->endpoint_id, (unsigned)c->length, 0, (unsigned)STATUS_CANCELLED);
        npipe_complete_io(NULL, c->event, NULL, c->apc_ctx, c->iosb, STATUS_CANCELLED, 0, 0, c->origin_tid);
        if (!c->event) ntdll_named_pipe_signal((HANDLE)(intptr_t)c->nt_handle, c->endpoint_id, 1);
        myos_free(c);
    }
    if (busy) {
        uint64_t t0 = myos_timer_get_monotonic_us();
        for (;;) {
            int left = 0;
            npipe_pending_lock_acquire();
            for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
                npipe_async_ctx_t *c = npipe_pending[i];
                if (c && c->origin_tid == tid && !c->port && c->cancel && c->claimed) left++;
            }
            npipe_pending_lock_release();
            if (!left || myos_timer_get_monotonic_us() - t0 > 300000) break;
            myos_sleep(1);
        }
    }
    return n;
}

static void npipe_complete_io(myos_npipe_track_t *track, HANDLE event, PIO_APC_ROUTINE apc,
                              PVOID apc_ctx, PIO_STATUS_BLOCK iosb, NTSTATUS status,
                              ULONG_PTR information, int synchronous, int origin_tid)
{
    extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
    extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
    extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);

    myos_iosb_async_set(iosb, status, information);   /* a pending request of a 32-bit caller keeps a tagged pointer */
    if (status != STATUS_SUCCESS && status != STATUS_PENDING && status != STATUS_BUFFER_OVERFLOW && status != (NTSTATUS)0xC00000B5 /* a time limit */) {
        /* any process (the content process has no name for its inherited cubeb pipe handles):
         * Firefox's AudioIPC client threads exited without a word after the last callback -
         * an error status handed to Rust mio here would explain that */
        extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
        static int logged;
        if (logged++ < 60) {
            char line[200];
            _snprintf(line, sizeof(line) - 1, "[NPIPE-ERR] pid %d tid %d ep=%d status=0x%x info=%lu %s event=%p apc=%p\n",
                      myos_get_pid(), (int)myos_thread_self(), track ? track->endpoint_id : -1, (unsigned)status,
                      (unsigned long)information, synchronous ? "sync" : "async", event, (void *)apc);
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    /* NT/wineserver rule (server/async.c async_set_result): a request that FAILS
     * synchronously (never pending, error severity) signals nothing - no event,
     * no APC and no completion packet.  Firefox's AudioIPC thread (Rust mio)
     * relies on this: after a child exits, ReadFile on the broken pipe fails at
     * once with STATUS_PIPE_BROKEN and mio keeps no reference for a completion;
     * the packet we used to post then ran its callback on a freed object
     * (pc = 0xe5e5e5e5..., jemalloc poison) and killed the process. */
    if (synchronous && track) npipe_signal(track, track->endpoint_id, !event);      /* the signal of the pipe itself (npipe_signal) */
    if (synchronous && ((ULONG)status & 0xc0000000) == 0xc0000000) return;   /* error severity only, not warnings */
    if (event) NtSetEvent(event, NULL);
    if (apc)
        NtQueueApcThreadEx(synchronous ? (HANDLE)(intptr_t)-2 : (HANDLE)(intptr_t)origin_tid, NULL,
                           (void *)apc, apc_ctx, myos_iosb_async_user(iosb), NULL);
    if (track && track->completion_port && apc_ctx) {
        if (synchronous && (track->io_completion_flags & FILE_SKIP_COMPLETION_PORT_ON_SUCCESS) &&
            NT_SUCCESS(status))
            return;
        NtSetIoCompletion(track->completion_port, track->completion_key, (ULONG_PTR)apc_ctx,
                          status, (ULONG)information);
    }
}

/* 1 = a named pipe opened for overlapped requests (without FILE_SYNCHRONOUS_IO_*) */
int ntdll_named_pipe_is_overlapped(HANDLE handle)
{
    myos_npipe_track_t *track = get_npipe_track(handle);
    return track && !(track->create_options & 0x30 /* FILE_SYNCHRONOUS_IO_ALERT | _NONALERT */);
}

static int npipe_wants_async(const myos_npipe_track_t *track, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_ctx)
{
    /* Only callers that can consume an asynchronous completion (event, APC,
     * a completion-port association, or an OVERLAPPED - apc_ctx is its address -
     * without an event: they wait for the handle) get STATUS_PENDING.  A plain
     * ReadFile() without OVERLAPPED on an overlapped-mode pipe is completed
     * synchronously: on Windows it waits for the handle, too, and hears of the
     * end of somebody else's request on it. */
    return (event || apc || track->completion_port ||
            (apc_ctx && !(track->create_options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)))) ? 1 : 0;
}

/* a request that is going to wait */
static npipe_async_ctx_t *npipe_async_new(HANDLE handle, myos_npipe_track_t *track, HANDLE event, PIO_APC_ROUTINE apc, PVOID apc_ctx,
                                          PIO_STATUS_BLOCK iosb /* the caller's own: a 32-bit one under WoW64 */, void *buffer, ULONG length)
{
    npipe_async_ctx_t *c = (npipe_async_ctx_t *)myos_alloc(sizeof(*c));
    if (!c) return NULL;
    memset(c, 0, sizeof(*c));
    c->nt_handle = (int)(intptr_t)handle;
    c->endpoint_id = track->endpoint_id;
    c->buffer = buffer;
    c->length = length;
    c->event = event;
    c->apc = apc;
    c->apc_ctx = apc_ctx;
    c->iosb = iosb;
    c->origin_tid = myos_thread_self();
    c->port = track->completion_port;
    c->key = track->completion_key;
    /* NT clears the caller's event when the request starts.  rpcrt4 keeps one manual-reset event per connection: still
     * signalled from the write before, it made the wait for this request return at once with a stale result */
    if (event) { extern NTSTATUS __stdcall NtResetEvent(HANDLE, PVOID); NtResetEvent(event, NULL); }
    return c;
}

/* Complete one asynchronous read whose pipe is known to be readable (data,
 * EOF or error) or whose request was cancelled.  Never blocks for long. */

/* ---- per-handle I/O counters for named pipes whose name contains "cubeb" (Firefox AudioIPC):
 * printed once a second by the poller as [NPASYNC] - submits, completions, sync reads/writes,
 * errors with the last status.  The audio on the Surface stopped when these pipes went quiet. */
typedef struct { HANDLE h; char name[48]; volatile LONG submit, done, done_bytes, rd, rd_bytes, wr, wr_bytes, err; volatile LONG last_err; } npipe_stat_t;
static npipe_stat_t npipe_stats[8];
static npipe_stat_t *npipe_stat_for(HANDLE h)
{
    myos_npipe_track_t *track;
    int i, free_i = -1;
    for (i = 0; i < 8; i++) {
        if (npipe_stats[i].h == h) return &npipe_stats[i];
        if (!npipe_stats[i].h && free_i < 0) free_i = i;
    }
    track = get_npipe_track(h);
    if (!track || !strstr(track->name, "cubeb") || free_i < 0) return NULL;
    strncpy(npipe_stats[free_i].name, track->name, sizeof(npipe_stats[free_i].name) - 1);
    npipe_stats[free_i].h = h;
    return &npipe_stats[free_i];
}
#define NPSTAT_ADD(h, field, v) do { npipe_stat_t *st_ = npipe_stat_for(h); if (st_) __sync_fetch_and_add(&st_->field, (LONG)(v)); } while (0)
#define NPSTAT_ERR(h, status) do { npipe_stat_t *st_ = npipe_stat_for(h); if (st_) { __sync_fetch_and_add(&st_->err, 1); st_->last_err = (LONG)(status); } } while (0)
/* kernel-event handle accounting per process (leak hunt: [KEV-SITES] NtCreateEvent+0xab) */
volatile LONG ntdll_evstat_created, ntdll_evstat_closed, ntdll_evstat_close_fail;
static void evstat_tick(void)
{
    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
    static int n;
    static LONG told;
    const LONG live = ntdll_evstat_created - ntdll_evstat_closed;
    if (++n % 10) return;
    if (n % 1800 && live - told < 256 && told - live < 256) return;         /* half an hour, or a number that moves: each program wrote it every 10 s */
    told = live;
    char line[160];
    _snprintf(line, sizeof(line) - 1, "[EVSTAT] pid %d: kernel events created %ld closed %ld close-failed %ld live %ld\n",
              myos_get_pid(), (long)ntdll_evstat_created, (long)ntdll_evstat_closed, (long)ntdll_evstat_close_fail,
              (long)(ntdll_evstat_created - ntdll_evstat_closed));
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}
static void npipe_stats_tick(void)
{
    extern uint64_t myos_timer_get_monotonic_us(void);
    static uint64_t last_us;
    static LONG prev[8][9];
    uint64_t now = myos_timer_get_monotonic_us();
    if (now - last_us < 1000000) return;
    last_us = now;
    evstat_tick();
    for (int i = 0; i < 8; i++) {
        npipe_stat_t *s = &npipe_stats[i];
        LONG cur[9] = { s->submit, s->done, s->done_bytes, s->rd, s->rd_bytes, s->wr, s->wr_bytes, s->err, 0 };
        int any = 0;
        if (!s->h) continue;
        for (int k = 0; k < 8; k++) if (cur[k] != prev[i][k]) any = 1;
        if (myos_handle_get_type((int)(intptr_t)s->h) < 0) {      /* handle closed: forget it */
            char line[200];
            snprintf(line, sizeof(line), "[NPASYNC] '%s' h=%p closed (totals: submit %ld done %ld rd %ld wr %ld err %ld last 0x%lx)\n",
                     s->name, s->h, (long)s->submit, (long)s->done, (long)s->rd, (long)s->wr, (long)s->err, (long)s->last_err);
            myos_print(line);
            memset(s, 0, sizeof(*s)); memset(prev[i], 0, sizeof(prev[i]));
            continue;
        }
        if (!any) continue;
        {
            char line[240];
            snprintf(line, sizeof(line), "[NPASYNC] pid %d '%s' h=%p 1 s: submit %ld done %ld (%ld B) rd %ld (%ld B) wr %ld (%ld B) err %ld last 0x%lx pending %ld\n",
                     (int)myos_get_pid(), s->name, s->h, (long)(cur[0] - prev[i][0]), (long)(cur[1] - prev[i][1]), (long)(cur[2] - prev[i][2]),
                     (long)(cur[3] - prev[i][3]), (long)(cur[4] - prev[i][4]), (long)(cur[5] - prev[i][5]), (long)(cur[6] - prev[i][6]),
                     (long)(cur[7] - prev[i][7]), (long)s->last_err, (long)(s->submit - s->done));
            myos_print(line);
        }
        for (int k = 0; k < 8; k++) prev[i][k] = cur[k];
    }
}

static NTSTATUS mailslot_status(int64_t r);
static void npipe_async_read_finish(npipe_async_ctx_t *c)
{
    myos_npipe_track_t *track;
    NTSTATUS status;
    int n = 0;

    track = get_npipe_track((HANDLE)(intptr_t)c->nt_handle);
    if (c->cancel || !track || track->endpoint_id != c->endpoint_id) { status = STATUS_CANCELLED; goto done; }
    if (c->mail) {
        int64_t r = c->late ? -4 : myos_mailslot(MYOS_MAILSLOT_TAKE, (uintptr_t)c->endpoint_id, c->buffer, c->length, 0);
        if (r == -4 && !c->late) {        /* somebody else was faster: it goes on waiting */
            npipe_pending_lock_acquire();
            c->claimed = 0;
            npipe_pending_lock_release();
            return;
        }
        status = mailslot_status(r);
        n = r > 0 ? (int)r : 0;
    } else if (!c->length) {              /* zero-byte read: npipe_zero_read_status */
        status = npipe_zero_read_status((HANDLE)(intptr_t)c->nt_handle, c->endpoint_id);
        if (status == STATUS_PENDING) status = STATUS_SUCCESS;   /* woken while connected: the caller peeks */
    } else {
        status = ntdll_npipe_read(c->endpoint_id, c->buffer, c->length, &n);
    }
    npipe_rlog_add((uintptr_t)c->nt_handle, n, (int)c->length, c->buffer);
    track = get_npipe_track((HANDLE)(intptr_t)c->nt_handle);
done:
    NPSTAT_ADD((HANDLE)(intptr_t)c->nt_handle, done, 1);
    NPSTAT_ADD((HANDLE)(intptr_t)c->nt_handle, done_bytes, n);
    if (status != STATUS_SUCCESS) NPSTAT_ERR((HANDLE)(intptr_t)c->nt_handle, status);
    npipe_trace("async-read-done", (HANDLE)(intptr_t)c->nt_handle, c->endpoint_id, (unsigned)c->length, n, (unsigned)status);
    /* event/APC/IOSB via the common path (track may be NULL after CloseHandle),
     * completion packet via the port captured when the read was issued */
    npipe_complete_io(NULL, c->event, c->apc, c->apc_ctx, c->iosb, status, (ULONG_PTR)n, 0, c->origin_tid);
    if (!c->event) npipe_signal(track, c->endpoint_id, 1);
    if (c->port && c->apc_ctx) {
        extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
        NtSetIoCompletion(c->port, c->key, (ULONG_PTR)c->apc_ctx, status, (ULONG)n);
    }
    /* off the list only now: a cancel waits until the completion is written (the caller may
     * free its OVERLAPPED as soon as CancelIo / CloseHandle returns) */
    npipe_pending_remove(c);
    myos_free(c);
}

/* Wait until the pipe of a pending read is readable, then complete it.
 * Used only by the blocking fallback workers. */
static void npipe_async_read_run(npipe_async_ctx_t *c)
{
    myos_npipe_info_t info;

    for (;;) {
        int rc = myos_wait_single(c->nt_handle, 100);
        myos_npipe_track_t *track = get_npipe_track((HANDLE)(intptr_t)c->nt_handle);
        if (c->cancel || !track || track->endpoint_id != c->endpoint_id) break;
        if (rc == 0) break;                       /* readable (data or EOF) */
        if (rc != -1) break;                      /* error: let the read report it */
        if (c->deadline && myos_timer_get_monotonic_us() >= c->deadline) { c->late = 1; break; }
        memset(&info, 0, sizeof(info));
        if (myos_npipe_query(c->endpoint_id, &info) < 0) break;
        if (info.read_data_available || (info.pipe_configuration & MYOS_NPIPE_CONFIG_EMPTY) ||
            info.state == MYOS_NPIPE_STATE_CLOSING || info.state == MYOS_NPIPE_STATE_DISCONNECTED) break;
    }
    npipe_async_read_finish(c);
}

/* ---- Poller for asynchronous pipe reads ----------------------------------
 * History: one thread per pending read was far too expensive (kernel task,
 * TEB, stack, win32srv reply queue each), then a pool of 16 long-lived
 * workers each *blocked* on one pipe.  With Firefox the parent keeps a
 * pending overlapped read on every IPC pipe of every child (main channel,
 * background channel, ...), so all workers were parked on idle pipes and a
 * newly issued read (the next ReadFile after a 4 KB chunk of a bigger IPC
 * message) waited until *some other* pipe got traffic.  Document bytes
 * reached the content process in ~60 s steps and www.cadkas.com took five
 * minutes to paint.
 *
 * Now a single poller thread waits on ALL pending pipe handles at once with
 * WaitForMultipleObjects semantics (named-pipe handles are signalled when
 * readable) and completes whichever read became possible; worker threads
 * remain only as a fallback when more reads are pending than one wait can
 * cover. */
#define NPIPE_WORKERS_MAX 8
#define NPIPE_POLL_MAX 256
static volatile int npipe_workers;
static volatile int npipe_workers_idle;
static volatile int npipe_poller_started;
/* Each auto-reset event has one class of consumer. A writer must not consume
 * the poller's notification that a newly submitted read belongs in its wait set. */
static int npipe_read_event = -1;
static int npipe_read_handle = -1;
static int npipe_worker_event = -1;

static void npipe_poller_thread(void *arg)
{
    static int handles[NPIPE_POLL_MAX + 1];
    static npipe_async_ctx_t *ctxs[NPIPE_POLL_MAX + 1];
    int from = 0;               /* more reads on their way than one wait takes: they take turns */
    (void)arg;
    for (;;) {
        int n = 1, i;
        uint64_t now = myos_timer_get_monotonic_us(), next = 0;     /* when the first read's time is over */
        handles[0] = npipe_read_handle;
        ctxs[0] = NULL;
        npipe_pending_lock_acquire();
        if (from >= NPIPE_PENDING_MAX) from = 0;
        for (i = from; i < NPIPE_PENDING_MAX && n <= NPIPE_POLL_MAX; i++) {
            npipe_async_ctx_t *c = npipe_pending[i];
            if (!c || c->claimed || c->is_write) continue;
            if (c->deadline && now >= c->deadline) c->late = 1;
            else if (c->deadline && (!next || c->deadline < next)) next = c->deadline;
            if (c->cancel || c->late || myos_handle_get_type(c->nt_handle) < 0) {
                /* cancelled, too late or handle already closed: complete right away */
                c->claimed = 1;
                npipe_pending_lock_release();
                npipe_async_read_finish(c);
                npipe_pending_lock_acquire();
                i = -1;            /* table changed: rescan */
                n = 1;
                from = 0;
                continue;
            }
            handles[n] = c->nt_handle;
            ctxs[n] = c;
            n++;
        }
        npipe_pending_lock_release();
        int turns = from || n > NPIPE_POLL_MAX;
        from = n > NPIPE_POLL_MAX ? i : 0;

        int most = turns ? 5 : 200;
        if (next && next < now + (uint64_t)most * 1000) most = (int)((next - now + 999) / 1000);
        int rc = myos_wait_multiple(handles, n, 0, most);
        npipe_stats_tick();
        if (rc == -2) {
            /* One of them cannot be waited for (a pipe that is gone): its read ends now, with the error.  It must not hold up the reads of all the
             * others - until 2026-12-26 it did, for ever. */
            for (i = 1; i < n && myos_wait_single(handles[i], 0) != -2; i++) ;
            if (i == n) { myos_sleep(1); continue; }       /* closed meanwhile: look again */
            rc = i;
        }
        if (rc <= 0) continue;                     /* timeout or work event: rescan */
        if (rc >= n) continue;

        /* ctxs[rc] was captured before the wait: a pool worker may have
         * completed and FREED that context meanwhile (npipe_async_read_finish
         * -> myos_free).  Touching it (c->claimed) was a use-after-free, and
         * when the block had been recycled for a new read the poller completed
         * the wrong request: a second completion for an already finished
         * ReadFile re-delivered Chromium's reused input buffer and corrupted
         * the IPC stream (Firefox content process: "File handle not found in
         * message").  Only claim a context that is still registered. */
        npipe_async_ctx_t *c = ctxs[rc];
        int mine = 0;
        npipe_pending_lock_acquire();
        for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
            if (npipe_pending[i] == c) {
                if (!c->claimed) { c = npipe_claim_first(c->nt_handle, 0); mine = 1; }
                break;
            }
        }
        npipe_pending_lock_release();
        if (!mine) continue;
        /* Somebody may have consumed the data meanwhile (a synchronous read
         * on the same handle): only finish when the pipe is still readable. */
        if (!c->cancel && myos_wait_single(c->nt_handle, 0) == -1) {
            npipe_pending_lock_acquire();
            c->claimed = 0;
            npipe_pending_lock_release();
            continue;
        }
        npipe_async_read_finish(c);
    }
}

static npipe_async_ctx_t *npipe_claim_pending(int want_write)
{
    npipe_async_ctx_t *c = NULL;
    npipe_pending_lock_acquire();
    for (int i = 0; i < NPIPE_PENDING_MAX; i++) {
        if (npipe_pending[i] && !npipe_pending[i]->claimed &&
            (npipe_pending[i]->is_write ? 1 : 0) == (want_write ? 1 : 0)) {
            c = npipe_pending[i];
            c->claimed = 1;
            break;
        }
    }
    npipe_pending_lock_release();
    return c;
}

/* Asynchronous WRITE: an overlapped pipe write that does not fit into the
 * pipe buffer must not block the caller.  Chromium's IPC channel (Firefox
 * parent <-> content) has ONE I/O thread per process that both reads and
 * writes its pipes through a completion port; when both sides pushed a big
 * message at the same time, both I/O threads sat in a blocking NPIPE_WRITE
 * (64 KB kernel buffer full) and nobody read - YouTube's consent page froze
 * the browser ("Deine Auswahl wird gespeichert", ARM Mac 2026-10-25).  Like
 * wineserver, the write returns STATUS_PENDING and a worker finishes it. */
static void npipe_async_write_run(npipe_async_ctx_t *c)
{
    myos_npipe_track_t *track = get_npipe_track((HANDLE)(intptr_t)c->nt_handle);
    NTSTATUS status;
    int n = 0;

    if (c->cancel || !track || track->endpoint_id != c->endpoint_id) status = STATUS_CANCELLED;
    else {
        /* chunked: never sit in a kernel write that can only end when the
         * peer reads; poll the free space instead so a stuck transfer can be
         * cancelled and is reported with the pipe name */
        unsigned int done = 0, idle_ms = 0, last_quota = 0, stall = 0;
        int messages = 0;
        status = STATUS_SUCCESS;
        while (done < c->length) {
            myos_npipe_info_t info;
            unsigned int chunk;
            int w;
            if (c->cancel) { status = STATUS_CANCELLED; break; }
            memset(&info, 0, sizeof(info));
            if (myos_npipe_query(c->endpoint_id, &info) < 0 ||
                info.state == MYOS_NPIPE_STATE_CLOSING || info.state == MYOS_NPIPE_STATE_DISCONNECTED) {
                status = map_npipe_write_failure(c->endpoint_id);
                break;
            }
            chunk = info.write_quota_available;
            messages = info.pipe_type != 0;
            if (!chunk) {
                myos_sleep(1);
                if (++idle_ms % 5000 == 0) {
                    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
                    extern void myos_print(const char *s);
                    char line[200];
                    _snprintf(line, sizeof(line), "[NPIPE-AW] stuck %us pid=%d ep=%d '%s' len=%u done=%u (peer does not read)\n",
                              idle_ms / 1000, myos_get_pid(), c->endpoint_id, track->name, (unsigned)c->length, done);
                    myos_print(line);
                }
                continue;
            }
            idle_ms = 0;
            {
                /* one write = one piece for the reader as long as it fits into the
                 * pipe buffer (64 KB): wait for the room instead of handing over the
                 * part that fits now.  rpcrt4 reads an RPC fragment with a single
                 * read; a short one ended the connection and with it the context
                 * handles ("no context handle found", error 1726).  If the room does
                 * not grow for half a second the part goes out after all. */
                unsigned int need = c->length - done;
                if (need > 65536) need = 65536;
                if (chunk < need) {
                    if (chunk != last_quota) { last_quota = chunk; stall = 0; }
                    if (messages || ++stall < 50) { myos_sleep(1); continue; }
                }
                stall = 0; last_quota = 0;
            }
            if (chunk > c->length - done) chunk = c->length - done;
            w = messages ? myos_npipe_write_part(c->endpoint_id, (const char *)c->buffer + done, (int)chunk, c->length - done - chunk)
                         : myos_npipe_write(c->endpoint_id, (const char *)c->buffer + done, (int)chunk);
            if (w < 0) { status = map_npipe_write_failure(c->endpoint_id); break; }
            done += (unsigned int)w;
        }
        if (messages && done && done < c->length) myos_npipe_write_part(c->endpoint_id, NULL, 0, 0);      /* given up in the middle: the message ends here */
        n = (int)done;
    }
    NPSTAT_ADD((HANDLE)(intptr_t)c->nt_handle, wr, 1);
    NPSTAT_ADD((HANDLE)(intptr_t)c->nt_handle, wr_bytes, n);
    if (status != STATUS_SUCCESS) NPSTAT_ERR((HANDLE)(intptr_t)c->nt_handle, status);
    npipe_trace("async-write-done", (HANDLE)(intptr_t)c->nt_handle, c->endpoint_id, (unsigned)c->length, n, (unsigned)status);
    npipe_complete_io(NULL, c->event, c->apc, c->apc_ctx, c->iosb, status, (ULONG_PTR)n, 0, c->origin_tid);
    if (!c->event) npipe_signal(track, c->endpoint_id, 1);
    if (c->port && c->apc_ctx) {
        extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
        NtSetIoCompletion(c->port, c->key, (ULONG_PTR)c->apc_ctx, status, (ULONG)n);
    }
    npipe_pending_remove(c);           /* after the completion: a cancel waits for it */
    myos_free(c);
}

static void npipe_worker_thread(void *arg)
{
    (void)arg;
    for (;;) {
        npipe_async_ctx_t *c = npipe_claim_pending(1);
        if (!c && !npipe_poller_started) c = npipe_claim_pending(0);
        if (!c) {
            __sync_fetch_and_add(&npipe_workers_idle, 1);
            myos_event_wait(npipe_worker_event, 200);
            __sync_fetch_and_sub(&npipe_workers_idle, 1);
            continue;
        }
        if (c->is_write) npipe_async_write_run(c);
        else npipe_async_read_run(c);
    }
}

/* Registers the context and makes sure a worker will pick it up.
 * Returns 0 on success; on failure the context is unregistered again. */
/* the pipe of the service manager: "...svcctl" */
static int npipe_name_is_svcctl(const char *name)
{
    static const char want[] = "svcctl";
    int n = 0, i;
    while (name[n]) n++;
    if (n < 6) return 0;
    for (i = 0; i < 6; i++)
    {
        char ch = name[n - 6 + i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
        if (ch != want[i]) return 0;
    }
    return 1;
}

/* is a service manager going to appear (shipped and not switched off)? */
static int npipe_services_expected(void)
{
    static int known = -1;
    if (known < 0)
    {
        const char *off = myos_getenv("MYOS_NO_SERVICES");
        known = (!(off && off[0] == '1') && myos_file_size("C:/WINDOWS/SYSTEM32/services.exe") > 0) ? 1 : 0;
    }
    return known;
}

/* the other threads of the process were ended: one of them may have held the lock of the list */
void ntdll_npipe_others_gone(void) { npipe_pending_lock_release(); }

static int npipe_submit_async(npipe_async_ctx_t *c, myos_npipe_track_t *track)
{
    extern int ntdll_is_last_thread(void);
    int wake_event, slot;

    if (ntdll_is_last_thread()) {
        /* DLL_PROCESS_DETACH: the poller and the workers are gone, and a new thread would not live either.  The request is carried out here; the
         * caller finds its event set.  (combase takes the servers of a program back at rpcss when the process ends: every program with a
         * registered local server waited for that answer until the kernel ended it 30 s later - WhatsApp, 2026-12-29.) */
        npipe_signal(track, c->endpoint_id, 0);
        if (c->is_write) npipe_async_write_run(c);
        else npipe_async_read_run(c);
        return 0;
    }
    /* Publish the request only after its consumer exists. Cancellation or an
     * immediate completion may free c as soon as the lock is released. */
    npipe_pending_lock_acquire();
    for (slot = 0; slot < NPIPE_PENDING_MAX; slot++)
        if (!npipe_pending[slot]) break;
    if (slot == NPIPE_PENDING_MAX && !npipe_pending_grow()) goto fail;

    if (!c->is_write && !npipe_poller_started) {
        if (npipe_read_event < 0) npipe_read_event = myos_event_create(0, 0);
        if (npipe_read_event >= 0 && npipe_read_handle < 0)
            npipe_read_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, npipe_read_event);
        if (npipe_read_handle >= 0 && myos_thread_create(npipe_poller_thread, NULL, 64 * 1024) >= 0)
            npipe_poller_started = 1;
    }
    if (!c->is_write && npipe_poller_started) {
        wake_event = npipe_read_event;
    } else {
        /* Writes and reads without a poller use the blocking worker pool. */
        if (npipe_worker_event < 0) npipe_worker_event = myos_event_create(0, 0);
        if (npipe_worker_event < 0) goto fail;
        if (!npipe_workers_idle && npipe_workers < NPIPE_WORKERS_MAX &&
            myos_thread_create(npipe_worker_thread, NULL, 64 * 1024) >= 0)
            npipe_workers++;
        if (!npipe_workers) goto fail;
        wake_event = npipe_worker_event;
    }
    if (!c->is_write) NPSTAT_ADD((HANDLE)(intptr_t)c->nt_handle, submit, 1);
    c->claimed = 0;
    c->seq = ++npipe_pending_seq;
    npipe_signal(track, c->endpoint_id, 0);
    npipe_pending[slot] = c;
    npipe_pending_lock_release();
    myos_event_set(wake_event);
    return 0;

fail:
    npipe_pending_lock_release();
    return -1;
}

int ntdll_get_named_pipe_completion(HANDLE handle, HANDLE *port, ULONG_PTR *key)
{
    myos_npipe_track_t *track = get_npipe_track(handle);
    if (!track || !track->completion_port) return -1;
    if (port) *port = track->completion_port;
    if (key) *key = track->completion_key;
    return 0;
}

/* Post a completion packet for an operation that finished on another path
 * (FSCTL_PIPE_LISTEN helper in ntdll_myos_stubs.c). */
void ntdll_named_pipe_post_completion(HANDLE handle, PVOID apc_ctx, NTSTATUS status, ULONG_PTR information)
{
    extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
    myos_npipe_track_t *track = get_npipe_track(handle);
    if (!track || !track->completion_port || !apc_ctx) return;
    NtSetIoCompletion(track->completion_port, track->completion_key, (ULONG_PTR)apc_ctx, status, (ULONG)information);
}

/* FileAccessInformation reports the GRANTED access, generic rights mapped to the file rights the
 * way the I/O manager maps them (Windows never shows GENERIC_*).  An inherited pipe handle is
 * registered with GENERIC_READ | GENERIC_WRITE and CreatePipe opens its ends with GENERIC_READ /
 * GENERIC_WRITE: the MSYS2 runtime (Git Bash) decides an fd's open mode from FILE_READ_DATA /
 * FILE_WRITE_DATA in this mask, saw neither and made stdout/stderr read-only - every write of bash
 * failed (echo: rc 1, no output at all). */
static ACCESS_MASK map_file_generic_access(ACCESS_MASK a)
{
    if (a & 0x80000000u) a |= 0x120089u;          /* GENERIC_READ    -> FILE_GENERIC_READ */
    if (a & 0x40000000u) a |= 0x120116u;          /* GENERIC_WRITE   -> FILE_GENERIC_WRITE */
    if (a & 0x20000000u) a |= 0x1200A0u;          /* GENERIC_EXECUTE -> FILE_GENERIC_EXECUTE */
    if (a & 0x10000000u) a |= 0x1F01FFu;          /* GENERIC_ALL     -> FILE_ALL_ACCESS */
    if (a & 0x02000000u) a |= 0x1F01FFu;          /* MAXIMUM_ALLOWED */
    return a & ~0xF2000000u;
}

/* may this pipe handle read (1) / write (2)?  Windows checks the access a handle was opened with at every
 * operation: programs tell the two ends of a pipe apart by the refusal. */
int ntdll_named_pipe_may(HANDLE handle, ACCESS_MASK right)
{
    myos_npipe_track_t *track = get_npipe_track(handle);
    return !track || (map_file_generic_access(track->desired_access) & right);
}

static NTSTATUS map_npipe_io_failure(int endpoint_id, NTSTATUS fallback)
{
    myos_npipe_info_t info;
    int rc;
    memset(&info, 0, sizeof(info));
    rc = myos_npipe_query(endpoint_id, &info);
    if (rc == -3) return STATUS_PIPE_DISCONNECTED;          /* a client whose server has disconnected it (DisconnectNamedPipe) */
    if (rc < 0)
        /* The kernel no longer counts this end as part of a connection, the other side is
         * gone - for a read or write that is a broken pipe, not ERROR_GEN_FAILURE: Git for Windows'
         * console thread (winansi.c) ignores other errors and reads again, for ever, and git's exit
         * handler waits for that thread (git ls-remote / clone hung with stdout on the console). */
        return fallback == STATUS_UNSUCCESSFUL ? STATUS_PIPE_BROKEN : fallback;

    switch (info.state) {
    case MYOS_NPIPE_STATE_LISTENING:
        return STATUS_PIPE_LISTENING;
    case MYOS_NPIPE_STATE_CLOSING:
        return STATUS_PIPE_BROKEN;
    case MYOS_NPIPE_STATE_DISCONNECTED:
        return STATUS_PIPE_DISCONNECTED;
    default:
        /* still "connected" but the kernel refused the read or write: the other end closed its
         * handle (its channel is gone) - Windows reports ERROR_BROKEN_PIPE there.  Git's clone
         * hung in the winansi loop above this way after the server end was closed. */
        return fallback == STATUS_UNSUCCESSFUL ? STATUS_PIPE_BROKEN : fallback;
    }
}

/* Whoever writes to a pipe nobody can read any more hears "is being closed" (ERROR_NO_DATA), whoever reads "has ended" (ERROR_BROKEN_PIPE). */
static NTSTATUS map_npipe_write_failure(int endpoint_id)
{
    NTSTATUS status = map_npipe_io_failure(endpoint_id, STATUS_UNSUCCESSFUL);
    return status == STATUS_PIPE_BROKEN ? (NTSTATUS)0xC00000B1L /* STATUS_PIPE_CLOSING */ : status;
}

/* A zero-byte read on a pipe end - libuv (Node's child_process, VS Code ...) waits for data with one
 * and peeks afterwards: Windows ends it with success and 0 bytes as soon as data is there, with an
 * error only when the pipe is broken or not connected.  Reading 0 bytes returned 0 and that was
 * reported as STATUS_PIPE_BROKEN at the child's first write: libuv took it for the end of the
 * output, which was lost.  STATUS_PENDING = connected, nothing to read yet. */
static NTSTATUS npipe_zero_read_status(HANDLE handle, int endpoint_id)
{
    myos_npipe_info_t info;

    memset(&info, 0, sizeof(info));
    if (myos_npipe_query(endpoint_id, &info) < 0)
        return map_npipe_io_failure(endpoint_id, STATUS_UNSUCCESSFUL);
    if (info.pipe_configuration & MYOS_NPIPE_CONFIG_EMPTY) {        /* an empty message: this read takes it */
        myos_npipe_read_ex(endpoint_id, NULL, 0, NULL);
        return STATUS_SUCCESS;
    }
    if (info.read_data_available)
        return info.read_mode ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;     /* a message, and no room for any of it */
    if (info.state != MYOS_NPIPE_STATE_CONNECTED)
        return map_npipe_io_failure(endpoint_id, STATUS_UNSUCCESSFUL);
    if (myos_wait_single((int)(intptr_t)handle, 0) == 0) {          /* readable */
        memset(&info, 0, sizeof(info));
        if (myos_npipe_query(endpoint_id, &info) == 0 && (info.read_data_available || (info.pipe_configuration & MYOS_NPIPE_CONFIG_EMPTY)))
            return npipe_zero_read_status(handle, endpoint_id);
        return STATUS_PIPE_BROKEN;                                  /* without data: the writers are gone */
    }
    return STATUS_PENDING;
}

/* One read of an end of a named pipe.  A message that found no room in the buffer ends with a warning (ERROR_MORE_DATA),
 * its rest stays in the pipe; an empty message is a read of 0 bytes that succeeds. */
NTSTATUS ntdll_npipe_read(int endpoint_id, void *buffer, ULONG length, int *bytes)
{
    uint32_t more = 0;
    int n = myos_npipe_read_ex(endpoint_id, buffer, (int)length, &more);
    *bytes = n > 0 ? n : 0;
    if (n < 0) return map_npipe_io_failure(endpoint_id, n == -2 ? STATUS_PIPE_BROKEN : STATUS_UNSUCCESSFUL);
    return more ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
}

void ntdll_register_named_pipe_handle(HANDLE handle, int endpoint_id,
                                      ACCESS_MASK desired_access, ULONG share_access,
                                      ULONG create_options, ULONG read_mode,
                                      ULONG completion_mode, const char *name)
{
    int id = nt_handle_to_tracked_npipe(handle);
    if (id < 0) return;
    if (!ensure_npipe_track_capacity((size_t)id)) return;

    myos_npipe_tracks[id].used = 1;
    myos_npipe_tracks[id].endpoint_id = endpoint_id;
    myos_npipe_tracks[id].desired_access = desired_access;
    myos_npipe_tracks[id].share_access = share_access;
    myos_npipe_tracks[id].create_options = create_options;
    myos_npipe_tracks[id].read_mode = read_mode;
    myos_npipe_tracks[id].completion_mode = completion_mode;
    if (name) {
        strncpy(myos_npipe_tracks[id].name, name, sizeof(myos_npipe_tracks[id].name) - 1);
        myos_npipe_tracks[id].name[sizeof(myos_npipe_tracks[id].name) - 1] = '\0';
    } else {
        myos_npipe_tracks[id].name[0] = '\0';
    }
}

void ntdll_unregister_named_pipe_handle(HANDLE handle)
{
    int id = nt_handle_to_tracked_npipe(handle);
    if (id < 0) return;
    npipe_trace("close", handle, (id < (int)myos_npipe_track_capacity) ? myos_npipe_tracks[id].endpoint_id : -1, 0, 0, 0);
    ntdll_named_pipe_cancel_io(handle, 0, NULL);
    if ((size_t)id >= myos_npipe_track_capacity) return;
    memset(&myos_npipe_tracks[id], 0, sizeof(myos_npipe_tracks[id]));
}
/* The close of a pipe handle.  The record under its number and the requests on it go before the kernel
 * closes the handle; a request a worker sits in (a write the peer does not take) only ends by the close
 * and is waited for behind it. */
static int npipe_close_handle(HANDLE handle)
{
    extern int ntdll_named_pipe_listen_end(HANDLE handle, int tid, void *iosb, NTSTATUS why);
    int id = nt_handle_to_tracked_npipe(handle), busy = 0, rc;
    LONG waiting = 0;

    npipe_trace("close", handle, id >= 0 && id < (int)myos_npipe_track_capacity ? myos_npipe_tracks[id].endpoint_id : -1, 0, 0, 0);
    npipe_cancel_begin(handle, 0, NULL, STATUS_PIPE_BROKEN, &busy);
    /* The wait for a client ends here as well, and before the pipe goes.  It ended when its helper thread noticed that the pipe was gone and
     * wrote "disconnected" into an OVERLAPPED that had been freed: Mozilla's crash helper closes such a pipe for every process it starts,
     * Thunderbird found the number in a list of its sandbox (2026-12-25). */
    ntdll_named_pipe_listen_end(handle, 0, NULL, STATUS_PIPE_BROKEN);
    ntdll_myos_forget_handle_security(handle);
    if (id >= 0 && (size_t)id < myos_npipe_track_capacity) {
        waiting = myos_npipe_tracks[id].wait_event;
        memset(&myos_npipe_tracks[id], 0, sizeof(myos_npipe_tracks[id]));
    }
    if (waiting) {              /* who still waits for the handle hears that it is over */
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent((HANDLE)(intptr_t)waiting, NULL);
        myos_handle_close((int)waiting);
    }
    rc = myos_handle_close((int)(intptr_t)handle);
    if (busy) npipe_cancel_wait(handle, 0, NULL);
    return rc;
}

int ntdll_get_named_pipe_handle_info(HANDLE handle, int *endpoint_id,
                                     ULONG *read_mode, ULONG *completion_mode)
{
    myos_npipe_track_t *track = get_npipe_track(handle);
    if (!track) return -1;
    if (endpoint_id) *endpoint_id = track->endpoint_id;
    if (read_mode) *read_mode = track->read_mode;
    if (completion_mode) *completion_mode = track->completion_mode;
    return 0;
}

int ntdll_is_pipe_device_handle(HANDLE handle)
{
    return (intptr_t)myos_nth_canon(handle) == MYOS_NT_PIPE_DEVICE_HANDLE;   /* tag bits (A4 step 3) */
}

/* The NUL device ("nul", \??\NUL, \Device\Null): one pseudo handle that means the same in every
 * process (like the console handles), so inherited and duplicated copies work too.  Reads end at
 * once, writes swallow everything.  Git opens /dev/null (= "nul") at every start and died with
 * "could not open '/dev/null' for reading and writing" while NtCreateFile looked for a file "nul". */
#define MYOS_NT_NUL_HANDLE (0xFFE0 << 2)   /* compact 0xFFE0 (A4 step 2) */
int ntdll_is_nul_handle(HANDLE handle)
{
    return (intptr_t)myos_nth_canon(handle) == MYOS_NT_NUL_HANDLE;   /* tag bits (A4 step 3) */
}

static NTSTATUS iosb_return(PIO_STATUS_BLOCK iosb, NTSTATUS status, uintptr_t information);

static NTSTATUS nul_io(PIO_STATUS_BLOCK iosb, HANDLE event, NTSTATUS status, ULONG_PTR info)
{
    extern NTSTATUS __stdcall NtSetEvent(void *, void *);
    NTSTATUS st = iosb_return(iosb, status, info);
    if (event) NtSetEvent(event, NULL);
    return st;
}

/* FileStandardInformation (5, 24 bytes: AllocationSize, EndOfFile, NumberOfLinks, DeletePending,
 * Directory), FilePositionInformation (14, 8), FileModeInformation (16, 4), FileAccessInformation
 * (8, 4), FileAlignmentInformation (17, 4); everything else is no request for a device */
static NTSTATUS nul_query_information(PIO_STATUS_BLOCK iosb, PVOID info, ULONG length, int cls)
{
    ULONG need;
    switch (cls) {
    case 5:  need = 24; break;
    case 14: need = 8; break;
    case 16: case 8: case 17: need = 4; break;
    default: return iosb_return(iosb, (NTSTATUS)0xC0000010 /* STATUS_INVALID_DEVICE_REQUEST */, 0);
    }
    if (!info || length < need) return iosb_return(iosb, (NTSTATUS)0xC0000004 /* STATUS_INFO_LENGTH_MISMATCH */, 0);
    memset(info, 0, need);
    if (cls == 5) *(ULONG *)((char *)info + 16) = 1;                 /* NumberOfLinks */
    else if (cls == 16) *(ULONG *)info = 0x20;                        /* FILE_SYNCHRONOUS_IO_NONALERT */
    else if (cls == 8) *(ULONG *)info = 0x120089 | 0x120116;          /* FILE_GENERIC_READ | FILE_GENERIC_WRITE */
    return iosb_return(iosb, STATUS_SUCCESS, need);
}

void ntdll_update_named_pipe_handle_modes(HANDLE handle, ULONG read_mode, ULONG completion_mode)
{
    myos_npipe_track_t *track = get_npipe_track(handle);
    if (!track) return;
    track->read_mode = read_mode;
    track->completion_mode = completion_mode;
}

static HANDLE myos_fd_to_nt_handle(int fd)
{
    if (MYOS_IPC_HDR_TRACE && fd == 1)
    {
        extern void myos_print(const char *s);
        char fl[128];
        snprintf(fl, sizeof(fl), "[FD1] pid=%d wrap fd=1 caller=%p\n", myos_get_pid(), __builtin_return_address(0));
        myos_print(fl);
    }
    if (fd < 0 || fd >= (int)MYOS_NTH_FILE_FDS) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_make(MYOS_NT_FILE_HANDLE_BASE, (uint32_t)fd);   /* 0x10000 + (fd << 2) */
}

HANDLE ntdll_wrap_fd_handle(int fd)
{
    return myos_fd_to_nt_handle(fd);
}

static int nt_handle_to_myos_fd(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NT_FILE_HANDLE_BASE, MYOS_NTH_FILE_FDS);   /* tag bits ignored */
}

int ntdll_get_fd_from_handle(HANDLE handle)
{
    return nt_handle_to_myos_fd(handle);
}

static int nt_handle_to_myos_section(HANDLE handle)
{
    return myos_nth_section_id(handle);   /* a section or its read-only alias */
}

static HANDLE myos_dir_to_nt_handle(int index)
{
    if (index < 0 || index >= (int)MYOS_NTH_FSDIR_SLOTS) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_make(MYOS_NTH_FSDIR_BASE, (uint32_t)index);
}

int nt_handle_to_myos_dir(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NTH_FSDIR_BASE, MYOS_NTH_FSDIR_SLOTS);
}

/* NtQueryObject(ObjectBasicInformation).GrantedAccess of a file, directory or pipe handle
 * (ntdll_myos_misc.c): what FileAccessInformation reports, generic rights mapped.  It said 0.
 * 0 = not such a handle. */
int ntdll_myos_file_granted_access(HANDLE handle, ACCESS_MASK *access)
{
    myos_npipe_track_t *np = get_npipe_track(handle);
    myos_file_track_t *track;
    int id;

    if (np) { *access = map_file_generic_access(np->desired_access); return 1; }
    id = nt_handle_to_myos_dir(handle);
    if (myos_dir_handle_valid(id)) { *access = map_file_generic_access(myos_dir_handles[id].desired_access); return 1; }
    id = nt_handle_to_myos_fd(handle);
    if (id >= 0 && (track = get_file_track(id)) != NULL) { *access = map_file_generic_access(track->desired_access); return 1; }
    return 0;
}

int ntdll_get_dir_handle_path(HANDLE handle, char *out, size_t out_len)
{
    int dir_id = nt_handle_to_myos_dir(handle);
    if (!out || !out_len || !myos_dir_handle_valid(dir_id)) return -1;
    strncpy(out, myos_dir_handles[dir_id].path, out_len - 1);
    out[out_len - 1] = '\0';
    return 0;
}

int ntdll_get_file_handle_path(HANDLE handle, char *out, size_t out_len)
{
    extern void ntdll_file_track_adopt(int fd);
    int fd = nt_handle_to_myos_fd(handle);
    myos_file_track_t *track = get_file_track(fd);

    if (!track) { ntdll_file_track_adopt(fd); track = get_file_track(fd); }
    if (!out || !out_len || !track || !track->path[0]) return -1;
    strncpy(out, track->path, out_len - 1);
    out[out_len - 1] = '\0';
    return 0;
}

/* File descriptors and directory cursors have NT handles in ntdll's own
 * ranges. Named pipes already have entries in the native handle table. */
uint32_t ntdll_snapshot_file_handles(uint32_t *out, uint32_t capacity)
{
    uint32_t count = 0;
    while (__sync_lock_test_and_set(&track_grow_lock, 1))
        myos_task_yield();

    for (size_t i = 0; i < myos_file_track_capacity && (!out || count < capacity); ++i) {
        if (!__atomic_load_n(&myos_file_tracks[i].used, __ATOMIC_RELAXED)) continue;
        if (out) out[count] = (uint32_t)(uintptr_t)myos_nth_make(MYOS_NTH_FILE_BASE, (uint32_t)i);
        count++;
    }
    for (size_t i = 0; i < myos_dir_handle_capacity && (!out || count < capacity); ++i) {
        if (!__atomic_load_n(&myos_dir_handles[i].used, __ATOMIC_RELAXED)) continue;
        if (out) out[count] = (uint32_t)(uintptr_t)myos_dir_to_nt_handle((int)i);
        count++;
    }
    __sync_lock_release(&track_grow_lock);
    return count;
}

static NTSTATUS iosb_return(PIO_STATUS_BLOCK iosb, NTSTATUS status, uintptr_t information)
{
    if (iosb) {
        iosb->Status = status;
        iosb->Information = information;
    }
    return status;
}

static int path_is_absolute(const char *path)
{
    return path &&
           (path[0] == '\\' || path[0] == '/' ||
            (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
             path[1] == ':'));
}

static void normalize_slashes(char *path)
{
    if (!path) return;
    for (int i = 0; path[i]; i++) {
        if (path[i] == '/') path[i] = '\\';
    }
}

static void trim_trailing_slashes(char *path)
{
    size_t len;

    if (!path) return;
    len = strlen(path);
    while (len > 1 && (path[len - 1] == '\\' || path[len - 1] == '/')) {
        if (len == 3 && path[1] == ':') break;
        path[--len] = '\0';
    }
}

static int join_paths(char *out, size_t out_len, const char *base, const char *child)
{
    size_t base_len;
    size_t pos = 0;

    if (!out || !out_len || !base || !child) return -1;
    base_len = strlen(base);
    if (base_len + strlen(child) + 2 > out_len) return -1;

    strncpy(out, base, out_len - 1);
    out[out_len - 1] = '\0';
    normalize_slashes(out);
    trim_trailing_slashes(out);
    pos = strlen(out);
    if (pos && out[pos - 1] != '\\') out[pos++] = '\\';
    out[pos] = '\0';
    strncat(out, child, out_len - pos - 1);
    normalize_slashes(out);
    trim_trailing_slashes(out);
    return 0;
}

static int myos_path_to_query_name(const char *path, char *out, size_t out_len)
{
    const char *src = path;
    size_t pos = 0;

    if (!path || !out || out_len < 2) return -1;
    if (((src[0] >= 'A' && src[0] <= 'Z') || (src[0] >= 'a' && src[0] <= 'z')) && src[1] == ':')
        src += 2;
    if (*src != '\\' && *src != '/') out[pos++] = '\\';
    while (*src && pos < out_len - 1) {
        char c = *src++;
        out[pos++] = (c == '/') ? '\\' : c;
    }
    out[pos] = '\0';
    trim_trailing_slashes(out);
    if (!out[0]) {
        out[0] = '\\';
        out[1] = '\0';
    }
    return 0;
}

static uint64_t stable_name_id(const char *path)
{
    uint64_t hash = 1469598103934665603ULL;

    if (!path) return 0;
    for (size_t i = 0; path[i]; i++) {
        unsigned char c = (unsigned char)path[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

/* Is drive `letter` an NTFS volume (myos_volume_info)?  Cached per letter for a second: a letter only
 * gets another volume when one is mounted, ejected or formatted. */
static char volume_letter_from_path(const char *path);
static int volume_fs_type(char letter)
{
    static volatile unsigned char fs_cache[26];        /* fs_type + 1, 0 = not asked yet */
    static volatile ULONG fs_cache_at[26];
    int i = (letter >= 'a' && letter <= 'z') ? letter - 'a' : letter - 'A';
    ULONG now = (ULONG)myos_uptime();
    myos_volume_info_t vi;

    if (i < 0 || i >= 26) return 0;
    if (!fs_cache[i] || (ULONG)(now - fs_cache_at[i]) > 100) {
        fs_cache[i] = (unsigned char)((myos_volume_info(letter, &vi) == 0 ? vi.fs_type : 0) + 1);
        fs_cache_at[i] = now;
    }
    return fs_cache[i] - 1;
}
static int volume_is_ntfs(char letter) { return volume_fs_type(letter) == 2; }
static int volume_is_disc(char letter) { return volume_fs_type(letter) == 5; }

/* The index of a file - FileInternalInformation.IndexNumber, the FileId of FileStatInformation and of
 * the directory classes; one value everywhere, Cygwin's inode numbers and Rust's same_file compare
 * them.  On NTFS as on Windows the file reference: the MFT record number, which every hard link of the file shares (rustup tells its
 * proxies from rustup.exe that way), with the record's sequence number on top - a new file in the record of a deleted one has another
 * number (2026-12-24; Dropbox and other programs that keep folders in step recognize files by it).  FAT32 and exFAT have no
 * record numbers: a hash of the path. */
static uint64_t file_index_for_path(const char *path)
{
    myos_path_stat_t st;

    if (!path || !path[0]) return 0;
    if (volume_is_ntfs(volume_letter_from_path(path)) && myos_path_stat_cached(path, &st) == 0 && st.fi.first_cluster)
        return (uint64_t)st.fi.first_cluster | (uint64_t)(st.flags >> 16) << 48;
    return stable_name_id(path);
}

void ntdll_dir_trace(const char *op, HANDLE h, const char *path, const char *detail);
int ntdll_dir_trace_on(void);
static ULONG get_path_attributes(const char *path, ULONG fallback);
static int object_attributes_to_myos_path(const OBJECT_ATTRIBUTES *attr, char *out, size_t out_len);
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#endif

/* FILE_OPEN_BY_FILE_ID: the name is the file's number (8 bytes, or 16 = FILE_ID_128), relative to any handle of the volume or behind the volume's
 * name.  Until 2026-12-24 the number was taken for a name.  Makes `out` the same request by path. */
static NTSTATUS file_by_id(POBJECT_ATTRIBUTES oa, OBJECT_ATTRIBUTES *out, UNICODE_STRING *name, WCHAR *w, int cap)
{
    const UNICODE_STRING *n = oa ? oa->ObjectName : NULL;
    uint64_t id[2] = { 0, 0 };
    char path[1024];
    ULONG len = n ? n->Length : 0;
    int r, k;

    path[0] = 0;
    if (!n || !n->Buffer || len < 8) r = -4;
    else {
        if (oa->RootDirectory) {
            if (len != 8 && len != 16) return STATUS_INVALID_PARAMETER;
            memcpy(id, n->Buffer, len);
            if (ntdll_get_dir_handle_path(oa->RootDirectory, path, sizeof(path)) < 0) ntdll_get_file_handle_path(oa->RootDirectory, path, sizeof(path));
        } else {
            OBJECT_ATTRIBUTES v = *oa;
            UNICODE_STRING vn = *n;
            ULONG tail = len > 8 && n->Buffer[(len - 8) / 2 - 1] == '\\' ? 8 : len > 16 && n->Buffer[(len - 16) / 2 - 1] == '\\' ? 16 : 0;
            if (!tail) return STATUS_INVALID_PARAMETER;
            memcpy(id, (const char *)n->Buffer + len - tail, tail);
            vn.Length = vn.MaximumLength = (USHORT)(len - tail);
            v.ObjectName = &vn;
            if (object_attributes_to_myos_path(&v, path, sizeof(path)) < 0) path[0] = 0;
        }
        r = id[1] ? -1 : path[0] && path[1] == ':' ? myos_paths_by_id(path[0], id[0], path, sizeof(path)) : -4;
    }
    if (ntdll_dir_trace_on()) {
        char d[160];
        snprintf(d, sizeof(d), "length %lu number %08lx%08lx%08lx%08lx root %p -> %d", (unsigned long)len, (unsigned long)(id[1] >> 32), (unsigned long)id[1], (unsigned long)(id[0] >> 32), (unsigned long)id[0],
                 oa ? oa->RootDirectory : NULL, r);
        ntdll_dir_trace("by-number", oa ? oa->RootDirectory : NULL, r > 0 ? path : NULL, d);
    }
    if (r == -3) return STATUS_ACCESS_DENIED;
    if (r <= 0 || !path[0]) return STATUS_INVALID_PARAMETER;           /* Windows: also for the number of an earlier file */
    w[0] = '\\'; w[1] = '?'; w[2] = '?'; w[3] = '\\';
    k = myos_utf8_to_wide(path, (int)strlen(path), w + 4, cap - 5);
    w[4 + k] = 0;
    name->Buffer = w; name->Length = (USHORT)((4 + k) * 2); name->MaximumLength = name->Length + 2;
    *out = *oa;
    out->RootDirectory = NULL;
    out->ObjectName = name;
    return STATUS_SUCCESS;
}

/* FSCTL_READ_FILE_USN_DATA: a USN_RECORD_V2 of the file (no journal: no number, time and reason in it, as on a Windows volume without one) */
NTSTATUS ntdll_file_usn_data(HANDLE h, void *out, ULONG cap, ULONG_PTR *info)
{
    char path[512], up[512];
    WCHAR w[260];
    unsigned char *o = (unsigned char *)out;
    const char *leaf;
    int k;
    ULONG len;
    uint64_t id;
    ULONG at = FILE_ATTRIBUTE_NORMAL;

    *info = 0;
    if (ntdll_get_dir_handle_path(h, path, sizeof(path)) < 0 && ntdll_get_file_handle_path(h, path, sizeof(path)) < 0) return STATUS_INVALID_DEVICE_REQUEST;
    if (!volume_is_ntfs(volume_letter_from_path(path))) return STATUS_INVALID_DEVICE_REQUEST;
    leaf = path;
    for (const char *p = path; *p; p++) if (*p == '\\') leaf = p + 1;
    memcpy(up, path, (size_t)(leaf - path));
    up[leaf - path] = 0;
    if (leaf - path > 3) up[leaf - path - 1] = 0;
    k = *leaf ? myos_utf8_to_wide(leaf, (int)strlen(leaf), w, 259) : (w[0] = '.', 1);
    len = (60 + (ULONG)k * 2 + 7) & ~7u;
    if (!o || cap < 60) return STATUS_BUFFER_TOO_SMALL;
    if (cap < len) return STATUS_BUFFER_OVERFLOW;
    memset(o, 0, len);
    *(uint32_t *)(void *)o = len;
    *(uint16_t *)(void *)(o + 4) = 2;
    id = file_index_for_path(path); memcpy(o + 8, &id, 8);
    id = file_index_for_path(*leaf ? up : path); memcpy(o + 16, &id, 8);
    at = get_path_attributes(path, FILE_ATTRIBUTE_NORMAL);
    memcpy(o + 52, &at, 4);
    *(uint16_t *)(void *)(o + 56) = (uint16_t)(k * 2);
    *(uint16_t *)(void *)(o + 58) = 60;
    memcpy(o + 60, w, (size_t)k * 2);
    *info = len;
    return STATUS_SUCCESS;
}

/* FileStandardInformation.NumberOfLinks: the names of a file, counted by the kernel on NTFS
 * (ntfs_link_count); 1 for folders and on FAT32 / exFAT (no hard links there, like on Windows). */
static ULONG file_links_for_path(const char *path)
{
    myos_file_info_t fi;

    if (!path || !path[0] || !volume_is_ntfs(volume_letter_from_path(path))) return 1;
    if (myos_file_info(path, &fi) != 0 || (fi.attrib & 0x10) || fi.nlink < 1) return 1;
    return fi.nlink;
}

/* Size of the file at `path` (64-bit; myos_file_size is an int and turns
 * negative at 2 GB), or -1 when it does not exist. */
static LONGLONG path_size64(const char *path)
{
    myos_file_info_t fi;
    if (myos_file_info(path, &fi) != 0) return -1;
    return (LONGLONG)(((uint64_t)fi.size_hi << 32) | fi.file_size);
}

static int get_fd_size(int fd, LONGLONG *size_out)
{
    uint64_t size = 0;

    if (!size_out) return -1;
    if (myos_fsize64(fd, &size) < 0) return -1;
    *size_out = (LONGLONG)size;
    return 0;
}

static ULONG myos_attr_to_file_attributes(uint8_t attr, ULONG fallback)
{
    ULONG nt_attr = 0;

    if (attr & 0x01) nt_attr |= FILE_ATTRIBUTE_READONLY;
    if (attr & 0x02) nt_attr |= FILE_ATTRIBUTE_HIDDEN;
    if (attr & 0x04) nt_attr |= FILE_ATTRIBUTE_SYSTEM;
    if (attr & 0x10) nt_attr |= FILE_ATTRIBUTE_DIRECTORY;
    if (attr & 0x20) nt_attr |= FILE_ATTRIBUTE_ARCHIVE;
    if (attr & 0x40) nt_attr |= 0x400;                  /* FILE_ATTRIBUTE_REPARSE_POINT (MYOS_ATTR_REPARSE) */
    if (attr & 0x80) nt_attr |= 0x200;                  /* FILE_ATTRIBUTE_SPARSE_FILE */

    if (!nt_attr) return fallback ? fallback : FILE_ATTRIBUTE_NORMAL;           /* NORMAL = none, never beside another one */
    return nt_attr;
}

/* What myos_path_stat knows about a path as Windows' attributes: the DOS byte and, in bits 8..15 of the flags, those it has no room for.
 * Until 2026-12-24 a program could set "not indexed", "pinned", "offline" ... and never found them again: Dropbox marks its folders that way and
 * wrote its desktop.ini for ever. */
static ULONG stat_to_file_attributes(const myos_path_stat_t *st, ULONG fallback)
{
    static const ULONG more[8] = { 0x100 /* TEMPORARY */, 0x1000 /* OFFLINE */, 0x2000 /* NOT_CONTENT_INDEXED */, 0x20000 /* NO_SCRUB_DATA */,
        0x80000 /* PINNED */, 0x100000 /* UNPINNED */, 0x800 /* COMPRESSED */, 0x4000 /* ENCRYPTED */ };
    ULONG a = myos_attr_to_file_attributes(st->fi.attrib, 0), i;

    for (i = 0; i < 8; i++) if (st->flags & (1u << (8 + i))) a |= more[i];
    if (a != FILE_ATTRIBUTE_NORMAL) a &= ~FILE_ATTRIBUTE_NORMAL;
    return a == FILE_ATTRIBUTE_NORMAL && fallback ? fallback : a;
}

static uint8_t nt_file_attributes_to_myos(ULONG file_attributes, int is_directory)
{
    uint8_t attr = is_directory ? 0x10 : 0x20;

    if (file_attributes & FILE_ATTRIBUTE_READONLY) attr |= 0x01;
    if (file_attributes & FILE_ATTRIBUTE_HIDDEN) attr |= 0x02;
    if (file_attributes & FILE_ATTRIBUTE_SYSTEM) attr |= 0x04;
    if ((file_attributes & FILE_ATTRIBUTE_ARCHIVE) && !is_directory) attr |= 0x20;
    if (is_directory) attr |= 0x10;
    return attr;
}

static ULONG get_path_attributes(const char *path, ULONG fallback)
{
    myos_path_stat_t st;

    if (path && myos_path_stat_cached(path, &st) == 0) return stat_to_file_attributes(&st, fallback);
    return fallback;
}

/* SetFileAttributes: exactly these from now on (the kernel leaves out what a program cannot set) */
static NTSTATUS set_path_attributes(const char *path, ULONG attributes, int is_directory)
{
    uint64_t io[2] = { attributes, 0 };
    int r = myos_file_ctl(-1, MYOS_FILE_SET_ATTRS, io, (uint64_t *)(void *)(uintptr_t)path, (uint32_t)strlen(path) + 1);

    if (r == -2) return STATUS_INVALID_PARAMETER;                               /* a temporary folder */
    if (r < 0 && myos_get_last_error() != MYOS_ERR_ACCESS_DENIED)                /* a kernel that does not know it */
        r = myos_set_attrib(path, nt_file_attributes_to_myos(attributes, is_directory));
    return r < 0 ? STATUS_ACCESS_DENIED : STATUS_SUCCESS;
}

/* CreateFile's attributes come on top of what a new file has (archive, and what it takes from its folder) or an overwritten one had */
static void maybe_apply_created_file_attributes(const char *path, ULONG file_attributes, int is_directory)
{
    ULONG now, add = file_attributes & (is_directory ? 0x1027 : 0x1127);          /* read-only, hidden, system, archive, temporary, offline */

    if (!path || !add) return;
    now = get_path_attributes(path, 0);
    if ((now & add) != add) set_path_attributes(path, (now & ~FILE_ATTRIBUTE_NORMAL) | add, is_directory);
}

/* ---- reparse points (symbolic links, junctions; NTFS) ----------------------------------------
 * The kernel walks through folder links on the way of a path; a link as the last component is
 * the link itself (attribute 0x40).  Windows follows that one too unless the open says
 * FILE_OPEN_REPARSE_POINT: NtCreateFile resolves it here, by the link's own text. */
#ifndef STATUS_NOT_A_REPARSE_POINT
#define STATUS_NOT_A_REPARSE_POINT ((NTSTATUS)0xC0000275)
#endif
#ifndef STATUS_IO_REPARSE_DATA_INVALID
#define STATUS_IO_REPARSE_DATA_INVALID ((NTSTATUS)0xC0000278)
#endif
#ifndef STATUS_DISK_FULL
#define STATUS_DISK_FULL ((NTSTATUS)0xC000007F)
#endif
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010)
#endif
static ULONG myos_path_reparse_tag(const char *path)
{
    uint8_t rb[4096];
    int n = path ? myos_reparse_ctl(path, MYOS_REPARSE_GET, rb, sizeof(rb)) : -1;
    if (n < 8) return 0;
    if (n > (int)sizeof(rb)) return 0x80000000u;         /* too long to read here: some reparse point */
    return (ULONG)rb[0] | (ULONG)rb[1] << 8 | (ULONG)rb[2] << 16 | (ULONG)rb[3] << 24;
}

static void myos_path_squeeze_dots(char *p)              /* "a\b\..\c" -> "a\c", "a\.\b" -> "a\b" */
{
    char *root = (p[0] && p[1] == ':') ? p + 2 : p, *r, *w;
    if (*root == '\\') root++;
    r = w = root;
    while (*r) {
        char *seg = r; size_t len;
        while (*r && *r != '\\') r++;
        len = (size_t)(r - seg);
        if (*r == '\\') r++;
        if (len == 1 && seg[0] == '.') continue;
        if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            if (w > root) { w--; while (w > root && w[-1] != '\\') w--; }
            continue;
        }
        if (len == 0) continue;
        memmove(w, seg, len); w += len;
        if (*r || r[-1] == '\\') *w++ = '\\';
    }
    if (w > root && w[-1] == '\\') w--;
    *w = 0;
}

/* 1 = `path` named a symbolic link / junction and now names its target (repeated up to 16 times) */
static int myos_follow_final_link(char *path, size_t cap)
{
    int followed = 0;
    for (int depth = 0; depth < 16; depth++) {
        uint8_t attr = 0, rb[4096];
        char t[520];
        int n, hdr, so, sl, relative, k = 0;
        ULONG tag;
        if (myos_get_attrib(path, &attr) < 0 || !(attr & 0x40)) break;
        n = myos_reparse_ctl(path, MYOS_REPARSE_GET, rb, sizeof(rb));
        if (n < 16 || n > (int)sizeof(rb)) break;
        tag = (ULONG)rb[0] | (ULONG)rb[1] << 8 | (ULONG)rb[2] << 16 | (ULONG)rb[3] << 24;
        hdr = tag == 0xA000000Cu ? 20 : tag == 0xA0000003u || tag == 0x8000001Bu ? 16 : 0;
        if (!hdr || n < hdr) break;                       /* another kind of reparse point: the file itself */
        so = rb[8] | rb[9] << 8; sl = rb[10] | rb[11] << 8;
        if (tag == 0x8000001Bu) {                         /* a command of a package: its family, its program, the file - each with a NUL (Windows opens only the last one, when it starts a program) */
            int at = 12, z = 0;
            for (; at + 1 < n && z < 2; at += 2) z += !(rb[at] | rb[at + 1]);
            for (sl = 0; at + sl + 1 < n && (rb[at + sl] | rb[at + sl + 1]); ) sl += 2;
            if (!sl) break;
            so = at - 16;
        }
        relative = tag == 0xA000000Cu && (rb[16] & 1);
        if (hdr + so + sl > n) break;
        if (relative) {                                   /* relative to the folder the link is in */
            size_t dl = strlen(path);
            while (dl && path[dl - 1] != '\\' && path[dl - 1] != '/') dl--;
            if (dl >= sizeof(t) - 8) break;
            memcpy(t, path, dl); k = (int)dl;
        }
        for (int i = 0; i + 1 < sl && k < (int)sizeof(t) - 4; i += 2) {      /* UTF-16 -> UTF-8 */
            ULONG ch = (ULONG)rb[hdr + so + i] | (ULONG)rb[hdr + so + i + 1] << 8;
            if (ch == '/') ch = '\\';
            if (ch < 0x80) t[k++] = (char)ch;
            else if (ch < 0x800) { t[k++] = (char)(0xC0 | (ch >> 6)); t[k++] = (char)(0x80 | (ch & 0x3F)); }
            else { t[k++] = (char)(0xE0 | (ch >> 12)); t[k++] = (char)(0x80 | ((ch >> 6) & 0x3F)); t[k++] = (char)(0x80 | (ch & 0x3F)); }
        }
        t[k] = 0;
        {
            const char *p = t;
            if (!relative && p[0] == '\\' && p[1] == '?' && p[2] == '?' && p[3] == '\\') p += 4;
            if (!relative && !(p[0] && p[1] == ':')) break;           /* a volume name, a device: not followed */
            if (relative && t[0] == '\\' && path[0] && path[1] == ':') {   /* "\x": root of the link's drive */
                char tmp[520];
                if (strlen(t) + 3 >= sizeof(tmp)) break;
                tmp[0] = path[0]; tmp[1] = ':'; strcpy(tmp + 2, t);
                strcpy(t, tmp); p = t;
            }
            if (strlen(p) >= cap) break;
            memmove(path, p, strlen(p) + 1);
        }
        myos_path_squeeze_dots(path);
        followed = 1;
    }
    return followed;
}

/* FSCTL_SET / GET / DELETE_REPARSE_POINT on a file or folder handle (NtFsControlFile).
 * STATUS_INVALID_DEVICE_REQUEST: the volume keeps no reparse points (FAT32, exFAT). */
NTSTATUS ntdll_file_reparse_fsctl(HANDLE h, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, ULONG_PTR *info)
{
    int fd = nt_handle_to_myos_fd(h), dir = nt_handle_to_myos_dir(h), n;
    const char *path = NULL;
    *info = 0;
    if (fd >= 0) { myos_file_track_t *track = get_file_track(fd); if (track && track->path[0]) path = track->path; }
    else if (myos_dir_handle_valid(dir)) path = myos_dir_handles[dir].path;
    if (!path) return STATUS_INVALID_HANDLE;
    switch (code) {
    case 0x000900A4:                                                   /* FSCTL_SET_REPARSE_POINT */
        if (!in || in_len < 8) return STATUS_IO_REPARSE_DATA_INVALID;
        n = myos_reparse_ctl(path, MYOS_REPARSE_SET, in, in_len);
        if (n == 0) return STATUS_SUCCESS;
        {
            extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
            static LONG logged;
            if (__sync_add_and_fetch(&logged, 1) <= 8) {
                char line[420];
                _snprintf(line, sizeof(line) - 1, "[REPARSE] pid %d: setting a reparse point of %lu bytes on '%s' failed (%d)\n",
                          (int)myos_get_pid(), (unsigned long)in_len, path, n);
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }
        if (n == -2) return STATUS_DISK_FULL;                          /* no room in the file's record */
        return STATUS_INVALID_DEVICE_REQUEST;
    case 0x000900A8:                                                   /* FSCTL_GET_REPARSE_POINT */
        n = myos_reparse_ctl(path, MYOS_REPARSE_GET, out, out ? (out_len > 16384 ? 16384 : out_len) : 0);   /* the kernel takes 16 KB (the largest reparse buffer); callers pass more */
        if (n < 0) return STATUS_NOT_A_REPARSE_POINT;
        if (!out || (ULONG)n > out_len) return STATUS_BUFFER_TOO_SMALL;
        *info = (ULONG_PTR)n;
        return STATUS_SUCCESS;
    case 0x000900AC:                                                   /* FSCTL_DELETE_REPARSE_POINT */
        n = myos_reparse_ctl(path, MYOS_REPARSE_DELETE, NULL, 0);
        return n == 0 ? STATUS_SUCCESS : n == -3 ? STATUS_NOT_A_REPARSE_POINT : STATUS_INVALID_DEVICE_REQUEST;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

static uint8_t desired_access_to_mode(ACCESS_MASK desired_access)
{
    if (desired_access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA |
                          FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | DELETE))
        return FMODE_READWRITE;
    return FMODE_READ;
}

static int access_requests_read(ACCESS_MASK desired_access)
{
    return !!(desired_access & (GENERIC_READ | FILE_READ_DATA | FILE_READ_EA |
                                FILE_READ_ATTRIBUTES | FILE_EXECUTE));
}

static int access_requests_write(ACCESS_MASK desired_access)
{
    return !!(desired_access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA |
                                FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES));
}

enum myos_createfile_failure_kind {
    MYOS_CREATEFILE_FAILURE_NONE = 0,
    MYOS_CREATEFILE_FAILURE_OPEN_READ,
    MYOS_CREATEFILE_FAILURE_OPEN_WRITE
};

static int myos_last_createfile_failure_kind;

static void note_createfile_name_not_found_for_debug(ULONG create_disposition,
                                                     ACCESS_MASK desired_access)
{
    if (create_disposition != FILE_OPEN && create_disposition != FILE_OVERWRITE)
    {
        myos_last_createfile_failure_kind = MYOS_CREATEFILE_FAILURE_NONE;
        return;
    }

    if (access_requests_write(desired_access) && !access_requests_read(desired_access))
        myos_last_createfile_failure_kind = MYOS_CREATEFILE_FAILURE_OPEN_WRITE;
    else
        myos_last_createfile_failure_kind = MYOS_CREATEFILE_FAILURE_OPEN_READ;
}

const char *ntdll_consume_createfile_debug_failure_message(void)
{
    int kind = myos_last_createfile_failure_kind;
    myos_last_createfile_failure_kind = MYOS_CREATEFILE_FAILURE_NONE;

    switch (kind)
    {
        case MYOS_CREATEFILE_FAILURE_OPEN_READ:
            return "Unable to open file for reading";
        case MYOS_CREATEFILE_FAILURE_OPEN_WRITE:
            return "Unable to open file for writing";
        default:
            return NULL;
    }
}

static int access_requests_delete(ACCESS_MASK desired_access)
{
    return !!(desired_access & DELETE);
}

/* Windows' share rules (IoCheckShareAccess): only data access takes part - read = READ_DATA /
 * EXECUTE (= LIST_DIRECTORY / TRAVERSE on a directory), write = WRITE_DATA / APPEND_DATA,
 * delete = DELETE, generic rights mapped.  An open without any of them (SYNCHRONIZE, attributes,
 * EAs, READ_CONTROL) neither checks the others nor constrains them.  kernelbase opens the root
 * with SYNCHRONIZE and share 0 for GetVolumeInformation / GetDriveType / GetDiskFreeSpaceEx:
 * counting attributes as read made every one of them fail with a sharing violation against the
 * current-directory handle (2026-11-20). */
#ifndef MAXIMUM_ALLOWED
#define MAXIMUM_ALLOWED 0x02000000
#endif
#ifndef GENERIC_EXECUTE
#define GENERIC_EXECUTE 0x20000000
#endif
#ifndef GENERIC_ALL
#define GENERIC_ALL 0x10000000
#endif
static int share_read_access(ACCESS_MASK a)
{
    return !!(a & (FILE_READ_DATA | FILE_EXECUTE | GENERIC_READ | GENERIC_EXECUTE | GENERIC_ALL | MAXIMUM_ALLOWED));
}
static int share_write_access(ACCESS_MASK a)
{
    return !!(a & (FILE_WRITE_DATA | FILE_APPEND_DATA | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED));
}
static int share_delete_access(ACCESS_MASK a)
{
    return !!(a & (DELETE | GENERIC_ALL | MAXIMUM_ALLOWED));
}
static int share_participates(ACCESS_MASK a)
{
    return share_read_access(a) || share_write_access(a) || share_delete_access(a);
}

static int share_allows_requested_access(ULONG share_access, ACCESS_MASK desired_access)
{
    if (share_read_access(desired_access) && !(share_access & FILE_SHARE_READ))
        return 0;
    if (share_write_access(desired_access) && !(share_access & FILE_SHARE_WRITE))
        return 0;
    if (share_delete_access(desired_access) && !(share_access & FILE_SHARE_DELETE))
        return 0;
    return 1;
}

extern WCHAR __stdcall RtlUpcaseUnicodeChar(WCHAR c);
/* the next character of a UTF-8 path, upper case, '/' as '\\' */
static WCHAR path_next_up(const char **p)
{
    unsigned char c = (unsigned char)**p;
    WCHAR w[2];
    int n = 1;
    if (c < 0x80) {
        (*p)++;
        return c == '/' ? '\\' : c >= 'a' && c <= 'z' ? (WCHAR)(c - 32) : c;
    }
    while (n < 4 && ((unsigned char)(*p)[n] & 0xC0) == 0x80) n++;
    if (myos_utf8_to_wide(*p, n, w, 1) < 1) w[0] = c;
    *p += n;
    return RtlUpcaseUnicodeChar(w[0]);
}

static int path_equals_ci(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if ((x >= 0x80 && (x < 0xC2 || x >= 0xF0)) || (y >= 0x80 && (y < 0xC2 || y >= 0xF0))) {     /* beyond 16 bits: no case there */
            if (x != y) return 0;
            a++; b++;
        } else if (path_next_up(&a) != path_next_up(&b)) return 0;
    }
    return *a == *b;
}

static int path_ends_with_ci(const char *path, const char *suffix)
{
    size_t path_len;
    size_t suffix_len;

    if (!path || !suffix) return 0;
    path_len = strlen(path);
    suffix_len = strlen(suffix);
    if (suffix_len > path_len) return 0;
    return path_equals_ci(path + path_len - suffix_len, suffix);
}

static int is_shell32_system_path(const char *path)
{
    return path_equals_ci(path, "C:\\windows\\system32\\shell32.dll");
}

#define MYOS_DESKTOP_INI_NEG_CACHE_SLOTS 64
static char desktop_ini_neg_cache[MYOS_DESKTOP_INI_NEG_CACHE_SLOTS][512];
static unsigned int desktop_ini_neg_cache_next;

static int is_desktop_ini_path(const char *path)
{
    return path_ends_with_ci(path, "\\desktop.ini");
}

static int desktop_ini_neg_cache_contains(const char *path)
{
    if (!path || !is_desktop_ini_path(path)) return 0;
    for (unsigned int i = 0; i < MYOS_DESKTOP_INI_NEG_CACHE_SLOTS; i++)
        if (desktop_ini_neg_cache[i][0] && path_equals_ci(desktop_ini_neg_cache[i], path))
            return 1;
    return 0;
}

static void desktop_ini_neg_cache_add(const char *path)
{
    char *slot;

    if (!path || !is_desktop_ini_path(path)) return;
    if (desktop_ini_neg_cache_contains(path)) return;
    slot = desktop_ini_neg_cache[desktop_ini_neg_cache_next++ % MYOS_DESKTOP_INI_NEG_CACHE_SLOTS];
    strncpy(slot, path, sizeof(desktop_ini_neg_cache[0]) - 1);
    slot[sizeof(desktop_ini_neg_cache[0]) - 1] = '\0';
    normalize_slashes(slot);
    trim_trailing_slashes(slot);
}

typedef struct _MYOS_READ_FILE_CACHE {
    int valid;
    int loading;
    char path[512];
    uint8_t *data;
    uint32_t size;
} myos_read_file_cache_t;

static myos_read_file_cache_t shell32_read_cache;

static int ensure_shell32_read_cache(const char *path)
{
    int fd;
    int size;
    uint32_t done = 0;
    uint8_t *data;

    if (!is_shell32_system_path(path)) return 0;
    if (shell32_read_cache.valid &&
        path_equals_ci(shell32_read_cache.path, path))
        return 1;
    if (shell32_read_cache.loading) return 0;

    shell32_read_cache.loading = 1;
    size = myos_file_size(path);
    if (size <= 0) goto fail;
    data = (uint8_t *)myos_alloc((uint32_t)size);
    if (!data) goto fail;

    fd = myos_fopen(path, FMODE_READ);
    if (fd < 0) {
        myos_free(data);
        goto fail;
    }
    while (done < (uint32_t)size) {
        int ret = myos_fread(fd, data + done, (uint32_t)size - done);
        if (ret <= 0) {
            myos_fclose(fd);
            myos_free(data);
            goto fail;
        }
        done += (uint32_t)ret;
    }
    myos_fclose(fd);

    if (shell32_read_cache.data)
        myos_free(shell32_read_cache.data);
    shell32_read_cache.data = data;
    shell32_read_cache.size = (uint32_t)size;
    strncpy(shell32_read_cache.path, path, sizeof(shell32_read_cache.path) - 1);
    shell32_read_cache.path[sizeof(shell32_read_cache.path) - 1] = '\0';
    normalize_slashes(shell32_read_cache.path);
    trim_trailing_slashes(shell32_read_cache.path);
    shell32_read_cache.valid = 1;
    shell32_read_cache.loading = 0;
    DbgPrint("[NTDLL-CACHE] shell32 read cache stored\n");
    return 1;

fail:
    shell32_read_cache.loading = 0;
    return 0;
}

/* The kernel knows who has a FILE open and how (myos_open_ex).  Folder handles are ntdll's own: this looks at the ones of this program. */
static NTSTATUS check_dir_share(const char *path, ACCESS_MASK desired_access, ULONG share_access)
{
    if (!path || !path[0] || !share_participates(desired_access)) return STATUS_SUCCESS;   /* no data access: no share check */
    for (size_t i = 0; i < myos_dir_handle_capacity; i++) {
        myos_dir_handle_t *track = &myos_dir_handles[i];
        if (!track->used || !share_participates(track->desired_access) || !path_equals_ci(path, track->path)) continue;
        if (!share_allows_requested_access(track->share_access, desired_access) ||
            !share_allows_requested_access(share_access, track->desired_access))
            return STATUS_SHARING_VIOLATION;
    }
    return STATUS_SUCCESS;
}

/* MYOS_NTFAIL_TRACE: name the open a new one collides with - the program, and in this one the handle (first 40 of a process) */
static void share_conflict_note(const char *path, ACCESS_MASK desired_access, ULONG share_access, uint32_t pid)
{
    static int on = -1, n;
    char line[700];
    if (on < 0) {
        extern const char *myos_dbgenv(const char *name);
        const char *e = myos_dbgenv("MYOS_NTFAIL_TRACE");
        on = (e && *e == '1');
    }
    if (!on || n >= 40) return;
    n++;
    snprintf(line, sizeof(line), "[SHARE-CONFLICT] pid %u tid %u '%s' wants access 0x%lx share 0x%lx; pid %u has it open\n",
             (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), path, (unsigned long)desired_access, (unsigned long)share_access, (unsigned)pid);
    myos_wine_debug_print(line);
    for (size_t i = 0; pid == (uint32_t)myos_get_pid() && i < myos_file_track_capacity; i++) {
        myos_file_track_t *track = &myos_file_tracks[i];
        if (!track->used || !share_participates(track->desired_access) || !path_equals_ci(path, track->path)) continue;
        snprintf(line, sizeof(line), "[SHARE-CONFLICT]   fd %u with access 0x%lx share 0x%lx options 0x%lx\n", (unsigned)i,
                 (unsigned long)track->desired_access, (unsigned long)track->share_access, (unsigned long)track->create_options);
        myos_wine_debug_print(line);
    }
}

/* MYOS_FILE_TRACE=<part of a path> (environment or C:\MYOS\DEBUG.ENV): every open and close of
 * matching files with thread, access and share mode - who holds a file when a sharing violation
 * comes ("[FTRACE] ..." in the kernel log, first 400 of a process) */
/* FileBasicInformation: a time of -1 holds it still for everything that is done through the handle from now on, a time that is set too, -2 lets go
 * (the last write and the last change; build/apptest/apps/keeptime.c).  0 = no such time (below -2). */
static int held_times_from(const LONGLONG t[4] /* creation, last access, last write, change */, uint8_t *held)
{
    int i;
    for (i = 0; i < 4; i++) if (t[i] < -2) return 0;
    for (i = 2; i < 4; i++) {
        if (t[i] == -1 || t[i] > 0) *held |= (uint8_t)(1 << (i - 2));
        else if (t[i] == -2) *held &= (uint8_t)~(1 << (i - 2));
    }
    return 1;
}
/* what this thread does by name from now on (rename, attributes, access list) leaves these times alone; 0 = no more */
static void hold_times_for_names(unsigned held)
{
    static volatile LONG used;          /* a program that never holds a time makes no system call for it */
    uint64_t bits[2] = { held, 0 };
    if (!held && !used) return;
    used = 1;
    myos_file_ctl(-1, MYOS_FILE_HOLD_TIMES, bits, 0, 0);
}
/* the same around a change ntdll_myos_security.c makes by name for this handle */
int ntdll_file_hold_times(HANDLE h, int on)
{
    int dir = nt_handle_to_myos_dir(h), fd = nt_handle_to_myos_fd(h);
    myos_file_track_t *track = fd >= 0 ? get_file_track(fd) : NULL;
    unsigned held = myos_dir_handle_valid(dir) ? myos_dir_handles[dir].hold_times : track ? track->hold_times : 0;
    if (held) hold_times_for_names(on ? held : 0);
    return held != 0;
}

/* MYOS_FILE_TRACE_TO=<path> beside it: the lines go into PATH.<pid>.log, up to 64 MB (the kernel log takes 64 KB/s and the first few
 * thousand lines - a program that repeats something for ever has used them up before the interesting part) */
static int ftrace_file(void)
{
    static int fd = -2;
    if (fd == -2) {
        extern const char *myos_dbgenv(const char *name);
        const char *e = myos_dbgenv("MYOS_FILE_TRACE_TO");
        char p[300];
        fd = -1;
        if (e && *e && strlen(e) < 260) { snprintf(p, sizeof(p), "%s.%u.log", e, (unsigned)myos_get_pid()); fd = myos_fcreate(p); }
    }
    return fd;
}
static void ftrace_out(const char *line)
{
    static volatile LONG left = 64 << 20;          /* 64 MB: a program that turns in a circle must not fill the disk */
    int fd = ftrace_file();
    if (fd < 0) { myos_wine_debug_print(line); return; }
    if (left > 0 && __sync_sub_and_fetch(&left, (LONG)strlen(line)) > 0) myos_fwrite(fd, (const unsigned char *)line, (unsigned int)strlen(line));
}
static int file_trace_match(const char *path)
{
    static int state = -1, n;
    static char want[64];
    if (state < 0) {
        extern const char *myos_dbgenv(const char *name);
        const char *e = myos_dbgenv("MYOS_FILE_TRACE");
        unsigned k = 0;
        for (; e && e[k] && k < sizeof(want) - 1; k++) want[k] = (e[k] >= 'A' && e[k] <= 'Z') ? e[k] + 32 : e[k];
        want[k] = 0;
        state = want[0] ? 1 : 0;
    }
    if (!state || !path || (n >= 4000 && ftrace_file() < 0)) return 0;
    for (const char *t = path; *t; t++) {
        unsigned k = 0;
        while (want[k] && t[k] && (((t[k] >= 'A' && t[k] <= 'Z') ? t[k] + 32 : t[k]) == want[k])) k++;
        if (!want[k]) { n++; return 1; }
    }
    return 0;
}
static void file_trace_note(const char *what, int fd, const char *path, unsigned long access, unsigned long share, void *caller)
{
    char line[420];
    snprintf(line, sizeof(line), "[FTRACE] t=%lu pid %u tid %u %s fd %d access 0x%lx share 0x%lx caller %p '%s'\n",
             (unsigned long)NtGetTickCount(), (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), what, fd,
             access, share, caller, path ? path : "");
    ftrace_out(line);
}

/* the same for folders: opened, closed, listed, watched ("[FTRACE] ... dir ..."; one word of detail).  A program that goes over a
 * folder again and again shows here what it is told each time. */
void ntdll_dir_trace(const char *op, HANDLE h, const char *path, const char *detail)
{
    static LONG n;
    char p[300], line[700];
    if (!path) { if (ntdll_get_dir_handle_path(h, p, sizeof(p)) < 0 && ntdll_get_file_handle_path(h, p, sizeof(p)) < 0) return; path = p; }
    if (!file_trace_match(path) || (__sync_add_and_fetch(&n, 1) > 3000 && ftrace_file() < 0)) return;
    snprintf(line, sizeof(line), "[FTRACE] t=%lu tid %u dir %s h=%p %s '%s'\n", (unsigned long)NtGetTickCount(), (unsigned)myos_thread_self(), op, h, detail ? detail : "", path);
    ftrace_out(line);
}
int ntdll_dir_trace_on(void)
{
    static int on = -1;
    if (on < 0) { extern const char *myos_dbgenv(const char *name); const char *e = myos_dbgenv("MYOS_FILE_TRACE"); on = (e && *e) ? 1 : 0; }
    return on;
}

static void unregister_file_track(int fd)
{
    if (fd >= 0 && (size_t)fd < myos_file_track_capacity && myos_file_tracks[fd].used &&
        file_trace_match(myos_file_tracks[fd].path))
        file_trace_note("close", fd, myos_file_tracks[fd].path, myos_file_tracks[fd].desired_access,
                        myos_file_tracks[fd].share_access, __builtin_return_address(0));
    if (MYOS_IPC_HDR_TRACE && fd == 1)
    {
        extern void myos_print(const char *s);
        char fl[128];
        snprintf(fl, sizeof(fl), "[FD1] pid=%d close fd=1 caller=%p\n", myos_get_pid(), __builtin_return_address(0));
        myos_print(fl);
    }
    if (fd < 0 || (size_t)fd >= myos_file_track_capacity) return;
    memset(&myos_file_tracks[fd], 0, sizeof(myos_file_tracks[fd]));
}

static myos_file_track_t *get_file_track(int fd)
{
    if (fd < 0 || (size_t)fd >= myos_file_track_capacity) return NULL;
    if (!myos_file_tracks[fd].used) return NULL;
    return &myos_file_tracks[fd];
}

static void maybe_post_file_completion(myos_file_track_t *track, PVOID apc_context,
                                       PIO_STATUS_BLOCK iosb)
{
    extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);

    if (!track || !iosb || !track->completion_port) return;
    if ((track->io_completion_flags & 0x1u) &&
        NT_SUCCESS(iosb->Status))
        return;

    NtSetIoCompletion(track->completion_port, track->completion_key, (ULONG_PTR)apc_context,
                      iosb->Status, (ULONG)iosb->Information);
}

void ntdll_fd_open_note(int fd, void *caller);
static void register_file_track_impl(int fd, const char *path, ACCESS_MASK desired_access,
                                     ULONG share_access, ULONG create_options);
static void fd_last_open(int fd, const char *path, void *caller);
static void register_file_track(int fd, const char *path, ACCESS_MASK desired_access,
                                ULONG share_access, ULONG create_options)
{
    ntdll_fd_open_note(fd, __builtin_return_address(0));
    fd_last_open(fd, path, __builtin_return_address(0));
    if (file_trace_match(path)) file_trace_note("open", fd, path, desired_access, share_access, __builtin_return_address(0));
    register_file_track_impl(fd, path, desired_access, share_access, create_options);
}
static void register_file_track_impl(int fd, const char *path, ACCESS_MASK desired_access,
                                ULONG share_access, ULONG create_options)
{
    myos_file_track_t *track;

    if (fd < 0) return;
    if (!ensure_file_track_capacity((size_t)fd)) return;
    track = &myos_file_tracks[fd];
    memset(track, 0, sizeof(*track));
    track->used = 1;
    track->desired_access = desired_access;
    track->share_access = share_access;
    track->create_options = create_options;
    track->delete_on_close = !!(create_options & FILE_DELETE_ON_CLOSE);
    track->read_cache_candidate = path && is_shell32_system_path(path) &&
                                  !access_requests_write(desired_access) &&
                                  !access_requests_delete(desired_access);
    track->read_cache_pos = 0;
    {
        static volatile LONG next_file_object;
        track->file_object = (uint32_t)__sync_add_and_fetch(&next_file_object, 1);
    }
    if (path) {
        strncpy(track->path, path, sizeof(track->path) - 1);
        track->path[sizeof(track->path) - 1] = '\0';
        normalize_slashes(track->path);
        trim_trailing_slashes(track->path);
    }
}

/* NtDuplicateObject of a file handle inside this process.  The copy is another handle to the same open
 * file: it answers every query like the source (path, file index, access), which it did not while it
 * had no record - GetFileInformationByHandle of the copy named another file than the source.  Outlook's
 * store layer (MSPST32) depends on it: every opener after the first takes the first opener's read/write
 * handle with DuplicateHandle, compares its file identity with its own read-only open and gave up with
 * "file in use" (0x80040802) - no mail was ever synchronised.  Probe build/apptest/apps/dupfile.c.
 *
 * ntdll_file_dup_allowed: a copy cannot have write access its source lacks (Windows: ACCESS_DENIED;
 * the same store layer proves a handle's write access by asking for a GENERIC_WRITE copy).
 * ntdll_file_dup_track: the copy's record.  Delete-on-close stays with the source handle. */
void ntdll_file_track_adopt(int fd);
int ntdll_file_dup_allowed(int src_fd, ACCESS_MASK desired_access, ULONG options)
{
    myos_file_track_t *src = (ntdll_file_track_adopt(src_fd), get_file_track(src_fd));
    if (!src || (options & 0x2 /* DUPLICATE_SAME_ACCESS */)) return 1;
    if ((desired_access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)) &&
        !(src->desired_access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA)))
        return 0;
    return 1;
}

void ntdll_file_dup_track(int src_fd, int dst_fd, ACCESS_MASK desired_access, ULONG options)
{
    myos_file_track_t *src = (ntdll_file_track_adopt(src_fd), get_file_track(src_fd));
    char path[sizeof(src->path)];
    ACCESS_MASK access;
    ULONG share, create_options;
    uint32_t file_object;

    if (!src || dst_fd < 0 || dst_fd == src_fd) return;
    file_object = src->file_object;
    /* copied out first: registering may grow the table the source record lives in */
    memcpy(path, src->path, sizeof(path));
    path[sizeof(path) - 1] = '\0';
    access = ((options & 0x2 /* DUPLICATE_SAME_ACCESS */) || !desired_access) ? src->desired_access : desired_access;
    share = src->share_access;
    create_options = src->create_options & ~(ULONG)FILE_DELETE_ON_CLOSE;
    if (file_trace_match(path)) file_trace_note("dup", dst_fd, path, access, share, __builtin_return_address(0));
    register_file_track_impl(dst_fd, path, access, share, create_options);
    {   /* the copy is the same open file: locks taken through either handle are one set */
        myos_file_track_t *dst = get_file_track(dst_fd);
        if (dst && file_object) dst->file_object = file_object;
    }
}

/* A file handle this process did not open itself - copied out of another process (DuplicateHandle with
 * a foreign source, or pushed into this process by its owner) or inherited at process creation - has
 * no record here.  The kernel knows the path the file was opened with and the open mode
 * (myos_file_fdinfo): the record is made from that at the handle's first query, so the handle names
 * the same file as in the process that opened it.  Access comes from the open mode; the share mode
 * and the create options of the original open are not known (all sharing, synchronous). */
void ntdll_file_track_adopt(int fd)
{
    extern int myos_file_fdinfo(int fd, void *buf, uint32_t cap);
    struct { uint32_t mode; uint32_t len; char path[1024]; } info;
    ACCESS_MASK access;

    if (fd < 0) return;
    if ((size_t)fd < myos_file_track_capacity && myos_file_tracks[fd].used) return;
    info.mode = 0; info.len = 0; info.path[0] = 0;
    if (myos_file_fdinfo(fd, &info, sizeof(info)) <= 0 || !info.path[0]) return;
    info.path[sizeof(info.path) - 1] = 0;
    access = 0x00100000 /* SYNCHRONIZE */ | FILE_READ_ATTRIBUTES | GENERIC_READ;
    if (info.mode != 0 /* FMODE_READ */) access |= GENERIC_WRITE;
    if (file_trace_match(info.path))
        file_trace_note("adopt", fd, info.path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        __builtin_return_address(0));
    register_file_track_impl(fd, info.path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
}

#if defined(__x86_64__) && !defined(MYOS_ARM64EC)
static void netfx_mscoree_redirect(char *out, size_t out_len);
#endif
#if defined(MYOS_HAS_WOW64) && defined(__x86_64__) && !defined(MYOS_ARM64EC)
/* A 32-bit program with the Intel GPU driver running: the two OpenGL DLLs of the 32-bit system
 * directory (in a virtual machine with 3D: only the second one, as for 64-bit programs) come from
 * C:\WINDOWS\SYSWOW64\IRIS\ (Mesa iris, build/mesa_iris; the GPU calls go through
 * ntdll_myos_wow64_unix.c) instead of the 32-bit llvmpipe.  The 32-bit loader is upstream Wine and
 * looks in the program's own folder first, so a program's own opengl32.dll still wins - the same rule
 * as the 64-bit loader's SYSTEM32\IRIS step (loader.c search_dll_file).  MYOS_GL=soft keeps llvmpipe. */
static void iris_wow64_redirect(char *out, size_t out_len)
{
    static const char dir[] = "C:\\WINDOWS\\SYSWOW64\\";
    static const char *const names[] = { "OPENGL32.DLL", "LIBGALLIUM_WGL.DLL" };
    extern int myos_iris_selected(void), myos_gpu_library(void);
    extern int myos_wow64_is_process(void);
    char cand[512];
    size_t i, j, k;
    int fd;

    for (i = 0; dir[i]; i++) {
        char a = out[i];
        if (a >= 'a' && a <= 'z') a -= 32;
        if (a != dir[i]) return;
    }
    for (k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
        const char *n = names[k];
        for (j = 0; n[j]; j++) {
            char a = out[i + j];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a != n[j]) break;
        }
        if (!n[j] && !out[i + j]) break;
    }
    if (k == sizeof(names) / sizeof(names[0]) || !myos_wow64_is_process() || !(k ? myos_gpu_library() : myos_iris_selected())) return;
    snprintf(cand, sizeof(cand), "C:\\WINDOWS\\SYSWOW64\\IRIS\\%s", out + i);
    if ((fd = myos_fopen(cand, 0)) < 0) return;
    myos_fclose(fd);
    strncpy(out, cand, out_len - 1);
    out[out_len - 1] = '\0';
}
#endif

#if defined(__x86_64__) && !defined(MYOS_ARM64EC)
/* Which runtime runs .NET Framework programs.  Wine's mscoree.dll starts Wine Mono; Microsoft's own
 * mscoree.dll starts the real .NET Framework 4.8 when it is installed (the command "netfx48" puts
 * Microsoft's file into <system directory>\NETFX\ and leaves Wine's in place).  An open of
 * SYSTEM32\mscoree.dll / mscorees.dll (or the SYSWOW64 ones) is answered with the file in NETFX
 * when that exists and this process is to use the framework:
 *   MYOS_CLR=mono | netfx in the environment, else C:\MYOS\DOTNET.CFG:
 *     clr=mono | netfx        the default (without the line: netfx when it is installed)
 *     mono=PROGRAM.EXE        this program runs on Mono
 *     netfx=PROGRAM.EXE       this program runs on the framework
 * Decided once per process. */
static int myos_netfx_selected(void)
{
    static int state = -1;
    if (state < 0) {
        extern const char *myos_getenv(const char *name);
        const char *e = myos_getenv("MYOS_CLR");
        int want = 1;
        if (e && e[0]) {
            want = !(e[0] == 'm' || e[0] == 'M');
        } else {
            static unsigned char cfg[1024];
            char exe[260], *base = exe, *line, *end, *q;
            int n = myos_read_file("C:\\MYOS\\DOTNET.CFG", cfg, sizeof(cfg) - 1);
            exe[0] = 0;
            if (myos_task_exe_path((uint32_t)myos_get_pid(), exe, sizeof(exe)) != 0) exe[0] = 0;
            for (q = exe; *q; q++) if (*q == '\\' || *q == '/') base = q + 1;
            if (n > 0) {
                cfg[n] = 0;
                for (line = (char *)cfg; *line; line = end) {
                    for (end = line; *end && *end != '\n'; end++) ;
                    if (*end) *end++ = 0;
                    for (q = line; *q; q++) if (*q == '\r' || *q == ' ') *q = 0;
                    if (!_stricmp(line, "clr=mono")) want = 0;
                    else if (!_stricmp(line, "clr=netfx")) want = 1;
                }
                /* the program's own line wins over the default, wherever it stands */
                for (line = (char *)cfg; line < (char *)cfg + n; line += strlen(line) + 1) {
                    if (!_strnicmp(line, "mono=", 5) && base[0] && !_stricmp(line + 5, base)) want = 0;
                    else if (!_strnicmp(line, "netfx=", 6) && base[0] && !_stricmp(line + 6, base)) want = 1;
                }
            }
        }
        state = want;
    }
    return state;
}

static void netfx_mscoree_redirect(char *out, size_t out_len)
{
    static const char *const dirs[] = { "C:\\WINDOWS\\SYSTEM32\\", "C:\\WINDOWS\\SYSWOW64\\" };
    static const char *const names[] = { "MSCOREE.DLL", "MSCOREES.DLL" };
    char cand[512];
    size_t d, k, i, j;
    int fd;

    for (d = 0; d < 2; d++) {
        const char *dir = dirs[d];
        for (i = 0; dir[i]; i++) {
            char a = out[i];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a != dir[i]) break;
        }
        if (dir[i]) continue;
        for (k = 0; k < 2; k++) {
            const char *n = names[k];
            for (j = 0; n[j]; j++) {
                char a = out[i + j];
                if (a >= 'a' && a <= 'z') a -= 32;
                if (a != n[j]) break;
            }
            if (!n[j] && !out[i + j]) break;
        }
        if (k == 2) return;
        snprintf(cand, sizeof(cand), "%sNETFX\\%s", dir, names[k]);
        if ((fd = myos_fopen(cand, 0)) < 0) return;             /* not installed */
        myos_fclose(fd);
        if (!myos_netfx_selected()) return;
        strncpy(out, cand, out_len - 1);
        out[out_len - 1] = '\0';
        return;
    }
}
#endif

/* "folder\\:stream": a stream needs the name of its file in front of the colon (Windows: ERROR_INVALID_NAME); only the root folder is named
 * that way ("C:\\:stream").  Dropbox asks for its marks in both forms and goes by the answer. */
static int stream_without_file(const char *path)
{
    int i;
    for (i = 1; path[0] && path[i]; i++) if (path[i] == ':' && (path[i - 1] == '\\' || path[i - 1] == '/') && i != 3) return 1;
    return 0;
}
/* a name no file can have: such a stream, or one with * ? < > " | or a control character (ERROR_INVALID_NAME, whatever is there) */
static int name_is_invalid(const char *path)
{
    const unsigned char *p = (const unsigned char *)path;
    for (; *p; p++) if (*p < 0x20 || *p == '*' || *p == '?' || *p == '<' || *p == '>' || *p == '"' || *p == '|') return 1;
    return stream_without_file(path);
}
int ntdll_name_is_invalid(const char *path) { return name_is_invalid(path); }
/* "x\" can only be a folder (the path has lost the backslash by now) */
static int asks_for_folder(const OBJECT_ATTRIBUTES *oa, const char *path)
{
    const UNICODE_STRING *n = oa->ObjectName;
    int c = n->Length / 2;
    return c > 1 && n->Buffer[c - 1] == '\\' && path[0] && path[1] == ':' && path[2] && path[3];
}
/* why PATH is not there: a folder on the way (or the drive) is missing, or only the name.  Programs go by it - on ERROR_PATH_NOT_FOUND they make the folders
 * and try again (build/apptest/apps/missing.c).  The table above has the answer already. */
NTSTATUS ntdll_file_not_there(const char *path)
{
    myos_path_stat_t st;
    return myos_path_stat_cached(path, &st) == -2 ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
}

/* FileStreamInformation: the $DATA streams of a file or folder, one record each (FindFirstStreamW) */
static NTSTATUS fill_stream_information(const char *path, void *buffer, ULONG length, PIO_STATUS_BLOCK io)
{
    typedef struct { ULONG next, name_length; LARGE_INTEGER size, allocation; WCHAR name[1]; } stream_info_t;
    char name[800], file[512], *colon;
    uint64_t size = 0;
    ULONG used = 0, last = 0;
    int i, n;

    strncpy(file, path, sizeof(file) - 1); file[sizeof(file) - 1] = 0;
    if ((colon = strrchr(file, '\\')) == NULL) colon = file;
    if ((colon = strchr(colon + (colon == file && file[0] && file[1] == ':' ? 2 : 0), ':')) != NULL) *colon = 0;      /* asked through one of its streams */
    for (i = 0; (n = myos_stream_enum(file, i, name, sizeof(name), &size)) >= 0; i++)
    {
        static const WCHAR type[] = { ':', '$', 'D', 'A', 'T', 'A' };
        ULONG at = (used + 7) & ~7u, chars;
        stream_info_t *info = (stream_info_t *)((char *)buffer + at);
        WCHAR wide[300];

        n = n ? myos_utf8_to_wide(name, n, wide, 299) : 0;
        chars = 1 + (ULONG)n + 6;
        if (at + __builtin_offsetof(stream_info_t, name) + chars * sizeof(WCHAR) > length) return iosb_return(io, STATUS_BUFFER_OVERFLOW, used);
        if (i) ((stream_info_t *)((char *)buffer + last))->next = at - last;
        info->next = 0;
        info->name_length = chars * sizeof(WCHAR);
        info->size.QuadPart = (LONGLONG)size;
        info->allocation.QuadPart = (LONGLONG)(size > 700 ? (size + 4095) & ~4095ull : (size + 7) & ~7ull);
        info->name[0] = ':';
        memcpy(info->name + 1, wide, n * sizeof(WCHAR));
        memcpy(info->name + 1 + n, type, sizeof(type));
        last = at;
        used = at + __builtin_offsetof(stream_info_t, name) + chars * sizeof(WCHAR);
    }
    return iosb_return(io, STATUS_SUCCESS, used);
}

static void sqlite_oa_trace(const char *op, POBJECT_ATTRIBUTES oa, NTSTATUS st, unsigned long a);
NTSTATUS __stdcall NtCreateFile(HANDLE *FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess,
    ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength);
static int volume_name_to_drive_path(const UNICODE_STRING *name, WCHAR *buf, size_t cap, UNICODE_STRING *out);
/* The type at the end of a name: a folder by the name of its index is the folder ("dir:$I30:$INDEX_ALLOCATION", "dir::$INDEX_ALLOCATION"), "file:name:$DATA" is
 * "file:name" and "file::$DATA" the file (not so of a folder, which has no unnamed stream) */
static void strip_type_name(char *path)
{
    extern int _strnicmp(const char *a, const char *b, size_t n);
    static const char *const index[] = { ":$I30:$INDEX_ALLOCATION", "::$INDEX_ALLOCATION" };
    size_t n = strlen(path), t;
    uint8_t at = 0;
    for (int i = 0; i < 2; i++)
        if ((t = strlen(index[i])) < n && !_strnicmp(path + n - t, index[i], t)) { path[n - t] = '\0'; return; }
    if (n < 8 || _strnicmp(path + n - 6, ":$DATA", 6)) return;
    if (path[n - 7] != ':') {
        const char *leaf = path + n - 7;
        while (leaf > path && *leaf != ':' && *leaf != '\\') leaf--;
        if (*leaf == ':' && leaf > path + 2) path[n - 6] = '\0';
        return;
    }
    path[n - 7] = '\0';
    if (myos_get_attrib(path, &at) >= 0 && (at & 0x10)) path[n - 7] = ':';
}

/* A name relative to an open folder or file (RootDirectory).  Of a file: ":name" is one of its streams (Dropbox keeps its marks there; until 2026-12-24 that
 * failed and it threw every new file away again), no name at all is the file once more (ReOpenFile).  1 = out is the path, 0 = root is neither, -1 = no such
 * name (probe build/apptest/apps/relopen.c). */
static int path_below_handle(HANDLE root, const char *name, char *out, size_t out_len)
{
    char base[512];
    int dir_id = nt_handle_to_myos_dir(root);
    if (myos_dir_handle_valid(dir_id)) {
        strncpy(base, myos_dir_handles[dir_id].path, sizeof(base) - 1);
        base[sizeof(base) - 1] = '\0';
    } else if (ntdll_get_file_handle_path(root, base, sizeof(base)) < 0 || !base[0]) return 0;
    if (name[0] == '\\') return -1;
    if (name[0] && name[0] != ':') return join_paths(out, out_len, base, name) < 0 ? -1 : 1;
    if (name[0] && (strchr(base[1] == ':' ? base + 2 : base, ':') || strlen(base) + strlen(name) + 1 > out_len)) return -1;      /* a stream has no streams */
    strncpy(out, base, out_len - 1);
    out[out_len - 1] = '\0';
    if (name[0]) {
        trim_trailing_slashes(out);
        strcat(out, name);
        strip_type_name(out);
    }
    return 1;
}

static int object_attributes_to_myos_path(const OBJECT_ATTRIBUTES *attr, char *out, size_t out_len)
{
    char translated[512];
    WCHAR volbuf[600];
    UNICODE_STRING volname;
    const UNICODE_STRING *name;

    if (!attr || !attr->ObjectName || !out || !out_len) return -1;
    /* \??\Volume{GUID}\..., \GLOBAL??\Volume{GUID}\..., \Device\HarddiskVolumeN\... name a drive
     * (see "Volumes" below: FindFirstVolume, GetVolumeInformation / GetDiskFreeSpaceEx of a volume) */
    name = attr->ObjectName;
    if (!attr->RootDirectory &&
        volume_name_to_drive_path(attr->ObjectName, volbuf, sizeof(volbuf) / sizeof(volbuf[0]), &volname))
        name = &volname;
    if (attr->RootDirectory && !name->Length) translated[0] = '\0';          /* the open file or folder once more (ReOpenFile) */
    else if (nt_ustr_to_myos_path(name, translated, sizeof(translated)) < 0)
        return -1;

    normalize_slashes(translated);
    if (attr->RootDirectory && (translated[0] == '\\' || !path_is_absolute(translated))) {
        int below = path_below_handle(attr->RootDirectory, translated, out, out_len);
        if (below) return below < 0 ? -1 : 0;
    }

    /* A rooted path without a drive ("\foo": Wine's get_unix_full_path() opens "\??\unix\foo",
     * which nt_path_to_myos turns into "/foo") is the root of the current drive - the kernel
     * resolves it that way.  Name the drive, so the handle's name (NtQueryObject) is a real DOS
     * name.  "/" used to stay "\": NtQueryObject reported "\??\\", get_unix_full_path made that
     * "\\?\\" and SetCurrentDirectory("/") left CurrentDirectory.DosPath "\" or empty -
     * RtlGetCurrentDirectory_U then read Buffer[len - 1] with len 0 (Win32-OpenSSH's sshd died at
     * its chdir("/")).  Windows gives "C:\" there.  UNC paths ("\\server") are left alone. */
    if (translated[0] == '\\' && translated[1] != '\\') {
        const char *cwd = myos_getcwd();
        char drive = (cwd && cwd[0] && cwd[1] == ':') ? cwd[0] : 'C';
        size_t n = strlen(translated);
        if (n + 3 <= sizeof(translated)) {
            memmove(translated + 2, translated, n + 1);
            translated[0] = drive;
            translated[1] = ':';
        }
    }

    strncpy(out, translated, out_len - 1);
    out[out_len - 1] = '\0';
    trim_trailing_slashes(out);
    strip_type_name(out);
#if defined(__aarch64__)
    /* The ARM64 Windows tree lives under C:\ARM64 on the shared disk image, but Wine's own
     * DLLs (kernelbase: tzres.dll, ...) hardcode C:\windows\system32.  Prefer the ARM64 copy
     * when it exists; shared data (NLS, REGISTRY.DAT, fonts) stays in the x86 directory. */
    {
        static const char x86dir[] = "C:\\WINDOWS\\SYSTEM32\\";
        size_t i;
        for (i = 0; x86dir[i]; i++) {
            char a = out[i], b = x86dir[i];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a != b) break;
        }
        if (!x86dir[i] && out[i]) {
            char cand[512];
            int fd;
            snprintf(cand, sizeof(cand), MYOS_WINE_SYSTEM32_DIR "%s", out + i);
            fd = myos_fopen(cand, 0);
            if (fd >= 0) {
                myos_fclose(fd);
                strncpy(out, cand, out_len - 1);
                out[out_len - 1] = '\0';
            }
        }
    }
#endif
#if defined(MYOS_ARM64EC)
    /* x86-64 process on ARM: a file asked for in the ARM64EC system directory that is not
     * there is the one of the x86-64 tree (a DLL that then runs in the emulator, data files) */
    {
        static const char ecdir[] = MYOS_WINE_SYSTEM32_DIR;
        size_t i;
        for (i = 0; ecdir[i]; i++) {
            char a = out[i];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a != ecdir[i]) break;
        }
        if (!ecdir[i] && out[i]) {
            int fd = myos_fopen(out, 0);
            if (fd >= 0) myos_fclose(fd);
            else {
                char cand[512];
                snprintf(cand, sizeof(cand), "C:\\WINDOWS\\SYSTEM32\\%s", out + i);
                if ((fd = myos_fopen(cand, 0)) >= 0) {
                    myos_fclose(fd);
                    strncpy(out, cand, out_len - 1);
                    out[out_len - 1] = '\0';
                }
            }
        }
    }
#endif
#if defined(MYOS_HAS_WOW64) && defined(__x86_64__) && !defined(MYOS_ARM64EC)
    iris_wow64_redirect(out, out_len);
#endif
#if defined(__x86_64__) && !defined(MYOS_ARM64EC)
    netfx_mscoree_redirect(out, out_len);
#endif
    return 0;
}

/* A name relative to the pipe file system (RootDirectory = a handle of \Device\NamedPipe\): the Cygwin / MSYS2 runtime creates the read end of
 * every pipe() that way and opens the write end with NtOpenFile and the same attributes. */
static int object_attributes_to_pipe_name(const OBJECT_ATTRIBUTES *attr, char *out, size_t out_len)
{
    if (!attr || !attr->ObjectName || !attr->ObjectName->Buffer || !out || out_len < 2) return -1;
    return myos_pipe_name(ntdll_is_pipe_device_handle(attr->RootDirectory), attr->ObjectName->Buffer, attr->ObjectName->Length / 2,
                          out, (int)out_len) > 0 ? 0 : -1;
}

/* a handle for an end of a pipe or a mailslot this process has just opened */
static NTSTATUS npipe_handle_new(int endpoint, const OBJECT_ATTRIBUTES *attr, ACCESS_MASK access, ULONG sharing, ULONG options,
                                 const char *name, HANDLE *handle)
{
    myos_npipe_info_t info;
    int h = myos_handle_wrap(MYOS_HANDLE_TYPE_NPIPE, endpoint);
    if (h < 0) return STATUS_INSUFFICIENT_RESOURCES;
    /* CreatePipe with an inheritable SECURITY_ATTRIBUTES opens the write end by name with OBJ_INHERIT (the C runtime's _pipe:
     * busybox ash's pipeline stages got a write end that was never inherited, the child's CRT dropped the fd) */
    if (attr->Attributes & OBJ_INHERIT) myos_handle_set_inheritable(h, 1);
    memset(&info, 0, sizeof(info));
    myos_npipe_query(endpoint, &info);
    if (options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT))
        myos_npipe_set_info(endpoint, (int)info.read_mode, (int)info.completion_mode | MYOS_NPIPE_SET_SYNC);
    *handle = (HANDLE)(intptr_t)h;
    ntdll_register_named_pipe_handle(*handle, endpoint, access, sharing, options, info.read_mode, info.completion_mode, name);
    return STATUS_SUCCESS;
}

#include "ntdll_myos_mailslot.h"

/* Claims and releases of directory-handle slots are serialised: the claim was a check-then-set, and
 * two threads opening directories at once (Chromium's network service: a file watcher and the disk
 * cache's enumerations) could both take slot i - one handle value for two directories, and the first
 * CloseHandle left the other thread with a handle that names nothing.  Readers stay lock-free: they
 * only look at slots their own handles name, and the table only grows (grow_array_to keeps old blocks). */
static volatile long dir_table_lock;
static void dir_table_lock_take(void)
{
    while (__sync_lock_test_and_set(&dir_table_lock, 1))
        myos_task_yield();
}
static void dir_table_lock_drop(void) { __sync_lock_release(&dir_table_lock); }

static int myos_alloc_dir_handle_locked(const char *path, ACCESS_MASK desired_access,
                                        ULONG share_access, ULONG create_options);
static int myos_alloc_dir_handle(const char *path, ACCESS_MASK desired_access,
                                 ULONG share_access, ULONG create_options)
{
    int r;
    dir_table_lock_take();
    r = myos_alloc_dir_handle_locked(path, desired_access, share_access, create_options);
    dir_table_lock_drop();
    if (r >= 0 && ntdll_dir_trace_on()) {
        char d[80];
        snprintf(d, sizeof(d), "access 0x%lx share 0x%lx options 0x%lx", (unsigned long)desired_access, (unsigned long)share_access, (unsigned long)create_options);
        ntdll_dir_trace("open", (HANDLE)(intptr_t)r, path, d);
    }
    return r;
}

static int myos_alloc_dir_handle_locked(const char *path, ACCESS_MASK desired_access,
                                        ULONG share_access, ULONG create_options)
{
    if (!ensure_dir_handle_capacity(MYOS_DIR_HANDLE_INITIAL_SLOTS - 1)) return -1;
    for (size_t i = 0; i < myos_dir_handle_capacity && i < MYOS_NTH_FSDIR_SLOTS; i++)
    {
        if (myos_dir_handles[i].used) continue;
        myos_dir_handles[i].used = 1;
        myos_dir_handles[i].scan_index = 0;
        myos_dir_handles[i].hold_times = 0;
        myos_dir_handles[i].inherit = 0;
        myos_dir_handles[i].query_started = 0;
        myos_dir_handles[i].desired_access = desired_access;
        myos_dir_handles[i].share_access = share_access;
        myos_dir_handles[i].create_options = create_options;
        strncpy(myos_dir_handles[i].path, path, sizeof(myos_dir_handles[i].path) - 1);
        myos_dir_handles[i].path[sizeof(myos_dir_handles[i].path) - 1] = 0;
        normalize_slashes(myos_dir_handles[i].path);
        trim_trailing_slashes(myos_dir_handles[i].path);
        return (int)i;
    }
    {
        size_t index = myos_dir_handle_capacity;
        if (index >= MYOS_NTH_FSDIR_SLOTS) return -1;          /* the handle range is full */
        if (!ensure_dir_handle_capacity(index)) return -1;
        myos_dir_handles[index].used = 1;
        myos_dir_handles[index].scan_index = 0;
        myos_dir_handles[index].hold_times = 0;
        myos_dir_handles[index].inherit = 0;
        myos_dir_handles[index].query_started = 0;
        myos_dir_handles[index].desired_access = desired_access;
        myos_dir_handles[index].share_access = share_access;
        myos_dir_handles[index].create_options = create_options;
        strncpy(myos_dir_handles[index].path, path, sizeof(myos_dir_handles[index].path) - 1);
        myos_dir_handles[index].path[sizeof(myos_dir_handles[index].path) - 1] = 0;
        normalize_slashes(myos_dir_handles[index].path);
        trim_trailing_slashes(myos_dir_handles[index].path);
        return (int)index;
    }
}

static void myos_free_dir_handle(int index)
{
    dir_snap_t *snap;
    if (index < 0 || (size_t)index >= myos_dir_handle_capacity) return;
    if (ntdll_dir_trace_on()) ntdll_dir_trace("close", (HANDLE)(intptr_t)index, myos_dir_handles[index].path, NULL);
    dir_table_lock_take();
    snap = __atomic_exchange_n(&myos_dir_handles[index].snap, (dir_snap_t *)0, __ATOMIC_ACQ_REL);
    memset(&myos_dir_handles[index], 0, sizeof(myos_dir_handles[index]));
    dir_table_lock_drop();
    if (snap) myos_free(snap);
}

/* a query is done with the list: back to the handle, unless that was closed or began a new scan meanwhile */
static void dir_snap_keep(int index, dir_snap_t *snap)
{
    dir_snap_t *old = snap;
    dir_table_lock_take();
    if (myos_dir_handles[index].used && myos_dir_handles[index].snap_serial == snap->serial)
        old = __atomic_exchange_n(&myos_dir_handles[index].snap, snap, __ATOMIC_ACQ_REL);
    dir_table_lock_drop();
    if (old) myos_free(old);
}

/* ---- directory handles handed to another process (DuplicateHandle into a target) ----
 * A directory handle is an entry of this process's own table (a path), so another process cannot
 * be given one directly.  The duplicating process publishes the entry as a small named kernel
 * mapping "dirdup:<target pid>:<index>" (the target gets a reference, so it outlives the
 * duplicator's own) with an index from the top of the handle range, where no process allocates
 * by itself; the target takes the entry into its table the first time it uses that handle value.
 * A sandbox broker hands directory handles to the child it starts (Adobe Reader). */
#define DIRDUP_FIRST 0xE00u
#define DIRDUP_MAGIC 0x50554444u
typedef struct { uint32_t magic; uint32_t access, share, options; char path[512]; } dirdup_rec_t;
static volatile long dirdup_next;
extern int ntdll_myos_current_process_id(void);

static void dirdup_name(char *out, size_t cap, int pid, int index)
{
    snprintf(out, cap, "dirdup:%d:%d", pid, index);
    out[cap - 1] = 0;
}

static int dirdup_import(int index)
{
    char name[48];
    dirdup_rec_t rec;
    uint64_t va;
    int id, ok = 0;

    dirdup_name(name, sizeof(name), ntdll_myos_current_process_id(), index);
    id = myos_open_file_mapping(name);
    if (id < 0) return 0;
    va = myos_map_view_of_file(id, 0, 0x1000);
    if (va) {
        memcpy(&rec, (void *)(uintptr_t)va, sizeof(rec));
        myos_unmap_view_of_file(va);
        rec.path[sizeof(rec.path) - 1] = 0;
        if (rec.magic == DIRDUP_MAGIC && rec.path[0]) {
            dir_table_lock_take();
            if (ensure_dir_handle_capacity((size_t)index) && !myos_dir_handles[index].used) {
                memset(&myos_dir_handles[index], 0, sizeof(myos_dir_handles[index]));
                myos_dir_handles[index].desired_access = rec.access;
                myos_dir_handles[index].share_access = rec.share;
                myos_dir_handles[index].create_options = rec.options;
                strncpy(myos_dir_handles[index].path, rec.path, sizeof(myos_dir_handles[index].path) - 1);
                myos_dir_handles[index].used = 1;
                ok = 1;
            }
            dir_table_lock_drop();
        }
    }
    myos_close_file_mapping(id);     /* the reference of this open ... */
    myos_close_file_mapping(id);     /* ... and the one the duplicator gave this process: the record is taken */
    return ok;
}

static int myos_dir_handle_valid(int index)
{
    if (index < 0) return 0;
    if ((size_t)index < myos_dir_handle_capacity && myos_dir_handles[index].used) return 1;
    return (unsigned)index >= DIRDUP_FIRST && (unsigned)index < MYOS_NTH_FSDIR_SLOTS && dirdup_import(index);
}

/* NtDuplicateObject of a directory handle of this process into another: 1 = it was one (*out is the
 * value valid in the target, NULL when it could not be published) */
int ntdll_dir_duplicate_to_process(HANDLE handle, int target_pid, HANDLE *out)
{
    int src = nt_handle_to_myos_dir(handle), index, id;
    char name[48];
    dirdup_rec_t rec;
    uint64_t va;

    if (!myos_dir_handle_valid(src)) return 0;
    *out = NULL;
    memset(&rec, 0, sizeof(rec));
    rec.magic = DIRDUP_MAGIC;
    dir_table_lock_take();
    rec.access = myos_dir_handles[src].desired_access;
    rec.share = myos_dir_handles[src].share_access;
    rec.options = myos_dir_handles[src].create_options;
    strncpy(rec.path, myos_dir_handles[src].path, sizeof(rec.path) - 1);
    dir_table_lock_drop();
    index = (int)(MYOS_NTH_FSDIR_SLOTS - 1u -
                  ((unsigned long)__sync_fetch_and_add(&dirdup_next, 1) % (MYOS_NTH_FSDIR_SLOTS - DIRDUP_FIRST)));
    dirdup_name(name, sizeof(name), target_pid, index);
    id = myos_create_file_mapping(name, -1, 0x04 /* PAGE_READWRITE */, 0x1000);
    if (id < 0) return 1;
    va = myos_map_view_of_file(id, 0, 0x1000);
    if (va) {
        memcpy((void *)(uintptr_t)va, &rec, sizeof(rec));
        myos_unmap_view_of_file(va);
        if (myos_fmap_inherit_ex(id, (unsigned int)target_pid, MYOS_FMAP_ACC_R) >= 0)
            *out = myos_dir_to_nt_handle(index);
    }
    myos_close_file_mapping(id);
    {
        char line[200];
        snprintf(line, sizeof(line), "[NTDLL-DUP] directory handle %p ('%s') -> pid=%d as %p\n",
                  handle, rec.path, target_pid, *out);
        line[sizeof(line) - 1] = 0;
        myos_print(line);
    }
    return 1;
}

/* What belongs to the open folder and not to one of its handles - the requests for changes, what a wait is for, the port - is kept under a number of
 * its own (ntdll_myos_stubs.c, "Directory change notification"), the same for all copies of a handle.  make: give it one when it has none yet.
 * -1 = none.  Until 2026-12-26 a copy knew nothing of the requests and counted as changed at once; RegisterWaitForSingleObject and
 * SetThreadpoolWait wait on a copy: older Chromium programs (Epic's launcher) watched the folder of the hosts file in an endless loop. */
extern int  ntdll_dir_object_new(void);
extern void ntdll_dir_object_ref(int object);
extern int  ntdll_dir_object_put(int object);
int ntdll_dir_object(HANDLE handle, int make)
{
    int i = nt_handle_to_myos_dir(handle);
    if (!myos_dir_handle_valid(i)) return -1;
    if (make && !__atomic_load_n(&myos_dir_handles[i].object, __ATOMIC_ACQUIRE)) {
        int fresh = ntdll_dir_object_new();
        if (fresh < 0) return -1;
        dir_table_lock_take();
        if (myos_dir_handles[i].used && !myos_dir_handles[i].object) { myos_dir_handles[i].object = fresh + 1; fresh = -1; }
        dir_table_lock_drop();
        if (fresh >= 0) ntdll_dir_object_put(fresh);          /* another thread was first */
    }
    return __atomic_load_n(&myos_dir_handles[i].object, __ATOMIC_ACQUIRE) - 1;
}
/* the handle closes: the number it had */
int ntdll_dir_object_take(HANDLE handle)
{
    int i = nt_handle_to_myos_dir(handle);
    return myos_dir_handle_valid(i) ? __atomic_exchange_n(&myos_dir_handles[i].object, 0, __ATOMIC_ACQ_REL) - 1 : -1;
}

/* ... and in this process: a second entry (one scan position each, on Windows they share it).  1 = it was a folder's handle */
int ntdll_dir_duplicate_handle(HANDLE handle, ACCESS_MASK desired_access, ULONG options, HANDLE *out)
{
    int src = nt_handle_to_myos_dir(handle), dst, object;
    ACCESS_MASK access;
    ULONG share, open_options;
    char path[512];

    if (!myos_dir_handle_valid(src)) return 0;
    dir_table_lock_take();
    access = myos_dir_handles[src].desired_access;
    share = myos_dir_handles[src].share_access;
    open_options = myos_dir_handles[src].create_options;
    strncpy(path, myos_dir_handles[src].path, sizeof(path) - 1);
    path[sizeof(path) - 1] = 0;
    dir_table_lock_drop();
    if (!(options & 2 /* DUPLICATE_SAME_ACCESS */)) access = desired_access;
    object = ntdll_dir_object(handle, 1);
    if (object >= 0) ntdll_dir_object_ref(object);
    dst = myos_alloc_dir_handle(path, access, share, open_options);
    if (dst >= 0) myos_dir_handles[dst].object = object + 1;
    else if (object >= 0) ntdll_dir_object_put(object);
    *out = dst < 0 ? NULL : myos_dir_to_nt_handle(dst);
    return 1;
}

/* HANDLE_FLAG_INHERIT of a folder's handle: set 0 / 1, -1 = only ask.  -1 = no such handle */
int ntdll_dir_inherit_flag(HANDLE handle, int set)
{
    int i = nt_handle_to_myos_dir(handle);
    if (!myos_dir_handle_valid(i)) return -1;
    if (set >= 0) myos_dir_handles[i].inherit = (uint8_t)set;
    return myos_dir_handles[i].inherit;
}

/* Process exit, called only when no other thread of the process can run any more (NtTerminateProcess
 * after the other threads ended; the leader parked when a worker exits): directory handles go without
 * completing their pending change requests (ntdll_dir_notify_drop_at_exit - an OVERLAPPED on a dead
 * thread's stack is freed memory) and without the table lock (a stopped thread may hold it for ever). */
void ntdll_cleanup_tracked_handles(void)
{
    for (size_t i = 0; i < myos_dir_handle_capacity; i++) {
        if (!myos_dir_handles[i].used) continue;
        {
            HANDLE handle = myos_dir_to_nt_handle((int)i);
            extern void ntdll_dir_notify_drop_at_exit(HANDLE);
            ntdll_dir_notify_drop_at_exit(handle);
        }
        memset(&myos_dir_handles[i], 0, sizeof(myos_dir_handles[i]));
    }

    for (size_t i = 0; i < myos_npipe_track_capacity; i++) {
        if (!myos_npipe_tracks[i].used) continue;
        myos_handle_close((int)i);
        memset(&myos_npipe_tracks[i], 0, sizeof(myos_npipe_tracks[i]));
    }

    for (size_t i = 0; i < myos_file_track_capacity; i++) {
        if (!myos_file_tracks[i].used) continue;
        if (myos_file_tracks[i].delete_on_close) myos_delete(myos_file_tracks[i].path);
        myos_fclose((int)i);
        unregister_file_track((int)i);
    }
}

/* Process exit while other threads of the process may still run (the kernel could not end them first:
 * an older kernel, ARM): nothing is freed or closed, a thread that still uses a handle must not see it
 * vanish.  The kernel closes files, pipes and directory watches when the process is gone; only what it
 * cannot know is done here - delete-on-close files lose their name now (their handles stay valid). */
void ntdll_cleanup_tracked_handles_keep(void)
{
    for (size_t i = 0; i < myos_file_track_capacity; i++) {
        if (!myos_file_tracks[i].used || !myos_file_tracks[i].delete_on_close || !myos_file_tracks[i].path[0])
            continue;
        myos_delete(myos_file_tracks[i].path);
        myos_file_tracks[i].delete_on_close = 0;
    }
}

/* Check if NT path matches \Device\ConDrv\* */
static int is_condrv_path(const WCHAR *path) {
    /* Match: \Device\ConDrv\ */
    static const WCHAR prefix[] = { '\\','D','e','v','i','c','e','\\','C','o','n','D','r','v','\\',0 };
    const WCHAR *p = path;
    const WCHAR *q = prefix;
    while (*q) {
        if (!*p) return 0;
        /* Case-insensitive compare */
        WCHAR a = *p, b = *q;
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b) return 0;
        p++; q++;
    }
    return 1;
}

static int wchar_equal_ci(WCHAR a, char b)
{
    if (a >= 'A' && a <= 'Z') a = (WCHAR)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    return a == (unsigned char)b;
}

static int nt_path_equals_ascii_ci(const WCHAR *path, int len, const char *ascii)
{
    int i;

    if (!path || !ascii || len < 0) return 0;
    for (i = 0; i < len && ascii[i]; i++) {
        if (!wchar_equal_ci(path[i], ascii[i])) return 0;
    }
    return i == len && !ascii[i];
}

/* the path starts with `ascii` (case-insensitive) and goes on after it */
static int nt_path_has_prefix_ascii_ci(const WCHAR *path, int len, const char *ascii)
{
    int i;

    if (!path || !ascii || len < 0) return 0;
    for (i = 0; ascii[i]; i++) {
        if (i >= len || !wchar_equal_ci(path[i], ascii[i])) return 0;
    }
    return len > i;
}

static int is_mountmgr_path(const OBJECT_ATTRIBUTES *attr)
{
    const WCHAR *path;
    int len;

    if (!attr || attr->RootDirectory || !attr->ObjectName || !attr->ObjectName->Buffer) return 0;
    path = attr->ObjectName->Buffer;
    len = attr->ObjectName->Length / 2;

    return nt_path_equals_ascii_ci(path, len, "\\??\\MountPointManager") ||
           nt_path_equals_ascii_ci(path, len, "\\\\.\\MountPointManager") ||
           nt_path_equals_ascii_ci(path, len, "\\Device\\MountPointManager");
}

/* ---- Volumes: the mount manager, volume GUID names, drive links (2026-11-25) ----
 * Wine's kernelbase enumerates volumes through the mount manager (\??\MountPointManager,
 * IOCTL_MOUNTMGR_QUERY_POINTS): FindFirstVolume / FindNextVolume, GetVolumeNameForVolumeMountPoint,
 * GetVolumePathNamesForVolumeName.  Its open failed, so FindFirstVolumeW returned
 * INVALID_HANDLE_VALUE - which it never does on Windows - and busybox-w32's ftruncate (it looks for
 * the file's volume to check the free space whenever a file grows) handed that to FindNextVolumeW:
 * `truncate -s 512M myos.img` died with an access violation at -1 (MyOS building its own image).
 * Every mounted drive letter X is one volume: \Device\HarddiskVolumeN (N = X - 'A' + 1) with the
 * links \DosDevices\X: and \??\Volume{GUID}.  The GUID carries the letter and the volume serial
 * (Volume{SSSSSSSS-4d79-4f53-80LL-000000000000}), so the name of a stick that was pulled and another
 * volume mounted at its letter no longer opens anything.  \??\Volume{GUID}\..., \GLOBAL??\Volume{GUID}\...,
 * \Device\HarddiskVolumeN\... and \??\GLOBALROOT\<NT name> (\\?\GLOBALROOT\Device\HarddiskVolumeN\...)
 * open on the drive (object_attributes_to_myos_path), and
 * NtOpenSymbolicLinkObject answers \??\X: / \DosDevices\X: / \GLOBAL??\X: and the volume links with
 * the device name (ntdll_volume_link_target: QueryDosDevice, GetVolumeNameForVolumeMountPoint).
 * Probe build/apptest/devtools/volenum.c. */
#define MYOS_NT_MOUNTMGR_HANDLE (0xFFF5 << 2)   /* compact 0xFFF5 (A4 step 2 layout), beside the pipe device */
#define IOCTL_MOUNTMGR_QUERY_POINTS_NPF 0x006D0008u   /* CTL_CODE('m', 2, METHOD_BUFFERED, FILE_ANY_ACCESS) */
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#endif

typedef struct {
    ULONG  SymbolicLinkNameOffset;
    USHORT SymbolicLinkNameLength;
    USHORT Reserved1;
    ULONG  UniqueIdOffset;
    USHORT UniqueIdLength;
    USHORT Reserved2;
    ULONG  DeviceNameOffset;
    USHORT DeviceNameLength;
    USHORT Reserved3;
} MOUNTMGR_MOUNT_POINT_NPF;

typedef struct {
    ULONG Size;
    ULONG NumberOfMountPoints;
    MOUNTMGR_MOUNT_POINT_NPF MountPoints[1];
} MOUNTMGR_MOUNT_POINTS_NPF;

int ntdll_is_mountmgr_handle(HANDLE handle)
{
    return (intptr_t)myos_nth_canon(handle) == MYOS_NT_MOUNTMGR_HANDLE;   /* tag bits (A4 step 3) */
}

/* a volume is mounted at `letter` (an ejected letter is none); its serial in *serial */
static int volume_mounted(char letter, uint32_t *serial)
{
    myos_volume_info_t vi;

    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
    if (letter < 'A' || letter > 'Z') return 0;
    if (myos_volume_info(letter, &vi) != 0) return 0;
    if (serial) *serial = vi.serial;
    return 1;
}

static int volume_guid_ascii(char letter, uint32_t serial, char *out, size_t cap)
{
    return snprintf(out, cap, "Volume{%08x-4d79-4f53-80%02x-000000000000}",
                    (unsigned)serial, (unsigned)(unsigned char)letter);
}

static int volume_hexval(WCHAR c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* "Volume{...}" (44 WCHARs at p, n available) -> the drive letter when it is one of ours and that
 * volume is still mounted with the serial the name carries, else 0 */
static char volume_guid_letter(const WCHAR *p, size_t n)
{
    char want[64];
    uint32_t serial = 0;
    int hi, lo, i;
    char letter;

    if (!p || n < 44) return 0;
    hi = volume_hexval(p[7 + 21]);                  /* the letter: "80LL" of the fourth group */
    lo = volume_hexval(p[7 + 22]);
    if (hi < 0 || lo < 0) return 0;
    letter = (char)(hi * 16 + lo);
    if (letter < 'A' || letter > 'Z' || !volume_mounted(letter, &serial)) return 0;
    if (volume_guid_ascii(letter, serial, want, sizeof(want)) != 44) return 0;
    for (i = 0; i < 44; i++)
        if (!wchar_equal_ci(p[i], want[i])) return 0;
    return letter;
}

/* "\Device\HarddiskVolumeN" at the start of p -> the letter of a mounted volume, *used = its length */
static char volume_device_letter(const WCHAR *p, size_t n, size_t *used)
{
    static const char head[] = "\\Device\\HarddiskVolume";
    size_t i, hl = sizeof(head) - 1;
    unsigned v = 0;
    char letter;

    if (!p || n <= hl) return 0;
    for (i = 0; i < hl; i++)
        if (!wchar_equal_ci(p[i], head[i])) return 0;
    for (; i < n && i < hl + 3 && p[i] >= '0' && p[i] <= '9'; i++) v = v * 10 + (unsigned)(p[i] - '0');
    if (i == hl || v < 1 || v > 26 || (i < n && p[i] != '\\')) return 0;
    letter = (char)('A' + v - 1);
    if (!volume_mounted(letter, NULL)) return 0;
    *used = i;
    return letter;
}

/* \??\Volume{GUID}..., \GLOBAL??\Volume{GUID}..., \Device\HarddiskVolumeN... -> \??\X:... in buf, and
 * \??\GLOBALROOT\<absolute NT name> (\\?\GLOBALROOT\...) -> that name; 1 = rewritten (*out names buf),
 * 0 = not a volume name of ours (left alone) */
static int volume_name_to_drive_path(const UNICODE_STRING *name, WCHAR *buf, size_t cap, UNICODE_STRING *out)
{
    const WCHAR *p;
    size_t n, skip = 0, i, k;
    char letter = 0;
    int stripped = 0;

    if (!name || !name->Buffer || !buf || !out) return 0;
    p = name->Buffer;
    n = name->Length / sizeof(WCHAR);
    /* \??\GLOBALROOT and \GLOBAL??\GLOBALROOT are the object root: an absolute NT name follows */
    for (int guard = 0; guard < 4; guard++) {
        size_t pre = 0;
        if (n >= 4 && p[0] == '\\' && p[1] == '?' && p[2] == '?' && p[3] == '\\') pre = 4;
        else if (nt_path_has_prefix_ascii_ci(p, (int)n, "\\GLOBAL??\\")) pre = 10;
        if (!pre || !nt_path_has_prefix_ascii_ci(p + pre, (int)(n - pre), "GLOBALROOT\\")) break;
        p += pre + 10;                                      /* keeps the '\' after GLOBALROOT */
        n -= pre + 10;
        stripped = 1;
    }
    if (n >= 4 && p[0] == '\\' && p[1] == '?' && p[2] == '?' && p[3] == '\\') skip = 4;
    else if (nt_path_has_prefix_ascii_ci(p, (int)n, "\\GLOBAL??\\")) skip = 10;
    if (skip) {
        if (n - skip >= 44 && wchar_equal_ci(p[skip], 'V')) letter = volume_guid_letter(p + skip, n - skip);
        if (letter) skip += 44;
    } else {
        letter = volume_device_letter(p, n, &skip);
    }
    if (letter && skip < n && p[skip] != '\\') letter = 0;
    if (letter) {
        if (6 + (n - skip) + 1 > cap) return 0;
        buf[0] = '\\'; buf[1] = '?'; buf[2] = '?'; buf[3] = '\\';
        buf[4] = (WCHAR)letter; buf[5] = ':';
        for (i = skip, k = 6; i < n; i++) buf[k++] = p[i];
    } else if (stripped) {                                  /* \??\GLOBALROOT\??\C:\x -> \??\C:\x */
        if (n + 1 > cap) return 0;
        for (i = 0, k = 0; i < n; i++) buf[k++] = p[i];
    } else {
        return 0;
    }
    buf[k] = 0;
    out->Buffer = buf;
    out->Length = (USHORT)(k * sizeof(WCHAR));
    out->MaximumLength = (USHORT)((k + 1) * sizeof(WCHAR));
    return 1;
}

/* NtOpenSymbolicLinkObject (ntdll_myos_stubs.c): \??\X:, \DosDevices\X:, \GLOBAL??\X: and the same
 * with Volume{GUID} -> \Device\HarddiskVolumeN.  1 = the link of a mounted volume, target filled. */
int ntdll_volume_link_target(const char *name, char *target, int cap)
{
    static const char *const prefixes[] = { "\\??\\", "\\DosDevices\\", "\\GLOBAL??\\" };
    const char *rest = NULL;
    WCHAR w[44];
    char letter = 0;
    size_t i, n;

    if (!name || !target || cap < 32) return 0;
    for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]) && !rest; i++) {
        const char *pre = prefixes[i];
        size_t k = 0;
        while (pre[k] && name[k]) {
            char a = name[k], b = pre[k];
            if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            if (a != b) break;
            k++;
        }
        if (!pre[k]) rest = name + k;
    }
    if (!rest) return 0;
    n = strlen(rest);
    if (n == 2 && rest[1] == ':') {
        letter = rest[0];
        if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
        if (!volume_mounted(letter, NULL)) return 0;
    } else if (n == 44) {
        for (i = 0; i < 44; i++) w[i] = (WCHAR)(unsigned char)rest[i];
        letter = volume_guid_letter(w, 44);
        if (!letter) return 0;
    } else {
        return 0;
    }
    snprintf(target, (size_t)cap, "\\Device\\HarddiskVolume%d", letter - 'A' + 1);
    return 1;
}

typedef struct {
    WCHAR link[48];          /* \DosDevices\X: or \??\Volume{GUID} (not terminated) */
    USHORT link_bytes;
    WCHAR dev[32];           /* \Device\HarddiskVolumeN */
    USHORT dev_bytes;
    unsigned char id[16];    /* the unique id (Windows: MBR signature + offset, or DMIO:ID: + GPT GUID) */
} mountmgr_point_t;

static USHORT mountmgr_put_ascii(WCHAR *dst, size_t cap, const char *src)
{
    size_t i;
    for (i = 0; src[i] && i < cap; i++) dst[i] = (WCHAR)(unsigned char)src[i];
    return (USHORT)(i * sizeof(WCHAR));
}

static int mountmgr_collect(mountmgr_point_t *mp, int max)
{
    int n = 0;

    for (int d = 0; d < 26 && n + 2 <= max; d++) {
        char letter = (char)('A' + d), tmp[64];
        uint32_t serial = 0;
        if (!volume_mounted(letter, &serial)) continue;
        for (int k = 0; k < 2; k++) {
            mountmgr_point_t *m = &mp[n++];
            if (k == 0) {
                snprintf(tmp, sizeof(tmp), "\\DosDevices\\%c:", letter);
            } else {
                memcpy(tmp, "\\??\\", 4);
                volume_guid_ascii(letter, serial, tmp + 4, sizeof(tmp) - 4);
            }
            m->link_bytes = mountmgr_put_ascii(m->link, sizeof(m->link) / sizeof(m->link[0]), tmp);
            snprintf(tmp, sizeof(tmp), "\\Device\\HarddiskVolume%d", d + 1);
            m->dev_bytes = mountmgr_put_ascii(m->dev, sizeof(m->dev) / sizeof(m->dev[0]), tmp);
            memset(m->id, 0, sizeof(m->id));                 /* the GUID's bytes */
            memcpy(m->id, &serial, 4);
            m->id[4] = 0x79; m->id[5] = 0x4d; m->id[6] = 0x53; m->id[7] = 0x4f;
            m->id[8] = 0x80; m->id[9] = (unsigned char)letter;
        }
    }
    return n;
}

static int mountmgr_name_equal(const WCHAR *a, const WCHAR *b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        WCHAR x = a[i], y = b[i];
        if (x >= 'a' && x <= 'z') x = (WCHAR)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (WCHAR)(y - 'a' + 'A');
        if (x != y) return 0;
    }
    return 1;
}

/* Wine's mountmgr matching_mount_point: every part the caller gave must match (-1 = not given) */
static int mountmgr_match(const mountmgr_point_t *m, const WCHAR *link, long link_bytes,
                          const WCHAR *dev, long dev_bytes, const unsigned char *id, long id_bytes)
{
    if (link_bytes >= 0 &&
        (link_bytes != m->link_bytes || !mountmgr_name_equal(link, m->link, (size_t)link_bytes / 2)))
        return 0;
    if (dev_bytes >= 0 &&
        (dev_bytes != m->dev_bytes || !mountmgr_name_equal(dev, m->dev, (size_t)dev_bytes / 2)))
        return 0;
    if (id_bytes >= 0 && (id_bytes != (long)sizeof(m->id) || memcmp(id, m->id, sizeof(m->id))))
        return 0;
    return 1;
}

/* IOCTL_MOUNTMGR_QUERY_POINTS: the mount points matching the caller's MOUNTMGR_MOUNT_POINT (all of
 * them for an empty one), laid out as MOUNTMGR_MOUNT_POINTS; a short buffer gets Size + count and
 * STATUS_BUFFER_OVERFLOW (kernelbase: ERROR_MORE_DATA, retries with output->Size).  The layout has
 * no pointers, so a WoW64 caller's buffers are the same. */
static NTSTATUS mountmgr_query_points(const void *in, ULONG inlen, void *out, ULONG outlen, ULONG_PTR *info)
{
    MOUNTMGR_MOUNT_POINT_NPF spec;
    MOUNTMGR_MOUNT_POINTS_NPF *res = (MOUNTMGR_MOUNT_POINTS_NPF *)out;
    mountmgr_point_t mp[52];
    WCHAR link[64], dev[64];
    unsigned char id[64];
    long link_bytes = -1, dev_bytes = -1, id_bytes = -1;
    ULONG size, pos;
    int n, i, j, count = 0;

    *info = 0;
    if (!in || inlen < sizeof(spec)) return STATUS_INVALID_PARAMETER;
    memcpy(&spec, in, sizeof(spec));
    if ((ULONGLONG)spec.SymbolicLinkNameOffset + spec.SymbolicLinkNameLength > inlen ||
        (ULONGLONG)spec.UniqueIdOffset + spec.UniqueIdLength > inlen ||
        (ULONGLONG)spec.DeviceNameOffset + spec.DeviceNameLength > inlen)
        return STATUS_INVALID_PARAMETER;
    if (!out || outlen < 2 * sizeof(ULONG)) return STATUS_INVALID_PARAMETER;

    /* copy what the caller asks for first: input and output may be one buffer (METHOD_BUFFERED) */
    if (spec.SymbolicLinkNameOffset) {
        link_bytes = spec.SymbolicLinkNameLength;
        if ((size_t)link_bytes <= sizeof(link)) memcpy(link, (const char *)in + spec.SymbolicLinkNameOffset, (size_t)link_bytes);
        else link_bytes = 0x7fffffff;                       /* longer than any of ours: nothing matches */
    }
    if (spec.DeviceNameOffset) {
        dev_bytes = spec.DeviceNameLength;
        if ((size_t)dev_bytes <= sizeof(dev)) memcpy(dev, (const char *)in + spec.DeviceNameOffset, (size_t)dev_bytes);
        else dev_bytes = 0x7fffffff;
    }
    if (spec.UniqueIdOffset) {
        id_bytes = spec.UniqueIdLength;
        if ((size_t)id_bytes <= sizeof(id)) memcpy(id, (const char *)in + spec.UniqueIdOffset, (size_t)id_bytes);
        else id_bytes = 0x7fffffff;
    }

    n = mountmgr_collect(mp, (int)(sizeof(mp) / sizeof(mp[0])));
    size = 2 * sizeof(ULONG);
    for (i = 0; i < n; i++) {
        if (!mountmgr_match(&mp[i], link, link_bytes, dev, dev_bytes, id, id_bytes)) continue;
        count++;
        size += sizeof(MOUNTMGR_MOUNT_POINT_NPF) + mp[i].link_bytes + sizeof(mp[i].id) + mp[i].dev_bytes;
    }
    if (size > outlen) {
        res->Size = size;
        res->NumberOfMountPoints = (ULONG)count;
        *info = 2 * sizeof(ULONG);
        return STATUS_BUFFER_OVERFLOW;
    }
    pos = 2 * sizeof(ULONG) + (ULONG)count * sizeof(MOUNTMGR_MOUNT_POINT_NPF);
    res->NumberOfMountPoints = (ULONG)count;
    for (i = 0, j = 0; i < n; i++) {
        MOUNTMGR_MOUNT_POINT_NPF e;
        if (!mountmgr_match(&mp[i], link, link_bytes, dev, dev_bytes, id, id_bytes)) continue;
        memset(&e, 0, sizeof(e));
        e.SymbolicLinkNameOffset = pos;
        e.SymbolicLinkNameLength = mp[i].link_bytes;
        memcpy((char *)out + pos, mp[i].link, mp[i].link_bytes);
        pos += mp[i].link_bytes;
        e.UniqueIdOffset = pos;
        e.UniqueIdLength = (USHORT)sizeof(mp[i].id);
        memcpy((char *)out + pos, mp[i].id, sizeof(mp[i].id));
        pos += (ULONG)sizeof(mp[i].id);
        e.DeviceNameOffset = pos;
        e.DeviceNameLength = mp[i].dev_bytes;
        memcpy((char *)out + pos, mp[i].dev, mp[i].dev_bytes);
        pos += mp[i].dev_bytes;
        memcpy((char *)out + 2 * sizeof(ULONG) + (size_t)j++ * sizeof(MOUNTMGR_MOUNT_POINT_NPF), &e, sizeof(e));
    }
    res->Size = pos;
    *info = pos;
    return STATUS_SUCCESS;
}

/* NtDeviceIoControlFile on the mount manager handle (ntdll_myos_stubs.c) */
NTSTATUS ntdll_mountmgr_ioctl(ULONG code, const void *in, ULONG inlen, void *out, ULONG outlen, ULONG_PTR *info)
{
    *info = 0;
    if (code == IOCTL_MOUNTMGR_QUERY_POINTS_NPF) return mountmgr_query_points(in, inlen, out, outlen, info);
    /* IOCTL_MOUNTMGR_QUERY_UNIX_DRIVE (kernelbase's get_mountmgr_drive_type) and the rest: GetDriveType
     * then answers from the volume's device information as before */
    return STATUS_INVALID_DEVICE_REQUEST;
}

static int is_pipe_device_path(const OBJECT_ATTRIBUTES *attr)
{
    const WCHAR *path;
    int len;

    if (!attr || attr->RootDirectory || !attr->ObjectName || !attr->ObjectName->Buffer) return 0;
    path = attr->ObjectName->Buffer;
    len = attr->ObjectName->Length / 2;

    return nt_path_equals_ascii_ci(path, len, "\\??\\PIPE\\") ||
           nt_path_equals_ascii_ci(path, len, "\\??\\PIPE") ||
           nt_path_equals_ascii_ci(path, len, "\\Device\\NamedPipe\\") ||
           nt_path_equals_ascii_ci(path, len, "\\Device\\NamedPipe");
}

/* A client open of a named pipe instance: like NPFS, every disposition that opens an existing object
 * is taken - only FILE_CREATE (a new object) is refused.  VS Code's node-pty opens the input pipe of
 * its pseudo console with fs.openSync(name, 'w'), which is CREATE_ALWAYS = FILE_OVERWRITE_IF; the
 * open failed with STATUS_INVALID_PARAMETER ("EINVAL: invalid argument, open '\\.\pipe\conpty-...-in'")
 * and no terminal started. */
static int npipe_client_disposition_ok(ULONG disposition)
{
    return disposition == FILE_SUPERSEDE || disposition == FILE_OPEN || disposition == FILE_OPEN_IF ||
           disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF;
}

/* Get console handle type from \Device\ConDrv\<suffix> */
extern int console_is_none(void);                  /* this process has no console (ntdll_myos_console.c) */
static HANDLE condrv_path_to_handle(const WCHAR *path) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "condrv_path_to_handle"); DBG_ARG_WSTR("path", path); DBG_END_ARGS();
    /* Skip past \Device\ConDrv\ */
    static const WCHAR prefix[] = { '\\','D','e','v','i','c','e','\\','C','o','n','D','r','v','\\',0 };
    const WCHAR *p = path;
    for (int i = 0; prefix[i]; i++) p++;

    /* Match suffix: Input, Output, CurrentIn, CurrentOut, ScreenBuffer, Server, Reference */
    /* Server: a new (pseudo) console server - CreatePseudoConsole / AllocConsole (ntdll_myos_console.c);
     * before the 's' of ScreenBuffer below, which took "Server" for an output handle */
    if ((p[0]|0x20) == 's' && (p[1]|0x20) == 'e') {
        extern HANDLE console_pty_new_server(void);
        return console_pty_new_server();
    }
    if ((p[0]|0x20) == 'c' && (p[1]|0x20) == 'o') return (HANDLE)(intptr_t)MYOS_NTH_CONSOLE_CONN;       /* Connection */
    if ((p[0]|0x20) != 'r' && console_is_none()) return 0;
    if ((p[0]|0x20) == 'i') /* Input or CurrentIn */
        return (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;
    if ((p[0]|0x20) == 'o' || (p[0]|0x20) == 's') /* Output or ScreenBuffer */
        return (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
    if ((p[0]|0x20) == 'c') { /* CurrentIn or CurrentOut */
        /* Find 'in' or 'out' */
        for (const WCHAR *s = p; *s; s++) {
            if ((s[0]|0x20) == 'i' && (s[1]|0x20) == 'n')
                return (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;
            if ((s[0]|0x20) == 'o' && (s[1]|0x20) == 'u')
                return (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
        }
    }
    /* Reference / Connection: the console object itself */
    return (HANDLE)(intptr_t)CONSOLE_HANDLE_REF;
}

/* kernelbase opens "Reference", "Connection", "Input", "Output", "CurrentIn",
 * "CurrentOut", "ScreenBuffer" RELATIVE to a console handle (RootDirectory).
 * Map those names onto the pseudo handles; returns 0 when not applicable. */
static HANDLE condrv_relative_to_handle(const OBJECT_ATTRIBUTES *attr)
{
    intptr_t root = (intptr_t)myos_nth_canon(attr->RootDirectory);   /* tag bits (A4 step 3) */
    const WCHAR *p;
    USHORT n;

    if (!attr->RootDirectory || !attr->ObjectName || !attr->ObjectName->Buffer) return 0;
    {   /* relative to a pseudo console server / reference */
        extern HANDLE console_pty_relative(HANDLE root, const WCHAR *name, USHORT n);
        HANDLE h = console_pty_relative(attr->RootDirectory, attr->ObjectName->Buffer,
                                        (USHORT)(attr->ObjectName->Length / sizeof(WCHAR)));
        if (h) return h;
    }
    if (!((root >= CONSOLE_HANDLE_INPUT && root <= CONSOLE_HANDLE_ERROR) || MYOS_NTH_IS_CONSOLE_REF(root) || root == MYOS_NTH_CONSOLE_CONN))
        return 0;
    p = attr->ObjectName->Buffer;
    n = attr->ObjectName->Length / sizeof(WCHAR);
    if (n == 0) return (HANDLE)root;
    if ((p[0] | 0x20) == 'i') return (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;      /* Input */
    if ((p[0] | 0x20) == 'o' || (p[0] | 0x20) == 's')                            /* Output, ScreenBuffer */
        return (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
    if ((p[0] | 0x20) == 'c' && n > 1 && (p[1] | 0x20) == 'o') return (HANDLE)(intptr_t)MYOS_NTH_CONSOLE_CONN;   /* Connection */
    if ((p[0] | 0x20) == 'c' && n > 1 && (p[1] | 0x20) == 'u') {                  /* CurrentIn / CurrentOut */
        for (USHORT i = 0; i + 1 < n; i++) {
            if ((p[i] | 0x20) == 'i' && (p[i + 1] | 0x20) == 'n') return (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;
            if ((p[i] | 0x20) == 'o' && (p[i + 1] | 0x20) == 'u') return (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
        }
    }
    return (HANDLE)(intptr_t)CONSOLE_HANDLE_REF;                                  /* Reference */
}

/* --------------------------------------------------------------------------
 * File information structures
 * -------------------------------------------------------------------------- */
typedef struct _FILE_BASIC_INFORMATION {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    ULONG         FileAttributes;
} FILE_BASIC_INFORMATION, *PFILE_BASIC_INFORMATION;

typedef struct _FILE_STANDARD_INFORMATION {
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         NumberOfLinks;
    UCHAR         DeletePending;
    UCHAR         Directory;
} FILE_STANDARD_INFORMATION, *PFILE_STANDARD_INFORMATION;

typedef struct _FILE_POSITION_INFORMATION {
    LARGE_INTEGER CurrentByteOffset;
} FILE_POSITION_INFORMATION, *PFILE_POSITION_INFORMATION;

typedef struct _FILE_END_OF_FILE_INFORMATION {
    LARGE_INTEGER EndOfFile;
} FILE_END_OF_FILE_INFORMATION, *PFILE_END_OF_FILE_INFORMATION;

typedef struct _FILE_INTERNAL_INFORMATION {
    LARGE_INTEGER IndexNumber;
} FILE_INTERNAL_INFORMATION, *PFILE_INTERNAL_INFORMATION;

typedef struct _FILE_EA_INFORMATION {
    ULONG EaSize;
} FILE_EA_INFORMATION, *PFILE_EA_INFORMATION;

typedef struct _FILE_ACCESS_INFORMATION {
    ACCESS_MASK AccessFlags;
} FILE_ACCESS_INFORMATION, *PFILE_ACCESS_INFORMATION;

typedef struct _FILE_PIPE_INFORMATION {
    ULONG ReadMode;
    ULONG CompletionMode;
} FILE_PIPE_INFORMATION, *PFILE_PIPE_INFORMATION;

typedef struct _FILE_PIPE_LOCAL_INFORMATION {
    ULONG NamedPipeType;
    ULONG NamedPipeConfiguration;
    ULONG MaximumInstances;
    ULONG CurrentInstances;
    ULONG InboundQuota;
    ULONG ReadDataAvailable;
    ULONG OutboundQuota;
    ULONG WriteQuotaAvailable;
    ULONG NamedPipeState;
    ULONG NamedPipeEnd;
} FILE_PIPE_LOCAL_INFORMATION, *PFILE_PIPE_LOCAL_INFORMATION;

typedef struct _FILE_NAME_INFORMATION {
    ULONG FileNameLength;
    WCHAR FileName[1];
} FILE_NAME_INFORMATION, *PFILE_NAME_INFORMATION;

typedef struct _FILE_MODE_INFORMATION {
    ULONG Mode;
} FILE_MODE_INFORMATION, *PFILE_MODE_INFORMATION;

typedef struct _FILE_ALIGNMENT_INFORMATION {
    ULONG AlignmentRequirement;
} FILE_ALIGNMENT_INFORMATION, *PFILE_ALIGNMENT_INFORMATION;

typedef struct _FILE_IO_COMPLETION_NOTIFICATION_INFORMATION {
    ULONG Flags;
} FILE_IO_COMPLETION_NOTIFICATION_INFORMATION, *PFILE_IO_COMPLETION_NOTIFICATION_INFORMATION;

typedef struct _FILE_COMPLETION_INFORMATION {
    HANDLE CompletionPort;
    ULONG_PTR CompletionKey;
} FILE_COMPLETION_INFORMATION, *PFILE_COMPLETION_INFORMATION;

#define FILE_SKIP_COMPLETION_PORT_ON_SUCCESS 0x1
#define FILE_SKIP_SET_EVENT_ON_HANDLE        0x2

typedef struct _FILE_ATTRIBUTE_TAG_INFORMATION {
    ULONG FileAttributes;
    ULONG ReparseTag;
} FILE_ATTRIBUTE_TAG_INFORMATION, *PFILE_ATTRIBUTE_TAG_INFORMATION;

typedef struct _FILE_NETWORK_OPEN_INFORMATION {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG FileAttributes;
} FILE_NETWORK_OPEN_INFORMATION, *PFILE_NETWORK_OPEN_INFORMATION;

typedef struct _FILE_ALL_INFORMATION {
    FILE_BASIC_INFORMATION     BasicInformation;
    FILE_STANDARD_INFORMATION  StandardInformation;
    FILE_INTERNAL_INFORMATION  InternalInformation;
    FILE_EA_INFORMATION        EaInformation;
    FILE_ACCESS_INFORMATION    AccessInformation;
    FILE_POSITION_INFORMATION  PositionInformation;
    FILE_MODE_INFORMATION      ModeInformation;
    FILE_ALIGNMENT_INFORMATION AlignmentInformation;
    FILE_NAME_INFORMATION      NameInformation;
} FILE_ALL_INFORMATION, *PFILE_ALL_INFORMATION;

typedef struct _FILE_DIRECTORY_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    WCHAR FileName[1];
} FILE_DIRECTORY_INFORMATION, *PFILE_DIRECTORY_INFORMATION;

typedef struct _FILE_FULL_DIR_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    WCHAR FileName[1];
} FILE_FULL_DIR_INFORMATION;

typedef struct _FILE_BOTH_DIR_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    UCHAR ShortNameLength;
    WCHAR ShortName[12];
    WCHAR FileName[1];
} FILE_BOTH_DIR_INFORMATION, *PFILE_BOTH_DIR_INFORMATION;

/* the directory classes with a file id (Windows layouts; ntdll_myos_helpers.h lists only 37) */
#define MYOS_FileIdFullDirectoryInformation     38
#define MYOS_FileIdExtdDirectoryInformation     60
#define MYOS_FileIdExtdBothDirectoryInformation 63

typedef struct _FILE_ID_FULL_DIR_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    LARGE_INTEGER FileId;               /* offset 72 */
    WCHAR FileName[1];                  /* offset 80 */
} FILE_ID_FULL_DIR_INFORMATION;

typedef struct _FILE_ID_BOTH_DIR_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    UCHAR ShortNameLength;
    WCHAR ShortName[12];
    LARGE_INTEGER FileId;               /* offset 96 */
    WCHAR FileName[1];                  /* offset 104 */
} FILE_ID_BOTH_DIR_INFORMATION;

typedef struct _FILE_ID_EXTD_DIR_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    ULONG ReparsePointTag;
    UCHAR FileId[16];                   /* FILE_ID_128, offset 72 */
    WCHAR FileName[1];                  /* offset 88 */
} FILE_ID_EXTD_DIR_INFORMATION;

typedef struct _FILE_ID_EXTD_BOTH_DIR_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;
    ULONG EaSize;
    ULONG ReparsePointTag;
    UCHAR FileId[16];                   /* FILE_ID_128, offset 72 */
    UCHAR ShortNameLength;
    WCHAR ShortName[12];
    WCHAR FileName[1];                  /* offset 114 */
} FILE_ID_EXTD_BOTH_DIR_INFORMATION;

_Static_assert(offsetof(FILE_ID_FULL_DIR_INFORMATION, FileName) == 80, "FILE_ID_FULL_DIR_INFORMATION layout");
_Static_assert(offsetof(FILE_ID_BOTH_DIR_INFORMATION, FileName) == 104, "FILE_ID_BOTH_DIR_INFORMATION layout");
_Static_assert(offsetof(FILE_ID_EXTD_DIR_INFORMATION, FileName) == 88, "FILE_ID_EXTD_DIR_INFORMATION layout");
_Static_assert(offsetof(FILE_ID_EXTD_BOTH_DIR_INFORMATION, FileName) == 114, "FILE_ID_EXTD_BOTH_DIR_INFORMATION layout");

typedef struct _FILE_NAMES_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    ULONG FileNameLength;
    WCHAR FileName[1];
} FILE_NAMES_INFORMATION, *PFILE_NAMES_INFORMATION;

static ULONG dir_query_align(ULONG value)
{
    return (value + 7u) & ~7u;
}

static void debug_print_query_filter(PUNICODE_STRING file_name, char *out, size_t out_len)
{
    unsigned int fnw;
    size_t pos = 0;

    if (!out || out_len == 0) return;
    out[0] = '\0';
    if (!file_name || !file_name->Buffer || file_name->Length == 0) return;

    fnw = file_name->Length / 2;
    while (pos + 1 < out_len && pos < fnw) {
        WCHAR c = file_name->Buffer[pos];
        out[pos] = (c < 128) ? (char)c : '?';
        pos++;
    }
    out[pos] = '\0';
}

static void debug_log_dir_query(const char *stage, HANDLE handle, int dir_id, const char *path,
                                FILE_INFORMATION_CLASS info_class, UCHAR restart_scan,
                                UCHAR return_single_entry, unsigned int scan_index,
                                PUNICODE_STRING file_name, NTSTATUS status, ULONG_PTR information)
{
    char filter[128];
    char buf[512];
    int bp = 0;
    const char *null_path = "(null)";

    debug_print_query_filter(file_name, filter, sizeof(filter));
    if (!path) path = null_path;

    bp += snprintf(buf + bp, sizeof(buf) - bp,
                   "[NTQDIR] %s handle=%p dir=%d path='%s' class=%u restart=%u single=%u scan=%u filter='%s' status=0x%08lx info=%llu\n",
                   stage ? stage : "?",
                   handle,
                   dir_id,
                   path,
                   (unsigned)info_class,
                   (unsigned)restart_scan,
                   (unsigned)return_single_entry,
                   scan_index,
                   filter,
                   (unsigned long)status,
                   (unsigned long long)information);
    if (bp > 0) myos_wine_filepath_debug_print(buf);
}

static NTSTATUS dir_query_complete(HANDLE event, PIO_APC_ROUTINE apc_routine,
                                   PVOID apc_context, PIO_STATUS_BLOCK iosb,
                                   NTSTATUS status, ULONG_PTR information)
{
    if (iosb) {
        iosb->Status = status;
        iosb->Information = information;
    }
    if (event) {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent(event, NULL);
    }
    if (apc_routine) {
        extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
            HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
        NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, (void *)apc_routine,
                           apc_context, iosb, NULL);
    }
    return status;
}

static ULONG dir_query_entry_size(FILE_INFORMATION_CLASS info_class, ULONG name_len)
{
    ULONG name_bytes = name_len * (ULONG)sizeof(WCHAR);

    switch ((int)info_class) {
    case FileDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_DIRECTORY_INFORMATION, FileName) + name_bytes);
    case FileFullDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_FULL_DIR_INFORMATION, FileName) + name_bytes);
    case FileBothDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_BOTH_DIR_INFORMATION, FileName) + name_bytes);
    case FileNamesInformation:
        return dir_query_align((ULONG)offsetof(FILE_NAMES_INFORMATION, FileName) + name_bytes);
    /* the "Id" classes: GetFileInformationByHandleEx(FileIdBothDirectoryInfo) and friends - Rust's
     * std::fs::remove_dir_all enumerates with FileIdBothDirectoryInfo; without them it failed with
     * ERROR_INVALID_PARAMETER (rustc: "failed to remove temporary directory: Invalid parameter
     * (os error 87)" when building any crate's archive) */
    case FileIdBothDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_ID_BOTH_DIR_INFORMATION, FileName) + name_bytes);
    case MYOS_FileIdFullDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_ID_FULL_DIR_INFORMATION, FileName) + name_bytes);
    case MYOS_FileIdExtdDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_ID_EXTD_DIR_INFORMATION, FileName) + name_bytes);
    case MYOS_FileIdExtdBothDirectoryInformation:
        return dir_query_align((ULONG)offsetof(FILE_ID_EXTD_BOTH_DIR_INFORMATION, FileName) + name_bytes);
    default:
        return 0;
    }
}

static int dir_query_class_has_id(FILE_INFORMATION_CLASS info_class)
{
    int c = (int)info_class;
    return c == FileIdBothDirectoryInformation || c == MYOS_FileIdFullDirectoryInformation ||
           c == MYOS_FileIdExtdDirectoryInformation || c == MYOS_FileIdExtdBothDirectoryInformation;
}

/* a listed name (UTF-8, len bytes) as UTF-16; DIRQ_NAME_MAX WCHARs at most */
#define DIRQ_NAME_MAX 300
static ULONG dir_query_wide_len(const char *src, ULONG len)
{
    ULONG n = (ULONG)myos_utf8_to_wide(src, (int)len, NULL, 0);
    return n > DIRQ_NAME_MAX ? DIRQ_NAME_MAX : n;
}
static void dir_query_fill_name(WCHAR *dst, const char *src, ULONG len)
{
    myos_utf8_to_wide(src, (int)len, dst, DIRQ_NAME_MAX);
}

static LONGLONG fat_datetime_to_nttime(uint16_t fat_time, uint16_t fat_date);

static void dir_query_make_child_path(char *out, size_t out_len,
                                      const char *base, const char *name,
                                      ULONG name_len)
{
    size_t pos;

    if (!out || !out_len) return;
    out[0] = '\0';
    if (!base || !name) return;

    strncpy(out, base, out_len - 1);
    out[out_len - 1] = '\0';
    normalize_slashes(out);
    trim_trailing_slashes(out);
    pos = strlen(out);

    if (pos && out[pos - 1] != '\\' && out[pos - 1] != '/') {
        if (pos + 1 < out_len) out[pos++] = '\\';
    }
    for (ULONG i = 0; i < name_len && pos + 1 < out_len; i++) {
        char c = name[i];
        out[pos++] = (c == '/') ? '\\' : c;
    }
    out[pos] = '\0';
}

/* The times of a path as Windows reports them: nt[0] creation, nt[1] last write, nt[2] change,
 * nt[3] last access.  NTFS keeps all four in 100-ns units (myos_file_times_get); other file systems
 * have the one DOS time (2-s steps).  Programs set times and compare them later (Office's
 * Click-to-Run, build tools, sync programs): a rounded or merged time is "changed". */
static void myos_path_times(const char *path, LONGLONG nt[4])
{
    uint64_t t[4];
    uint16_t fat_time = 0, fat_date = 0;

    nt[0] = nt[1] = nt[2] = nt[3] = 0;
    if (!path || !path[0]) return;
    if (myos_file_times_get(path, t) == 0) {
        nt[0] = (LONGLONG)t[0]; nt[1] = (LONGLONG)t[1]; nt[2] = (LONGLONG)t[2]; nt[3] = (LONGLONG)t[3];
        return;
    }
    if (myos_get_filetime(path, &fat_time, &fat_date) >= 0)
        nt[0] = nt[1] = nt[2] = nt[3] = fat_datetime_to_nttime(fat_time, fat_date);
}

static void dir_query_entry_times(const char *dir_path, const char *name, ULONG name_len, LONGLONG nt[4])
{
    char child_path[512];

    dir_query_make_child_path(child_path, sizeof(child_path), dir_path, name, name_len);
    myos_path_times(child_path, nt);
}

static LONGLONG dir_query_parse_decimal(const char *start, const char *end)
{
    LONGLONG value = 0;

    while (start < end && *start >= '0' && *start <= '9') {
        value = value * 10 + (*start - '0');
        start++;
    }
    return value;
}

static int dir_query_parse_line(char *line, char *entry_end, char *type_out,
                                char **name_out, ULONG *name_len_out,
                                LONGLONG *size_out)
{
    char *name;
    char *size_start;
    char *p;

    if (!line || !entry_end || line >= entry_end) return -1;
    *type_out = *line++;
    if (line < entry_end && *line == ' ') line++;

    name = line;
    size_start = entry_end;
    while (size_start > name && size_start[-1] == ' ') size_start--;
    p = size_start;
    while (p > name && p[-1] >= '0' && p[-1] <= '9') p--;
    if (p > name && p < size_start && p[-1] == ' ') {
        char *name_end = p - 1;
        while (name_end > name && name_end[-1] == ' ') name_end--;
        *name_out = name;
        *name_len_out = (ULONG)(name_end - name);
        *size_out = dir_query_parse_decimal(p, size_start);
        return (*name_len_out > 0) ? 0 : -1;
    }

    p = name;
    while (p < entry_end && *p != ' ') p++;
    *name_out = name;
    *name_len_out = (ULONG)(p - name);
    *size_out = 0;
    return (*name_len_out > 0) ? 0 : -1;
}

static void dir_query_fill_entry(void *buffer, ULONG entry_size,
                                 FILE_INFORMATION_CLASS info_class,
                                 ULONG file_index, ULONG attrs,
                                 LONGLONG size, const LONGLONG *nt,
                                 const char *name, ULONG name_len, uint64_t file_id)
{
    ULONG name_bytes = dir_query_wide_len(name, name_len) * (ULONG)sizeof(WCHAR);
    LONGLONG file_size = (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 0 : size;
    if (file_size < 0) file_size = 0;

    memset(buffer, 0, entry_size);

    switch ((int)info_class) {
    case FileDirectoryInformation: {
        FILE_DIRECTORY_INFORMATION *info = (FILE_DIRECTORY_INFORMATION *)buffer;
        info->FileIndex = file_index;
        info->CreationTime.QuadPart = nt[0];
        info->LastAccessTime.QuadPart = nt[3];
        info->LastWriteTime.QuadPart = nt[1];
        info->ChangeTime.QuadPart = nt[2];
        info->EndOfFile.QuadPart = file_size;
        info->AllocationSize.QuadPart = file_size;
        info->FileAttributes = attrs;
        info->FileNameLength = name_bytes;
        dir_query_fill_name(info->FileName, name, name_len);
        break;
    }
    case FileFullDirectoryInformation: {
        FILE_FULL_DIR_INFORMATION *info = (FILE_FULL_DIR_INFORMATION *)buffer;
        info->FileIndex = file_index;
        info->CreationTime.QuadPart = nt[0];
        info->LastAccessTime.QuadPart = nt[3];
        info->LastWriteTime.QuadPart = nt[1];
        info->ChangeTime.QuadPart = nt[2];
        info->EndOfFile.QuadPart = file_size;
        info->AllocationSize.QuadPart = file_size;
        info->FileAttributes = attrs;
        info->FileNameLength = name_bytes;
        dir_query_fill_name(info->FileName, name, name_len);
        break;
    }
    case FileBothDirectoryInformation: {
        FILE_BOTH_DIR_INFORMATION *info = (FILE_BOTH_DIR_INFORMATION *)buffer;
        info->FileIndex = file_index;
        info->CreationTime.QuadPart = nt[0];
        info->LastAccessTime.QuadPart = nt[3];
        info->LastWriteTime.QuadPart = nt[1];
        info->ChangeTime.QuadPart = nt[2];
        info->EndOfFile.QuadPart = file_size;
        info->AllocationSize.QuadPart = file_size;
        info->FileAttributes = attrs;
        info->FileNameLength = name_bytes;
        info->ShortNameLength = 0;
        dir_query_fill_name(info->FileName, name, name_len);
        break;
    }
    case FileNamesInformation: {
        FILE_NAMES_INFORMATION *info = (FILE_NAMES_INFORMATION *)buffer;
        info->FileIndex = file_index;
        info->FileNameLength = name_bytes;
        dir_query_fill_name(info->FileName, name, name_len);
        break;
    }
#define DIRQ_COMMON(info) do { \
        (info)->FileIndex = file_index; \
        (info)->CreationTime.QuadPart = nt[0]; (info)->LastAccessTime.QuadPart = nt[3]; \
        (info)->LastWriteTime.QuadPart = nt[1]; (info)->ChangeTime.QuadPart = nt[2]; \
        (info)->EndOfFile.QuadPart = file_size; (info)->AllocationSize.QuadPart = file_size; \
        (info)->FileAttributes = attrs; (info)->FileNameLength = name_bytes; \
        dir_query_fill_name((info)->FileName, name, name_len); } while (0)
    /* FileId = the file's FileInternalInformation IndexNumber (see file_index_for_path) */
    case FileIdBothDirectoryInformation: {
        FILE_ID_BOTH_DIR_INFORMATION *info = (FILE_ID_BOTH_DIR_INFORMATION *)buffer;
        DIRQ_COMMON(info);
        info->FileId.QuadPart = (LONGLONG)file_id;
        break;
    }
    case MYOS_FileIdFullDirectoryInformation: {
        FILE_ID_FULL_DIR_INFORMATION *info = (FILE_ID_FULL_DIR_INFORMATION *)buffer;
        DIRQ_COMMON(info);
        info->FileId.QuadPart = (LONGLONG)file_id;
        break;
    }
    case MYOS_FileIdExtdDirectoryInformation: {
        FILE_ID_EXTD_DIR_INFORMATION *info = (FILE_ID_EXTD_DIR_INFORMATION *)buffer;
        DIRQ_COMMON(info);
        memcpy(info->FileId, &file_id, sizeof(file_id));
        break;
    }
    case MYOS_FileIdExtdBothDirectoryInformation: {
        FILE_ID_EXTD_BOTH_DIR_INFORMATION *info = (FILE_ID_EXTD_BOTH_DIR_INFORMATION *)buffer;
        DIRQ_COMMON(info);
        memcpy(info->FileId, &file_id, sizeof(file_id));
        break;
    }
#undef DIRQ_COMMON
    default:
        break;
    }
}

static void fill_basic_information(FILE_BASIC_INFORMATION *info, const char *path, ULONG attrs)
{
    LONGLONG nt[4];

    memset(info, 0, sizeof(*info));
    myos_path_times(path, nt);
    info->CreationTime.QuadPart = nt[0];
    info->LastAccessTime.QuadPart = nt[3];
    info->LastWriteTime.QuadPart = nt[1];
    info->ChangeTime.QuadPart = nt[2];
    info->FileAttributes = attrs;
}

static int filetime_is_leap_year(int year)
{
    return ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0));
}

static LONGLONG fat_datetime_to_nttime(uint16_t fat_time, uint16_t fat_date)
{
    static const int mdays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int year = ((fat_date >> 9) & 0x7f) + 1980;
    int month = (fat_date >> 5) & 0x0f;
    int day = fat_date & 0x1f;
    int hour = (fat_time >> 11) & 0x1f;
    int minute = (fat_time >> 5) & 0x3f;
    int second = (fat_time & 0x1f) * 2;
    int64_t days = 0;

    if (month < 1 || month > 12 || day < 1 || day > 31) return 0;
    if (day > mdays[month] + ((month == 2 && filetime_is_leap_year(year)) ? 1 : 0))
        return 0;

    for (int y = 1601; y < year; y++) days += 365 + filetime_is_leap_year(y);
    for (int m = 1; m < month; m++) {
        days += mdays[m];
        if (m == 2 && filetime_is_leap_year(year)) days++;
    }
    days += day - 1;

    return (days * 86400LL + hour * 3600LL + minute * 60LL + second) * 10000000LL;
}

static void fill_network_open_information(FILE_NETWORK_OPEN_INFORMATION *info,
                                          const char *path, LONGLONG size, ULONG attrs)
{
    LONGLONG nt[4];

    memset(info, 0, sizeof(*info));
    myos_path_times(path, nt);

    info->CreationTime.QuadPart = nt[0];
    info->LastAccessTime.QuadPart = nt[3];
    info->LastWriteTime.QuadPart = nt[1];
    info->ChangeTime.QuadPart = nt[2];
    info->AllocationSize.QuadPart = (size >= 0) ? size : 0;
    info->EndOfFile.QuadPart = (size >= 0) ? size : 0;
    info->FileAttributes = attrs;
}

/* AllocationSize: the room a file takes on the disk.  The kernel is asked for one with holes only; a small file lies in its record, any other one takes whole clusters. */
static LONGLONG file_room(int fd, LONGLONG size, ULONG attrs)
{
    uint64_t room = 0;
    if (size <= 0 || (attrs & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    if ((attrs & 0x200) && fd >= 0 && myos_file_ctl(fd, MYOS_SPARSE_ROOM, 0, &room, sizeof(room)) >= 0) return (LONGLONG)room;
    return size <= 600 ? (size + 7) & ~7ll : (size + 4095) & ~4095ll;
}

static NTSTATUS last_error_status(const char *what, const char *path, long long a);
/* FSCTL_SET_SPARSE, FSCTL_SET_ZERO_DATA, FSCTL_QUERY_ALLOCATED_RANGES (probe build/apptest/apps/sparse.c) */
NTSTATUS ntdll_file_sparse_fsctl(HANDLE h, ULONG code, void *in, ULONG in_len, void *out, ULONG out_len, ULONG_PTR *info)
{
    const LONGLONG *v = (const LONGLONG *)in;
    uint64_t io[2] = {0, 0};
    char path[512];
    int fd = nt_handle_to_myos_fd(h), r;

    *info = 0;
    if (ntdll_get_dir_handle_path(h, path, sizeof(path)) >= 0) return STATUS_INVALID_PARAMETER;
    if (fd < 0) return STATUS_INVALID_HANDLE;
    if (code == 0x000900C4)
        r = myos_file_ctl(fd, in && in_len && !*(const unsigned char *)in ? MYOS_SPARSE_CLEAR : MYOS_SPARSE_SET, 0, 0, 0);
    else {
        if (!in || in_len < 16 || v[0] < 0 || v[1] < 0 || (code == 0x000980C8 && v[1] < v[0])) return STATUS_INVALID_PARAMETER;
        io[0] = (uint64_t)v[0]; io[1] = (uint64_t)v[1];
        if (code == 0x000980C8) r = myos_file_ctl(fd, MYOS_SPARSE_ZERO, io, 0, 0);
        else {
            ULONG max = out ? out_len / 16 : 0;
            r = myos_file_ctl(fd, MYOS_SPARSE_RANGES, io, (uint64_t *)out, max * 16);
            if (r > 0 && !max) return STATUS_BUFFER_TOO_SMALL;
            if (r >= 0) *info = ((ULONG)r < max ? (ULONG)r : max) * 16;
            if (r >= 0 && (ULONG)r > max) return STATUS_BUFFER_OVERFLOW;
        }
    }
    if (r == -2) return STATUS_INVALID_DEVICE_REQUEST;
    if (r < 0 && myos_get_last_error() == 11) return (NTSTATUS)0xC0000054;      /* STATUS_FILE_LOCK_CONFLICT */
    return r < 0 ? last_error_status("holes", "", (long long)code) : STATUS_SUCCESS;
}

static void fill_standard_information(FILE_STANDARD_INFORMATION *info, LONGLONG size, LONGLONG room,
                                      int is_directory, int delete_pending)
{
    memset(info, 0, sizeof(*info));
    info->AllocationSize.QuadPart = room;
    info->EndOfFile.QuadPart = size;
    info->NumberOfLinks = 1;
    info->DeletePending = delete_pending ? 1 : 0;
    info->Directory = is_directory ? 1 : 0;
}

/* [NTDLL-FILE] a file operation that fails with STATUS_UNSUCCESSFUL (= ERROR_GEN_FAILURE 0x1f for
 * Win32 callers: "ConvertWinError received an unrecognized WinError: 0x1f" in Firefox) names itself */
extern void ntdll_fd_close_dump(int fd);
static NTSTATUS nt_fail_log(const char *what, const char *path, long long a)
{
    static int logged;
    if (logged++ < 40) {
        extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
        char line[400];
        _snprintf(line, sizeof(line) - 1, "[NTDLL-FILE] %s '%s' (%lld) failed -> STATUS_UNSUCCESSFUL tid=%d\n",
                  what, path ? path : "?", a, (int)myos_thread_self());
        line[sizeof(line) - 1] = 0;
        myos_print(line);
    }
    return STATUS_UNSUCCESSFUL;
}

/* The kernel's last error -> the NT status Win32 callers understand (1 = not found, 2 = access
 * denied, 4 = disk full, 5 = already exists; myos.h MYOS_ERR_*).  Anything else is logged and
 * becomes STATUS_UNSUCCESSFUL. */
#ifndef STATUS_DISK_FULL
#define STATUS_DISK_FULL ((NTSTATUS)0xC000007F)
#endif
static NTSTATUS last_error_status(const char *what, const char *path, long long a)
{
    switch (myos_get_last_error()) {
    case 1: return STATUS_OBJECT_NAME_NOT_FOUND;
    case 2: return STATUS_ACCESS_DENIED;
    case 4: return STATUS_DISK_FULL;
    case 5: return STATUS_OBJECT_NAME_COLLISION;
    default: return nt_fail_log(what, path, a);
    }
}

/* A directory could not be created: Windows says STATUS_OBJECT_PATH_NOT_FOUND when the parent is
 * missing - Firefox (nsIFile::Create recursive, CreateAllAncestors) relies on ERROR_PATH_NOT_FOUND
 * to create the parents first.  STATUS_UNSUCCESSFUL (ERROR_GEN_FAILURE, "ConvertWinError received
 * an unrecognized WinError: 0x1f") made it give up: no extensions\staged, no updates, no Temp\firefox. */
static NTSTATUS dir_create_fail_status(const char *path)
{
    uint8_t attr = 0;
    char parent[512];
    size_t n = strlen(path);
    if (myos_get_last_error() == MYOS_ERR_ALREADY_EXISTS) return STATUS_OBJECT_NAME_COLLISION;          /* somebody else was faster */
    while (n > 0 && (path[n - 1] == '\\' || path[n - 1] == '/')) n--;   /* "a\b\" */
    while (n > 0 && path[n - 1] != '\\' && path[n - 1] != '/') n--;     /* drop the last component */
    while (n > 1 && (path[n - 1] == '\\' || path[n - 1] == '/') && path[n - 2] != ':') n--;
    if (n >= 2 && n < sizeof(parent) - 1) {
        memcpy(parent, path, n);
        parent[n] = 0;
        if (myos_get_attrib(parent, &attr) < 0 || !(attr & 0x10)) return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    return last_error_status("mkdir", path, 0);
}

static NTSTATUS fill_name_information(const char *path, void *buffer, ULONG length,
                                      PIO_STATUS_BLOCK iosb)
{
    FILE_NAME_INFORMATION *info = (FILE_NAME_INFORMATION *)buffer;
    char query_name[512];
    ULONG total_name_bytes;
    ULONG available_name_bytes;
    ULONG to_copy_chars;

    if (length < sizeof(info->FileNameLength))
        return iosb_return(iosb, STATUS_INFO_LENGTH_MISMATCH, 0);

    if (myos_path_to_query_name(path ? path : "\\", query_name, sizeof(query_name)) < 0)
        return iosb_return(iosb, nt_fail_log("query-name", path, 0), 0);

    {
        WCHAR wq[512];
        ULONG wn = (ULONG)myos_utf8_to_wide(query_name, (int)strlen(query_name), wq, 512);
        total_name_bytes = (ULONG)(wn * sizeof(WCHAR));
        info->FileNameLength = total_name_bytes;
        available_name_bytes = length - offsetof(FILE_NAME_INFORMATION, FileName);
        to_copy_chars = available_name_bytes / sizeof(WCHAR);
        if (to_copy_chars > wn) to_copy_chars = wn;
        for (ULONG i = 0; i < to_copy_chars; i++) info->FileName[i] = wq[i];
    }

    if (available_name_bytes < total_name_bytes)
        return iosb_return(iosb, STATUS_BUFFER_OVERFLOW, length);
    return iosb_return(iosb, STATUS_SUCCESS,
                       offsetof(FILE_NAME_INFORMATION, FileName) + total_name_bytes);
}

/* FileHardLinkInformation: every name of the file with the number of its folder (FindFirstFileNameW, `fsutil hardlink list`).  { bytes needed, entries,
 * entries: { next, 4 pad, parent number, name length in characters, name } } */
static NTSTATUS fill_link_information(const char *path, void *buffer, ULONG length, PIO_STATUS_BLOCK iosb)
{
    unsigned char *o = (unsigned char *)buffer;
    char *list = NULL, one[1024];
    ULONG used = 8, need = 8, last = 0;
    int n = 1, count = 0;
    uint32_t cap = 65536;
    const char *p;

    if (length < 8) return iosb_return(iosb, STATUS_INFO_LENGTH_MISMATCH, 0);
    if (!path || !path[0] || path[1] != ':' || strlen(path) > sizeof(one) - 2) return iosb_return(iosb, STATUS_INVALID_PARAMETER, 0);
    memcpy(one, path, strlen(path) + 1);
    one[strlen(path) + 1] = 0;
    p = one;
    if (file_links_for_path(path) > 1) {
        list = (char *)myos_alloc(cap);
        if (!list) return iosb_return(iosb, STATUS_NO_MEMORY, 0);
        n = myos_paths_by_id(path[0], file_index_for_path(path), list, cap);
        if (n > 0 && list[0]) p = list;
    }
    memset(o, 0, 8);
    for (; *p; p += strlen(p) + 1) {
        WCHAR w[260];
        char up[1024];
        const char *leaf = p;
        uint64_t id;
        int k;
        ULONG size;
        for (const char *q = p; *q; q++) if (*q == '\\') leaf = q + 1;
        memcpy(up, p, (size_t)(leaf - p));
        up[leaf - p] = 0;
        if (leaf - p > 3) up[leaf - p - 1] = 0;
        k = *leaf ? myos_utf8_to_wide(leaf, (int)strlen(leaf), w, 259) : (w[0] = '.', 1);
        size = (20 + (ULONG)k * 2 + 7) & ~7u;
        need = ((need + 7) & ~7u) + size;
        if (used + size > length) continue;
        memset(o + used, 0, size);
        if (last) { ULONG d = used - last; memcpy(o + last, &d, 4); }
        id = file_index_for_path(*leaf ? up : p);
        memcpy(o + used + 8, &id, 8);
        memcpy(o + used + 16, &k, 4);
        memcpy(o + used + 20, w, (size_t)k * 2);
        last = used;
        used += size;
        count++;
    }
    if (list) myos_free(list);
    memcpy(o, &need, 4);
    memcpy(o + 4, &count, 4);
    return iosb_return(iosb, used < need ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS, used);
}

static NTSTATUS fill_all_information(const char *path, ACCESS_MASK desired_access,
                                     ULONG create_options, int delete_pending,
                                     LONGLONG size, LONGLONG room, LONGLONG position, ULONG attrs,
                                     void *buffer, ULONG length, PIO_STATUS_BLOCK iosb)
{
    FILE_ALL_INFORMATION *info = (FILE_ALL_INFORMATION *)buffer;
    ULONG name_header;
    ULONG available_name_bytes;
    FILE_NAME_INFORMATION *name_info;
    NTSTATUS status;

    if (length < offsetof(FILE_ALL_INFORMATION, NameInformation.FileName))
        return iosb_return(iosb, STATUS_INFO_LENGTH_MISMATCH, 0);

    memset(info, 0, length);
    fill_basic_information(&info->BasicInformation, path, attrs);
    fill_standard_information(&info->StandardInformation, size, room,
                              !!(attrs & FILE_ATTRIBUTE_DIRECTORY), delete_pending);
    info->StandardInformation.NumberOfLinks = file_links_for_path(path);
    info->InternalInformation.IndexNumber.QuadPart = file_index_for_path(path);
    info->EaInformation.EaSize = 0;
    info->AccessInformation.AccessFlags = map_file_generic_access(desired_access);
    info->PositionInformation.CurrentByteOffset.QuadPart = position;
    info->ModeInformation.Mode = create_options &
        (FILE_SYNCHRONOUS_IO_NONALERT | FILE_SEQUENTIAL_ONLY | FILE_DELETE_ON_CLOSE);
    info->AlignmentInformation.AlignmentRequirement = 1;

    name_header = offsetof(FILE_ALL_INFORMATION, NameInformation.FileName);
    available_name_bytes = length - name_header;
    name_info = &info->NameInformation;
    status = fill_name_information(path, name_info,
                                   available_name_bytes + offsetof(FILE_NAME_INFORMATION, FileName),
                                   iosb);
    if (status == STATUS_SUCCESS) {
        if (iosb) iosb->Information = name_header + name_info->FileNameLength;
        return status;
    }
    if (status == STATUS_BUFFER_OVERFLOW && iosb) {
        iosb->Status = STATUS_BUFFER_OVERFLOW;
        iosb->Information = length;
    }
    return status;
}

/* NtQueryDirectoryFile masks follow FsRtlIsNameInExpression: besides '*' and '?' there are the
 * DOS wildcards kernelbase's fixup_mask() produces - '"' (DOS_DOT: a '.' or nothing at the end of
 * the name), '>' (DOS_QM: one character, or nothing at a '.' / the end) and '<' (DOS_STAR: any
 * characters up to the last '.').  FindFirstFile("dir\*.*") arrives as "*\"*"; the old matcher
 * compared '"' literally, matched nothing at all (not even "." and "..") and every "*.*" search
 * failed with ERROR_NO_MORE_FILES - NSIS' Locate found no file, so Mozilla's installers (Thunderbird)
 * copied none of their program files.  Port of Wine's match_filename_part (ntdll/unix/file.c).
 * Both are compared as UTF-16 with NTFS' idea of upper case: FindFirstFile("ärger.txt") finds "ÄRGER.txt", and
 * '?' stands for a letter, not for a byte of it. */
static int nt_mask_wild(WCHAR c) { return c == '*' || c == '?' || c == '<' || c == '>'; }
static WCHAR nt_mask_up(WCHAR c) { return c >= 0x80 ? RtlUpcaseUnicodeChar(c) : (c >= 'a' && c <= 'z') ? (WCHAR)(c - 32) : c; }

static int nt_mask_part(const WCHAR *name, const WCHAR *name_end, const WCHAR *mask, const WCHAR *mask_end)
{
    WCHAR c;

    while (name < name_end && mask < mask_end) {
        switch (*mask) {
        case '*':
            mask++;
            while (mask < mask_end && *mask == '*') mask++;
            if (mask == mask_end) return 1;
            while (name < name_end) {
                c = *mask == '"' ? '.' : *mask;
                if (!nt_mask_wild(c))
                    while (name < name_end && nt_mask_up(*name) != nt_mask_up(c)) name++;
                if (nt_mask_part(name, name_end, mask, mask_end)) return 1;
                ++name;
            }
            break;
        case '<': {
            const WCHAR *next_dot;
            int had_dot = 0;

            ++mask;
            while (name < name_end) {
                next_dot = name;
                while (next_dot < name_end && *next_dot != '.') ++next_dot;
                if (next_dot == name_end && had_dot) break;
                if (next_dot < name_end) {
                    had_dot = 1;
                    ++next_dot;
                }
                if (mask < mask_end) {
                    while (name < next_dot) {
                        c = *mask == '"' ? '.' : *mask;
                        if (!nt_mask_wild(c))
                            while (name < next_dot && nt_mask_up(*name) != nt_mask_up(c)) name++;
                        if (nt_mask_part(name, name_end, mask, mask_end)) return 1;
                        ++name;
                    }
                }
                name = next_dot;
            }
            break;
        }
        case '?':
            mask++;
            name++;
            break;
        case '>':
            mask++;
            if (*name == '.') {
                while (mask < mask_end && *mask == '>') mask++;
                if (mask == mask_end) name++;
            } else
                name++;
            break;
        default:
            c = *mask == '"' ? '.' : *mask;
            if (nt_mask_up(c) != nt_mask_up(*name)) return 0;
            mask++;
            name++;
            break;
        }
    }
    while (mask < mask_end && (*mask == '*' || *mask == '<' || *mask == '"' || *mask == '>'))
        mask++;
    return name == name_end && mask == mask_end;
}

static int match_pattern_ci(const char *name, const char *pattern)
{
    WCHAR n[260], m[260];
    int nl, ml;

    if (!pattern || !pattern[0]) return 1;
    if (!name) return 0;
    nl = myos_utf8_to_wide(name, (int)strlen(name), n, 259);
    ml = myos_utf8_to_wide(pattern, (int)strlen(pattern), m, 259);
    if (nl == 2 && n[0] == '.' && n[1] == '.') nl = 1;         /* ".." matches like "." (Windows) */
    return nt_mask_part(n, n + nl, m, m + ml);
}

/* --------------------------------------------------------------------------
 * NtCreateFile — Open or create a file
 * -------------------------------------------------------------------------- */
static NTSTATUS NtCreateFile_impl(
    HANDLE *FileHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock,
    PLARGE_INTEGER AllocationSize,
    ULONG FileAttributes,
    ULONG ShareAccess,
    ULONG CreateDisposition,
    ULONG CreateOptions,
    PVOID EaBuffer,
    ULONG EaLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("AllocationSize", AllocationSize);
    DBG_SEP(); DBG_ARG_UINT("FileAttributes", FileAttributes);
    DBG_SEP(); DBG_ARG_UINT("ShareAccess", ShareAccess);
    DBG_SEP(); DBG_ARG_UINT("CreateDisposition", CreateDisposition);
    DBG_SEP(); DBG_ARG_UINT("CreateOptions", CreateOptions);
    DBG_SEP(); DBG_ARG_HEX("EaBuffer", EaBuffer);
    DBG_SEP(); DBG_ARG_UINT("EaLength", EaLength);
    DBG_END_ARGS();

    if (!FileHandle || !ObjectAttributes || !ObjectAttributes->ObjectName)
        return STATUS_INVALID_PARAMETER;
    if ((EaBuffer && EaLength) || (!EaBuffer && EaLength))
        return iosb_return(IoStatusBlock, STATUS_EAS_NOT_SUPPORTED, 0);
    if (AllocationSize && AllocationSize->QuadPart < 0)
        return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);

    if (is_mountmgr_path(ObjectAttributes)) {
        /* the mount manager: volume enumeration (see "Volumes"); it used to be NAME_NOT_FOUND */
        if (CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OPEN_IF)
            return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
        *FileHandle = (HANDLE)(intptr_t)MYOS_NT_MOUNTMGR_HANDLE;
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, FILE_OPENED);
    }

    if (is_pipe_device_path(ObjectAttributes)) {
        if (CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OPEN_IF)
            return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
        *FileHandle = (HANDLE)(intptr_t)MYOS_NT_PIPE_DEVICE_HANDLE;
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, FILE_OPENED);
    }

    /* The client end of a pipe opened relative to its server handle with an empty name (Rust's
     * std::process anon_pipe since 1.83: NtCreateNamedPipeFile on \??\PIPE\ without a name, then
     * NtOpenFile(RootDirectory = server, no name); Windows' CreatePipe works the same way).  Before,
     * the open failed - cargo: "could not execute process `rustc -vV` ... Invalid parameter (os error 87)". */
    if (ObjectAttributes->RootDirectory && !ObjectAttributes->ObjectName->Length) {
        myos_npipe_track_t *srv = get_npipe_track(ObjectAttributes->RootDirectory);
        if (srv) {
            char pipe_name[256];
            int endpoint;
            NTSTATUS status;
            if (!npipe_client_disposition_ok(CreateDisposition))
                return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
            strncpy(pipe_name, srv->name, sizeof(pipe_name) - 1);
            pipe_name[sizeof(pipe_name) - 1] = 0;
            if (!pipe_name[0]) myos_npipe_get_name(srv->endpoint_id, pipe_name, sizeof(pipe_name));
            endpoint = pipe_name[0] ? myos_npipe_connect(pipe_name) : -1;
            if (endpoint < 0)
                return iosb_return(IoStatusBlock, STATUS_PIPE_NOT_AVAILABLE, 0);
            status = npipe_handle_new(endpoint, ObjectAttributes, DesiredAccess, ShareAccess, CreateOptions, pipe_name, FileHandle);
            return iosb_return(IoStatusBlock, status, status == STATUS_SUCCESS ? FILE_OPENED : 0);
        }
    }

    /* a device of a Windows kernel driver running in a driver host process, or a link to one
     * (ntdll_myos_device.c) */
    if (ObjectAttributes->ObjectName->Buffer) {
        extern int ntdll_device_open(const WCHAR *name, unsigned chars, ACCESS_MASK access, ULONG sharing,
                                     ULONG options, HANDLE *handle, NTSTATUS *status);
        NTSTATUS dev_status = STATUS_SUCCESS;
        if (ntdll_device_open(ObjectAttributes->ObjectName->Buffer, ObjectAttributes->ObjectName->Length / 2,
                              DesiredAccess, ShareAccess, CreateOptions, FileHandle, &dev_status))
            return iosb_return(IoStatusBlock, dev_status, NT_SUCCESS(dev_status) ? FILE_OPENED : 0);
    }

    /* \Device\Nsi (nsi.dll opens \\.\Nsi = \??\Nsi): iphlpapi's interface/address/route tables
     * (ntdll_myos_nsi.c) */
    if (ObjectAttributes->ObjectName->Buffer &&
        (nt_path_equals_ascii_ci(ObjectAttributes->ObjectName->Buffer,
                                 ObjectAttributes->ObjectName->Length / 2, "\\Device\\Nsi") ||
         nt_path_equals_ascii_ci(ObjectAttributes->ObjectName->Buffer,
                                 ObjectAttributes->ObjectName->Length / 2, "\\??\\Nsi") ||
         nt_path_equals_ascii_ci(ObjectAttributes->ObjectName->Buffer,
                                 ObjectAttributes->ObjectName->Length / 2, "\\\\.\\Nsi"))) {
        extern NTSTATUS ntdll_nsi_open(HANDLE *handle_out);
        NTSTATUS nsi_status = ntdll_nsi_open(FileHandle);
        return iosb_return(IoStatusBlock, nsi_status, NT_SUCCESS(nsi_status) ? FILE_OPENED : 0);
    }

    /* \Device\Afd: Winsock socket handle (ws2_32 -> ntdll_myos_afd.c).  "\Device\Afd\<name>" is the
     * same device - AFD ignores the file name: wepoll (the JDK's default Selector on Windows, e.g.
     * Gradle's daemon connections) opens "\Device\Afd\Wepoll" and Rust's mio "\Device\Afd\Mio" as
     * helper handles for IOCTL_AFD_POLL.  Refused (OBJECT_NAME_NOT_FOUND), wepoll's epoll_ctl failed,
     * the JDK ignores that, and every Selector.select() waited for ever: the Gradle build hung after
     * the launcher/daemon handshake. */
    if (ObjectAttributes->ObjectName->Buffer &&
        (nt_path_equals_ascii_ci(ObjectAttributes->ObjectName->Buffer,
                                 ObjectAttributes->ObjectName->Length / 2, "\\Device\\Afd") ||
         nt_path_has_prefix_ascii_ci(ObjectAttributes->ObjectName->Buffer,
                                     ObjectAttributes->ObjectName->Length / 2, "\\Device\\Afd\\"))) {
        extern NTSTATUS ntdll_afd_open(HANDLE *handle_out);
        extern int ntdll_afd_set_handle_inherit(HANDLE h, int inherit);
        NTSTATUS afd_status = ntdll_afd_open(FileHandle);
        /* ws2_32 opens with OBJ_INHERIT unless WSA_FLAG_NO_HANDLE_INHERIT: GetHandleInformation reports it */
        if (NT_SUCCESS(afd_status) && (ObjectAttributes->Attributes & 0x2 /* OBJ_INHERIT */))
            ntdll_afd_set_handle_inherit(*FileHandle, 1);
        return iosb_return(IoStatusBlock, afd_status, NT_SUCCESS(afd_status) ? FILE_OPENED : 0);
    }

    /* DOS console device names: RtlDosPathNameToNtPathName turns CONIN$ /
     * CONOUT$ / CON into \??\CONIN$ etc. (cmd.exe reopens its stdin that way). */
    if (ObjectAttributes->ObjectName->Buffer && !ObjectAttributes->RootDirectory) {
        const WCHAR *nm = ObjectAttributes->ObjectName->Buffer;
        USHORT len = ObjectAttributes->ObjectName->Length / sizeof(WCHAR);
        HANDLE ch = 0;
        if (nt_path_equals_ascii_ci(nm, len, "\\??\\CONIN$"))  ch = (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;
        else if (nt_path_equals_ascii_ci(nm, len, "\\??\\CONOUT$")) ch = (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
        else if (nt_path_equals_ascii_ci(nm, len, "\\??\\CONERR$")) ch = (HANDLE)(intptr_t)CONSOLE_HANDLE_ERROR;
        else if (nt_path_equals_ascii_ci(nm, len, "\\??\\CON"))
            ch = (HANDLE)(intptr_t)((DesiredAccess & FILE_WRITE_DATA) ? CONSOLE_HANDLE_OUTPUT : CONSOLE_HANDLE_INPUT);
        else if (nt_path_equals_ascii_ci(nm, len, "\\??\\NUL") || nt_path_equals_ascii_ci(nm, len, "\\Device\\Null"))
            ch = (HANDLE)(intptr_t)MYOS_NT_NUL_HANDLE;
        if (ch && ch != (HANDLE)(intptr_t)MYOS_NT_NUL_HANDLE && console_is_none())
            return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
        if (ch) {
            *FileHandle = ch;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, FILE_OPENED);
        }
    }

    /* Console objects opened relative to a console handle (kernelbase console.c) */
    {
        HANDLE ch = condrv_relative_to_handle(ObjectAttributes);
        if (ch) {
            *FileHandle = ch;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, FILE_OPENED);
        }
    }

    /* Check for console device paths: \Device\ConDrv\* */
    if (ObjectAttributes->ObjectName->Buffer && is_condrv_path(ObjectAttributes->ObjectName->Buffer)) {
        HANDLE ch = condrv_path_to_handle(ObjectAttributes->ObjectName->Buffer);
        if (!ch) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
        *FileHandle = ch;
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, FILE_OPENED);
    }

    {
        NTSTATUS status;
        if (mailslot_open_file(ObjectAttributes, DesiredAccess, ShareAccess, CreateOptions, FileHandle, &status))
            return iosb_return(IoStatusBlock, status, status == STATUS_SUCCESS ? FILE_OPENED : 0);
    }

    {
        char pipe_name[256];
        if (object_attributes_to_pipe_name(ObjectAttributes, pipe_name, sizeof(pipe_name)) == 0) {
            int endpoint;
            NTSTATUS status;

            if (!npipe_client_disposition_ok(CreateDisposition))
                return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);

            endpoint = myos_npipe_connect(pipe_name);
            if (endpoint < 0 && npipe_name_is_svcctl(pipe_name) && npipe_services_expected())
            {
                /* The service manager (services.exe) is started by WIN32SRV with the
                 * first Windows program and needs a moment until its RPC pipe exists:
                 * the program that asks first waits for it (up to 15 s) instead of
                 * getting "RPC server unavailable" (1722) from OpenSCManager. */
                extern int win32srv_client_ready(void);
                (void)win32srv_client_ready();   /* a console program may not have talked to WIN32SRV yet */
                for (int tries = 0; tries < 150 && endpoint < 0; tries++)
                {
                    myos_sleep(10);
                    endpoint = myos_npipe_connect(pipe_name);
                }
            }
            { extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
              ntdll_npipe_name_trace("open", pipe_name, endpoint); }
            if (endpoint < 0) {
                /* a pipe of that name whose instances are all taken, or disconnected and not listening yet, is "busy": WaitNamedPipe waits for one */
                extern int myos_npipe_wait(const char *name);
                return iosb_return(IoStatusBlock, myos_npipe_wait(pipe_name) >= 0 ? STATUS_PIPE_NOT_AVAILABLE : STATUS_OBJECT_NAME_NOT_FOUND, 0);
            }

            status = npipe_handle_new(endpoint, ObjectAttributes, DesiredAccess, ShareAccess, CreateOptions, pipe_name, FileHandle);
            return iosb_return(IoStatusBlock, status, status == STATUS_SUCCESS ? FILE_OPENED : 0);
        }
    }

    /* Convert NT path to MyOS path */
    char path[512];
    if (object_attributes_to_myos_path(ObjectAttributes, path, sizeof(path)) < 0) {
        DBG_ENTER("NTDLL-RET", "NtCreateFile-fail");
        DBG_ARG_HEX("status", (HANDLE)(intptr_t)STATUS_OBJECT_PATH_SYNTAX_BAD);
        DBG_END_ARGS();
        return iosb_return(IoStatusBlock, ObjectAttributes->RootDirectory ? STATUS_INVALID_PARAMETER : STATUS_OBJECT_PATH_SYNTAX_BAD, 0);
    }
    if (name_is_invalid(path)) return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_INVALID, 0);
    if (file_debug_salmon_path(path))
        DbgPrint("[SALMON-FILE] NtCreateFile path='%s' access=0x%lx share=0x%lx disp=%lu opts=0x%lx\n",
                 path, (unsigned long)DesiredAccess, (unsigned long)ShareAccess,
                 (unsigned long)CreateDisposition, (unsigned long)CreateOptions);

    if (!(CreateOptions & 0x00200000 /* FILE_OPEN_REPARSE_POINT */))
        myos_follow_final_link(path, sizeof(path));        /* a symbolic link as the last component */

    if (CreateDisposition == FILE_OPEN && desktop_ini_neg_cache_contains(path))
    {
        note_createfile_name_not_found_for_debug(CreateDisposition, DesiredAccess);
        return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_NOT_FOUND, 0);
    }

    /* Unconditional trace — essential to diagnose path translation. */
    {
        char buf[256];
        unsigned int nlen = ObjectAttributes->ObjectName->Length / 2;
        if (nlen > 100) nlen = 100;
        int bp = 0;
        const char pfx[] = "[NTF] NtCreateFile nt='";
        for (unsigned int k = 0; pfx[k] && bp < 240; k++) buf[bp++] = pfx[k];
        for (unsigned int k = 0; k < nlen && bp < 240; k++) {
            WCHAR c = ObjectAttributes->ObjectName->Buffer[k];
            buf[bp++] = (c >= 32 && c < 127) ? (char)c : '?';
        }
        const char mid[] = "' -> myos='";
        for (unsigned int k = 0; mid[k] && bp < 240; k++) buf[bp++] = mid[k];
        for (int k = 0; path[k] && bp < 240; k++) buf[bp++] = path[k];
        if (bp < 240) buf[bp++] = '\'';
        if (bp < 240) buf[bp++] = '\n';
        buf[bp] = '\0';
        myos_wine_filepath_debug_print(buf);
    }

    DBG_ENTER("NTDLL-RET", "NtCreateFile-path");
    DBG_ARG_STR("path", path);
    DBG_END_ARGS();

    int fd = -1;
    uint8_t attr = 0;
    uint8_t open_mode = desired_access_to_mode(DesiredAccess);

    int attr_rc = myos_get_attrib(path, &attr);
    int is_dir = (attr_rc >= 0 && (attr & 0x10));
    int exists = attr_rc >= 0;
    ULONG open_information = FILE_OPENED;
    /* what lies on a CD or DVD is only opened for reading, whatever would have become of it (measured: build/apptest/apps/disctree.c) */
    if (exists && path[0] && path[1] == ':' && volume_is_disc(path[0]) &&
        ((DesiredAccess & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | 0x40 /* FILE_DELETE_CHILD */ | DELETE | 0x000C0000 /* WRITE_DAC, WRITE_OWNER */)) ||
         (CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OPEN_IF) || (CreateOptions & FILE_DELETE_ON_CLOSE)))
        return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
    if (!is_dir && !(CreateOptions & FILE_DIRECTORY_FILE) && asks_for_folder(ObjectAttributes, path) &&
        (exists || (CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OVERWRITE)))
        return iosb_return(IoStatusBlock, STATUS_NOT_A_DIRECTORY, 0);
    NTSTATUS share_status = is_dir && CreateDisposition != FILE_CREATE ? check_dir_share(path, DesiredAccess, ShareAccess) : STATUS_SUCCESS;
    if (file_debug_salmon_path(path))
        DbgPrint("[SALMON-FILE] NtCreateFile state path='%s' attr_rc=%d attr=0x%x exists=%d is_dir=%d\n",
                 path, attr_rc, attr, exists, is_dir);

    if (share_status != STATUS_SUCCESS)
    {
        if (file_debug_salmon_path(path))
            DbgPrint("[SALMON-FILE] NtCreateFile share_fail path='%s' status=0x%lx\n",
                     path, share_status);
        return iosb_return(IoStatusBlock, share_status, 0);
    }

    if (CreateDisposition == FILE_OPEN && !is_dir && !exists &&
        is_desktop_ini_path(path)) {
        desktop_ini_neg_cache_add(path);
        return iosb_return(IoStatusBlock, ntdll_file_not_there(path), 0);
    }

    if (CreateOptions & FILE_DIRECTORY_FILE) {
        {
            char dbg[320];
            snprintf(dbg, sizeof(dbg),
                     "[NTF-DIR] path='%s' disp=%lu opts=0x%08lx share=0x%08lx access=0x%08lx exists=%d is_dir=%d\n",
                     path,
                     (unsigned long)CreateDisposition,
                     (unsigned long)CreateOptions,
                     (unsigned long)ShareAccess,
                     (unsigned long)DesiredAccess,
                     exists,
                     is_dir);
            myos_wine_filepath_debug_print(dbg);
        }
        if (!exists) {
            if (CreateDisposition == FILE_CREATE || CreateDisposition == FILE_OPEN_IF) {
                if (myos_mkdir(path) < 0) return iosb_return(IoStatusBlock, dir_create_fail_status(path), 0);
                open_information = FILE_CREATED;
                is_dir = 1;
            } else {
                note_createfile_name_not_found_for_debug(CreateDisposition, DesiredAccess);
                return iosb_return(IoStatusBlock, ntdll_file_not_there(path), 0);
            }
        } else if (CreateDisposition == FILE_CREATE) {
            return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_COLLISION, 0);
        } else if (!is_dir) {
            return iosb_return(IoStatusBlock, STATUS_NOT_A_DIRECTORY, 0);
        } else if (CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OPEN_IF) {
            return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
        }

        {
            int dirh = myos_alloc_dir_handle(path, DesiredAccess, ShareAccess, CreateOptions);
            if (dirh < 0) return iosb_return(IoStatusBlock, STATUS_INSUFFICIENT_RESOURCES, 0);
            *FileHandle = myos_dir_to_nt_handle(dirh);
        }
        DBG_ENTER("NTDLL-RET", "NtCreateFile-dir");
        DBG_ARG_STR("path", path);
        DBG_SEP(); DBG_ARG_HEX("returned_handle", *FileHandle);
        DBG_END_ARGS();
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, open_information);
    }

    if (is_dir) {
        /* Wine only refuses directories with FILE_NON_DIRECTORY_FILE. Plain
         * opens (CreateFile + FILE_FLAG_BACKUP_SEMANTICS, MoveFile, SetFileTime
         * on folders, ReadDirectoryChangesW) get a directory handle. */
        int dirh;
        /* "X:" alone (CreateFile("\\.\C:")) is the volume device, not the root folder: it opens
         * without FILE_FLAG_BACKUP_SEMANTICS on Windows.  Programs ask it for volume and storage
         * properties (Office before it reads a document out of its cache).  Here it is a handle on
         * the root; the volume queries answer on it. */
        int is_volume_dev = path[0] && path[1] == ':' && !path[2];
        if ((CreateOptions & FILE_NON_DIRECTORY_FILE) && !is_volume_dev)
            return iosb_return(IoStatusBlock, STATUS_FILE_IS_A_DIRECTORY, 0);
        if (CreateDisposition == FILE_CREATE)
            return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_COLLISION, 0);
        if (CreateDisposition != FILE_OPEN && CreateDisposition != FILE_OPEN_IF)
            return iosb_return(IoStatusBlock, STATUS_FILE_IS_A_DIRECTORY, 0);
        dirh = myos_alloc_dir_handle(path, DesiredAccess, ShareAccess, CreateOptions);
        if (dirh < 0) return iosb_return(IoStatusBlock, STATUS_INSUFFICIENT_RESOURCES, 0);
        if (CreateOptions & FILE_DELETE_ON_CLOSE) myos_dir_handles[dirh].delete_on_close = 1;
        *FileHandle = myos_dir_to_nt_handle(dirh);
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, FILE_OPENED);
    }

    if (exists && (CreateOptions & FILE_DELETE_ON_CLOSE) && (get_path_attributes(path, 0) & FILE_ATTRIBUTE_READONLY))
        return iosb_return(IoStatusBlock, (NTSTATUS)0xC0000121 /* STATUS_CANNOT_DELETE */, 0);
    /* a read-only file is not opened for writing (nor gets new streams); "whatever I may do" (MAXIMUM_ALLOWED) is everything but writing */
    if (exists ? attr & 1 : CreateDisposition != FILE_OPEN && strchr(path[0] && path[1] == ':' ? path + 2 : path, ':') != NULL) {
        int locked = exists;
        if (!exists) {
            char file[512];
            uint8_t fa = 0;
            strcpy(file, path);
            *strchr(file[0] && file[1] == ':' ? file + 2 : file, ':') = 0;
            locked = myos_get_attrib(file, &fa) >= 0 && !(fa & 0x10) && (fa & 1);
        }
        if (locked && (DesiredAccess & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA))) return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
        if (locked && (DesiredAccess & MAXIMUM_ALLOWED)) DesiredAccess = (DesiredAccess & ~MAXIMUM_ALLOWED) | (0x1F01FF & ~(FILE_WRITE_DATA | FILE_APPEND_DATA));
    }
    /* a file that is read-only, or hidden or a system file the caller does not know to be one, is not made anew */
    if (exists && (CreateDisposition == FILE_OVERWRITE || CreateDisposition == FILE_OVERWRITE_IF || CreateDisposition == FILE_SUPERSEDE)) {
        ULONG now = get_path_attributes(path, 0);
        if ((now & FILE_ATTRIBUTE_READONLY) || (now & ~FileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
            return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
    }

    if (CreateDisposition > FILE_OVERWRITE_IF) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
    if (!exists && (CreateDisposition == FILE_OPEN || CreateDisposition == FILE_OVERWRITE)) {
        if (CreateDisposition == FILE_OPEN) desktop_ini_neg_cache_add(path);
        note_createfile_name_not_found_for_debug(CreateDisposition, DesiredAccess);
        return iosb_return(IoStatusBlock, ntdll_file_not_there(path), 0);
    }
    {   /* The look, the making, the question who else has it open and the opening are one step of the kernel: "make a new one" has exactly one winner among
         * any number of threads and programs, and the share modes count between programs too (build/apptest/apps/newfile.c, sharemode.c) */
        static const uint32_t how[] = { MYOS_FILE_ANEW /* supersede */, MYOS_FILE_EXISTING, MYOS_FILE_NEW, MYOS_FILE_OR_NEW, MYOS_FILE_EMPTIED, MYOS_FILE_ANEW };
        uint32_t what = 0;
        unsigned mine = (share_read_access(DesiredAccess) ? 1 : 0) | (share_write_access(DesiredAccess) ? 2 : 0) | (share_delete_access(DesiredAccess) ? 4 : 0);
        fd = myos_open_ex(path, open_mode | how[CreateDisposition] | (CreateOptions & 0x00200000 ? FMODE_NOFOLLOW : 0), MYOS_SHARE(mine, ShareAccess & 7), &what);
        if (fd < 0) {
            int why = myos_get_last_error();
            NTSTATUS st = STATUS_UNSUCCESSFUL;
            switch (why) {
            case MYOS_ERR_ALREADY_EXISTS: return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_COLLISION, 0);
            case MYOS_ERR_SHARING:
                share_conflict_note(path, DesiredAccess, ShareAccess, what);
                return iosb_return(IoStatusBlock, STATUS_SHARING_VIOLATION, 0);
            case MYOS_ERR_FILE_NOT_FOUND: st = STATUS_OBJECT_NAME_NOT_FOUND; break;
            /* a missing folder on the way is ERROR_PATH_NOT_FOUND: installers, CopyFile into C:\\windows\\Installer, the .NET host's breadcrumbs ask for it */
            case MYOS_ERR_PATH_NOT_FOUND: st = STATUS_OBJECT_PATH_NOT_FOUND; break;
            case MYOS_ERR_ACCESS_DENIED:  st = STATUS_ACCESS_DENIED; break;
            case MYOS_ERR_DISK_FULL:      st = STATUS_DISK_FULL; break;
            case MYOS_ERR_IS_DIRECTORY:   st = STATUS_FILE_IS_A_DIRECTORY; break;
            case MYOS_ERR_MAPPED:         st = (NTSTATUS)0xC0000243; break;       /* STATUS_USER_MAPPED_FILE */
            default: break;
            }
            {   /* always on for the first 20 (2026-11-09: CopyFile of an MSI failed with ERROR_GEN_FAILURE and nothing said why) */
                static int ntf_fail_log;
                char dbg[640];
                snprintf(dbg, sizeof(dbg), "[NTF-FAIL] path='%s' disp=%lu opts=0x%08lx share=0x%08lx access=0x%08lx exists=%d mode=%u myos_err=%d\n",
                         path, (unsigned long)CreateDisposition, (unsigned long)CreateOptions, (unsigned long)ShareAccess, (unsigned long)DesiredAccess,
                         exists, (unsigned)open_mode, why);
                if (ntf_fail_log++ < 20) myos_print(dbg); else myos_wine_debug_print(dbg);
            }
            return iosb_return(IoStatusBlock, st, 0);
        }
        open_information = what == 1 ? FILE_OPENED : what == 2 ? FILE_CREATED : CreateDisposition == FILE_SUPERSEDE ? FILE_SUPERSEDED : FILE_OVERWRITTEN;
    }

    /* AllocationSize asks for room, not for a size: the new file is empty (until 2026-12-24 it got that size) */
    if (open_information != FILE_OPENED)
        maybe_apply_created_file_attributes(path, FileAttributes, 0);

    *FileHandle = myos_fd_to_nt_handle(fd);
    register_file_track(fd, path, DesiredAccess, ShareAccess, CreateOptions);
    if (file_debug_salmon_path(path))
        DbgPrint("[SALMON-FILE] NtCreateFile success path='%s' fd=%d handle=%p info=%lu\n",
                 path, fd, *FileHandle, (unsigned long)open_information);
    DBG_ENTER("NTDLL-RET", "NtCreateFile");
    DBG_ARG_STR("path", path);
    DBG_SEP(); DBG_ARG_HEX("path_fd", (HANDLE)(intptr_t)fd);
    DBG_SEP(); DBG_ARG_HEX("returned_handle", *FileHandle);
    DBG_END_ARGS();
    return iosb_return(IoStatusBlock, STATUS_SUCCESS, open_information);
}

/* --------------------------------------------------------------------------
 * NtOpenFile — Open an existing file (simplified NtCreateFile)
 * -------------------------------------------------------------------------- */
static NTSTATUS NtOpenFile_impl(
    HANDLE *FileHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock,
    ULONG ShareAccess,
    ULONG OpenOptions)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_UINT("ShareAccess", ShareAccess);
    DBG_SEP(); DBG_ARG_UINT("OpenOptions", OpenOptions);
    DBG_END_ARGS();
    return NtCreateFile(FileHandle, DesiredAccess, ObjectAttributes,
                        IoStatusBlock, NULL, 0, ShareAccess,
                        FILE_OPEN, OpenOptions, NULL, 0);
}

/* --------------------------------------------------------------------------
 * File position lock.  A read or write at an offset (ReadFile/WriteFile with an
 * OVERLAPPED offset, NtReadFile with ByteOffset) is a seek followed by the read
 * or write on the process's descriptor - two system calls.  Windows positions
 * every request atomically (the I/O manager holds the file object lock of a
 * synchronous handle for the whole request); here another thread seeking the
 * same descriptor in between made the request read or write at the other
 * thread's offset.  Seen on the 8-CPU Surface: HotSpot reads class files out of
 * lib\modules with positional ReadFile calls from several threads on one handle
 * (osSupport::read) - "ClassFormatError: Truncated class file" and "Locale
 * provider adapter CLDR cannot be instantiated" killed Gradle's daemon at start.
 * One lock per descriptor (hashed) keeps a seek and its read or write together;
 * it is held across those system calls only (nothing calls back into the
 * program under it) and is re-entrant, in case a fault or APC handler of the
 * holding thread does file I/O itself.  Threads of other processes sharing the
 * descriptor are not covered.
 * -------------------------------------------------------------------------- */
#define FILE_POS_LOCKS 64
typedef struct {
    volatile LONG owner;    /* thread id of the holder, 0 = free */
    LONG depth;
} file_pos_lock_t;
static file_pos_lock_t file_pos_locks[FILE_POS_LOCKS];

static file_pos_lock_t *file_pos_lock_acquire(int fd)
{
    file_pos_lock_t *l = &file_pos_locks[(unsigned)fd % FILE_POS_LOCKS];
    LONG me = (LONG)myos_arch_fast_tid();
    if (me <= 0) me = (LONG)myos_thread_self();
    if (me <= 0) me = -1;
    if (l->owner == me) { l->depth++; return l; }
    while (__sync_val_compare_and_swap(&l->owner, 0, me) != 0) myos_task_yield();
    l->depth = 1;
    return l;
}

static void file_pos_lock_release(file_pos_lock_t *l)
{
    if (--l->depth == 0) __sync_lock_release(&l->owner);
}

/* --------------------------------------------------------------------------
 * NtReadFile — Read from file
 * -------------------------------------------------------------------------- */
/* why a file could not get its new name: the folder is not there (installers make it then and try again - the setup of
 * the Visual C++ runtime gave up at "access denied"), the file itself is gone, else no permission */
static NTSTATUS rename_failure_status(const char *source, const char *target)
{
    char dir[512];
    int cut = -1;
    uint8_t a = 0;

    for (int i = 0; target[i] && i < (int)sizeof(dir) - 1; i++) {
        dir[i] = target[i];
        dir[i + 1] = 0;
        if (target[i] == '\\' || target[i] == '/') cut = i;
    }
    if (cut > 2) {
        dir[cut] = 0;
        if (myos_get_attrib(dir, &a) < 0 || !(a & 0x10)) return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    if (myos_get_attrib(source, &a) < 0) return STATUS_OBJECT_NAME_NOT_FOUND;
    return STATUS_ACCESS_DENIED;
}

#ifndef STATUS_PIPE_EMPTY
#define STATUS_PIPE_EMPTY ((NTSTATUS)0xC00000D9)
#endif
/* An end that does not wait (PIPE_NOWAIT = FILE_PIPE_COMPLETE_OPERATION): success = there is something to read (data, an
 * empty message, the end), else what the read answers. */
static NTSTATUS npipe_nowait_status(HANDLE handle, int endpoint_id)
{
    myos_npipe_info_t info;
    memset(&info, 0, sizeof(info));
    if (myos_npipe_query(endpoint_id, &info) < 0 || info.read_data_available || (info.pipe_configuration & MYOS_NPIPE_CONFIG_EMPTY)) return STATUS_SUCCESS;
    if (info.state == MYOS_NPIPE_STATE_LISTENING) return STATUS_PIPE_LISTENING;
    if (info.state != MYOS_NPIPE_STATE_CONNECTED) return STATUS_SUCCESS;
    return myos_wait_single((int)(intptr_t)handle, 0) == 0 ? STATUS_SUCCESS : STATUS_PIPE_EMPTY;
}

static NTSTATUS NtReadFile_impl(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID Buffer,
    ULONG Length,
    PLARGE_INTEGER ByteOffset,
    PULONG Key,
    PIO_STATUS_BLOCK AsyncIosb)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtReadFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("Event", Event);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("ByteOffset", ByteOffset);
    DBG_SEP(); DBG_ARG_HEX("Key", Key);
    DBG_END_ARGS();
    (void)Key;

    /* Console handle? */
    if (console_is_handle(FileHandle))
        return console_read(FileHandle, Buffer, Length, IoStatusBlock);

    {
        myos_npipe_track_t *track = get_npipe_track(FileHandle);
        if (track) {
            int bytes_read;
            NTSTATUS status;

            if (!(map_file_generic_access(track->desired_access) & FILE_READ_DATA)) return STATUS_ACCESS_DENIED;
            if (track->read_mode == MYOS_NPIPE_READ_MAILSLOT)
                return mailslot_read(FileHandle, track, Event, ApcRoutine, ApcContext, IoStatusBlock, AsyncIosb, Buffer, Length);
            if (npipe_wants_async(track, Event, ApcRoutine, ApcContext)) {
                myos_npipe_info_t info;
                memset(&info, 0, sizeof(info));
                if (track->completion_mode != 1 && myos_npipe_query(track->endpoint_id, &info) == 0 &&
                    info.read_data_available == 0 && !(info.pipe_configuration & MYOS_NPIPE_CONFIG_EMPTY) &&
                    info.state == MYOS_NPIPE_STATE_CONNECTED) {
                    npipe_async_ctx_t *c = npipe_async_new(FileHandle, track, Event, ApcRoutine, ApcContext, AsyncIosb, Buffer, Length);
                    if (c) {
                        if (IoStatusBlock) IoStatusBlock->Status = STATUS_PENDING;
                        if (npipe_submit_async(c, track) == 0) {
                            npipe_trace("read-pending", FileHandle, track->endpoint_id, (unsigned)Length, 0, 0x103);
                            npipe_rlog_add((uintptr_t)FileHandle, -2, (int)Length, NULL);   /* marker: went async */
                            return STATUS_PENDING;
                        }
                        myos_free(c);
                    }
                }
            }

            if (track->completion_mode == 1 && (status = npipe_nowait_status(FileHandle, track->endpoint_id)) != STATUS_SUCCESS) {
                /* nothing there, and this end does not wait: ERROR_NO_DATA.  Cygwin reads its pipes that way, so that a
                 * signal can end the wait; a read that blocked in the kernel could not be interrupted. */
                bytes_read = 0;
            } else if (!Length) {
                /* zero-byte read (npipe_zero_read_status); synchronous: wait until readable */
                status = npipe_zero_read_status(FileHandle, track->endpoint_id);
                while (status == STATUS_PENDING) {
                    int rc = myos_wait_single((int)(intptr_t)FileHandle, 100);
                    if (rc != 0 && rc != -1) { status = map_npipe_io_failure(track->endpoint_id, STATUS_UNSUCCESSFUL); break; }
                    status = npipe_zero_read_status(FileHandle, track->endpoint_id);
                }
                bytes_read = 0;
                NPSTAT_ADD(FileHandle, rd, 1);
            } else {
                status = ntdll_npipe_read(track->endpoint_id, Buffer, Length, &bytes_read);
                npipe_rlog_add((uintptr_t)FileHandle, bytes_read, (int)Length, Buffer);
                NPSTAT_ADD(FileHandle, rd, 1);
                if (bytes_read > 0) NPSTAT_ADD(FileHandle, rd_bytes, bytes_read); else NPSTAT_ERR(FileHandle, status);
            }
            npipe_trace("read", FileHandle, track->endpoint_id, (unsigned)Length, bytes_read, (unsigned)status);
            {   /* the caller hears of a message that was too long through the packet at his port; the call itself says "on
                 * its way" then, as on Windows */
                int by_packet = status == STATUS_BUFFER_OVERFLOW && track->completion_port && ApcContext;
                npipe_complete_io(track, Event, ApcRoutine, ApcContext, by_packet ? AsyncIosb : IoStatusBlock, status,
                                  (ULONG_PTR)bytes_read, 1, 0);
                if (by_packet) return STATUS_PENDING;
            }
            return status;
        }
    }

    int fd = nt_handle_to_myos_fd(FileHandle);
    myos_file_track_t *track = get_file_track(fd);
    if (fd < 0) return STATUS_INVALID_HANDLE;
    /* a file opened for writing only: Windows refuses the read, here it answered "0 bytes" */
    if (track && track->desired_access && !(map_file_generic_access(track->desired_access) & FILE_READ_DATA)) return STATUS_ACCESS_DENIED;

    if (track && track->read_cache_candidate &&
        ensure_shell32_read_cache(track->path)) {
        uint64_t pos = track->read_cache_pos;
        uint32_t bytes_read = 0;
        NTSTATUS status;

        if (ByteOffset && ByteOffset->QuadPart >= 0)
            pos = (uint64_t)ByteOffset->QuadPart;

        if (pos < shell32_read_cache.size && Length && Buffer) {
            uint64_t avail = shell32_read_cache.size - pos;
            uint32_t copy = (Length < avail) ? Length : (uint32_t)avail;
            memcpy(Buffer, shell32_read_cache.data + pos, copy);
            bytes_read = copy;
        }
        track->read_cache_pos = (uint32_t)(pos + bytes_read);
        status = (bytes_read || !Length) ? STATUS_SUCCESS : STATUS_END_OF_FILE;   /* a read of 0 bytes succeeds */

        if (IoStatusBlock) {
            IoStatusBlock->Status = status;
            IoStatusBlock->Information = bytes_read;
        }
        if (Event) {
            extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
            NtSetEvent(Event, NULL);
        }
        if (ApcRoutine) {
            extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
                HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
            NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, (void *)ApcRoutine,
                                ApcContext, IoStatusBlock, NULL);
        }
        maybe_post_file_completion(track, ApcContext, IoStatusBlock);
        return status;
    }

    /* Seek if byte offset specified. -2 (FILE_USE_FILE_POINTER_POSITION) keeps
     * the current position; other negative values are invalid for reads. */
    if (ByteOffset && ByteOffset->QuadPart < 0 && ByteOffset->QuadPart != -2LL)
        return STATUS_INVALID_PARAMETER;

    int bytes_read;
    if (ByteOffset && ByteOffset->QuadPart >= 0) {
        /* positional: at the offset, never through the shared position of the open description -
         * a seek + read there let a duplicated handle (another fd) or another process holding the
         * same open seek in between (asarread modes G/H).  The position moves to offset + n for a
         * synchronous handle only, as on Windows. */
        int sync = !track || (track->create_options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT));
        bytes_read = myos_pread64(fd, Buffer, Length, (uint64_t)ByteOffset->QuadPart, sync ? MYOS_PIO_UPDATE_POS : 0);
        if (track && bytes_read >= 0) track->read_cache_pos = (uint32_t)((uint64_t)ByteOffset->QuadPart + (uint32_t)bytes_read);
    } else {
        file_pos_lock_t *pos_lock = file_pos_lock_acquire(fd);
        bytes_read = myos_fread(fd, Buffer, Length);
        if (track && bytes_read > 0) track->read_cache_pos += (uint32_t)bytes_read;
        file_pos_lock_release(pos_lock);
    }

    /* Phase 14: Async I/O completion. Our MyOS file ops are synchronous,
     * so we deliver the "completion" immediately: signal Event, queue APC. */
    NTSTATUS status;
    if (bytes_read < 0) {
        /* a byte-range lock of another open of the file forbids the read (kernel: last error 11) */
        status = myos_get_last_error() == 11 ? (NTSTATUS)0xC0000054 /* STATUS_FILE_LOCK_CONFLICT */ : STATUS_END_OF_FILE;
        bytes_read = 0;
    } else {
        /* A read of 0 bytes succeeds with 0 bytes, wherever the position is (Windows).  It was
         * "end of file" here: .NET's asynchronous FileStream clips every read to the file's length,
         * so its last read asks for 0 bytes - and takes a synchronous end-of-file for an error
         * ("Unable to read beyond the end of the stream"; Visual Studio could not read back the MEF
         * cache it had just written).  Probe build/apptest/apps/ovfile.c. */
        status = (bytes_read == 0 && Length != 0) ? STATUS_END_OF_FILE : STATUS_SUCCESS;
    }

    if (IoStatusBlock) {
        IoStatusBlock->Status = status;
        IoStatusBlock->Information = bytes_read;
    }
    if (Event) {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent(Event, NULL);
    }
    if (ApcRoutine) {
        extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
            HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
        NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, (void *)ApcRoutine,
                            ApcContext, IoStatusBlock, NULL);
    }
    maybe_post_file_completion(track, ApcContext, IoStatusBlock);
    /* The end of the file on an overlapped handle whose completion the caller is told about (port
     * packet, event, APC - all done above): the call itself answers "pending", as Windows does.  A
     * synchronous end-of-file error AND a packet for the same request made every caller that handles
     * both complete the request twice. */
    if (status == STATUS_END_OF_FILE && track &&
        !(track->create_options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)) &&
        (track->completion_port || Event || ApcRoutine))
        return STATUS_PENDING;
    return status;
}

/* --------------------------------------------------------------------------
 * NtWriteFile — Write to file
 * -------------------------------------------------------------------------- */
static NTSTATUS NtWriteFile_impl(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID Buffer,
    ULONG Length,
    PLARGE_INTEGER ByteOffset,
    PULONG Key,
    PIO_STATUS_BLOCK AsyncIosb)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWriteFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("Event", Event);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("ByteOffset", ByteOffset);
    DBG_SEP(); DBG_ARG_HEX("Key", Key);
    DBG_END_ARGS();
    (void)Key;

    /* Console handle? */
    if (console_is_handle(FileHandle))
        return console_write(FileHandle, Buffer, Length, IoStatusBlock);

    {
        myos_npipe_track_t *track = get_npipe_track(FileHandle);
        if (track) {
            int bytes_written;
            NTSTATUS status = STATUS_SUCCESS;
            if (!(map_file_generic_access(track->desired_access) & FILE_WRITE_DATA)) return STATUS_ACCESS_DENIED;
            if (track->read_mode == MYOS_NPIPE_READ_MAILSLOT)
                return mailslot_write(track, Event, ApcRoutine, ApcContext, IoStatusBlock, Buffer, Length);
            if (track->completion_mode == 1 /* PIPE_NOWAIT */) {
                /* all of it or nothing: a write that does not fit into what is free of the pipe's size succeeds with
                 * 0 bytes (Windows; Cygwin's pipes count on it) */
                myos_npipe_info_t info;
                memset(&info, 0, sizeof(info));
                if (myos_npipe_query(track->endpoint_id, &info) == 0 && info.state == MYOS_NPIPE_STATE_CONNECTED) {
                    ULONG used = info.write_quota_available < 65536 ? 65536 - info.write_quota_available : 0;
                    ULONG room = used < info.outbound_quota ? info.outbound_quota - used : 0;
                    if (Length > room) {
                        npipe_complete_io(track, Event, ApcRoutine, ApcContext, IoStatusBlock, STATUS_SUCCESS, 0, 1, 0);
                        return STATUS_SUCCESS;
                    }
                }
            } else
            if (npipe_wants_async(track, Event, ApcRoutine, ApcContext) && Length) {
                myos_npipe_info_t info;
                memset(&info, 0, sizeof(info));
                if (myos_npipe_query(track->endpoint_id, &info) == 0 &&
                    info.write_quota_available < Length &&
                    info.state == MYOS_NPIPE_STATE_CONNECTED) {
                    npipe_async_ctx_t *c = npipe_async_new(FileHandle, track, Event, ApcRoutine, ApcContext, AsyncIosb, (void *)Buffer, Length);
                    if (c) {
                        c->is_write = 1;
                        if (IoStatusBlock) IoStatusBlock->Status = STATUS_PENDING;
                        if (npipe_submit_async(c, track) == 0) {
                            npipe_trace("write-pending", FileHandle, track->endpoint_id, (unsigned)Length, 0, 0x103);
                            return STATUS_PENDING;
                        }
                        myos_free(c);
                    }
                }
            }

            bytes_written = myos_npipe_write(track->endpoint_id, Buffer, (int)Length);
            NPSTAT_ADD(FileHandle, wr, 1);
            if (bytes_written > 0) NPSTAT_ADD(FileHandle, wr_bytes, bytes_written); else NPSTAT_ERR(FileHandle, STATUS_UNSUCCESSFUL);

            if (bytes_written < 0) {
                status = map_npipe_write_failure(track->endpoint_id);
                bytes_written = 0;
            }
            npipe_trace("write", FileHandle, track->endpoint_id, (unsigned)Length, bytes_written, (unsigned)status);
            if (npipe_trace_dump_on) npipe_trace_dump(Buffer, (unsigned)Length);
            npipe_complete_io(track, Event, ApcRoutine, ApcContext, IoStatusBlock, status,
                              (ULONG_PTR)bytes_written, 1, 0);
            return status;
        }
    }

    int fd = nt_handle_to_myos_fd(FileHandle);
    myos_file_track_t *track = get_file_track(fd);
    if (fd < 0) return STATUS_INVALID_HANDLE;

    if (ByteOffset && ByteOffset->QuadPart < 0 && ByteOffset->QuadPart != -1LL &&
        ByteOffset->QuadPart != -2LL)
        return STATUS_INVALID_PARAMETER;

    int bytes_written;
    if (ByteOffset && ByteOffset->QuadPart >= 0) {
        /* positional: at the offset, never through the shared position (see NtReadFile) */
        int sync = !track || (track->create_options & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT));
        bytes_written = myos_pwrite64(fd, Buffer, Length, (uint64_t)ByteOffset->QuadPart, sync ? MYOS_PIO_UPDATE_POS : 0);
    } else {
        file_pos_lock_t *pos_lock = file_pos_lock_acquire(fd);   /* the seek and the write together */
        /* FILE_WRITE_TO_END_OF_FILE (WriteFile with offset 0xFFFFFFFF/0xFFFFFFFF), or a handle opened for appending only: the kernel finds the end and writes there in one step,
         * so programs that append to one file at the same time do not write over each other (probe appendrace.c) */
        uint64_t end = 0;
        if ((ByteOffset && ByteOffset->QuadPart == -1LL) ||
            (track && (track->desired_access & FILE_APPEND_DATA) && !(track->desired_access & FILE_WRITE_DATA))) {
            myos_fseek64(fd, 0, FSEEK_END, &end);
            bytes_written = myos_pwrite64(fd, Buffer, Length, end, MYOS_PIO_APPEND | MYOS_PIO_UPDATE_POS);
        } else
            bytes_written = myos_fwrite(fd, (const uint8_t *)Buffer, Length);
        file_pos_lock_release(pos_lock);
    }
    NTSTATUS status = (bytes_written < 0) ? (myos_get_last_error() == 11 ? (NTSTATUS)0xC0000054 /* STATUS_FILE_LOCK_CONFLICT */
                                                : last_error_status("write", "fd", (long long)fd * 1000000LL + (long long)Length)) : STATUS_SUCCESS;
    if (bytes_written < 0) bytes_written = 0;

    if (IoStatusBlock) {
        IoStatusBlock->Status = status;
        IoStatusBlock->Information = bytes_written;
    }
    /* Phase 14: synchronous under the hood, but honour async contract. */
    if (Event) {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent(Event, NULL);
    }
    if (ApcRoutine) {
        extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
            HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
        NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, (void *)ApcRoutine,
                            ApcContext, IoStatusBlock, NULL);
    }
    maybe_post_file_completion(track, ApcContext, IoStatusBlock);
    return status;
}

/* --------------------------------------------------------------------------
 * NtClose — Close a handle (file, event, mutex, etc.)
 * -------------------------------------------------------------------------- */
/* MyOS diagnostics: who closed a file descriptor last (DuplicateHandle of an
 * fd that is no longer open crashed Firefox's IPC thread on ARM). */
extern int _snprintf(char *, size_t, const char *, ...);
extern int myos_thread_self(void);
static struct { int fd; DWORD tid; DWORD tick; void *caller; int rc; char op; } fd_close_ring[256];
#define FD_RING_N 256
static LONG fd_close_ring_pos;
static void ntdll_fd_ring_add(char op, int fd, void *caller, int rc)
{
    LONG i = __sync_add_and_fetch(&fd_close_ring_pos, 1) - 1;
    fd_close_ring[i % FD_RING_N].fd = fd;
    fd_close_ring[i % FD_RING_N].tid = (DWORD)myos_thread_self();
    fd_close_ring[i % FD_RING_N].tick = NtGetTickCount();
    fd_close_ring[i % FD_RING_N].caller = caller;
    fd_close_ring[i % FD_RING_N].rc = rc;
    fd_close_ring[i % FD_RING_N].op = op;
}
#define FD_LAST_N 4096
static struct { DWORD open_tid, open_tick, close_tid, close_tick; void *open_caller, *close_caller; char path[72]; } fd_last[FD_LAST_N];
static void fd_last_open(int fd, const char *path, void *caller)
{
    if (fd < 0 || fd >= FD_LAST_N) return;
    fd_last[fd].open_tid = (DWORD)myos_thread_self();
    fd_last[fd].open_tick = NtGetTickCount();
    fd_last[fd].open_caller = caller;
    fd_last[fd].close_tid = 0; fd_last[fd].close_tick = 0; fd_last[fd].close_caller = NULL;
    if (path) { size_t n = strlen(path); if (n >= sizeof(fd_last[fd].path)) path += n - (sizeof(fd_last[fd].path) - 1);
                strncpy(fd_last[fd].path, path, sizeof(fd_last[fd].path) - 1); fd_last[fd].path[sizeof(fd_last[fd].path) - 1] = 0; }
    else fd_last[fd].path[0] = 0;
}
static void fd_last_close(int fd, void *caller)
{
    if (fd < 0 || fd >= FD_LAST_N) return;
    fd_last[fd].close_tid = (DWORD)myos_thread_self();
    fd_last[fd].close_tick = NtGetTickCount();
    fd_last[fd].close_caller = caller;
}
void ntdll_fd_close_note(int fd, void *caller) { ntdll_fd_ring_add('C', fd, caller, -99); fd_last_close(fd, caller); }
void ntdll_fd_open_note(int fd, void *caller) { ntdll_fd_ring_add('O', fd, caller, 0); }
void ntdll_fd_dup_note(int fd, void *caller) { ntdll_fd_ring_add('D', fd, caller, 0); fd_last_open(fd, "(duplicate)", caller); }
/* result of the close that was just noted (-1 = the fd was NOT open: a double close) */
void ntdll_fd_close_result(int fd, int rc)
{
    LONG i = fd_close_ring_pos - 1;
    for (int k = 0; k < 8 && i - k >= 0; k++) {
        LONG j = (i - k) % FD_RING_N;
        if (fd_close_ring[j].fd == fd && fd_close_ring[j].op == 'C' && fd_close_ring[j].rc == -99 &&
            fd_close_ring[j].tid == (DWORD)myos_thread_self()) { fd_close_ring[j].rc = rc; return; }
    }
}
void ntdll_fd_close_dump(int fd)
{
    char line[320];
    int n = 0;
    if (fd >= 0 && fd < FD_LAST_N && (fd_last[fd].open_tick || fd_last[fd].close_tick)) {
        DWORD now = NtGetTickCount();
        _snprintf(line, sizeof(line), "[NTDLL-DUP]   fd %d last: OPENED by tid=%lu %lu ms ago (caller %p) '%s'; closed by tid=%lu %lu ms ago (caller %p)\n", fd,
                  (unsigned long)fd_last[fd].open_tid, (unsigned long)(now - fd_last[fd].open_tick), fd_last[fd].open_caller, fd_last[fd].path,
                  (unsigned long)fd_last[fd].close_tid, fd_last[fd].close_tick ? (unsigned long)(now - fd_last[fd].close_tick) : 0UL, fd_last[fd].close_caller);
        myos_print(line);
    }
    /* chronological: the oldest entries first (ring order), up to 10 lines */
    LONG pos = fd_close_ring_pos;
    for (LONG k = 0; k < FD_RING_N; k++) {
        LONG i = (pos + k) % FD_RING_N;
        if (fd_close_ring[i].fd != fd || !fd_close_ring[i].tick) continue;
        _snprintf(line, sizeof(line), "[NTDLL-DUP]   fd %d %s by tid=%lu %lu ms ago (caller %p)%s%s\n", fd,
                  fd_close_ring[i].op == 'O' ? "OPENED" : fd_close_ring[i].op == 'D' ? "DUP-CREATED" : "closed",
                  (unsigned long)fd_close_ring[i].tid, (unsigned long)(NtGetTickCount() - fd_close_ring[i].tick), fd_close_ring[i].caller,
                  fd_close_ring[i].op == 'C' && fd_close_ring[i].rc < 0 ? " rc=-1 (fd was NOT open: stale handle / double close)" : "",
                  fd_close_ring[i].op == 'C' && fd_close_ring[i].rc == 0 ? " ok" : "");
        myos_print(line);
        if (++n >= 10) break;
    }
    if (!n) { _snprintf(line, sizeof(line), "[NTDLL-DUP]   fd %d: no close recorded in the last 128 closes\n", fd); myos_print(line); }
}

/* Rule (2026-12-23): everything ntdll keeps under a handle's number - record, name, descriptor, inherit
 * flag - goes BEFORE the call that gives the number back.  The moment the kernel has closed the handle,
 * another thread can get the same number for a new object, and what is cleared after that is the new
 * owner's.  Word ended at its start in one run of twenty: HLINK.DLL's file lost its path that way, the
 * next DLL (gdiplus.dll) was then taken for the same file, and its functions were "not found".  Probe
 * build/apptest/apps/closerace.c. */
static NTSTATUS ntclose_impl(HANDLE Handle)
{
    Handle = (HANDLE)myos_nth_canon(Handle);   /* every branch below takes the canonical value (A4 step 3) */
    intptr_t value = (intptr_t)Handle;

    /* Server-managed handle (event/mutex/sem owned by WIN32SRV.EXE). Route
     * the close to the server so it can wake any waiters and free the slot. */
    if (wsr_is_client_handle(Handle)) {
        uint32_t sh = wsr_srv_from_handle(Handle);
        int release_rc;
        NTSTATUS status;

        release_rc = ntdll_win32srv_handle_release(Handle);
        if (release_rc < 0) {
            ntdll_myos_forget_handle_security(Handle);
            return (win32srv_close_handle(sh) == 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
        }
        if (!release_rc) {
            ntdll_sync_close_named_handle(Handle);
            return STATUS_SUCCESS;
        }

        ntdll_sync_close_named_handle(Handle);
        ntdll_myos_forget_handle_security(Handle);
        status = (win32srv_close_handle(sh) == 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
        return status;
    }

    /* A window station or desktop (WIN32SRV window object, A4 step 4): closed at the server, before any
     * kernel branch.  Until step 4 these were small raw numbers (1, 2, 3, ...) and NtClose of one acted on
     * the kernel handle with the same index. */
    if (myos_nth_winobj_index(Handle) >= 0) {
        uint32_t st = WSR_STATUS_FAILED;
        ntdll_myos_forget_handle_security(Handle);
        if (win32srv_winobj_close((uint32_t)(uintptr_t)Handle, NULL, &st) < 0 || st != WSR_STATUS_SUCCESS)
            return STATUS_INVALID_HANDLE;
        return STATUS_SUCCESS;
    }

    if (ntdll_is_pipe_device_handle(Handle) || ntdll_is_mountmgr_handle(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return STATUS_SUCCESS;
    }

    {
        extern int ntdll_afd_is_handle(HANDLE);
        extern NTSTATUS ntdll_afd_close(HANDLE);
        if (ntdll_afd_is_handle(Handle)) {
            ntdll_myos_forget_handle_security(Handle);
            return ntdll_afd_close(Handle);
        }
    }

    {
        extern int ntdll_nsi_is_handle(HANDLE);
        extern NTSTATUS ntdll_nsi_close(HANDLE);
        if (ntdll_nsi_is_handle(Handle)) return ntdll_nsi_close(Handle);
        {
            extern int ntdll_device_is_handle(HANDLE);
            extern NTSTATUS ntdll_device_close(HANDLE);
            if (ntdll_device_is_handle(Handle)) return ntdll_device_close(Handle);
            {
                extern int ntdll_devobj_name(HANDLE, WCHAR *, unsigned);
                if (ntdll_devobj_name(Handle, NULL, 0) >= 0) return STATUS_SUCCESS;
            }
        }
    }

    {   /* symbolic link handles: the link is released (ntdll_myos_stubs.c) */
        extern int ntdll_objdir_close_handle(HANDLE);
        if (ntdll_objdir_close_handle(Handle)) return STATUS_SUCCESS;
    }

    /* Console handles are virtual — no actual close needed (pseudo console handles too) */
    if ((value >= CONSOLE_HANDLE_INPUT && value <= CONSOLE_HANDLE_ERROR) || MYOS_NTH_IS_CONSOLE_REF(value) ||
        console_is_handle(Handle)) {
        extern void console_pty_close(HANDLE h);
        console_pty_close(Handle);              /* ClosePseudoConsole's reference: the pipes go */
        ntdll_myos_forget_handle_security(Handle);
        return STATUS_SUCCESS;
    }

    {
        int section_id = nt_handle_to_myos_section(Handle);
        if (section_id >= 0) {
            extern int ntdll_section_handle_set_inherit(HANDLE h, int inherit);
            extern int ntdll_section_ref_close(int id, int readonly);
            ntdll_myos_forget_handle_security(Handle);
            ntdll_section_handle_set_inherit(Handle, 0);   /* the id may come back for another section */
            return (ntdll_section_ref_close(section_id, myos_nth_section_readonly(Handle)) >= 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
        }
    }

    {
        int dir_id = nt_handle_to_myos_dir(Handle);
        if (myos_dir_handle_valid(dir_id))
        {
            extern void ntdll_cancel_dir_notify(HANDLE);
            ntdll_cancel_dir_notify(Handle);
            if (myos_dir_handles[dir_id].delete_on_close)
                myos_rmdir(myos_dir_handles[dir_id].path);
            ntdll_myos_forget_handle_security(Handle);
            myos_free_dir_handle(dir_id);
            return STATUS_SUCCESS;
        }
    }

    if (get_npipe_track(Handle)) {
        myos_npipe_track_t *tr = get_npipe_track(Handle);
        int ep = tr ? tr->endpoint_id : -1, rc;
        char pname[sizeof(tr->name)];
        pname[0] = 0;
        if (tr) { memcpy(pname, tr->name, sizeof(pname)); pname[sizeof(pname) - 1] = 0; }
        rc = npipe_close_handle(Handle);
        {   /* every named-pipe handle close, any process (capped): Firefox's content process
             * kept its AudioIPC pipe ends open after the client threads had exited, so the
             * server never saw EOF - was CloseHandle called at all? */
            static int logged;
            if (logged++ < 200) {
                char line[200];
                _snprintf(line, sizeof(line) - 1, "[NPCLOSE] pid %d tid %d h=%p ep=%d rc=%d '%s'\n",
                          myos_get_pid(), (int)myos_thread_self(), Handle, ep, rc, pname);
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }
        return (rc >= 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    }

    if (ntdll_job_is_handle(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_job_close_handle(Handle);
    }

    if (ntdll_debug_is_handle(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_debug_close_handle(Handle);
    }

    if (ntdll_transaction_is_handle(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_transaction_close_handle(Handle);
    }

    /* Wine closes registry keys through the generic NtClose() path. */
    if (ntdll_registry_handle_in_range(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_registry_close_handle(Handle);
    }

    if (ntdll_keyed_event_handle_in_range(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_keyed_event_close_handle(Handle);
    }

    if (ntdll_iocp_handle_in_range(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_iocp_close_handle(Handle);
    }

    if (ntdll_lpc_handle_in_range(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_lpc_close_handle(Handle);
    }

    if (ntdll_wait_packet_handle_in_range(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_wait_packet_close_handle(Handle);
    }

    if (ntdll_timer_is_handle(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_timer_close_handle(Handle);
    }

    {
        NTSTATUS status = ntdll_myos_apc_reserve_close_handle(Handle);
        if (NT_SUCCESS(status)) {
            ntdll_myos_forget_handle_security(Handle);
            return status;
        }
    }

    /* A stale object-directory link handle is synthetic and needs no close. */
    if (myos_nth_index(Handle, MYOS_NTH_SYMLINK_BASE, MYOS_NTH_SYMLINK_SLOTS) >= 0) {
        ntdll_myos_forget_handle_security(Handle);
        return STATUS_SUCCESS;
    }

    if (ntdll_gfxsrv_d3dkmt_shared_handle_in_range(Handle)) {
        ntdll_myos_forget_handle_security(Handle);
        return ntdll_gfxsrv_d3dkmt_release_handle(Handle);
    }

    {
        extern int ntdll_myos_ntsys_close_handle(HANDLE h, NTSTATUS *status_out);
        NTSTATUS ntsys_st = STATUS_SUCCESS;
        if (ntdll_myos_ntsys_close_handle(Handle, &ntsys_st)) {
            if (NT_SUCCESS(ntsys_st)) ntdll_myos_forget_handle_security(Handle);
            return ntsys_st;
        }
    }

    /* A kernel handle of type MSGQ is never an application object: only ntdll's own
     * WIN32SRV reply-queue wraps and IOCP wait wraps are message-queue handles, and they
     * are closed with myos_handle_close, never through NtClose.  An NtClose on one means
     * the caller holds a STALE handle number that has been reused by ntdll in the meantime
     * (Firefox parent: closing a dead event/thread handle a second time killed the IPC I/O
     * thread's IOCP wait handle -> lost completions, MessageChannel assert, select() early
     * returns).  Refuse it and print the caller's stack (symbolize with build/symbolize.py). */
    {
        int raw = (int)(intptr_t)Handle;
        if (raw > 0 && raw < MYOS_NT_FILE_HANDLE_BASE && myos_handle_get_type(raw) == MYOS_HANDLE_TYPE_MSGQ) {
            extern USHORT __stdcall RtlCaptureStackBackTrace(ULONG, ULONG, PVOID *, ULONG *);
            static int logged;
            if (logged++ < 20) {
                PVOID frames[10];
                char line[320];
                int n = 0, k;
                USHORT got = RtlCaptureStackBackTrace(1, 10, frames, NULL);
                n = _snprintf(line, sizeof(line), "[NTCLOSE-STALE] h=%d is ntdll's msgq handle; tid %d closes it from:", raw, (int)myos_thread_self());
                for (k = 0; k < (int)got && n < (int)sizeof(line) - 20; k++)
                    n += _snprintf(line + n, sizeof(line) - n, " %llx", (unsigned long long)(uintptr_t)frames[k]);
                _snprintf(line + n, sizeof(line) - n, "\n");
                myos_print(line);
            }
            return STATUS_INVALID_HANDLE;
        }
    }

    {   /* a message port (ntdll_myos_alpc.c) is a kernel semaphore or event with more to it: that goes before the number does */
        extern void ntdll_alpc_closing(HANDLE);
        ntdll_alpc_closing(Handle);
    }

    /* Unnamed NT events (and other kernel sync objects) are kernel objects
     * wrapped in unified handles: small values below the NT file-handle
     * range.  Firefox release-asserts that CloseHandle() on its
     * MessageChannel event succeeds, so this must not fall through to the
     * file path and report STATUS_INVALID_HANDLE. */
    {
        extern int ntdll_sync_is_wrapped_handle(int h);
        extern void ntdll_sync_mark_wrapped_handle(int h, int on);
        int raw = (int)(intptr_t)Handle;
        /* Only handles ntdll itself wrapped (NtCreateEvent, same-process
         * DuplicateHandle of one): unnamed mutex/semaphore handles are RAW
         * kernel ids and must not be mistaken for a handle-table index. */
        if (raw > 0 && raw < MYOS_NT_FILE_HANDLE_BASE && ntdll_sync_is_wrapped_handle(raw)) {
#ifndef MYOS_NTCLOSE_WRAPPED
#define MYOS_NTCLOSE_WRAPPED 1
#endif
            int rc;
            ntdll_sync_mark_wrapped_handle(raw, 0);
            ntdll_sync_close_named_handle(Handle);
            ntdll_myos_forget_handle_security(Handle);
            rc = MYOS_NTCLOSE_WRAPPED ? myos_handle_close(raw) : 0;
            __sync_fetch_and_add(rc >= 0 ? &ntdll_evstat_closed : &ntdll_evstat_close_fail, 1);
            return (rc >= 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
        }
    }

    /* Event handles that arrived from another process (DuplicateHandle into
     * this process, inheritance) sit in the kernel handle table but were
     * never marked wrapped here.  Ask the kernel for the type instead of
     * failing: Firefox release-asserts that CloseHandle on its IPC event
     * succeeds ("MessageChannel failed to close. GetLastError: 6"). */
    {
        int raw = (int)(intptr_t)Handle;
        if (raw > 0 && raw < MYOS_NT_FILE_HANDLE_BASE &&
            myos_handle_get_type(raw) == MYOS_HANDLE_TYPE_EVENT) {
            int rc;
            ntdll_sync_close_named_handle(Handle);
            ntdll_myos_forget_handle_security(Handle);
            rc = myos_handle_close(raw);
            __sync_fetch_and_add(rc >= 0 ? &ntdll_evstat_closed : &ntdll_evstat_close_fail, 1);
            if (rc >= 0) return STATUS_SUCCESS;
        }
    }

    /* The other kernel handle-table objects: process and thread handles
     * (CreateProcess, OpenProcess, CreateThread, DuplicateHandle of one),
     * tokens, mutexes and semaphores.  They used to fall through to "invalid
     * handle" - harmless for programs that ignore CloseHandle's result (the
     * entry leaked), fatal for Chromium's ScopedHandle, which CHECKs it
     * (Chrome's crash handler and browser start). */
    {
        int raw = (int)(intptr_t)Handle;
        int type = (raw > 0 && raw < MYOS_NT_FILE_HANDLE_BASE) ? myos_handle_get_type(raw) : -1;
        if (type == MYOS_HANDLE_TYPE_TASK || type == MYOS_HANDLE_TYPE_TOKEN ||
            type == MYOS_HANDLE_TYPE_MUTEX || type == MYOS_HANDLE_TYPE_SEM) {
            if (type == MYOS_HANDLE_TYPE_MUTEX || type == MYOS_HANDLE_TYPE_SEM)
                ntdll_sync_close_named_handle(Handle);
            ntdll_myos_forget_handle_security(Handle);
            if (myos_handle_close(raw) >= 0) return STATUS_SUCCESS;
        }
    }

    int h = nt_handle_to_myos_fd(Handle);
    if (h < 0) {
        static int logged;
        if (logged++ < 20)
            DbgPrint("[NTCLOSE-INVALID] handle=%p: not a file handle and not recognised by any branch\n", Handle);
        return STATUS_INVALID_HANDLE;
    }

    {
        myos_file_track_t *track = get_file_track(h);
        if (track && file_debug_salmon_path(track->path))
            DbgPrint("[SALMON-FILE] NtClose file path='%s' handle=%p fd=%d\n",
                     track->path, Handle, h);
        if (track && track->delete_on_close) {
            hold_times_for_names(track->hold_times);          /* a named stream goes: the times of its file */
            myos_delete(track->path);
            if (track->hold_times) hold_times_for_names(0);
        }
    }

    ntdll_fd_close_note(h, __builtin_return_address(0));
    {   /* the number comes back for another file: its inherit flag goes */
        extern void ntdll_file_inherit_forget_fd(int fd);
        ntdll_file_inherit_forget_fd(h);
    }
    ntdll_file_locks_release_handle(Handle);
    ntdll_sync_close_named_handle(Handle);
    ntdll_myos_forget_handle_security(Handle);
    unregister_file_track(h);
    int rc = myos_fclose(h);
    ntdll_fd_close_result(h, rc);
    if (rc < 0) {
        /* The fd is not open: the caller closes a file handle a second time (or one whose fd died).
         * The old fallback "then try it as a generic handle" closed KERNEL HANDLE INDEX h - an
         * unrelated event, thread or ntdll's own IOCP/reply-queue wrap - every time this happened
         * (Firefox parent: SQLite's winClose retries CloseHandle 3x, MessageChannel::~MessageChannel
         * asserted, IPC completions were lost).  Report it and fail like Windows does. */
        static int logged;
        if (logged++ < 12) {
            char line[200];
            _snprintf(line, sizeof(line), "[NTCLOSE-FILE] handle %p: fd %d is not open (second close?) tid=%d - history:\n",
                      Handle, h, (int)myos_thread_self());
            myos_print(line);
            ntdll_fd_close_dump(h);
        }
    }
    if (rc < 0) {
        static int logged;
        if (logged++ < 20)
            DbgPrint("[NTCLOSE-INVALID] handle=%p fd=%d: myos_fclose and myos_handle_close both failed\n", Handle, h);
    }
    return (rc >= 0) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* A close that fails is rare and usually fatal for the program (Chromium's
 * ScopedHandle CHECKs CloseHandle): name the handle and the caller. */
/* The last closes of kernel handle-table handles (number, type before the
 * close, thread, caller): when a wait later finds another object behind a
 * handle number, ntdll_close_history_dump() shows who closed it. */
#define CLOSE_RING 512
static struct { int handle, type, tid; void *caller; unsigned seq; } close_ring[CLOSE_RING];
static volatile LONG close_ring_pos;

void ntdll_close_history_dump(HANDLE handle)
{
    char line[160];
    int h = (int)(intptr_t)handle, shown = 0;
    for (int i = 0; i < CLOSE_RING && shown < 8; i++) {
        if (!close_ring[i].caller || close_ring[i].handle != h) continue;
        _snprintf(line, sizeof(line) - 1, "[NTCLOSE-HIST] handle %d closed #%u as kernel type %d by tid %d caller %p\n",
                  h, close_ring[i].seq, close_ring[i].type, close_ring[i].tid, close_ring[i].caller);
        line[sizeof(line) - 1] = 0;
        myos_print(line);
        shown++;
    }
}

NTSTATUS __stdcall NtClose(HANDLE Handle)
{
    extern int ntdll_handle_is_protected(HANDLE handle);
    int ring_type = -1;
    if (ntdll_is_nul_handle(Handle)) return STATUS_SUCCESS;
    if (ntdll_handle_is_protected(Handle)) return (NTSTATUS)0xC0000235;      /* STATUS_HANDLE_NOT_CLOSABLE */
    if ((intptr_t)Handle > 0 && (intptr_t)Handle < MYOS_NT_FILE_HANDLE_BASE)
        ring_type = myos_handle_get_type((int)(intptr_t)Handle);
    {   /* the "this is a thread handle" note goes with the handle (ntdll_myos_misc.c) */
        extern void ntdll_handle_note_thread(HANDLE handle, int on);
        {
            extern void ntdll_device_handle_closed(HANDLE);
            ntdll_device_handle_closed(Handle);      /* before the note below: the key of a thread handle is its thread */
        }
        ntdll_handle_note_thread(Handle, 0);
    }
    NTSTATUS status = ntclose_impl(Handle);
    if (ring_type > 0 && status == STATUS_SUCCESS) {
        unsigned seq = (unsigned)__sync_add_and_fetch(&close_ring_pos, 1);
        int i = (int)(seq % CLOSE_RING);
        close_ring[i].handle = (int)(intptr_t)Handle;
        close_ring[i].type = ring_type;
        close_ring[i].tid = (int)myos_thread_self();
        close_ring[i].seq = seq;
        close_ring[i].caller = __builtin_return_address(0);
    }
    if (status == STATUS_INVALID_HANDLE) {
        static LONG logged;
        if (__sync_add_and_fetch(&logged, 1) <= 20) {
            char line[160];
            _snprintf(line, sizeof(line) - 1, "[NTCLOSE] pid %d tid %d handle %p (kernel type %d): invalid handle (caller %p)\n",
                      myos_get_pid(), (int)myos_thread_self(), Handle,
                      ((intptr_t)Handle > 0 && (intptr_t)Handle < MYOS_NT_FILE_HANDLE_BASE) ? myos_handle_get_type((int)(intptr_t)Handle) : -1,
                      __builtin_return_address(0));
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    return status;
}

/* --------------------------------------------------------------------------
 * NtQueryInformationFile — Query file metadata
 * -------------------------------------------------------------------------- */
static NTSTATUS NtQueryInformationFile_impl(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass)
{
    int dir_id;
    int fd;
    myos_file_track_t *track;
    myos_npipe_track_t *npipe_track;
    const char *path = NULL;
    ACCESS_MASK desired_access = 0;
    ULONG create_options = 0;
    int delete_pending = 0;
    LONGLONG size = 0;
    LONGLONG position = 0;
    ULONG attrs = FILE_ATTRIBUTE_NORMAL;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryInformationFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("FileInformation", FileInformation);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_UINT("FileInformationClass", FileInformationClass);
    DBG_END_ARGS();
    if (!FileInformation) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);

    if (console_is_std_pipe(FileHandle)) {          /* redirected stdout/stderr: a pipe's answers */
        NTSTATUS st = console_std_pipe_query(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
        return st == STATUS_SUCCESS || st == STATUS_BUFFER_OVERFLOW ? st : iosb_return(IoStatusBlock, st, 0);
    }

    npipe_track = get_npipe_track(FileHandle);
    if (npipe_track) {
        myos_npipe_info_t pipe_info;
        if (myos_npipe_query(npipe_track->endpoint_id, &pipe_info) < 0)
            return iosb_return(IoStatusBlock, map_npipe_io_failure(npipe_track->endpoint_id, STATUS_INVALID_HANDLE), 0);

        if (npipe_track->read_mode == MYOS_NPIPE_READ_MAILSLOT &&
            ((int)FileInformationClass >= 23 && (int)FileInformationClass <= 27)) {         /* the classes of pipes and mailslots */
            ULONG used = 0;
            NTSTATUS st = (int)FileInformationClass == 26 /* FileMailslotQueryInformation */ ? mailslot_query(npipe_track, FileInformation, Length, &used)
                                                                                             : STATUS_INVALID_PARAMETER;
            return iosb_return(IoStatusBlock, st, used);
        }
        switch (FileInformationClass) {
        case FilePipeInformation:
            if (Length < sizeof(FILE_PIPE_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_PIPE_INFORMATION *)FileInformation)->ReadMode = pipe_info.read_mode;
            ((FILE_PIPE_INFORMATION *)FileInformation)->CompletionMode = pipe_info.completion_mode;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_PIPE_INFORMATION));

        case FilePipeLocalInformation:
            if (Length < sizeof(FILE_PIPE_LOCAL_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->NamedPipeType = pipe_info.pipe_type;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->NamedPipeConfiguration = pipe_info.pipe_configuration & 3;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->MaximumInstances = pipe_info.maximum_instances;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->CurrentInstances = pipe_info.current_instances;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->InboundQuota = pipe_info.inbound_quota;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->ReadDataAvailable = pipe_info.read_data_available;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->OutboundQuota = pipe_info.outbound_quota;
            {   /* in units of the size the pipe was made with, not of the kernel's bigger buffer */
                ULONG used = pipe_info.write_quota_available < 65536 ? 65536 - pipe_info.write_quota_available : 0;
                ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->WriteQuotaAvailable =
                    used < pipe_info.outbound_quota ? pipe_info.outbound_quota - used : 0;
            }
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->NamedPipeState = pipe_info.state;
            ((FILE_PIPE_LOCAL_INFORMATION *)FileInformation)->NamedPipeEnd = pipe_info.pipe_end;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_PIPE_LOCAL_INFORMATION));

        case FileAccessInformation:
            if (Length < sizeof(FILE_ACCESS_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_ACCESS_INFORMATION *)FileInformation)->AccessFlags =
                map_file_generic_access(npipe_track->desired_access);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_ACCESS_INFORMATION));

        case FileModeInformation:
            if (Length < sizeof(FILE_MODE_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_MODE_INFORMATION *)FileInformation)->Mode =
                npipe_track->create_options & FILE_SYNCHRONOUS_IO_NONALERT;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_MODE_INFORMATION));

        case FileNameInformation: {
            /* "\\name" as Windows reports it for a pipe handle.  Crashpad's handler
             * (Chrome) learns the name of the pipe instance it inherited this way and
             * stopped with a fatal error without it. */
            struct { ULONG FileNameLength; WCHAR FileName[1]; } *ni = FileInformation;
            const char *nm = npipe_track->name;
            WCHAR wide[256];
            ULONG n, cap;
            if (Length < sizeof(ULONG) + sizeof(WCHAR))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            if (!nm[0]) {
                myos_npipe_get_name(npipe_track->endpoint_id, npipe_track->name, sizeof(npipe_track->name));
                nm = npipe_track->name;
            }
            n = (ULONG)myos_utf8_to_wide(nm, (int)strlen(nm), wide, 256);
            cap = (Length - sizeof(ULONG)) / sizeof(WCHAR);
            ni->FileNameLength = (n + 1) * sizeof(WCHAR);
            if (cap) ni->FileName[0] = '\\';
            for (ULONG k = 0; k < n && k + 1 < cap; k++) ni->FileName[k + 1] = wide[k];
            if (cap < n + 1)
                return iosb_return(IoStatusBlock, STATUS_BUFFER_OVERFLOW, Length);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(ULONG) + (n + 1) * sizeof(WCHAR));
        }

        default:
            return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
        }
    }

    dir_id = nt_handle_to_myos_dir(FileHandle);
    if (myos_dir_handle_valid(dir_id)) {
        path = myos_dir_handles[dir_id].path;
        desired_access = myos_dir_handles[dir_id].desired_access;
        create_options = myos_dir_handles[dir_id].create_options;
        attrs = get_path_attributes(path, FILE_ATTRIBUTE_DIRECTORY) | FILE_ATTRIBUTE_DIRECTORY;
        position = (LONGLONG)myos_dir_handles[dir_id].scan_index;
        size = 0;
    } else {
        fd = nt_handle_to_myos_fd(FileHandle);
        if (fd < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
        track = get_file_track(fd);
        if (track) {
            path = track->path;
            desired_access = track->desired_access;
            create_options = track->create_options;
            delete_pending = track->delete_on_close;
        }
        if (file_debug_salmon_path(path))
            DbgPrint("[SALMON-FILE] NtQueryInformationFile path='%s' class=%lu length=%lu handle=%p\n",
                     path ? path : "", (unsigned long)FileInformationClass,
                     (unsigned long)Length, FileHandle);
        attrs = get_path_attributes(path, FILE_ATTRIBUTE_NORMAL);
        if (track && track->read_cache_candidate &&
            ensure_shell32_read_cache(track->path)) {
            size = shell32_read_cache.size;
            position = track->read_cache_pos;
        } else {
            uint64_t pos64 = 0;
            get_fd_size(fd, &size);
            position = myos_fseek64(fd, 0, FSEEK_CUR, &pos64) < 0 ? 0 : (LONGLONG)pos64;
        }
    }

    switch (FileInformationClass) {
        case FileBasicInformation:
            if (Length < sizeof(FILE_BASIC_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            fill_basic_information((FILE_BASIC_INFORMATION *)FileInformation, path, attrs);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_BASIC_INFORMATION));

        case FileStandardInformation:
            if (Length < sizeof(FILE_STANDARD_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            fill_standard_information((FILE_STANDARD_INFORMATION *)FileInformation, size, file_room(fd, size, attrs),
                                      !!(attrs & FILE_ATTRIBUTE_DIRECTORY), delete_pending);
            ((FILE_STANDARD_INFORMATION *)FileInformation)->NumberOfLinks = file_links_for_path(path);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_STANDARD_INFORMATION));

        case FileEndOfFileInformation:
            if (Length < sizeof(FILE_END_OF_FILE_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_END_OF_FILE_INFORMATION *)FileInformation)->EndOfFile.QuadPart = size;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_END_OF_FILE_INFORMATION));

        case FilePositionInformation:
            if (Length < sizeof(FILE_POSITION_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_POSITION_INFORMATION *)FileInformation)->CurrentByteOffset.QuadPart = position;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_POSITION_INFORMATION));

        case FileInternalInformation:
            if (Length < sizeof(FILE_INTERNAL_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_INTERNAL_INFORMATION *)FileInformation)->IndexNumber.QuadPart = file_index_for_path(path);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_INTERNAL_INFORMATION));

        case 59: {          /* FileIdInformation: volume serial number + 128-bit file id (GetFileInformationByHandleEx
                             * FileIdInfo; std::filesystem::equivalent, Office's Click-to-Run when it publishes files).
                             * It was STATUS_INVALID_INFO_CLASS = ERROR_INVALID_PARAMETER. */
            struct { ULONGLONG serial; unsigned char id[16]; } *fi = FileInformation;
            ULONGLONG idx = (ULONGLONG)file_index_for_path(path);
            if (Length < 24)
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            memset(fi, 0, 24);
            { uint32_t ser = 0; if (path && path[0] && path[1] == ':') volume_mounted(path[0], &ser); fi->serial = ser; }
            memcpy(fi->id, &idx, sizeof(idx));
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 24);
        }

        case 22:            /* FileStreamInformation */
            return fill_stream_information(path, FileInformation, Length, IoStatusBlock);

        case 28: {          /* FileCompressionInformation: the room the data takes; the unit is not told (0 = not compressed) */
            struct { LONGLONG size; USHORT format; UCHAR unit, chunk, cluster, rest[3]; } *ci = FileInformation;
            if (Length < 16) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            memset(ci, 0, 16);
            ci->size = file_room(fd, size, attrs);
            if (ci->size > size) ci->size = size;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 16);
        }

        case 46:            /* FileHardLinkInformation */
            return fill_link_information(path, FileInformation, Length, IoStatusBlock);

        case 48:            /* FileNormalizedNameInformation: FileNameInformation with the long names, which is what there is here */
            return fill_name_information(path, FileInformation, Length, IoStatusBlock);

        case 51:            /* FileIsRemoteDeviceInformation */
            if (Length < 1) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            *(UCHAR *)FileInformation = (UCHAR)(path && msc_letter_is_net(path[0]));
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 1);

        case 71:            /* FileCaseSensitiveInformation: a folder whose names are told apart by case - there are none */
            if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
            if (Length < 4) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            *(ULONG *)FileInformation = 0;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 4);

        case 74:            /* FileStorageReserveIdInformation: none */
            if (Length < 4) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            *(ULONG *)FileInformation = 0;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 4);

        case 75:            /* FileCaseSensitiveInformationForceAccessCheck: nothing a program asks for */
            return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);

        case FileEaInformation:
            if (Length < sizeof(FILE_EA_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_EA_INFORMATION *)FileInformation)->EaSize = 0;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_EA_INFORMATION));

        case FileAccessInformation:
            if (Length < sizeof(FILE_ACCESS_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_ACCESS_INFORMATION *)FileInformation)->AccessFlags = map_file_generic_access(desired_access);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_ACCESS_INFORMATION));

        case FileModeInformation:
            if (Length < sizeof(FILE_MODE_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_MODE_INFORMATION *)FileInformation)->Mode =
                create_options & (FILE_SYNCHRONOUS_IO_NONALERT | FILE_SEQUENTIAL_ONLY | FILE_DELETE_ON_CLOSE);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_MODE_INFORMATION));

        case FileAlignmentInformation:
            if (Length < sizeof(FILE_ALIGNMENT_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_ALIGNMENT_INFORMATION *)FileInformation)->AlignmentRequirement = 1;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_ALIGNMENT_INFORMATION));

        case FileAttributeTagInformation:
            if (Length < sizeof(FILE_ATTRIBUTE_TAG_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            ((FILE_ATTRIBUTE_TAG_INFORMATION *)FileInformation)->FileAttributes = attrs;
            ((FILE_ATTRIBUTE_TAG_INFORMATION *)FileInformation)->ReparseTag = (attrs & 0x400) ? myos_path_reparse_tag(path) : 0;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_ATTRIBUTE_TAG_INFORMATION));

        case FileNetworkOpenInformation:
            if (Length < sizeof(FILE_NETWORK_OPEN_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            fill_network_open_information((FILE_NETWORK_OPEN_INFORMATION *)FileInformation,
                                          path, size, attrs);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_NETWORK_OPEN_INFORMATION));

        case FileNameInformation:
            return fill_name_information(path, FileInformation, Length, IoStatusBlock);

        case FileAllInformation:
            return fill_all_information(path, desired_access, create_options, delete_pending,
                                        size, file_room(fd, size, attrs), position, attrs, FileInformation, Length, IoStatusBlock);

        case 68: { /* FileStatInformation - kernelbase GetFileInformationByHandle() uses it
                    * (NSPR PR_GetOpenFileInfo64 -> Firefox pref/omni.ja readers). */
            struct {
                LARGE_INTEGER FileId, CreationTime, LastAccessTime, LastWriteTime, ChangeTime,
                              AllocationSize, EndOfFile;
                ULONG FileAttributes, ReparseTag, NumberOfLinks, EffectiveAccess;
            } *st = FileInformation;
            FILE_BASIC_INFORMATION basic;
            FILE_STANDARD_INFORMATION std;
            if (Length < sizeof(*st))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            memset(st, 0, sizeof(*st));
            memset(&basic, 0, sizeof(basic));
            memset(&std, 0, sizeof(std));
            fill_basic_information(&basic, path, attrs);
            fill_standard_information(&std, size, file_room(fd, size, attrs), !!(attrs & FILE_ATTRIBUTE_DIRECTORY), delete_pending);
            std.NumberOfLinks = file_links_for_path(path);
            st->FileId.QuadPart = file_index_for_path(path);
            st->CreationTime = basic.CreationTime;
            st->LastAccessTime = basic.LastAccessTime;
            st->LastWriteTime = basic.LastWriteTime;
            st->ChangeTime = basic.ChangeTime;
            st->AllocationSize = std.AllocationSize;
            st->EndOfFile = std.EndOfFile;
            st->FileAttributes = basic.FileAttributes;
            st->NumberOfLinks = std.NumberOfLinks;
            st->EffectiveAccess = map_file_generic_access(desired_access);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(*st));
        }

        default:
            return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
    }
}

/* --------------------------------------------------------------------------
 * NtSetInformationFile helpers (rename / disposition / basic info)
 * -------------------------------------------------------------------------- */
static int nttime_to_fat_datetime(LONGLONG nt_time, uint16_t *fat_time, uint16_t *fat_date)
{
    static const int mdays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int64_t secs = nt_time / 10000000LL;
    int64_t days = secs / 86400LL;
    int rem = (int)(secs % 86400LL);
    int year = 1601, month = 1;

    if (nt_time <= 0) return -1;
    for (;;) {
        int ydays = 365 + filetime_is_leap_year(year);
        if (days < ydays) break;
        days -= ydays;
        year++;
        if (year > 2107) return -1;
    }
    for (;;) {
        int mlen = mdays[month] + ((month == 2 && filetime_is_leap_year(year)) ? 1 : 0);
        if (days < mlen) break;
        days -= mlen;
        month++;
    }
    if (year < 1980) { year = 1980; month = 1; days = 0; rem = 0; }
    *fat_date = (uint16_t)(((year - 1980) << 9) | (month << 5) | ((int)days + 1));
    *fat_time = (uint16_t)(((rem / 3600) << 11) | (((rem % 3600) / 60) << 5) | ((rem % 60) / 2));
    return 0;
}

static int myos_dir_is_empty(const char *path)
{
    {   /* a folder that is a symbolic link / junction: the listing would be its target's; the link
         * itself holds nothing and goes like an empty folder */
        uint8_t a8 = 0;
        if (path && myos_get_attrib(path, &a8) >= 0 && (a8 & 0x40)) return 1;
    }
    int required = myos_list_dir(path, NULL, 0);
    char *buf;
    char *line;
    int empty = 1;

    if (required <= 0) return 1;
    buf = (char *)myos_alloc((uint32_t)required + 1);
    if (!buf) return 0;
    if (myos_list_dir(path, buf, (uint32_t)required) < 0) { myos_free(buf); return 1; }
    line = buf;
    while (*line) {
        char type; char *name; ULONG name_len; LONGLONG sz = 0;
        char *end = line;
        while (*end && *end != '\n') end++;
        if (dir_query_parse_line(line, end, &type, &name, &name_len, &sz) == 0) {
            if (!(name_len == 1 && name[0] == '.') && !(name_len == 2 && name[0] == '.' && name[1] == '.')) {
                empty = 0;
                break;
            }
        }
        line = (*end == '\n') ? end + 1 : end;
    }
    myos_free(buf);
    return empty;
}

/* FSCTL_SET_REPARSE_POINT failed (NtFsControlFile, ntdll_myos_stubs.c): MyOS volumes have no
 * symbolic links or junctions.  kernelbase's CreateSymbolicLinkW creates the link first
 * (FILE_CREATE + FILE_OPEN_REPARSE_POINT) and then sets the reparse point; when that fails it
 * leaves the empty file or folder behind - Windows' own CreateSymbolicLinkW removes it.
 * rustup-init then failed its hard-link fallback with ERROR_ALREADY_EXISTS: the empty
 * cargohome\bin\rust-analyzer.exe was in the way.  An empty file / folder opened with
 * FILE_OPEN_REPARSE_POINT is removed when its handle closes.  1 = so marked. */
int ntdll_file_reparse_set_failed(HANDLE h)
{
    int fd = nt_handle_to_myos_fd(h), dir = nt_handle_to_myos_dir(h);
    if (fd >= 0) {
        myos_file_track_t *track = get_file_track(fd);
        LONGLONG size = 0;
        if (!track || !(track->create_options & 0x00200000 /* FILE_OPEN_REPARSE_POINT */)) return 0;
        if (get_fd_size(fd, &size) < 0 || size) return 0;
        track->delete_on_close = 1;
        return 1;
    }
    if (myos_dir_handle_valid(dir) &&
        (myos_dir_handles[dir].create_options & 0x00200000 /* FILE_OPEN_REPARSE_POINT */) &&
        myos_dir_is_empty(myos_dir_handles[dir].path)) {
        myos_dir_handles[dir].delete_on_close = 1;
        return 1;
    }
    return 0;
}

static int myos_path_equal_ci(const char *a, const char *b)
{
    return path_equals_ci(a, b);
}

static char volume_letter_from_path(const char *path);
#define STATUS_NOT_SAME_DEVICE_NPF ((NTSTATUS)0xC00000D4)

/* Shared implementation for file and directory handles.
 * Returns STATUS_INVALID_INFO_CLASS when the class is not handled here. */
static NTSTATUS set_information_common(const char *path, size_t path_cap, int is_dir,
                                       int *delete_on_close,
                                       PVOID FileInformation, ULONG Length,
                                       FILE_INFORMATION_CLASS FileInformationClass,
                                       PIO_STATUS_BLOCK IoStatusBlock)
{
    switch ((int)FileInformationClass) {
    case FileBasicInformation: {
        const FILE_BASIC_INFORMATION *info = (const FILE_BASIC_INFORMATION *)FileInformation;
        if (Length < sizeof(*info))
            return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
        if (info->FileAttributes) {
            NTSTATUS status = set_path_attributes(path, info->FileAttributes, is_dir);
            if (status) return iosb_return(IoStatusBlock, status, 0);
        }
        {   /* 0 and -1 leave a time alone (Windows; -2 would re-enable updates) */
            uint64_t t[4];
            t[0] = info->CreationTime.QuadPart > 0 ? (uint64_t)info->CreationTime.QuadPart : 0;
            t[1] = info->LastWriteTime.QuadPart > 0 ? (uint64_t)info->LastWriteTime.QuadPart : 0;
            t[2] = info->ChangeTime.QuadPart > 0 ? (uint64_t)info->ChangeTime.QuadPart : 0;
            t[3] = info->LastAccessTime.QuadPart > 0 ? (uint64_t)info->LastAccessTime.QuadPart : 0;
            if ((t[0] || t[1] || t[2] || t[3]) && myos_file_times_set(path, t) != 0 && t[1]) {
                uint16_t ft = 0, fd = 0;          /* FAT32 / exFAT: the one DOS time */
                if (nttime_to_fat_datetime((LONGLONG)t[1], &ft, &fd) == 0)
                    myos_set_filetime(path, ft, fd);
            }
        }
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
    }

    case FileDispositionInformation:
    case FileDispositionInformationEx_NPF: {
        int do_delete, even_read_only = 0;
        if ((int)FileInformationClass == FileDispositionInformation) {
            if (Length < sizeof(FILE_DISPOSITION_INFORMATION_NPF))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            do_delete = ((const FILE_DISPOSITION_INFORMATION_NPF *)FileInformation)->DoDeleteFile != 0;
        } else {
            if (Length < sizeof(FILE_DISPOSITION_INFORMATION_EX_NPF))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            do_delete = (((const FILE_DISPOSITION_INFORMATION_EX_NPF *)FileInformation)->Flags &
                         FILE_DISPOSITION_DELETE_NPF) != 0;
            even_read_only = (((const FILE_DISPOSITION_INFORMATION_EX_NPF *)FileInformation)->Flags & 0x10) != 0;
        }
        /* a read-only file or folder stays (DeleteFile: access denied) until somebody takes the mark away */
        if (do_delete && !even_read_only && (get_path_attributes(path, 0) & FILE_ATTRIBUTE_READONLY))
            return iosb_return(IoStatusBlock, (NTSTATUS)0xC0000121 /* STATUS_CANNOT_DELETE */, 0);
        if (do_delete && is_dir && !myos_dir_is_empty(path))
            return iosb_return(IoStatusBlock, STATUS_DIRECTORY_NOT_EMPTY, 0);
        if (delete_on_close) *delete_on_close = do_delete;
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
    }

    case FileRenameInformation_NPF:
    case FileRenameInformationEx_NPF: {
        const FILE_RENAME_INFORMATION_NPF *info = (const FILE_RENAME_INFORMATION_NPF *)FileInformation;
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES attr;
        char target[512];
        int replace, how;

        if (Length < offsetof(FILE_RENAME_INFORMATION_NPF, FileName) ||
            Length < offsetof(FILE_RENAME_INFORMATION_NPF, FileName) + info->FileNameLength)
            return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
        replace = ((int)FileInformationClass == FileRenameInformation_NPF)
                ? (info->ReplaceIfExists != 0)
                : ((info->Flags & FILE_RENAME_REPLACE_IF_EXISTS_NPF) != 0);
        how = replace ? MYOS_RENAME_REPLACE : 0;
        if ((int)FileInformationClass == FileRenameInformationEx_NPF)        /* FILE_RENAME_IGNORE_READONLY_ATTRIBUTE, FILE_RENAME_POSIX_SEMANTICS */
            how |= (info->Flags & 0x40 ? MYOS_RENAME_READONLY : 0) | (info->Flags & 2 ? MYOS_RENAME_SHARED : 0);

        memset(&attr, 0, sizeof(attr));
        name.Buffer = (WCHAR *)info->FileName;
        name.Length = (USHORT)info->FileNameLength;
        name.MaximumLength = name.Length;
        attr.Length = sizeof(attr);
        attr.RootDirectory = info->RootDirectory;
        attr.ObjectName = &name;
        if (object_attributes_to_myos_path(&attr, target, sizeof(target)) < 0)
            return iosb_return(IoStatusBlock, STATUS_OBJECT_PATH_SYNTAX_BAD, 0);
        if (name_is_invalid(target)) return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_INVALID, 0);

        if (file_trace_match(target)) ntdll_dir_trace("rename to", 0, target, path);
        if (!strcmp(path, target))
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
        /* a rename across volumes is no rename: Windows answers STATUS_NOT_SAME_DEVICE, and
         * MoveFileEx(MOVEFILE_COPY_ALLOWED) / busybox mv / cmd's move copy + delete then.  Checked
         * before an existing target is deleted (a failed C: -> D: move used to remove the target
         * and then report ACCESS_DENIED, which nobody falls back from). */
        if (volume_letter_from_path(path) != volume_letter_from_path(target))
            return iosb_return(IoStatusBlock, STATUS_NOT_SAME_DEVICE_NPF, 0);

        /* one step of the kernel: the new name is looked up and taken (or its old file replaced) without a gap */
        if (myos_rename_ex(path, target, how) < 0) {
            NTSTATUS why;
            char dbg[1100];
            switch (myos_get_last_error()) {
            case MYOS_ERR_ALREADY_EXISTS: why = STATUS_OBJECT_NAME_COLLISION; break;
            case MYOS_ERR_ACCESS_DENIED:  why = STATUS_ACCESS_DENIED; break;
            case MYOS_ERR_FILE_NOT_FOUND: why = STATUS_OBJECT_NAME_NOT_FOUND; break;
            case MYOS_ERR_PATH_NOT_FOUND: why = STATUS_OBJECT_PATH_NOT_FOUND; break;
            default:                      why = rename_failure_status(path, target); break;
            }
            snprintf(dbg, sizeof(dbg), "[NTF-RENAME] '%s' -> '%s' failed err=%d\n",
                     path, target, myos_get_last_error());
            myos_wine_debug_print(dbg);
            return iosb_return(IoStatusBlock, why, 0);
        }
        strncpy((char *)path, target, path_cap - 1);
        ((char *)path)[path_cap - 1] = 0;
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
    }

    case FileLinkInformation_NPF:
    case FileLinkInformationEx_NPF: {           /* the same with flags: bit 0 = replace */
        /* Hard links (CreateHardLinkW: npm's postinstall scripts, cargo's uplifted build outputs,
         * Claude Code's config writes - all fall back to a copy, but slowly): NTFS has them
         * (myos_link -> ntfs_link).  FAT32 and exFAT do not, like on Windows: the kernel's FAT32
         * emulation (a second entry on the same cluster chain) looks like a cross-link to chkdsk.
         * FILE_LINK_INFORMATION has the layout of FILE_RENAME_INFORMATION. */
        const FILE_RENAME_INFORMATION_NPF *info = (const FILE_RENAME_INFORMATION_NPF *)FileInformation;
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES attr;
        char target[512];
        uint8_t tattr = 0;
        myos_volume_info_t vi;
        char letter;

        if (Length < offsetof(FILE_RENAME_INFORMATION_NPF, FileName) ||
            Length < offsetof(FILE_RENAME_INFORMATION_NPF, FileName) + info->FileNameLength)
            return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
        if (is_dir) return iosb_return(IoStatusBlock, STATUS_FILE_IS_A_DIRECTORY, 0);
        memset(&attr, 0, sizeof(attr));
        name.Buffer = (WCHAR *)info->FileName;
        name.Length = (USHORT)info->FileNameLength;
        name.MaximumLength = name.Length;
        attr.Length = sizeof(attr);
        attr.RootDirectory = info->RootDirectory;
        attr.ObjectName = &name;
        if (object_attributes_to_myos_path(&attr, target, sizeof(target)) < 0)
            return iosb_return(IoStatusBlock, STATUS_OBJECT_PATH_SYNTAX_BAD, 0);
        if (name_is_invalid(target)) return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_INVALID, 0);
        letter = volume_letter_from_path(path);
        if (letter != volume_letter_from_path(target))
            return iosb_return(IoStatusBlock, STATUS_NOT_SAME_DEVICE_NPF, 0);
        if (myos_volume_info(letter, &vi) != 0 || vi.fs_type != 2 /* NTFS */)
            return iosb_return(IoStatusBlock, STATUS_NOT_SUPPORTED, 0);
        if (myos_get_attrib(target, &tattr) >= 0) {
            if (!((int)FileInformationClass == FileLinkInformation_NPF ? info->ReplaceIfExists : info->Flags & 1))
                return iosb_return(IoStatusBlock, STATUS_OBJECT_NAME_COLLISION, 0);
            if (tattr & 0x10) return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
            if (myos_path_equal_ci(path, target)) return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            if (myos_delete(target) < 0)
                return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
        }
        if (myos_link(path, target) < 0)
            return iosb_return(IoStatusBlock, myos_get_last_error() == MYOS_ERR_ALREADY_EXISTS ? STATUS_OBJECT_NAME_COLLISION : rename_failure_status(path, target), 0);
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
    }

    case FileAllocationInformation:
        if (is_dir) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
        /* fall through */
    case FileValidDataLengthInformation_NPF:
    case FileIoPriorityHintInformation_NPF:
    case FileModeInformation:
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);

    case 71: /* FileCaseSensitiveInformation: names are never told apart by case here */
        return iosb_return(IoStatusBlock, is_dir ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER, 0);

    case 40: /* FileShortNameInformation (SetFileShortName): MyOS volumes keep no 8.3 names - the
              * answer of a Windows volume with short names turned off */
        return iosb_return(IoStatusBlock, (NTSTATUS)0xC000019F /* STATUS_SHORT_NAMES_NOT_ENABLED_ON_VOLUME */, 0);

    default:
        return STATUS_INVALID_INFO_CLASS;
    }
}

/* --------------------------------------------------------------------------
 * NtSetInformationFile — Set file metadata
 * -------------------------------------------------------------------------- */
static ACCESS_MASK right_for_change(int cls, int is_dir)
{
    switch (cls) {
    case 71: return is_dir ? FILE_WRITE_ATTRIBUTES : 0;             /* a folder that tells names apart by case */
    case 4: return FILE_WRITE_ATTRIBUTES;                           /* times and attributes */
    case 10: case 13: case 40: case 64: case 65: return 0x10000;    /* DELETE: rename, delete, short name */
    case 19: case 20: case 39: return FILE_WRITE_DATA;              /* allocation, end of file, valid data */
    }
    return 0;
}

static NTSTATUS NtSetInformationFile_impl(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass)
{
    int dir_id;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("FileInformation", FileInformation);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_UINT("FileInformationClass", FileInformationClass);
    DBG_END_ARGS();
    if (!FileInformation) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);

    if (console_is_std_pipe(FileHandle)) {
        /* a redirected stdout/stderr: SetNamedPipeHandleState (libuv sets byte/blocking, Cygwin
         * may ask for non-blocking) is accepted - writes complete at once anyway; nothing else */
        if (FileInformationClass == FilePipeInformation) {
            extern void console_std_pipe_set_mode(HANDLE h, ULONG read_mode, ULONG completion_mode);
            const FILE_PIPE_INFORMATION *pi = (const FILE_PIPE_INFORMATION *)FileInformation;
            if (Length < sizeof(FILE_PIPE_INFORMATION)) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            console_std_pipe_set_mode(FileHandle, pi->ReadMode, pi->CompletionMode);   /* stdin: PIPE_NOWAIT */
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
        }
        return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
    }

    {   /* AFD sockets / device handles: completion-port association (wepoll, Rust mio) */
        extern int ntdll_afd_is_handle(HANDLE);
        extern NTSTATUS ntdll_afd_set_completion(HANDLE, HANDLE, ULONG_PTR);
        extern NTSTATUS ntdll_afd_set_completion_flags(HANDLE, ULONG);
        if (ntdll_afd_is_handle(FileHandle)) {
            if (FileInformationClass == FileCompletionInformation) {
                FILE_COMPLETION_INFORMATION *ci = (FILE_COMPLETION_INFORMATION *)FileInformation;
                if (Length < sizeof(*ci)) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                return iosb_return(IoStatusBlock, ntdll_afd_set_completion(FileHandle, ci->CompletionPort, ci->CompletionKey), 0);
            }
            if (FileInformationClass == FileIoCompletionNotificationInformation) {
                FILE_IO_COMPLETION_NOTIFICATION_INFORMATION *ni = (FILE_IO_COMPLETION_NOTIFICATION_INFORMATION *)FileInformation;
                if (Length < sizeof(*ni)) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                return iosb_return(IoStatusBlock, ntdll_afd_set_completion_flags(FileHandle, ni->Flags), 0);
            }
        }
    }

    {   /* \Device\Nsi: IcmpCreateFile binds its handle to the thread pool's port (ntdll_myos_nsi.c) */
        extern int ntdll_nsi_is_handle(HANDLE);
        extern NTSTATUS ntdll_nsi_set_completion(HANDLE, HANDLE, ULONG_PTR);
        if (ntdll_nsi_is_handle(FileHandle)) {
            if (FileInformationClass == FileCompletionInformation) {
                FILE_COMPLETION_INFORMATION *ci = (FILE_COMPLETION_INFORMATION *)FileInformation;
                if (Length < sizeof(*ci)) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                return iosb_return(IoStatusBlock, ntdll_nsi_set_completion(FileHandle, ci->CompletionPort, ci->CompletionKey), 0);
            }
            if (FileInformationClass == FileIoCompletionNotificationInformation)
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
        }
    }

    {
        myos_npipe_track_t *track = get_npipe_track(FileHandle);
        if (track) {
            if (track->read_mode == MYOS_NPIPE_READ_MAILSLOT && (int)FileInformationClass >= 23 && (int)FileInformationClass <= 27)
                return iosb_return(IoStatusBlock, (int)FileInformationClass == 27 /* FileMailslotSetInformation */ ?
                                   mailslot_set(track, FileInformation, Length) : STATUS_INVALID_PARAMETER, 0);
            switch (FileInformationClass) {
            case FilePipeInformation: {
                FILE_PIPE_INFORMATION *info;
                if (Length < sizeof(FILE_PIPE_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_PIPE_INFORMATION *)FileInformation;
                if (myos_npipe_set_info(track->endpoint_id, (int)info->ReadMode,
                                        (int)info->CompletionMode) < 0)
                    return iosb_return(IoStatusBlock, map_npipe_io_failure(track->endpoint_id, STATUS_INVALID_PARAMETER), 0);
                track->read_mode = info->ReadMode;
                track->completion_mode = info->CompletionMode;
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileCompletionInformation: {
                FILE_COMPLETION_INFORMATION *info;
                if (Length < sizeof(FILE_COMPLETION_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_COMPLETION_INFORMATION *)FileInformation;
                track->completion_port = info->CompletionPort;
                track->completion_key = info->CompletionKey;
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileIoCompletionNotificationInformation: {
                /* SetFileCompletionNotificationModes(): completion-port
                 * delivery flags, NOT the pipe's blocking mode. */
                FILE_IO_COMPLETION_NOTIFICATION_INFORMATION *info;
                if (Length < sizeof(FILE_IO_COMPLETION_NOTIFICATION_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_IO_COMPLETION_NOTIFICATION_INFORMATION *)FileInformation;
                track->io_completion_flags = info->Flags;
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            default:
                return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
            }
        }
    }

    dir_id = nt_handle_to_myos_dir(FileHandle);
    {   /* what a handle may change depends on what it was opened for (measured on Windows 11: build/apptest/apps/attrs.c) */
        ACCESS_MASK need = right_for_change((int)FileInformationClass, myos_dir_handle_valid(dir_id)), have = 0;
        if (myos_dir_handle_valid(dir_id)) have = myos_dir_handles[dir_id].desired_access;
        else {
            myos_file_track_t *t = get_file_track(nt_handle_to_myos_fd(FileHandle));
            if (t) have = t->desired_access;
        }
        if (need && have && !(map_file_generic_access(have) & need)) return iosb_return(IoStatusBlock, STATUS_ACCESS_DENIED, 0);
    }
    if (myos_dir_handle_valid(dir_id)) {
        if (FileInformationClass == FileAllocationInformation || FileInformationClass == FileEndOfFileInformation)
            return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
        if (FileInformationClass == FilePositionInformation) {
            FILE_POSITION_INFORMATION *info;
            if (Length < sizeof(FILE_POSITION_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            info = (FILE_POSITION_INFORMATION *)FileInformation;
            myos_dir_handles[dir_id].scan_index =
                (info->CurrentByteOffset.QuadPart < 0) ? 0 : (unsigned int)info->CurrentByteOffset.QuadPart;
            myos_dir_handles[dir_id].query_started = 1;
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
        }
        if (FileInformationClass == FileCompletionInformation) {
            /* CreateIoCompletionPort on a directory handle: libuv's fs.watch (Node, Electron) gets its
             * ReadDirectoryChangesW completions through its loop's port - this failed with
             * STATUS_INVALID_INFO_CLASS and every fs.watch() was "EINVAL" (VS Code) */
            extern int ntdll_dir_notify_set_completion(HANDLE handle, HANDLE port, ULONG_PTR key);
            FILE_COMPLETION_INFORMATION *ci = (FILE_COMPLETION_INFORMATION *)FileInformation;
            if (Length < sizeof(*ci)) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            if (ntdll_dir_notify_set_completion(FileHandle, ci->CompletionPort, ci->CompletionKey) < 0)
                return iosb_return(IoStatusBlock, STATUS_NO_MEMORY, 0);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
        }
        if (FileInformationClass == FileIoCompletionNotificationInformation) {
            /* requests on directories always complete asynchronously here: nothing to skip */
            if (Length < sizeof(FILE_IO_COMPLETION_NOTIFICATION_INFORMATION))
                return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
        }
        {
            NTSTATUS status;
            unsigned held;
            if (FileInformationClass == FileBasicInformation && Length >= sizeof(FILE_BASIC_INFORMATION) &&
                !held_times_from((const LONGLONG *)FileInformation, &myos_dir_handles[dir_id].hold_times)) return STATUS_INVALID_PARAMETER;
            held = myos_dir_handles[dir_id].hold_times;
            hold_times_for_names(held);
            status = set_information_common(myos_dir_handles[dir_id].path,
                                                     sizeof(myos_dir_handles[dir_id].path), 1,
                                                     &myos_dir_handles[dir_id].delete_on_close,
                                                     FileInformation, Length,
                                                     FileInformationClass, IoStatusBlock);
            if (held) hold_times_for_names(0);
            if (status == STATUS_INVALID_INFO_CLASS)
                return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
            return status;
        }
    }

    {
        int fd = nt_handle_to_myos_fd(FileHandle);
        myos_file_track_t *track;
        if (fd < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
        track = get_file_track(fd);

        switch (FileInformationClass) {
            case FilePositionInformation: {
                FILE_POSITION_INFORMATION *info;
                if (Length < sizeof(FILE_POSITION_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_POSITION_INFORMATION *)FileInformation;
                if (info->CurrentByteOffset.QuadPart < 0)
                    return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
                if (track && track->read_cache_candidate &&
                    ensure_shell32_read_cache(track->path)) {
                    track->read_cache_pos = (uint32_t)info->CurrentByteOffset.QuadPart;
                    return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
                }
                file_pos_lock_t *pos_lock = file_pos_lock_acquire(fd);   /* not between another thread's seek and read */
                int seek_rc = myos_fseek64(fd, info->CurrentByteOffset.QuadPart, FSEEK_SET, NULL);
                file_pos_lock_release(pos_lock);
                if (seek_rc < 0) {
                    nt_fail_log("seek", track ? track->path : "fd(no track)", ((long long)(intptr_t)FileHandle << 32) | (info->CurrentByteOffset.QuadPart & 0xffffffff));
                    { static int dumps; if (dumps++ < 6) ntdll_fd_close_dump(fd); }
                    return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
                }
                if (track) track->read_cache_pos = (uint32_t)info->CurrentByteOffset.QuadPart;
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileEndOfFileInformation: {
                FILE_END_OF_FILE_INFORMATION *info;
                if (Length < sizeof(FILE_END_OF_FILE_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_END_OF_FILE_INFORMATION *)FileInformation;
                if (track && track->desired_access && !(map_file_generic_access(track->desired_access) & FILE_WRITE_DATA)) return STATUS_ACCESS_DENIED;
                if (info->EndOfFile.QuadPart < 0)
                    return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
                if (myos_ftruncate64(fd, (uint64_t)info->EndOfFile.QuadPart) < 0)
                    return iosb_return(IoStatusBlock, last_error_status("set-end-of-file", "fd", (long long)fd * 1000000LL + info->EndOfFile.QuadPart), 0);
                /* (the file pointer stays where it is, also behind the new end - as on Windows) */
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileAllocationInformation: {
                /* Room for the file, in whole clusters.  More than it has: accepted (nothing is reserved); less than its size: the file
                 * is cut there (build/apptest/apps/dirops.c) */
                long long want;
                uint64_t cur = 0;
                myos_volume_info_t vi;
                ULONG cl = 4096;
                if (Length < sizeof(LARGE_INTEGER)) return STATUS_INFO_LENGTH_MISMATCH;
                want = ((const LARGE_INTEGER *)FileInformation)->QuadPart;
                if (track && track->desired_access && !(map_file_generic_access(track->desired_access) & FILE_WRITE_DATA)) return STATUS_ACCESS_DENIED;
                if (want < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
                if (track && myos_volume_info(volume_letter_from_path(track->path), &vi) == 0 && vi.cluster_size) cl = vi.cluster_size;
                want = (want + cl - 1) / cl * cl;
                if (myos_fsize64(fd, &cur) == 0 && (uint64_t)want < cur && myos_ftruncate64(fd, (uint64_t)want) < 0)
                    return iosb_return(IoStatusBlock, last_error_status("set-allocation", "fd", (long long)fd * 1000000LL + want), 0);
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileIoCompletionNotificationInformation: {
                FILE_IO_COMPLETION_NOTIFICATION_INFORMATION *info;
                if (Length < sizeof(FILE_IO_COMPLETION_NOTIFICATION_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_IO_COMPLETION_NOTIFICATION_INFORMATION *)FileInformation;
                if (track) track->io_completion_flags = info->Flags;
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileCompletionInformation: {
                FILE_COMPLETION_INFORMATION *info;
                if (Length < sizeof(FILE_COMPLETION_INFORMATION))
                    return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
                info = (FILE_COMPLETION_INFORMATION *)FileInformation;
                if (!track) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
                track->completion_port = info->CompletionPort;
                track->completion_key = info->CompletionKey;
                return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
            }

            case FileAllInformation:
                return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);

            default: {
                NTSTATUS status;
                unsigned held;
                if (!track) return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
                if (FileInformationClass == FileBasicInformation && Length >= sizeof(FILE_BASIC_INFORMATION)) {
                    uint8_t was = track->hold_times;
                    if (!held_times_from((const LONGLONG *)FileInformation, &track->hold_times)) return STATUS_INVALID_PARAMETER;
                    if (track->hold_times != was) { uint64_t bits[2] = { track->hold_times, 0 }; myos_file_ctl(fd, MYOS_FILE_HOLD_TIMES, bits, 0, 0); }      /* its writes */
                }
                held = track->hold_times;
                hold_times_for_names(held);
                status = set_information_common(track->path, sizeof(track->path), 0,
                                                &track->delete_on_close,
                                                FileInformation, Length,
                                                FileInformationClass, IoStatusBlock);
                if (held) hold_times_for_names(0);
                if (status == STATUS_INVALID_INFO_CLASS)
                    return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
                return status;
            }
        }
    }
}

/* --------------------------------------------------------------------------
 * NtDeleteFile — Delete a file
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtDeleteFile(POBJECT_ATTRIBUTES ObjectAttributes)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDeleteFile"); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes); DBG_END_ARGS();
    if (!ObjectAttributes || !ObjectAttributes->ObjectName)
        return STATUS_INVALID_PARAMETER;

    char path[512];
    if (object_attributes_to_myos_path(ObjectAttributes, path, sizeof(path)) < 0)
        return STATUS_OBJECT_PATH_SYNTAX_BAD;

    if (name_is_invalid(path)) return STATUS_OBJECT_NAME_INVALID;
    int rc = myos_delete(path);
    if (rc < 0) sqlite_oa_trace("NtDeleteFile", ObjectAttributes, STATUS_OBJECT_NAME_NOT_FOUND, 0);
    return (rc >= 0) ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND;
}

/* the mask of this query (FileName) or the one kept from the first query of the scan, as the exact
 * name for msc_list_dir when it has no wildcard */
static void dir_query_exact(PUNICODE_STRING FileName, int dir_id)
{
    msc_only_clear();
    {   /* MYOS_DIRONLY=0: list whole folders as before (A/B, way back) */
        static int off = -1;
        if (off < 0) { extern const char *myos_dbgenv(const char *key); const char *v = myos_dbgenv("MYOS_DIRONLY"); off = (v && v[0] == '0') ? 1 : 0; }
        if (off) return;
    }
    if (FileName && FileName->Buffer && FileName->Length > 0) {
        dir_query_exact_set(FileName->Buffer, FileName->Length / 2);
        return;
    }
    if (myos_dir_handles[dir_id].mask_len > 0 && myos_dir_handles[dir_id].mask_len < 259) {
        const char *m = myos_dir_handles[dir_id].mask;
        int n = myos_dir_handles[dir_id].mask_len;
        char *slot;
        for (int i = 0; i < n; i++)
            if (m[i] == '*' || m[i] == '?' || m[i] == '<' || m[i] == '>' || m[i] == '"') return;
        if ((slot = msc_only_claim()) != 0) { memcpy(slot, m, (size_t)n); slot[n] = 0; }
    }
}

/* --------------------------------------------------------------------------
 * NtQueryDirectoryFile — Enumerate directory contents
 * -------------------------------------------------------------------------- */
static NTSTATUS NtQueryDirectoryFile_impl(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass,
    UCHAR ReturnSingleEntry,
    PUNICODE_STRING FileName,
    UCHAR RestartScan);
NTSTATUS __stdcall NtQueryDirectoryFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS FileInformationClass, UCHAR ReturnSingleEntry, PUNICODE_STRING FileName, UCHAR RestartScan)
{
    NTSTATUS st = NtQueryDirectoryFile_impl(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, FileInformation, Length, FileInformationClass,
                                            ReturnSingleEntry, FileName, RestartScan);
    if (ntdll_dir_trace_on() && myos_dir_handle_valid(nt_handle_to_myos_dir(FileHandle))) {
        char d[160], m[40];
        int i = 0;
        for (; FileName && FileName->Buffer && i < FileName->Length / 2 && i < 39; i++) m[i] = FileName->Buffer[i] < 127 ? (char)FileName->Buffer[i] : '?';
        m[i] = 0;
        snprintf(d, sizeof(d), "class %d mask '%s' single %d restart %d room %lu -> 0x%lx bytes %lu", (int)FileInformationClass, m, (int)ReturnSingleEntry,
                 (int)RestartScan, (unsigned long)Length, (unsigned long)st, (unsigned long)(IoStatusBlock ? IoStatusBlock->Information : 0));
        ntdll_dir_trace("list", FileHandle, NULL, d);
    }
    return st;
}
static NTSTATUS NtQueryDirectoryFile_impl(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass,
    UCHAR ReturnSingleEntry,
    PUNICODE_STRING FileName,
    UCHAR RestartScan)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryDirectoryFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("Event", Event);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_SEP(); DBG_ARG_HEX("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("FileInformation", FileInformation);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_UINT("FileInformationClass", FileInformationClass);
    DBG_SEP(); DBG_ARG_UINT("ReturnSingleEntry", ReturnSingleEntry);
    DBG_SEP(); DBG_ARG_HEX("FileName", FileName);
    DBG_SEP(); DBG_ARG_UINT("RestartScan", RestartScan);
    DBG_END_ARGS();

    if (ntdll_is_pipe_device_handle(FileHandle))
    {
        /* The named pipes as the files of \\.\pipe\ (FindFirstFile(L"\\\\.\\pipe\\name"),
         * Directory.GetFiles): programs look whether a server's pipe exists that way - a connect
         * attempt would use up a pipe instance.  Visual Studio waits for its ServiceHub controller
         * like this and never connected (the query failed, "no such pipe").  The pipe device is one
         * pseudo handle per process, so there is one scan position per process: a mask or
         * RestartScan starts over.  One entry per call. */
        extern int myos_npipe_enum(int index, char *name, int cap);
        extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
        static volatile long pipe_scan_lock;
        static int pipe_scan_index;
        static int pipe_scan_started;
        static char pipe_scan_mask[260];
        static const LONGLONG no_time[4] = { 0, 0, 0, 0 };
        char name[256];
        NTSTATUS status = STATUS_NO_MORE_FILES;
        ULONG entry_size = 0, name_len = 0;
        int first;

        if (!FileInformation) return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, STATUS_ACCESS_VIOLATION, 0);
        while (__sync_lock_test_and_set(&pipe_scan_lock, 1)) myos_task_yield();
        first = RestartScan || !pipe_scan_started || (FileName && FileName->Buffer && FileName->Length);   /* a mask comes with the first query of a search only */
        if (first) {
            pipe_scan_index = 0;
            pipe_scan_mask[0] = 0;
            if (FileName && FileName->Buffer && FileName->Length) {
                WCHAR wmask[128];
                unsigned int fnw = FileName->Length / 2, i;
                int k;
                if (fnw > 127) fnw = 127;
                for (i = 0; i < fnw; i++) {
                    WCHAR c = FileName->Buffer[i];
                    if (c >= 'a' && c <= 'z') c -= 32;
                    wmask[i] = c;
                }
                k = myos_wide_to_utf8(wmask, (int)fnw, pipe_scan_mask, (int)sizeof(pipe_scan_mask) - 1);
                pipe_scan_mask[k] = 0;
                if (k == 1 && pipe_scan_mask[0] == '*') pipe_scan_mask[0] = 0;
            }
        }
        pipe_scan_started = 1;
        while (myos_npipe_enum(pipe_scan_index, name, (int)sizeof(name)) > 0) {
            pipe_scan_index++;
            if (pipe_scan_mask[0] && !match_pattern_ci(name, pipe_scan_mask)) continue;
            name_len = (ULONG)strlen(name);
            entry_size = dir_query_entry_size(FileInformationClass, dir_query_wide_len(name, name_len));
            if (!entry_size) status = STATUS_INVALID_INFO_CLASS;
            else if (Length < entry_size) { status = STATUS_BUFFER_TOO_SMALL; pipe_scan_index--; }
            else {
                dir_query_fill_entry(FileInformation, entry_size, FileInformationClass, (ULONG)pipe_scan_index,
                                     FILE_ATTRIBUTE_NORMAL, 0, no_time, name, name_len, 0);
                status = STATUS_SUCCESS;
            }
            break;
        }
        if (status == STATUS_NO_MORE_FILES) {
            /* Windows' pipe file system answers STATUS_NO_MORE_FILES also when nothing matched at
             * all (FindFirstFile: ERROR_NO_MORE_FILES, not ERROR_FILE_NOT_FOUND) */
            (void)first;
            pipe_scan_started = 0;                         /* the next query starts a new scan */
        }
        ntdll_npipe_name_trace("list", status == STATUS_SUCCESS ? name : pipe_scan_mask, (long)status);
        __sync_lock_release(&pipe_scan_lock);
        return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, status,
                                  status == STATUS_SUCCESS ? entry_size : 0);
    }

    {
        int dir_id = nt_handle_to_myos_dir(FileHandle);
        if (myos_dir_handle_valid(dir_id))
        {
            char filter[260] = {0};
            int filter_len = 0;
            char *line;
            ULONG bytes_used = 0;
            char *prev_entry = NULL;
            unsigned int skip_count, index;
            dir_snap_t *snap;
            int moved;

            if (!IoStatusBlock || !FileInformation)
                return STATUS_INVALID_PARAMETER;

            debug_log_dir_query("enter", FileHandle, dir_id, myos_dir_handles[dir_id].path,
                                FileInformationClass, RestartScan, ReturnSingleEntry,
                                myos_dir_handles[dir_id].scan_index, FileName,
                                STATUS_SUCCESS, 0);

            /* Windows: the first query of a scan that matches nothing is STATUS_NO_SUCH_FILE
             * (FindFirstFile: ERROR_FILE_NOT_FOUND); only a scan that ran dry is STATUS_NO_MORE_FILES.
             * Programs tell "no such file" from a failed search by it (Office's font task and its
             * log watcher stopped on ERROR_NO_MORE_FILES from FindFirstFile). */
            int first_query = RestartScan || !myos_dir_handles[dir_id].query_started;
            /* The folder is listed once per scan; every query goes on where the one before it ended.  Each one used to list the
             * folder again and to leave out as many entries as had been returned so far: a program that deletes the files it is
             * given (Discord's updater, any "empty this folder") missed every second batch - and a big folder was read once
             * per call. */
            snap = __atomic_exchange_n(&myos_dir_handles[dir_id].snap, (dir_snap_t *)0, __ATOMIC_ACQ_REL);
            if (first_query) {
                if (snap) myos_free(snap);
                snap = NULL;
                myos_dir_handles[dir_id].scan_index = 0;
                myos_dir_handles[dir_id].query_started = 1;
            }
            if (!snap) {
                static volatile LONG serial;
                int rc;
                dir_query_exact(FileName, dir_id);
                rc = msc_snapshot(myos_dir_handles[dir_id].path, msc_only_get(), &snap);
                msc_only_clear();
                if (rc < 0) {
                    NTSTATUS st = rc == -2 ? STATUS_INSUFFICIENT_RESOURCES : STATUS_NO_SUCH_FILE;
                    debug_log_dir_query("list-fail", FileHandle, dir_id, myos_dir_handles[dir_id].path,
                                        FileInformationClass, RestartScan, ReturnSingleEntry,
                                        myos_dir_handles[dir_id].scan_index, FileName, st, 0);
                    return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, st, 0);
                }
                snap->serial = myos_dir_handles[dir_id].snap_serial = (unsigned int)__sync_add_and_fetch(&serial, 1);
            }

            /* Windows keeps the mask of the first query on the handle and takes no notice of later ones. */
            if ((first_query || !myos_dir_handles[dir_id].mask_len) && FileName && FileName->Buffer && FileName->Length > 0) {
                /* the inverse of dir_query_fill_name (one byte of the listed name = one WCHAR):
                 * characters below 256 as that byte, others as '?' (any one byte) */
                unsigned int fnw = FileName->Length / 2;
                WCHAR wmask[260];
                if (fnw > 259) fnw = 259;
                for (unsigned int i = 0; i < fnw; i++) {
                    WCHAR c = FileName->Buffer[i];
                    if (c >= 'a' && c <= 'z') c -= 32;
                    wmask[i] = c;
                }
                /* listed names are UTF-8: so is the mask (a '?' stands for one byte of it) */
                filter_len = myos_wide_to_utf8(wmask, (int)fnw, filter, (int)sizeof(filter) - 1);
                filter[filter_len] = 0;
                if (filter_len == 0 || (filter_len == 1 && filter[0] == '*'))
                    filter_len = 0;
                memcpy(myos_dir_handles[dir_id].mask, filter, sizeof(filter));
                myos_dir_handles[dir_id].mask_len = filter_len;
            } else if (myos_dir_handles[dir_id].mask_len > 0) {
                memcpy(filter, myos_dir_handles[dir_id].mask, sizeof(filter));
                filter_len = myos_dir_handles[dir_id].mask_len;
            }

            index = myos_dir_handles[dir_id].scan_index;
            if (snap->index == index) { line = snap->text + snap->pos; skip_count = 0; }
            else { line = snap->text; skip_count = index; }            /* a position set by the program */
            moved = snap->gen != *(volatile unsigned int *)(uintptr_t)0x7FFE0F20u;     /* files have changed since the list was made */
            while (*line) {
                char type;
                char *name;
                char *entry_end;
                char child[512];
                ULONG name_len;
                ULONG attrs;
                ULONG entry_size;
                LONGLONG entry_size_bytes = 0;
                LONGLONG entry_time[4] = { 0, 0, 0, 0 };

                entry_end = line;
                while (*entry_end && *entry_end != '\n') entry_end++;

                if (dir_query_parse_line(line, entry_end, &type, &name,
                                         &name_len, &entry_size_bytes) < 0) {
                    line = (*entry_end == '\n') ? (entry_end + 1) : entry_end;
                    continue;
                }
                line = (*entry_end == '\n') ? (entry_end + 1) : entry_end;

                if (skip_count) {
                    if (!--skip_count) snap->pos = (unsigned int)(line - snap->text);
                    continue;
                }

                if (filter_len > 0) {
                    char name_buf[260];
                    ULONG capped = name_len;
                    if (capped > sizeof(name_buf) - 1) capped = sizeof(name_buf) - 1;
                    memcpy(name_buf, name, capped);
                    name_buf[capped] = '\0';
                    if (!match_pattern_ci(name_buf, filter)) {
                        index++;
                        snap->pos = (unsigned int)(line - snap->text);
                        continue;
                    }
                }
                if (moved && !(name[0] == '.' && (name_len == 1 || (name_len == 2 && name[1] == '.'))) &&
                    strlen(myos_dir_handles[dir_id].path) + name_len + 2 < sizeof(child)) {
                    myos_file_info_t now;
                    dir_query_make_child_path(child, sizeof(child), myos_dir_handles[dir_id].path, name, name_len);
                    if (myos_file_info(child, &now) < 0) {              /* deleted since */
                        index++;
                        snap->pos = (unsigned int)(line - snap->text);
                        continue;
                    }
                    if (type != 'D') entry_size_bytes = (LONGLONG)((uint64_t)now.size_hi << 32 | now.file_size);
                }

                entry_size = dir_query_entry_size(FileInformationClass, dir_query_wide_len(name, name_len));
                if (!entry_size) {
                    snap->index = myos_dir_handles[dir_id].scan_index = index;
                    dir_snap_keep(dir_id, snap);
                    return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                              STATUS_INVALID_INFO_CLASS, 0);
                }
                if (bytes_used == 0 && Length < entry_size) {
                    snap->index = myos_dir_handles[dir_id].scan_index = index;
                    dir_snap_keep(dir_id, snap);
                    return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                              STATUS_BUFFER_TOO_SMALL, 0);
                }
                if (bytes_used + entry_size > Length)
                    break;

                attrs = (type == 'D') ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
                dir_query_entry_times(myos_dir_handles[dir_id].path, name, name_len, entry_time);
                ULONG entry_tag = 0;
                {   /* the entry's own attributes: read-only / hidden / system, and a reparse point
                     * (symbolic link) with its tag where Windows reports it (EaSize) */
                    char child_path[512];
                    myos_path_stat_t cs;
                    dir_query_make_child_path(child_path, sizeof(child_path), myos_dir_handles[dir_id].path, name, name_len);
                    if (child_path[0] && myos_path_stat_cached(child_path, &cs) == 0) {
                        attrs = stat_to_file_attributes(&cs, attrs);
                        if (cs.fi.attrib & 0x40) entry_tag = myos_path_reparse_tag(child_path);
                    }
                }
                {
                    uint64_t file_id = 0;
                    if (dir_query_class_has_id(FileInformationClass)) {
                        char child_path[512];
                        dir_query_make_child_path(child_path, sizeof(child_path),
                                                  myos_dir_handles[dir_id].path, name, name_len);
                        file_id = file_index_for_path(child_path);
                    }
                    dir_query_fill_entry((char *)FileInformation + bytes_used, entry_size,
                                         FileInformationClass, index,
                                         attrs, entry_size_bytes, entry_time, name, name_len, file_id);
                    if (entry_tag) {
                        char *ent = (char *)FileInformation + bytes_used;
                        switch ((int)FileInformationClass) {     /* EaSize sits at 0x40 in all of these */
                        case FileFullDirectoryInformation: case FileBothDirectoryInformation:
                        case FileIdBothDirectoryInformation: case MYOS_FileIdFullDirectoryInformation:
                            *(ULONG *)(ent + 0x40) = entry_tag; break;
                        case MYOS_FileIdExtdDirectoryInformation: case MYOS_FileIdExtdBothDirectoryInformation:
                            *(ULONG *)(ent + 0x44) = entry_tag; break;                 /* ReparsePointTag */
                        default: break;
                        }
                    }
                }
                if (prev_entry) {
                    ((FILE_NAMES_INFORMATION *)prev_entry)->NextEntryOffset =
                        (ULONG)(((char *)FileInformation + bytes_used) - prev_entry);
                }
                prev_entry = (char *)FileInformation + bytes_used;
                bytes_used += entry_size;
                index++;
                snap->pos = (unsigned int)(line - snap->text);

                if (ReturnSingleEntry)
                    break;
            }

            if (!bytes_used) {
                NTSTATUS empty_status = first_query ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES;
                debug_log_dir_query("empty", FileHandle, dir_id, myos_dir_handles[dir_id].path,
                                    FileInformationClass, RestartScan, ReturnSingleEntry,
                                    myos_dir_handles[dir_id].scan_index, FileName,
                                    empty_status, 0);
                snap->index = myos_dir_handles[dir_id].scan_index = index;
                dir_snap_keep(dir_id, snap);
                return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                          empty_status, 0);
            }

            debug_log_dir_query("ok", FileHandle, dir_id, myos_dir_handles[dir_id].path,
                                FileInformationClass, RestartScan, ReturnSingleEntry,
                                myos_dir_handles[dir_id].scan_index, FileName,
                                STATUS_SUCCESS, bytes_used);
            snap->index = myos_dir_handles[dir_id].scan_index = index;
            dir_snap_keep(dir_id, snap);
            return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                                      STATUS_SUCCESS, bytes_used);
        }
    }

    debug_log_dir_query("invalid-handle", FileHandle, -1, NULL, FileInformationClass,
                        RestartScan, ReturnSingleEntry, 0, FileName,
                        STATUS_NO_MORE_FILES, 0);
    return dir_query_complete(Event, ApcRoutine, ApcContext, IoStatusBlock,
                              STATUS_NO_MORE_FILES, 0);
}

/* NtQueryDirectoryFileEx (Windows 10 1709): NtQueryDirectoryFile with its two BOOLEANs as flags.
 * Programs that hook the file calls look it up by name next to NtQueryDirectoryFile (Office's App-V
 * layer; it was missing, 2026-11-29).  SL_INDEX_SPECIFIED, SL_RETURN_ON_DISK_ENTRIES_ONLY and
 * SL_NO_CURSOR_UPDATE have no meaning here and are ignored. */
NTSTATUS __stdcall NtQueryDirectoryFileEx(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass,
    ULONG QueryFlags,
    PUNICODE_STRING FileName)
{
    return NtQueryDirectoryFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, FileInformation,
                                Length, FileInformationClass, (QueryFlags & 2) ? 1 : 0 /* SL_RETURN_SINGLE_ENTRY */,
                                FileName, (QueryFlags & 1) ? 1 : 0 /* SL_RESTART_SCAN */);
}

/* --------------------------------------------------------------------------
 * NtFlushBuffersFile — Flush file buffers
 * -------------------------------------------------------------------------- */
/* FlushFileBuffers: a file's data and metadata to the disk (myos_fsync); a folder: what was made, renamed and deleted in it (its volume's
 * journal).  Both need a handle opened for writing.  Pipes and the console have nothing to flush.  build/apptest/apps/dirops.c */
static NTSTATUS flush_handle(HANDLE h, ULONG flags, PIO_STATUS_BLOCK io)
{
    int fd, dir;
    myos_file_track_t *track;
    if (console_is_handle(h) || get_npipe_track(h)) return iosb_return(io, STATUS_SUCCESS, 0);
    dir = nt_handle_to_myos_dir(h);
    if (myos_dir_handle_valid(dir)) {
        if (!(map_file_generic_access(myos_dir_handles[dir].desired_access) & (FILE_WRITE_DATA | FILE_APPEND_DATA))) return STATUS_ACCESS_DENIED;
        if (flags & 1 /* FLUSH_FLAGS_FILE_DATA_ONLY */) return STATUS_INVALID_PARAMETER;
        if (!(flags & 2 /* FLUSH_FLAGS_NO_SYNC */)) myos_fsync(-(int)volume_letter_from_path(myos_dir_handles[dir].path));
        return iosb_return(io, STATUS_SUCCESS, 0);
    }
    fd = nt_handle_to_myos_fd(h);
    if (fd < 0) return STATUS_INVALID_HANDLE;
    if ((track = get_file_track(fd)) != NULL && track->desired_access &&
        !(map_file_generic_access(track->desired_access) & (FILE_WRITE_DATA | FILE_APPEND_DATA))) return STATUS_ACCESS_DENIED;
    if (!(flags & 2)) myos_fsync(fd);              /* a non-file descriptor just has nothing to write */
    return iosb_return(io, STATUS_SUCCESS, 0);
}
/* a file opened here: its I/O is over when the call returns, so a wait on its handle succeeds at once (ntdll_map_wait_handle) */
int ntdll_is_open_file_handle(HANDLE h)
{
    int fd = nt_handle_to_myos_fd(h);
    return fd >= 0 && !console_is_handle(h) && !get_npipe_track(h) && get_file_track(fd) != NULL;
}
int ntdll_is_open_dir_handle(HANDLE h) { return myos_dir_handle_valid(nt_handle_to_myos_dir(h)); }

static NTSTATUS NtFlushBuffersFile_impl(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtFlushBuffersFile"); DBG_ARG_HEX("FileHandle", FileHandle); DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock); DBG_END_ARGS();
    return flush_handle(FileHandle, 0, IoStatusBlock);
}

NTSTATUS __stdcall NtFlushBuffersFileEx(
    HANDLE FileHandle,
    ULONG Flags,
    PVOID Parameters,
    ULONG ParametersSize,
    PIO_STATUS_BLOCK IoStatusBlock)
{
    DBG_ENTER("NTDLL", "NtFlushBuffersFileEx");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("Parameters", Parameters);
    DBG_SEP(); DBG_ARG_UINT("ParametersSize", ParametersSize);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_END_ARGS();

    if (Parameters || ParametersSize) return STATUS_INVALID_PARAMETER;
    ntdll_file_track_adopt(nt_handle_to_myos_fd(FileHandle));
    return flush_handle(FileHandle, Flags, IoStatusBlock);
}

/* ---- Byte-range file locks ---------------------------------------------
 * LockFile/LockFileEx semantics on a process-local table.  SQLite (NSS
 * cert9.db, places.sqlite, IndexedDB) takes several overlapping shared and
 * exclusive locks per handle (PENDING / RESERVED / SHARED ranges) and
 * unlocks them individually; the previous whole-file flock() mapping turned
 * that into lock conflicts against the connection's own handle, SQLite
 * retried with its busy handler forever and Firefox's Socket Thread never
 * got past the certificate database ("locking protocol" errors).
 * Locks are keyed by path (case-insensitive) so different handles on the
 * same file see each other; cross-process locking is not provided. */
#define NTDLL_FILE_LOCKS_MAX 512
typedef struct {
    int used;
    HANDLE handle;
    uint64_t offset;
    uint64_t length;
    int exclusive;
    int tid;                        /* diagnostics: who took it, when */
    unsigned long long taken_ms;
    uint32_t file_object;           /* the open file the lock belongs to (0 = only the handle is known) */
    char path[260];
} ntdll_file_lock_t;
/* a copy of the entry a request collided with (diagnostics, see NtLockFile_impl) */
static ntdll_file_lock_t file_lock_last_conflict;
static void sqlite_io_trace(const char *op, HANDLE h, NTSTATUS st, unsigned long long a, unsigned long b, unsigned long long info, int short_read);
static int sqlite_path_matches(const char *path)
{
    for (size_t i = 0; path[i]; i++)
        if ((path[i] | 0x20) == 's' && (path[i + 1] | 0x20) == 'q' && (path[i + 2] | 0x20) == 'l' && (path[i + 3] | 0x20) == 'i')
            return 1;
    {   /* any SQLite database by its usual name: x.db, x.db-journal, x.db-wal (Office's operations.db) */
        size_t n = strlen(path);
        for (size_t i = 0; i + 2 < n; i++)
            if (path[i] == '.' && (path[i + 1] | 0x20) == 'd' && (path[i + 2] | 0x20) == 'b' && (i + 3 == n || path[i + 3] == '-'))
                return 1;
    }
    return 0;
}
static ntdll_file_lock_t ntdll_file_locks[NTDLL_FILE_LOCKS_MAX];
static volatile LONG ntdll_file_locks_lock;

static void file_locks_acquire(void)
{
    while (__sync_val_compare_and_swap(&ntdll_file_locks_lock, 0, 1) != 0) myos_task_yield();
}
static void file_locks_release(void) { ntdll_file_locks_lock = 0; }

/* Windows keeps byte-range locks with the open file (file object), not with the handle: a lock taken
 * through one handle is released through any copy of it (DuplicateHandle), and it stays while any
 * handle of that open file is left.  Outlook's store layer relies on it - the openers of one .ost
 * all work through copies of the first opener's handle, and a lock that vanished with a closed copy
 * read as "the owner died" (NdbEvtTriggerZombie, then the program ended itself).
 * Probe build/apptest/apps/dupfile.c ("lock ..." lines).  Locks of OTHER processes are still not
 * seen (the table is per process). */
static uint32_t file_lock_object_of(HANDLE handle)
{
    myos_file_track_t *t = get_file_track(nt_handle_to_myos_fd(handle));
    return t ? t->file_object : 0;
}

static int file_lock_object_has_other_handle(HANDLE handle, uint32_t file_object)
{
    int self = nt_handle_to_myos_fd(handle);
    size_t i;
    if (!file_object) return 0;
    for (i = 0; i < myos_file_track_capacity; i++)
        if ((int)i != self && myos_file_tracks[i].used && myos_file_tracks[i].file_object == file_object) return 1;
    return 0;
}

/* whose lock: the open file when the entry knows one - the handle value it was taken through may
 * have been closed and handed out again for another file since - else the handle */
#define FILE_LOCK_OWNED(l, h, obj) ((l)->file_object ? ((obj) && (l)->file_object == (obj)) : (l)->handle == (h))

static int file_lock_path_equal(const char *a, const char *b)
{
    while (*a && *b) {
        char x = *a, y = *b;
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
        if (x == '/') x = '\\';
        if (y == '/') y = '\\';
        if (x != y) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int file_lock_ranges_overlap(uint64_t o1, uint64_t l1, uint64_t o2, uint64_t l2)
{
    uint64_t e1 = (l1 == 0) ? o1 : o1 + l1;
    uint64_t e2 = (l2 == 0) ? o2 : o2 + l2;
    if (e1 < o1) e1 = ~0ULL;   /* overflow: to end of file */
    if (e2 < o2) e2 = ~0ULL;
    return o1 < e2 && o2 < e1;
}

/* Returns 0 = granted, 1 = conflict, -1 = table full. */
static int file_lock_try(HANDLE handle, const char *path, uint64_t off, uint64_t len, int exclusive)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    int free_slot = -1;
    /* The kernel keeps the locks (fs/fileio.c fileio_ntlock): per file, owned by the open file, seen
     * by every process.  The table here only remembers who took what, for the diagnostics. */
    int kfd = nt_handle_to_myos_fd(handle);
    int krc = kfd >= 0 ? myos_file_lock(kfd, exclusive ? 2 : 1, off, len) : -1;
    if (krc == -4) return -1;
    file_locks_acquire();
    for (int i = 0; i < NTDLL_FILE_LOCKS_MAX; i++) {
        ntdll_file_lock_t *l = &ntdll_file_locks[i];
        if (!l->used) { if (free_slot < 0) free_slot = i; continue; }
        if (krc == 0) continue;
        if (!file_lock_path_equal(l->path, path)) continue;
        if (!file_lock_ranges_overlap(l->offset, l->length, off, len)) continue;
        if (exclusive || l->exclusive) { file_lock_last_conflict = *l; file_locks_release(); return 1; }
    }
    if (krc == -2) {                            /* held by another process (or an open this one has no record of) */
        memset(&file_lock_last_conflict, 0, sizeof(file_lock_last_conflict));
        file_locks_release();
        return 1;
    }
    if (free_slot < 0) { file_locks_release(); return krc == 0 ? 0 : -1; }
    {
        extern uint64_t ntdll_monotonic_us(void);
        ntdll_file_lock_t *l = &ntdll_file_locks[free_slot];
        l->used = 1;
        l->handle = handle;
        l->file_object = file_lock_object_of(handle);
        l->offset = off;
        l->length = len;
        l->exclusive = exclusive;
        l->tid = (int)myos_thread_self();
        l->taken_ms = ntdll_monotonic_us() / 1000ULL;
        strncpy(l->path, path, sizeof(l->path) - 1);
        l->path[sizeof(l->path) - 1] = '\0';
    }
    file_locks_release();
    return 0;
}

static int file_lock_remove(HANDLE handle, uint64_t off, uint64_t len)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    int found = 0;
    uint32_t obj = file_lock_object_of(handle);
    int kfd = nt_handle_to_myos_fd(handle);
    int krc = kfd >= 0 ? myos_file_lock(kfd, 3, off, len) : -1;
    file_locks_acquire();
    for (int i = 0; i < NTDLL_FILE_LOCKS_MAX; i++) {
        ntdll_file_lock_t *l = &ntdll_file_locks[i];
        if (l->used && FILE_LOCK_OWNED(l, handle, obj) && l->offset == off && l->length == len) {
            l->used = 0;
            found = 1;
            break;
        }
    }
    file_locks_release();
    return kfd >= 0 ? krc == 0 : found;        /* the kernel's answer counts (a lock taken in another process through a copy) */
}

/* Called when a file handle is closed: Windows drops its byte-range locks. */
void ntdll_file_locks_release_handle(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    int n = 0, excl = 0;
    char path[260];
    uint32_t obj = file_lock_object_of(handle);
    path[0] = 0;
    /* another handle of the same open file is left: its locks stay (they are released with the
     * last handle, or by an unlock through any of them) */
    if (file_lock_object_has_other_handle(handle, obj)) return;
    file_locks_acquire();
    for (int i = 0; i < NTDLL_FILE_LOCKS_MAX; i++)
        if (ntdll_file_locks[i].used && FILE_LOCK_OWNED(&ntdll_file_locks[i], handle, obj)) {
            if (!n) { strncpy(path, ntdll_file_locks[i].path, sizeof(path) - 1); path[sizeof(path) - 1] = 0; }
            n++;
            if (ntdll_file_locks[i].exclusive) excl++;
            ntdll_file_locks[i].used = 0;
        }
    file_locks_release();
    if (n && sqlite_path_matches(path)) {
        static int logged;
        if (logged++ < 40) {
            extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
            char line[400];
            _snprintf(line, sizeof(line) - 1, "[SQLITE-LOCK] close h=%p tid=%d dropped %d lock(s), %d exclusive, on '%s'\n",
                      handle, (int)myos_thread_self(), n, excl, path);
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
}

static NTSTATUS NtLockFile_impl(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PLARGE_INTEGER ByteOffset,
    PLARGE_INTEGER Length,
    PULONG Key,
    UCHAR FailImmediately,
    UCHAR ExclusiveLock)
{
    int fd;
    NTSTATUS status;
    uint64_t off = ByteOffset ? (uint64_t)ByteOffset->QuadPart : 0;
    uint64_t len = Length ? (uint64_t)Length->QuadPart : 0;

    (void)Key;

    fd = nt_handle_to_myos_fd(FileHandle);
    if (fd < 0) {
        if (myos_dir_handle_valid(nt_handle_to_myos_dir(FileHandle))) return STATUS_INVALID_PARAMETER;      /* a folder has no bytes to lock */
        status = STATUS_INVALID_HANDLE;
    } else {
        myos_file_track_t *track = get_file_track(fd);
        const char *path = (track && track->path[0]) ? track->path : NULL;
        char fallback[32];
        if (!path) {
            extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
            _snprintf(fallback, sizeof(fallback), "<fd:%d>", fd);
            path = fallback;
        }
        for (;;) {
            int rc = file_lock_try(FileHandle, path, off, len, ExclusiveLock ? 1 : 0);
            if (rc == 0) { status = STATUS_SUCCESS; break; }
            if (rc < 0) {
                static LONG full_logged;
                status = STATUS_INSUFFICIENT_RESOURCES;
                if (__sync_add_and_fetch(&full_logged, 1) <= 4) {
                    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
                    char line[400]; int same = 0, hsame = 0;
                    for (int i = 0; i < NTDLL_FILE_LOCKS_MAX; i++) {
                        if (!ntdll_file_locks[i].used) continue;
                        if (file_lock_path_equal(ntdll_file_locks[i].path, path)) same++;
                        if (ntdll_file_locks[i].handle == (HANDLE)myos_nth_canon(FileHandle)) hsame++;
                    }
                    _snprintf(line, sizeof(line) - 1, "[FILE-LOCK] pid %d: lock table full (%d entries; %d on this file, %d by this handle %p) '%s'\n",
                              (int)myos_get_pid(), NTDLL_FILE_LOCKS_MAX, same, hsame, FileHandle, path);
                    line[sizeof(line) - 1] = 0;
                    myos_print(line);
                }
                break;
            }
            if (FailImmediately) {
                status = STATUS_LOCK_NOT_GRANTED;
                if (sqlite_path_matches(path) || path == fallback) {         /* who holds it? is that handle still open on this file? */
                    static int logged;
                    if (logged++ < 60) {
                        extern uint64_t ntdll_monotonic_us(void);
                        extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
                        ntdll_file_lock_t c = file_lock_last_conflict;
                        int hfd = nt_handle_to_myos_fd(c.handle);
                        myos_file_track_t *ht = hfd >= 0 ? get_file_track(hfd) : NULL;
                        int same = ht && ht->path[0] && file_lock_path_equal(ht->path, c.path);
                        char line[460];
                        _snprintf(line, sizeof(line) - 1,
                                  "[SQLITE-LOCK] denied %s off=%llu len=%llu h=%p tid=%d <- holder h=%p %s off=%llu len=%llu tid=%d age=%llu ms fd=%d open-on-same-file=%d '%s'\n",
                                  ExclusiveLock ? "EXCL" : "shared", (unsigned long long)off, (unsigned long long)len, FileHandle, (int)myos_thread_self(),
                                  c.handle, c.exclusive ? "EXCL" : "shared", (unsigned long long)c.offset, (unsigned long long)c.length, c.tid,
                                  (unsigned long long)(ntdll_monotonic_us() / 1000ULL - c.taken_ms), hfd, same, path);
                        line[sizeof(line) - 1] = 0;
                        myos_print(line);
                    }
                }
                break;
            }
            myos_sleep(1);
        }
    }

    if (IoStatusBlock) {
        IoStatusBlock->Status = status;
        IoStatusBlock->Information = 0;
    }
    if (Event) {
        extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
        NtSetEvent(Event, NULL);
    }
    if (ApcRoutine) {
        extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
            HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
        NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, (void *)ApcRoutine,
                           ApcContext, IoStatusBlock, NULL);
    }
    return status;
}

NTSTATUS __stdcall NtUnlockFile(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PLARGE_INTEGER ByteOffset,
    PLARGE_INTEGER Length,
    PULONG Key)
{
    int fd;
    uint64_t off = ByteOffset ? (uint64_t)ByteOffset->QuadPart : 0;
    uint64_t len = Length ? (uint64_t)Length->QuadPart : 0;

    (void)Key;

    fd = nt_handle_to_myos_fd(FileHandle);
    if (myos_dir_handle_valid(nt_handle_to_myos_dir(FileHandle))) return STATUS_INVALID_PARAMETER;
    if (fd < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);

    if (!file_lock_remove(FileHandle, off, len)) {
        sqlite_io_trace("NtUnlockFile", FileHandle, STATUS_RANGE_NOT_LOCKED, (unsigned long long)off, (unsigned long)len, 0, 0);
        return iosb_return(IoStatusBlock, STATUS_RANGE_NOT_LOCKED, 0);
    }
    sqlite_io_trace("NtUnlockFile", FileHandle, STATUS_SUCCESS, 0, 0, 0, 0);
    return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
}

/* --------------------------------------------------------------------------
 * NtQueryAttributesFile — Quick file attribute query (no open)
 * -------------------------------------------------------------------------- */
static NTSTATUS NtQueryAttributesFile_impl(
    POBJECT_ATTRIBUTES ObjectAttributes,
    PFILE_BASIC_INFORMATION FileInformation)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryAttributesFile"); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes); DBG_SEP(); DBG_ARG_HEX("FileInformation", FileInformation); DBG_END_ARGS();
    if (!ObjectAttributes || !ObjectAttributes->ObjectName || !FileInformation)
        return STATUS_INVALID_PARAMETER;

    char path[512];
    if (object_attributes_to_myos_path(ObjectAttributes, path, sizeof(path)) < 0)
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (name_is_invalid(path)) return STATUS_OBJECT_NAME_INVALID;

    uint8_t attr_val = 0;
    int attr_rc = myos_get_attrib(path, &attr_val);
    LONGLONG size = path_size64(path);
    if (file_debug_salmon_path(path))
        DbgPrint("[SALMON-FILE] NtQueryAttributesFile path='%s' attr_rc=%d attr=0x%x size=%lld\n",
                 path, attr_rc, attr_val, size);

    if (attr_rc >= 0 && !(attr_val & 0x10) && asks_for_folder(ObjectAttributes, path)) return STATUS_NOT_A_DIRECTORY;
    if (attr_rc >= 0) {
        fill_basic_information(FileInformation, path,
                               get_path_attributes(path, (attr_val & 0x10) ? FILE_ATTRIBUTE_DIRECTORY
                                                                           : FILE_ATTRIBUTE_NORMAL));
        if (file_debug_salmon_path(path))
            DbgPrint("[SALMON-FILE] NtQueryAttributesFile attr success path='%s' file_attr=0x%lx\n",
                     path, (unsigned long)FileInformation->FileAttributes);
        return STATUS_SUCCESS;
    }

    if (size < 0) {
        if (file_debug_salmon_path(path))
            DbgPrint("[SALMON-FILE] NtQueryAttributesFile not_found path='%s'\n", path);
        return ntdll_file_not_there(path);
    }

    fill_basic_information(FileInformation, path, FILE_ATTRIBUTE_NORMAL);
    if (file_debug_salmon_path(path))
        DbgPrint("[SALMON-FILE] NtQueryAttributesFile file success path='%s'\n", path);
    return STATUS_SUCCESS;
}

static NTSTATUS NtQueryFullAttributesFile_impl(
    POBJECT_ATTRIBUTES ObjectAttributes,
    PFILE_NETWORK_OPEN_INFORMATION FileInformation)
{
    char path[512];
    uint8_t attr_val = 0;
    int attr_rc;
    int is_directory;
    LONGLONG size;
    ULONG attrs;

    DBG_ENTER("NTDLL", "NtQueryFullAttributesFile");
    DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("FileInformation", FileInformation);
    DBG_END_ARGS();

    if (!ObjectAttributes || !ObjectAttributes->ObjectName || !FileInformation)
        return STATUS_INVALID_PARAMETER;

    if (object_attributes_to_myos_path(ObjectAttributes, path, sizeof(path)) < 0)
        return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if (name_is_invalid(path)) return STATUS_OBJECT_NAME_INVALID;

    attr_rc = myos_get_attrib(path, &attr_val);
    size = path_size64(path);
    is_directory = (attr_rc >= 0 && (attr_val & 0x10));
    if (file_debug_salmon_path(path))
        DbgPrint("[SALMON-FILE] NtQueryFullAttributesFile path='%s' attr_rc=%d attr=0x%x size=%lld is_dir=%d\n",
                 path, attr_rc, attr_val, size, is_directory);
    if (size < 0 && !is_directory) return ntdll_file_not_there(path);
    if (attr_rc >= 0 && !is_directory && asks_for_folder(ObjectAttributes, path)) return STATUS_NOT_A_DIRECTORY;

    attrs = (attr_rc >= 0) ? get_path_attributes(path, is_directory ? FILE_ATTRIBUTE_DIRECTORY
                                                                    : FILE_ATTRIBUTE_NORMAL)
                           : FILE_ATTRIBUTE_NORMAL;
    if (!attrs) attrs = is_directory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    if (size < 0) size = 0;

    fill_network_open_information(FileInformation, path, size, attrs);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtQueryVolumeInformationFile — Volume information
 * -------------------------------------------------------------------------- */

/* FS information classes */
#define FileFsVolumeInformation      1
#define FileFsLabelInformation       2
#define FileFsSizeInformation         3
#define FileFsDeviceInformation      4
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#endif
#define FileFsAttributeInformation   5
#define FileFsFullSizeInformation    7

/* FILE_DEVICE types */
#define FILE_DEVICE_DISK             0x00000007
#define FILE_CASE_PRESERVED_NAMES    0x00000002
#define FILE_UNICODE_ON_DISK         0x00000004

typedef struct _FILE_FS_VOLUME_INFORMATION {
    LARGE_INTEGER VolumeCreationTime;
    ULONG         VolumeSerialNumber;
    ULONG         VolumeLabelLength;
    UCHAR         SupportsObjects;
    WCHAR         VolumeLabel[1];
} FILE_FS_VOLUME_INFORMATION;

typedef struct _FILE_FS_LABEL_INFORMATION {
    ULONG VolumeLabelLength;
    WCHAR VolumeLabel[1];
} FILE_FS_LABEL_INFORMATION;

typedef struct _FILE_FS_SIZE_INFORMATION {
    LARGE_INTEGER TotalAllocationUnits;
    LARGE_INTEGER AvailableAllocationUnits;
    ULONG         SectorsPerAllocationUnit;
    ULONG         BytesPerSector;
} FILE_FS_SIZE_INFORMATION;

typedef struct _FILE_FS_DEVICE_INFORMATION {
    ULONG DeviceType;
    ULONG Characteristics;
} FILE_FS_DEVICE_INFORMATION;

typedef struct _FILE_FS_ATTRIBUTE_INFORMATION {
    ULONG FileSystemAttributes;
    LONG  MaximumComponentNameLength;
    ULONG FileSystemNameLength;
    WCHAR FileSystemName[1];
} FILE_FS_ATTRIBUTE_INFORMATION;

typedef struct _FILE_FS_FULL_SIZE_INFORMATION {
    LARGE_INTEGER TotalAllocationUnits;
    LARGE_INTEGER CallerAvailableAllocationUnits;
    LARGE_INTEGER ActualAvailableAllocationUnits;
    ULONG         SectorsPerAllocationUnit;
    ULONG         BytesPerSector;
} FILE_FS_FULL_SIZE_INFORMATION;

static char volume_letter_from_path(const char *path)
{
    char letter;

    if (path && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':') {
        letter = path[0];
    } else {
        letter = myos_current_drive();
    }

    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
    if (!letter) letter = 'C';
    return letter;
}

NTSTATUS __stdcall NtQueryVolumeInformationFile(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FsInformation,
    ULONG Length,
    ULONG FsInformationClass)
{
    /* @DBG_AUTO@ */
    myos_npipe_track_t *npipe_track = NULL;
    myos_file_track_t *track = NULL;
    const char *path = NULL;
    char letter;
    char label[100];                 /* 32 characters in UTF-8 */
    WCHAR label_wide[34];
    uint64_t total_bytes = 0, free_bytes = 0;
    ULONG cluster_size = 0, vol_fs = 1, vol_flags = 0, vol_serial = 0;
    ULONG serial_number;
    ULONG sectors_per_unit, bytes_per_sector = 512;
    ULONGLONG total_units;
    ULONGLONG free_units;
    ULONG label_chars = 0;
    char serial_seed[3];
    DBG_ENTER("NTDLL", "NtQueryVolumeInformationFile");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_HEX("IoStatusBlock", IoStatusBlock);
    DBG_SEP(); DBG_ARG_HEX("FsInformation", FsInformation);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_UINT("FsInformationClass", FsInformationClass);
    DBG_END_ARGS();

    if (!FsInformation) return STATUS_INVALID_PARAMETER;
    ntdll_file_track_adopt(nt_handle_to_myos_fd(FileHandle));
    sqlite_io_trace("NtQueryVolumeInformationFile(asked)", FileHandle, STATUS_SUCCESS, (unsigned long long)FsInformationClass, Length, 0, 0);

    if (ntdll_is_nul_handle(FileHandle)) {                  /* GetFileType -> FILE_TYPE_CHAR */
        if (FsInformationClass != FileFsDeviceInformation)
            return iosb_return(IoStatusBlock, STATUS_INVALID_DEVICE_REQUEST, 0);
        if (Length < sizeof(FILE_FS_DEVICE_INFORMATION))
            return iosb_return(IoStatusBlock, STATUS_BUFFER_TOO_SMALL, 0);
        ((FILE_FS_DEVICE_INFORMATION *)FsInformation)->DeviceType = 0x00000015;   /* FILE_DEVICE_NULL */
        ((FILE_FS_DEVICE_INFORMATION *)FsInformation)->Characteristics = 0;
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_FS_DEVICE_INFORMATION));
    }

    /* Console and pipe handles only answer FileFsDeviceInformation.  Wine's
     * GetFileType() relies on it; without it the UCRT marks stdout/stderr of
     * every process as invalid and drops all output (Firefox logs, dump()). */
    if (console_is_std_pipe(FileHandle) && FsInformationClass == FileFsVolumeInformation) {
        /* a redirected std pipe: libuv's fstat (fs.readFileSync(0)) asks the volume first; NPFS
         * answers with an empty volume (serial 0) */
        if (Length < 24) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
        memset(FsInformation, 0, 24);
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, 24);
    }
    if (console_is_handle(FileHandle) || (npipe_track = get_npipe_track(FileHandle)) != NULL) {
        extern int console_is_dead(void);
        if (!npipe_track && console_is_dead() && !console_is_std_pipe(FileHandle))       /* FreeConsole: its handles are dead */
            return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
        if (FsInformationClass != FileFsDeviceInformation)
            return iosb_return(IoStatusBlock, STATUS_INVALID_DEVICE_REQUEST, 0);
        if (Length < sizeof(FILE_FS_DEVICE_INFORMATION))
            return iosb_return(IoStatusBlock, STATUS_BUFFER_TOO_SMALL, 0);
        {
            FILE_FS_DEVICE_INFORMATION *info = (FILE_FS_DEVICE_INFORMATION *)FsInformation;
            info->DeviceType = (console_is_handle(FileHandle) && !console_is_std_pipe(FileHandle))
                                   ? 0x00000050 /* FILE_DEVICE_CONSOLE */
                                   : npipe_track && npipe_track->read_mode == MYOS_NPIPE_READ_MAILSLOT ? 0x0000000c /* FILE_DEVICE_MAILSLOT */
                                   : 0x00000011 /* FILE_DEVICE_NAMED_PIPE (a redirected std handle too) */;
            info->Characteristics = 0;
        }
        return iosb_return(IoStatusBlock, STATUS_SUCCESS, sizeof(FILE_FS_DEVICE_INFORMATION));
    }

    {
        int dir_id = nt_handle_to_myos_dir(FileHandle);
        if (myos_dir_handle_valid(dir_id)) {
            path = myos_dir_handles[dir_id].path;
        } else {
            int fd = nt_handle_to_myos_fd(FileHandle);
            if (fd < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
            track = get_file_track(fd);
            path = track ? track->path : NULL;
        }
    }

    letter = volume_letter_from_path(path);
    /* The volume's own facts (myos_volume_info, 2026-11-20): file system, removable, serial, and
     * for the size classes the 64-bit sizes of THIS volume - before, every volume was FAT32 and
     * the sizes came from the current drive in 32 bits (Wine programs saw at most 4 GB, and
     * C:'s size for a USB stick).  kernelbase asks for the device / attribute classes on every
     * CreateFile: those facts are cached per letter for a second. */
    if (FsInformationClass == FileFsSizeInformation || FsInformationClass == FileFsFullSizeInformation) {
        myos_volume_info_t vi;
        if (myos_volume_info(letter, &vi) != 0 || !vi.cluster_size)
            return iosb_return(IoStatusBlock, nt_fail_log("volume-size", "C:", (long long)letter), 0);
        total_bytes = vi.total_bytes; free_bytes = vi.free_bytes; cluster_size = vi.cluster_size;
        vol_fs = vi.fs_type; vol_flags = vi.flags; vol_serial = vi.serial;
    } else {
        static volatile ULONGLONG vol_cache[26];          /* serial | fs << 32 | flags << 40 | valid << 56 */
        static volatile ULONG vol_cache_at[26];
        int vi_idx = (letter >= 'a' && letter <= 'z') ? letter - 'a' : letter - 'A';
        ULONG now = (ULONG)myos_uptime();
        ULONGLONG packed = (vi_idx >= 0 && vi_idx < 26) ? vol_cache[vi_idx] : 0;
        if (!(packed >> 56) || (ULONG)(now - vol_cache_at[vi_idx]) > 100) {
            myos_volume_info_t vi;
            if (myos_volume_info(letter, &vi) != 0)
                return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
            packed = (ULONGLONG)vi.serial | ((ULONGLONG)(vi.fs_type & 0xFF) << 32) |
                     ((ULONGLONG)(vi.flags & 0xFFFF) << 40) | (1ULL << 56);
            if (vi_idx >= 0 && vi_idx < 26) { vol_cache[vi_idx] = packed; vol_cache_at[vi_idx] = now; }
        }
        vol_serial = (ULONG)packed; vol_fs = (ULONG)(packed >> 32) & 0xFF; vol_flags = (ULONG)(packed >> 40) & 0xFFFF;
        cluster_size = 4096;
    }

    if (vol_fs == 5) bytes_per_sector = 2048;            /* a disc */
    sectors_per_unit = cluster_size / bytes_per_sector;
    if (!sectors_per_unit) sectors_per_unit = 1;
    total_units = total_bytes / cluster_size;
    free_units = free_bytes / cluster_size;
    serial_seed[0] = letter ? letter : 'C';
    serial_seed[1] = ':';
    serial_seed[2] = '\0';
    serial_number = vol_serial ? vol_serial : (ULONG)(stable_name_id(serial_seed) & 0xffffffffu);
    if (FsInformationClass == FileFsVolumeInformation) {
        int n;
        if (myos_get_volume_label(letter, label, sizeof(label)) < 0) strcpy(label, "MYOS");
        n = myos_utf8_to_wide(label, (int)strlen(label), label_wide, 33);
        label_chars = n > 0 ? (ULONG)n : 0;
    }

    switch (FsInformationClass) {
        case FileFsVolumeInformation: {
            /* Windows: the fixed part must fit (else STATUS_INFO_LENGTH_MISMATCH); a label that does
             * not fit is cut and the call returns the WARNING STATUS_BUFFER_OVERFLOW.  libuv (Node.js,
             * Bun = claude.exe) asks with sizeof(FILE_FS_VOLUME_INFORMATION) - room for one character -
             * in every stat()/fstat() and treated the old STATUS_BUFFER_TOO_SMALL error as EINVAL:
             * every file stat failed ("Cannot find module" for any script). */
            ULONG label_bytes = label_chars * (ULONG)sizeof(WCHAR);
            ULONG fixed = (ULONG)offsetof(FILE_FS_VOLUME_INFORMATION, VolumeLabel);
            ULONG needed = fixed + label_bytes, copy;
            FILE_FS_VOLUME_INFORMATION *info = (FILE_FS_VOLUME_INFORMATION *)FsInformation;
            if (Length < fixed) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            memset(info, 0, Length < needed ? Length : needed);
            info->VolumeSerialNumber = serial_number;
            info->VolumeLabelLength = label_bytes;
            info->SupportsObjects = 0;
            copy = Length - fixed < label_bytes ? (Length - fixed) & ~1u : label_bytes;
            if (copy) memcpy(info->VolumeLabel, label_wide, copy);
            if (copy < label_bytes) return iosb_return(IoStatusBlock, STATUS_BUFFER_OVERFLOW, fixed + copy);
            return iosb_return(IoStatusBlock, STATUS_SUCCESS, needed);
        }

        case FileFsSizeInformation: {
            if (Length < sizeof(FILE_FS_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
            FILE_FS_SIZE_INFORMATION *info = (FILE_FS_SIZE_INFORMATION *)FsInformation;
            info->TotalAllocationUnits.QuadPart = total_units;
            info->AvailableAllocationUnits.QuadPart = free_units;
            info->SectorsPerAllocationUnit = sectors_per_unit;
            info->BytesPerSector = bytes_per_sector;
            if (IoStatusBlock) { IoStatusBlock->Status = STATUS_SUCCESS; IoStatusBlock->Information = sizeof(*info); }
            return STATUS_SUCCESS;
        }

        case FileFsDeviceInformation: {
            if (Length < sizeof(FILE_FS_DEVICE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
            FILE_FS_DEVICE_INFORMATION *info = (FILE_FS_DEVICE_INFORMATION *)FsInformation;
            /* a file / directory on a disk file system: what Wine's own ntdll answers (FILE_DEVICE_DISK
             * is a raw device handle) - kernelbase's GetDriveTypeW said DRIVE_UNKNOWN for C: before */
            info->DeviceType = 0x00000008;                /* FILE_DEVICE_DISK_FILE_SYSTEM */
            info->Characteristics = (vol_flags & MYOS_VOL_REMOVABLE) ? 0x00000001 /* FILE_REMOVABLE_MEDIA */ : 0;
            if (vol_flags & MYOS_VOL_CDROM) {             /* measured (disctree.c): FILE_DEVICE_CD_ROM; removable, mounted, secure open */
                info->DeviceType = 0x00000002;
                info->Characteristics = 0x00000121;
            }
            if (vol_flags & MYOS_VOL_NETWORK) {           /* a share (kernel fs/smbfs.c): GetDriveType says DRIVE_REMOTE */
                info->DeviceType = 0x00000014;            /* FILE_DEVICE_NETWORK_FILE_SYSTEM */
                info->Characteristics = 0x00000010;       /* FILE_REMOTE_DEVICE */
            }
            if (IoStatusBlock) { IoStatusBlock->Status = STATUS_SUCCESS; IoStatusBlock->Information = sizeof(*info); }
            return STATUS_SUCCESS;
        }

        case FileFsAttributeInformation: {
            /* the volume's file system: NTFS (ACLs, named streams, hard links are implemented),
             * exFAT or FAT32 */
            static const WCHAR fs_fat32[] = { 'F','A','T','3','2' };
            static const WCHAR fs_ntfs[] = { 'N','T','F','S' };
            static const WCHAR fs_exfat[] = { 'e','x','F','A','T' };
            static const WCHAR fs_cdfs[] = { 'C','D','F','S' };
            static const WCHAR fs_udf[] = { 'U','D','F' };
            const int udf = (vol_flags & MYOS_VOL_UDF) != 0, joliet = (vol_flags & MYOS_VOL_JOLIET) != 0;
            ULONG longest = 255, attributes = FILE_CASE_PRESERVED_NAMES | FILE_UNICODE_ON_DISK;
            /* a network share (4) answers "NTFS" like most servers do, without the capabilities
             * the SMB client does not carry (ACLs, named streams, hard links) */
            const WCHAR *fsname = vol_fs == 2 || vol_fs == 4 ? fs_ntfs : vol_fs == 3 ? fs_exfat : vol_fs == 5 ? udf ? fs_udf : fs_cdfs : fs_fat32;
            ULONG fsbytes = vol_fs == 2 || vol_fs == 4 ? (ULONG)sizeof(fs_ntfs) : vol_fs == 3 ? (ULONG)sizeof(fs_exfat) :
                            vol_fs == 5 ? udf ? (ULONG)sizeof(fs_udf) : (ULONG)sizeof(fs_cdfs) : (ULONG)sizeof(fs_fat32);
            ULONG fixed = (ULONG)offsetof(FILE_FS_ATTRIBUTE_INFORMATION, FileSystemName);
            ULONG needed = fixed + fsbytes;
            FILE_FS_ATTRIBUTE_INFORMATION *info = (FILE_FS_ATTRIBUTE_INFORMATION *)FsInformation;
            /* like FileFsVolumeInformation: a name that does not fit is cut, STATUS_BUFFER_OVERFLOW */
            if (Length < fixed) return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);
            if (vol_fs == 2)
                attributes |= 0x00000008 /* FILE_PERSISTENT_ACLS */ | 0x00000040 /* FILE_SUPPORTS_SPARSE_FILES */ | 0x00000080 /* FILE_SUPPORTS_REPARSE_POINTS */ | 0x00040000 /* FILE_NAMED_STREAMS */ |
                              0x00400000 /* FILE_SUPPORTS_HARD_LINKS */ | 0x01000000 /* FILE_SUPPORTS_OPEN_BY_FILE_ID */;
            if (vol_flags & MYOS_VOL_READONLY) attributes |= 0x00080000;                    /* FILE_READ_ONLY_VOLUME */
            if (vol_fs == 5) {                                                             /* measured (disctree.c) */
                attributes = udf ? (vol_flags & MYOS_VOL_UDF_NEW) ? 0x014C0207 : 0x01480207 : joliet ? 0x01080005 : 0x01080001;
                longest = udf ? 254 : joliet ? 110 : 221;
            }
            if (Length < needed) {
                memset(info, 0, Length);
                info->FileSystemAttributes = attributes;
                info->MaximumComponentNameLength = longest;
                info->FileSystemNameLength = fsbytes;
                if (Length > fixed) memcpy(info->FileSystemName, fsname, (Length - fixed) & ~1u);
                return iosb_return(IoStatusBlock, STATUS_BUFFER_OVERFLOW, Length & ~1u);
            }
            memset(info, 0, needed);
            info->FileSystemAttributes = attributes;
            info->MaximumComponentNameLength = longest;
            info->FileSystemNameLength = fsbytes;
            memcpy(info->FileSystemName, fsname, fsbytes);
            if (IoStatusBlock) { IoStatusBlock->Status = STATUS_SUCCESS; IoStatusBlock->Information = needed; }
            return STATUS_SUCCESS;
        }

        case FileFsFullSizeInformation: {
            if (Length < sizeof(FILE_FS_FULL_SIZE_INFORMATION)) return STATUS_BUFFER_TOO_SMALL;
            FILE_FS_FULL_SIZE_INFORMATION *info = (FILE_FS_FULL_SIZE_INFORMATION *)FsInformation;
            info->TotalAllocationUnits.QuadPart = total_units;
            info->CallerAvailableAllocationUnits.QuadPart = free_units;
            info->ActualAvailableAllocationUnits.QuadPart = free_units;
            info->SectorsPerAllocationUnit = sectors_per_unit;
            info->BytesPerSector = bytes_per_sector;
            if (IoStatusBlock) { IoStatusBlock->Status = STATUS_SUCCESS; IoStatusBlock->Information = sizeof(*info); }
            return STATUS_SUCCESS;
        }

        default:
            if (IoStatusBlock) IoStatusBlock->Status = STATUS_NOT_IMPLEMENTED;
            return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtSetVolumeInformationFile(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FsInformation,
    ULONG Length,
    ULONG FsInformationClass)
{
    myos_npipe_track_t *npipe_track = NULL;
    myos_file_track_t *track = NULL;
    const char *path = NULL;
    const FILE_FS_LABEL_INFORMATION *info;
    ULONG label_chars;
    char letter;
    char label[100];
    int bytes;

    if (!IoStatusBlock || !FsInformation) return STATUS_INVALID_PARAMETER;
    if (FsInformationClass != FileFsLabelInformation)
        return iosb_return(IoStatusBlock, STATUS_INVALID_INFO_CLASS, 0);
    if (Length < sizeof(ULONG))
        return iosb_return(IoStatusBlock, STATUS_INFO_LENGTH_MISMATCH, 0);

    info = (const FILE_FS_LABEL_INFORMATION *)FsInformation;
    if (info->VolumeLabelLength > Length - sizeof(ULONG) ||
        (info->VolumeLabelLength % sizeof(WCHAR)) != 0)
        return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);

    npipe_track = get_npipe_track(FileHandle);
    if (npipe_track) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);

    {
        int dir_id = nt_handle_to_myos_dir(FileHandle);
        if (myos_dir_handle_valid(dir_id)) {
            path = myos_dir_handles[dir_id].path;
        } else {
            int fd = nt_handle_to_myos_fd(FileHandle);
            if (fd < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_HANDLE, 0);
            track = get_file_track(fd);
            path = track ? track->path : NULL;
        }
    }

    /* up to 32 characters, any script (NTFS); a FAT32 / exFAT volume refuses more than its 11 */
    label_chars = info->VolumeLabelLength / sizeof(WCHAR);
    if (label_chars > 32) return iosb_return(IoStatusBlock, (NTSTATUS)0xC0000086 /* STATUS_INVALID_VOLUME_LABEL */, 0);
    bytes = myos_wide_to_utf8(info->VolumeLabel, (int)label_chars, label, (int)sizeof(label) - 1);
    if (bytes < 0) return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
    label[bytes] = '\0';

    letter = volume_letter_from_path(path);
    if (myos_set_volume_label(letter, label) < 0)
        return iosb_return(IoStatusBlock, STATUS_INVALID_PARAMETER, 0);
    return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
}

/* ---- [SQLITE-IO] diagnostic: failing or short file operations on SQLite
 * files (database, -wal, -shm, -journal).  Cheap: one path lookup only when a
 * call fails or a read is short.  Max 80 lines. ---------------------------- */
extern int _snprintf(char *buf, unsigned long long size, const char *fmt, ...);
static int sqlite_name_matches(const char *path)
{
    size_t i;
    for (i = 0; path[i]; i++) {
        if ((path[i] == 's' || path[i] == 'S') && (path[i + 1] == 'q' || path[i + 1] == 'Q') &&
            (path[i + 2] == 'l' || path[i + 2] == 'L') && (path[i + 3] == 'i' || path[i + 3] == 'I'))
            return 1;
        if ((path[i] == 'e' || path[i] == 'E') && (path[i + 1] == 't' || path[i + 1] == 'T') &&
            (path[i + 2] == 'i' || path[i + 2] == 'I') && (path[i + 3] == 'l' || path[i + 3] == 'L') &&
            (path[i + 4] == 'q' || path[i + 4] == 'Q'))
            return 1;                                   /* etilqs_*: SQLite temp files */
    }
    return 0;
}
static int sqlite_io_path_matches(HANDLE h, char *path, size_t len)
{
    if (ntdll_get_file_handle_path(h, path, len) != 0) return 0;
    return sqlite_name_matches(path);
}
/* a failed path-based operation (create/open/delete/attributes) on a SQLite file: SQLite turns
 * most of them into "disk I/O error" (SQLITE_IOERR_*) - the [SQLITE-IO] lines were handle-based
 * only, and runs 20/21 had the error without one */
static void sqlite_oa_trace(const char *op, POBJECT_ATTRIBUTES oa, NTSTATUS st, unsigned long a)
{
    static int logged;
    char path[512], line[700];
    if (NT_SUCCESS(st) || logged >= 200) return;
    if (!oa || !oa->ObjectName) return;
    if (object_attributes_to_myos_path(oa, path, sizeof(path)) < 0) return;
    if (!sqlite_name_matches(path)) return;
    logged++;
    _snprintf(line, sizeof(line) - 1, "[SQLITE-IO] %s '%s' a=0x%lx -> status=0x%x tid=%d\n", op, path, a, (unsigned)st, (int)myos_thread_self());
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}
/* Failure trace: the file C:\\MYOS\\NTFAIL.TRACE (or `set MYOS_NTFAIL_TRACE=1`) logs every NT file call by
 * name that fails, "not found" included, with the path and the calling thread:
 *   [NTFAIL] t=<ms> pid P tid T NtCreateFile 'path' -> status (arg)
 * For a program that reports only its own error code after some file operation (Office's
 * streaming engine: "SetCurrentState failed"); a WINEDEBUG=+file trace of 11000 unpacked files
 * runs into the log's rate limit. */
static int ntfail_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = myos_dbgenv("MYOS_NTFAIL_TRACE");
        on = (v && v[0] == '1') || myos_file_size("C:\\MYOS\\NTFAIL.TRACE") >= 0;
    }
    return on;
}
static void ntfail_oa(const char *op, POBJECT_ATTRIBUTES oa, NTSTATUS st, unsigned long arg)
{
    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
    extern uint64_t ntdll_monotonic_us(void);
    char path[300], line[460];
    static LONG n;
    if (!NT_SUCCESS(st) && ftrace_file() >= 0) {
        if (!oa || !oa->ObjectName || object_attributes_to_myos_path(oa, path, sizeof(path)) < 0) strcpy(path, "(no name)");
        if (file_trace_match(path)) {
            _snprintf(line, sizeof(line) - 1, "[FTRACE] t=%lu tid %u FAILED %s 0x%lx -> 0x%x '%s'\n", (unsigned long)NtGetTickCount(), (unsigned)myos_thread_self(), op, arg, (unsigned)st, path);
            line[sizeof(line) - 1] = 0;
            ftrace_out(line);
        }
    }
    if (NT_SUCCESS(st) || !ntfail_on() || __sync_add_and_fetch(&n, 1) > 20000) return;
    if (!oa || !oa->ObjectName || object_attributes_to_myos_path(oa, path, sizeof(path)) < 0) strcpy(path, "(no name)");
    _snprintf(line, sizeof(line) - 1, "[NTFAIL] t=%llu pid %d tid %d %s '%s' -> 0x%x (0x%lx)\n",
              (unsigned long long)(ntdll_monotonic_us() / 1000ULL), (int)myos_get_pid(), (int)myos_thread_self(), op, path, (unsigned)st, arg);
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}
/* The caller's name as a string of our own with a NUL behind it: a UNICODE_STRING needs none, and an empty one may point anywhere (address 2 in programs written in
 * Rust - Dropbox ended in here with an access violation, 2026-12-24) */
typedef struct { OBJECT_ATTRIBUTES oa; UNICODE_STRING us; WCHAR *heap, buf[260]; } name_copy_t;
static POBJECT_ATTRIBUTES name_copy(name_copy_t *c, POBJECT_ATTRIBUTES oa)
{
    WCHAR *p = c->buf;
    USHORT n;
    c->heap = 0;
    if (!oa || !oa->ObjectName) return oa;
    n = oa->ObjectName->Length / 2;
    if (n && !oa->ObjectName->Buffer) return oa;
    if (n >= 260 && !(p = c->heap = (WCHAR *)myos_alloc(((uint32_t)n + 1) * 2))) return oa;
    if (n) memcpy(p, oa->ObjectName->Buffer, (size_t)n * 2);
    p[n] = 0;
    c->oa = *oa;
    c->us.Buffer = p;
    c->us.Length = (USHORT)(n * 2);
    c->us.MaximumLength = (USHORT)(n * 2 < 0xfffe ? n * 2 + 2 : n * 2);
    c->oa.ObjectName = &c->us;
    return &c->oa;
}
static void name_copy_free(name_copy_t *c)
{
    if (c->heap) myos_free(c->heap);
}

NTSTATUS __stdcall NtCreateFile(HANDLE *FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess,
    ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength)
{
    OBJECT_ATTRIBUTES by_id;
    UNICODE_STRING by_name;
    WCHAR by_path[1024];
    name_copy_t own;
    if (FileHandle) *FileHandle = 0;
    if (CreateOptions & 0x2000 /* FILE_OPEN_BY_FILE_ID */) {
        NTSTATUS ist = file_by_id(ObjectAttributes, &by_id, &by_name, by_path, 1024);
        if (!NT_SUCCESS(ist)) return ist;
        ObjectAttributes = &by_id;
        CreateOptions &= ~0x2000u;
    }
    ObjectAttributes = name_copy(&own, ObjectAttributes);
    NTSTATUS st = NtCreateFile_impl(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, AllocationSize,
                                    FileAttributes, ShareAccess, CreateDisposition, CreateOptions, EaBuffer, EaLength);
    if (NT_SUCCESS(st) && FileHandle) {      /* OBJ_INHERIT of a file: handed down at process creation */
        extern void ntdll_file_inherit_note(HANDLE h, int on);
        ntdll_file_inherit_note(*FileHandle, ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT));
    }
    if (!NT_SUCCESS(st) && st != STATUS_OBJECT_NAME_NOT_FOUND)
        sqlite_oa_trace("NtCreateFile", ObjectAttributes, st, (unsigned long)((DesiredAccess & 0xffff) | (CreateDisposition << 16) | (ShareAccess << 24)));
    ntfail_oa("NtCreateFile", ObjectAttributes, st, (unsigned long)((DesiredAccess & 0xffff) | (CreateDisposition << 16) | (ShareAccess << 24)));
    name_copy_free(&own);
    return st;
}
NTSTATUS __stdcall NtOpenFile(HANDLE *FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock, ULONG ShareAccess, ULONG OpenOptions)
{
    OBJECT_ATTRIBUTES by_id;
    UNICODE_STRING by_name;
    WCHAR by_path[1024];
    name_copy_t own;
    if (FileHandle) *FileHandle = 0;
    if (OpenOptions & 0x2000 /* FILE_OPEN_BY_FILE_ID */) {
        NTSTATUS ist = file_by_id(ObjectAttributes, &by_id, &by_name, by_path, 1024);
        if (!NT_SUCCESS(ist)) return ist;
        ObjectAttributes = &by_id;
        OpenOptions &= ~0x2000u;
    }
    ObjectAttributes = name_copy(&own, ObjectAttributes);
    NTSTATUS st = NtOpenFile_impl(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, ShareAccess, OpenOptions);
    if (NT_SUCCESS(st) && FileHandle) {
        extern void ntdll_file_inherit_note(HANDLE h, int on);
        ntdll_file_inherit_note(*FileHandle, ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT));
    }
    if (!NT_SUCCESS(st) && st != STATUS_OBJECT_NAME_NOT_FOUND)
        sqlite_oa_trace("NtOpenFile", ObjectAttributes, st, (unsigned long)((DesiredAccess & 0xffff) | (ShareAccess << 24)));
    ntfail_oa("NtOpenFile", ObjectAttributes, st, (unsigned long)((DesiredAccess & 0xffff) | (ShareAccess << 24)));
    name_copy_free(&own);
    return st;
}
NTSTATUS __stdcall NtQueryAttributesFile(POBJECT_ATTRIBUTES ObjectAttributes, PFILE_BASIC_INFORMATION FileInformation)
{
    name_copy_t own;
    NTSTATUS st = NtQueryAttributesFile_impl(ObjectAttributes = name_copy(&own, ObjectAttributes), FileInformation);
    if (!NT_SUCCESS(st) && st != STATUS_OBJECT_NAME_NOT_FOUND) sqlite_oa_trace("NtQueryAttributesFile", ObjectAttributes, st, 0);
    ntfail_oa("NtQueryAttributesFile", ObjectAttributes, st, 0);
    name_copy_free(&own);
    return st;
}
NTSTATUS __stdcall NtQueryFullAttributesFile(POBJECT_ATTRIBUTES ObjectAttributes, PFILE_NETWORK_OPEN_INFORMATION FileInformation)
{
    name_copy_t own;
    NTSTATUS st = NtQueryFullAttributesFile_impl(ObjectAttributes = name_copy(&own, ObjectAttributes), FileInformation);
    if (!NT_SUCCESS(st) && st != STATUS_OBJECT_NAME_NOT_FOUND) sqlite_oa_trace("NtQueryFullAttributesFile", ObjectAttributes, st, 0);
    ntfail_oa("NtQueryFullAttributesFile", ObjectAttributes, st, 0);
    name_copy_free(&own);
    return st;
}
static void sqlite_io_trace(const char *op, HANDLE h, NTSTATUS st, unsigned long long a, unsigned long b, unsigned long long info, int short_read)
{
    static int logged;
    char path[260], line[420];
    {   /* MYOS_FILE_TRACE: every call on a traced file, successful ones too (first 1500) */
        static int ft = -1, ftn;
        if (ft < 0) { extern const char *myos_dbgenv(const char *name); const char *e = myos_dbgenv("MYOS_FILE_TRACE"); ft = (e && *e) ? 1 : 0; }
        if (ft && !console_is_handle(h) && myos_dir_handle_valid(nt_handle_to_myos_dir(h))) {
            _snprintf(line, sizeof(line) - 1, "a=%llu b=%lu info=%llu -> 0x%x", a, b, info, (unsigned)st);
            line[sizeof(line) - 1] = 0;
            ntdll_dir_trace(op, h, NULL, line);
        }
        else if (ft && (ftn < 1500 || ftrace_file() >= 0) && !console_is_handle(h) && !ntdll_get_file_handle_path(h, path, sizeof(path)) && file_trace_match(path)) {
            const char *bn = path;
            for (const char *q = path; *q; q++) if (*q == '\\') bn = q + 1;
            ftn++;
            _snprintf(line, sizeof(line) - 1, "[FTRACE] t=%lu tid %u %s h=%p a=%llu b=%lu info=%llu -> 0x%x '%s'\n",
                      (unsigned long)NtGetTickCount(), (unsigned)myos_thread_self(), op, h, a, b, info, (unsigned)st, bn);
            line[sizeof(line) - 1] = 0;
            ftrace_out(line);
        }
    }
    if (logged >= 400) return;
    if (NT_SUCCESS(st) && !short_read) return;
    if (console_is_handle(h)) return;                   /* console / std pipes: EOF of a pipe is no failure */
    if (NT_SUCCESS(st)) {                               /* short read: SQLite's pager never reads past the size it
                                                           queried, so this is SQLITE_IOERR_SHORT_READ = "disk I/O error"
                                                           unless it is the WAL/journal header probe (a < 100) */
        static int shorts;
        if (a != (unsigned long long)-1 && a < 100) return;
        if (shorts++ >= 40) return;
        op = "SHORT-READ";
    }
    if (st == STATUS_PENDING || st == STATUS_END_OF_FILE || (unsigned)st == 0x80000005u) return;      /* 0x80000005: the name did not fit, asked for without one */
    if (st == STATUS_RANGE_NOT_LOCKED || st == STATUS_LOCK_NOT_GRANTED) {
        /* lock failures too (capped): SQLite turns an unlock failure other than ERROR_NOT_LOCKED
         * and a lock failure other than ERROR_LOCK_VIOLATION into SQLITE_IOERR_UNLOCK/LOCK
         * = "disk I/O error"; QuotaManager IO's PRAGMA user_version failed right after open */
        static int lockfails;
        if (lockfails++ >= 120) return;
    }
    (void)short_read;
    if (ntfail_on() && !NT_SUCCESS(st)) {
        extern uint64_t ntdll_monotonic_us(void);
        static LONG nf;
        if (__sync_add_and_fetch(&nf, 1) <= 20000) {
            if (ntdll_get_file_handle_path(h, path, sizeof(path))) strcpy(path, "(no path)");
            _snprintf(line, sizeof(line) - 1, "[NTFAIL] t=%llu pid %d tid %d %s h=%p '%s' a=%llu b=%lu -> 0x%x\n",
                      (unsigned long long)(ntdll_monotonic_us() / 1000ULL), (int)myos_get_pid(), (int)myos_thread_self(), op, h, path, a, b, (unsigned)st);
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
        return;
    }
    if (!sqlite_io_path_matches(h, path, sizeof(path))) {
        /* unknown path or not a SQLite name: still report hard failures on NT file handles
         * (the "disk I/O error" of runs 23-25 produced no trace line at all) */
        static int other;
        if (NT_SUCCESS(st) || (intptr_t)h < (intptr_t)MYOS_NTH_KERNEL_END || other++ >= 60) return;
        if (!ntdll_get_file_handle_path(h, path, sizeof(path))) {} else strcpy(path, "(no path)");
        op = op; /* keep */
    }
    logged++;
    _snprintf(line, sizeof(line) - 1, "[SQLITE-IO] %s h=%p '%s' a=%llu b=%lu -> status=0x%x info=%llu tid=%d\n",
              op, h, path, a, b, (unsigned)st, info, (int)myos_thread_self());
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}
NTSTATUS __stdcall NtReadFile(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID Buffer,
    ULONG Length,
    PLARGE_INTEGER ByteOffset,
    PULONG Key)
{
    if (ntdll_is_nul_handle(FileHandle)) return nul_io(IoStatusBlock, Event, STATUS_END_OF_FILE, 0);
    if (myos_dir_handle_valid(nt_handle_to_myos_dir(FileHandle))) return STATUS_INVALID_DEVICE_REQUEST;      /* a folder (ERROR_INVALID_FUNCTION) */
    {   /* a file on a kernel driver's device */
        extern int ntdll_device_is_handle(HANDLE);
        extern NTSTATUS ntdll_device_io(HANDLE, int, ULONG, const void *, ULONG, void *, ULONG, ULONGLONG, uintptr_t *);
        if (ntdll_device_is_handle(FileHandle)) {
            uintptr_t dev_info = 0;
            NTSTATUS dev_st = ntdll_device_io(FileHandle, 3 /* IRP_CALL_READ */, 0, NULL, 0, Buffer, Length,
                                              ByteOffset ? (ULONGLONG)ByteOffset->QuadPart : 0, &dev_info);
            return nul_io(IoStatusBlock, Event, dev_st, dev_info);
        }
    }
    PIO_STATUS_BLOCK async_iosb = myos_iosb_async_ptr(IoStatusBlock);   /* before anything writes the block */
    NTSTATUS st = NtReadFile_impl(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, Buffer, Length, ByteOffset, Key, async_iosb);
    if (st == STATUS_PENDING) myos_iosb_async_pending(IoStatusBlock, async_iosb);
    sqlite_io_trace("NtReadFile", FileHandle, st, (unsigned long long)(ByteOffset ? ByteOffset->QuadPart : -1), Length, IoStatusBlock ? IoStatusBlock->Information : 0, IoStatusBlock && NT_SUCCESS(st) && IoStatusBlock->Information < Length);
    return st;
}
NTSTATUS __stdcall NtWriteFile(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID Buffer,
    ULONG Length,
    PLARGE_INTEGER ByteOffset,
    PULONG Key)
{
    if (ntdll_is_nul_handle(FileHandle)) return nul_io(IoStatusBlock, Event, STATUS_SUCCESS, Length);
    if (myos_dir_handle_valid(nt_handle_to_myos_dir(FileHandle))) return STATUS_INVALID_DEVICE_REQUEST;
    {   /* a file on a kernel driver's device */
        extern int ntdll_device_is_handle(HANDLE);
        extern NTSTATUS ntdll_device_io(HANDLE, int, ULONG, const void *, ULONG, void *, ULONG, ULONGLONG, uintptr_t *);
        if (ntdll_device_is_handle(FileHandle)) {
            uintptr_t dev_info = 0;
            NTSTATUS dev_st = ntdll_device_io(FileHandle, 4 /* IRP_CALL_WRITE */, 0, Buffer, Length, NULL, 0,
                                              ByteOffset ? (ULONGLONG)ByteOffset->QuadPart : 0, &dev_info);
            return nul_io(IoStatusBlock, Event, dev_st, dev_info);
        }
    }
    PIO_STATUS_BLOCK async_iosb = myos_iosb_async_ptr(IoStatusBlock);
    NTSTATUS st = NtWriteFile_impl(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, Buffer, Length, ByteOffset, Key, async_iosb);
    if (st == STATUS_PENDING) myos_iosb_async_pending(IoStatusBlock, async_iosb);
    sqlite_io_trace("NtWriteFile", FileHandle, st, (unsigned long long)(ByteOffset ? ByteOffset->QuadPart : -1), Length, IoStatusBlock ? IoStatusBlock->Information : 0, 0);
    return st;
}
/* MYOS_NPIPE_NAMES: a query / set / control call on a named pipe handle with its result ("what did
 * the client ask the pipe before it gave up") */
void ntdll_npipe_call_trace(const char *call, HANDLE handle, unsigned long arg, NTSTATUS st)
{
    extern void ntdll_npipe_name_trace(const char *op, const char *name, long result);
    int endpoint = -1;
    char info[96];
    if (ntdll_get_named_pipe_handle_info(handle, &endpoint, NULL, NULL) < 0) return;
    _snprintf(info, sizeof(info) - 1, "%s ep=%d arg=0x%lx", call, endpoint, arg);
    info[sizeof(info) - 1] = 0;
    ntdll_npipe_name_trace("call", info, (long)st);
}

NTSTATUS __stdcall NtQueryInformationFile(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass)
{
    if (ntdll_is_nul_handle(FileHandle)) return nul_query_information(IoStatusBlock, FileInformation, Length, (int)FileInformationClass);
    ntdll_file_track_adopt(nt_handle_to_myos_fd(FileHandle));
    NTSTATUS st = NtQueryInformationFile_impl(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
    ntdll_npipe_call_trace("NtQueryInformationFile", FileHandle, (unsigned long)FileInformationClass, st);
    sqlite_io_trace("NtQueryInformationFile", FileHandle, st, (unsigned long long)FileInformationClass, Length, 0, 0);
    return st;
}
NTSTATUS __stdcall NtSetInformationFile(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation,
    ULONG Length,
    FILE_INFORMATION_CLASS FileInformationClass)
{
    if (ntdll_is_nul_handle(FileHandle)) return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
    ntdll_file_track_adopt(nt_handle_to_myos_fd(FileHandle));
    NTSTATUS st = NtSetInformationFile_impl(FileHandle, IoStatusBlock, FileInformation, Length, FileInformationClass);
    ntdll_npipe_call_trace("NtSetInformationFile", FileHandle, (unsigned long)FileInformationClass, st);
    sqlite_io_trace("NtSetInformationFile", FileHandle, st, (unsigned long long)FileInformationClass, Length, 0, 0);
    return st;
}
NTSTATUS __stdcall NtFlushBuffersFile(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock)
{
    if (ntdll_is_nul_handle(FileHandle)) return iosb_return(IoStatusBlock, STATUS_SUCCESS, 0);
    ntdll_file_track_adopt(nt_handle_to_myos_fd(FileHandle));
    NTSTATUS st = NtFlushBuffersFile_impl(FileHandle, IoStatusBlock);
    sqlite_io_trace("NtFlushBuffersFile", FileHandle, st, 0, 0, 0, 0);
    return st;
}
NTSTATUS __stdcall NtLockFile(
    HANDLE FileHandle,
    HANDLE Event,
    PIO_APC_ROUTINE ApcRoutine,
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    PLARGE_INTEGER ByteOffset,
    PLARGE_INTEGER Length,
    PULONG Key,
    UCHAR FailImmediately,
    UCHAR ExclusiveLock)
{
    NTSTATUS st = NtLockFile_impl(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, ByteOffset, Length, Key, FailImmediately, ExclusiveLock);
    sqlite_io_trace("NtLockFile", FileHandle, st, (unsigned long long)(ByteOffset ? ByteOffset->QuadPart : -1), (unsigned long)(Length ? Length->QuadPart : 0), ExclusiveLock, 0);
    return st;
}
