/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_win32srv.c — Client-side request/reply helper for WIN32SRV.EXE.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_arch.h"
#include "ntdll_myos_win32srv.h"
#include "../../kernel/job_policy.h"
__declspec(dllimport) int myos_job_policy(uint32_t pid, int ui);
__declspec(dllimport) int myos_job_start_ui_service(void);
#include "../../userland/win32srv_proto.h"
extern int ntdll_fast_tid(void);   /* TEB based thread id, ntdll_myos_thread.c */

static volatile uint32_t next_req_id = 1;

extern int ntdll_myos_current_process_id(void);
static volatile int wsr_process_connected;   /* set once any thread of the process connected to WIN32SRV */

#define WSR_REPLY_CACHE_INITIAL_SLOTS 32
#define WSR_CLIENT_STATE_INITIAL_SLOTS 64
typedef struct {
    int used;
    wsr_reply_t reply;
} wsr_reply_cache_t;

typedef struct {
    int used;
    uint32_t pid;
    int srv_qid;
    int clt_qid;
    int clt_wait_handle;
    int srv_ready;
    int srv_init_done;
    int req_depth;                  /* requests of this thread that wait for their answers (wsr_req_depth_enter) */
    uint32_t asked;                 /* requests of this thread that may have changed something about its message queue (wsr_note_request) */
    wsr_queue_look_t look;          /* how WIN32SRV said the queue looks, until somebody fetches it (win32srv_queue_look) ... */
    uint32_t look_asked;            /* ... and "asked" at that moment */
    wsr_reply_cache_t *reply_cache;
    size_t reply_cache_capacity;
} wsr_client_state_t;

static ntdll_myos_slot_table_t client_states;
static volatile int client_states_lock = 0;

static uint32_t alloc_req_id(void)
{
    return (uint32_t)__atomic_add_fetch(&next_req_id, 1, __ATOMIC_SEQ_CST);
}

static void client_lock(void)
{
    while (__sync_lock_test_and_set(&client_states_lock, 1))
        myos_task_yield();
}

static void client_unlock(void)
{
    __sync_lock_release(&client_states_lock);
}

/* every other thread of the process has just been ended: one that held the lock will never give it back, and the last thread would wait for it until the
 * kernel ends the process after 30 s (a program that reads films has many short threads when it ends) */
void win32srv_others_gone(void)
{
    client_unlock();
}

static uint32_t current_client_id(void)
{
    uint32_t tid = (uint32_t)ntdll_fast_tid();   /* was a syscall per RPC */
    return tid ? tid : (uint32_t)myos_get_pid();
}

static uint32_t current_owner_pid(void)
{
    int pid = ntdll_myos_current_process_id();
    return pid > 0 ? (uint32_t)pid : (uint32_t)myos_get_pid();
}

static void build_client_qname(char *buf, size_t buflen, uint32_t client_id)
{
    const char *p = WSR_CLIENT_QPREFIX;
    size_t n = 0;
    while (*p && n + 1 < buflen) buf[n++] = *p++;
    char tmp[16];
    int tp = 0;
    uint32_t v = client_id;
    if (v == 0) tmp[tp++] = '0';
    while (v) { tmp[tp++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (tp-- > 0 && n + 1 < buflen) buf[n++] = tmp[tp];
    buf[n] = 0;
}

static void clear_reply_cache(wsr_client_state_t *state)
{
    if (!state) return;
    if (state->reply_cache && state->reply_cache_capacity)
        memset(state->reply_cache, 0, state->reply_cache_capacity * sizeof(state->reply_cache[0]));
}

static wsr_client_state_t *client_state_slot(int slot)
{
    if (slot < 0) return NULL;
    return (wsr_client_state_t *)ntdll_myos_slot_table_get(&client_states, (size_t)slot);
}

static int client_state_ensure(int slot)
{
    if (slot < 0) return 0;
    return ntdll_myos_slot_table_ensure(&client_states, (size_t)slot,
                                        WSR_CLIENT_STATE_INITIAL_SLOTS, sizeof(wsr_client_state_t));
}

static int ensure_reply_cache_capacity(wsr_client_state_t *state, size_t needed)
{
    size_t old_capacity, new_capacity, bytes;
    wsr_reply_cache_t *new_cache;

    if (!state) return 0;
    if (state->reply_cache_capacity >= needed) return 1;
    old_capacity = state->reply_cache_capacity;
    new_capacity = old_capacity ? old_capacity : WSR_REPLY_CACHE_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > ((size_t)-1) / 2) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow(new_capacity, sizeof(*new_cache), &bytes)) return 0;
    new_cache = (wsr_reply_cache_t *)ntdll_myos_zalloc(bytes);
    if (!new_cache) return 0;
    if (state->reply_cache && old_capacity)
    {
        memcpy(new_cache, state->reply_cache, old_capacity * sizeof(*new_cache));
        myos_free(state->reply_cache);
    }
    state->reply_cache = new_cache;
    state->reply_cache_capacity = new_capacity;
    return 1;
}

static int cache_take_reply(wsr_client_state_t *state, uint32_t req_id, wsr_reply_t *reply)
{
    if (!state) return 0;
    for (size_t i = 0; i < state->reply_cache_capacity; i++) {
        if (!state->reply_cache[i].used) continue;
        if (state->reply_cache[i].reply.req_id != req_id) continue;
        if (reply) *reply = state->reply_cache[i].reply;
        state->reply_cache[i].used = 0;
        return 1;
    }
    return 0;
}

static void cache_store_reply(wsr_client_state_t *state, const wsr_reply_t *reply)
{
    size_t old_capacity;

    if (!state || !reply) return;

    if (!ensure_reply_cache_capacity(state, 1)) return;
    for (size_t i = 0; i < state->reply_cache_capacity; i++) {
        if (!state->reply_cache[i].used) {
            state->reply_cache[i].used = 1;
            state->reply_cache[i].reply = *reply;
            return;
        }
    }

    old_capacity = state->reply_cache_capacity;
    if (ensure_reply_cache_capacity(state, old_capacity + 1))
    {
        state->reply_cache[old_capacity].used = 1;
        state->reply_cache[old_capacity].reply = *reply;
    }
}

extern int snprintf(char *, unsigned long long, const char *, ...);
/* The per-thread client state remembers the kernel handle of its reply queue.  When the state
 * is reaped (thread gone) or dropped, the handle must only be closed if it still wraps THIS
 * queue: a stale number (already closed, reused by another thread's object - e.g. the IOCP wait
 * of the IPC I/O thread) would otherwise close somebody else's handle (Firefox: lost IPC
 * replies, MessageChannel assert, SQLite handles invalid).  [WSR-STALE] names such a case. */
static void close_client_wait_handle(wsr_client_state_t *state, const char *why)
{
    int h = state->clt_wait_handle;
    state->clt_wait_handle = -1;
    if (h <= 0) return;
    {
        int type = myos_handle_get_type(h);
        int id = myos_handle_get_id(h);
        if (type != MYOS_HANDLE_TYPE_MSGQ || (state->clt_qid >= 0 && id != state->clt_qid)) {
            extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
            extern void myos_print(const char *s);
            static int logged;
            if (logged++ < 20) {
                char line[200];
                _snprintf(line, sizeof(line), "[WSR-STALE] %s: client tid %u wait handle %d is type %d id %d (expected msgq %d) - not closed\n",
                          why, (unsigned)state->pid, h, type, id, state->clt_qid);
                myos_print(line);
            }
            return;
        }
    }
    myos_handle_close(h);
}

static void reset_client_state(wsr_client_state_t *state)
{
    if (!state) return;

    close_client_wait_handle(state, "reap/reset");
    if (state->clt_qid >= 0) {
        myos_msgq_close(state->clt_qid);
        state->clt_qid = -1;
    }
    if (state->srv_qid >= 0) {
        myos_msgq_close(state->srv_qid);
        state->srv_qid = -1;
    }

    clear_reply_cache(state);
    state->srv_ready = 0;
    state->srv_init_done = 0;
    state->req_depth = 0;
    state->pid = 0;
    state->used = 0;
}

static void drop_client_transport(wsr_client_state_t *state)
{
    if (!state) return;

    close_client_wait_handle(state, "drop transport");
    if (state->clt_qid >= 0) {
        myos_msgq_close(state->clt_qid);
        state->clt_qid = -1;
    }
    if (state->srv_qid >= 0) {
        myos_msgq_close(state->srv_qid);
        state->srv_qid = -1;
    }

    clear_reply_cache(state);
    state->srv_ready = 0;
    state->srv_init_done = 0;
}

static int ensure_reply_wait_handle(wsr_client_state_t *state)
{
    if (!state || state->clt_qid < 0) return -1;
    if (state->clt_wait_handle > 0) return state->clt_wait_handle;

    state->clt_wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_MSGQ, state->clt_qid);
    return state->clt_wait_handle;
}

static wsr_client_state_t *current_client_state(void)
{
    uint32_t pid = current_client_id();
    wsr_client_state_t *free_state = NULL;
    size_t capacity;
    /* Reaping dead clients asked the kernel (myos_task_alive) for every OTHER
     * client state on every request: O(threads) syscalls per RPC, 34k per 10 s
     * in Firefox.  Do that at most every 50 ms. */
    static uint64_t last_reap_us;
    extern uint64_t ntdll_monotonic_us(void);
    uint64_t now_us = ntdll_monotonic_us();
    int reap = (now_us - last_reap_us) > 50000ULL;
    if (reap) last_reap_us = now_us;

    client_lock();
    capacity = ntdll_myos_slot_table_capacity(&client_states);
    for (size_t i = 0; i < capacity; i++) {
        wsr_client_state_t *state = client_state_slot((int)i);
        if (!state) continue;
        if (!state->used) {
            if (!free_state) free_state = state;
            continue;
        }
        if (state->pid == pid) {
            client_unlock();
            return state;
        }
        if (reap && !myos_task_alive(state->pid)) {
            {
                extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
                extern void myos_print(const char *s);
                static int logged;
                if (logged++ < 40) {
                    char line[160];
                    _snprintf(line, sizeof(line), "[WSR-REAP] tid %u by tid %u: dead client state reset (wait handle %d qid %d)\n",
                              (unsigned)state->pid, (unsigned)pid, state->clt_wait_handle, state->clt_qid);
                    myos_print(line);
                }
            }
            reset_client_state(state);
            if (!free_state) free_state = state;
            continue;
        }
    }
    if (!free_state) {
        if (client_state_ensure((int)capacity))
            free_state = client_state_slot((int)capacity);
    }

    if (free_state) {
        wsr_reply_cache_t *reply_cache = free_state->reply_cache;
        size_t reply_cache_capacity = free_state->reply_cache_capacity;
        memset(free_state, 0, sizeof(*free_state));
        free_state->reply_cache = reply_cache;
        free_state->reply_cache_capacity = reply_cache_capacity;
        clear_reply_cache(free_state);
        free_state->used = 1;
        free_state->pid = pid;
        free_state->srv_qid = -1;
        free_state->clt_qid = -1;
        free_state->clt_wait_handle = -1;
        client_unlock();
        return free_state;
    }

    client_unlock();
    return NULL;
}

/* Last hook-table generation seen in any server reply (see wsr_reply_t.hook_gen). */
static volatile uint32_t win32srv_hook_gen_seen;
static volatile uint32_t win32srv_tree_gen_seen;
uint32_t win32srv_tree_generation(void)
{
    return win32srv_tree_gen_seen;
}
uint32_t win32srv_hook_generation(void)
{
    return win32srv_hook_gen_seen;
}

static int recv_one_reply(wsr_client_state_t *state, int blocking, wsr_reply_t *reply)
{
    uint32_t rtype = 0;
    uint32_t sender = 0;
    int got;

    if (!state || state->clt_qid < 0) return -1;
    if (blocking)
        got = myos_msgq_recv(state->clt_qid, WSR_MSG_REPLY, reply, sizeof(*reply), &rtype, &sender);
    else
        got = myos_msgq_try_recv(state->clt_qid, WSR_MSG_REPLY, reply, sizeof(*reply), &rtype, &sender);

    if (got < 0) return -1;
    if (!blocking && got == 0) return 0;
    /* the server trims replies to their last non-zero word (reply_used_size) */
    if (got > 0 && (size_t)got < sizeof(*reply))
        memset((uint8_t *)reply + got, 0, sizeof(*reply) - (size_t)got);
    if (got > 0 && reply->hook_gen) win32srv_hook_gen_seen = reply->hook_gen;
    if (got > 0 && reply->tree_gen) win32srv_tree_gen_seen = reply->tree_gen;
    return (got > 0) ? 1 : 0;
}

/* Returns 1 when a matching reply was found, 0 when none is currently
 * available in nonblocking mode, and -1 on transport failure.
 *
 * NOTE: the blocking path waits forever on purpose.  win32srv multiplexes BOTH
 * RPC replies AND cross-task sync-object waits (events/mutexes) over this same
 * reply channel, and a sync-object wait legitimately blocks until the object is
 * signalled (possibly a very long time).  An RPC-only timeout therefore lives
 * one level up in request_reply()/request_reply_sized(), NOT here -- timing out
 * a genuine event wait would spuriously fail it (STATUS_UNSUCCESSFUL) and crash
 * the waiter. */
static int recv_matching_reply(wsr_client_state_t *state, uint32_t req_id, int blocking, wsr_reply_t *reply)
{
    wsr_reply_t tmp;

    if (!state) return -1;
    if (cache_take_reply(state, req_id, reply)) return 1;

    for (;;) {
        int rc = recv_one_reply(state, blocking, &tmp);
        if (rc <= 0) return rc;
        if (tmp.req_id == req_id) {
            if (reply) *reply = tmp;
            return 1;
        }
        /* DIAG: a reply arrived but its req_id does not match the one we are
         * waiting for.  If this repeats indefinitely the client is wedged
         * forever waiting for a reply that never arrives with the right id
         * (lost reply / req_id desync) — the observed whole-GUI "freeze" where
         * salamand polls myos_msgq_try_recv (NR 137) without end.  Log the
         * wanted vs received ids, rate-limited. */
        {
            extern int snprintf(char *, unsigned long long, const char *, ...);
            static int wsr_mm_log = 0;
            if (wsr_mm_log++ < 120) {
                char _b[176];
                snprintf(_b, sizeof(_b),
                         "[WSR-MISMATCH] pid=%u want_req=%u blocking=%d got: op=%u req=%u status=%u\n",
                         (unsigned)state->pid, (unsigned)req_id, blocking,
                         (unsigned)tmp.op, (unsigned)tmp.req_id,
                         (unsigned)tmp.status);
                myos_wine_debug_print(_b);
            }
        }
        cache_store_reply(state, &tmp);
        if (!blocking) return 0;
    }
}

/* Bounded wait for an RPC reply (request_reply path only).  Unlike a sync-object
 * wait, an RPC reply is expected promptly; if it never arrives (reply lost,
 * server stalled, cache desync under reentrancy) an infinite wait would deadlock
 * the whole thread and silently freeze the system.  Poll non-blocking with a
 * short yield burst (catches the common immediate reply with ~no latency) then
 * sleep-poll up to a multi-second deadline, then give up with an error -- Wine's
 * SendMessageTimeout(SMTO_ABORTIFHUNG) behaviour. */
/* A handful of yield polls catches the common immediate reply; after that
 * block on the reply queue handle (kernel wakes us when a message lands)
 * instead of spinning thousands of yield syscalls per RPC.  Under TCG the
 * yield storm ate the CPU the server needed: Delphi apps with hundreds of
 * controls (PDFEdit) took minutes to start. 8 yields + 500 x 10 ms = ~5 s. */
#define WSR_REPLY_YIELD_POLLS   3   /* a few yields catch fast replies; then block on the queue wait handle (0 = block at once: page never rendered, kernel wakes are not preemptive) */
#define WSR_REPLY_SLEEP_POLLS   500

/* How long a request looks out for its answer before the thread goes to sleep (us): waking a processor costs 30 .. 100 us, the answer 2.  Only with four
 * processors or more: the server needs one of its own.  MYOS_WSR_SPIN = microseconds, 0 = off (WIN32SRV.EXE does the same while it waits for requests). */
static uint32_t wsr_spin_us(void)
{
    static volatile int spin = -1;
    if (spin < 0) {
        const char *e = myos_getenv("MYOS_WSR_SPIN"); int v = 0;
        if (e && *e >= '0' && *e <= '9') { while (*e >= '0' && *e <= '9' && v < 100000) v = v * 10 + (*e++ - '0'); }
        else v = *(volatile uint32_t *)(uintptr_t)(0x7ffe0000 + 0x3c0) >= 4 ? 60 : 0;      /* KUSER ActiveProcessorCount */
        spin = v;
    }
    return (uint32_t)spin;
}

static int recv_rpc_reply_timed(wsr_client_state_t *state, uint32_t req_id, wsr_reply_t *reply)
{
    int empty_polls = 0;
    uint32_t spin = wsr_spin_us();

    if (spin) {
        extern uint64_t ntdll_monotonic_us(void);
        uint64_t since = ntdll_monotonic_us();
        do {
            int rc = recv_matching_reply(state, req_id, 0 /* non-blocking */, reply);
            if (rc != 0) return rc;
            for (int i = 0; i < 16; i++) myos_arch_pause();
        } while (ntdll_monotonic_us() - since < spin);
        empty_polls = WSR_REPLY_YIELD_POLLS;
    }
    for (;;) {
        int rc = recv_matching_reply(state, req_id, 0 /* non-blocking */, reply);
        if (rc != 0) return rc;           /* 1 = got it, -1 = transport error */
        if (++empty_polls >= WSR_REPLY_YIELD_POLLS + WSR_REPLY_SLEEP_POLLS) {
            myos_wine_debug_print(
                "[win32srv-client] RPC reply timeout - aborting to avoid deadlock\n");
            return -1;
        }
        if (empty_polls <= WSR_REPLY_YIELD_POLLS) {
            myos_task_yield();
        } else {
            int h = ensure_reply_wait_handle(state);
            if (h > 0) myos_wait_single(h, 10);   /* wakes early when the reply arrives */
            else myos_task_sleep(1);
        }
    }
}

/* RPC rate diagnostic (2026-11-09): a thread that sends more than 1000 requests in 5 s is
 * spinning on the server (Firefox main thread: 4000 yields/s, UI dead).  One line per 5 s
 * names the process/thread and its six most frequent ops ("[WSR-RATE] ... op151=NNN"). */
static void wsr_rate_note(uint32_t op)
{
    extern uint64_t ntdll_monotonic_us(void);
    extern void myos_print(const char *s);
    static unsigned int counts[256], total, printed;
    static uint64_t window_start;
    uint64_t now = ntdll_monotonic_us();
    static unsigned int ever, seq_printed;
    if (op < 256) counts[op]++;
    total++;
    if (++ever >= 300000 && seq_printed < 24) {
        static char seq[200];
        static int sp;
        sp += snprintf(seq + sp, sizeof(seq) - (size_t)sp, " %u", op);
        if (++seq_printed == 24 || sp > 180) {
            char line[260];
            snprintf(line, sizeof(line), "[WSR-SEQ] tid=%u ops:%s%s", (unsigned)current_client_id(), seq, "\n");
            myos_print(line);
            seq_printed = 24;
        }
    }
    if (now - window_start < 5000000ULL) return;
    if (total >= 1000 && printed < 60)
    {
        char line[400];
        int n;
        printed++;
        n = snprintf( line, sizeof(line), "[WSR-RATE] pid=%u tid=%u %u requests in %u ms:",
                      (unsigned)current_owner_pid(), (unsigned)current_client_id(), total,
                      (unsigned)((now - window_start) / 1000ULL) );
        for (int k = 0; k < 6; k++)
        {
            unsigned int best = 0, best_op = 0;
            for (unsigned int i = 0; i < 256; i++) if (counts[i] > best) { best = counts[i]; best_op = i; }
            if (!best) break;
            n += snprintf( line + n, sizeof(line) - (size_t)n, " op%u=%u", best_op, best );
            counts[best_op] = 0;
            if ((size_t)n >= sizeof(line) - 24) break;
        }
        snprintf( line + n, sizeof(line) - (size_t)n, "%s", "\n" );
        myos_print( line );
    }
    for (unsigned int i = 0; i < 256; i++) counts[i] = 0;
    total = 0;
    window_start = now;
}

/* Request buffers of the variable-size requests come from a small lock-free pool: every one was a
 * myos_alloc (a system call that maps and zeroes a whole page) plus a myos_free per request - an
 * idle Excel's COM wait loop spent 16 % of its CPU there (win32srv_wait_async_begin, 2026-12-03
 * [ALLOC-WHO]).  A request that finds the pool used up gets a page as before. */
#define WSR_REQ_POOL     16
#define WSR_REQ_BUF_SIZE (WSR_MSG_MAX_PAYLOAD + 256u)
static unsigned char *wsr_req_pool;
static volatile uint32_t wsr_req_pool_free = 0xFFFFu;   /* bit set = buffer free */
static volatile int wsr_req_pool_init;
static void *wsr_req_alloc(size_t size)
{
    if (size <= WSR_REQ_BUF_SIZE) {
        if (!wsr_req_pool && __sync_bool_compare_and_swap(&wsr_req_pool_init, 0, 1)) {
            unsigned char *p = (unsigned char *)myos_alloc(WSR_REQ_POOL * WSR_REQ_BUF_SIZE);
            if (p) __atomic_store_n(&wsr_req_pool, p, __ATOMIC_RELEASE);
            else wsr_req_pool_init = 0;
        }
        unsigned char *pool = __atomic_load_n(&wsr_req_pool, __ATOMIC_ACQUIRE);
        if (pool) {
            for (;;) {
                uint32_t f = wsr_req_pool_free;
                if (!f) break;
                int i = __builtin_ctz(f);
                if (__sync_bool_compare_and_swap(&wsr_req_pool_free, f, f & ~(1u << i))) {
                    void *b = pool + (size_t)i * WSR_REQ_BUF_SIZE;
                    memset(b, 0, size ? size : 1);
                    return b;
                }
            }
        }
    }
    return ntdll_myos_zalloc(size);
}
static void wsr_req_free(void *ptr)
{
    unsigned char *pool = __atomic_load_n(&wsr_req_pool, __ATOMIC_ACQUIRE);
    if (ptr && pool && (unsigned char *)ptr >= pool && (unsigned char *)ptr < pool + WSR_REQ_POOL * WSR_REQ_BUF_SIZE) {
        uint32_t i = (uint32_t)(((unsigned char *)ptr - pool) / WSR_REQ_BUF_SIZE);
        __sync_fetch_and_or(&wsr_req_pool_free, 1u << i);
        return;
    }
    myos_free(ptr);
}

/* What a thread knows about its own message queue (wsr_queue_look_t) stays true while it asks for these things only.  Whatever is not named here counts
 * as a change: one too few costs a question, one too many loses messages.  Messages and answers for other threads change theirs. */
static void wsr_note_request(wsr_client_state_t *state, const wsr_request_t *req)
{
    uint32_t tid;

    wsr_rate_note( req->op );
    switch (req->op) {
    case WSR_OP_SET_EVENT:
    case WSR_OP_RESET_EVENT:
    case WSR_OP_WAIT:
    case WSR_OP_CANCEL_WAIT:
    case WSR_OP_PING:
    case WSR_OP_QUEUE_UPDATE:                   /* its masks */
    case WSR_OP_QUEUE_STATUS:                   /* these say how it looks */
    case WSR_OP_QUEUE_PEEK_MESSAGE:
    case WSR_OP_TIMER_PEEK:
    case WSR_OP_QUEUE_ALLOC_MESSAGE_ID:
    case WSR_OP_QUEUE_ALLOC_HARDWARE_ID:
    case WSR_OP_QUEUE_QUERY_MESSAGE_BITS:
    case WSR_OP_SESSION_OPEN:
    case WSR_OP_SESSION_ALLOC_HANDLE:
    case WSR_OP_SESSION_ALLOC_OBJECT:
    case WSR_OP_SESSION_SET_ENTRY:
    case WSR_OP_INPUT_GET_STATE:
    case WSR_OP_KEY_STATE_GET:
    case WSR_OP_CURSOR_RECORD:
    case WSR_OP_CURSOR_GET_HISTORY:
    case WSR_OP_HOOK_START_CHAIN:
    case WSR_OP_HOOK_FINISH_CHAIN:
    case WSR_OP_HOOK_GET_INFO:
    case WSR_OP_SPECIAL_WINDOWS_GET:
    case WSR_OP_CLASS_QUERY:
    case WSR_OP_CLASS_INFO_GET:
    case WSR_OP_USER_ATOM_GET_NAME:
    case WSR_OP_WINOBJ_CONTEXT_GET:
    case WSR_OP_WINDOW_PROP_GET:
    case WSR_OP_WINDOW_PROP_SET:
    case WSR_OP_WINDOW_PROP_REMOVE:
    case WSR_OP_WINDOW_PROP_LIST:
    case WSR_OP_WINDOW_TEXT_GET:
    case WSR_OP_WINDOW_TEXT_SET:
    case WSR_OP_WINDOW_LAYERED_GET:
    case WSR_OP_WINDOW_REGION_GET:
    case WSR_OP_WINDOW_META_GET:
    case WSR_OP_WINDOW_INFO_GET:
    case WSR_OP_WINDOW_RECTS_GET:
    case WSR_OP_WINDOW_ZORDER_GET:
    case WSR_OP_WINDOW_PAINT_GET:
    case WSR_OP_WINDOW_PAINT_QUERY_TID:
    case WSR_OP_WINDOW_VISIBLE_REGION:
    case WSR_OP_WINDOW_CLASS_WINDOWS:
    case WSR_OP_WINDOW_CHILDREN_FROM_POINT:
    case WSR_OP_WINDOW_LIST:
    case WSR_OP_WINDOW_PLACEMENT_GET:
    case WSR_OP_WINDOW_SCROLL_GET:
    case WSR_OP_WINDOW_SCROLL_SET:
    case WSR_OP_WINDOW_EXTRA_GET:
    case WSR_OP_WINDOW_EXTRA_SET:
    case WSR_OP_WINDOW_TREE_GET:
    case WSR_OP_WINDOW_PARENTS_GET:
    case WSR_OP_WINDOW_OFFSET_GET:
    case WSR_OP_WINDOW_IS_HUNG:
        return;
    case WSR_OP_QUEUE_POST_MESSAGE:
    case WSR_OP_QUEUE_POST_MESSAGE_PAYLOAD:
    case WSR_OP_QUEUE_POST_MESSAGE_PAYLOAD_CHUNK:
    case WSR_OP_SEND_RESULT_SET:
    case WSR_OP_SEND_RESULT_SET_PAYLOAD:
    case WSR_OP_SEND_RESULT_SET_PAYLOAD_CHUNK:
        tid = req->queue_post_message.tid;      /* the first field of them all */
        if (tid && tid != state->pid) return;
        break;
    }
    state->asked++;
}

static int send_request_sized(wsr_client_state_t *state, wsr_request_t *req, uint32_t size)
{
    if (!state || !req) return -1;
    if (size < 16 || size > WSR_MSG_MAX_PAYLOAD) return -1;
    wsr_note_request( state, req );
    req->client_pid = state->pid;
    if (!req->req_id) req->req_id = alloc_req_id();
    return (myos_msgq_send(state->srv_qid, WSR_MSG_REQUEST, req, size) < 0) ? -1 : 0;
}

static int send_request(wsr_client_state_t *state, wsr_request_t *req)
{
    return send_request_sized(state, req, (uint32_t)sizeof(*req));
}

static int send_request_no_reply(wsr_client_state_t *state, wsr_request_t *req)
{
    if (!state || !req) return -1;
    wsr_note_request( state, req );
    req->client_pid = state->pid;
    req->req_id = 0;
    return (myos_msgq_send(state->srv_qid, WSR_MSG_REQUEST,
                           req, (uint32_t)sizeof(*req)) < 0) ? -1 : 0;
}

static int send_request_sized_no_reply(wsr_client_state_t *state,
                                       wsr_request_t *req, uint32_t size)
{
    if (!state || !req) return -1;
    if (size < 16 || size > WSR_MSG_MAX_PAYLOAD) return -1;
    wsr_note_request( state, req );
    req->client_pid = state->pid;
    req->req_id = 0;
    return (myos_msgq_send(state->srv_qid, WSR_MSG_REQUEST, req, size) < 0) ? -1 : 0;
}

void win32srv_client_reset(void)
{
    wsr_client_state_t *state = current_client_state();
    if (!state) return;
    reset_client_state(state);
    state->used = 1;
    state->pid = current_client_id();
    state->srv_qid = -1;
    state->clt_qid = -1;
    state->clt_wait_handle = -1;
}

/* Deep-recursion diagnostics: a win32srv request issued while another request
 * on the same thread is still waiting for its reply nests the (large, ~3.7 KB)
 * wsr_reply_t stack frames.  Unbounded nesting (a callback dispatched during the
 * wait that issues yet another request) blows the stack and freezes the UI.
 * Log the recursing op + caller before that happens.
 *
 * The count belongs to the thread.  Until 2026-12-24 it was one number for the whole process, changed by every thread
 * without a lock: a lost "-1" now and then, and after an hour or two a busy program (Dropbox, with 116 threads) stood at
 * 40 for good.  From then on its requests were refused - clicks did nothing, its main thread turned round and round over a
 * timer it could not fetch - until another lost count set it free for a while. */
static void wsr_req_depth_dec( wsr_client_state_t **state ) { if (*state && (*state)->req_depth > 0) (*state)->req_depth--; }
/* Enter a synchronous win32srv request; returns 1 if the request must be
 * refused because the win32srv client has recursed too deep.  Each level keeps
 * a ~3.7 KB wsr_reply_t on the stack; unbounded reentrancy (a callback issuing
 * another request while one is still awaiting its reply) would overflow the
 * stack and freeze the UI.  Refusing past a sane depth unwinds the recursion. */
static int wsr_req_depth_enter( wsr_client_state_t *state, const wsr_request_t *req )
{
    extern int snprintf( char *, unsigned long long, const char *, ... );
    int wsr_req_depth;
    if (!state) return 1;
    wsr_req_depth = ++state->req_depth;
    if (wsr_req_depth >= 24 && wsr_req_depth < 240 && (wsr_req_depth & 7) == 0)
    {
        char _b[176];
        snprintf( _b, sizeof(_b),
                  "[WSR-DEPTH] depth=%d op=%u req_id=%u\n",
                  wsr_req_depth, (unsigned)req->op, req->req_id );
        myos_print( _b );
    }
    if (wsr_req_depth > 40)
    {
        static int wsr_brk_log;
        if (wsr_brk_log++ < 16)
        {
            char _b[160];
            snprintf( _b, sizeof(_b),
                      "[WSR-BREAK] runaway win32srv reentrancy broken depth=%d op=%u\n",
                      wsr_req_depth, (unsigned)req->op );
            myos_print( _b );
        }
        return 1;
    }
    return 0;
}

/* MYOS_WSR_TRACE=1 (environment or C:\MYOS\DEBUG.ENV): one [WSR-T] line per request (op, time to the
 * reply, its first two numbers: mostly the window and flags), the first 300 of a process (another number: so many) - how much of a
 * program start waits for WIN32SRV */
static int wsr_trace_on(void)
{
    static int on = -1;
    if (on < 0) {
        extern const char *myos_dbgenv(const char *key); const char *v = myos_dbgenv("MYOS_WSR_TRACE"); int n = 0;
        while (v && *v >= '0' && *v <= '9' && n < 100000) n = n * 10 + *v++ - '0';
        on = n == 1 ? 300 : n;
    }
    return on;
}
static void wsr_trace_note(uint32_t op, const uint32_t *arg, uint64_t t0, int rc)
{
    extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
    extern void myos_print(const char *s);
    static int n;
    char line[120];
    if (n++ >= wsr_trace_on()) return;
    _snprintf(line, sizeof(line), "[WSR-T] pid %d op %u %x %x %u us%s\n", ntdll_myos_current_process_id(), (unsigned)op, arg[0], arg[1],
              (unsigned)(myos_timer_get_monotonic_us() - t0), rc < 0 ? " FAILED" : "");
    myos_print(line);
}

static int request_reply(wsr_client_state_t *state, wsr_request_t *req, wsr_reply_t *reply)
{
    wsr_client_state_t *_dg __attribute__((cleanup(wsr_req_depth_dec))) = state; (void)_dg;
    uint64_t t0 = wsr_trace_on() ? myos_timer_get_monotonic_us() : 0;
    int rc;
    if (wsr_req_depth_enter( state, req )) return -1;
    if (send_request(state, req) < 0) return -1;
    rc = (recv_rpc_reply_timed(state, req->req_id, reply) == 1) ? 0 : -1;
    if (t0) wsr_trace_note(req->op, (const uint32_t *)&req->create_event, t0, rc);
    return rc;
}

static int request_reply_sized(wsr_client_state_t *state, wsr_request_t *req,
                               uint32_t size, wsr_reply_t *reply)
{
    wsr_client_state_t *_dg __attribute__((cleanup(wsr_req_depth_dec))) = state; (void)_dg;
    if (wsr_req_depth_enter( state, req )) return -1;
    if (send_request_sized(state, req, size) < 0) return -1;
    return (recv_rpc_reply_timed(state, req->req_id, reply) == 1) ? 0 : -1;
}

static int win32srv_client_init(void)
{
    wsr_client_state_t *state = current_client_state();
    int i;

    if (!state) return 0;
    if (state->srv_ready) return 1;
    drop_client_transport(state);

    char qname[32];
    build_client_qname(qname, sizeof(qname), state->pid);

    state->clt_qid = myos_msgq_create(qname);
    if (state->clt_qid < 0) {
        myos_wine_debug_print("[win32srv-client] could not create reply queue\n");
        drop_client_transport(state);
        return 0;
    }

    if ((myos_job_policy(0, 1) & MYOS_JOB_USER_HANDLES) && myos_job_start_ui_service() < 0) {
        drop_client_transport(state);
        return 0;
    }
    for (i = 0; i < 200; i++) {
        state->srv_qid = myos_msgq_open(WSR_SERVER_QNAME);
        if (state->srv_qid >= 0) break;
        myos_task_sleep(1);
    }
    if (state->srv_qid < 0) {
        drop_client_transport(state);
        return 0;
    }

    {
        wsr_request_t req = {0};
        wsr_reply_t rep = {0};
        req.op = WSR_OP_PING;
        req.req_id = alloc_req_id();

        if (send_request(state, &req) < 0) {
            drop_client_transport(state);
            return 0;
        }

        for (i = 0; i < 500; i++) {
            int rc = recv_matching_reply(state, req.req_id, 0, &rep);
            if (rc == 1) {
                state->srv_ready = 1;
                wsr_process_connected = 1;          /* some thread of this process talks to WIN32SRV */
                state->srv_init_done = 1;
                myos_wine_debug_print("[win32srv-client] connected\n");
                return 1;
            }
            if (rc < 0) break;
            /* wait on the reply queue (wakes when the PING reply arrives): a 10-ms sleep per check made
             * every Windows GUI process start 10 ms longer (2026-12-03) */
            {
                int h = ensure_reply_wait_handle(state);
                if (h > 0) myos_wait_single(h, 10);
                else myos_task_sleep(1);
            }
        }
    }

    myos_wine_debug_print("[win32srv-client] probe timed out — running without server\n");
    drop_client_transport(state);
    return 0;
}

int win32srv_client_ready(void)
{
    wsr_client_state_t *state = current_client_state();
    if (!state) return 0;
    if (!state->srv_ready) (void)win32srv_client_init();
    return state->srv_ready;
}

int win32srv_get_reply_wait_handle(void)
{
    wsr_client_state_t *state = current_client_state();
    if (!win32srv_client_ready()) return -1;
    return ensure_reply_wait_handle(state);
}

int win32srv_create_event(int manual_reset, int initial_state, uint32_t *out_handle)
{
    wsr_client_state_t *state = current_client_state();
    if (!win32srv_client_ready()) return -1;

    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    req.op = WSR_OP_CREATE_EVENT;
    req.create_event.manual_reset = (uint32_t)manual_reset;
    req.create_event.initial_state = (uint32_t)initial_state;
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_handle) *out_handle = rep.value;
    return 0;
}

static int handle_arg_op(uint32_t op, uint32_t handle)
{
    wsr_client_state_t *state = current_client_state();
    if (!win32srv_client_ready()) return -1;

    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    req.op = op;
    req.handle_arg.handle = handle;
    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_set_event(uint32_t h) { return handle_arg_op(WSR_OP_SET_EVENT, h); }
int win32srv_reset_event(uint32_t h) { return handle_arg_op(WSR_OP_RESET_EVENT, h); }
int win32srv_pulse_event(uint32_t h) { return handle_arg_op(WSR_OP_PULSE_EVENT, h); }
int win32srv_close_handle(uint32_t h) { return handle_arg_op(WSR_OP_CLOSE_HANDLE, h); }
int win32srv_addref_handle(uint32_t h) { return handle_arg_op(WSR_OP_ADDREF_HANDLE, h); }

int win32srv_process_register(uint32_t pid, uint32_t parent_pid,
                              uint32_t main_tid, uint32_t image_subsystem)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_PROCESS_REGISTER;
    req.process_register.pid = pid;
    req.process_register.parent_pid = parent_pid;
    req.process_register.main_tid = main_tid;
    req.process_register.image_subsystem = image_subsystem;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_process_init_done(uint32_t pid)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_PROCESS_INIT_DONE;
    req.process_arg.pid = pid;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_process_get_idle_event(uint32_t pid, HANDLE *out_handle)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_handle) *out_handle = NULL;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_PROCESS_GET_IDLE_EVENT;
    req.process_arg.pid = pid;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS || !rep.value) return -1;
    if (out_handle) *out_handle = wsr_handle_from_srv(rep.value);
    return 0;
}

int win32srv_process_exit(uint32_t pid)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    /* only a process that talked to WIN32SRV has anything there: win32srv_client_ready() would
     * connect a console program at its exit just to say goodbye (queues created, registered, a
     * request and its reply - several milliseconds of every process start + exit, 2026-12-02) */
    if (pid == (uint32_t)ntdll_myos_current_process_id() && !wsr_process_connected) return 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_PROCESS_EXIT;
    req.process_arg.pid = pid;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

static void clipboard_clear_result(wsr_clipboard_info_t *out_info,
                                   uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static void clipboard_store_result(const wsr_reply_t *rep,
                                   wsr_clipboard_info_t *out_info,
                                   uint32_t *out_status)
{
    if (out_info) *out_info = rep->clipboard;
    if (out_status) *out_status = rep->status;
}

static int clipboard_request(wsr_request_t *req, wsr_reply_t *rep,
                             wsr_clipboard_info_t *out_info,
                             uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();

    clipboard_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;
    if (request_reply(state, req, rep) < 0) return -1;
    clipboard_store_result(rep, out_info, out_status);
    return 0;
}

/* The clipboard.  Each function: 0 = the server has answered (*out_status, *out_info), -1 = no server. */
static int clipboard_simple(uint32_t op, uint32_t window, uint32_t flags, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    req.op = op;
    req.clipboard.window = window;
    req.clipboard.flags = flags;
    return clipboard_request(&req, &rep, out_info, out_status);
}

int win32srv_clipboard_open(uint32_t window, uint32_t lcid, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    req.op = WSR_OP_CLIPBOARD_OPEN;
    req.clipboard.window = window;
    req.clipboard.lcid = lcid;
    return clipboard_request(&req, &rep, out_info, out_status);
}

int win32srv_clipboard_close(wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    return clipboard_simple(WSR_OP_CLIPBOARD_CLOSE, 0, 0, out_info, out_status);
}

/* ask: only whether it would work, and who has to be told before (owner) */
int win32srv_clipboard_empty(int ask, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    return clipboard_simple(WSR_OP_CLIPBOARD_EMPTY, 0, ask ? WSR_CLIPBOARD_MAY_I : 0, out_info, out_status);
}

static int clipboard_send(uint32_t format, uint32_t lcid, const void *data, uint32_t size, uint32_t offset, uint32_t chunk_size, int direct,
                          wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    uint32_t req_size = WSR_CLIPBOARD_DATA_REQUEST_HEADER_SIZE + chunk_size;
    wsr_clipboard_data_request_t *req = (wsr_clipboard_data_request_t *)wsr_req_alloc(req_size);
    wsr_reply_t rep = {0};
    int rc;

    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = WSR_OP_CLIPBOARD_SET_DATA;
    req->format = format;
    req->lcid = lcid;
    req->total_size = size;
    req->offset = offset;
    req->chunk_size = chunk_size;
    req->flags = direct ? WSR_CLIPBOARD_SET_DIRECT : 0;
    req->address = direct ? (uint64_t)(uintptr_t)data : 0;
    if (chunk_size)
        memcpy(req->data, (const uint8_t *)data + offset, chunk_size);
    rc = request_reply_sized(current_client_state(), (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    clipboard_store_result(&rep, out_info, out_status);
    return 0;
}

/* data NULL: a promise */
int win32srv_clipboard_set_data(uint32_t format, uint32_t lcid, const void *data, uint32_t size,
                                wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    uint32_t offset = 0, status = WSR_STATUS_FAILED;

    clipboard_clear_result(out_info, out_status);
    if (!data) size = 0;
    if (!win32srv_client_ready()) return -1;
    if (size > WSR_CLIPBOARD_MAX_SET_CHUNK) {           /* the server fetches a big one itself */
        if (clipboard_send(format, lcid, data, size, 0, 0, 1, out_info, &status) < 0) return -1;
        if (status != WSR_STATUS_PENDING) {
            if (out_status) *out_status = status;
            return 0;
        }
    }
    do {
        uint32_t chunk_size = size - offset;
        if (chunk_size > WSR_CLIPBOARD_MAX_SET_CHUNK)
            chunk_size = WSR_CLIPBOARD_MAX_SET_CHUNK;
        if (clipboard_send(format, lcid, data, size, offset, chunk_size, 0, out_info, &status) < 0) return -1;
        offset += chunk_size;
    } while (status == WSR_STATUS_SUCCESS && offset < size);
    if (out_status) *out_status = status;
    return 0;
}

/* flags: WSR_CLIPBOARD_GET_*; known: the number of what the caller has already.  out_info: total = its size (0: there is no data yet, .from tells what it
 * can be made of), data_size = what has been copied into buffer. */
int win32srv_clipboard_get_data(uint32_t format, uint32_t flags, uint32_t known, void *buffer, uint32_t capacity,
                                wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    wsr_clipboard_info_t info;
    uint32_t got, total;

    if (!buffer) capacity = 0;
    req.op = WSR_OP_CLIPBOARD_GET_DATA;
    req.clipboard.format = format;
    req.clipboard.flags = flags;
    req.clipboard.seqno = known;
    req.clipboard.capacity = capacity;
    req.clipboard.address = (uint64_t)(uintptr_t)buffer;
    if (clipboard_request(&req, &rep, &info, out_status) < 0) {
        clipboard_clear_result(out_info, out_status);
        return -1;
    }
    total = info.total;
    got = info.data_size;
    if (rep.status != WSR_STATUS_SUCCESS || !got || info.copied == total) {     /* nothing to copy, or done by the server */
        if (rep.status != WSR_STATUS_SUCCESS) info.data_size = 0;
        if (out_info) *out_info = info;
        return 0;
    }
    if (got > WSR_CLIPBOARD_REPLY_DATA_SIZE || got > total || total > capacity) {
        if (out_status) *out_status = WSR_STATUS_FAILED;
        return 0;
    }
    memcpy(buffer, rep.clipboard_data, got);
    /* longer than an answer, and the server could not write it into this program: in pieces */
    while (got < total) {
        memset(&rep, 0, sizeof(rep));
        req.clipboard.offset = got;
        if (request_reply(current_client_state(), &req, &rep) < 0) return -1;
        if (rep.status != WSR_STATUS_SUCCESS || !rep.clipboard.data_size || rep.clipboard.data_size > WSR_CLIPBOARD_REPLY_DATA_SIZE ||
            rep.clipboard.total != total || rep.clipboard.data_size > total - got) {
            if (out_status) *out_status = rep.status != WSR_STATUS_SUCCESS ? rep.status : WSR_STATUS_FAILED;
            return 0;
        }
        memcpy((uint8_t *)buffer + got, rep.clipboard_data, rep.clipboard.data_size);
        got += rep.clipboard.data_size;
    }
    info.data_size = info.copied = got;
    if (out_info) *out_info = info;
    return 0;
}

/* format 0: the list (out_info: count = how many there are, copied = how many of them are in formats), else count = 1 when it is there */
int win32srv_clipboard_get_formats(uint32_t format, uint32_t *formats, uint32_t capacity, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copied;

    req.op = WSR_OP_CLIPBOARD_GET_FORMATS;
    req.clipboard.format = format;
    if (clipboard_request(&req, &rep, out_info, out_status) < 0) return -1;
    copied = rep.clipboard.copied;
    if (!formats || copied > capacity)
        copied = formats ? capacity : 0;
    if (copied)
        memcpy(formats, rep.clipboard_data, copied * sizeof(uint32_t));
    if (out_info) {
        out_info->copied = copied;
        out_info->data_size = copied * sizeof(uint32_t);
    }
    return 0;
}

int win32srv_clipboard_enum_formats(uint32_t previous, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    req.op = WSR_OP_CLIPBOARD_ENUM_FORMATS;
    req.clipboard.format = previous;
    return clipboard_request(&req, &rep, out_info, out_status);
}

int win32srv_clipboard_release(uint32_t owner, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    req.op = WSR_OP_CLIPBOARD_RELEASE;
    req.clipboard.owner = owner;
    return clipboard_request(&req, &rep, out_info, out_status);
}

int win32srv_clipboard_get_info(wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    return clipboard_simple(WSR_OP_CLIPBOARD_GET_INFO, 0, 0, out_info, out_status);
}

int win32srv_clipboard_set_viewer(uint32_t viewer, uint32_t previous, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    req.op = WSR_OP_CLIPBOARD_SET_VIEWER;
    req.clipboard.viewer = viewer;
    req.clipboard.previous = previous;
    return clipboard_request(&req, &rep, out_info, out_status);
}

int win32srv_clipboard_add_listener(uint32_t window, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    return clipboard_simple(WSR_OP_CLIPBOARD_ADD_LISTENER, window, 0, out_info, out_status);
}

int win32srv_clipboard_remove_listener(uint32_t window, wsr_clipboard_info_t *out_info, uint32_t *out_status)
{
    return clipboard_simple(WSR_OP_CLIPBOARD_REMOVE_LISTENER, window, 0, out_info, out_status);
}

static void hotkey_clear_result(wsr_hotkey_info_t *out_info,
                                uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int hotkey_request(wsr_request_t *req, wsr_hotkey_info_t *out_info,
                          uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_reply_t rep = {0};

    hotkey_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;
    if (request_reply(state, req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.hotkey;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_hotkey_register(uint32_t window, uint32_t id,
                             uint32_t flags, uint32_t vkey,
                             wsr_hotkey_info_t *out_info,
                             uint32_t *out_status)
{
    wsr_request_t req = {0};

    req.op = WSR_OP_HOTKEY_REGISTER;
    req.hotkey.window = window;
    req.hotkey.id = id;
    req.hotkey.flags = flags;
    req.hotkey.vkey = vkey;
    return hotkey_request(&req, out_info, out_status);
}

/* the registered hotkey for a key with these modifiers; 0 and *out_status == success when there is one
 * (out_info->replaced = the thread that registered it) */
int win32srv_hotkey_find(uint32_t mods, uint32_t vkey, wsr_hotkey_info_t *out_info, uint32_t *out_status)
{
    wsr_request_t req = {0};

    req.op = WSR_OP_HOTKEY_FIND;
    req.hotkey.flags = mods;
    req.hotkey.vkey = vkey;
    return hotkey_request(&req, out_info, out_status);
}

int win32srv_hotkey_unregister(uint32_t window, uint32_t id,
                               wsr_hotkey_info_t *out_info,
                               uint32_t *out_status)
{
    wsr_request_t req = {0};

    req.op = WSR_OP_HOTKEY_UNREGISTER;
    req.hotkey.window = window;
    req.hotkey.id = id;
    return hotkey_request(&req, out_info, out_status);
}

static void rawinput_clear_result(wsr_rawinput_info_t *out_info,
                                  uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

int win32srv_rawinput_get_buffer_data(uint32_t header_size,
                                      uint32_t read_data,
                                      void *buffer,
                                      uint32_t capacity,
                                      wsr_rawinput_info_t *out_info,
                                      uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_rawinput_info_t total_info = {0};
    uint8_t *out = (uint8_t *)buffer;
    uint32_t total_copied = 0;
    uint32_t total_count = 0;
    uint32_t status = WSR_STATUS_SUCCESS;
    uint32_t first_next_size = 0;
    uint32_t rawinput_offset = 0;
    uint32_t rawinput_record_size = 0;
    uint32_t saw_reply = 0;

    rawinput_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    for (;;)
    {
        wsr_request_t req = {0};
        wsr_reply_t rep = {0};
        uint32_t copy_size;
        uint32_t page_capacity = capacity - total_copied;

        req.op = WSR_OP_RAWINPUT_GET_BUFFER;
        req.rawinput.header_size = header_size;
        req.rawinput.read_data = read_data ? 1u : 0u;
        req.rawinput.count = page_capacity;
        req.rawinput.offset = rawinput_offset;
        if (request_reply(state, &req, &rep) < 0) return -1;
        saw_reply = 1;
        status = rep.status;
        if (!total_info.device_count)
            total_info.device_count = rep.rawinput.device_count;
        total_info.time = rep.rawinput.time;

        if (!read_data || status != WSR_STATUS_SUCCESS)
        {
            total_info = rep.rawinput;
            break;
        }

        copy_size = rep.rawinput.copied;
        if (copy_size > WSR_REPLY_DATA_SIZE)
            copy_size = WSR_REPLY_DATA_SIZE;
        if (copy_size > page_capacity)
            copy_size = page_capacity;
        if (out && copy_size)
            memcpy(out + total_copied, rep.clipboard_data, copy_size);
        total_copied += copy_size;
        total_count += rep.rawinput.count;
        first_next_size = rep.rawinput.next_size;

        if (rawinput_offset ||
            (rep.rawinput.next_size > WSR_REPLY_DATA_SIZE &&
             !rep.rawinput.count && copy_size))
        {
            if (!rawinput_record_size)
                rawinput_record_size = rep.rawinput.next_size;
            rawinput_offset += copy_size;
            if (rawinput_offset < rawinput_record_size)
            {
                if (!copy_size || rawinput_offset >= capacity)
                    break;
                continue;
            }
            rawinput_offset = 0;
            rawinput_record_size = 0;
        }

        if (!rep.rawinput.count || !rep.rawinput.next_size)
            break;
        if (rep.rawinput.next_size > capacity - total_copied)
            break;
        if (!copy_size)
            break;
    }

    if (read_data && saw_reply && status == WSR_STATUS_SUCCESS)
    {
        total_info.count = total_count;
        total_info.copied = total_copied;
        total_info.next_size = first_next_size;
        if (first_next_size <= capacity - total_copied)
            total_info.next_size = 0;
    }
    if (out_info) *out_info = total_info;
    if (out_status) *out_status = status;
    return 0;
}

int win32srv_rawinput_get_buffer(uint32_t header_size, uint32_t read_data,
                                 wsr_rawinput_info_t *out_info,
                                 uint32_t *out_status)
{
    return win32srv_rawinput_get_buffer_data(header_size, read_data,
                                            NULL, 0, out_info, out_status);
}

int win32srv_rawinput_update_devices(const wsr_rawinput_device_t *devices,
                                     uint32_t count,
                                     wsr_rawinput_info_t *out_info,
                                     uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_rawinput_devices_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    rawinput_clear_result(out_info, out_status);
    if (count > WSR_RAWINPUT_MAX_DEVICES || (count && !devices)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_RAWINPUT_DEVICES_REQUEST_HEADER_SIZE +
               count * (uint32_t)sizeof(wsr_rawinput_device_t);
    req = (wsr_rawinput_devices_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }

    req->op = WSR_OP_RAWINPUT_UPDATE_DEVICES;
    req->count = count;
    if (count)
        memcpy(req->devices, devices, count * sizeof(*devices));
    rc = request_reply_sized(state, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_info) *out_info = rep.rawinput;
    if (out_status) *out_status = rep.status;
    return 0;
}

static void hook_clear_result(wsr_hook_info_t *out_info,
                              uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static void hook_store_result(const wsr_reply_t *rep, void *module,
                              uint32_t module_capacity,
                              wsr_hook_info_t *out_info,
                              uint32_t *out_status)
{
    uint32_t copy_size = rep->hook.module_size;

    if (copy_size > WSR_HOOK_REPLY_DATA_SIZE)
        copy_size = WSR_HOOK_REPLY_DATA_SIZE;
    if (copy_size > module_capacity)
        copy_size = module_capacity;
    if (module && copy_size)
        memcpy(module, rep->clipboard_data, copy_size);
    if (out_info) {
        *out_info = rep->hook;
        out_info->module_size = copy_size;
    }
    if (out_status) *out_status = rep->status;
}

int win32srv_hook_set(uint32_t handle, int32_t id, uint32_t pid,
                      uint32_t tid, int32_t event_min, int32_t event_max,
                      uint64_t proc, uint32_t flags, uint32_t unicode,
                      uint32_t owner_tid,
                      const void *module, uint32_t module_size,
                      wsr_hook_info_t *out_info, uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_hook_set_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    hook_clear_result(out_info, out_status);
    if (!handle || module_size > WSR_HOOK_MAX_MODULE_BYTES ||
        (module_size && !module)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_HOOK_SET_REQUEST_HEADER_SIZE + module_size;
    req = (wsr_hook_set_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }

    req->op = WSR_OP_HOOK_SET;
    req->handle = handle;
    req->id = id;
    req->pid = pid;
    req->tid = tid;
    req->event_min = event_min;
    req->event_max = event_max;
    req->proc = proc;
    req->flags = flags;
    req->unicode = unicode;
    req->module_size = module_size;
    req->owner_tid = owner_tid;
    if (module_size)
        memcpy(req->data, module, module_size);

    rc = request_reply_sized(state, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    hook_store_result(&rep, 0, 0, out_info, out_status);
    return 0;
}

int win32srv_hook_remove(uint32_t handle, int32_t id, uint64_t proc,
                         wsr_hook_info_t *out_info,
                         uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    hook_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_HOOK_REMOVE;
    req.hook.handle = handle;
    req.hook.id = id;
    req.hook.proc = proc;
    if (request_reply(state, &req, &rep) < 0) return -1;
    hook_store_result(&rep, 0, 0, out_info, out_status);
    return 0;
}

int win32srv_hook_start_chain(int32_t id, int32_t event, uint32_t window,
                              int32_t object_id, int32_t child_id,
                              void *module, uint32_t module_capacity,
                              wsr_hook_info_t *out_info,
                              uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    hook_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_HOOK_START_CHAIN;
    req.hook.id = id;
    req.hook.pid = current_owner_pid();   /* process-level hook filter (target pid, SKIPOWNPROCESS) */
    req.hook.tid = 0;                     /* thread-level filter is done in the win32u shim (cache is per process) */
    req.hook.event = event;
    req.hook.window = window;
    req.hook.object_id = object_id;
    req.hook.child_id = child_id;
    req.hook.module_capacity = module_capacity;
    if (request_reply(state, &req, &rep) < 0) return -1;
    hook_store_result(&rep, module, module_capacity, out_info, out_status);
    return 0;
}

int win32srv_hook_get_info(uint32_t handle, uint32_t get_next,
                           int32_t event, uint32_t window,
                           int32_t object_id, int32_t child_id,
                           void *module, uint32_t module_capacity,
                           wsr_hook_info_t *out_info,
                           uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    hook_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_HOOK_GET_INFO;
    req.hook.handle = handle;
    req.hook.pid = get_next ? current_owner_pid() : 0;
    req.hook.tid = 0;
    req.hook.get_next = get_next ? 1u : 0u;
    req.hook.event = event;
    req.hook.window = window;
    req.hook.object_id = object_id;
    req.hook.child_id = child_id;
    req.hook.module_capacity = module_capacity;
    if (request_reply(state, &req, &rep) < 0) return -1;
    hook_store_result(&rep, module, module_capacity, out_info, out_status);
    return 0;
}

int win32srv_hook_finish_chain(int32_t id, uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_HOOK_FINISH_CHAIN;
    req.hook.id = id;
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_keyboard_repeat(int32_t enable, int32_t delay, int32_t period,
                             wsr_keyboard_repeat_info_t *out_info,
                             uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_KEYBOARD_REPEAT;
    req.keyboard_repeat.enable = enable;
    req.keyboard_repeat.delay = delay;
    req.keyboard_repeat.period = period;
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.keyboard_repeat;
    if (out_status) *out_status = rep.status;
    return 0;
}

static void cursor_clear_result(wsr_cursor_info_t *out_info,
                                uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

int win32srv_cursor_record(int32_t x, int32_t y, uint32_t time,
                           uint64_t info, wsr_cursor_info_t *out_info,
                           uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    cursor_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_CURSOR_RECORD;
    req.cursor.x = x;
    req.cursor.y = y;
    req.cursor.time = time;
    req.cursor.info = info;
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.cursor;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_cursor_set(uint32_t flags, uint32_t handle, int32_t show_count,
                        int32_t x, int32_t y,
                        const wsr_rect_t *clip,
                        wsr_cursor_info_t *out_info,
                        uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    cursor_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_CURSOR_SET;
    req.cursor.flags = flags;
    req.cursor.handle = handle;
    req.cursor.show_count = show_count;
    req.cursor.x = x;
    req.cursor.y = y;
    if (clip)
    {
        req.cursor.clip_left = clip->left;
        req.cursor.clip_top = clip->top;
        req.cursor.clip_right = clip->right;
        req.cursor.clip_bottom = clip->bottom;
    }
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.cursor;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_cursor_get_history(wsr_cursor_pos_t *history,
                                uint32_t capacity_bytes,
                                wsr_cursor_info_t *out_info,
                                uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    cursor_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_CURSOR_GET_HISTORY;
    req.cursor.capacity = capacity_bytes;
    if (request_reply(state, &req, &rep) < 0) return -1;

    copy_size = rep.cursor.copied * (uint32_t)sizeof(wsr_cursor_pos_t);
    if (copy_size > WSR_CURSOR_HISTORY_REPLY_SIZE)
        copy_size = WSR_CURSOR_HISTORY_REPLY_SIZE;
    if (copy_size > capacity_bytes)
        copy_size = capacity_bytes;
    if (history && copy_size)
        memcpy(history, rep.clipboard_data, copy_size);
    if (out_info) {
        *out_info = rep.cursor;
        out_info->copied = copy_size / (uint32_t)sizeof(wsr_cursor_pos_t);
    }
    if (out_status) *out_status = rep.status;
    return 0;
}

static void key_state_clear_result(wsr_key_state_info_t *out_info,
                                   uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static void key_state_store_result(const wsr_reply_t *rep, uint8_t *state,
                                   uint32_t state_capacity,
                                   wsr_key_state_info_t *out_info,
                                   uint32_t *out_status)
{
    uint32_t copy_size = rep->key_state.copied;

    if (copy_size > WSR_KEY_STATE_BYTES)
        copy_size = WSR_KEY_STATE_BYTES;
    if (copy_size > state_capacity)
        copy_size = state_capacity;
    if (state && copy_size)
        memcpy(state, rep->clipboard_data, copy_size);
    if (out_info) {
        *out_info = rep->key_state;
        out_info->copied = copy_size;
    }
    if (out_status) *out_status = rep->status;
}

int win32srv_key_state_get(uint32_t async, int32_t key,
                           uint32_t input_lock, uint8_t *state,
                           uint32_t state_capacity,
                           wsr_key_state_info_t *out_info,
                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    key_state_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_KEY_STATE_GET;
    req.key_state.async = async ? 1u : 0u;
    req.key_state.key = key;
    req.key_state.input_lock = input_lock ? 1u : 0u;
    if (request_reply(client, &req, &rep) < 0) return -1;
    key_state_store_result(&rep, state, state_capacity, out_info, out_status);
    return 0;
}

int win32srv_key_state_set(uint32_t async, uint32_t input_lock,
                           const uint8_t *state, uint32_t state_size,
                           wsr_key_state_info_t *out_info,
                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_key_state_set_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    key_state_clear_result(out_info, out_status);
    if (!state || state_size < WSR_KEY_STATE_BYTES ||
        state_size > WSR_KEY_STATE_MAX_SET_BYTES) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_KEY_STATE_SET_REQUEST_HEADER_SIZE + state_size;
    req = (wsr_key_state_set_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }

    req->op = WSR_OP_KEY_STATE_SET;
    req->async = async ? 1u : 0u;
    req->input_lock = input_lock ? 1u : 0u;
    req->data_size = state_size;
    memcpy(req->data, state, state_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    key_state_store_result(&rep, 0, 0, out_info, out_status);
    return 0;
}

int win32srv_key_state_apply_message(uint32_t target, uint32_t input_lock,
                                     uint32_t msg, uint64_t wparam,
                                     uint8_t *state, uint32_t state_capacity,
                                     wsr_key_state_info_t *out_info,
                                     uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    key_state_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_KEY_STATE_APPLY_MESSAGE;
    req.key_state.target = target;
    req.key_state.input_lock = input_lock ? 1u : 0u;
    req.key_state.msg = msg;
    req.key_state.wparam = wparam;
    if (request_reply(client, &req, &rep) < 0) return -1;
    key_state_store_result(&rep, state, state_capacity, out_info, out_status);
    return 0;
}

static void user_atom_clear_result(wsr_user_atom_info_t *out_info,
                                   uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

int win32srv_user_atom_add(const void *name, uint32_t name_size,
                           wsr_user_atom_info_t *out_info,
                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_user_atom_add_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    user_atom_clear_result(out_info, out_status);
    if (!name || !name_size || name_size > WSR_USER_ATOM_MAX_NAME_BYTES) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_USER_ATOM_ADD_REQUEST_HEADER_SIZE + name_size;
    req = (wsr_user_atom_add_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = WSR_OP_USER_ATOM_ADD;
    req->name_size = name_size;
    memcpy(req->name, name, name_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_info) *out_info = rep.user_atom;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_user_atom_get_name(uint32_t atom, void *name,
                                uint32_t name_capacity,
                                wsr_user_atom_info_t *out_info,
                                uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    user_atom_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_USER_ATOM_GET_NAME;
    req.user_atom.atom = atom;
    req.user_atom.capacity = name_capacity;
    if (request_reply(client, &req, &rep) < 0) return -1;

    copy_size = rep.user_atom.copied;
    if (copy_size > WSR_REPLY_DATA_SIZE)
        copy_size = WSR_REPLY_DATA_SIZE;
    if (copy_size > name_capacity)
        copy_size = name_capacity;
    if (name && copy_size)
        memcpy(name, rep.clipboard_data, copy_size);
    if (out_info) {
        *out_info = rep.user_atom;
        out_info->copied = copy_size;
    }
    if (out_status) *out_status = rep.status;
    return 0;
}

static void class_clear_result(wsr_class_info_t *out_info,
                               uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

int win32srv_class_create(uint32_t local, uint32_t atom, uint32_t style,
                          uint64_t instance, uint64_t client_ptr,
                          uint64_t hbr_background, uint64_t hcursor,
                          uint64_t hicon, uint64_t hicon_sm,
                          int32_t cls_extra, int32_t win_extra,
                          uint32_t name_offset, const void *name,
                          uint32_t name_size,
                          wsr_class_info_t *out_info,
                          uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_class_create_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    class_clear_result(out_info, out_status);
    if (name_size > WSR_CLASS_MAX_NAME_BYTES || (name_size & 1u) ||
        (!name && name_size)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_CLASS_CREATE_REQUEST_HEADER_SIZE + name_size;
    req = (wsr_class_create_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = WSR_OP_CLASS_CREATE;
    req->local = local;
    req->atom = atom;
    req->style = style;
    req->instance = instance;
    req->client_ptr = client_ptr;
    req->hbr_background = hbr_background;
    req->hcursor = hcursor;
    req->hicon = hicon;
    req->hicon_sm = hicon_sm;
    req->cls_extra = cls_extra;
    req->win_extra = win_extra;
    req->name_offset = name_offset;
    req->name_size = name_size;
    if (name_size)
        memcpy(req->name, name, name_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_info) *out_info = rep.class_info;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_class_destroy(uint32_t atom, uint64_t instance,
                           const void *name, uint32_t name_size,
                           wsr_class_info_t *out_info,
                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_class_destroy_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    class_clear_result(out_info, out_status);
    if (name_size > WSR_CLASS_MAX_NAME_BYTES || (name_size & 1u) ||
        (!name && name_size)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_CLASS_DESTROY_REQUEST_HEADER_SIZE + name_size;
    req = (wsr_class_destroy_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = WSR_OP_CLASS_DESTROY;
    req->atom = atom;
    req->instance = instance;
    req->name_size = name_size;
    if (name_size)
        memcpy(req->name, name, name_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_info) *out_info = rep.class_info;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_class_query(uint32_t atom, uint64_t instance,
                         const void *name, uint32_t name_size,
                         void *out_name, uint32_t name_capacity,
                         wsr_class_info_t *out_info,
                         uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_class_query_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    uint32_t copy_count;
    int rc;

    class_clear_result(out_info, out_status);
    if (name_size > WSR_CLASS_QUERY_MAX_NAME_BYTES || (name_size & 1u) ||
        (!name && name_size) || (name_capacity && !out_name)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_CLASS_QUERY_REQUEST_HEADER_SIZE + name_size;
    req = (wsr_class_query_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = WSR_OP_CLASS_QUERY;
    req->atom = atom;
    req->instance = instance;
    req->name_size = name_size;
    req->name_capacity = name_capacity;
    if (name_size)
        memcpy(req->name, name, name_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_info) *out_info = rep.class_info;
    if (out_status) *out_status = rep.status;
    copy_count = rep.class_info.name_copied;
    if (copy_count > name_capacity) copy_count = name_capacity;
    if (copy_count > WSR_REPLY_DATA_SIZE) copy_count = WSR_REPLY_DATA_SIZE;
    if (out_name && copy_count)
        memcpy(out_name, rep.clipboard_data, copy_count);
    return 0;
}

static int win32srv_class_info_request(uint32_t op, uint32_t window,
                                       int32_t offset, uint32_t size,
                                       uint64_t new_value,
                                       uint64_t *value_out,
                                       uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req;
    wsr_reply_t rep = {0};

    if (value_out) *value_out = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!window || !(size == 1 || size == 2 || size == 4 || size == 8)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    memset(&req, 0, sizeof(req));
    req.op = op;
    req.class_info.window = window;
    req.class_info.offset = offset;
    req.class_info.size = size;
    req.class_info.new_info = new_value;
    if (request_reply(client, &req, &rep) < 0)
        return -1;
    if (value_out) *value_out = rep.class_info.info_value;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_class_info_get(uint32_t window, int32_t offset,
                            uint32_t size, uint64_t *value_out,
                            uint32_t *out_status)
{
    return win32srv_class_info_request(WSR_OP_CLASS_INFO_GET, window,
                                       offset, size, 0, value_out,
                                       out_status);
}

int win32srv_class_info_set(uint32_t window, int32_t offset,
                            uint32_t size, uint64_t new_value,
                            uint64_t *old_value_out,
                            uint32_t *out_status)
{
    return win32srv_class_info_request(WSR_OP_CLASS_INFO_SET, window,
                                       offset, size, new_value,
                                       old_value_out, out_status);
}

static void window_property_clear_result(wsr_window_property_info_t *out_info,
                                         uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_property_request(uint32_t op, uint32_t window,
                                            uint32_t atom, uint64_t data,
                                            const void *name,
                                            uint32_t name_size,
                                            uint32_t capacity,
                                            wsr_property_data_t *props,
                                            uint32_t prop_capacity,
                                            wsr_window_property_info_t *out_info,
                                            uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_window_property_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    uint32_t copy_count;
    uint32_t max_reply_props;
    int rc;

    window_property_clear_result(out_info, out_status);
    if (name_size > WSR_WINDOW_PROPERTY_MAX_NAME_BYTES || (name_size & 1u) ||
        (!name && name_size)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_WINDOW_PROPERTY_REQUEST_HEADER_SIZE + name_size;
    req = (wsr_window_property_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = op;
    req->window = window;
    req->atom = atom;
    req->name_size = name_size;
    req->capacity = capacity;
    req->data = data;
    if (name_size)
        memcpy(req->name, name, name_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;

    if (props && prop_capacity) {
        max_reply_props = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_property_data_t);
        copy_count = rep.window_property.copied;
        if (copy_count > max_reply_props)
            copy_count = max_reply_props;
        if (copy_count > prop_capacity)
            copy_count = prop_capacity;
        if (copy_count)
            memcpy(props, rep.clipboard_data,
                   copy_count * sizeof(wsr_property_data_t));
        rep.window_property.copied = copy_count;
    }
    else {
        rep.window_property.copied = 0;
    }
    if (out_info) *out_info = rep.window_property;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_property_set(uint32_t window, uint32_t atom,
                                 uint64_t data, const void *name,
                                 uint32_t name_size,
                                 wsr_window_property_info_t *out_info,
                                 uint32_t *out_status)
{
    return win32srv_window_property_request(WSR_OP_WINDOW_PROP_SET, window,
                                            atom, data, name, name_size, 0,
                                            NULL, 0, out_info, out_status);
}

int win32srv_window_property_get(uint32_t window, uint32_t atom,
                                 const void *name, uint32_t name_size,
                                 wsr_window_property_info_t *out_info,
                                 uint32_t *out_status)
{
    return win32srv_window_property_request(WSR_OP_WINDOW_PROP_GET, window,
                                            atom, 0, name, name_size, 0,
                                            NULL, 0, out_info, out_status);
}

int win32srv_window_property_remove(uint32_t window, uint32_t atom,
                                    const void *name, uint32_t name_size,
                                    wsr_window_property_info_t *out_info,
                                    uint32_t *out_status)
{
    return win32srv_window_property_request(WSR_OP_WINDOW_PROP_REMOVE, window,
                                            atom, 0, name, name_size, 0,
                                            NULL, 0, out_info, out_status);
}

int win32srv_window_property_list(uint32_t window,
                                  wsr_property_data_t *props,
                                  uint32_t prop_capacity,
                                  wsr_window_property_info_t *out_info,
                                  uint32_t *out_status)
{
    return win32srv_window_property_request(WSR_OP_WINDOW_PROP_LIST, window,
                                            0, 0, NULL, 0, prop_capacity,
                                            props, prop_capacity, out_info,
                                            out_status);
}

int win32srv_window_property_clear(uint32_t window,
                                   wsr_window_property_info_t *out_info,
                                   uint32_t *out_status)
{
    return win32srv_window_property_request(WSR_OP_WINDOW_PROP_CLEAR, window,
                                            0, 0, NULL, 0, 0,
                                            NULL, 0, out_info, out_status);
}

static void window_text_clear_result(wsr_window_text_info_t *out_info,
                                     uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_text_request(uint32_t op, uint32_t window,
                                        const void *text, uint32_t text_size,
                                        uint32_t capacity, void *out_text,
                                        wsr_window_text_info_t *out_info,
                                        uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_window_text_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    uint32_t copy_size;
    int rc;

    window_text_clear_result(out_info, out_status);
    if (text_size > WSR_WINDOW_TEXT_MAX_BYTES || (text_size & 1u) ||
        (!text && text_size)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_WINDOW_TEXT_REQUEST_HEADER_SIZE + text_size;
    req = (wsr_window_text_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = op;
    req->window = window;
    req->capacity = capacity;
    req->text_size = text_size;
    if (text_size)
        memcpy(req->text, text, text_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;

    copy_size = rep.window_text.copied;
    if (copy_size > WSR_REPLY_DATA_SIZE)
        copy_size = WSR_REPLY_DATA_SIZE;
    if (copy_size > capacity)
        copy_size = capacity;
    if (out_text && copy_size)
        memcpy(out_text, rep.clipboard_data, copy_size);
    rep.window_text.copied = copy_size;
    if (out_info) *out_info = rep.window_text;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_text_set(uint32_t window, const void *text,
                             uint32_t text_size,
                             wsr_window_text_info_t *out_info,
                             uint32_t *out_status)
{
    return win32srv_window_text_request(WSR_OP_WINDOW_TEXT_SET, window,
                                        text, text_size, 0, NULL,
                                        out_info, out_status);
}

int win32srv_window_text_get(uint32_t window, void *text,
                             uint32_t text_capacity,
                             wsr_window_text_info_t *out_info,
                             uint32_t *out_status)
{
    return win32srv_window_text_request(WSR_OP_WINDOW_TEXT_GET, window,
                                        NULL, 0, text_capacity, text,
                                        out_info, out_status);
}

int win32srv_window_text_clear(uint32_t window,
                               wsr_window_text_info_t *out_info,
                               uint32_t *out_status)
{
    return win32srv_window_text_request(WSR_OP_WINDOW_TEXT_CLEAR, window,
                                        NULL, 0, 0, NULL,
                                        out_info, out_status);
}

static void window_layered_clear_result(wsr_window_layered_info_t *out_info,
                                        uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_layered_request(uint32_t op, uint32_t window,
                                           uint32_t color_key,
                                           uint32_t alpha,
                                           uint32_t flags,
                                           wsr_window_layered_info_t *out_info,
                                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_layered_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_layered.window = window;
    req.window_layered.color_key = color_key;
    req.window_layered.alpha = alpha;
    req.window_layered.flags = flags;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_layered;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_layered_set(uint32_t window, uint32_t color_key,
                                uint32_t alpha, uint32_t flags,
                                wsr_window_layered_info_t *out_info,
                                uint32_t *out_status)
{
    return win32srv_window_layered_request(WSR_OP_WINDOW_LAYERED_SET, window,
                                           color_key, alpha, flags,
                                           out_info, out_status);
}

int win32srv_window_layered_get(uint32_t window,
                                wsr_window_layered_info_t *out_info,
                                uint32_t *out_status)
{
    return win32srv_window_layered_request(WSR_OP_WINDOW_LAYERED_GET, window,
                                           0, 0, 0, out_info, out_status);
}

int win32srv_window_layered_clear(uint32_t window,
                                  wsr_window_layered_info_t *out_info,
                                  uint32_t *out_status)
{
    return win32srv_window_layered_request(WSR_OP_WINDOW_LAYERED_CLEAR, window,
                                           0, 0, 0, out_info, out_status);
}

static void window_region_clear_result(wsr_window_region_info_t *out_info,
                                       uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_region_request(uint32_t op, uint32_t window,
                                          const wsr_rect_t *rects,
                                          uint32_t rect_count, uint32_t start,
                                          uint32_t rect_capacity,
                                          wsr_rect_t *out_rects,
                                          wsr_window_region_info_t *out_info,
                                          uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_window_region_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    uint32_t copy_count;
    uint32_t max_reply_rects;
    int rc;

    window_region_clear_result(out_info, out_status);
    if (rect_count > WSR_WINDOW_REGION_MAX_RECTS ||
        (!rects && rect_count)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_WINDOW_REGION_REQUEST_HEADER_SIZE +
               rect_count * (uint32_t)sizeof(wsr_rect_t);
    req = (wsr_window_region_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = op;
    req->window = window;
    req->capacity = rect_capacity;
    req->rect_count = rect_count;
    req->start = start;
    if (rect_count)
        memcpy(req->rects, rects, rect_count * sizeof(wsr_rect_t));
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;

    copy_count = rep.window_region.copied;
    max_reply_rects = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_rect_t);
    if (copy_count > max_reply_rects)
        copy_count = max_reply_rects;
    if (copy_count > rect_capacity)
        copy_count = rect_capacity;
    if (out_rects && copy_count)
        memcpy(out_rects, rep.clipboard_data,
               copy_count * sizeof(wsr_rect_t));
    rep.window_region.copied = copy_count;
    if (out_info) *out_info = rep.window_region;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_region_set(uint32_t window, int redraw, const wsr_rect_t *rects,
                               uint32_t rect_count,
                               wsr_window_region_info_t *out_info,
                               uint32_t *out_status)
{
    wsr_window_region_info_t info;
    uint32_t done = 0, status = 0, n;

    do {
        n = rect_count - done > WSR_WINDOW_REGION_MAX_RECTS ? WSR_WINDOW_REGION_MAX_RECTS : rect_count - done;
        if (win32srv_window_region_request(WSR_OP_WINDOW_REGION_SET, window, rects ? rects + done : NULL, n, done,
                                           (redraw ? WSR_REGION_REDRAW : 0) | (done + n < rect_count ? WSR_REGION_MORE : 0), NULL, &info, &status) < 0) return -1;
        done += n;
    } while (!status && done < rect_count);
    if (out_info) *out_info = info;
    if (out_status) *out_status = status;
    return 0;
}

int win32srv_window_region_get(uint32_t window, wsr_rect_t *rects,
                               uint32_t rect_capacity,
                               wsr_window_region_info_t *out_info,
                               uint32_t *out_status)
{
    wsr_window_region_info_t info;
    uint32_t got = 0, status = 0;

    /* in pieces: win32u makes its room bigger and asks again when something is missing, so a region that never came as a whole hung
     * every program with a round window */
    do {
        if (win32srv_window_region_request(WSR_OP_WINDOW_REGION_GET, window, NULL, 0, got, rect_capacity - got,
                                           rects ? rects + got : NULL, &info, &status) < 0) return -1;
        got += info.copied;
    } while (status == WSR_STATUS_BUFFER_OVERFLOW && rects && info.copied && got < rect_capacity);
    info.copied = got;
    if (out_info) *out_info = info;
    if (out_status) *out_status = status;
    return 0;
}

int win32srv_window_region_clear(uint32_t window,
                                 wsr_window_region_info_t *out_info,
                                 uint32_t *out_status)
{
    return win32srv_window_region_request(WSR_OP_WINDOW_REGION_CLEAR, window,
                                          NULL, 0, 0, 0, NULL,
                                          out_info, out_status);
}

static void window_create_clear_result(wsr_window_meta_info_t *out_meta,
                                       wsr_window_info_t *out_info,
                                       wsr_window_rects_info_t *out_rects,
                                       wsr_window_zorder_info_t *out_zorder,
                                       wsr_window_zorder_entry_t *entries,
                                       uint32_t entry_capacity,
                                       wsr_window_paint_info_t *out_paint,
                                       wsr_session_info_t *out_session,
                                       uint32_t *out_status)
{
    if (out_meta) memset(out_meta, 0, sizeof(*out_meta));
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_rects) memset(out_rects, 0, sizeof(*out_rects));
    if (out_zorder) memset(out_zorder, 0, sizeof(*out_zorder));
    if (entries && entry_capacity)
        memset(entries, 0, entry_capacity * sizeof(*entries));
    if (out_paint) memset(out_paint, 0, sizeof(*out_paint));
    if (out_session) memset(out_session, 0, sizeof(*out_session));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

int win32srv_window_create(const wsr_window_meta_info_t *meta,
                           const wsr_window_info_t *info,
                           uint32_t info_mask,
                           const wsr_window_rects_info_t *rects,
                           const wsr_window_paint_info_t *paint,
                           uint32_t previous,
                           const wsr_session_info_t *session_entry,
                           uint32_t session_type,
                           uint32_t session_tid,
                           uint32_t session_pid,
                           uint32_t create_flags,
                           uint32_t dpi_context,
                           uint64_t class_offset,
                           uint64_t class_id,
                           wsr_window_meta_info_t *out_meta,
                           wsr_window_info_t *out_info,
                           wsr_window_rects_info_t *out_rects,
                           wsr_window_zorder_info_t *out_zorder,
                           wsr_window_zorder_entry_t *entries,
                           uint32_t entry_capacity,
                           wsr_window_paint_info_t *out_paint,
                           wsr_session_info_t *out_session,
                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_entries =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_window_zorder_entry_t);

    window_create_clear_result(out_meta, out_info, out_rects, out_zorder,
                               entries, entry_capacity, out_paint,
                               out_session, out_status);
    if (!meta || !info || !rects || !paint) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_CREATE;
    req.window_create.window = meta->window;
    req.window_create.parent = meta->parent;
    req.window_create.owner = meta->owner;
    req.window_create.owner_tid = meta->owner_tid;
    req.window_create.previous = previous;
    req.window_create.capacity = entry_capacity;
    req.window_create.session_type = session_type;
    req.window_create.session_tid = session_tid;
    req.window_create.session_pid = session_pid;
    if (session_entry && session_type)
    {
        req.window_create.session_index = session_entry->index;
        req.window_create.session_generation = session_entry->generation;
        req.window_create.session_offset = session_entry->offset;
        req.window_create.session_id = session_entry->id;
    }
    req.window_create.create_flags = create_flags;
    req.window_create.dpi_context = dpi_context;
    req.window_create.class_offset = class_offset;
    req.window_create.class_id = class_id;
    req.window_create.style = info->style;
    req.window_create.ex_style = info->ex_style;
    req.window_create.id = info->id;
    req.window_create.is_unicode = info->is_unicode;
    req.window_create.class_atom = info->class_atom;
    req.window_create.help_context = info->help_context;
    req.window_create.pixel_format = info->pixel_format;
    req.window_create.display_affinity = info->display_affinity;
    req.window_create.icon_big = info->icon_big;
    req.window_create.icon_small = info->icon_small;
    req.window_create.icon_small2 = info->icon_small2;
    req.window_create.sys_menu = info->sys_menu;
    req.window_create.info_mask = info_mask;
    req.window_create.needs_update = paint->needs_update;
    req.window_create.needs_erase = paint->needs_erase;
    req.window_create.needs_ncpaint = paint->needs_ncpaint;
    req.window_create.paint_flags = paint->paint_flags;
    req.window_create.instance = info->instance;
    req.window_create.userdata = info->userdata;
    req.window_create.last_active = info->last_active;
    req.window_create.window_left = rects->window_rect.left;
    req.window_create.window_top = rects->window_rect.top;
    req.window_create.window_right = rects->window_rect.right;
    req.window_create.window_bottom = rects->window_rect.bottom;
    req.window_create.client_left = rects->client_rect.left;
    req.window_create.client_top = rects->client_rect.top;
    req.window_create.client_right = rects->client_rect.right;
    req.window_create.client_bottom = rects->client_rect.bottom;
    req.window_create.visible_left = rects->visible_rect.left;
    req.window_create.visible_top = rects->visible_rect.top;
    req.window_create.visible_right = rects->visible_rect.right;
    req.window_create.visible_bottom = rects->visible_rect.bottom;
    req.window_create.surface_left = rects->surface_rect.left;
    req.window_create.surface_top = rects->surface_rect.top;
    req.window_create.surface_right = rects->surface_rect.right;
    req.window_create.surface_bottom = rects->surface_rect.bottom;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_meta) *out_meta = rep.window_meta;
    if (out_info) *out_info = rep.window_info;
    if (out_rects) *out_rects = rep.window_rects;
    if (out_zorder) *out_zorder = rep.window_zorder;
    if (out_paint) *out_paint = rep.window_paint;
    if (out_session) *out_session = rep.session;
    copy_count = rep.window_zorder.copied;
    if (copy_count > entry_capacity) copy_count = entry_capacity;
    if (copy_count > max_entries) copy_count = max_entries;
    if (entries && copy_count)
        memcpy(entries, rep.clipboard_data, copy_count * sizeof(*entries));
    if (out_status) *out_status = rep.status;
    return 0;
}

static void window_meta_clear_result(wsr_window_meta_info_t *out_info,
                                     uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_meta_request(uint32_t op, uint32_t window,
                                        uint32_t parent, uint32_t owner,
                                        uint32_t owner_tid, uint32_t mask,
                                        wsr_window_meta_info_t *out_info,
                                        uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_meta_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_meta.window = window;
    req.window_meta.parent = parent;
    req.window_meta.owner = owner;
    req.window_meta.owner_tid = owner_tid;
    req.window_meta.mask = mask;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_meta;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_meta_set_noreply(uint32_t window, uint32_t parent,
                                     uint32_t owner, uint32_t owner_tid,
                                     uint32_t mask)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_WINDOW_META_SET;
    req.window_meta.window = window;
    req.window_meta.parent = parent;
    req.window_meta.owner = owner;
    req.window_meta.owner_tid = owner_tid;
    req.window_meta.mask = mask;
    return send_request_no_reply(client, &req);
}

int win32srv_window_meta_set(uint32_t window, uint32_t parent,
                             uint32_t owner, uint32_t owner_tid,
                             uint32_t mask,
                             wsr_window_meta_info_t *out_info,
                             uint32_t *out_status)
{
    return win32srv_window_meta_request(WSR_OP_WINDOW_META_SET, window,
                                        parent, owner, owner_tid, mask,
                                        out_info, out_status);
}

int win32srv_window_meta_get(uint32_t window,
                             wsr_window_meta_info_t *out_info,
                             uint32_t *out_status)
{
    return win32srv_window_meta_request(WSR_OP_WINDOW_META_GET, window,
                                        0, 0, 0, 0, out_info, out_status);
}

int win32srv_window_meta_clear(uint32_t window,
                               wsr_window_meta_info_t *out_info,
                               uint32_t *out_status)
{
    return win32srv_window_meta_request(WSR_OP_WINDOW_META_CLEAR, window,
                                        0, 0, 0, 0, out_info, out_status);
}

static void window_info_clear_result(wsr_window_info_t *out_info,
                                     uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_info_request(uint32_t op,
                                        const wsr_window_info_t *info,
                                        uint32_t mask,
                                        wsr_window_info_t *out_info,
                                        uint32_t *out_status, int no_reply)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_info_clear_result(out_info, out_status);
    if (!info) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_info.window = info->window;
    req.window_info.mask = mask;
    req.window_info.style = info->style;
    req.window_info.ex_style = info->ex_style;
    req.window_info.id = info->id;
    req.window_info.is_unicode = info->is_unicode;
    req.window_info.class_atom = info->class_atom;
    req.window_info.help_context = info->help_context;
    req.window_info.pixel_format = info->pixel_format;
    req.window_info.display_affinity = info->display_affinity;
    req.window_info.icon_big = info->icon_big;
    req.window_info.icon_small = info->icon_small;
    req.window_info.icon_small2 = info->icon_small2;
    req.window_info.sys_menu = info->sys_menu;
    req.window_info.instance = info->instance;
    req.window_info.userdata = info->userdata;
    req.window_info.last_active = info->last_active;
    if (no_reply) return send_request_no_reply(client, &req);
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_info;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_info_set_noreply(const wsr_window_info_t *info, uint32_t mask)
{
    return win32srv_window_info_request(WSR_OP_WINDOW_INFO_SET, info, mask, NULL, NULL, 1);
}

int win32srv_window_info_set(const wsr_window_info_t *info, uint32_t mask,
                             wsr_window_info_t *out_info,
                             uint32_t *out_status)
{
    return win32srv_window_info_request(WSR_OP_WINDOW_INFO_SET, info, mask,
                                        out_info, out_status, 0);
}

int win32srv_window_style_bits_set(uint32_t window, uint32_t set_bits,
                                   uint32_t clear_bits,
                                   wsr_window_info_t *out_info,
                                   uint32_t *out_status)
{
    wsr_window_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    info.style = set_bits;
    info.ex_style = clear_bits;
    return win32srv_window_info_request(WSR_OP_WINDOW_INFO_SET, &info,
                                        WSR_WINDOW_INFO_STYLE_BITS,
                                        out_info, out_status, 0);
}

int win32srv_window_info_get(uint32_t window,
                             wsr_window_info_t *out_info,
                             uint32_t *out_status)
{
    wsr_window_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_info_request(WSR_OP_WINDOW_INFO_GET, &info, 0,
                                        out_info, out_status, 0);
}

static int win32srv_window_extra_request(uint32_t op, uint32_t window,
                                         int32_t offset, uint32_t size,
                                         uint64_t new_value,
                                         uint64_t *value_out,
                                         uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (value_out) *value_out = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!window || !(size == 1 || size == 2 || size == 4 || size == 8)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_extra.window = window;
    req.window_extra.offset = offset;
    req.window_extra.size = size;
    req.window_extra.new_value = new_value;
    if (request_reply(client, &req, &rep) < 0)
        return -1;
    if (value_out) {
        if (op == WSR_OP_WINDOW_EXTRA_SET)
            *value_out = rep.window_extra.old_value;
        else
            *value_out = rep.window_extra.value;
    }
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_extra_get(uint32_t window, int32_t offset,
                              uint32_t size, uint64_t *value_out,
                              uint32_t *out_status)
{
    return win32srv_window_extra_request(WSR_OP_WINDOW_EXTRA_GET, window,
                                         offset, size, 0, value_out,
                                         out_status);
}

int win32srv_window_extra_set(uint32_t window, int32_t offset,
                              uint32_t size, uint64_t new_value,
                              uint64_t *old_value_out,
                              uint32_t *out_status)
{
    return win32srv_window_extra_request(WSR_OP_WINDOW_EXTRA_SET, window,
                                         offset, size, new_value,
                                         old_value_out, out_status);
}

static void window_rects_clear_result(wsr_window_rects_info_t *out_info,
                                      uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static void window_rects_fill_request(wsr_request_t *req,
                                      const wsr_window_rects_info_t *info)
{
    req->window_rects.window = info->window;
    req->window_rects.window_left = info->window_rect.left;
    req->window_rects.window_top = info->window_rect.top;
    req->window_rects.window_right = info->window_rect.right;
    req->window_rects.window_bottom = info->window_rect.bottom;
    req->window_rects.client_left = info->client_rect.left;
    req->window_rects.client_top = info->client_rect.top;
    req->window_rects.client_right = info->client_rect.right;
    req->window_rects.client_bottom = info->client_rect.bottom;
    req->window_rects.visible_left = info->visible_rect.left;
    req->window_rects.visible_top = info->visible_rect.top;
    req->window_rects.visible_right = info->visible_rect.right;
    req->window_rects.visible_bottom = info->visible_rect.bottom;
    req->window_rects.surface_left = info->surface_rect.left;
    req->window_rects.surface_top = info->surface_rect.top;
    req->window_rects.surface_right = info->surface_rect.right;
    req->window_rects.surface_bottom = info->surface_rect.bottom;
}

static int win32srv_window_rects_request(uint32_t op,
                                         const wsr_window_rects_info_t *info,
                                         wsr_window_rects_info_t *out_info,
                                         uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_rects_clear_result(out_info, out_status);
    if (!info) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    window_rects_fill_request(&req, info);
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_rects;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_rects_set(const wsr_window_rects_info_t *info,
                              wsr_window_rects_info_t *out_info,
                              uint32_t *out_status)
{
    return win32srv_window_rects_request(WSR_OP_WINDOW_RECTS_SET, info,
                                         out_info, out_status);
}

/* Fire-and-forget variant: the server keeps FIFO order per client queue, so
   any later request from this process observes the new rects.  Used for the
   SetWindowPos rect sync whose reply was ignored anyway. */
int win32srv_window_rects_set_noreply(const wsr_window_rects_info_t *info)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};

    if (!info) return 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_WINDOW_RECTS_SET;
    window_rects_fill_request(&req, info);
    return send_request_no_reply(client, &req);
}

int win32srv_window_rects_get(uint32_t window,
                              wsr_window_rects_info_t *out_info,
                              uint32_t *out_status)
{
    wsr_window_rects_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_rects_request(WSR_OP_WINDOW_RECTS_GET, &info,
                                         out_info, out_status);
}

int win32srv_window_rects_clear(uint32_t window,
                                wsr_window_rects_info_t *out_info,
                                uint32_t *out_status)
{
    wsr_window_rects_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_rects_request(WSR_OP_WINDOW_RECTS_CLEAR, &info,
                                         out_info, out_status);
}

int win32srv_window_rects_offset_descendants(uint32_t parent,
                                             int32_t dx, int32_t dy,
                                             uint32_t *out_status)
{
    wsr_window_rects_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = parent;
    info.window_rect.left = dx;
    info.window_rect.top = dy;
    return win32srv_window_rects_request(WSR_OP_WINDOW_RECTS_OFFSET_DESCENDANTS,
                                         &info, NULL, out_status);
}

int win32srv_window_rects_offset_descendants_noreply(uint32_t parent, int32_t dx, int32_t dy)
{
    wsr_client_state_t *client = current_client_state();
    wsr_window_rects_info_t info;
    wsr_request_t req = {0};

    if (!win32srv_client_ready()) return -1;
    memset(&info, 0, sizeof(info));
    info.window = parent;
    info.window_rect.left = dx;
    info.window_rect.top = dy;
    req.op = WSR_OP_WINDOW_RECTS_OFFSET_DESCENDANTS;
    window_rects_fill_request(&req, &info);
    return send_request_no_reply(client, &req);
}

int win32srv_window_pos_set(uint32_t window, uint32_t previous,
                            uint32_t swp_flags, uint32_t paint_flags,
                            uint32_t desktop,
                            const wsr_window_rects_info_t *rects,
                            wsr_window_info_t *out_info,
                            wsr_window_rects_info_t *out_rects,
                            wsr_window_zorder_info_t *out_zorder,
                            wsr_window_zorder_entry_t *entries,
                            uint32_t entry_capacity,
                            wsr_window_paint_info_t *out_paint,
                            uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_entries;

    window_info_clear_result(out_info, NULL);
    window_rects_clear_result(out_rects, NULL);
    if (out_zorder) memset(out_zorder, 0, sizeof(*out_zorder));
    if (out_paint) memset(out_paint, 0, sizeof(*out_paint));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!rects) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_POS_SET;
    req.window_pos.window = window;
    req.window_pos.previous = previous;
    req.window_pos.swp_flags = swp_flags;
    req.window_pos.paint_flags = paint_flags;
    req.window_pos.desktop = desktop;
    req.window_pos.capacity = entry_capacity;
    req.window_pos.window_left = rects->window_rect.left;
    req.window_pos.window_top = rects->window_rect.top;
    req.window_pos.window_right = rects->window_rect.right;
    req.window_pos.window_bottom = rects->window_rect.bottom;
    req.window_pos.client_left = rects->client_rect.left;
    req.window_pos.client_top = rects->client_rect.top;
    req.window_pos.client_right = rects->client_rect.right;
    req.window_pos.client_bottom = rects->client_rect.bottom;
    req.window_pos.visible_left = rects->visible_rect.left;
    req.window_pos.visible_top = rects->visible_rect.top;
    req.window_pos.visible_right = rects->visible_rect.right;
    req.window_pos.visible_bottom = rects->visible_rect.bottom;
    req.window_pos.surface_left = rects->surface_rect.left;
    req.window_pos.surface_top = rects->surface_rect.top;
    req.window_pos.surface_right = rects->surface_rect.right;
    req.window_pos.surface_bottom = rects->surface_rect.bottom;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_info;
    if (out_rects) *out_rects = rep.window_rects;
    if (out_zorder) *out_zorder = rep.window_zorder;
    if (out_paint) *out_paint = rep.window_paint;
    copy_count = rep.window_zorder.copied;
    if (copy_count > entry_capacity) copy_count = entry_capacity;
    max_entries = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(*entries);
    if (copy_count > max_entries) copy_count = max_entries;
    if (entries && copy_count)
        memcpy(entries, rep.clipboard_data, copy_count * sizeof(*entries));
    if (out_zorder) out_zorder->copied = copy_count;
    if (out_status) *out_status = rep.status;
    return 0;
}

static void window_placement_clear_result(wsr_window_placement_info_t *out_info,
                                          uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static void window_placement_fill_request(wsr_request_t *req,
                                          const wsr_window_placement_info_t *info)
{
    req->window_placement.window = info->window;
    req->window_placement.flags = info->flags;
    req->window_placement.show_cmd = info->show_cmd;
    req->window_placement.min_x = info->min_x;
    req->window_placement.min_y = info->min_y;
    req->window_placement.max_x = info->max_x;
    req->window_placement.max_y = info->max_y;
    req->window_placement.normal_left = info->normal_rect.left;
    req->window_placement.normal_top = info->normal_rect.top;
    req->window_placement.normal_right = info->normal_rect.right;
    req->window_placement.normal_bottom = info->normal_rect.bottom;
}

static int win32srv_window_placement_request(uint32_t op,
                                             const wsr_window_placement_info_t *info,
                                             wsr_window_placement_info_t *out_info,
                                             uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_placement_clear_result(out_info, out_status);
    if (!info) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    window_placement_fill_request(&req, info);
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_placement;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_placement_set(const wsr_window_placement_info_t *info,
                                  wsr_window_placement_info_t *out_info,
                                  uint32_t *out_status)
{
    return win32srv_window_placement_request(WSR_OP_WINDOW_PLACEMENT_SET,
                                             info, out_info, out_status);
}

int win32srv_window_placement_get(uint32_t window,
                                  wsr_window_placement_info_t *out_info,
                                  uint32_t *out_status)
{
    wsr_window_placement_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_placement_request(WSR_OP_WINDOW_PLACEMENT_GET,
                                             &info, out_info, out_status);
}

static void window_scroll_clear_result(wsr_window_scroll_info_t *out_info,
                                       uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_scroll_request(uint32_t op,
                                          const wsr_window_scroll_info_t *info,
                                          wsr_window_scroll_info_t *out_info,
                                          uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_scroll_clear_result(out_info, out_status);
    if (!info) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_scroll.window = info->window;
    req.window_scroll.bar = info->bar;
    req.window_scroll.min_pos = info->min_pos;
    req.window_scroll.max_pos = info->max_pos;
    req.window_scroll.page = info->page;
    req.window_scroll.pos = info->pos;
    req.window_scroll.flags = info->flags;
    req.window_scroll.painted = info->painted;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_scroll;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_scroll_set(const wsr_window_scroll_info_t *info,
                               wsr_window_scroll_info_t *out_info,
                               uint32_t *out_status)
{
    return win32srv_window_scroll_request(WSR_OP_WINDOW_SCROLL_SET,
                                          info, out_info, out_status);
}

int win32srv_window_scroll_get(uint32_t window, int32_t bar,
                               wsr_window_scroll_info_t *out_info,
                               uint32_t *out_status)
{
    wsr_window_scroll_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    info.bar = bar;
    return win32srv_window_scroll_request(WSR_OP_WINDOW_SCROLL_GET,
                                          &info, out_info, out_status);
}

int win32srv_window_is_hung(uint32_t window, uint32_t *out_is_hung,
                            uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_is_hung) *out_is_hung = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_IS_HUNG;
    req.window_query.window = window;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_is_hung) *out_is_hung = rep.value ? 1u : 0u;
    if (out_status) *out_status = rep.status;
    return 0;
}

static void window_zorder_clear_result(wsr_window_zorder_info_t *out_info,
                                       wsr_window_zorder_entry_t *entries,
                                       uint32_t entry_capacity,
                                       uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (entries && entry_capacity)
        memset(entries, 0, entry_capacity * sizeof(*entries));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int win32srv_window_zorder_request(uint32_t op, uint32_t window,
                                          uint32_t parent,
                                          uint32_t previous,
                                          wsr_window_zorder_info_t *out_info,
                                          wsr_window_zorder_entry_t *entries,
                                          uint32_t entry_capacity,
                                          uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_entries =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_window_zorder_entry_t);

    window_zorder_clear_result(out_info, entries, entry_capacity, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_zorder.window = window;
    req.window_zorder.parent = parent;
    req.window_zorder.previous = previous;
    req.window_zorder.capacity = entry_capacity;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_zorder;
    copy_count = rep.window_zorder.copied;
    if (copy_count > entry_capacity) copy_count = entry_capacity;
    if (copy_count > max_entries) copy_count = max_entries;
    if (entries && copy_count)
        memcpy(entries, rep.clipboard_data,
               copy_count * sizeof(*entries));
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_zorder_set(uint32_t window, uint32_t parent,
                               uint32_t previous,
                               wsr_window_zorder_info_t *out_info,
                               wsr_window_zorder_entry_t *entries,
                               uint32_t entry_capacity,
                               uint32_t *out_status)
{
    return win32srv_window_zorder_request(WSR_OP_WINDOW_ZORDER_SET, window,
                                          parent, previous, out_info, entries,
                                          entry_capacity, out_status);
}

int win32srv_window_zorder_get(uint32_t parent,
                               wsr_window_zorder_info_t *out_info,
                               wsr_window_zorder_entry_t *entries,
                               uint32_t entry_capacity,
                               uint32_t *out_status)
{
    return win32srv_window_zorder_request(WSR_OP_WINDOW_ZORDER_GET, 0,
                                          parent, 0, out_info, entries,
                                          entry_capacity, out_status);
}

int win32srv_window_zorder_update(uint32_t window,
                                  const wsr_rect_t *rect,
                                  wsr_window_zorder_info_t *out_info,
                                  wsr_window_zorder_entry_t *entries,
                                  uint32_t entry_capacity,
                                  uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_entries =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_window_zorder_entry_t);

    window_zorder_clear_result(out_info, entries, entry_capacity, out_status);
    if (!rect) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_ZORDER_UPDATE;
    req.window_zorder_update.window = window;
    req.window_zorder_update.capacity = entry_capacity;
    req.window_zorder_update.rect_left = rect->left;
    req.window_zorder_update.rect_top = rect->top;
    req.window_zorder_update.rect_right = rect->right;
    req.window_zorder_update.rect_bottom = rect->bottom;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_zorder;
    copy_count = rep.window_zorder.copied;
    if (copy_count > entry_capacity) copy_count = entry_capacity;
    if (copy_count > max_entries) copy_count = max_entries;
    if (entries && copy_count)
        memcpy(entries, rep.clipboard_data, copy_count * sizeof(*entries));
    if (out_status) *out_status = rep.status;
    return 0;
}

static void window_paint_clear_result(wsr_window_paint_info_t *out_info,
                                      uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static wsr_window_paint_request_t *window_paint_request_make(uint32_t op,
                                                             const wsr_window_paint_info_t *info,
                                                             const wsr_rect_t *rects, uint32_t rect_count,
                                                             uint32_t rect_capacity, uint32_t *size)
{
    wsr_window_paint_request_t *req;

    *size = WSR_WINDOW_PAINT_REQUEST_HEADER_SIZE + rect_count * (uint32_t)sizeof(wsr_rect_t);
    req = (wsr_window_paint_request_t *)wsr_req_alloc(*size);
    if (!req) return NULL;
    req->op = op;
    req->window = info->window;
    req->owner_tid = info->owner_tid;
    req->needs_update = info->needs_update;
    req->needs_erase = info->needs_erase;
    req->needs_ncpaint = info->needs_ncpaint;
    req->paint_flags = info->paint_flags;
    req->rect_capacity = rect_capacity;
    req->rect_count = rect_count;
    if (rect_count)
        memcpy(req->rects, rects, rect_count * sizeof(wsr_rect_t));
    return req;
}

static int win32srv_window_paint_request_rects(uint32_t op,
                                               const wsr_window_paint_info_t *info,
                                               const wsr_rect_t *rects,
                                               uint32_t rect_count,
                                               wsr_rect_t *out_rects,
                                               uint32_t rect_capacity,
                                               wsr_window_paint_info_t *out_info,
                                               uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_window_paint_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    uint32_t copy_count;
    uint32_t max_reply_rects;
    int rc;

    window_paint_clear_result(out_info, out_status);
    if (!info || rect_count > WSR_WINDOW_PAINT_MAX_RECTS ||
        (!rects && rect_count)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req = window_paint_request_make(op, info, rects, rect_count, rect_capacity, &req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }

    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;

    copy_count = rep.window_paint.update_rect_copied;
    max_reply_rects = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_rect_t);
    if (copy_count > max_reply_rects)
        copy_count = max_reply_rects;
    if (copy_count > rect_capacity)
        copy_count = rect_capacity;
    if (out_rects && copy_count)
        memcpy(out_rects, rep.clipboard_data,
               copy_count * sizeof(wsr_rect_t));
    rep.window_paint.update_rect_copied = copy_count;
    if (out_info) *out_info = rep.window_paint;
    if (out_status) *out_status = rep.status;
    return 0;
}

static int win32srv_window_paint_request(uint32_t op,
                                         const wsr_window_paint_info_t *info,
                                         wsr_window_paint_info_t *out_info,
                                         uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    window_paint_clear_result(out_info, out_status);
    if (!info) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_paint.window = info->window;
    req.window_paint.owner_tid = info->owner_tid;
    req.window_paint.needs_update = info->needs_update;
    req.window_paint.needs_erase = info->needs_erase;
    req.window_paint.needs_ncpaint = info->needs_ncpaint;
    req.window_paint.paint_flags = info->paint_flags;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_paint;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_paint_set(const wsr_window_paint_info_t *info,
                              wsr_window_paint_info_t *out_info,
                              uint32_t *out_status)
{
    return win32srv_window_paint_set_rects(info, NULL, 0,
                                           out_info, out_status);
}

int win32srv_window_paint_set_rects(const wsr_window_paint_info_t *info,
                                    const wsr_rect_t *rects,
                                    uint32_t rect_count,
                                    wsr_window_paint_info_t *out_info,
                                    uint32_t *out_status)
{
    return win32srv_window_paint_request_rects(WSR_OP_WINDOW_PAINT_SET, info,
                                               rects, rect_count,
                                               NULL, 0,
                                               out_info, out_status);
}

/* What there is to paint in a window, told without waiting for an answer: the server takes the requests of all programs one after the other, so whoever
 * asks later hears of it.  op: WSR_OP_WINDOW_PAINT_SET, _EXPOSE or _REDRAW. */
int win32srv_window_paint_tell(uint32_t op, const wsr_window_paint_info_t *info, const wsr_rect_t *rects, uint32_t rect_count)
{
    wsr_client_state_t *client = current_client_state();
    wsr_window_paint_request_t *req;
    uint32_t req_size;
    int rc;

    if (!info || rect_count > WSR_WINDOW_PAINT_MAX_RECTS || (!rects && rect_count)) return 0;
    if (!client || !win32srv_client_ready()) return -1;
    if (!(req = window_paint_request_make(op, info, rects, rect_count, 0, &req_size))) return -1;
    if (wsr_trace_on()) wsr_trace_note(op, (const uint32_t *)&((wsr_request_t *)req)->create_event, myos_timer_get_monotonic_us(), 0);
    rc = send_request_sized_no_reply(client, (wsr_request_t *)req, req_size);
    wsr_req_free(req);
    return rc;
}

int win32srv_window_paint_get(uint32_t window,
                              wsr_window_paint_info_t *out_info,
                              uint32_t *out_status)
{
    wsr_window_paint_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_paint_request(WSR_OP_WINDOW_PAINT_GET, &info,
                                         out_info, out_status);
}

int win32srv_window_paint_get_rects(uint32_t window,
                                    wsr_rect_t *rects,
                                    uint32_t rect_capacity,
                                    wsr_window_paint_info_t *out_info,
                                    uint32_t *out_status)
{
    wsr_window_paint_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_paint_request_rects(WSR_OP_WINDOW_PAINT_GET, &info,
                                               NULL, 0,
                                               rects, rect_capacity,
                                               out_info, out_status);
}

int win32srv_window_paint_clear(uint32_t window,
                                wsr_window_paint_info_t *out_info,
                                uint32_t *out_status)
{
    wsr_window_paint_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    return win32srv_window_paint_request(WSR_OP_WINDOW_PAINT_CLEAR, &info,
                                         out_info, out_status);
}

int win32srv_window_paint_query(uint32_t owner_tid,
                                uint32_t window,
                                wsr_window_paint_info_t *out_info,
                                uint32_t *out_status)
{
    wsr_window_paint_info_t info;

    memset(&info, 0, sizeof(info));
    info.window = window;
    info.owner_tid = owner_tid;
    return win32srv_window_paint_request(WSR_OP_WINDOW_PAINT_QUERY_TID, &info,
                                         out_info, out_status);
}

int win32srv_window_paint_query_tid(uint32_t owner_tid,
                                    wsr_window_paint_info_t *out_info,
                                    uint32_t *out_status)
{
    return win32srv_window_paint_query(owner_tid, 0, out_info, out_status);
}

int win32srv_window_paint_query_owner_tids(uint32_t *owner_tids,
                                           uint32_t capacity,
                                           wsr_window_paint_info_t *out_info,
                                           uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_reply_tids =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t);

    window_paint_clear_result(out_info, out_status);
    if (capacity && !owner_tids) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_PAINT_QUERY_TID;
    if (request_reply(client, &req, &rep) < 0) return -1;

    copy_count = rep.window_paint.owner_tid_copied;
    if (copy_count > max_reply_tids)
        copy_count = max_reply_tids;
    if (copy_count > capacity)
        copy_count = capacity;
    if (owner_tids && copy_count)
        memcpy(owner_tids, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(owner_tids[0]));
    rep.window_paint.owner_tid_copied = copy_count;
    if (out_info) *out_info = rep.window_paint;
    if (out_status) *out_status = rep.status;
    return 0;
}

static int window_paint_mark_others(uint32_t op, uint32_t window, uint32_t ncpaint, uint32_t rdw_flags,
                                    uint32_t *owner_tids, uint32_t capacity,
                                    wsr_window_paint_info_t *out_info, uint32_t *out_status);

int win32srv_window_parent_paint_set(uint32_t window,
                                     uint32_t ncpaint,
                                     uint32_t *owner_tids,
                                     uint32_t capacity,
                                     wsr_window_paint_info_t *out_info,
                                     uint32_t *out_status)
{
    return window_paint_mark_others(WSR_OP_WINDOW_PARENT_PAINT_SET, window, ncpaint, 0, owner_tids, capacity, out_info, out_status);
}

/* RedrawWindow for every visible window below this one (WSR_OP_WINDOW_REDRAW_BELOW) */
int win32srv_window_redraw_below(uint32_t window, uint32_t rdw_flags, uint32_t *owner_tids, uint32_t capacity,
                                 wsr_window_paint_info_t *out_info, uint32_t *out_status)
{
    return window_paint_mark_others(WSR_OP_WINDOW_REDRAW_BELOW, window, 0, rdw_flags, owner_tids, capacity, out_info, out_status);
}

static int window_paint_mark_others(uint32_t op, uint32_t window, uint32_t ncpaint, uint32_t rdw_flags,
                                    uint32_t *owner_tids, uint32_t capacity,
                                    wsr_window_paint_info_t *out_info, uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_reply_tids =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t);

    window_paint_clear_result(out_info, out_status);
    if (capacity && !owner_tids) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.window_paint.window = window;
    req.window_paint.needs_ncpaint = ncpaint ? 1u : 0u;
    req.window_paint.paint_flags = rdw_flags;
    if (request_reply(client, &req, &rep) < 0) return -1;

    copy_count = rep.window_paint.owner_tid_copied;
    if (copy_count > max_reply_tids)
        copy_count = max_reply_tids;
    if (copy_count > capacity)
        copy_count = capacity;
    if (owner_tids && copy_count)
        memcpy(owner_tids, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(owner_tids[0]));
    rep.window_paint.owner_tid_copied = copy_count;
    if (out_info) *out_info = rep.window_paint;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_children_from_point(uint32_t parent, uint32_t desktop,
                                        int32_t x, int32_t y,
                                        uint32_t *children,
                                        uint32_t capacity,
                                        wsr_window_children_info_t *out_info,
                                        uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (capacity && !children) return -1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_CHILDREN_FROM_POINT;
    req.window_children.parent = parent;
    req.window_children.desktop = desktop;
    req.window_children.x = x;
    req.window_children.y = y;
    req.window_children.capacity = capacity;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_children;
    if (out_status) *out_status = rep.status;
    if (rep.status != WSR_STATUS_SUCCESS) return 0;
    copy_count = rep.window_children.copied;
    if (copy_count > (capacity & ~WSR_POINT_OF_EVERYBODY)) copy_count = capacity & ~WSR_POINT_OF_EVERYBODY;
    if (copy_count > WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t))
        copy_count = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t);
    if (children && copy_count)
        memcpy(children, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(uint32_t));
    return 0;
}

int win32srv_window_class_windows(uint32_t parent, uint32_t child,
                                  uint32_t atom, uint32_t *windows,
                                  uint32_t capacity,
                                  wsr_window_children_info_t *out_info,
                                  uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (capacity && !windows) return -1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_CLASS_WINDOWS;
    req.window_class_windows.parent = parent;
    req.window_class_windows.child = child;
    req.window_class_windows.atom = atom;
    req.window_class_windows.capacity = capacity;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_children;
    if (out_status) *out_status = rep.status;
    if (rep.status != WSR_STATUS_SUCCESS &&
        rep.status != WSR_STATUS_BUFFER_TOO_SMALL)
        return 0;
    copy_count = rep.window_children.copied;
    if (copy_count > capacity) copy_count = capacity;
    if (copy_count > WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t))
        copy_count = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t);
    if (windows && copy_count)
        memcpy(windows, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(uint32_t));
    return 0;
}

int win32srv_window_list(uint32_t parent, uint32_t window,
                         uint32_t flags, uint32_t owner_tid,
                         uint32_t *windows,
                         uint32_t capacity,
                         wsr_window_children_info_t *out_info,
                         uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (capacity && !windows) return -1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_LIST;
    req.window_list.parent = parent;
    req.window_list.window = window;
    req.window_list.flags = flags;
    req.window_list.owner_tid = owner_tid;
    req.window_list.capacity = capacity;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_children;
    if (out_status) *out_status = rep.status;
    if (rep.status != WSR_STATUS_SUCCESS &&
        rep.status != WSR_STATUS_BUFFER_TOO_SMALL)
        return 0;
    copy_count = rep.window_children.copied;
    if (copy_count > capacity) copy_count = capacity;
    if (copy_count > WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t))
        copy_count = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t);
    if (windows && copy_count)
        memcpy(windows, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(uint32_t));
    return 0;
}

int win32srv_window_tree_get(uint32_t window,
                             wsr_window_tree_info_t *out_info,
                             uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_TREE_GET;
    req.window_query.window = window;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_tree;
    if (out_status) *out_status = rep.status;
    return 0;
}

/* the window on the screen that lies directly above one that is about to appear there; 0 = none, or no answer */
uint32_t win32srv_window_above(uint32_t window)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return 0;
    req.op = WSR_OP_WINDOW_ABOVE;
    req.window_query.window = window;
    if (request_reply(client, &req, &rep) < 0 || rep.status != WSR_STATUS_SUCCESS) return 0;
    return rep.window_tree.prev_sibling;
}

int win32srv_window_parents_get(uint32_t window,
                                uint32_t *parents,
                                uint32_t capacity,
                                wsr_window_parents_info_t *out_info,
                                uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (capacity && !parents) return -1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_PARENTS_GET;
    req.window_parents.window = window;
    req.window_parents.capacity = capacity;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_parents;
    if (out_status) *out_status = rep.status;
    if (rep.status != WSR_STATUS_SUCCESS) return 0;
    copy_count = rep.window_parents.copied;
    if (copy_count > capacity) copy_count = capacity;
    if (copy_count > WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t))
        copy_count = WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(uint32_t);
    if (parents && copy_count)
        memcpy(parents, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(uint32_t));
    return 0;
}

int win32srv_window_offset_get(uint32_t from,
                               uint32_t to,
                               wsr_window_offset_info_t *out_info,
                               uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_OFFSET_GET;
    req.window_offset.from = from;
    req.window_offset.to = to;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.window_offset;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_show_owned_popups(uint32_t owner, uint32_t show,
                                      uint32_t *out_matched,
                                      uint32_t *out_paint_owner_tid,
                                      uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_matched) *out_matched = 0;
    if (out_paint_owner_tid) *out_paint_owner_tid = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_SHOW_OWNED_POPUPS;
    req.window_show_owned_popups.owner = owner;
    req.window_show_owned_popups.show = show ? 1u : 0u;

    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_matched) *out_matched = rep.value;
    if (out_paint_owner_tid)
        *out_paint_owner_tid = rep.window_paint.owner_tid;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_update_region(uint32_t window,
                                  uint32_t from_child,
                                  uint32_t flags,
                                  wsr_rect_t *rects,
                                  uint32_t rect_capacity,
                                  wsr_window_update_region_info_t *out_info,
                                  uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_reply_rects =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_rect_t);

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (rect_capacity && !rects) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_UPDATE_REGION;
    req.window_update_region.window = window;
    req.window_update_region.from_child = from_child;
    req.window_update_region.flags = flags;
    req.window_update_region.rect_capacity = rect_capacity;

    if (request_reply(client, &req, &rep) < 0) return -1;
    copy_count = rep.window_update_region.rect_copied;
    if (copy_count > rect_capacity) copy_count = rect_capacity;
    if (copy_count > max_reply_rects) copy_count = max_reply_rects;
    if (rects && copy_count)
        memcpy(rects, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(wsr_rect_t));
    rep.window_update_region.rect_copied = copy_count;
    if (out_info) *out_info = rep.window_update_region;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_visible_region(uint32_t window,
                                   uint32_t flags,
                                   uint32_t rect_start,
                                   wsr_rect_t *rects,
                                   uint32_t rect_capacity,
                                   wsr_window_visible_region_info_t *out_info,
                                   uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_count;
    uint32_t max_reply_rects =
        WSR_REPLY_DATA_SIZE / (uint32_t)sizeof(wsr_rect_t);

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (rect_capacity && !rects) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_VISIBLE_REGION;
    req.window_visible_region.window = window;
    req.window_visible_region.flags = flags;
    req.window_visible_region.rect_capacity = rect_capacity;
    req.window_visible_region.rect_start = rect_start;

    if (request_reply(client, &req, &rep) < 0) return -1;
    copy_count = rep.window_visible_region.rect_copied;
    if (copy_count > rect_capacity) copy_count = rect_capacity;
    if (copy_count > max_reply_rects) copy_count = max_reply_rects;
    if (rects && copy_count)
        memcpy(rects, rep.clipboard_data,
               copy_count * (uint32_t)sizeof(wsr_rect_t));
    rep.window_visible_region.rect_copied = copy_count;
    if (out_info) *out_info = rep.window_visible_region;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_destroy(uint32_t window, uint32_t flags,
                            uint32_t *out_removed, uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_removed) *out_removed = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_DESTROY;
    req.window_meta.window = window;
    req.window_meta.mask = flags;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_removed) *out_removed = rep.value;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_window_destroy_thread(uint32_t owner_tid, uint32_t flags,
                                   uint32_t skip1, uint32_t skip2,
                                   uint32_t *out_removed,
                                   uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_removed) *out_removed = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINDOW_DESTROY_THREAD;
    req.window_meta.owner_tid = owner_tid;
    req.window_meta.mask = flags;
    req.window_meta.parent = skip1;
    req.window_meta.owner = skip2;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_removed) *out_removed = rep.value;
    if (out_status) *out_status = rep.status;
    return 0;
}

static void winobj_clear_result(wsr_winobj_info_t *out_info,
                                uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static void winobj_track_raw_handle(const wsr_winobj_info_t *info,
                                    uint32_t status)
{
    if (status != WSR_STATUS_SUCCESS || !info || !info->handle)
        return;
    if (info->type != WSR_WINOBJ_TYPE_WINSTATION &&
        info->type != WSR_WINOBJ_TYPE_DESKTOP)
        return;
    ntdll_win32srv_handle_track_raw(info->handle, 0);
}

static int winobj_name_request(uint32_t op, uint32_t winstation,
                               const void *name, uint32_t name_size,
                               uint32_t flags, uint32_t obj_flags,
                               uint32_t access_mask,
                               const void *sd, uint32_t sd_size,
                               wsr_winobj_info_t *out_info,
                               uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_winobj_name_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    winobj_clear_result(out_info, out_status);
    if (name_size > WSR_WINOBJ_MAX_NAME_BYTES || (name_size & 1u) ||
        (!name && name_size) || (!sd && sd_size) || sd_size > WSR_WINOBJ_SECURITY_MAX ||
        sd_size > WSR_WINOBJ_MAX_NAME_BYTES - name_size) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_WINOBJ_NAME_REQUEST_HEADER_SIZE + name_size + sd_size;
    req = (wsr_winobj_name_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = op;
    req->_pad = current_owner_pid();
    req->winstation = winstation;
    req->flags = flags;
    req->obj_flags = obj_flags;
    req->access_mask = access_mask;
    req->name_size = name_size;
    if (name_size)
        memcpy(req->name, name, name_size);
    if (sd_size)
        memcpy((uint8_t *)req->name + name_size, sd, sd_size);
    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    winobj_track_raw_handle(&rep.winobj, rep.status);
    if (out_info) *out_info = rep.winobj;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_winobj_create_secure(uint32_t op, uint32_t station, const void *name, uint32_t name_size,
                                  uint32_t flags, uint32_t access, const void *sd, uint32_t sd_size,
                                  wsr_winobj_info_t *out_info, uint32_t *out_status)
{
    return winobj_name_request(op, station, name, name_size, flags, 0, access,
                               sd, sd_size, out_info, out_status);
}

int win32srv_winstation_create(const void *name, uint32_t name_size,
                               uint32_t flags, uint32_t access_mask,
                               wsr_winobj_info_t *out_info,
                               uint32_t *out_status)
{
    return winobj_name_request(WSR_OP_WINSTATION_CREATE, 0, name, name_size,
                               flags, 0, access_mask, NULL, 0, out_info, out_status);
}

int win32srv_winstation_open(const void *name, uint32_t name_size,
                             uint32_t access_mask,
                             wsr_winobj_info_t *out_info,
                             uint32_t *out_status)
{
    return winobj_name_request(WSR_OP_WINSTATION_OPEN, 0, name, name_size,
                               0, 0, access_mask, NULL, 0, out_info, out_status);
}

static int winobj_simple_request(uint32_t op, uint32_t handle,
                                 uint32_t winstation, uint32_t flags,
                                 uint32_t obj_flags, void *buffer,
                                 uint32_t buffer_capacity,
                                 wsr_winobj_info_t *out_info,
                                 uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    winobj_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req._pad = current_owner_pid();
    req.winobj.handle = handle;
    req.winobj.winstation = winstation;
    req.winobj.flags = flags;
    req.winobj.obj_flags = obj_flags;
    req.winobj.capacity = buffer_capacity;
    if (request_reply(client, &req, &rep) < 0) return -1;

    copy_size = rep.winobj.copied;
    if (copy_size > WSR_REPLY_DATA_SIZE)
        copy_size = WSR_REPLY_DATA_SIZE;
    if (copy_size > buffer_capacity)
        copy_size = buffer_capacity;
    if (buffer && copy_size)
        memcpy(buffer, rep.clipboard_data, copy_size);
    if (out_info) {
        *out_info = rep.winobj;
        out_info->copied = copy_size;
    }
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_winstation_validate(uint32_t handle,
                                 wsr_winobj_info_t *out_info,
                                 uint32_t *out_status)
{
    return winobj_simple_request(WSR_OP_WINSTATION_VALIDATE, handle, 0, 0, 0,
                                 0, 0, out_info, out_status);
}

int win32srv_winstation_monitors_set(uint32_t increment,
                                     const wsr_monitor_info_t *monitors,
                                     uint32_t count,
                                     wsr_winstation_monitors_info_t *out_info,
                                     uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_winstation_monitors_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if ((count && !monitors) || count > WSR_WINSTATION_MAX_MONITORS) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_WINSTATION_MONITORS_REQUEST_HEADER_SIZE +
               count * (uint32_t)sizeof(wsr_monitor_info_t);
    req = (wsr_winstation_monitors_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = WSR_OP_WINSTATION_MONITORS_SET;
    req->_pad = current_owner_pid();
    req->increment = increment ? 1u : 0u;
    req->count = count;
    if (count)
        memcpy(req->monitors, monitors,
               count * (uint32_t)sizeof(wsr_monitor_info_t));

    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_info) *out_info = rep.winstation_monitors;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_desktop_create(uint32_t winstation, const void *name,
                            uint32_t name_size, uint32_t flags,
                            uint32_t access_mask,
                            wsr_winobj_info_t *out_info,
                            uint32_t *out_status)
{
    return winobj_name_request(WSR_OP_DESKTOP_CREATE, winstation, name,
                               name_size, flags, 0, access_mask, NULL, 0,
                               out_info, out_status);
}

int win32srv_desktop_open(uint32_t winstation, const void *name,
                          uint32_t name_size, uint32_t flags,
                          uint32_t access_mask,
                          wsr_winobj_info_t *out_info,
                          uint32_t *out_status)
{
    return winobj_name_request(WSR_OP_DESKTOP_OPEN, winstation, name,
                               name_size, flags, 0, access_mask, NULL, 0,
                               out_info, out_status);
}

int win32srv_desktop_validate(uint32_t handle,
                              wsr_winobj_info_t *out_info,
                              uint32_t *out_status)
{
    return winobj_simple_request(WSR_OP_DESKTOP_VALIDATE, handle, 0, 0, 0,
                                 0, 0, out_info, out_status);
}

int win32srv_winobj_enum(uint32_t handle, void *buffer,
                         uint32_t buffer_capacity,
                         wsr_winobj_info_t *out_info,
                         uint32_t *out_status)
{
    return winobj_simple_request(WSR_OP_WINOBJ_ENUM, handle, 0, 0, 0,
                                 buffer, buffer_capacity, out_info,
                                 out_status);
}

int win32srv_winobj_set_info(uint32_t handle, uint32_t flags,
                             uint32_t obj_flags, void *name,
                             uint32_t name_capacity,
                             wsr_winobj_info_t *out_info,
                             uint32_t *out_status)
{
    return winobj_simple_request(WSR_OP_WINOBJ_SET_INFO, handle, 0, flags,
                                 obj_flags, name, name_capacity, out_info,
                                 out_status);
}

int win32srv_winobj_security_get(uint32_t handle, uint32_t security_info,
                                 void *buffer, uint32_t buffer_capacity,
                                 uint32_t *needed_out,
                                 uint32_t *copied_out,
                                 uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    if (needed_out) *needed_out = 0;
    if (copied_out) *copied_out = 0;
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_WINOBJ_SECURITY_GET;
    req._pad = current_owner_pid();
    req.winobj.handle = handle;
    req.winobj.flags = security_info;
    req.winobj.capacity = buffer_capacity;
    if (request_reply(client, &req, &rep) < 0) return -1;

    copy_size = rep.winobj.copied;
    if (copy_size > WSR_REPLY_DATA_SIZE)
        copy_size = WSR_REPLY_DATA_SIZE;
    if (copy_size > buffer_capacity)
        copy_size = buffer_capacity;
    if (buffer && copy_size)
        memcpy(buffer, rep.clipboard_data, copy_size);
    if (needed_out) *needed_out = rep.winobj.total;
    if (copied_out) *copied_out = copy_size;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_winobj_security_set(uint32_t handle, uint32_t security_info,
                                 const void *security_descriptor,
                                 uint32_t security_size,
                                 uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_winobj_security_request_t *req;
    wsr_reply_t rep = {0};
    uint32_t req_size;
    int rc;

    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!security_descriptor || !security_size ||
        security_size > WSR_WINOBJ_SECURITY_MAX) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    req_size = WSR_WINOBJ_SECURITY_REQUEST_HEADER_SIZE + security_size;
    req = (wsr_winobj_security_request_t *)wsr_req_alloc(req_size);
    if (!req) {
        if (out_status) *out_status = WSR_STATUS_NO_MEMORY;
        return 0;
    }
    req->op = security_info & WSR_LABEL_SECURITY_INFORMATION ?
              WSR_OP_WINOBJ_SECURITY_LABEL_SET : WSR_OP_WINOBJ_SECURITY_SET;
    req->_pad = current_owner_pid();
    req->handle = handle;
    req->security_info = security_info;
    req->security_size = security_size;
    memcpy(req->data, security_descriptor, security_size);

    rc = request_reply_sized(client, (wsr_request_t *)req, req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_status) *out_status = rep.status;
    return 0;
}

/* a second handle to a window station / desktop, for this process (target_pid 0) or another */
int win32srv_winobj_dup(uint32_t handle, uint32_t target_pid, uint32_t *out_handle, uint32_t *out_status)
{
    wsr_winobj_info_t info;
    uint32_t status = WSR_STATUS_FAILED;
    int rc;

    if (out_handle) *out_handle = 0;
    rc = winobj_simple_request(WSR_OP_WINOBJ_DUP, handle, 0, target_pid, 0, 0, 0, &info, &status);
    if (out_status) *out_status = status;
    if (rc == 0 && status == WSR_STATUS_SUCCESS) {
        if (!target_pid) winobj_track_raw_handle(&info, status);
        if (out_handle) *out_handle = info.handle;
    }
    return rc;
}

/* Per-process cache for immutable winobj context handles (winstation / process desktop / thread desktop).
 * Wine's win32u queries get_thread_desktop thousands of times per second during 3D/GDI loops; caching
 * avoids cross-process win32srv RPC storms and yield storms while staying coherent via invalidation on set/close. */
#define WSR_WINOBJ_CTX_CACHE_MAX 64
static volatile int winobj_ctx_cache_lock_word = 0;
static struct {
    uint32_t valid;
    uint32_t pid;
    uint32_t context_type;
    uint32_t thread_id;
    wsr_winobj_info_t info;
} winobj_ctx_cache[WSR_WINOBJ_CTX_CACHE_MAX];
static uint32_t winobj_ctx_cache_next = 0;

static void winobj_ctx_cache_lock(void)
{
    while (__sync_lock_test_and_set(&winobj_ctx_cache_lock_word, 1))
        myos_task_yield();
}
static void winobj_ctx_cache_unlock(void)
{
    __sync_lock_release(&winobj_ctx_cache_lock_word);
}
static void winobj_ctx_cache_invalidate(void)
{
    winobj_ctx_cache_lock();
    for (int i = 0; i < WSR_WINOBJ_CTX_CACHE_MAX; i++)
        winobj_ctx_cache[i].valid = 0;
    winobj_ctx_cache_unlock();
}
static int winobj_ctx_cacheable(uint32_t context_type)
{
    return context_type == WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION ||
           context_type == WSR_WINOBJ_CONTEXT_PROCESS_DESKTOP ||
           context_type == WSR_WINOBJ_CONTEXT_THREAD_DESKTOP;
}

int win32srv_winobj_close(uint32_t handle, wsr_winobj_info_t *out_info,
                          uint32_t *out_status)
{
    wsr_winobj_info_t info;
    uint32_t status;
    int rc;

    winobj_ctx_cache_invalidate();
    rc = winobj_simple_request(WSR_OP_WINOBJ_CLOSE, handle, 0, 0, 0,
                               0, 0, &info, &status);
    if (out_info) *out_info = info;
    if (out_status) *out_status = status;
    if (rc == 0 && status == WSR_STATUS_SUCCESS)
        ntdll_win32srv_raw_handle_release(handle);
    return rc;
}

static int winobj_context_request(uint32_t op, uint32_t context_type,
                                  uint32_t thread_id, uint32_t handle,
                                  wsr_winobj_info_t *out_info,
                                  uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    winobj_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req._pad = current_owner_pid();
    req.winobj.handle = handle;
    req.winobj.type = context_type;
    req.winobj.process_id = current_owner_pid();
    req.winobj.thread_id = thread_id;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (op == WSR_OP_WINOBJ_CONTEXT_GET)
        winobj_track_raw_handle(&rep.winobj, rep.status);
    if (out_info) *out_info = rep.winobj;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_winobj_context_get(uint32_t context_type, uint32_t thread_id,
                                wsr_winobj_info_t *out_info,
                                uint32_t *out_status)
{
    uint32_t pid = current_owner_pid();
    wsr_winobj_info_t info;
    uint32_t status = WSR_STATUS_FAILED;
    int rc;

    if (winobj_ctx_cacheable(context_type)) {
        winobj_ctx_cache_lock();
        for (int i = 0; i < WSR_WINOBJ_CTX_CACHE_MAX; i++) {
            if (winobj_ctx_cache[i].valid &&
                winobj_ctx_cache[i].pid == pid &&
                winobj_ctx_cache[i].context_type == context_type &&
                winobj_ctx_cache[i].thread_id == thread_id) {
                if (out_info) *out_info = winobj_ctx_cache[i].info;
                if (out_status) *out_status = WSR_STATUS_SUCCESS;
                winobj_ctx_cache_unlock();
                return 0;
            }
        }
        winobj_ctx_cache_unlock();
    }

    rc = winobj_context_request(WSR_OP_WINOBJ_CONTEXT_GET, context_type,
                                thread_id, 0, &info, &status);
    if (out_info) *out_info = info;
    if (out_status) *out_status = status;
    if (rc == 0 && status == WSR_STATUS_SUCCESS && info.handle && winobj_ctx_cacheable(context_type)) {
        winobj_ctx_cache_lock();
        int slot = -1;
        for (int i = 0; i < WSR_WINOBJ_CTX_CACHE_MAX; i++) {
            if (winobj_ctx_cache[i].valid &&
                winobj_ctx_cache[i].pid == pid &&
                winobj_ctx_cache[i].context_type == context_type &&
                winobj_ctx_cache[i].thread_id == thread_id) {
                slot = i;
                break;
            }
            if (!winobj_ctx_cache[i].valid && slot < 0) slot = i;
        }
        if (slot < 0) slot = (int)(winobj_ctx_cache_next++ & (WSR_WINOBJ_CTX_CACHE_MAX - 1));
        winobj_ctx_cache[slot].valid = 1;
        winobj_ctx_cache[slot].pid = pid;
        winobj_ctx_cache[slot].context_type = context_type;
        winobj_ctx_cache[slot].thread_id = thread_id;
        winobj_ctx_cache[slot].info = info;
        winobj_ctx_cache_unlock();
    }
    return rc;
}

int win32srv_winobj_context_set(uint32_t context_type, uint32_t thread_id,
                                uint32_t handle,
                                wsr_winobj_info_t *out_info,
                                uint32_t *out_status)
{
    winobj_ctx_cache_invalidate();
    return winobj_context_request(WSR_OP_WINOBJ_CONTEXT_SET, context_type,
                                  thread_id, handle, out_info, out_status);
}

static void special_windows_clear_result(wsr_special_windows_info_t *out_info,
                                         uint32_t *out_status)
{
    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
}

static int special_windows_request(uint32_t op, uint32_t flags,
                                   uint32_t shell_window,
                                   uint32_t shell_listview,
                                   uint32_t progman_window,
                                   uint32_t taskman_window,
                                   uint32_t clear_window,
                                   wsr_special_windows_info_t *out_info,
                                   uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    special_windows_clear_result(out_info, out_status);
    if (!win32srv_client_ready()) return -1;

    req.op = op;
    req.special_windows.flags = flags;
    req.special_windows.shell_window = shell_window;
    req.special_windows.shell_listview = shell_listview;
    req.special_windows.progman_window = progman_window;
    req.special_windows.taskman_window = taskman_window;
    req.special_windows.clear_window = clear_window;
    if (request_reply(client, &req, &rep) < 0) return -1;
    if (out_info) *out_info = rep.special_windows;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_special_windows_get(wsr_special_windows_info_t *out_info,
                                 uint32_t *out_status)
{
    return special_windows_request(WSR_OP_SPECIAL_WINDOWS_GET, 0, 0, 0, 0, 0,
                                   0, out_info, out_status);
}

int win32srv_special_windows_set(uint32_t flags, uint32_t shell_window,
                                 uint32_t shell_listview,
                                 uint32_t progman_window,
                                 uint32_t taskman_window,
                                 wsr_special_windows_info_t *out_info,
                                 uint32_t *out_status)
{
    return special_windows_request(WSR_OP_SPECIAL_WINDOWS_SET, flags,
                                   shell_window, shell_listview,
                                   progman_window, taskman_window, 0,
                                   out_info, out_status);
}

int win32srv_special_windows_clear(uint32_t window,
                                   wsr_special_windows_info_t *out_info,
                                   uint32_t *out_status)
{
    return special_windows_request(WSR_OP_SPECIAL_WINDOWS_CLEAR, 0, 0, 0, 0,
                                   0, window, out_info, out_status);
}

void win32srv_wait_async_cancel(uint32_t req_id);
int win32srv_wait(int count, const uint32_t *handles, int wait_all, int32_t timeout_ms)
{
    wsr_client_state_t *state = current_client_state();
    uint32_t req_id = 0;
    wsr_reply_t rep = {0};
    int wait_spin_report = 0;

    if (win32srv_wait_async_begin(count, handles, wait_all, timeout_ms, &req_id) < 0)
        return WSR_WAIT_FAILED_RC;
    /* DIAG (2026-11-09): a thread issuing more than 500 server waits in 5 s polls instead of
     * blocking (Firefox main thread: PeekMessage + a zero-timeout wait, UI dead); one line
     * per window with the handle, the timeout and the caller's return addresses. */
    {
        extern uint64_t ntdll_monotonic_us(void);
        extern void myos_print(const char *str);
        extern int snprintf(char *, unsigned long long, const char *, ...);
        static unsigned int w_count, w_logged;
        static uint64_t w_start;
        uint64_t now = ntdll_monotonic_us();
        if (now - w_start >= 5000000ULL) { w_start = now; w_count = 0; }
        if (++w_count == 500 && w_logged < 40) {
            wait_spin_report = 1;
            char b[300];
            int p = 0, found = 0;
            const uint64_t *sp = (const uint64_t *)(uintptr_t)myos_arch_sp();
            w_logged++;
            p += snprintf(b + p, sizeof(b) - p, "[WAIT-SPIN] tid=%u 500 server waits in <5 s: n=%d h0=0x%x all=%d timeout=%d rets:",
                          (unsigned)state->pid, count, (unsigned)(count ? handles[0] : 0), wait_all, (int)timeout_ms);
            for (int i = 0; i < 1400 && found < 12 && p < 280; i++) {
                uint64_t v = sp[i];
                if (v >= 0x10000000ULL && v < 0x7fff0000ULL) { p += snprintf(b + p, sizeof(b) - p, " 0x%lx", (unsigned long)v); found++; }
            }
            snprintf(b + p, sizeof(b) - p, "%s", "\n");
            myos_print(b);
        }
    }
    /* DIAG: for INFINITE blocking waits, scan the caller's user stack for return
     * addresses and log them so the exact Wine/salamand call chain that blocks
     * forever can be decoded against [IMG-MAP].  Rate-limited; the threads that
     * deadlock register their (few, distinct) blocking call sites early. */
    if (timeout_ms < 0) {
        extern int snprintf(char *, unsigned long long, const char *, ...);
        static int wlog;
        if (wlog++ < 90) {
            uint64_t rsp;
            rsp = myos_arch_sp();
            char b[208];
            int p = 0;
            p += snprintf(b + p, sizeof(b) - p,
                          "[WAITER-BT] tid=%u n=%d h0=0x%x rets:",
                          (unsigned)state->pid, count,
                          (unsigned)(count ? handles[0] : 0));
            const uint64_t *sp = (const uint64_t *)(uintptr_t)rsp;
            int found = 0;
            /* Scan deep enough to get past win32srv_wait's ~3.7KB wsr_reply_t
             * local (the caller return addr sits ~470 qwords up).  Collect only
             * code addresses, skipping the immediate ntdll wait frames so the
             * higher app-level (salamand/user32/kernelbase) callers show. */
            for (int i = 0; i < 1200 && found < 9 && p < 188; i++) {
                uint64_t v = sp[i];
                if (v >= 0x10000000ULL && v < 0x7fff0000ULL) {
                    p += snprintf(b + p, sizeof(b) - p, " 0x%lx",
                                  (unsigned long)v);
                    found++;
                }
            }
            snprintf(b + p, sizeof(b) - p, "\n");
            myos_wine_debug_print(b);
        }
    }
    /* A timed wait never blocks forever on the server's answer: the server replies at the
     * deadline itself, so no reply 3 s after it means the request or the reply was lost
     * (seen on the 8-CPU Surface: Firefox's main thread sat in a 500 ms
     * MsgWaitForMultipleObjects for minutes, YouTube never finished).  Cancel the server-side
     * wait and report a timeout like the server would have; log every case. */
    if (timeout_ms >= 0) {
        extern uint64_t ntdll_monotonic_us(void);
        uint64_t start = ntdll_monotonic_us();
        uint64_t limit = ((uint64_t)timeout_ms + 3000ULL) * 1000ULL;
        for (;;) {
            int rc = recv_matching_reply(state, req_id, 0, &rep);
            if (rc < 0) return WSR_WAIT_FAILED_RC;
            if (rc == 1) break;
            uint64_t el = ntdll_monotonic_us() - start;
            if (el >= limit) {
                extern int snprintf(char *, unsigned long long, const char *, ...);
                static volatile int lost_n;
                int n = __sync_add_and_fetch(&lost_n, 1);
                if (n <= 40) {
                    char b[200];
                    snprintf(b, sizeof(b), "[WSR-LOST] tid=%u req=%u handles=%d h0=0x%x timeout=%d ms: no server reply after %u ms - cancelled, reported as timeout (#%d)\n",
                             (unsigned)state->pid, (unsigned)req_id, count, (unsigned)(count ? handles[0] : 0),
                             (int)timeout_ms, (unsigned)(el / 1000), n);
                    myos_print(b);
                }
                win32srv_wait_async_cancel(req_id);
                return WSR_WAIT_TIMEOUT_RC;
            }
            {
                int h = ensure_reply_wait_handle(state);
                uint64_t left_ms = (limit - el) / 1000ULL + 1;
                if (h > 0) myos_wait_single(h, (int)(left_ms > 1000 ? 1000 : left_ms));   /* wakes when a reply lands */
                else myos_task_sleep(1);
            }
        }
    } else {
        /* infinite wait: block as before, but say so when it lasts (diagnostics) */
        extern uint64_t ntdll_monotonic_us(void);
        uint64_t start = ntdll_monotonic_us();
        int logged = 0;
        for (;;) {
            int rc = recv_matching_reply(state, req_id, 0, &rep);
            if (rc < 0) return WSR_WAIT_FAILED_RC;
            if (rc == 1) break;
            if (!logged && ntdll_monotonic_us() - start > 30000000ULL) {
                extern int snprintf(char *, unsigned long long, const char *, ...);
                static volatile int long_n;
                if (__sync_add_and_fetch(&long_n, 1) <= 20) {
                    char b[160];
                    snprintf(b, sizeof(b), "[WSR-WAIT-LONG] tid=%u req=%u handles=%d h0=0x%x: infinite wait > 30 s\n",
                             (unsigned)state->pid, (unsigned)req_id, count, (unsigned)(count ? handles[0] : 0));
                    myos_print(b);
                }
                logged = 1;
            }
            {
                int h = ensure_reply_wait_handle(state);
                if (h > 0) myos_wait_single(h, 1000);
                else myos_task_sleep(1);
            }
        }
    }
    if (wait_spin_report) {
        extern void myos_print(const char *str);
        extern int snprintf(char *, unsigned long long, const char *, ...);
        char b[160];
        snprintf(b, sizeof(b), "[WAIT-SPIN] tid=%u h0=0x%x timeout=%d -> reply status=0x%x value=0x%llx%s",
                 (unsigned)state->pid, (unsigned)(count ? handles[0] : 0), (int)timeout_ms,
                 (unsigned)rep.status, (unsigned long long)rep.value, "\n");
        myos_print(b);
    }
    if (rep.status == WSR_STATUS_TIMEOUT) return WSR_WAIT_TIMEOUT_RC;
    if (rep.status == WSR_STATUS_FAILED || rep.status == WSR_STATUS_INVALID) return WSR_WAIT_FAILED_RC;
    return (int)rep.status;
}

int win32srv_wait_async_begin(int count, const uint32_t *handles,
                              int wait_all, int32_t timeout_ms,
                              uint32_t *out_req_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_wait_request_t *req;
    uint32_t req_id;
    size_t handles_size;
    size_t req_size;
    int rc;

    if (!win32srv_client_ready()) return -1;
    if (count < 1 || count > WSR_WAIT_MAX_HANDLES) return -1;

    handles_size = (size_t)count * sizeof(uint32_t);
    req_size = (size_t)WSR_WAIT_REQUEST_HEADER_SIZE + handles_size;
    if (req_size > WSR_MSG_MAX_PAYLOAD) return -1;

    req = (wsr_wait_request_t *)wsr_req_alloc(req_size);
    if (!req) return -1;
    req->op = WSR_OP_WAIT;
    req->req_id = alloc_req_id();
    req->count = (uint32_t)count;
    req->wait_all = wait_all ? 1u : 0u;
    req->timeout_ms = timeout_ms;
    memcpy(req->handles, handles, handles_size);
    req_id = req->req_id;

    rc = send_request_sized(state, (wsr_request_t *)req, (uint32_t)req_size);
    wsr_req_free(req);
    if (rc < 0) return -1;
    if (out_req_id) *out_req_id = req_id;
    return 0;
}

int win32srv_wait_async_poll(uint32_t req_id, int *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_reply_t rep;
    int rc = recv_matching_reply(state, req_id, 0, &rep);
    if (rc < 0) return -1;
    if (rc == 0) return 0;
    if (out_status) *out_status = (int)rep.status;
    return 1;
}

void win32srv_wait_async_cancel(uint32_t req_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};

    if (!win32srv_client_ready()) return;
    req.op = WSR_OP_CANCEL_WAIT;
    req.req_id = alloc_req_id();
    req.cancel_wait.req_id = req_id;
    (void)send_request(state, &req);
}

int win32srv_queue_get_event(uint32_t tid, uint32_t initial_signaled,
                             HANDLE *out_handle)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_GET_EVENT;
    req.queue_get_event.tid = tid;
    req.queue_get_event.initial_signaled = initial_signaled ? 1u : 0u;
    req.queue_get_event.want_kernel_handle = 1;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS || !rep.value) return -1;
    if (rep.kernel_handle) {            /* an event of the kernel in our own table: waits need no request */
        extern int ntdll_handle_protect(HANDLE handle, int on);
        ntdll_handle_protect((HANDLE)(uintptr_t)rep.kernel_handle, 1);
    }
    if (out_handle) *out_handle = rep.kernel_handle ? (HANDLE)(uintptr_t)rep.kernel_handle : wsr_handle_from_srv(rep.value);
    return 0;
}

int win32srv_queue_update(uint32_t tid, uint32_t wake_bits,
                          uint32_t changed_bits, uint32_t wake_mask,
                          uint32_t changed_mask, uint32_t event_action,
                          uint32_t changed_clear_bits)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_UPDATE;
    req.queue_update.tid = tid;
    req.queue_update.wake_bits = wake_bits;
    req.queue_update.changed_bits = changed_bits;
    req.queue_update.wake_mask = wake_mask;
    req.queue_update.changed_mask = changed_mask;
    req.queue_update.event_action = event_action;
    req.queue_update.changed_clear_bits = changed_clear_bits;

    return send_request_no_reply(state, &req);
}

int win32srv_queue_query_message_bits(uint32_t tid, uint32_t *out_bits,
                                      uint32_t *out_changed_bits)
{
    return win32srv_queue_query_message_bits_ex(tid, out_bits,
                                                out_changed_bits, NULL);
}

static void wsr_note_look(wsr_client_state_t *state, uint32_t tid, const wsr_reply_t *rep)
{
    if (tid && tid != state->pid) return;
    state->look = rep->look;
    state->look_asked = state->asked;
}

/* How does a thread's message queue look?  Nothing of the kinds clear_changed is new any more after that.  Returns 0 on success. */
int win32srv_queue_status(uint32_t tid, uint32_t clear_changed, wsr_queue_look_t *look)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    memset(look, 0, sizeof(*look));
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_QUEUE_STATUS;
    req.queue_query_bits.tid = tid;
    req.queue_query_bits.clear_changed = clear_changed;
    if (request_reply(state, &req, &rep) < 0) return -1;
    wsr_note_look(state, tid, &rep);
    if (rep.status != WSR_STATUS_SUCCESS || !rep.look.valid) return -1;
    *look = rep.look;
    return 0;
}

/* What came with the calling thread's last question about its queue: 1, and it is taken; 0 = nothing did.  asked: win32srv_queue_asked() then -
 * what the thread has asked for since may have changed the queue again. */
int win32srv_queue_look(wsr_queue_look_t *look, uint32_t *asked)
{
    wsr_client_state_t *state = current_client_state();

    if (!state || !state->look.valid) return 0;
    *look = state->look;
    *asked = state->look_asked;
    state->look.valid = 0;
    return 1;
}

/* The calling thread's number of requests that may have changed its message queue: what it knew before is not true any more when this has moved. */
const uint32_t *win32srv_queue_asked(void)
{
    wsr_client_state_t *state = current_client_state();
    return state ? &state->asked : NULL;
}

int win32srv_queue_query_message_bits_ex(uint32_t tid, uint32_t *out_bits,
                                         uint32_t *out_changed_bits,
                                         uint32_t *out_winevent_bits)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_bits) *out_bits = 0;
    if (out_changed_bits) *out_changed_bits = 0;
    if (out_winevent_bits) *out_winevent_bits = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_QUEUE_QUERY_MESSAGE_BITS;
    req.queue_query_bits.tid = tid;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_bits) *out_bits = rep.value;
    if (out_changed_bits) *out_changed_bits = rep.send_result.bits;
    if (out_winevent_bits && rep.queue_message.type == WSR_QUEUE_MSG_WINEVENT)
        *out_winevent_bits = rep.queue_message.bits;
    return 0;
}

int win32srv_queue_alloc_message_id(uint32_t *out_msg_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_msg_id) *out_msg_id = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_QUEUE_ALLOC_MESSAGE_ID;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS || !rep.value) return -1;
    if (out_msg_id) *out_msg_id = rep.value;
    return 0;
}

int win32srv_queue_alloc_hardware_id(uint32_t *out_hw_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_hw_id) *out_hw_id = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_QUEUE_ALLOC_HARDWARE_ID;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS || !rep.value) return -1;
    if (out_hw_id) *out_hw_id = rep.value;
    return 0;
}

int win32srv_queue_post_message(uint32_t tid, uint32_t win, uint32_t msg,
                                uint64_t wparam, uint64_t lparam,
                                uint32_t type, uint32_t time, uint32_t bits,
                                uint32_t *out_msg_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_POST_MESSAGE;
    req.queue_post_message.tid = tid;
    req.queue_post_message.win = win;
    req.queue_post_message.msg = msg;
    req.queue_post_message.type = type;
    req.queue_post_message.bits = bits;
    req.queue_post_message.time = time;
    req.queue_post_message.wparam = wparam;
    req.queue_post_message.lparam = lparam;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS || !rep.value) return -1;
    if (out_msg_id) *out_msg_id = rep.value;
    return 0;
}

int win32srv_queue_post_message_async(uint32_t tid, uint32_t msg_id,
                                      uint32_t win, uint32_t msg,
                                      uint64_t wparam, uint64_t lparam,
                                      uint32_t type, uint32_t time,
                                      uint32_t bits)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};

    if (!msg_id) return -1;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_POST_MESSAGE;
    req.queue_post_message.tid = tid;
    req.queue_post_message.msg_id = msg_id;
    req.queue_post_message.win = win;
    req.queue_post_message.msg = msg;
    req.queue_post_message.type = type;
    req.queue_post_message.bits = bits;
    req.queue_post_message.time = time;
    req.queue_post_message.wparam = wparam;
    req.queue_post_message.lparam = lparam;

    return send_request_no_reply(state, &req);
}

/* status: wait for the server's answer (a message for a thread: does that thread have a queue?), 0 = do not */
int win32srv_queue_post_message_info_async(uint32_t tid,
                                           const wsr_queue_message_info_t *msg, uint32_t *status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!msg) return -1;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_POST_MESSAGE;
    req.queue_post_message.tid = tid;
    req.queue_post_message.msg_id = msg->msg_id;
    req.queue_post_message.win = msg->win;
    req.queue_post_message.msg = msg->msg;
    req.queue_post_message.type = msg->type;
    req.queue_post_message.bits = msg->bits;
    req.queue_post_message.time = msg->time;
    req.queue_post_message.sender_tid = msg->sender_tid;
    req.queue_post_message.wparam = msg->wparam;
    req.queue_post_message.lparam = msg->lparam;
    req.queue_post_message.x = msg->x;
    req.queue_post_message.y = msg->y;
    req.queue_post_message.hw_id = msg->hw_id;
    req.queue_post_message.hw_size = msg->hw_size;
    req.queue_post_message.hw_info = msg->hw_info;
    req.queue_post_message.hw_flags = msg->hw_flags;
    req.queue_post_message.hw_source_device = msg->hw_source_device;
    req.queue_post_message.hw_source_origin = msg->hw_source_origin;
    req.queue_post_message.rawinput_type = msg->rawinput_type;
    req.queue_post_message.rawinput_device = msg->rawinput_device;
    req.queue_post_message.rawinput_wparam = msg->rawinput_wparam;
    req.queue_post_message.rawinput_usage = msg->rawinput_usage;

    if (!status) return send_request_no_reply(state, &req);
    if (request_reply(state, &req, &rep) < 0) return -1;
    *status = rep.status;
    return 0;
}

int win32srv_queue_post_message_payload_async(uint32_t tid,
                                              const wsr_queue_message_info_t *msg,
                                              const void *payload,
                                              uint32_t payload_size)
{
    wsr_client_state_t *state = current_client_state();
    wsr_queue_message_payload_request_t *req;
    size_t req_size;
    int rc;

    if (!msg || (payload_size && !payload)) return -1;
    if (payload_size > WSR_QUEUE_MESSAGE_MAX_PAYLOAD) return -1;
    if (!win32srv_client_ready()) return -1;

    req_size = (size_t)WSR_QUEUE_MESSAGE_PAYLOAD_REQUEST_HEADER_SIZE + payload_size;
    if (req_size > WSR_MSG_MAX_PAYLOAD) return -1;
    req = (wsr_queue_message_payload_request_t *)wsr_req_alloc(req_size);
    if (!req) return -1;

    req->op = WSR_OP_QUEUE_POST_MESSAGE_PAYLOAD;
    req->tid = tid;
    req->sender_tid = msg->sender_tid;
    req->msg_id = msg->msg_id;
    req->win = msg->win;
    req->msg = msg->msg;
    req->type = msg->type;
    req->bits = msg->bits;
    req->time = msg->time;
    req->wparam = msg->wparam;
    req->lparam = msg->lparam;
    req->x = msg->x;
    req->y = msg->y;
    req->hw_id = msg->hw_id;
    req->hw_size = msg->hw_size;
    req->hw_info = msg->hw_info;
    req->hw_flags = msg->hw_flags;
    req->hw_source_device = msg->hw_source_device;
    req->hw_source_origin = msg->hw_source_origin;
    req->rawinput_type = msg->rawinput_type;
    req->rawinput_device = msg->rawinput_device;
    req->rawinput_wparam = msg->rawinput_wparam;
    req->rawinput_usage = msg->rawinput_usage;
    req->payload_size = payload_size;
    if (payload_size)
        memcpy(req->data, payload, payload_size);

    rc = send_request_sized_no_reply(state, (wsr_request_t *)req,
                                     (uint32_t)req_size);
    wsr_req_free(req);
    return rc;
}

int win32srv_queue_post_message_payload_bulk_async(uint32_t tid,
                                                   const wsr_queue_message_info_t *msg,
                                                   const void *payload,
                                                   uint32_t payload_size)
{
    wsr_client_state_t *state = current_client_state();
    uint32_t offset = 0;

    if (!msg || (payload_size && !payload)) return -1;
    if (payload_size <= WSR_QUEUE_MESSAGE_MAX_PAYLOAD)
        return win32srv_queue_post_message_payload_async(tid, msg, payload,
                                                         payload_size);
    if (!msg->msg_id || payload_size > WSR_BULK_MAX_PAYLOAD) return -1;
    if (!win32srv_client_ready()) return -1;

    while (offset < payload_size) {
        wsr_queue_message_payload_chunk_request_t *req;
        uint32_t chunk = payload_size - offset;
        size_t req_size;
        int rc;

        if (chunk > WSR_QUEUE_MESSAGE_MAX_PAYLOAD_CHUNK)
            chunk = WSR_QUEUE_MESSAGE_MAX_PAYLOAD_CHUNK;
        req_size = (size_t)WSR_QUEUE_MESSAGE_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE + chunk;
        if (req_size > WSR_MSG_MAX_PAYLOAD) return -1;
        req = (wsr_queue_message_payload_chunk_request_t *)wsr_req_alloc(req_size);
        if (!req) return -1;

        req->op = WSR_OP_QUEUE_POST_MESSAGE_PAYLOAD_CHUNK;
        req->tid = tid;
        req->sender_tid = msg->sender_tid;
        req->msg_id = msg->msg_id;
        req->win = msg->win;
        req->msg = msg->msg;
        req->type = msg->type;
        req->bits = msg->bits;
        req->time = msg->time;
        req->wparam = msg->wparam;
        req->lparam = msg->lparam;
        req->x = msg->x;
        req->y = msg->y;
        req->hw_id = msg->hw_id;
        req->hw_size = msg->hw_size;
        req->hw_info = msg->hw_info;
        req->hw_flags = msg->hw_flags;
        req->hw_source_device = msg->hw_source_device;
        req->hw_source_origin = msg->hw_source_origin;
        req->rawinput_type = msg->rawinput_type;
        req->rawinput_device = msg->rawinput_device;
        req->rawinput_wparam = msg->rawinput_wparam;
        req->rawinput_usage = msg->rawinput_usage;
        req->total_size = payload_size;
        req->offset = offset;
        req->chunk_size = chunk;
        req->commit = (offset + chunk >= payload_size);
        memcpy(req->data, (const uint8_t *)payload + offset, chunk);

        rc = send_request_sized_no_reply(state, (wsr_request_t *)req,
                                         (uint32_t)req_size);
        wsr_req_free(req);
        if (rc < 0) return -1;
        offset += chunk;
    }

    return 0;
}

int win32srv_queue_remove_message(uint32_t tid, uint32_t msg_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!msg_id) return 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_REMOVE_MESSAGE;
    req.queue_remove_message.tid = tid;
    req.queue_remove_message.msg_id = msg_id;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_queue_remove_message_async(uint32_t tid, uint32_t msg_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};

    if (!msg_id) return 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_REMOVE_MESSAGE;
    req.queue_remove_message.tid = tid;
    req.queue_remove_message.msg_id = msg_id;

    return send_request_no_reply(state, &req);
}

int win32srv_queue_discard_message_async(uint32_t tid, uint32_t msg_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};

    if (!msg_id) return 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_REMOVE_MESSAGE;
    req.queue_remove_message.tid = tid;
    req.queue_remove_message.msg_id = msg_id;
    req.queue_remove_message.hw_id = WSR_QUEUE_REMOVE_ABORT_SEND;

    return send_request_no_reply(state, &req);
}

int win32srv_queue_remove_hardware_message(uint32_t tid, uint32_t hw_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!hw_id) return 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_REMOVE_MESSAGE;
    req.queue_remove_message.tid = tid;
    req.queue_remove_message.hw_id = hw_id;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_queue_clear_window(uint32_t tid, uint32_t win,
                                uint32_t filter_bits,
                                uint32_t *out_removed)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_removed) *out_removed = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_QUEUE_CLEAR_WINDOW;
    req.queue_clear_window.tid = tid;
    req.queue_clear_window.win = win;
    req.queue_clear_window.filter_bits = filter_bits;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_removed) *out_removed = rep.value;
    return 0;
}

int win32srv_send_result_set(uint32_t tid, uint32_t bits, uint64_t result)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SEND_RESULT_SET;
    req.send_result.tid = tid;
    req.send_result.bits = bits;
    req.send_result.result = result;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_send_result_set_payload(uint32_t tid, uint32_t bits,
                                     uint64_t result, const void *payload,
                                     uint32_t payload_size)
{
    wsr_client_state_t *state = current_client_state();
    wsr_send_result_payload_request_t *req;
    wsr_reply_t rep = {0};
    size_t req_size;
    int rc;

    if (payload_size && !payload) return -1;
    if (payload_size > WSR_SEND_RESULT_MAX_PAYLOAD) return -1;
    if (!win32srv_client_ready()) return -1;

    req_size = (size_t)WSR_SEND_RESULT_PAYLOAD_REQUEST_HEADER_SIZE + payload_size;
    if (req_size > WSR_MSG_MAX_PAYLOAD) return -1;
    req = (wsr_send_result_payload_request_t *)wsr_req_alloc(req_size);
    if (!req) return -1;

    req->op = WSR_OP_SEND_RESULT_SET_PAYLOAD;
    req->tid = tid;
    req->bits = bits;
    req->result = result;
    req->payload_size = payload_size;
    if (payload_size)
        memcpy(req->data, payload, payload_size);

    rc = request_reply_sized(state, (wsr_request_t *)req,
                             (uint32_t)req_size, &rep);
    wsr_req_free(req);
    if (rc < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_send_result_set_payload_bulk(uint32_t tid, uint32_t bits,
                                          uint64_t result,
                                          const void *payload,
                                          uint32_t payload_size)
{
    wsr_client_state_t *state = current_client_state();
    uint32_t offset = 0;

    if (payload_size <= WSR_SEND_RESULT_MAX_PAYLOAD)
        return win32srv_send_result_set_payload(tid, bits, result, payload,
                                                payload_size);
    if (!bits || !payload || payload_size > WSR_BULK_MAX_PAYLOAD) return -1;
    if (!win32srv_client_ready()) return -1;

    while (offset < payload_size) {
        wsr_send_result_payload_chunk_request_t *req;
        wsr_reply_t rep = {0};
        uint32_t chunk = payload_size - offset;
        size_t req_size;
        int rc;

        if (chunk > WSR_SEND_RESULT_MAX_PAYLOAD_CHUNK)
            chunk = WSR_SEND_RESULT_MAX_PAYLOAD_CHUNK;
        req_size = (size_t)WSR_SEND_RESULT_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE + chunk;
        if (req_size > WSR_MSG_MAX_PAYLOAD) return -1;
        req = (wsr_send_result_payload_chunk_request_t *)wsr_req_alloc(req_size);
        if (!req) return -1;

        req->op = WSR_OP_SEND_RESULT_SET_PAYLOAD_CHUNK;
        req->tid = tid;
        req->bits = bits;
        req->result = result;
        req->total_size = payload_size;
        req->offset = offset;
        req->chunk_size = chunk;
        req->commit = (offset + chunk >= payload_size);
        memcpy(req->data, (const uint8_t *)payload + offset, chunk);

        rc = request_reply_sized(state, (wsr_request_t *)req,
                                 (uint32_t)req_size, &rep);
        wsr_req_free(req);
        if (rc < 0 || rep.status != WSR_STATUS_SUCCESS) return -1;
        offset += chunk;
    }

    return 0;
}

int win32srv_send_result_get(uint32_t tid, int remove, uint32_t *out_bits,
                             uint64_t *out_result)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_bits) *out_bits = 0;
    if (out_result) *out_result = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SEND_RESULT_GET;
    req.send_result.tid = tid;
    req.send_result.remove = remove ? 1u : 0u;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_bits) *out_bits = rep.send_result.bits;
    if (out_result) *out_result = rep.send_result.result;
    return 1;
}

int win32srv_send_result_get_payload(uint32_t tid, int remove,
                                     uint32_t *out_bits,
                                     uint64_t *out_result,
                                     void *payload,
                                     uint32_t payload_capacity,
                                     uint32_t *out_payload_size,
                                     uint32_t *out_payload_copied)
{
    return win32srv_send_result_get_payload_chunk(tid, remove, 0,
                                                  out_bits, out_result,
                                                  payload, payload_capacity,
                                                  out_payload_size,
                                                  out_payload_copied);
}

int win32srv_send_result_get_payload_chunk(uint32_t tid, int remove,
                                           uint32_t payload_offset,
                                           uint32_t *out_bits,
                                           uint64_t *out_result,
                                           void *payload,
                                           uint32_t payload_capacity,
                                           uint32_t *out_payload_size,
                                           uint32_t *out_payload_copied)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    if (out_bits) *out_bits = 0;
    if (out_result) *out_result = 0;
    if (out_payload_size) *out_payload_size = 0;
    if (out_payload_copied) *out_payload_copied = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SEND_RESULT_GET;
    req.send_result.tid = tid;
    req.send_result.remove = (uint32_t)remove;          /* WSR_TAKE_* */
    req.send_result.payload_offset = payload_offset;
    req.send_result.payload_capacity = payload_capacity;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_bits) *out_bits = rep.send_result.bits;
    if (out_result) *out_result = rep.send_result.result;
    if (out_payload_size) *out_payload_size = rep.send_result.payload_size;
    copy_size = rep.send_result.payload_copied;
    if (copy_size > payload_capacity) copy_size = payload_capacity;
    if (payload && copy_size)
        memcpy(payload, rep.clipboard_data, copy_size);
    if (out_payload_copied) *out_payload_copied = copy_size;
    return 1;
}

/* The answer to the message this thread is handling, the newest that it has taken; remove: it is done with it (else ReplyMessage).  Nothing is waited for
 * unless the caller wants to be sure that the answer has arrived: a SendMessageCallback's sender may be told about it by other means. */
int win32srv_answer(uint64_t result, const void *payload, uint32_t payload_size, int remove, int sure)
{
    enum { bits = 0x8000 /* QS_SMRESULT */ };
    wsr_client_state_t *state = current_client_state();
    wsr_reply_t rep;
    uint32_t offset = 0;
    int rc;

    if (payload_size && !payload) return -1;
    if (payload_size > WSR_BULK_MAX_PAYLOAD) return -1;
    if (!win32srv_client_ready()) return -1;

    if (!payload_size) {
        wsr_request_t req = {0};

        req.op = WSR_OP_SEND_RESULT_SET;
        req.send_result.tid = WSR_ANSWER_HANDLED;
        req.send_result.bits = bits;
        req.send_result.result = result;
        req.send_result.remove = remove ? 1u : 0u;
        if (!sure) return send_request_no_reply(state, &req);
        memset(&rep, 0, sizeof(rep));
        return request_reply(state, &req, &rep) < 0 || rep.status != WSR_STATUS_SUCCESS ? -1 : 0;
    }
    if (payload_size <= WSR_SEND_RESULT_MAX_PAYLOAD) {
        uint32_t req_size = WSR_SEND_RESULT_PAYLOAD_REQUEST_HEADER_SIZE + payload_size;
        wsr_send_result_payload_request_t *req = (wsr_send_result_payload_request_t *)wsr_req_alloc(req_size);

        if (!req) return -1;
        req->op = WSR_OP_SEND_RESULT_SET_PAYLOAD;
        req->tid = WSR_ANSWER_HANDLED;
        req->bits = bits;
        req->result = result;
        req->payload_size = payload_size;
        req->remove = remove ? 1u : 0u;
        memcpy(req->data, payload, payload_size);
        rc = send_request_sized_no_reply(state, (wsr_request_t *)req, req_size);
        wsr_req_free(req);
        return rc;
    }
    while (offset < payload_size) {
        uint32_t chunk = payload_size - offset, req_size;
        wsr_send_result_payload_chunk_request_t *req;

        if (chunk > WSR_SEND_RESULT_MAX_PAYLOAD_CHUNK) chunk = WSR_SEND_RESULT_MAX_PAYLOAD_CHUNK;
        req_size = WSR_SEND_RESULT_PAYLOAD_CHUNK_REQUEST_HEADER_SIZE + chunk;
        req = (wsr_send_result_payload_chunk_request_t *)wsr_req_alloc(req_size);
        if (!req) return -1;
        req->op = WSR_OP_SEND_RESULT_SET_PAYLOAD_CHUNK;
        req->tid = WSR_ANSWER_HANDLED;
        req->bits = bits;
        req->result = result;
        req->total_size = payload_size;
        req->offset = offset;
        req->chunk_size = chunk;
        req->commit = offset + chunk >= payload_size;
        req->remove = remove ? 1u : 0u;
        memcpy(req->data, (const uint8_t *)payload + offset, chunk);
        memset(&rep, 0, sizeof(rep));
        rc = request_reply_sized(state, (wsr_request_t *)req, req_size, &rep);
        wsr_req_free(req);
        if (rc < 0 || rep.status != WSR_STATUS_SUCCESS) return -1;
        offset += chunk;
    }
    return 0;
}

int win32srv_queue_peek_message(uint32_t tid, uint32_t msg_id, uint32_t win,
                                uint32_t first, uint32_t last,
                                uint32_t filter_bits, int remove,
                                uint32_t *out_msg_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_msg_id) *out_msg_id = 0;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_PEEK_MESSAGE;
    req.queue_peek_message.tid = tid;
    req.queue_peek_message.msg_id = msg_id;
    req.queue_peek_message.win = win;
    req.queue_peek_message.first = first;
    req.queue_peek_message.last = last;
    req.queue_peek_message.filter_bits = filter_bits;
    req.queue_peek_message.remove = remove ? 1u : 0u;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    if (rep.status != WSR_STATUS_SUCCESS || !rep.value) return -1;
    if (out_msg_id) *out_msg_id = rep.value;
    return 1;
}

int win32srv_queue_peek_message_data(uint32_t tid, uint32_t msg_id,
                                     uint32_t win,
                                     uint32_t first, uint32_t last,
                                     uint32_t filter_bits, int remove,
                                     wsr_queue_message_info_t *out_msg)
{
    return win32srv_queue_peek_message_data_ex(tid, msg_id, win, first, last,
                                               filter_bits, remove, 0,
                                               out_msg);
}

int win32srv_queue_peek_message_data_ex(uint32_t tid, uint32_t msg_id,
                                        uint32_t win,
                                        uint32_t first, uint32_t last,
                                        uint32_t filter_bits, int remove,
                                        uint32_t skip_hw_id,
                                        wsr_queue_message_info_t *out_msg)
{
    return win32srv_queue_peek_message_payload_ex(tid, msg_id, win, first, last,
                                                  filter_bits, remove,
                                                  skip_hw_id, out_msg,
                                                  NULL, 0);
}

/* Status of the last queue peek reply (per thread would be nicer; the shim
 * reads it right after a failed peek on the same thread). */
static volatile uint32_t queue_peek_last_status;

uint32_t win32srv_queue_peek_last_status(void)
{
    return queue_peek_last_status;
}

int win32srv_class_defaults_set(uint32_t atom, int32_t offset, uint32_t size,
                                uint64_t new_value, uint32_t *out_status)
{
    wsr_client_state_t *client = current_client_state();
    wsr_request_t req;
    wsr_reply_t rep = {0};

    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!atom || !(size == 1 || size == 2 || size == 4 || size == 8)) {
        if (out_status) *out_status = WSR_STATUS_INVALID_PARAMETER;
        return 0;
    }
    if (!win32srv_client_ready()) return -1;

    memset(&req, 0, sizeof(req));
    req.op = WSR_OP_CLASS_INFO_SET;
    req.class_info.window = 0;          /* window 0 + atom: class defaults by atom */
    req.class_info.atom = atom;
    req.class_info.offset = offset;
    req.class_info.size = size;
    req.class_info.new_info = new_value;
    if (request_reply(client, &req, &rep) < 0)
        return -1;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_queue_peek_message_payload_ex(uint32_t tid, uint32_t msg_id,
                                           uint32_t win,
                                           uint32_t first, uint32_t last,
                                           uint32_t filter_bits, int remove,
                                           uint32_t skip_hw_id,
                                           wsr_queue_message_info_t *out_msg,
                                           void *payload,
                                           uint32_t payload_capacity)
{
    return win32srv_queue_fetch(tid, msg_id, win, first, last, filter_bits, remove, skip_hw_id, 0, out_msg, payload, payload_capacity);
}

/* clear_changed: these kinds have been looked at with it */
int win32srv_queue_fetch(uint32_t tid, uint32_t msg_id, uint32_t win, uint32_t first, uint32_t last, uint32_t filter_bits, int remove,
                         uint32_t skip_hw_id, uint32_t clear_changed, wsr_queue_message_info_t *out_msg, void *payload, uint32_t payload_capacity)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    if (out_msg) memset(out_msg, 0, sizeof(*out_msg));
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_QUEUE_PEEK_MESSAGE;
    req.queue_peek_message.tid = tid;
    req.queue_peek_message.msg_id = msg_id;
    req.queue_peek_message.win = win;
    req.queue_peek_message.first = first;
    req.queue_peek_message.last = last;
    req.queue_peek_message.filter_bits = filter_bits;
    req.queue_peek_message.remove = remove ? 1u : 0u;
    req.queue_peek_message.skip_hw_id = skip_hw_id;
    req.queue_peek_message.payload_capacity = payload_capacity;
    req.queue_peek_message.clear_changed = clear_changed;

    if (request_reply(state, &req, &rep) < 0) return -1;
    wsr_note_look(state, tid, &rep);
    queue_peek_last_status = rep.status;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    if (rep.status != WSR_STATUS_SUCCESS &&
        rep.status != WSR_STATUS_BUFFER_OVERFLOW)
        return -1;
    if (!rep.queue_message.msg_id) return -1;
    if (out_msg) *out_msg = rep.queue_message;
    copy_size = rep.queue_message.payload_copied;
    if (copy_size > payload_capacity) copy_size = payload_capacity;
    if (payload && copy_size)
        memcpy(payload, rep.clipboard_data, copy_size);
    return (rep.status == WSR_STATUS_BUFFER_OVERFLOW) ? 2 : 1;
}

int win32srv_queue_message_get_payload(uint32_t tid, uint32_t msg_id,
                                       uint32_t offset, void *payload,
                                       uint32_t payload_capacity,
                                       uint32_t *out_payload_size,
                                       uint32_t *out_payload_copied)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};
    uint32_t copy_size;

    if (out_payload_size) *out_payload_size = 0;
    if (out_payload_copied) *out_payload_copied = 0;
    if (!msg_id) return -1;
    if (payload_capacity && !payload) return -1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_QUEUE_MESSAGE_GET_PAYLOAD;
    req.queue_payload.tid = tid;
    req.queue_payload.msg_id = msg_id;
    req.queue_payload.offset = offset;
    req.queue_payload.capacity = payload_capacity;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_payload_size) *out_payload_size = rep.queue_message.payload_size;
    copy_size = rep.queue_message.payload_copied;
    if (copy_size > payload_capacity) copy_size = payload_capacity;
    if (payload && copy_size)
        memcpy(payload, rep.clipboard_data, copy_size);
    if (out_payload_copied) *out_payload_copied = copy_size;
    return 1;
}

/* the input state of a thread (0 = the caller's) */
int win32srv_input_get_state(uint32_t tid, wsr_input_state_t *out_state)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_state) memset(out_state, 0, sizeof(*out_state));
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_INPUT_GET_STATE;
    req.input_state.tid = tid;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_state) *out_state = rep.input_state;
    return 0;
}

/* -1: no server; *status says what it thinks of it */
int win32srv_input_set_state(uint32_t mask, const wsr_input_state_t *new_state,
                             wsr_input_state_t *previous_state, uint32_t *status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (previous_state) memset(previous_state, 0, sizeof(*previous_state));
    if (!new_state) return -1;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_INPUT_SET_STATE;
    req.input_state.mask = mask;
    req.input_state.state = *new_state;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (status) *status = rep.status;
    if (previous_state) *previous_state = rep.input_state;
    return 0;
}

/* the shared object of a thread's message queue: the server shows its input state there from now on */
int win32srv_input_show_in(uint32_t tid, uint32_t object)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_INPUT_SET_STATE;
    req.input_state.mask = WSR_INPUT_SHOWN_IN;
    req.input_state.tid = tid;
    req.input_state.object = object;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return rep.status == WSR_STATUS_SUCCESS ? 0 : -1;
}

int win32srv_thread_input_attach(uint32_t tid_from, uint32_t tid_to,
                                 uint32_t attach,
                                 wsr_thread_input_info_t *out_info,
                                 uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_THREAD_INPUT_ATTACH;
    req.thread_input.tid_from = tid_from;
    req.thread_input.tid_to = tid_to;
    req.thread_input.attach = attach ? 1u : 0u;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_status) *out_status = rep.status;
    if (out_info) *out_info = rep.thread_input;
    return 0;
}

int win32srv_mouse_dblclk_classify(uint32_t window, uint32_t msg,
                                   uint64_t wparam, uint32_t time,
                                   int32_t x, int32_t y, uint32_t flags,
                                   uint32_t *out_msg)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_msg) *out_msg = msg;
    if (!win32srv_client_ready()) return -1;
    req.op = WSR_OP_MOUSE_DBLCLK_CLASSIFY;
    req.mouse_dblclk.window = window;
    req.mouse_dblclk.msg = msg;
    req.mouse_dblclk.flags = flags;
    req.mouse_dblclk.time = time;
    req.mouse_dblclk.wparam = wparam;
    req.mouse_dblclk.x = x;
    req.mouse_dblclk.y = y;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_msg) *out_msg = rep.value;
    return 0;
}

int win32srv_mouse_message_transform(uint32_t window, uint32_t msg,
                                     uint64_t wparam, int32_t hittest,
                                     int32_t x, int32_t y, uint32_t flags,
                                     uint32_t *out_msg,
                                     uint64_t *out_wparam,
                                     uint64_t *out_lparam)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_msg) *out_msg = msg;
    if (out_wparam) *out_wparam = wparam;
    if (out_lparam) *out_lparam = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_MOUSE_MESSAGE_TRANSFORM;
    req.mouse_transform.window = window;
    req.mouse_transform.msg = msg;
    req.mouse_transform.flags = flags;
    req.mouse_transform.wparam = wparam;
    req.mouse_transform.hittest = hittest;
    req.mouse_transform.x = x;
    req.mouse_transform.y = y;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_msg) *out_msg = rep.mouse_transform.msg;
    if (out_wparam) *out_wparam = rep.mouse_transform.wparam;
    if (out_lparam) *out_lparam = rep.mouse_transform.lparam;
    return 0;
}

int win32srv_mouse_activate_prepare(uint32_t window, uint32_t msg,
                                    int32_t hittest,
                                    wsr_mouse_activate_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_MOUSE_ACTIVATE_PREPARE;
    req.mouse_activate.window = window;
    req.mouse_activate.msg = msg;
    req.mouse_activate.hittest = hittest;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.mouse_activate;
    return 0;
}

int win32srv_mouse_setcursor_prepare(uint32_t window, uint32_t msg,
                                     int32_t hittest,
                                     wsr_mouse_setcursor_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_MOUSE_SETCURSOR_PREPARE;
    req.mouse_setcursor.window = window;
    req.mouse_setcursor.msg = msg;
    req.mouse_setcursor.hittest = hittest;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.mouse_setcursor;
    return 0;
}

int win32srv_timer_set(uint32_t tid, uint32_t win, uint32_t msg,
                       uint64_t id, uint32_t rate_ms, uint64_t callback,
                       uint32_t bits, uint64_t *out_id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_id) *out_id = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_TIMER_SET;
    req.timer_set.tid = tid;
    req.timer_set.win = win;
    req.timer_set.msg = msg;
    req.timer_set.rate_ms = rate_ms;
    req.timer_set.bits = bits;
    req.timer_set.id = id;
    req.timer_set.callback = callback;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_id) *out_id = rep.timer.id ? rep.timer.id : (uint64_t)rep.value;
    return 0;
}

int win32srv_timer_kill(uint32_t tid, uint32_t win, uint32_t msg,
                        uint64_t id)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_TIMER_KILL;
    req.timer_kill.tid = tid;
    req.timer_kill.win = win;
    req.timer_kill.msg = msg;
    req.timer_kill.id = id;

    if (request_reply(state, &req, &rep) < 0) return -1;
    return (rep.status == WSR_STATUS_SUCCESS) ? 0 : 1;
}

int win32srv_timer_clear_window(uint32_t tid, uint32_t win,
                                uint32_t *out_removed)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_removed) *out_removed = 0;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_TIMER_CLEAR_WINDOW;
    req.timer_clear_window.tid = tid;
    req.timer_clear_window.win = win;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_removed) *out_removed = rep.value;
    return 0;
}

int win32srv_timer_query(uint32_t tid, uint32_t bits,
                         uint32_t *out_bits, uint32_t *out_next_timeout_ms)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_bits) *out_bits = 0;
    if (out_next_timeout_ms) *out_next_timeout_ms = 0xffffffffu;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_TIMER_QUERY;
    req.timer_query.tid = tid;
    req.timer_query.bits = bits;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_bits) *out_bits = rep.timer.bits;
    if (out_next_timeout_ms) *out_next_timeout_ms = rep.timer.next_timeout_ms;
    if (rep.status == WSR_STATUS_SUCCESS) return 1;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    return -1;
}

int win32srv_timer_peek(uint32_t tid, uint32_t win, uint32_t first,
                        uint32_t last, int remove, uint32_t clear_changed,
                        wsr_timer_info_t *out_timer,
                        uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_timer) memset(out_timer, 0, sizeof(*out_timer));
    if (out_status) *out_status = STATUS_NOT_IMPLEMENTED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_TIMER_PEEK;
    req.timer_peek.tid = tid;
    req.timer_peek.win = win;
    req.timer_peek.first = first;
    req.timer_peek.last = last;
    req.timer_peek.remove = remove ? 1u : 0u;
    req.timer_peek.clear_changed = clear_changed;

    if (request_reply(state, &req, &rep) < 0) return -1;
    wsr_note_look(state, tid, &rep);
    if (out_timer) *out_timer = rep.timer;
    if (out_status) *out_status = rep.status;
    if (rep.status == WSR_STATUS_SUCCESS) return 1;
    if (rep.status == WSR_STATUS_TIMEOUT) return 0;
    return -1;
}

int win32srv_session_open(wsr_session_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SESSION_OPEN;
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.session;
    return 0;
}

int win32srv_session_alloc_handle(uint32_t type, uint32_t tid, uint32_t pid,
                                  wsr_session_info_t *out_info)
{
    return win32srv_session_alloc_handle_range(type, tid, pid, 1, out_info);
}

int win32srv_session_alloc_handle_access(uint32_t type, uint32_t tid,
                                         uint32_t pid, uint32_t access_mask,
                                         wsr_session_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SESSION_ALLOC_HANDLE;
    req.session_alloc_handle.type = type;
    req.session_alloc_handle.tid = tid;
    req.session_alloc_handle.pid = pid;
    req.session_alloc_handle.count = 1;
    req.session_alloc_handle.access_mask = access_mask;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.session;
    return 0;
}

int win32srv_session_alloc_handle_range(uint32_t type, uint32_t tid,
                                        uint32_t pid, uint32_t count,
                                        wsr_session_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!count) count = 1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SESSION_ALLOC_HANDLE;
    req.session_alloc_handle.type = type;
    req.session_alloc_handle.tid = tid;
    req.session_alloc_handle.pid = pid;
    req.session_alloc_handle.count = count;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.session;
    return 0;
}

int win32srv_session_alloc_object(wsr_session_info_t *out_info)
{
    return win32srv_session_alloc_object_range(1, out_info);
}

int win32srv_session_alloc_object_range(uint32_t count,
                                        wsr_session_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!count) count = 1;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SESSION_ALLOC_OBJECT;
    req.session_alloc_object.count = count;
    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.session;
    return 0;
}

int win32srv_session_set_entry(uint32_t index, uint32_t type,
                               uint32_t generation, uint32_t tid,
                               uint32_t pid, uint64_t offset, uint64_t id,
                               wsr_session_info_t *out_info)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_info) memset(out_info, 0, sizeof(*out_info));
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SESSION_SET_ENTRY;
    req.session_set_entry.index = index;
    req.session_set_entry.type = type;
    req.session_set_entry.generation = generation;
    req.session_set_entry.tid = tid;
    req.session_set_entry.pid = pid;
    req.session_set_entry.offset = offset;
    req.session_set_entry.id = id;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (rep.status != WSR_STATUS_SUCCESS) return -1;
    if (out_info) *out_info = rep.session;
    return 0;
}

int win32srv_session_invalidate_typed(uint32_t index, uint32_t generation,
                                      uint32_t type)
{
    uint32_t status = WSR_STATUS_FAILED;

    if (win32srv_session_invalidate_typed_status(index, generation, type,
                                                 &status) < 0)
        return -1;
    return (status == WSR_STATUS_SUCCESS) ? 0 : -1;
}

int win32srv_session_invalidate_typed_status(uint32_t index,
                                             uint32_t generation,
                                             uint32_t type,
                                             uint32_t *out_status)
{
    wsr_client_state_t *state = current_client_state();
    wsr_request_t req = {0};
    wsr_reply_t rep = {0};

    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (!win32srv_client_ready()) return -1;

    req.op = WSR_OP_SESSION_INVALIDATE;
    req.session_invalidate.index = index;
    req.session_invalidate.generation = generation;
    req.session_invalidate.type = type;

    if (request_reply(state, &req, &rep) < 0) return -1;
    if (out_status) *out_status = rep.status;
    return 0;
}

int win32srv_session_invalidate(uint32_t index, uint32_t generation)
{
    return win32srv_session_invalidate_typed(index, generation, 0);
}
