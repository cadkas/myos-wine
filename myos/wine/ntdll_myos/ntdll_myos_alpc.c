/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_alpc.c - the system's message ports (NtAlpc...) inside one program.
 *
 * A server's port has a name.  Who connects to it gets a port of its own, and the server gets a "side" for each of them; messages to the server all arrive at the port with the name, messages to a
 * caller at the caller's.  The Windows App SDK (WinUI 3: WhatsApp and many programs of the Store) lets its threads talk with each other this way, so the ports live in the program's memory: a name
 * of another program is not found (c0000034), as on Windows when nobody has made it.
 *
 * Every answer here was measured on Windows 11 with build/apptest/apps/alpc.c (alpc.expected.txt).  What is easily got wrong:
 *  - A port with the flag "waitable" never waits in a call: nothing there = c0000001 at once, whatever the time limit.  Its handle counts: +1 for each message, a successful wait takes one, a call
 *    that fetches a message takes none.  Every other port's handle is always signalled, and a call waits.  The server's side is of the second kind, whatever flags it was made with.
 *  - A message that was sent without flag 0x10000 can be answered under its number and lives until then; the one who fetches the answer may answer that again.
 *  - Hanging up turns messages nobody has read into "cancelled" ones (type c, no data) where they are.  Closing does that, too, sends type 5 and gives the caller his open questions back (type c),
 *    which are fetched after everything else. */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"

#ifndef __stdcall
#define __stdcall __attribute__((stdcall))
#endif

#define ST(x) ((NTSTATUS)0x##x##L)
#define NOTHING_THERE      ST(C0000001)
#define WRONG_CLASS        ST(C0000003)
#define WRONG_LENGTH       ST(C0000004)
#define WRONG_HANDLE       ST(C0000008)
#define WRONG_VALUE        ST(C000000D)
#define NO_ROOM            ST(C0000017)
#define NOT_YOURS          ST(C0000022)
#define BUFFER_SMALL       ST(C0000023)
#define WRONG_KIND         ST(C0000024)
#define NO_SUCH_NAME       ST(C0000034)
#define NAME_TAKEN         ST(C0000035)
#define TOO_LONG           ST(C000002F)
#define HUNG_UP            ST(C0000037)
#define WAS_REFUSED        ST(C0000041)
#define NO_SUCH_CALLER     ST(C000021F)
#define PORT_IS_CLOSED     ST(C0000700)
#define ANSWER_LOST        ST(C0000701)
#define NO_SUCH_MESSAGE    ST(C0000702)
#define CALL_CANCELLED     ST(C0000703)
#define NOT_ACCEPTED_YET   ST(C0000707)
#define TIME_IS_UP         ST(00000102)

typedef struct { USHORT dlen, tlen, type, info; ULONG_PTR pid, tid; ULONG id, pad; ULONG_PTR callback; } head_t;                                      /* PORT_MESSAGE */
typedef struct { ULONG flags, qos[3]; size_t longest, band, pool, sect, view, total; ULONG dup, res; } pattr_t;                                      /* ALPC_PORT_ATTRIBUTES */
typedef struct { ULONG allocated, valid; } mattr_t;                                                                                                 /* ALPC_MESSAGE_ATTRIBUTES */
typedef struct { PVOID port, msg; ULONG seq, id, callback; } ctx_t;                                                                                  /* ALPC_CONTEXT_ATTR */
typedef struct { ULONG flags; HANDLE h; ULONG type; ACCESS_MASK access; } hattr_t;                                                                  /* ALPC_HANDLE_ATTR */
typedef struct { PVOID debug; LONG count, depth; HANDLE owner, sem; ULONG_PTR spin; } crit_t;                                                       /* RTL_CRITICAL_SECTION */

#define A_SECURE  0x80000000u      /* the receiver may act in the sender's name */
#define A_CONTEXT 0x20000000u
#define A_HANDLE  0x10000000u
#define F_ANSWER  0x00000001u      /* the message answers another one */
#define F_LAST    0x00010000u      /* nobody is going to answer it */
#define F_WAIT    0x00020000u      /* wait for the answer */
#define P_REQUESTS 0x00020000u
#define P_WAITABLE 0x00040000u
#define T_MORE    0x2000u          /* "may be answered" */
#define LONGEST   0xFFFFu
#define TO_SERVER 0
#define TO_CALLER 1

extern NTSTATUS __stdcall RtlEnterCriticalSection(crit_t *);
extern NTSTATUS __stdcall RtlLeaveCriticalSection(crit_t *);
extern PVOID __stdcall RtlAllocateHeap(HANDLE, ULONG, size_t);
extern UCHAR __stdcall RtlFreeHeap(HANDLE, ULONG, PVOID);
extern HANDLE __stdcall RtlGetProcessHeap(void);
extern NTSTATUS __stdcall RtlWaitOnAddress(const void *, const void *, size_t, const LARGE_INTEGER *);
extern void __stdcall RtlWakeAddressAll(const void *);
extern WCHAR __stdcall RtlUpcaseUnicodeChar(WCHAR);
extern NTSTATUS __stdcall NtCreateSemaphore(HANDLE *, ACCESS_MASK, PVOID, LONG, LONG);
extern NTSTATUS __stdcall NtReleaseSemaphore(HANDLE, ULONG, ULONG *);
extern NTSTATUS __stdcall NtCreateEvent(HANDLE *, ACCESS_MASK, PVOID, ULONG, UCHAR);
extern NTSTATUS __stdcall NtClose(HANDLE);
extern NTSTATUS __stdcall NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, ACCESS_MASK, ULONG, ULONG);
extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
extern NTSTATUS __stdcall NtQueryPerformanceCounter(LARGE_INTEGER *, LARGE_INTEGER *);
extern NTSTATUS __stdcall NtQuerySystemTime(LARGE_INTEGER *);
extern NTSTATUS __stdcall NtOpenProcess(HANDLE *, ACCESS_MASK, const void *, const void *);
extern NTSTATUS __stdcall NtOpenThread(HANDLE *, ACCESS_MASK, const void *, const void *);
extern NTSTATUS __stdcall NtOpenProcessToken(HANDLE, ACCESS_MASK, HANDLE *);
extern NTSTATUS __stdcall NtQueryInformationToken(HANDLE, ULONG, PVOID, ULONG, ULONG *);
extern NTSTATUS __stdcall NtQueryObject(HANDLE, ULONG, PVOID, ULONG, ULONG *);
extern void * __stdcall AlpcGetMessageAttribute(void *, ULONG);
extern NTSTATUS __stdcall RtlImpersonateSelf(ULONG);
extern NTSTATUS __stdcall NtImpersonateAnonymousToken(HANDLE);
#define ME ((HANDLE)(intptr_t)-1)

enum { SERVER, CALLER, SIDE };                  /* the port with the name, a caller's port, the server's side of one connection */
enum { ASKED, OPEN, REFUSED, OVER };            /* a connection */
enum { QUEUED, HELD };                          /* a message: waits at its port; was fetched and may be answered */

struct conn;
struct sleeper { LONG done; NTSTATUS st; struct msg *m; };      /* a thread that waits for the answer to its question, or for its call to be accepted; m = first the question, then the answer */
struct msg {
    struct msg *next, *same;                    /* in a queue; under the same hash */
    struct conn *conn;                          /* NULL: from the server's port to itself */
    struct sleeper *asker;                      /* who waits for the answer */
    ULONG id, shown, callback, seq;             /* its own number; the one that is told: a notice has that of the question */
    USHORT type, dlen;
    UCHAR by, to, state, returned;              /* by: whose question it was at first; to: who has it now or gets it */
    UCHAR secure; ULONG level;                  /* came with a security attribute: how far one may act for the sender */
    ULONG_PTR pid, tid;
    PVOID ctx[2];                               /* the word each side has given it */
    HANDLE h; ULONG htype; ACCESS_MASK haccess; /* a handle that travels with it */
    char *data;
};
struct queue { struct msg *first, *last; };
struct port {
    int refs, handles, kind, closed;
    ULONG flags, level; size_t longest;
    HANDLE signal, first;                       /* our own handle to what its owners wait for; the one its maker got */
    struct conn *conn;                          /* of a caller's port or a server's side */
    struct conn *conns;                         /* of a server's port: all of them */
    struct queue in, back;                      /* messages; questions that come back without an answer */
    LONG news;                                  /* +1 with each: the word threads sleep on that wait inside a call */
    HANDLE done; ULONG_PTR key;                 /* a completion port that is told of each message */
    WCHAR *name; unsigned chars;
    struct port *next;                          /* all ports with a name */
};
struct conn {
    int refs, state, taken;
    struct port *server, *caller, *side;        /* NULL when it is closed */
    struct conn *next;                          /* of the same server */
    struct msg *call;                           /* the wish to connect, until it is accepted */
    struct sleeper *asker;                      /* the caller's thread, when it waits for that */
    ULONG seq[2]; size_t longest;
    PVOID ctx;                                  /* the server's word for this caller */
};
struct known { struct known *next; HANDLE h; struct port *p; };

static crit_t lock = { 0, -1, 0, 0, 0, 0 };
static struct known *handles[64];
static struct msg *numbers[256];
static struct port *named;
static volatile LONG open_handles;
static ULONG last_id, last_call;

#define ENTER() RtlEnterCriticalSection(&lock)
#define LEAVE() RtlLeaveCriticalSection(&lock)

static void *make(size_t n) { return RtlAllocateHeap(RtlGetProcessHeap(), 8 /* zeroed */, n); }
static void drop(void *p) { if (p) RtlFreeHeap(RtlGetProcessHeap(), 0, p); }

/* ---- time ---- */
typedef struct { int limited; int64_t end; } limit_t;           /* in 100 ns of the clock that only goes forward */
static int64_t now(void) { LARGE_INTEGER c, f; c.QuadPart = 0; f.QuadPart = 10000000; NtQueryPerformanceCounter(&c, &f); return f.QuadPart == 10000000 ? c.QuadPart : (int64_t)((double)c.QuadPart * 1e7 / (double)f.QuadPart); }
static limit_t limit_of(const LARGE_INTEGER *t)
{
    limit_t l = { 0, 0 };
    if (!t) return l;
    l.limited = 1;
    if (t->QuadPart <= 0) l.end = t->QuadPart < -(1LL << 60) ? INT64_MAX : now() - t->QuadPart;
    else { LARGE_INTEGER d; NtQuerySystemTime(&d); l.end = now() + (t->QuadPart > d.QuadPart ? t->QuadPart - d.QuadPart : 0); }
    return l;
}
/* Sleeps while *word is what it was; the lock is given away meanwhile.  0 = the time is up. */
static int sleep_on(LONG *word, LONG was, const limit_t *l)
{
    LARGE_INTEGER t;
    if (l->limited) { int64_t left = l->end - now(); if (left <= 0) return 0; t.QuadPart = -left; }
    LEAVE();
    RtlWaitOnAddress(word, &was, sizeof(LONG), l->limited ? &t : NULL);
    ENTER();
    return 1;
}

/* ---- messages ---- */
static struct msg *msg_find(ULONG id) { struct msg *m = numbers[id & 255]; while (m && m->id != id) m = m->same; return m; }
static struct msg *msg_make(const void *data, size_t n)
{
    struct msg *m = make(sizeof(*m));
    if (!m) return NULL;
    if (n && !(m->data = make(n))) { drop(m); return NULL; }
    if (n) memcpy(m->data, data, n);
    m->dlen = (USHORT)n;
    do { if (!++last_id) last_id = 1; } while (msg_find(last_id));
    if (!++last_call) last_call = 1;
    m->id = m->shown = last_id; m->callback = last_call;
    m->same = numbers[m->id & 255]; numbers[m->id & 255] = m;
    return m;
}
static void conn_drop(struct conn *c) { if (c && --c->refs == 0) drop(c); }
static void msg_empty(struct msg *m) { HANDLE h = m->h; m->h = 0; drop(m->data); m->data = NULL; m->dlen = 0; if (h) NtClose(h); }
static void msg_free(struct msg *m)
{
    struct msg **p = &numbers[m->id & 255];
    while (*p && *p != m) p = &(*p)->same;
    if (*p) *p = m->same;
    if (m->asker && m->asker->m == m) m->asker->m = NULL;
    msg_empty(m);
    if (m->conn && m->conn->call == m) m->conn->call = NULL;
    conn_drop(m->conn);
    drop(m);
}
static void msg_of(struct msg *m, struct conn *c) { m->conn = c; c->refs++; }
static void enqueue(struct queue *q, struct msg *m) { m->next = NULL; m->state = QUEUED; if (q->last) q->last->next = m; else q->first = m; q->last = m; }
static void unqueue(struct queue *q, struct msg *m)
{
    struct msg **p = &q->first, *before = NULL;
    while (*p && *p != m) { before = *p; p = &(*p)->next; }
    if (*p) { *p = m->next; if (q->last == m) q->last = before; }
    m->next = NULL;
}
/* One more message at the port: whoever waits for its handle, sleeps in a call or listens at a completion port hears of it. */
static void ring(struct port *p)
{
    p->news++;
    if (p->flags & P_WAITABLE) NtReleaseSemaphore(p->signal, 1, NULL);
    RtlWakeAddressAll(&p->news);
    if (p->done) NtSetIoCompletion(p->done, p->key, 0, 0, 0);
}
static struct port *port_at(struct conn *c, int to) { return to == TO_CALLER ? c->caller : c->server; }
static void deliver(struct msg *m, struct port *p) { enqueue(&p->in, m); ring(p); }
/* the thread that waits for this one goes on */
static void wake(struct sleeper *s, NTSTATUS st, struct msg *m) { s->st = st; s->m = m; s->done = 1; RtlWakeAddressAll(&s->done); }

/* ---- ports ---- */
static void port_drop(struct port *p) { if (--p->refs == 0) { NtClose(p->signal); drop(p->name); drop(p); } }
static struct known **known_at(HANDLE h) { struct known **k = &handles[((ULONG_PTR)h >> 2) & 63]; while (*k && (*k)->h != h) k = &(*k)->next; return k; }
static struct port *port_of(HANDLE h) { struct known *k = *known_at(myos_nth_canon(h)); return k ? k->p : NULL; }

/* a handle more for this port; 0 = no room */
static int port_known(struct port *p, HANDLE h)
{
    struct known *k = make(sizeof(*k)), **at;
    if (!k) return 0;
    k->h = myos_nth_canon(h); k->p = p; p->handles++; p->refs++;
    at = &handles[((ULONG_PTR)k->h >> 2) & 63]; k->next = *at; *at = k;
    __sync_fetch_and_add(&open_handles, 1);
    return 1;
}
static NTSTATUS port_make(struct port **out, HANDLE *h, int kind, ULONG flags, size_t longest)
{
    struct port *p = make(sizeof(*p)); NTSTATUS st;
    if (!p) return NO_ROOM;
    p->kind = kind; p->flags = kind == SIDE ? flags & ~P_REQUESTS : flags; p->longest = longest; p->refs = 1;
    if ((flags & P_WAITABLE) && kind != SIDE) st = NtCreateSemaphore(&p->signal, 0x1F0003, NULL, 0, 0x7FFFFFFF);
    else st = NtCreateEvent(&p->signal, 0x1F0003, NULL, 0 /* stays set */, 1);
    if (st < 0) { drop(p); return st; }
    st = NtDuplicateObject(ME, p->signal, ME, h, 0, 0, 2 /* same access */);
    if (st >= 0 && !port_known(p, *h)) { NtClose(*h); st = NO_ROOM; }
    if (st < 0) { *h = 0; port_drop(p); return st; }
    p->first = *h;
    p->refs--;                                  /* only its handle holds it now */
    *out = p;
    return 0;
}
static void empty_queue(struct queue *q) { struct msg *m; while ((m = q->first)) { unqueue(q, m); msg_free(m); } }
static void cancelled(struct msg *m) { msg_empty(m); m->type = 12; }

/* what nobody has read yet at this port of this connection becomes "cancelled", where it is */
static void cancel_unread(struct port *p, struct conn *c)
{
    struct msg *m;
    if (p) for (m = p->in.first; m; m = m->next) if (m->conn == c && m->type != 5) cancelled(m);
}
/* The questions one side has asked and the other one holds, when he who asked goes.  He gets them back - "cancelled", read after everything else - if he has only hung up (tell);
 * the other one's answer comes too late from now on. */
static void own_questions(struct conn *c, int by, int tell)
{
    struct port *p = port_at(c, by); struct msg *m, *n; int i;
    for (i = 0; i < 256; i++) for (m = numbers[i]; m; m = m->same) {
        if (m->conn != c || m->by != by || m->to == by || m->state != HELD || m->returned || m == c->call) continue;
        m->returned = 1;
        if (m->asker) { wake(m->asker, ANSWER_LOST, NULL); m->asker = NULL; continue; }
        if (!p) continue;
        if (tell && (n = msg_make(NULL, 0))) {
            msg_of(n, c); n->shown = m->shown; n->callback = m->callback; n->pid = m->pid; n->tid = m->tid; n->ctx[by] = m->ctx[by];
            n->by = n->to = (UCHAR)by; n->type = 12; n->returned = 1; n->seq = ++c->seq[by]; enqueue(&p->back, n);
        }
        if (tell || by == TO_SERVER) ring(p);
    }
}
static void hang_up(struct conn *c, int by)
{
    if (c->state != OPEN) return;
    c->state = OVER;
    cancel_unread(c->server, c);
    cancel_unread(c->caller, c);
    own_questions(c, by, 1);
}
/* "the other one has closed": 8 bytes, the time */
static void tell_closed(struct conn *c, int to)
{
    struct port *p = port_at(c, to); LARGE_INTEGER t; struct msg *m;
    if (!p || (to == TO_SERVER && !c->side)) return;
    NtQuerySystemTime(&t);
    if (!(m = msg_make(&t, sizeof(t)))) return;
    msg_of(m, c); m->by = (UCHAR)!to; m->to = (UCHAR)to; m->type = 5; m->seq = ++c->seq[to];
    deliver(m, p);
}
/* The questions of the other side that he who closes has fetched and will never answer: back to who asked, or an end to his wait. */
static void give_back(struct conn *c, int holder)
{
    struct port *p = port_at(c, !holder); struct msg *m; int i;
    for (i = 0; i < 256; i++) for (m = numbers[i]; m; m = m->same)
        if (m->conn == c && m->by != holder && m->to == holder && !m->returned && m != c->call && (m->state == HELD || m->asker)) {
            m->returned = 1;
            if (m->asker) { wake(m->asker, ANSWER_LOST, NULL); m->asker = NULL; continue; }
            if (!p) continue;
            cancelled(m); m->to = (UCHAR)!holder; m->seq = ++c->seq[!holder]; enqueue(&p->back, m); ring(p);
        }
}
static void leave_server(struct conn *c)
{
    struct conn **p;
    if (!c->server) return;
    p = &c->server->conns;
    while (*p && *p != c) p = &(*p)->next;
    if (!*p) return;
    *p = c->next; c->server = NULL; c->next = NULL;
    conn_drop(c);
}
/* Neither the caller nor the server has a handle to this connection any more: nobody can answer or fetch what is left of it.  (The caller calls c his own.) */
static void nobody_left(struct conn *c)
{
    struct msg *m, *next; int i;
    if (c->caller || c->side || c->call) return;
    for (i = 0; i < 256; i++) for (m = numbers[i]; m; m = next) { next = m->same; if (m->conn == c && m->state == HELD && !m->asker) msg_free(m); }
    leave_server(c);
}

/* The last handle of a port is closed. */
static void port_gone(struct port *p)
{
    struct conn *c = p->conn; struct msg *m;
    p->closed = 1; p->news++; RtlWakeAddressAll(&p->news);
    if (p->kind == SERVER) {
        struct port **n = &named;
        while (*n && *n != p) n = &(*n)->next;
        if (*n) *n = p->next;
        while ((c = p->conns)) {
            c->refs++;
            if (c->state == ASKED) {
                m = c->call;
                if (m && m->state == QUEUED) unqueue(&p->in, m);
                if (c->asker) { wake(c->asker, ANSWER_LOST, NULL); c->asker = NULL; if (m) msg_free(m); }
                else if (m && c->caller) { cancelled(m); m->to = TO_CALLER; c->call = NULL; enqueue(&c->caller->in, m); ring(c->caller); }
                else if (m) msg_free(m);
            } else {
                struct msg *next;
                for (m = p->in.first; m; m = next) {                    /* questions nobody has read come back */
                    next = m->next;
                    if (m->conn != c || !c->caller || c->state != OPEN || m->type != (1 | T_MORE)) continue;
                    unqueue(&p->in, m);
                    if (m->asker) { wake(m->asker, ANSWER_LOST, NULL); m->asker = NULL; msg_free(m); continue; }
                    cancelled(m); m->to = TO_CALLER; m->returned = 1; enqueue(&c->caller->back, m); ring(c->caller);
                }
                hang_up(c, TO_SERVER);
                give_back(c, TO_SERVER);
            }
            leave_server(c);
            conn_drop(c);
        }
    } else if (c) {
        int me = p->kind == CALLER ? TO_CALLER : TO_SERVER;
        c->refs++;
        if (p->kind == CALLER && c->state == ASKED) {
            m = c->call;
            if (m && m->state == QUEUED) { cancelled(m); c->call = NULL; }                          /* unread: the server finds it cancelled */
            c->state = OVER;                                                                      /* read: "accept" learns that he has gone */
        } else {
            if (c->state == OPEN) { c->state = OVER; cancel_unread(c->server, c); cancel_unread(c->caller, c); }
            if (c->taken) { own_questions(c, me, 0); give_back(c, me); tell_closed(c, !me); }
        }
        if (p->kind == CALLER) c->caller = NULL; else c->side = NULL;
        nobody_left(c);
        p->conn = NULL; conn_drop(c);
        conn_drop(c);
    }
    empty_queue(&p->in); empty_queue(&p->back);
}

/* ---- called by the rest of ntdll ---- */
int ntdll_alpc_is_port(HANDLE h)
{
    int yes;
    if (!open_handles) return 0;
    ENTER(); yes = port_of(h) != NULL; LEAVE();
    return yes;
}
/* NtClose, before the kernel gives the number back */
void ntdll_alpc_closing(HANDLE h)
{
    struct known **k, *it; struct port *p;
    if (!open_handles) return;
    ENTER();
    k = known_at(myos_nth_canon(h));
    if ((it = *k)) {
        p = it->p; *k = it->next; drop(it); __sync_fetch_and_sub(&open_handles, 1);
        if (--p->handles == 0) port_gone(p);
        port_drop(p);
    }
    LEAVE();
}
/* NtDuplicateObject within the program */
void ntdll_alpc_copied(HANDLE from, HANDLE to)
{
    struct port *p;
    if (!open_handles) return;
    ENTER(); if ((p = port_of(from))) port_known(p, to); LEAVE();
}

/* ---- names ---- */
static WCHAR *name_of(const UNICODE_STRING *s, unsigned *chars)
{
    unsigned n = s && s->Buffer ? s->Length / sizeof(WCHAR) : 0, i; WCHAR *w;
    *chars = n;
    if (!n || !(w = make((n + 1) * sizeof(WCHAR)))) return NULL;
    for (i = 0; i < n; i++) w[i] = RtlUpcaseUnicodeChar(s->Buffer[i]);
    return w;
}
static struct port *port_named(const WCHAR *w, unsigned chars)
{
    struct port *p;
    for (p = named; p; p = p->next) if (p->chars == chars && !memcmp(p->name, w, chars * sizeof(WCHAR))) return p;
    return NULL;
}

/* ---- the parts of a message ---- */
static int head_ok(const head_t *h) { return h->tlen >= sizeof(head_t) && h->dlen <= h->tlen - sizeof(head_t); }
/* a handle that comes along: its kind as Windows numbers it, all rights of that kind */
static ULONG kind_number(HANDLE h, ACCESS_MASK *all)
{
    static const struct { const WCHAR *name; ULONG n, all; } kinds[] = { { L"File", 1, 0x1F01FF }, { L"Thread", 4, 0x1FFFFF }, { L"Semaphore", 8, 0x1F0003 }, { L"Event", 0x10, 0x1F0003 },
        { L"Process", 0x20, 0x1FFFFF }, { L"Mutant", 0x40, 0x1F0001 }, { L"Section", 0x80, 0xF001F }, { L"Key", 0x100, 0xF003F }, { L"Token", 0x200, 0xF01FF }, { L"Job", 0x800, 0x1F003F } };
    ULONG_PTR room[40]; UNICODE_STRING *u = (UNICODE_STRING *)room; unsigned i, k; ULONG n;
    if (NtQueryObject(h, 2, room, sizeof(room), &n) < 0 || !u->Buffer) return 0;
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) { for (k = 0; k < u->Length / 2u && kinds[i].name[k] == u->Buffer[k]; k++) { } if (k == u->Length / 2u && !kinds[i].name[k]) { *all = kinds[i].all; return kinds[i].n; } }
    return 0;
}
static NTSTATUS take_attributes(struct msg *m, mattr_t *a, int mine, struct port *from)
{
    ctx_t *c; hattr_t *h;
    m->secure = 0;
    if (!a) return 0;
    if ((a->valid & A_SECURE) && from) { m->secure = 1; m->level = from->level; }
    if ((a->valid & A_CONTEXT) && (c = AlpcGetMessageAttribute(a, A_CONTEXT))) m->ctx[mine] = c->msg;
    if ((a->valid & A_HANDLE) && (h = AlpcGetMessageAttribute(a, A_HANDLE)) && h->h) {
        ULONG basic[14]; HANDLE copy = 0; NTSTATUS st = NtDuplicateObject(ME, h->h, ME, &copy, (h->flags & 0x10000) ? 0 : h->access, (h->flags & 0x80000) ? 2 : 0, (h->flags & 0x10000) ? 2 : 0);
        if (st < 0) return st;
        m->h = copy; m->htype = kind_number(copy, &m->haccess);
        memset(basic, 0, sizeof(basic));
        if (NtQueryObject(copy, 0, basic, sizeof(basic), NULL) >= 0 && basic[1]) m->haccess = basic[1];
    }
    return 0;
}
static void give_attributes(struct msg *m, struct port *p, mattr_t *a)
{
    struct conn *c = m->conn; ctx_t *x; hattr_t *h; int mine = p->kind == CALLER ? TO_CALLER : TO_SERVER;
    if (!a) return;
    a->valid = 0;
    if (c && (c->taken || p->kind == CALLER) && (x = AlpcGetMessageAttribute(a, A_CONTEXT))) {
        x->port = p->kind == CALLER ? (PVOID)p->first : c->ctx; x->msg = m->ctx[mine]; x->seq = m->seq; x->id = m->shown; x->callback = m->callback;
        a->valid |= A_CONTEXT;
    }
    if (m->h && (h = AlpcGetMessageAttribute(a, A_HANDLE))) { h->flags = 0; h->h = m->h; h->type = m->htype; h->access = m->haccess; m->h = 0; a->valid |= A_HANDLE; }
}
/* The message goes to who fetches it: what is needed later stays, the rest is freed. */
static NTSTATUS hand_over(struct msg *m, struct port *p, head_t *to, size_t *room, mattr_t *a, int tell_length)
{
    size_t need = sizeof(head_t) + m->dlen;
    memset(to, 0, sizeof(*to));
    to->dlen = m->dlen; to->tlen = (USHORT)need; to->type = m->type; to->pid = m->pid; to->tid = m->tid; to->id = m->shown; to->callback = m->callback;
    if (m->dlen) memcpy(to + 1, m->data, m->dlen);
    if (room && tell_length) *room = need;
    give_attributes(m, p, a);
    if ((m->type & T_MORE) && m->conn && m->conn->state != OVER) { m->state = HELD; msg_empty(m); }
    else msg_free(m);
    return 0;
}

/* ---- sending ---- */
static void from_me(struct msg *m) { m->pid = (ULONG_PTR)(unsigned)myos_get_pid(); m->tid = (ULONG_PTR)(unsigned)myos_thread_self(); }

/* s: the caller of this is going to wait for the answer */
static NTSTATUS send_it(struct port *p, ULONG flags, const head_t *h, mattr_t *a, struct sleeper *s)
{
    struct conn *c = p->conn; struct msg *m; int mine = p->kind == CALLER ? TO_CALLER : TO_SERVER, over = 0; size_t total; NTSTATUS st; char *data;
    if (!head_ok(h)) return WRONG_VALUE;
    total = h->tlen;
    if (p->kind != SERVER) {
        if (!c || (c->state == OVER && !h->id)) return HUNG_UP;
        over = c->state == OVER;
        if (c->state == ASKED) return NOT_ACCEPTED_YET;
        if (c->state == REFUSED) return WAS_REFUSED;
    }
    if (total > (p->kind == CALLER ? c->longest : p->longest)) return TOO_LONG;
    if (h->id) {                                                /* an answer */
        m = msg_find(h->id);
        if (!m || !m->conn) return NO_SUCH_MESSAGE;
        c = m->conn;
        if (m->returned) { if (m->state == HELD && !m->asker && m->to == mine) msg_free(m); return CALL_CANCELLED; }
        if (!(m->type & T_MORE) || m->type == (10 | T_MORE)) return NO_SUCH_MESSAGE;
        if (m->state != HELD || m->to != mine || (port_at(c, mine) != p && c->side != p)) return NOT_YOURS;
        if (over) return HUNG_UP;                               /* through the server's port it arrives even after he has hung up */
        if (p->kind != CALLER && total > c->longest) return BUFFER_SMALL;
        data = NULL;
        if (h->dlen && !(data = make(h->dlen))) return NO_ROOM;
        if (h->dlen) memcpy(data, h + 1, h->dlen);
        msg_empty(m); m->data = data; m->dlen = h->dlen;
        st = take_attributes(m, a, mine, p);
        if (st < 0) return st;
        m->type = (flags & F_LAST) ? 2 : 1 | T_MORE;
    } else {
        if (flags & F_ANSWER) return NO_SUCH_MESSAGE;
        if (p->kind == SIDE && total > c->longest) return BUFFER_SMALL;
        if (!(m = msg_make(h + 1, h->dlen))) return NO_ROOM;
        st = take_attributes(m, a, mine, p);
        if (st < 0) { msg_free(m); return st; }
        m->type = (flags & F_LAST) ? 3 : 1 | T_MORE; m->by = (UCHAR)mine;
        if (p->kind == SERVER) { from_me(m); m->to = TO_SERVER; deliver(m, p); return 0; }      /* the server to itself */
        msg_of(m, c);
    }
    from_me(m); m->to = (UCHAR)!mine; m->seq = ++c->seq[!mine];
    {
        struct sleeper *waits = m->asker; struct port *to = port_at(c, !mine);
        m->asker = s; if (s) s->m = m;
        if (!to) { msg_free(m); return HUNG_UP; }
        if (waits) { m->state = HELD; m->next = NULL; wake(waits, 0, m); }
        else deliver(m, to);
    }
    return 0;
}
/* The answer to our own question.  Is the buffer too small for it, it goes to the port's messages: the caller comes again with a bigger one. */
static NTSTATUS wait_for_answer(struct port *p, struct sleeper *s, head_t *to, size_t *room, mattr_t *a, const limit_t *l)
{
    struct msg *m;
    while (!s->done) if (!sleep_on(&s->done, 0, l) && !s->done) {
        if ((m = s->m)) {                                       /* nobody waits any more: unread it is cancelled where it is, read it cannot be answered */
            m->asker = NULL;
            if (m->state == QUEUED) cancelled(m); else m->returned = 1;
        }
        return TIME_IS_UP;
    }
    if (s->st < 0 || !s->m) return s->st;
    m = s->m;
    if (room && *room < sizeof(head_t) + m->dlen) { *room = sizeof(head_t) + m->dlen; deliver(m, p); return BUFFER_SMALL; }
    return hand_over(m, p, to, room, a, 1);
}
static NTSTATUS fetch(struct port *p, head_t *to, size_t *room, mattr_t *a, const limit_t *l)
{
    struct msg *m; struct queue *q;
    for (;;) {
        q = p->in.first ? &p->in : &p->back;
        if ((m = q->first)) break;
        if (p->closed) return PORT_IS_CLOSED;
        if (p->kind == CALLER && p->conn && p->conn->state == REFUSED) return WAS_REFUSED;
        if ((p->flags & P_WAITABLE) && p->kind != SIDE) return NOTHING_THERE;
        if (!sleep_on(&p->news, p->news, l)) { if (p->in.first || p->back.first) continue; return TIME_IS_UP; }
    }
    if (room && *room < sizeof(head_t) + m->dlen) { *room = sizeof(head_t) + m->dlen; return BUFFER_SMALL; }
    unqueue(q, m);
    return hand_over(m, p, to, room, a, 0);
}

/* ---- the calls ---- */
/* MYOS_ALPC_TRACE=1 (environment or C:\\MYOS\\DEBUG.ENV): every call with its answer, [ALPC] lines in the kernel's log */
static int traced(void)
{
    extern const char *myos_dbgenv(const char *);
    static int on = -1; const char *v;
    if (on < 0) { v = myos_dbgenv("MYOS_ALPC_TRACE"); on = v && *v && *v != '0'; }
    return on;
}
static void trace(const char *what, HANDLE port, ULONG flags, const head_t *sent, NTSTATUS st, const head_t *got)
{
    extern int _snprintf(char *, size_t, const char *, ...);
    char b[240]; int n;
    if (!traced()) return;
    n = _snprintf(b, sizeof(b) - 1, "[ALPC] %d.%d %s port=%x flags=%x", (int)myos_get_pid(), (int)myos_thread_self(), what, (unsigned)(ULONG_PTR)port, (unsigned)flags);
    if (sent) n += _snprintf(b + n, sizeof(b) - 1 - n, " sent type=%x data=%u id=%u", sent->type, sent->dlen, (unsigned)sent->id);
    n += _snprintf(b + n, sizeof(b) - 1 - n, " -> %x", (unsigned)st);
    if (got && st >= 0 && st != TIME_IS_UP) n += _snprintf(b + n, sizeof(b) - 1 - n, " got type=%x data=%u id=%u", got->type, got->dlen, (unsigned)got->id);
    _snprintf(b + n, sizeof(b) - 1 - n, "\n"); b[sizeof(b) - 1] = 0;
    myos_print(b);
}
NTSTATUS __stdcall NtAlpcCreatePort(HANDLE *PortHandle, const OBJECT_ATTRIBUTES *oa, const pattr_t *pa)
{
    struct port *p; WCHAR *w = NULL; unsigned chars = 0; NTSTATUS st; HANDLE h = 0;
    if (!PortHandle) return WRONG_VALUE;
    *PortHandle = 0;
    if (pa && (pa->longest < sizeof(head_t) || pa->longest > LONGEST)) return WRONG_VALUE;
    if (oa && oa->ObjectName && oa->ObjectName->Length && !(w = name_of(oa->ObjectName, &chars))) return NO_ROOM;
    ENTER();
    if (w && port_named(w, chars)) st = NAME_TAKEN;
    else st = port_make(&p, &h, SERVER, pa ? pa->flags : P_REQUESTS, pa ? pa->longest : LONGEST);
    if (st >= 0) p->level = pa ? pa->qos[1] : 2;
    if (st >= 0 && w) { p->name = w; p->chars = chars; p->next = named; named = p; w = NULL; }
    LEAVE();
    drop(w);
    *PortHandle = h;
    trace(oa && oa->ObjectName && oa->ObjectName->Length ? "create" : "create (no name)", h, pa ? pa->flags : 0, NULL, st, NULL);
    return st;
}

NTSTATUS __stdcall NtAlpcConnectPort(HANDLE *PortHandle, const UNICODE_STRING *PortName, const OBJECT_ATTRIBUTES *oa, const pattr_t *pa, ULONG Flags, PVOID RequiredServerSid, head_t *Message,
                                     size_t *BufferLength, mattr_t *OutAttributes, mattr_t *InAttributes, const LARGE_INTEGER *Timeout)
{
    struct port *server, *p = NULL; struct conn *c = NULL; struct msg *m = NULL; NTSTATUS st = 0; HANDLE h = 0; WCHAR *w; unsigned chars; limit_t l = limit_of(Timeout); struct sleeper s = { 0, 0, NULL };
    (void)oa; (void)RequiredServerSid;
    if (!PortHandle) return WRONG_VALUE;
    *PortHandle = 0;
    if ((pa && (pa->longest < sizeof(head_t) || pa->longest > LONGEST)) || (Message && !head_ok(Message))) return WRONG_VALUE;
    if (!(w = name_of(PortName, &chars))) return NO_SUCH_NAME;
    ENTER();
    if (!(server = port_named(w, chars))) { st = NO_SUCH_NAME; goto done; }
    {
        size_t longest = pa ? pa->longest : LONGEST;
        if (longest > server->longest) longest = server->longest;
        if (Message && Message->tlen > longest) { st = TOO_LONG; goto done; }
        if (!(c = make(sizeof(*c)))) { st = NO_ROOM; goto done; }
        c->refs = 1; c->longest = longest;
    }
    if (!(m = msg_make(Message ? Message + 1 : NULL, Message ? Message->dlen : 0))) { st = NO_ROOM; goto done; }
    if ((st = port_make(&p, &h, CALLER, pa ? pa->flags : 0, pa ? pa->longest : LONGEST)) < 0) goto done;
    p->level = pa ? pa->qos[1] : 2;
    take_attributes(m, OutAttributes, TO_CALLER, p);
    p->conn = c; c->refs++; c->caller = p; c->server = server; c->next = server->conns; server->conns = c; c->refs++;
    msg_of(m, c); from_me(m); m->by = TO_CALLER; m->to = TO_SERVER; m->type = 10 | T_MORE; c->call = m;
    if (Flags & F_WAIT) c->asker = &s;
    deliver(m, server); m = NULL;
    if (Flags & F_WAIT) {
        while (!s.done) if (!sleep_on(&s.done, 0, &l) && !s.done) { c->asker = NULL; s.st = TIME_IS_UP; break; }
        st = s.st;
        if (st == 0 && s.m) {
            if (Message && BufferLength && *BufferLength < sizeof(head_t) + s.m->dlen) { *BufferLength = sizeof(head_t) + s.m->dlen; deliver(s.m, p); st = BUFFER_SMALL; }
            else if (Message) st = hand_over(s.m, p, Message, BufferLength, InAttributes, 1);
            else msg_free(s.m);
        }
        if (st && st != BUFFER_SMALL) { HANDLE gone = h; h = 0; LEAVE(); NtClose(gone); ENTER(); }
    }
done:
    if (m) msg_free(m);
    conn_drop(c);
    LEAVE();
    drop(w);
    *PortHandle = h;
    trace("connect", h, Flags, NULL, st, Message);
    return st;
}

NTSTATUS __stdcall NtAlpcConnectPortEx(HANDLE *PortHandle, const OBJECT_ATTRIBUTES *server, const OBJECT_ATTRIBUTES *oa, const pattr_t *pa, ULONG Flags, PVOID need, head_t *Message, size_t *BufferLength,
                                       mattr_t *OutAttributes, mattr_t *InAttributes, const LARGE_INTEGER *Timeout)
{
    (void)need;
    return NtAlpcConnectPort(PortHandle, server ? server->ObjectName : NULL, oa, pa, Flags, NULL, Message, BufferLength, OutAttributes, InAttributes, Timeout);
}

NTSTATUS __stdcall NtAlpcAcceptConnectPort(HANDLE *PortHandle, HANDLE ConnectionPort, ULONG Flags, const OBJECT_ATTRIBUTES *oa, const pattr_t *pa, PVOID PortContext, const head_t *Request,
                                           mattr_t *Attributes, UCHAR Accept)
{
    struct port *server, *side = NULL; struct conn *c; struct msg *m, *r = NULL; NTSTATUS st = 0; HANDLE h = 0; size_t longest = pa ? pa->longest : LONGEST;
    (void)Flags; (void)oa;
    if (PortHandle) *PortHandle = 0;
    if (!Request || (Accept && !PortHandle) || !head_ok(Request)) return WRONG_VALUE;
    if (pa && (longest < sizeof(head_t) || longest > LONGEST)) return WRONG_VALUE;
    ENTER();
    if (!(server = port_of(ConnectionPort))) st = WRONG_HANDLE;
    else if (server->kind != SERVER) st = WRONG_KIND;
    else if (!(m = msg_find(Request->id)) || !(c = m->conn) || c->server != server || c->call != m) st = NO_SUCH_CALLER;
    else if (c->state != ASKED) { c->refs++; msg_free(m); nobody_left(c); conn_drop(c); st = CALL_CANCELLED; }
    else if (!Accept) {
        c->state = REFUSED; if (m->state == QUEUED) unqueue(&server->in, m);
        msg_free(m);
        if (c->asker) { wake(c->asker, WAS_REFUSED, NULL); c->asker = NULL; }
        else if (c->caller) ring(c->caller);
        c->refs++; leave_server(c); conn_drop(c);
    }
    else if (Request->tlen > longest) st = TOO_LONG;
    else if (Request->tlen > c->longest) st = BUFFER_SMALL;
    else if (!(r = msg_make(Request + 1, Request->dlen))) st = NO_ROOM;
    else if ((st = port_make(&side, &h, SIDE, pa ? pa->flags : 0, longest)) >= 0) {
        PVOID word = m->ctx[TO_CALLER];
        r->shown = m->shown; r->callback = m->callback;
        if (m->state == QUEUED) unqueue(&server->in, m);
        msg_free(m);
        side->conn = c; c->refs++; c->side = side; c->state = OPEN; c->taken = 1; c->ctx = PortContext ? PortContext : (PVOID)h;
        msg_of(r, c); from_me(r); r->to = TO_CALLER; r->type = 11; r->seq = ++c->seq[TO_CALLER]; r->ctx[TO_CALLER] = word;
        side->level = pa ? pa->qos[1] : 2;
        take_attributes(r, Attributes, TO_SERVER, side);
        if (c->asker) { struct sleeper *s = c->asker; c->asker = NULL; r->state = HELD; wake(s, 0, r); }
        else deliver(r, c->caller);
        r = NULL;
    }
    if (r) msg_free(r);
    LEAVE();
    if (PortHandle) *PortHandle = h;
    trace(Accept ? "accept" : "refuse", h, pa ? pa->flags : 0, Request, st, NULL);
    return st;
}

NTSTATUS __stdcall NtAlpcSendWaitReceivePort(HANDLE PortHandle, ULONG Flags, const head_t *Send, mattr_t *SendAttributes, head_t *Receive, size_t *BufferLength, mattr_t *ReceiveAttributes,
                                             const LARGE_INTEGER *Timeout)
{
    struct port *p; NTSTATUS st = 0; limit_t l = limit_of(Timeout); struct sleeper s = { 0, 0, NULL }; int waits = Send && Receive && (Flags & F_WAIT);
    if (Receive && !BufferLength) return WRONG_VALUE;
    ENTER();
    if (!(p = port_of(PortHandle))) { LEAVE(); return WRONG_HANDLE; }
    p->refs++;
    if (Send) st = send_it(p, Flags, Send, SendAttributes, waits ? &s : NULL);
    if (st >= 0 && Receive) st = waits && s.m ? wait_for_answer(p, &s, Receive, BufferLength, ReceiveAttributes, &l) : fetch(p, Receive, BufferLength, ReceiveAttributes, &l);
    port_drop(p);
    LEAVE();
    if (Send || st != NOTHING_THERE) trace(Send && Receive ? "send+receive" : Send ? "send" : "receive", PortHandle, Flags, Send, st, Receive);
    return st;
}

NTSTATUS __stdcall NtAlpcDisconnectPort(HANDLE PortHandle, ULONG Flags)
{
    struct port *p; struct conn *c; NTSTATUS st = 0;
    (void)Flags;
    ENTER();
    if (!(p = port_of(PortHandle))) st = WRONG_HANDLE;
    else if (p->kind == SERVER) { for (c = p->conns; c; c = c->next) hang_up(c, TO_SERVER); }
    else if (!(c = p->conn) || c->state == OVER) st = HUNG_UP;
    else if (c->state == ASKED) { if (c->call && c->call->state == QUEUED) { cancelled(c->call); c->call = NULL; } c->state = OVER; }
    else hang_up(c, p->kind == CALLER ? TO_CALLER : TO_SERVER);
    LEAVE();
    trace("disconnect", PortHandle, Flags, NULL, st, NULL);
    return st;
}

/* takes a message back the other side has not answered */
NTSTATUS __stdcall NtAlpcCancelMessage(HANDLE PortHandle, ULONG Flags, const ctx_t *Which)
{
    struct port *p; struct msg *m; NTSTATUS st = 0; int mine;
    (void)Flags;
    if (!Which) return WRONG_VALUE;
    ENTER();
    if (!(p = port_of(PortHandle))) st = WRONG_HANDLE;
    else {
        mine = p->kind == CALLER ? TO_CALLER : TO_SERVER;
        if (!(m = msg_find(Which->id)) || !m->conn || m->to == mine || !(m->type & T_MORE)) st = NO_SUCH_MESSAGE;
        else { if (m->asker) { wake(m->asker, CALL_CANCELLED, NULL); m->asker = NULL; } if (m->state == QUEUED) cancelled(m); else m->returned = 1; }
    }
    LEAVE();
    return st;
}

NTSTATUS __stdcall NtAlpcQueryInformation(HANDLE PortHandle, ULONG Class, PVOID Buffer, ULONG Length, ULONG *Needed)
{
    struct port *p; NTSTATUS st = 0; ULONG need = 0;
    ENTER();
    if (!(p = port_of(PortHandle))) st = WRONG_HANDLE;
    else if (Class == 0) {
        struct { ULONG flags, seq; PVOID ctx; } b; struct conn *c = p->conn;
        need = sizeof(b); b.flags = p->flags; b.seq = 0; b.ctx = NULL;
        if (c) { b.seq = c->seq[p->kind == CALLER ? TO_CALLER : TO_SERVER]; b.ctx = p->kind == CALLER ? (PVOID)p->first : c->ctx; }
        if (Length < need || !Buffer) st = WRONG_LENGTH; else memcpy(Buffer, &b, sizeof(b));
    } else if (Class == 12) {                                   /* session and process of the server */
        ULONG b[2] = { 1, (ULONG)myos_get_pid() };
        need = sizeof(b);
        if (Length < need || !Buffer) st = WRONG_LENGTH; else memcpy(Buffer, b, sizeof(b));
    } else st = WRONG_CLASS;
    LEAVE();
    if (Needed && need) *Needed = need;
    return st;
}

NTSTATUS __stdcall NtAlpcSetInformation(HANDLE PortHandle, ULONG Class, PVOID Buffer, ULONG Length)
{
    struct port *p; struct msg *m; NTSTATUS st = 0;
    ENTER();
    if (!(p = port_of(PortHandle))) st = WRONG_HANDLE;
    else if (Class == 2) {
        struct { ULONG_PTR key; HANDLE port; } *b = Buffer;
        if (!b || Length < sizeof(*b)) st = WRONG_LENGTH;
        else { p->key = b->key; p->done = b->port; if (p->done) for (m = p->in.first; m; m = m->next) NtSetIoCompletion(p->done, p->key, 0, 0, 0); }
    }
    LEAVE();
    return st;
}

/* Who has sent this: always somebody of this program. */
NTSTATUS __stdcall NtAlpcOpenSenderProcess(HANDLE *ProcessHandle, HANDLE PortHandle, const head_t *Message, ULONG Flags, ACCESS_MASK Access, const OBJECT_ATTRIBUTES *oa)
{
    ULONG_PTR id[2];
    (void)Flags;
    if (!ProcessHandle || !Message) return WRONG_VALUE;
    *ProcessHandle = 0;
    if (!ntdll_alpc_is_port(PortHandle)) return WRONG_HANDLE;
    id[0] = Message->pid; id[1] = 0;
    return NtOpenProcess(ProcessHandle, Access, oa, id);
}
NTSTATUS __stdcall NtAlpcOpenSenderThread(HANDLE *ThreadHandle, HANDLE PortHandle, const head_t *Message, ULONG Flags, ACCESS_MASK Access, const OBJECT_ATTRIBUTES *oa)
{
    ULONG_PTR id[2];
    (void)Flags;
    if (!ThreadHandle || !Message) return WRONG_VALUE;
    *ThreadHandle = 0;
    if (!ntdll_alpc_is_port(PortHandle)) return WRONG_HANDLE;
    id[0] = Message->pid; id[1] = Message->tid;
    return NtOpenThread(ThreadHandle, Access, oa, id);
}
/* The sender's rights are the program's own; still the thread gets a token of its own to look at, when the message came with a security attribute. */
NTSTATUS __stdcall NtAlpcImpersonateClientOfPort(HANDLE PortHandle, const head_t *Message, PVOID Flags)
{
    struct msg *m; int secure = 0; ULONG level = 0;
    (void)Flags;
    if (!Message) return WRONG_VALUE;
    ENTER();
    if (!port_of(PortHandle)) { LEAVE(); return WRONG_HANDLE; }
    if ((m = msg_find(Message->id)) && m->secure) { secure = 1; level = m->level; }
    LEAVE();
    if (!secure) return 0;
    return level ? RtlImpersonateSelf(level > 3 ? 3 : level) : NtImpersonateAnonymousToken((HANDLE)(intptr_t)-2);
}
NTSTATUS __stdcall NtAlpcImpersonateClientContainerOfPort(HANDLE PortHandle, const head_t *Message, ULONG Flags)
{
    (void)Flags;
    return NtAlpcImpersonateClientOfPort(PortHandle, Message, NULL);
}
NTSTATUS __stdcall NtAlpcQueryInformationMessage(HANDLE PortHandle, const head_t *Message, ULONG Class, PVOID Buffer, ULONG Length, ULONG *Needed)
{
    ULONG_PTR room[16]; ULONG n = 0, bytes; HANDLE token; NTSTATUS st; const UCHAR *sid;
    if (!Message) return WRONG_VALUE;
    if (!ntdll_alpc_is_port(PortHandle)) return WRONG_HANDLE;
    if (Class != 0) return WRONG_CLASS;                         /* 0 = the sender's account */
    if ((st = NtOpenProcessToken(ME, 8 /* query */, &token)) < 0) return st;
    st = NtQueryInformationToken(token, 1 /* user */, room, sizeof(room), &n);
    NtClose(token);
    if (st < 0) return st;
    sid = (const UCHAR *)room[0]; bytes = 8 + 4 * sid[1];
    if (Needed) *Needed = bytes;
    if (!Buffer || Length < bytes) return BUFFER_SMALL;
    memcpy(Buffer, sid, bytes);
    return 0;
}

size_t __stdcall AlpcMaxAllowedMessageLength(void) { return LONGEST; }
