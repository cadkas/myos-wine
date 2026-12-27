/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* pthread.h — MyOS shim for Wine win32u compilation
 *
 * Maps POSIX pthread functions to MyOS syscalls. Wine's win32u uses
 * pthreads extensively for GDI locking, window class registration, etc.
 *
 * Supports: mutex (normal + recursive), rwlock, condvar, once.
 * All backed by MyOS kernel primitives via myos_* syscalls.
 */

#ifndef _MYOS_PTHREAD_H
#define _MYOS_PTHREAD_H

#include <stdint.h>

/* Forward declaration — we call myos syscalls via import */
__declspec(dllimport) int  myos_mutex_create(void);
__declspec(dllimport) int  myos_mutex_create_ex(int flags);
__declspec(dllimport) int  myos_mutex_lock(int mutex_id);
__declspec(dllimport) int  myos_mutex_trylock(int mutex_id);
__declspec(dllimport) int  myos_mutex_unlock(int mutex_id);
__declspec(dllimport) void myos_mutex_destroy(int mutex_id);
__declspec(dllimport) int  myos_event_create(int manual_reset, int initial_state);
__declspec(dllimport) int  myos_event_set(int event_id);
__declspec(dllimport) int  myos_event_wait(int event_id, int timeout_ms);
__declspec(dllimport) int  myos_event_close(int event_id);
__declspec(dllimport) void myos_task_yield(void);
__declspec(dllimport) int  myos_srwlock_create(void);
__declspec(dllimport) int  myos_srwlock_acquire(int id, int exclusive);
__declspec(dllimport) int  myos_srwlock_try_acquire(int id, int exclusive);
__declspec(dllimport) int  myos_srwlock_release(int id, int exclusive);
__declspec(dllimport) void myos_srwlock_destroy(int id);
__declspec(dllimport) int  myos_cond_create(void);
__declspec(dllimport) int  myos_cond_wait(int cond_id, int mutex_id);
__declspec(dllimport) int  myos_cond_signal(int cond_id);
__declspec(dllimport) int  myos_cond_broadcast(int cond_id);
__declspec(dllimport) void myos_cond_destroy(int cond_id);
__declspec(dllimport) void myos_task_yield(void);
__declspec(dllimport) int  myos_get_pid(void);
__declspec(dllimport) int  myos_thread_self(void);
__declspec(dllimport) int  myos_task_alive(unsigned int pid);

/* ========================================================================
 * Error codes
 * ======================================================================== */
#ifndef EBUSY
#define EBUSY  16
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef EAGAIN
#define EAGAIN 11
#endif

/* ========================================================================
 * Mutex types
 * ======================================================================== */

#define PTHREAD_MUTEX_NORMAL     0
#define PTHREAD_MUTEX_RECURSIVE  1
#define PTHREAD_MUTEX_ERRORCHECK 2
#define PTHREAD_MUTEX_DEFAULT    PTHREAD_MUTEX_RECURSIVE

/* Sentinel: handle == -1 means "no kernel fallback handle" */
#define _PTHREAD_UNINIT_HANDLE (-1)

typedef struct {
    volatile int state;      /* 0 = unlocked, 1 = locked */
    int type;                /* PTHREAD_MUTEX_NORMAL or PTHREAD_MUTEX_RECURSIVE */
    volatile int owner;      /* thread id for recursive mutexes */
    int recursion;           /* recursion depth for recursive mutexes */
    int handle;              /* optional MyOS mutex handle for legacy condvar fallback */
    volatile int waiters;    /* threads blocked (or about to block) on wake_event */
    volatile int wake_event; /* lazily created auto-reset kernel event, -1 = none */
} pthread_mutex_t;

typedef struct {
    int type;       /* mutex type attribute */
} pthread_mutexattr_t;

/* Static initializer.
 * Wine code assumes re-entrant locking (e.g. user_lock in sysparams.c),
 * so all default mutexes must be recursive. */
#define PTHREAD_MUTEX_INITIALIZER  { 0, PTHREAD_MUTEX_RECURSIVE, 0, 0, _PTHREAD_UNINIT_HANDLE, 0, -1 }

/* ========================================================================
 * RWLock
 * ======================================================================== */

typedef struct {
    int handle;     /* MyOS SRW lock handle, or -1 */
} pthread_rwlock_t;

typedef struct {
    int dummy;
} pthread_rwlockattr_t;

#define PTHREAD_RWLOCK_INITIALIZER { _PTHREAD_UNINIT_HANDLE }

/* ========================================================================
 * Condition Variable
 * ======================================================================== */

typedef struct {
    int handle;     /* MyOS condvar handle, or -1 */
    int mutex_handle; /* associated mutex (for MyOS cond_wait) */
} pthread_cond_t;

typedef struct {
    int dummy;
} pthread_condattr_t;

#define PTHREAD_COND_INITIALIZER { _PTHREAD_UNINIT_HANDLE, -1 }

/* ========================================================================
 * Once
 * ======================================================================== */

typedef struct {
    volatile long done;     /* 0=not done, 1=done, 2=in progress */
} pthread_once_t;

#define PTHREAD_ONCE_INIT { 0 }

/* ========================================================================
 * Mutex Attribute functions
 * ======================================================================== */

static inline int pthread_mutexattr_init(pthread_mutexattr_t *attr) {
    if (!attr) return EINVAL;
    attr->type = PTHREAD_MUTEX_DEFAULT;
    return 0;
}

static inline int pthread_mutexattr_settype(pthread_mutexattr_t *attr, int type) {
    if (!attr) return EINVAL;
    attr->type = type;
    return 0;
}

static inline int pthread_mutexattr_gettype(const pthread_mutexattr_t *attr, int *type) {
    if (!attr || !type) return EINVAL;
    *type = attr->type;
    return 0;
}

static inline int pthread_mutexattr_destroy(pthread_mutexattr_t *attr) {
    (void)attr;
    return 0;
}

/* ========================================================================
 * Lazy-init helper (lock-free CAS)
 * ======================================================================== */

static inline int _pthread_current_tid_fast(void) {
    void *teb = 0;
    int tid = 0;

    /* The thread's own TEB: gs:[0x30] (TEB.Self) on x86-64 - the kernel loads IA32_GS_BASE with the
     * thread's TEB alias on every switch-in; ARM64: the TEB register x18.  TEB+0x48 is
     * ClientId.UniqueThread.  NOT *(void **)0x30: page 0 holds the process LEADER's TEB, so every
     * thread read the leader's id - a recursive mutex (win32u's USER lock) took every thread of a
     * process for its owner and let them all in at once (soak test 2026-11-21: Open Salamander
     * crashed, "holding USER lock" by the thousand in Firefox, the lock count wrapped).  ntdll
     * learned the same on 2026-10-18 (ntdll_myos_env.c NtCurrentTeb). */
#if defined(__aarch64__)
    __asm__ volatile("mov %0, x18" : "=r"(teb));
    if (teb) teb = *(void * volatile *)((char *)teb + 0x30);   /* TEB.Self: 0 before setup */
#elif defined(__x86_64__)
    __asm__ volatile("movq %%gs:0x30, %0" : "=r"(teb));
#else
    __asm__ volatile("movl %%fs:0x18, %0" : "=r"(teb));
#endif
    if (teb) tid = (int)(intptr_t)*(void **)((char *)teb + 0x48);
    if (tid > 0) return tid;

    tid = myos_thread_self();
    return (tid > 0) ? tid : myos_get_pid();
}

static inline void _pthread_mutex_lazy_init(pthread_mutex_t *m) {
    if (m->handle == _PTHREAD_UNINIT_HANDLE) {
        /* Keep a lazily allocated kernel mutex only for code paths that still
         * need an id (currently pthread_cond_wait fallback). Lock/unlock uses
         * the user-mode state above. */
    }
}

/* ========================================================================
 * Mutex functions
 * ======================================================================== */

static inline int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *attr) {
    if (!m) return EINVAL;
    m->state = 0;
    m->type = attr ? attr->type : PTHREAD_MUTEX_DEFAULT;
    m->owner = 0;
    m->recursion = 0;
    m->handle = _PTHREAD_UNINIT_HANDLE;
    m->waiters = 0;
    m->wake_event = -1;
    return 0;
}

/* Contended path: the old implementation spun with myos_task_yield() until
 * the CAS succeeded.  win32u takes the USER lock on almost every call and
 * holds it across win32srv round trips, so every other thread that wanted it
 * burned its time slices yielding (Firefox main thread: 31% READY-after-yield,
 * 148k yields per 300 s).  Now: a short spin, then block on a lazily created
 * auto-reset kernel event that pthread_mutex_unlock signals when waiters
 * exist.  The wait is bounded (10 ms) so a lost wakeup can never hang. */
static inline int _pthread_mutex_wake_event(pthread_mutex_t *m) {
    int ev = m->wake_event;
    if (ev >= 0) return ev;
    ev = myos_event_create(0 /* auto-reset */, 0);
    if (ev < 0) return -1;
    if (!__sync_bool_compare_and_swap(&m->wake_event, -1, ev)) {
        myos_event_close(ev);
        ev = m->wake_event;
    }
    return ev;
}
static inline void _pthread_mutex_lock_contended(pthread_mutex_t *m) {
    int rounds = 0;
    __sync_fetch_and_add(&m->waiters, 1);
    for (;;) {
        int i, ev;
        for (i = 0; i < 64; i++) {
            if (m->state == 0 && __sync_bool_compare_and_swap(&m->state, 0, 1)) goto acquired;
#if defined(__aarch64__)
            __asm__ volatile("yield");
#else
            __asm__ volatile("pause");
#endif
        }
        ev = _pthread_mutex_wake_event(m);
        if (ev < 0) { myos_task_yield(); continue; }
        if (__sync_bool_compare_and_swap(&m->state, 0, 1)) goto acquired;
        myos_event_wait(ev, 10);
        /* its thread has ended (terminated, or out of stack): nobody would ever release it, and one such thread
         * stopped the whole program.  One of the waiters lets it go; what it guards may be half done. */
        if (++rounds >= 100 && m->type == PTHREAD_MUTEX_RECURSIVE) {
            int o = m->owner;
            rounds = 0;
            if (o > 0 && m->state && !myos_task_alive((unsigned int)o) && __sync_bool_compare_and_swap(&m->owner, o, 0)) {
                m->recursion = 0;
                __sync_lock_test_and_set(&m->state, 0);
            }
        }
    }
acquired:
    __sync_fetch_and_sub(&m->waiters, 1);
}

static inline int pthread_mutex_lock(pthread_mutex_t *m) {
    int tid;
    if (!m) return EINVAL;
    _pthread_mutex_lazy_init(m);

    if (__sync_bool_compare_and_swap(&m->state, 0, 1)) {
        if (m->type == PTHREAD_MUTEX_RECURSIVE) {
            m->owner = _pthread_current_tid_fast();
            m->recursion = 1;
        }
        return 0;
    }

    if (m->type == PTHREAD_MUTEX_RECURSIVE) {
        tid = _pthread_current_tid_fast();
        if (m->owner == tid) {
            m->recursion++;
            return 0;
        }
    }

    _pthread_mutex_lock_contended(m);
    if (m->type == PTHREAD_MUTEX_RECURSIVE) {
        m->owner = _pthread_current_tid_fast();
        m->recursion = 1;
    }
    return 0;
}

static inline int pthread_mutex_trylock(pthread_mutex_t *m) {
    int tid;
    if (!m) return EINVAL;
    _pthread_mutex_lazy_init(m);

    if (__sync_bool_compare_and_swap(&m->state, 0, 1)) {
        if (m->type == PTHREAD_MUTEX_RECURSIVE) {
            m->owner = _pthread_current_tid_fast();
            m->recursion = 1;
        }
        return 0;
    }

    if (m->type == PTHREAD_MUTEX_RECURSIVE) {
        tid = _pthread_current_tid_fast();
        if (m->owner == tid) {
            m->recursion++;
            return 0;
        }
    }
    return EBUSY;
}

static inline int pthread_mutex_unlock(pthread_mutex_t *m) {
    if (!m) return EINVAL;
    if (m->type == PTHREAD_MUTEX_RECURSIVE) {
        if (m->owner != _pthread_current_tid_fast()) return EINVAL;
        if (--m->recursion > 0) return 0;
        m->owner = 0;
    }
    __sync_lock_test_and_set(&m->state, 0);   /* xchg: full barrier before reading waiters */
    if (m->waiters > 0 && m->wake_event >= 0) myos_event_set(m->wake_event);
    return 0;
}

static inline int pthread_mutex_destroy(pthread_mutex_t *m) {
    if (!m) return EINVAL;
    if (m->handle != _PTHREAD_UNINIT_HANDLE) {
        myos_mutex_destroy(m->handle);
        m->handle = _PTHREAD_UNINIT_HANDLE;
    }
    if (m->wake_event >= 0) {
        myos_event_close(m->wake_event);
        m->wake_event = -1;
    }
    return 0;
}

/* ========================================================================
 * RWLock functions
 * ======================================================================== */

static inline void _pthread_rwlock_lazy_init(pthread_rwlock_t *rw) {
    if (rw->handle == _PTHREAD_UNINIT_HANDLE) {
        int h = myos_srwlock_create();
        long old = __sync_val_compare_and_swap((volatile long *)&rw->handle,
                                                _PTHREAD_UNINIT_HANDLE, h);
        if (old != _PTHREAD_UNINIT_HANDLE) {
            myos_srwlock_destroy(h);
        }
    }
}

static inline int pthread_rwlock_init(pthread_rwlock_t *rw, const pthread_rwlockattr_t *attr) {
    (void)attr;
    if (!rw) return EINVAL;
    rw->handle = myos_srwlock_create();
    return (rw->handle >= 0) ? 0 : EAGAIN;
}

static inline int pthread_rwlock_rdlock(pthread_rwlock_t *rw) {
    if (!rw) return EINVAL;
    _pthread_rwlock_lazy_init(rw);
    return myos_srwlock_acquire(rw->handle, 0);  /* shared */
}

static inline int pthread_rwlock_wrlock(pthread_rwlock_t *rw) {
    if (!rw) return EINVAL;
    _pthread_rwlock_lazy_init(rw);
    return myos_srwlock_acquire(rw->handle, 1);  /* exclusive */
}

static inline int pthread_rwlock_unlock(pthread_rwlock_t *rw) {
    if (!rw) return EINVAL;
    if (rw->handle == _PTHREAD_UNINIT_HANDLE) return EINVAL;
    /* We don't track read vs write here; release both ways is safe
     * since MyOS SRW tracks the mode internally */
    myos_srwlock_release(rw->handle, 0);
    return 0;
}

static inline int pthread_rwlock_destroy(pthread_rwlock_t *rw) {
    if (!rw) return EINVAL;
    if (rw->handle != _PTHREAD_UNINIT_HANDLE) {
        myos_srwlock_destroy(rw->handle);
        rw->handle = _PTHREAD_UNINIT_HANDLE;
    }
    return 0;
}

/* ========================================================================
 * Condition Variable functions
 * ======================================================================== */

static inline void _pthread_cond_lazy_init(pthread_cond_t *c) {
    if (c->handle == _PTHREAD_UNINIT_HANDLE) {
        int h = myos_cond_create();
        long old = __sync_val_compare_and_swap((volatile long *)&c->handle,
                                                _PTHREAD_UNINIT_HANDLE, h);
        if (old != _PTHREAD_UNINIT_HANDLE) {
            myos_cond_destroy(h);
        }
    }
}

static inline int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *attr) {
    (void)attr;
    if (!c) return EINVAL;
    c->handle = myos_cond_create();
    c->mutex_handle = -1;
    return (c->handle >= 0) ? 0 : EAGAIN;
}

static inline int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) {
    if (!c || !m) return EINVAL;
    _pthread_cond_lazy_init(c);
    if (m->handle == _PTHREAD_UNINIT_HANDLE) {
        int h = (m->type == PTHREAD_MUTEX_RECURSIVE) ? myos_mutex_create_ex(0x1)
                                                     : myos_mutex_create();
        int old = __sync_val_compare_and_swap(&m->handle, _PTHREAD_UNINIT_HANDLE, h);
        if (old != _PTHREAD_UNINIT_HANDLE) myos_mutex_destroy(h);
    }
    /* Legacy fallback: MyOS cond_wait takes a kernel mutex id. Wine win32u
     * currently does not use pthread_cond_wait in the hot path. */
    return myos_cond_wait(c->handle, m->handle);
}

static inline int pthread_cond_signal(pthread_cond_t *c) {
    if (!c) return EINVAL;
    _pthread_cond_lazy_init(c);
    return myos_cond_signal(c->handle);
}

static inline int pthread_cond_broadcast(pthread_cond_t *c) {
    if (!c) return EINVAL;
    _pthread_cond_lazy_init(c);
    return myos_cond_broadcast(c->handle);
}

static inline int pthread_cond_destroy(pthread_cond_t *c) {
    if (!c) return EINVAL;
    if (c->handle != _PTHREAD_UNINIT_HANDLE) {
        myos_cond_destroy(c->handle);
        c->handle = _PTHREAD_UNINIT_HANDLE;
    }
    return 0;
}

/* ========================================================================
 * pthread_once
 * ======================================================================== */

static inline int pthread_once(pthread_once_t *once, void (*func)(void)) {
    if (!once || !func) return EINVAL;

    if (__sync_val_compare_and_swap(&once->done, 0, 2) == 0) {
        /* We won the race — execute the function */
        func();
        __sync_synchronize();
        once->done = 1;
    } else {
        /* Someone else is running or has run — spin until done */
        while (once->done != 1) {
            /* Brief busy-wait; pthread_once is typically very short */
            __sync_synchronize();
        }
    }
    return 0;
}

#endif /* _MYOS_PTHREAD_H */
