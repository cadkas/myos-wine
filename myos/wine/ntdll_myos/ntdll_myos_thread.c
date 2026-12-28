/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_thread.c — Thread management: Nt* thread → MyOS syscalls
 *
 * Maps NT thread operations to MyOS thread API:
 *   NtCreateThreadEx  → myos_thread_create
 *   NtTerminateThread → myos_thread_exit
 *   NtDelayExecution  -> myos_timer_usleep
 *   NtYieldExecution  → myos_task_yield
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_arch.h"
#include "ntdll_myos_debug.h"
#include "ntdll_myos_win32srv.h"
#include "dll_debug.h"

extern ULONG_PTR ntdll_myos_cpu_mask(void);   /* ntdll_myos_misc.c: processors Wine programs see */
/* thread id from TEB.ClientId.UniqueThread (gs:0x48) without a syscall; 0 if unset */
static inline int myos_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    return (int)v;
}

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
extern const char *myos_getenv(const char *key);
extern void myos_print(const char *str);

#ifndef MYOS_WINE_SLOW_WAIT_DEBUG
#define MYOS_WINE_SLOW_WAIT_DEBUG 0
#endif

#ifndef MYOS_WINE_YIELD_BACKOFF
#define MYOS_WINE_YIELD_BACKOFF 0
#endif

#ifndef MYOS_WINE_INPUT_HANG_DEBUG
#define MYOS_WINE_INPUT_HANG_DEBUG 1
#endif

#ifndef MYOS_WINE_SLOW_WAIT_US
#define MYOS_WINE_SLOW_WAIT_US 1000000ULL
#endif
#ifndef MYOS_WINE_SLOW_TIMEOUT_US
#define MYOS_WINE_SLOW_TIMEOUT_US 3000000ULL
#endif

/* --------------------------------------------------------------------------
 * Thread information structures
 * -------------------------------------------------------------------------- */
typedef struct _THREAD_BASIC_INFORMATION {
    NTSTATUS  ExitStatus;
    PVOID     TebBaseAddress;
    struct {
        HANDLE UniqueProcess;
        HANDLE UniqueThread;
    } ClientId;
    uintptr_t AffinityMask;
    LONG      Priority;
    LONG      BasePriority;
} THREAD_BASIC_INFORMATION;

typedef struct _LDT_ENTRY {
    USHORT LimitLow;
    USHORT BaseLow;
    union {
        struct {
            UCHAR BaseMid;
            UCHAR Flags1;
            UCHAR Flags2;
            UCHAR BaseHi;
        } Bytes;
        struct {
            DWORD BaseMid : 8;
            DWORD Type : 5;
            DWORD Dpl : 2;
            DWORD Pres : 1;
            DWORD LimitHi : 4;
            DWORD Sys : 1;
            DWORD Reserved_0 : 1;
            DWORD Default_Big : 1;
            DWORD Granularity : 1;
            DWORD BaseHi : 8;
        } Bits;
    } HighWord;
} LDT_ENTRY;

typedef struct _THREAD_DESCRIPTOR_INFORMATION {
    DWORD Selector;
    LDT_ENTRY Entry;
} THREAD_DESCRIPTOR_INFORMATION;

typedef struct _GROUP_AFFINITY {
    uintptr_t Mask;
    USHORT Group;
    USHORT Reserved[3];
} GROUP_AFFINITY;

typedef struct _PROCESSOR_NUMBER {
    USHORT Group;
    UCHAR Number;
    UCHAR Reserved;
} PROCESSOR_NUMBER;

/* Thread start routine type (Wine convention) */
typedef ULONG (__stdcall *PUSER_THREAD_START_ROUTINE)(PVOID);

typedef struct myos_thread_start_context {
    PUSER_THREAD_START_ROUTINE start;
    PVOID param;
    ULONG stack32;      /* WoW64: size of the thread's 32-bit stack */
} myos_thread_start_context_t;

#if defined(MYOS_HAS_WOW64)
/* WoW64 (wine_src/dlls/ntdll/myos_wow64.c, loader.c) */
extern int  myos_wow64_is_process(void);
extern int  myos_wow64_is_pid(ULONG pid);
extern void myos_wow64_thread_setup(uintptr_t entry, uintptr_t arg, ULONG stack_size);
extern void myos_loader_wow64_thread_enter(void);
extern NTSTATUS myos_wow64_get_context(void *teb, void *context, ULONG size);
extern NTSTATUS myos_wow64_set_context(void *teb, const void *context, ULONG size);
#endif

void __stdcall RtlExitUserThread(NTSTATUS ExitStatus);
void myos_loader_release_current_thread_locks(void);
NTSTATUS myos_loader_init_current_thread(void);
NTSTATUS __stdcall LdrGetDllHandle(const WCHAR *load_path, ULONG flags,
                                   const UNICODE_STRING *name, HANDLE *base);
void * __stdcall RtlFindExportedRoutineByName(void *module, const char *name);
static int current_thread_id(void);
static int current_process_id(void);
void ntdll_myos_register_thread_info(int tid, int owner_pid, void *start_address,
                                     uintptr_t teb_address, int hide_from_debugger);
static void cleanup_current_thread_win32_state(void);
extern void myos_waddr_check_thread_exit(DWORD tid);   /* ntdll sync.c */

static void __stdcall myos_thread_start_trampoline(void *arg)
{
    myos_thread_start_context_t *ctx = (myos_thread_start_context_t *)arg;
    PUSER_THREAD_START_ROUTINE start;
    /* The start routine waits in a stack slot while the DLLs see DLL_THREAD_ATTACH and is read
     * back afterwards.  The Cygwin / MSYS2 runtime (Git Bash) looks for the new thread's start
     * address on the stack during its DLL_THREAD_ATTACH (munge_threadfunc) and replaces it with
     * its wrapper, which sets up the thread's _cygtls at the top of the stack - on Windows it
     * patches the CONTEXT that RtlUserThreadStart is entered with.  With the address only in a
     * register Cygwin's helper threads (cygthread: the process waiter, the signal thread) ran
     * with a TLS of garbage and crashed in msys-2.0.dll as soon as a child exited. */
    PUSER_THREAD_START_ROUTINE volatile start_slot;
    PVOID param;
    NTSTATUS status;
    ULONG ret;

    if (!ctx)
    {
        RtlExitUserThread(STATUS_INVALID_PARAMETER);
        myos_thread_exit((int)STATUS_INVALID_PARAMETER);
    }

    start = ctx->start;
    start_slot = start;
    param = ctx->param;
    ULONG stack32 = ctx->stack32;
    myos_free(ctx);

#ifdef MYOS_ARM64EC
    {   /* the emulator's per-thread area must exist before any x86-64 code (DLL entry points) runs */
        extern void myos_ec_thread_start(void);
        myos_ec_thread_start();
    }
#endif
    /* The start address the thread reports about itself (ThreadQuerySetWin32StartAddress) must be
     * known before its DLL_THREAD_ATTACH: NtCreateThreadEx records it only after the thread runs
     * (on the Surface's 8 CPUs it had run by then), and the MSYS2 runtime's munge_threadfunc asks
     * during the attach - with NULL it wrapped no thread at all, and Git Bash's helper threads (the
     * process waiter of exec / fork) ran on an empty _cygtls and crashed. */
    ntdll_myos_register_thread_info(current_thread_id(), current_process_id(), (void *)start, 0, -1);
    status = myos_loader_init_current_thread();
    if (status < 0)
    {
        RtlExitUserThread(status);
        myos_thread_exit((int)status);
    }

#if defined(MYOS_HAS_WOW64)
    if (myos_wow64_is_process())
    {
        /* a thread of a 32-bit program: `start` is 32-bit code, entered through
         * wow64.dll and the 32-bit ntdll; it ends in NtTerminateThread */
        myos_wow64_thread_setup((uintptr_t)start, (uintptr_t)param, stack32);
        myos_loader_wow64_thread_enter();
        myos_thread_exit((int)0xC0000142L);
    }
#else
    (void)stack32;
#endif

    /* User APCs queued for the thread before it ran (CreateThread suspended + QueueUserAPC +
     * ResumeThread, or queued during a DLL_THREAD_ATTACH) run before its start routine, like the
     * NtTestAlert at the end of Windows' LdrInitializeThunk. */
    {
        extern void ntdll_myos_deliver_pending_apcs(void);
        ntdll_myos_deliver_pending_apcs();
    }
    start = start_slot;              /* possibly replaced by a DLL during DLL_THREAD_ATTACH */
    ret = start ? start(param) : (ULONG)STATUS_INVALID_PARAMETER;
    cleanup_current_thread_win32_state();
    RtlExitUserThread((NTSTATUS)ret);
    myos_thread_exit((int)ret);
}

#if defined(MYOS_HAS_WOW64)
/* Entry of a thread another process created in this 32-bit process (debugger
 * break-in, CreateRemoteThread).  The kernel starts it here with the 32-bit
 * start address in the low and its argument in the high half of `packed`. */
static void __stdcall myos_wow64_remote_thread_start(void *packed)
{
    uintptr_t v = (uintptr_t)packed;
    NTSTATUS status = myos_loader_init_current_thread();

    if (status < 0) myos_thread_exit((int)status);
    myos_wow64_thread_setup((uintptr_t)(uint32_t)v, (uintptr_t)(v >> 32), 0);
    myos_loader_wow64_thread_enter();
    myos_thread_exit(0);
}

/* called once per process by the WoW64 setup (myos_wow64.c) */
void myos_wow64_register_remote_thread_entry(void)
{
    myos_wow64_ctl(5, (uint64_t)(uintptr_t)myos_wow64_remote_thread_start);
}
#endif

/* Entry of a thread another process created in this one (CreateRemoteThread: Node's
 * process._debugProcess, debuggers, profilers, injectors).  The kernel starts it here with the
 * address of {start, param} on the new thread's stack (sys_thread_create_remote, op 11) and it
 * enters through the same trampoline as a local thread - the loader's thread init (TLS array,
 * DLL_THREAD_ATTACH), pending APCs, an exception frame - like Windows' LdrInitializeThunk.  The
 * pair is read before anything else runs on this stack. */
static void __stdcall myos_remote_thread_start(void *pair_arg)
{
    void **pair = (void **)pair_arg;
    PUSER_THREAD_START_ROUTINE start = (PUSER_THREAD_START_ROUTINE)pair[0];
    PVOID param = pair[1];
    myos_thread_start_context_t *ctx = (myos_thread_start_context_t *)myos_alloc(sizeof(*ctx));

    if (!ctx)
    {
        RtlExitUserThread(STATUS_NO_MEMORY);
        myos_thread_exit((int)STATUS_NO_MEMORY);
    }
    ctx->start = start;
    ctx->param = param;
    ctx->stack32 = 0;
    myos_thread_start_trampoline(ctx);             /* frees ctx, does not return */
}

/* Called by the loader once the process's DLLs are attached (loader.c): from then on threads other
 * processes create here start at myos_remote_thread_start.  Not in a 32-bit process: its remote
 * threads run 32-bit code and enter through the op-5 stub above. */
void myos_register_remote_thread_entry(void)
{
#if defined(MYOS_HAS_WOW64)
    if (myos_wow64_is_process()) return;
#endif
    myos_wow64_ctl(11, (uint64_t)(uintptr_t)myos_remote_thread_start);
}

typedef struct _MYOS_TEB_IDS {
    unsigned char pad[0x40];
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} MYOS_TEB_IDS;

/* One record per thread this process has seen, found by its id through a hash.  Every record had a page of its own,
 * was kept for good and found by walking them all, and each thread that ended asked the kernel about every one of them
 * ("am I the last?"): Office's download service starts two or three threads a second and kept a whole CPU busy with
 * that after half an hour (2026-12-23).  Records come from blocks now, the ones of ended threads are marked, and once
 * there are more than THREAD_META_GONE_MAX of those the oldest is used again. */
#define THREAD_META_HASH 256
#define THREAD_META_BLOCK 24
#define THREAD_META_GONE_MAX 1024
typedef struct thread_meta {
    struct thread_meta *next, *prev, *hnext, *gnext;
    UCHAR gone;             /* the thread has ended */
    int tid;
    int owner_pid;
    LONG priority;
    uintptr_t affinity_mask;
    LONG affinity_round;    /* the mask counts while the process's has not been set again since */
    void *start_address;
    uintptr_t teb_address;
    uint64_t create_time_100ns;
    UCHAR priority_boost_disabled;
    UCHAR hide_from_debugger;
    ULONG suspend_count;
    NTSTATUS exit_status;   /* valid when exited != 0 (ThreadBasicInformation.ExitStatus) */
    UCHAR exited;
    USHORT name_len;
    WCHAR name[64];
} thread_meta_t;

#ifndef ThreadPriorityBoost
#define ThreadPriorityBoost 14
#endif
#ifndef ThreadEnableAlignmentFaultFixup
#define ThreadEnableAlignmentFaultFixup 7
#endif
#define THREAD_IDEAL_PROCESSOR ((unsigned char *)NtCurrentTeb() + 0x1746)      /* TEB.CurrentIdealProcessor.Number */
#ifndef ThreadIdealProcessor
#define ThreadIdealProcessor 13
#endif
#ifndef ThreadIsTerminated
#define ThreadIsTerminated 20
#endif
#ifndef ThreadDescriptorTableEntry
#define ThreadDescriptorTableEntry 6
#endif
#ifndef ThreadActualBasePriority
#define ThreadActualBasePriority 25
#endif
#ifndef ThreadWow64Context
#define ThreadWow64Context 29
#endif
#ifndef ThreadGroupInformation
#define ThreadGroupInformation 30
#endif
#ifndef ThreadIdealProcessorEx
#define ThreadIdealProcessorEx 33
#endif
#ifndef ThreadSuspendCount
#define ThreadSuspendCount 35
#endif
#ifndef ThreadWineNativeThreadName
#define ThreadWineNativeThreadName 1000
#endif
#ifndef ThreadZeroTlsCell
#define ThreadZeroTlsCell 10
#endif
#ifndef ThreadManageWritesToExecutableMemory
#define ThreadManageWritesToExecutableMemory 48
#endif
#ifndef ThreadPagePriority
#define ThreadPagePriority 24
#endif
#ifndef ThreadPowerThrottlingState
#define ThreadPowerThrottlingState 49
#endif

static thread_meta_t *thread_meta_head = NULL;

void * __stdcall NtCurrentTeb(void);

#define MYOS_TEB_ALIAS_BASE 0x20000u
#define MYOS_TEB_ALIAS_SIZE 0x10000u
static uintptr_t myos_thread_teb_alias(int tid);

/* Re-entrant spinlock. If a fault/APC is dispatched on the thread that holds
 * the lock and the handler calls back into ntdll (NtQueryInformationThread,
 * ...), a plain test-and-set lock deadlocks the whole process: the thread
 * spins on its own lock (salamand.exe freeze, 2026-09-27). */
static volatile int thread_meta_lock_owner = 0;
static int thread_meta_lock_depth = 0;

/* for NtSuspendThread: does this thread hold the lock right now? */
int ntdll_myos_thread_lock_held_by(int tid)
{
    return tid > 0 && __atomic_load_n(&thread_meta_lock_owner, __ATOMIC_ACQUIRE) == tid;
}

static void thread_meta_lock_acquire(void)
{
    int me = myos_fast_tid();
    if (me <= 0) me = myos_thread_self();
    if (me <= 0) me = (int)myos_get_pid();
    /* The owner is the lock word. NtSuspendThread must see ownership even
     * when it stops this thread immediately after the successful exchange. */
    if (__atomic_load_n(&thread_meta_lock_owner, __ATOMIC_RELAXED) == me) {
        thread_meta_lock_depth++;
        return;
    }
    while (!__sync_bool_compare_and_swap(&thread_meta_lock_owner, 0, me))
        myos_task_yield();
}

static void thread_meta_lock_release(void)
{
    if (thread_meta_lock_depth) {
        thread_meta_lock_depth--;
        return;
    }
    __atomic_store_n(&thread_meta_lock_owner, 0, __ATOMIC_RELEASE);
}

/* Exported inside ntdll: current thread id from TEB.ClientId.UniqueThread
 * (gs:0x48), set at thread start; the syscall result is cached there for the
 * initial thread.  Replaces myos_thread_self() on hot paths. */
int ntdll_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    if (v) return (int)v;
    {
        int tid = myos_thread_self();
        if (tid > 0) { v = (uintptr_t)tid; myos_arch_set_fast_tid(v); }
        return tid;
    }
}

static int current_thread_id(void)
{
    MYOS_TEB_IDS *teb = (MYOS_TEB_IDS *)NtCurrentTeb();
    int tid;

    /* TEB first (filled at thread start): avoids a syscall per call */
    if (teb && (intptr_t)teb->UniqueThread > 0) return (int)(intptr_t)teb->UniqueThread;
    tid = myos_thread_self();
    if (tid > 0) {
        if (teb) teb->UniqueThread = (HANDLE)(intptr_t)tid;   /* cache for the initial thread */
        return tid;
    }
    return (int)myos_get_pid();
}

static int current_process_id(void)
{
    MYOS_TEB_IDS *teb = (MYOS_TEB_IDS *)NtCurrentTeb();

    if (teb && (intptr_t)teb->UniqueProcess > 0) return (int)(intptr_t)teb->UniqueProcess;
    return (int)myos_get_pid();
}

static void cleanup_current_thread_win32u_local_state(void)
{
    static void (*thread_detach)(void);
    static int resolved;

    if (!resolved)
    {
        static WCHAR win32u_name[] = {
            'W','I','N','3','2','U','_','M','Y','O','S','.','D','L','L',0
        };
        UNICODE_STRING us;
        HANDLE module = NULL;

        us.Buffer = win32u_name;
        us.Length = sizeof(win32u_name) - sizeof(WCHAR);
        us.MaximumLength = sizeof(win32u_name);
        if (LdrGetDllHandle(NULL, 0, &us, &module) >= 0 && module)
            thread_detach = (void (*)(void))RtlFindExportedRoutineByName(
                module, "myos_win32u_thread_detach");
        resolved = 1;
    }

    if (thread_detach) thread_detach();
}

static void cleanup_current_thread_win32_state(void)
{
    uint32_t removed = 0;
    uint32_t status = 0;
    int tid = current_thread_id();

    if (tid <= 0) return;
    {
        extern void ntdll_tid_alert_release(int tid);
        ntdll_tid_alert_release(tid);
    }
    cleanup_current_thread_win32u_local_state();
    (void)win32srv_window_destroy_thread((uint32_t)tid,
                                         WSR_WINDOW_DESTROY_SESSION_ENTRY,
                                         0, 0, &removed, &status);
}

static int thread_user_range_mapped(const void *ptr, size_t size)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t page;
    uintptr_t last_page;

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

static NTSTATUS thread_probe_return_length_ptr(PULONG ReturnLength)
{
    volatile ULONG value;

    if (!ReturnLength) return STATUS_SUCCESS;
    if (!thread_user_range_mapped(ReturnLength, sizeof(*ReturnLength)))
        return STATUS_ACCESS_VIOLATION;
    value = *(volatile ULONG *)ReturnLength;
    (void)value;
    return STATUS_SUCCESS;
}

static thread_meta_t *thread_meta_hash[THREAD_META_HASH], *thread_meta_free, *thread_gone_first, *thread_gone_last;
static int thread_gone_count;

static thread_meta_t *thread_meta_find_nolock(int tid)
{
    thread_meta_t *m = thread_meta_hash[(unsigned int)tid % THREAD_META_HASH];
    while (m && m->tid != tid) m = m->hnext;
    return m;
}

static void thread_meta_gone_nolock(thread_meta_t *m)
{
    if (m->gone) return;
    m->gone = 1;
    m->gnext = NULL;
    if (thread_gone_last) thread_gone_last->gnext = m; else thread_gone_first = m;
    thread_gone_last = m;
    thread_gone_count++;
}

/* a zeroed record for this id, in the list and the hash */
static thread_meta_t *thread_meta_new_nolock(int tid)
{
    thread_meta_t *m, **h;

    if (thread_gone_count > THREAD_META_GONE_MAX) {
        m = thread_gone_first;
        thread_gone_first = m->gnext;
        if (!thread_gone_first) thread_gone_last = NULL;
        thread_gone_count--;
        for (h = &thread_meta_hash[(unsigned int)m->tid % THREAD_META_HASH]; *h && *h != m; h = &(*h)->hnext) ;
        if (*h) *h = m->hnext;
        if (m->prev) m->prev->next = m->next; else thread_meta_head = m->next;
        if (m->next) m->next->prev = m->prev;
    } else {
        if (!thread_meta_free) {
            m = (thread_meta_t *)myos_alloc(THREAD_META_BLOCK * sizeof(*m));
            if (!m) return NULL;
            for (int i = 0; i < THREAD_META_BLOCK; i++) { m[i].next = thread_meta_free; thread_meta_free = &m[i]; }
        }
        m = thread_meta_free;
        thread_meta_free = m->next;
    }
    memset(m, 0, sizeof(*m));
    m->tid = tid;
    h = &thread_meta_hash[(unsigned int)tid % THREAD_META_HASH];
    m->hnext = *h;
    *h = m;
    m->next = thread_meta_head;
    if (m->next) m->next->prev = m;
    thread_meta_head = m;
    return m;
}

extern uint64_t ntdll_myos_task_create_100ns(int id);   /* ntdll_myos_process.c: the kernel's creation time */

static thread_meta_t *thread_meta_ensure(int tid, int owner_pid)
{
    thread_meta_t *meta;

    if (tid <= 0) return NULL;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (!meta) {
        meta = thread_meta_new_nolock(tid);
        if (meta) {
            meta->owner_pid = owner_pid > 0 ? owner_pid : tid;
            meta->priority = 0;
            meta->affinity_mask = ntdll_myos_cpu_mask();
            meta->teb_address = myos_thread_teb_alias(tid);
            meta->create_time_100ns = ntdll_myos_task_create_100ns(tid);   /* the kernel's (process.c) */
            meta->suspend_count = 0;
        }
    } else if (owner_pid > 0) {
        meta->owner_pid = owner_pid;
    }
    thread_meta_lock_release();
    return meta;
}

/* A thread somebody has a handle to.  Whose it is the kernel knows: noted as one of ours, a thread of another process was told as ours
 * (GetProcessIdOfThread) and counted among our threads, so that the last one of them did not end the process. */
void ntdll_myos_register_thread_handle(int tid)
{
    myos_task_identity_t identity;
    thread_meta_t *meta;
    int owner = 0;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) owner = meta->owner_pid;
    thread_meta_lock_release();
    if (owner > 0) return;
    if (myos_task_query_identity((uint32_t)tid, &identity) == 0)
        owner = identity.owner_pid ? (int)identity.owner_pid : (int)identity.pid;
    thread_meta_ensure(tid, owner > 0 ? owner : current_process_id());
}

void ntdll_myos_register_thread_info(int tid, int owner_pid, void *start_address,
                                     uintptr_t teb_address, int hide_from_debugger)
{
    thread_meta_t *meta = thread_meta_ensure(tid, owner_pid);
    if (!meta) return;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) {
        meta->owner_pid = owner_pid > 0 ? owner_pid : meta->owner_pid;
        /* a known start address stays: every lookup through NtCurrentThread() registers the
         * thread with NULL (ntdll_myos_resolve_thread_handle) and wiped it before it was read -
         * ThreadQuerySetWin32StartAddress on the own thread always said NULL */
        if (start_address) meta->start_address = start_address;
        meta->teb_address = teb_address ? teb_address : myos_thread_teb_alias(tid);
        if (hide_from_debugger >= 0) meta->hide_from_debugger = hide_from_debugger ? 1 : 0;
        if (!meta->create_time_100ns) meta->create_time_100ns = ntdll_myos_task_create_100ns(tid);
    }
    thread_meta_lock_release();
}

/* Raw task ids ntdll itself handed out as handles because the kernel handle table had no room
 * (NtCreateThreadEx, NtOpenThread / NtOpenProcess / NtGetNextThread, NtCreateUserProcess) or as the
 * thread / process handles of debugger events: the only numbers without a kernel handle-table entry
 * the thread and process resolvers take for a task.  Before, any such number that equalled a live
 * task id counted - kernel handle numbers and task ids are both small integers, so a CLOSED handle
 * number acted on an unrelated live thread or process (Git Bash's exit waited for ever on its
 * console's shared_info_mutex, whose number equalled an idle cygthread's id).  Open addressing,
 * ids only grow. */
#define RAW_ID_HANDLES 4096
static int raw_id_handles[RAW_ID_HANDLES];
static volatile LONG raw_id_handles_lock;

void ntdll_myos_note_raw_id_handle(int id)
{
    if (id <= 0) return;
    while (__sync_lock_test_and_set(&raw_id_handles_lock, 1)) myos_task_yield();
    for (int i = 0; i < RAW_ID_HANDLES; i++) {
        int k = (int)(((unsigned)id + (unsigned)i) % RAW_ID_HANDLES);
        if (raw_id_handles[k] == id) break;
        if (!raw_id_handles[k]) { raw_id_handles[k] = id; break; }
    }
    __sync_lock_release(&raw_id_handles_lock);
}

int ntdll_myos_raw_id_handle_known(int id)
{
    int found = 0;
    if (id <= 0) return 0;
    while (__sync_lock_test_and_set(&raw_id_handles_lock, 1)) myos_task_yield();
    for (int i = 0; i < RAW_ID_HANDLES; i++) {
        int k = (int)(((unsigned)id + (unsigned)i) % RAW_ID_HANDLES);
        if (raw_id_handles[k] == id) { found = 1; break; }
        if (!raw_id_handles[k]) break;
    }
    __sync_lock_release(&raw_id_handles_lock);
    return found;
}

/* A number that is no handle of this process where a thread or process handle is expected (usually
 * one the program closed already): named once per number, with who closed it last. */
void ntdll_myos_stale_handle_note(int v, const char *kind, void *caller)
{
    static int noted[32];
    static volatile LONG noted_n;
    char line[220];
    LONG k;

    if (v <= 0 || v >= (int)MYOS_NTH_KERNEL_END /* kernel handle table (A4 step 2) */) return;
    for (int i = 0; i < 32 && i < noted_n; i++) if (noted[i] == v) return;
    k = __sync_fetch_and_add(&noted_n, 1);
    if (k >= 32) return;
    noted[k] = v;
    snprintf(line, sizeof(line) - 1,
             "[HANDLE-STALE] pid %d tid %d: %s handle %d is no handle of this process (closed?) - not taken "
             "for task %d (alive %d), the call fails like on Windows (caller %p)\n",
             (int)myos_get_pid(), (int)myos_thread_self(), kind, v, v, myos_task_alive((uint32_t)v) ? 1 : 0,
             caller);
    line[sizeof(line) - 1] = 0;
    myos_print(line);
    {
        extern void ntdll_close_history_dump(HANDLE handle);
        ntdll_close_history_dump((HANDLE)(intptr_t)v);
    }
}

int ntdll_myos_resolve_thread_handle(HANDLE handle, int *tid_out)
{
    intptr_t v = (intptr_t)handle;

    if (v == 0 || v == -2) {
        int tid = current_thread_id();
        ntdll_myos_register_thread_info(tid, current_process_id(), NULL, myos_thread_teb_alias(tid), -1);
        if (tid_out) *tid_out = tid;
        return 1;
    }

    if (v > 0) {
        int h = (int)v;
        int type = myos_handle_get_type(h);

        if (type == MYOS_HANDLE_TYPE_TASK) {
            int tid = myos_handle_get_id(h);
            if (tid > 0) {
                ntdll_myos_register_thread_handle(tid);
                if (tid_out) *tid_out = tid;
                return 1;
            }
        }

        if (type == 0 && myos_nth_rawid_id((HANDLE)v) > 0) {
            /* a raw thread id ntdll handed out as a handle (its own range since A4 step 2) */
            int rid = myos_nth_rawid_id((HANDLE)v);
            if (!ntdll_myos_raw_id_handle_known(rid)) return 0;
            ntdll_myos_register_thread_handle(rid);
            if (tid_out) *tid_out = rid;
            return 1;
        }
        if (type == 0 && h > 0) {
            ntdll_myos_stale_handle_note(h, "thread", __builtin_return_address(0));
            return 0;
        }
    }

    return 0;
}

static int handle_to_tid_local(HANDLE h) {
    int tid;
    if (ntdll_myos_resolve_thread_handle(h, &tid)) return tid;
    return 0;
}

static int handle_to_thread_kernel_arg(HANDLE h)
{
    intptr_t v = (intptr_t)h;

    if (v > 0 && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)
        return (int)v;
    return handle_to_tid_local(h);
}

static thread_meta_t *thread_meta_lookup(int tid)
{
    thread_meta_t *meta;
    if (tid <= 0) return NULL;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    thread_meta_lock_release();
    return meta;
}

int ntdll_myos_thread_owner_pid_from_tid(int tid)
{
    thread_meta_t *meta;
    myos_task_identity_t identity;

    if (tid <= 0) return 0;
    if (tid == current_thread_id()) return current_process_id();

    meta = thread_meta_lookup(tid);
    if (meta && meta->owner_pid > 0) return meta->owner_pid;

    if (myos_task_query_identity((uint32_t)tid, &identity) == 0)
    {
        int owner_pid = identity.owner_pid ? (int)identity.owner_pid : (int)identity.pid;
        if (owner_pid > 0)
        {
            ntdll_myos_register_thread_info(tid, owner_pid, NULL, 0, -1);
            return owner_pid;
        }
    }
    return 0;
}

int ntdll_myos_collect_debug_threads(int pid, ntdll_myos_debug_thread_info_t *infos, int max_infos)
{
    int count = 0;

    if (pid <= 0 || !infos || max_infos <= 0) return 0;

    thread_meta_lock_acquire();
    for (thread_meta_t *m = thread_meta_head; m; m = m->next)
    {
        int insert;
        ntdll_myos_debug_thread_info_t info;

        if (m->gone || m->owner_pid != pid) continue;
        if (m->hide_from_debugger) continue;
        if (!myos_task_alive((uint32_t)m->tid)) { thread_meta_gone_nolock(m); continue; }

        info.tid = m->tid;
        info.start_address = m->start_address;
        info.create_time_100ns = m->create_time_100ns;

        if (count < max_infos)
        {
            infos[count] = info;
            insert = count;
            count++;
        }
        else
        {
            int latest = 0;

            for (int i = 1; i < max_infos; ++i)
            {
                if (infos[i].create_time_100ns > infos[latest].create_time_100ns)
                    latest = i;
            }
            if (info.create_time_100ns >= infos[latest].create_time_100ns) continue;
            infos[latest] = info;
            insert = latest;
        }

        while (insert > 0 && infos[insert - 1].create_time_100ns > infos[insert].create_time_100ns)
        {
            ntdll_myos_debug_thread_info_t tmp = infos[insert - 1];
            infos[insert - 1] = infos[insert];
            infos[insert] = tmp;
            --insert;
        }
        while (insert + 1 < count &&
               infos[insert].create_time_100ns > infos[insert + 1].create_time_100ns)
        {
            ntdll_myos_debug_thread_info_t tmp = infos[insert + 1];
            infos[insert + 1] = infos[insert];
            infos[insert] = tmp;
            ++insert;
        }
    }
    thread_meta_lock_release();
    return count;
}

int ntdll_myos_collect_process_threads(int pid, int *tids, int max_tids)
{
    int count = 0;

    if (pid <= 0 || !tids || max_tids <= 0) return 0;

    thread_meta_lock_acquire();
    for (thread_meta_t *m = thread_meta_head; m && count < max_tids; m = m->next)
    {
        if (m->gone || m->owner_pid != pid) continue;
        if (!myos_task_alive((uint32_t)m->tid)) { thread_meta_gone_nolock(m); continue; }
        tids[count++] = m->tid;
    }
    thread_meta_lock_release();
    return count;
}

void ntdll_myos_set_thread_suspend_count(int tid, ULONG suspend_count)
{
    thread_meta_t *meta;

    if (tid <= 0) return;
    meta = thread_meta_ensure(tid, 0);
    if (!meta) return;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) meta->suspend_count = suspend_count;
    thread_meta_lock_release();
}

ULONG ntdll_myos_get_thread_suspend_count(int tid)
{
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->suspend_count : 0;
}

static LONG thread_prio_get(HANDLE h) {
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->priority : 0;
}

static int nt_priority_to_myos_priority(LONG pri)
{
    /* Wine apps use elevated thread priorities for background workers such as
     * icon readers.  MyOS currently schedules priorities strictly, so mapping
     * those raises directly can starve the GUI thread if a worker spins in
     * user mode.  Preserve Wine-visible priority metadata, but cap the kernel
     * scheduler priority at NORMAL for positive NT priorities. */
    if (pri <= -15) return 1;
    if (pri <= -1) return 2;
    return 3;
}

static void thread_prio_set(HANDLE h, LONG pri) {
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_ensure(tid, 0);
    if (!meta) return;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) meta->priority = pri;
    thread_meta_lock_release();

    myos_thread_set_prio(handle_to_thread_kernel_arg(h), nt_priority_to_myos_priority(pri));
}

static void thread_name_set(HANDLE h, const UNICODE_STRING *name)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_ensure(tid, 0);
    unsigned int wlen = 0;

    if (name && name->Buffer) wlen = name->Length / sizeof(WCHAR);
    if (wlen > 63) wlen = 63;
    if (myos_getenv("MYOS_THREAD_NAME_TRACE")) { /* diagnostic: [THREAD-NAME] per SetThreadDescription */
        char line[160]; unsigned int i, n = wlen > 63 ? 63 : wlen;
        int k = snprintf(line, sizeof(line), "[THREAD-NAME] tid=%d self=%d name='", tid, myos_thread_self());
        for (i = 0; i < n && k < (int)sizeof(line) - 4; i++) line[k++] = (char)(name->Buffer[i] < 0x80 ? name->Buffer[i] : '?');
        line[k++] = 0x27; line[k++] = 0x0a; line[k] = 0;
        myos_print(line);
    }
    if (!meta) return;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) {
        meta->name_len = (USHORT)(wlen * sizeof(WCHAR));
        for (unsigned int i = 0; i < wlen; i++) meta->name[i] = name->Buffer[i];
        meta->name[wlen] = 0;
    }
    thread_meta_lock_release();
    if (wlen) {                                   /* the kernel task name too (heartbeat / task dumps) */
        char ascii[32]; unsigned int i, n = wlen > 31 ? 31 : wlen;
        for (i = 0; i < n; i++) ascii[i] = (char)(name->Buffer[i] < 0x80 ? name->Buffer[i] : '?');
        ascii[n] = 0;
        myos_thread_set_name(tid, ascii);
    }
}

static int thread_owner_pid(HANDLE h)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->owner_pid : current_process_id();
}

static void *thread_start_address(HANDLE h)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->start_address : NULL;
}

static uintptr_t myos_thread_teb_alias(int tid)
{
    /* the kernel places every TEB (thread_teb_alias_alloc / thread_wow64_teb_alias) and is
     * the only one who knows where: the address is no function of the thread id */
    if (tid > 0)
    {
        uintptr_t teb = (uintptr_t)myos_wow64_ctl(4, (uint64_t)tid);
        if (teb && teb != (uintptr_t)-1) return teb;
    }
    return tid > 0 ? (MYOS_TEB_ALIAS_BASE + (uintptr_t)tid * MYOS_TEB_ALIAS_SIZE) : 0x10000u;
}

static uintptr_t thread_teb_address_tid(int tid)
{
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->teb_address : myos_thread_teb_alias(tid);
}

static uintptr_t thread_teb_address(HANDLE h)
{
    return thread_teb_address_tid(handle_to_tid_local(h));
}

/* the processors this process may use (NtSetInformationProcess counts the round up: its threads take the new mask over) */
volatile LONG ntdll_myos_affinity_round = 1;
extern uintptr_t ntdll_myos_process_affinity(void);        /* ntdll_myos_process.c */
#define process_affinity ntdll_myos_process_affinity

static uintptr_t thread_affinity_mask(HANDLE h)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta && meta->affinity_round == ntdll_myos_affinity_round ? meta->affinity_mask : process_affinity();
}

static NTSTATUS thread_affinity_set(HANDLE h, uintptr_t mask)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_ensure(tid, 0);

    if (!mask || (mask & ~process_affinity())) return STATUS_INVALID_PARAMETER;
    if (!meta) return STATUS_SUCCESS;
    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) { meta->affinity_mask = mask; meta->affinity_round = ntdll_myos_affinity_round; }
    thread_meta_lock_release();
    return STATUS_SUCCESS;
}

static ULONG thread_priority_boost_get(HANDLE h)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->priority_boost_disabled : 0;
}

static ULONG thread_hide_from_debugger_get_tid(int tid)
{
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->hide_from_debugger : 0;
}

static ULONG thread_hide_from_debugger_get(HANDLE h)
{
    return thread_hide_from_debugger_get_tid(handle_to_tid_local(h));
}

static NTSTATUS thread_hide_from_debugger_set(HANDLE h, ULONG hidden)
{
    int tid = 0;
    thread_meta_t *meta;

    if (!ntdll_myos_resolve_thread_handle(h, &tid))
        return STATUS_INVALID_HANDLE;

    meta = thread_meta_ensure(tid, 0);
    if (!meta) return STATUS_NO_MEMORY;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) meta->hide_from_debugger = hidden ? 1 : 0;
    thread_meta_lock_release();
    return STATUS_SUCCESS;
}

static void thread_priority_boost_set(HANDLE h, ULONG disabled)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_ensure(tid, 0);
    if (!meta) return;

    thread_meta_lock_acquire();
    meta = thread_meta_find_nolock(tid);
    if (meta) meta->priority_boost_disabled = disabled ? 1 : 0;
    thread_meta_lock_release();
}

static uint64_t thread_create_time(HANDLE h)
{
    int tid = handle_to_tid_local(h);
    thread_meta_t *meta = thread_meta_lookup(tid);
    return meta ? meta->create_time_100ns : ntdll_myos_task_create_100ns(0);
}

static ULONG thread_is_last(HANDLE h)
{
    int owner = thread_owner_pid(h);
    ULONG count = 0;
    ULONG registered = 0;
    int leader_counted = 0;

    thread_meta_lock_acquire();
    for (thread_meta_t *m = thread_meta_head; m; m = m->next) {
        if (m->gone || m->owner_pid != owner) continue;
        if (!myos_task_alive((uint32_t)m->tid)) { thread_meta_gone_nolock(m); continue; }
        registered++;
        if (m->tid == owner) leader_counted = 1;
    }
    thread_meta_lock_release();

    /* The process leader (main thread, tid == pid on MyOS) is created by the
     * kernel and never registered in thread_meta.  Counting only registered
     * threads made the single remaining worker of a process answer "I am the
     * last thread" on exit: RtlExitUserThread then ran RtlExitUserProcess,
     * which told win32srv the PROCESS had exited (its queues, windows, hooks
     * and the main thread's message-queue event were destroyed) while the
     * main thread kept running: every later MsgWaitForMultipleObjectsEx /
     * GetMessage wait of the main thread failed with STATUS_UNSUCCESSFUL and
     * the UI thread spun on failing waits (Firefox main thread). */
    count = registered;
    if (!leader_counted && myos_task_alive((uint32_t)owner)) count++;
    {
        static int lastthread_log;
        if (registered <= 1 && count > 1 && lastthread_log++ < 20) {
            char b[120];
            snprintf(b, sizeof(b) - 1, "[LASTTHREAD] tid=%d owner=%d registered=%u -> not last (old logic said last)\n",
                     myos_thread_self(), owner, (unsigned)registered);
            b[sizeof(b) - 1] = 0;
            myos_print(b);
        }
    }

    return (count <= 1) ? 1 : 0;
}

static int resolve_process_handle(HANDLE handle, int *pid_out, int *is_current_out)
{
    intptr_t v = (intptr_t)handle;
    int current_pid = current_process_id();

    if (!handle || v == -1) {
        if (pid_out) *pid_out = current_pid;
        if (is_current_out) *is_current_out = 1;
        return 1;
    }

    if (v > 0) {
        int h = (int)v;
        int type = myos_handle_get_type(h);
        int pid = (type == MYOS_HANDLE_TYPE_TASK) ? myos_handle_get_id(h) : h;
        if (pid > 0) {
            if (pid_out) *pid_out = pid;
            if (is_current_out) *is_current_out = (pid == current_pid);
            return 1;
        }
    }

    return 0;
}

static void fill_thread_attribute_outputs(PPS_ATTRIBUTE_LIST attr_list, int owner_pid, int tid)
{
    SIZE_T count;
    uintptr_t teb = thread_teb_address_tid(tid);

    if (!attr_list || attr_list->TotalLength < sizeof(SIZE_T)) return;
    count = (attr_list->TotalLength - sizeof(SIZE_T)) / sizeof(PS_ATTRIBUTE);

    for (SIZE_T i = 0; i < count; i++) {
        PS_ATTRIBUTE *attr = &attr_list->Attributes[i];

        switch (attr->Attribute) {
        case PS_ATTRIBUTE_CLIENT_ID:
            if (attr->ValuePtr && attr->Size >= sizeof(CLIENT_ID)) {
                CLIENT_ID *cid = (CLIENT_ID *)attr->ValuePtr;
                cid->UniqueProcess = (HANDLE)(intptr_t)owner_pid;
                cid->UniqueThread = (HANDLE)(intptr_t)tid;
            }
            if (attr->ReturnLength) *attr->ReturnLength = sizeof(CLIENT_ID);
            break;

        case PS_ATTRIBUTE_TEB_ADDRESS:
            if (attr->ValuePtr && attr->Size >= sizeof(void *))
                *(void **)attr->ValuePtr = (void *)teb;
            if (attr->ReturnLength) *attr->ReturnLength = sizeof(void *);
            break;

        default:
            break;
        }
    }
}

/* SizeOfStackReserve of the running 64-bit program, 0 = none or a 32-bit one */
static uint32_t default_stack_reserve(void)
{
    static uint32_t reserve = 1;
    if (reserve == 1) {
        const uint8_t *peb = *(const uint8_t *const *)((const uint8_t *)NtCurrentTeb() + 0x60), *nt;
        const uint8_t *img = *(const uint8_t *const *)(peb + 0x10);          /* ImageBaseAddress */
        uint64_t r = 0;
        if (img && img[0] == 'M' && img[1] == 'Z') {
            nt = img + *(const uint32_t *)(img + 0x3c);
            if (*(const uint16_t *)(nt + 24) == 0x20b) r = *(const uint64_t *)(nt + 24 + 72);
        }
        reserve = r > 0x40000000ULL ? 0x40000000u : (uint32_t)((r + 0xffff) & ~0xffffULL);
    }
    return reserve;
}

/* --------------------------------------------------------------------------
 * NtCreateThreadEx — Create a new thread
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtCreateThreadEx(
    HANDLE *ThreadHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    HANDLE ProcessHandle,
    PUSER_THREAD_START_ROUTINE StartRoutine,
    PVOID Parameter,
    ULONG CreateFlags,
    SIZE_T ZeroBits,
    SIZE_T StackSize,
    SIZE_T MaximumStackSize,
    PVOID AttributeList)
{
    if (ThreadHandle) *ThreadHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateThreadEx");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("StartRoutine", StartRoutine);
    DBG_SEP(); DBG_ARG_HEX("Parameter", Parameter);
    DBG_SEP(); DBG_ARG_UINT("CreateFlags", CreateFlags);
    DBG_SEP(); DBG_ARG_UINT("ZeroBits", ZeroBits);
    DBG_SEP(); DBG_ARG_UINT("StackSize", StackSize);
    DBG_SEP(); DBG_ARG_UINT("MaximumStackSize", MaximumStackSize);
    DBG_SEP(); DBG_ARG_HEX("AttributeList", AttributeList);
    DBG_END_ARGS();
    (void)DesiredAccess; (void)ObjectAttributes; (void)ZeroBits;

    if (!ThreadHandle || !StartRoutine)
        return STATUS_INVALID_PARAMETER;

    /* The kernel takes this as the reservation (>= 1 MB) and commits 64 KB of
     * it up front, the rest on first touch (lazy stack growth), so the
     * larger of reserve and commit is what we ask for. */
    uint32_t stack = (MaximumStackSize > StackSize) ? (uint32_t)MaximumStackSize : (uint32_t)StackSize;
    int target_pid = 0;
    int is_current = 0;
    int tid;
    PUSER_THREAD_START_ROUTINE kernel_start = StartRoutine;
    PVOID kernel_param = Parameter;
    myos_thread_start_context_t *start_ctx = NULL;
    uint32_t myos_create_flags = CreateFlags &
        (THREAD_CREATE_FLAGS_CREATE_SUSPENDED |
         THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH |
         THREAD_CREATE_FLAGS_LOADER_WORKER |
         THREAD_CREATE_FLAGS_SKIP_LOADER_INIT |
         THREAD_CREATE_FLAGS_INITIAL_THREAD);

    if (!resolve_process_handle(ProcessHandle, &target_pid, &is_current)) {
        return STATUS_INVALID_HANDLE;
    }

    /* Preserve the caller's 32-bit stack reservation request before clamping `stack`
     * for the 64-bit host path: MaximumStackSize==0 means "use the PE default
     * SizeOfStackReserve (stack_reserve32, >= 1 MB)" (raised to StackSize if larger).
     * Clamping stack==0 to 64 KB first previously gave every WoW64 worker thread a
     * 64 KB 32-bit stack instead of stack_reserve32, causing deep 32-bit users like
     * atioglxx.dll's shader compiler to overflow into the adjacent 64-bit stack. */
    uint32_t stack32_req = (MaximumStackSize > 0)
        ? stack
        : ((StackSize > 0x100000) ? (uint32_t)StackSize : 0);

    /* No reservation named: as much as the program file asks for, on Windows.  Chrome and Firefox say 8 MB there; their
     * threads (and the ones graphics drivers start in them) had the kernel's 1 MB, and a thread of Chrome's graphics process
     * ran out of it (user, 2026-12-23).  It is address space only, memory comes with the first touch. */
    if (is_current && MaximumStackSize == 0) {
        uint32_t reserve = default_stack_reserve();
        if (stack < reserve) stack = reserve;
    }
    if (stack == 0) stack = 64 * 1024;

    if (is_current) {
        start_ctx = (myos_thread_start_context_t *)myos_alloc(sizeof(*start_ctx));
        if (!start_ctx) return STATUS_NO_MEMORY;
        start_ctx->start = StartRoutine;
        start_ctx->param = Parameter;
        start_ctx->stack32 = 0;
#if defined(MYOS_HAS_WOW64)
        if (myos_wow64_is_process())
        {
            /* the requested size is that of the 32-bit stack; the 64-bit side gets a fixed one */
            start_ctx->stack32 = (ULONG)stack32_req;
            stack = 1024 * 1024;
        }
#endif
        kernel_start = (PUSER_THREAD_START_ROUTINE)myos_thread_start_trampoline;
        kernel_param = start_ctx;

        tid = myos_thread_create_remote((uint32_t)target_pid, (void (*)(void *))kernel_start,
                                        kernel_param, stack, myos_create_flags);
    } else {
#if defined(MYOS_HAS_WOW64)
        /* a thread in another, 32-bit process: its start address is 32-bit code */
        if (myos_wow64_is_pid((ULONG)target_pid) && !((uintptr_t)kernel_start >> 32) && !((uintptr_t)kernel_param >> 32))
            myos_create_flags |= 0x00010000u;   /* THREAD_CREATE_FLAGS_MYOS_ENTRY32 */
#endif
        tid = myos_thread_create_remote((uint32_t)target_pid, (void (*)(void *))kernel_start,
                                        kernel_param, stack, myos_create_flags);
    }
    if (tid < 0) {
        if (start_ctx) myos_free(start_ctx);
        return STATUS_UNSUCCESSFUL;
    }
#if defined(MYOS_HAS_WOW64)
    if (is_current && (CreateFlags & THREAD_CREATE_FLAGS_CREATE_SUSPENDED) && myos_wow64_is_process())
    {
        extern void myos_wow64_thread_created(ULONG tid);
        myos_wow64_thread_created((ULONG)tid);
    }
#endif

    ntdll_myos_register_thread_info(tid, target_pid, StartRoutine, myos_thread_teb_alias(tid),
                                    (CreateFlags & THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER) ? 1 : 0);
    ntdll_myos_set_thread_suspend_count(tid,
                                        (CreateFlags & THREAD_CREATE_FLAGS_CREATE_SUSPENDED) ? 1u : 0u);
    fill_thread_attribute_outputs((PPS_ATTRIBUTE_LIST)AttributeList, target_pid, tid);
    *ThreadHandle = (HANDLE)(intptr_t)myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, tid);
    {
        extern void ntdll_handle_note_thread(HANDLE handle, int on);
        ntdll_handle_note_thread(*ThreadHandle, 1);
    }
    if (myos_getenv("MYOS_THREAD_NAME_TRACE")) { /* diagnostic: [THREAD-START] */
        char line[128];
        snprintf(line, sizeof(line), "[THREAD-START] tid=%d by=%d start=%p param=%p\n", tid, myos_thread_self(), (void *)StartRoutine, Parameter);
        myos_print(line);
    }
    if ((intptr_t)*ThreadHandle <= 0) {
        ntdll_myos_note_raw_id_handle(tid);    /* the kernel table had no room: a raw id as handle */
        *ThreadHandle = (HANDLE)myos_nth_rawid(tid);
    }
    if (!thread_hide_from_debugger_get_tid(tid))
        ntdll_debug_notify_thread_create(target_pid, tid, (HANDLE)myos_nth_rawid(tid), StartRoutine);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtTerminateThread — Terminate a thread
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtTerminateThread(HANDLE ThreadHandle, NTSTATUS ExitStatus)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtTerminateThread"); DBG_ARG_HEX("ThreadHandle", ThreadHandle); DBG_SEP(); DBG_ARG_INT("ExitStatus", ExitStatus); DBG_END_ARGS();
    int tid = 0;
    if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
        return STATUS_INVALID_HANDLE;
    myos_waddr_check_thread_exit((DWORD)tid);
    if (tid == current_thread_id()) {
        {
            /* I/O rundown (2026-11-25): this thread's requests on handles not bound to a completion port
             * end with it, while its stack - often their OVERLAPPED's home - is still there (Windows'
             * IoCancelThreadIo); a late completion wrote a freed or reused stack page before */
            extern void ntdll_dir_notify_thread_rundown(int tid);
            extern int ntdll_named_pipe_thread_rundown(int tid);
            extern int ntdll_afd_thread_rundown(int tid);
            ntdll_dir_notify_thread_rundown(tid);
            ntdll_named_pipe_thread_rundown(tid);
            ntdll_afd_thread_rundown(tid);
        }
        cleanup_current_thread_win32_state();
        myos_loader_release_current_thread_locks();
        if (!thread_hide_from_debugger_get_tid(tid))
            ntdll_debug_notify_thread_exit(current_process_id(), tid, ExitStatus);
        {
            thread_meta_t *meta = thread_meta_lookup(tid);
            if (meta) { meta->exit_status = ExitStatus; meta->exited = 1; }
        }
        myos_thread_exit((int)ExitStatus);
        return STATUS_SUCCESS; /* never reached */
    }
    if (!thread_hide_from_debugger_get_tid(tid))
        ntdll_debug_notify_thread_exit(thread_owner_pid(ThreadHandle), tid, ExitStatus);
    if (myos_thread_cancel(tid) != 0) return STATUS_INVALID_HANDLE;
    {
        thread_meta_t *meta = thread_meta_lookup(tid);
        if (meta) { meta->exit_status = ExitStatus; meta->exited = 1; }
    }
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * RtlExitUserThread — Exit current thread
 * -------------------------------------------------------------------------- */
/* --------------------------------------------------------------------------
 * NtDelayExecution — Sleep for a specified duration
 * -------------------------------------------------------------------------- */
extern void ntdll_myos_deliver_pending_apcs(void);
extern int  ntdll_myos_has_pending_apc(void);
extern int  ntdll_myos_get_apc_wait_handle(void);

NTSTATUS __stdcall NtDelayExecution(UCHAR Alertable, PLARGE_INTEGER DelayInterval)
{
    uint64_t wait_start_us = myos_timer_get_monotonic_us();
    void *caller = __builtin_return_address(0);
    NTSTATUS status = STATUS_SUCCESS;
    uint32_t ms = 0;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDelayExecution"); DBG_ARG_UINT("Alertable", Alertable); DBG_SEP(); DBG_ARG_HEX("DelayInterval", DelayInterval); DBG_END_ARGS();

    /* Alertable + pending APC → deliver now and return STATUS_USER_APC
     * (kernelbase translates this to WAIT_IO_COMPLETION). */
    if (Alertable && ntdll_myos_has_pending_apc()) {
        ntdll_myos_deliver_pending_apcs();
        return STATUS_USER_APC;
    }

    /* NT times are in 100-nanosecond intervals.
     * NULL or TIMEOUT_INFINITE = sleep forever (Wine: SleepEx(INFINITE)),
     * Negative = relative, Positive = absolute system time.
     * Convert to MyOS milliseconds, rounding up so short sleeps still sleep. */
    int64_t interval = DelayInterval ? DelayInterval->QuadPart : 0x7fffffffffffffffLL;
    int infinite = 0;

    if (!DelayInterval || interval == 0x7fffffffffffffffLL) {
        infinite = 1;
    } else if (interval < 0) {
        uint64_t rel = (interval == (-0x7fffffffffffffffLL - 1)) ? (uint64_t)0x7fffffffffffffffULL
                                                                : (uint64_t)(-interval);
        /* Truncate like the original port: sub-millisecond sleeps become a
         * yield (the 100 Hz tick would otherwise stretch them to 10 ms). */
        uint64_t rel_ms = rel / 10000ULL;
        if (rel_ms >= 0x7fffffffULL) infinite = 1;
        else ms = (uint32_t)rel_ms;
    } else if (interval == 0) {
        ms = 0;
    } else {
        /* Absolute time: convert into a relative delay against the system clock. */
        extern NTSTATUS __stdcall NtQuerySystemTime(PLARGE_INTEGER);
        LARGE_INTEGER now;
        int64_t delta;
        now.QuadPart = 0;
        NtQuerySystemTime(&now);
        delta = interval - now.QuadPart;
        if (delta <= 0) ms = 0;
        else {
            uint64_t rel_ms = ((uint64_t)delta + 9999ULL) / 10000ULL;
            if (rel_ms >= 0x7fffffffULL) infinite = 1;
            else ms = (uint32_t)rel_ms;
        }
    }

    if (infinite) {
        if (Alertable) {
            int apc_wait = ntdll_myos_get_apc_wait_handle();
            if (apc_wait < 0) return STATUS_UNSUCCESSFUL;
            for (;;) {
                if (myos_wait_single(apc_wait, -1) == 0) {
                    ntdll_myos_deliver_pending_apcs();
                    return STATUS_USER_APC;
                }
                myos_task_yield();
            }
        }
        for (;;) myos_timer_usleep(3600ULL * 1000000ULL);
    }

#if MYOS_WINE_INPUT_HANG_DEBUG
    if (ms >= 5000) {
        char line[224];

        snprintf(line, sizeof(line),
                 "[WINE-HANG:sleep-begin t=%llu.%03llu] pid=%u tid=%u alert=%u request_ms=%lu caller=%p\n",
                 (wait_start_us / 1000000ULL), (wait_start_us / 1000ULL) % 1000ULL,
                 (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
                 (unsigned)Alertable, (unsigned long)ms, caller);
        myos_wine_debug_print(line);
    }
#endif

    if (ms == 0) {
        myos_task_yield();
    } else if (Alertable) {
        int apc_wait = ntdll_myos_get_apc_wait_handle();
        if (apc_wait < 0) return STATUS_UNSUCCESSFUL;

        if (myos_wait_single(apc_wait, (int)ms) == 0) {
            ntdll_myos_deliver_pending_apcs();
            return STATUS_USER_APC;
        }
    } else {
        myos_timer_usleep((uint64_t)ms * 1000ULL);
    }

#if MYOS_WINE_INPUT_HANG_DEBUG
    if (ms >= 5000) {
        char line[224];
        uint64_t dt_us = myos_timer_get_monotonic_us() - wait_start_us;

        snprintf(line, sizeof(line),
                 "[WINE-HANG:sleep t=%llu.%03llu] pid=%u tid=%u alert=%u request_ms=%lu status=0x%lx dt=%llu.%03llu caller=%p\n",
                 (wait_start_us / 1000000ULL), (wait_start_us / 1000ULL) % 1000ULL,
                 (unsigned)myos_get_pid(), (unsigned)myos_thread_self(),
                 (unsigned)Alertable, (unsigned long)ms, status,
                 dt_us / 1000000ULL, (dt_us / 1000ULL) % 1000ULL, caller);
        myos_wine_debug_print(line);
    }
#endif

    /* Re-check for APCs that arrived during sleep. */
    if (Alertable && ntdll_myos_has_pending_apc()) {
        ntdll_myos_deliver_pending_apcs();
        return STATUS_USER_APC;
    }

#if MYOS_WINE_SLOW_WAIT_DEBUG
    {
        uint64_t dt_us = myos_timer_get_monotonic_us() - wait_start_us;
        uint64_t requested_us = (uint64_t)ms * 1000ULL;
        if (dt_us >= MYOS_WINE_SLOW_WAIT_US &&
            (!requested_us || dt_us >= requested_us + MYOS_WINE_SLOW_TIMEOUT_US)) {
            char line[240];
            snprintf(line, sizeof(line),
                     "[NTDLL-WAIT-SLOW] NtDelayExecution alertable=%u request_ms=%lu status=0x%lx dt=%llu.%03llu pid=%u tid=%u caller=%p\n",
                     (unsigned)Alertable, (unsigned long)ms, status,
                     dt_us / 1000000ULL, (dt_us / 1000ULL) % 1000ULL,
                     (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), caller);
            myos_wine_debug_print(line);
        }
    }
#endif

    return status;
}

/* --------------------------------------------------------------------------
 * NtYieldExecution — Yield CPU to other threads
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtYieldExecution(void)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtYieldExecution"); DBG_END_ARGS();
#if MYOS_WINE_YIELD_BACKOFF
    {
        static volatile unsigned long yield_count;
        unsigned long count = __sync_add_and_fetch(&yield_count, 1);

        if ((count & 63) == 0)
            myos_sleep(1);
        else
            myos_task_yield();
    }
#else
    myos_task_yield();
#endif
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtQueryInformationThread — Query thread information
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtQueryInformationThread(
    HANDLE ThreadHandle,
    THREADINFOCLASS ThreadInformationClass,
    PVOID ThreadInformation,
    ULONG ThreadInformationLength,
    PULONG ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryInformationThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("ThreadInformationClass", ThreadInformationClass);
    DBG_SEP(); DBG_ARG_HEX("ThreadInformation", ThreadInformation);
    DBG_SEP(); DBG_ARG_UINT("ThreadInformationLength", ThreadInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    switch ((int)ThreadInformationClass) {
        case ThreadBasicInformation: {
            if (ThreadInformationLength < sizeof(THREAD_BASIC_INFORMATION))
                return STATUS_BUFFER_TOO_SMALL;
            THREAD_BASIC_INFORMATION *info = (THREAD_BASIC_INFORMATION *)ThreadInformation;
            memset(info, 0, sizeof(*info));
            info->ExitStatus = STATUS_PENDING;
            {
                int tid = handle_to_tid_local(ThreadHandle);
                thread_meta_t *meta = thread_meta_lookup(tid);
                if (meta && meta->exited) info->ExitStatus = meta->exit_status;
                else if (tid > 0 && tid != current_thread_id() && !myos_task_alive((uint32_t)tid)) {
                    /* a thread that never reached NtTerminateThread - the kernel ended it (a crash, the
                     * last page of its stack) - or one of another process: the kernel's exit code.
                     * Reporting success made a killed thread look like one that ended normally. */
                    int32_t kcode = 0;
                    if (myos_task_exit_status((uint32_t)tid, &kcode) == 0) info->ExitStatus = (NTSTATUS)kcode;
                    else info->ExitStatus = meta ? meta->exit_status : STATUS_SUCCESS;
                }
            }
            info->TebBaseAddress = (PVOID)(uintptr_t)thread_teb_address(ThreadHandle);
            /* A thread of this process that has ended (or is not set up yet) has
             * no TEB mapping: report none.  The loader walks every thread's TEB
             * when a DLL with TLS is loaded (alloc_tls_slot) and skips threads
             * without one; a stale address crashed Chrome while chrome.dll loaded. */
            if (info->TebBaseAddress &&
                thread_owner_pid(ThreadHandle) == current_process_id() &&
                !myos_vmm_is_mapped((uint64_t)(uintptr_t)info->TebBaseAddress))
                info->TebBaseAddress = NULL;
            info->ClientId.UniqueProcess = (HANDLE)(intptr_t)thread_owner_pid(ThreadHandle);
            info->ClientId.UniqueThread = (HANDLE)(intptr_t)handle_to_tid_local(ThreadHandle);
            info->Priority = thread_prio_get(ThreadHandle);
            info->BasePriority = thread_prio_get(ThreadHandle);
            info->AffinityMask = thread_affinity_mask(ThreadHandle);
            if (ReturnLength) *ReturnLength = sizeof(*info);
            return STATUS_SUCCESS;
        }

        case ThreadAffinityMask: {
            uintptr_t affinity;
            NTSTATUS status = thread_probe_return_length_ptr(ReturnLength);

            if (status != STATUS_SUCCESS) return status;
            if (ThreadInformationLength != sizeof(affinity))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!thread_user_range_mapped(ThreadInformation, sizeof(affinity)))
                return STATUS_ACCESS_VIOLATION;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, NULL))
                return STATUS_INVALID_HANDLE;

            affinity = thread_affinity_mask(ThreadHandle);
            *(uintptr_t *)ThreadInformation = affinity;
            if (ReturnLength) *ReturnLength = sizeof(affinity);
            return STATUS_SUCCESS;
        }

        case ThreadPriority:
        case ThreadBasePriority: {
            if (ThreadInformationLength < sizeof(LONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            *(LONG *)ThreadInformation = thread_prio_get(ThreadHandle);
            if (ReturnLength) *ReturnLength = sizeof(LONG);
            return STATUS_SUCCESS;
        }

        case ThreadPagePriority:
            if (ThreadInformationLength < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            *(ULONG *)ThreadInformation = 5;           /* MEMORY_PRIORITY_NORMAL, see the set side */
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;

        case ThreadActualBasePriority:
            if (ThreadInformationLength < sizeof(LONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            *(LONG *)ThreadInformation = thread_prio_get(ThreadHandle);
            if (ReturnLength) *ReturnLength = sizeof(LONG);
            return STATUS_SUCCESS;

        case ThreadIsIoPending: {
            if (ThreadInformationLength < sizeof(ULONG))
                return STATUS_BUFFER_TOO_SMALL;
            *(ULONG *)ThreadInformation = 0; /* No I/O pending */
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;
        }

        case ThreadIsTerminated: {
            int tid;
            NTSTATUS status = thread_probe_return_length_ptr(ReturnLength);

            if (status != STATUS_SUCCESS) return status;
            if (ThreadInformationLength != sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!thread_user_range_mapped(ThreadInformation, sizeof(ULONG)))
                return STATUS_ACCESS_VIOLATION;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
                return STATUS_INVALID_HANDLE;

            *(ULONG *)ThreadInformation = myos_task_alive((uint32_t)tid) ? 0 : 1;
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;
        }

        case ThreadTimes: {
            KERNEL_USER_TIMES info;
            uint64_t t[4] = { 0, 0, 0, 0 };
            int tid = 0;
            if (ThreadInformationLength < sizeof(info))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid)) return STATUS_INVALID_HANDLE;
            if (myos_task_times((uint32_t)tid, 0, t)) t[0] = t[1] = thread_create_time(ThreadHandle);
            info.CreateTime.QuadPart = (LONGLONG)t[0];
            info.ExitTime.QuadPart = (LONGLONG)t[1];
            info.KernelTime.QuadPart = (LONGLONG)t[2];
            info.UserTime.QuadPart = (LONGLONG)t[3];
            memcpy(ThreadInformation, &info, sizeof(info));
            if (ReturnLength) *ReturnLength = sizeof(info);
            return STATUS_SUCCESS;
        }

        case 23: {   /* ThreadCycleTime (QueryThreadCycleTime): see ProcessCycleTime in ntdll_myos_process.c */
            extern uint64_t ntdll_myos_time_to_cycles(uint64_t t);
            struct { ULONGLONG AccumulatedCycles; ULONGLONG CurrentCycleCount; } info;
            uint64_t t[4] = { 0, 0, 0, 0 };
            int tid = 0;
            if (ThreadInformationLength < sizeof(info)) return STATUS_INFO_LENGTH_MISMATCH;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid)) return STATUS_INVALID_HANDLE;
            myos_task_times((uint32_t)tid, 0, t);
            info.AccumulatedCycles = ntdll_myos_time_to_cycles(t[2] + t[3]);
            info.CurrentCycleCount = 0;
            memcpy(ThreadInformation, &info, sizeof(info));
            if (ReturnLength) *ReturnLength = sizeof(info);
            return STATUS_SUCCESS;
        }

        case ThreadQuerySetWin32StartAddress: {
            if (ThreadInformationLength < sizeof(void *))
                return STATUS_INFO_LENGTH_MISMATCH;
            *(void **)ThreadInformation = thread_start_address(ThreadHandle);
            if (ReturnLength) *ReturnLength = sizeof(void *);
            return STATUS_SUCCESS;
        }

        case ThreadGroupInformation: {
            GROUP_AFFINITY affinity;
            NTSTATUS status = thread_probe_return_length_ptr(ReturnLength);

            if (status != STATUS_SUCCESS) return status;
            if (ThreadInformationLength != sizeof(affinity))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!thread_user_range_mapped(ThreadInformation, sizeof(affinity)))
                return STATUS_ACCESS_VIOLATION;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, NULL))
                return STATUS_INVALID_HANDLE;

            memset(&affinity, 0, sizeof(affinity));
            affinity.Mask = thread_affinity_mask(ThreadHandle);
            affinity.Group = 0; /* Wine only supports a single processor group here. */
            memcpy(ThreadInformation, &affinity, sizeof(affinity));
            if (ReturnLength) *ReturnLength = sizeof(affinity);
            return STATUS_SUCCESS;
        }

        case ThreadAmILastThread: {
            if (ThreadInformationLength < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            /* MyOS is single-thread-per-task currently → always yes. */
            *(ULONG *)ThreadInformation = thread_is_last(ThreadHandle);
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;
        }

        case ThreadPriorityBoost:
            if (ThreadInformationLength < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            *(ULONG *)ThreadInformation = thread_priority_boost_get(ThreadHandle);
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;

        case ThreadIdealProcessorEx: {
            PROCESSOR_NUMBER number;
            NTSTATUS status = thread_probe_return_length_ptr(ReturnLength);

            if (status != STATUS_SUCCESS) return status;
            if (ThreadInformationLength != sizeof(number))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!thread_user_range_mapped(ThreadInformation, sizeof(number)))
                return STATUS_ACCESS_VIOLATION;

            memset(&number, 0, sizeof(number));
            if ((intptr_t)ThreadHandle == -2) number.Number = *THREAD_IDEAL_PROCESSOR;
            memcpy(ThreadInformation, &number, sizeof(number));
            if (ReturnLength) *ReturnLength = sizeof(number);
            return STATUS_SUCCESS;
        }

        case ThreadIdealProcessor:
        case ThreadEnableAlignmentFaultFixup:
            return STATUS_INVALID_INFO_CLASS;

        case ThreadHideFromDebugger: {
            int tid;
            NTSTATUS status = thread_probe_return_length_ptr(ReturnLength);

            if (status != STATUS_SUCCESS) return status;
            if (ThreadInformationLength != sizeof(UCHAR))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!thread_user_range_mapped(ThreadInformation, sizeof(UCHAR)))
                return STATUS_ACCESS_VIOLATION;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
                return STATUS_INVALID_HANDLE;

            *(UCHAR *)ThreadInformation = thread_hide_from_debugger_get_tid(tid) ? 1 : 0;
            if (ReturnLength) *ReturnLength = sizeof(UCHAR);
            return STATUS_SUCCESS;
        }

        case ThreadSuspendCount:
        {
            int tid;

            if (ThreadInformationLength < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
                return STATUS_INVALID_HANDLE;
            *(ULONG *)ThreadInformation = ntdll_myos_get_thread_suspend_count(tid);
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;
        }

        case ThreadDescriptorTableEntry: {
            THREAD_DESCRIPTOR_INFORMATION *info = (THREAD_DESCRIPTOR_INFORMATION *)ThreadInformation;
            if (ThreadInformationLength < sizeof(*info))
                return STATUS_INFO_LENGTH_MISMATCH;
            memset(&info->Entry, 0, sizeof(info->Entry));
            if (ReturnLength) *ReturnLength = sizeof(*info);
            return STATUS_SUCCESS;
        }

        case ThreadWow64Context:
#if defined(MYOS_HAS_WOW64)
            if (myos_wow64_is_process())
            {
                void *teb = (ThreadHandle == (HANDLE)(intptr_t)-2) ? (void *)NtCurrentTeb()
                                                                   : (void *)thread_teb_address(ThreadHandle);
                NTSTATUS st = myos_wow64_get_context(teb, ThreadInformation, ThreadInformationLength);
                if (!st && ReturnLength) *ReturnLength = ThreadInformationLength;
                return st;
            }
#endif
            if (ReturnLength) *ReturnLength = 0;
            return STATUS_NOT_SUPPORTED;

        case ThreadNameInformation: {
            int tid = handle_to_tid_local(ThreadHandle);
            thread_meta_t *meta = thread_meta_lookup(tid);
            THREAD_NAME_INFORMATION *info = (THREAD_NAME_INFORMATION *)ThreadInformation;
            WCHAR *buffer = NULL;
            USHORT name_len = meta ? meta->name_len : 0;

            if (ThreadInformationLength < sizeof(*info))
                return STATUS_BUFFER_TOO_SMALL;

            if (info->ThreadName.Buffer &&
                info->ThreadName.MaximumLength >= (USHORT)(name_len + sizeof(WCHAR))) {
                buffer = info->ThreadName.Buffer;
            } else if (ThreadInformationLength >= sizeof(*info) + name_len + sizeof(WCHAR)) {
                buffer = (WCHAR *)((char *)ThreadInformation + sizeof(*info));
                info->ThreadName.MaximumLength = (USHORT)(name_len + sizeof(WCHAR));
            }

            info->ThreadName.Length = name_len;
            info->ThreadName.Buffer = buffer;
            if (buffer) {
                if (meta && name_len) memcpy(buffer, meta->name, name_len);
                buffer[name_len / sizeof(WCHAR)] = 0;
            }
            if (ReturnLength) *ReturnLength = sizeof(*info) + name_len + sizeof(WCHAR);
            return STATUS_SUCCESS;
        }

        default:
            return STATUS_NOT_IMPLEMENTED;
    }
}

/* --------------------------------------------------------------------------
 * NtSetInformationThread — Set thread information (stub)
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtSetInformationThread(
    HANDLE ThreadHandle,
    THREADINFOCLASS ThreadInformationClass,
    PVOID ThreadInformation,
    ULONG ThreadInformationLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("ThreadInformationClass", ThreadInformationClass);
    DBG_SEP(); DBG_ARG_HEX("ThreadInformation", ThreadInformation);
    DBG_SEP(); DBG_ARG_UINT("ThreadInformationLength", ThreadInformationLength);
    DBG_END_ARGS();
    switch ((int)ThreadInformationClass) {
        case ThreadPriority:
        case ThreadBasePriority:
            if (ThreadInformationLength < sizeof(LONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            {
                /* kernelbase's SetThreadPriority passes its argument on unchanged, and that may be
                 * THREAD_MODE_BACKGROUND_BEGIN (0x10000) / _END (0x20000): the request to lower the
                 * thread's I/O and memory priority, not a priority level.  MyOS has no such mode;
                 * the request succeeds and the priority stays what it was.  It used to be stored
                 * as the priority, GetThreadPriority then returned 65536, and Chromium's thread
                 * start (base::PlatformThread, a CHECK on that value) ended every program built on
                 * it at its first background thread.  Other values that are no priority level
                 * are refused like Windows does. */
                LONG pri = *(LONG *)ThreadInformation;
                if (pri == 0x10000 || pri == 0x20000) return STATUS_SUCCESS;
                if (!(pri == 15 || pri == -15 || (pri >= -7 && pri <= 6))) return STATUS_INVALID_PARAMETER;
                thread_prio_set(ThreadHandle, pri);
            }
            return STATUS_SUCCESS;
        case ThreadAffinityMask:
            if (ThreadInformationLength < sizeof(uintptr_t))
                return STATUS_INFO_LENGTH_MISMATCH;
            return thread_affinity_set(ThreadHandle, *(uintptr_t *)ThreadInformation);
        case ThreadPriorityBoost:
            if (ThreadInformationLength < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            thread_priority_boost_set(ThreadHandle, *(ULONG *)ThreadInformation);
            return STATUS_SUCCESS;
        case ThreadImpersonationToken: {
            HANDLE token_handle;
            int tid;
            int token_id = -1;
            int h;

            if (!ThreadInformation || ThreadInformationLength < sizeof(HANDLE))
                return STATUS_INFO_LENGTH_MISMATCH;

            tid = (intptr_t)ThreadHandle == -2 ? myos_thread_self() : 0;
            if (!tid) {
                extern int ntdll_myos_resolve_thread_handle(HANDLE, int *);
                if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
                    tid = (int)(intptr_t)ThreadHandle;
            }
            if (tid <= 0) return STATUS_INVALID_HANDLE;

            token_handle = *(HANDLE *)ThreadInformation;
            if (!token_handle) {
                return (myos_token_revert_thread((uint32_t)tid) == 0) ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
            }

            h = (int)(intptr_t)token_handle;
            if (h > 0 && myos_handle_get_type(h) == MYOS_HANDLE_TYPE_TOKEN)
                token_id = myos_handle_get_id(h);

            if (token_id < 0) return STATUS_INVALID_HANDLE;
            return (myos_token_impersonate_thread((uint32_t)tid, token_id, 2) == 0) ?
                   STATUS_SUCCESS : STATUS_ACCESS_DENIED;
        }
        case ThreadHideFromDebugger:
            if (ThreadInformationLength != 0)
                return STATUS_INFO_LENGTH_MISMATCH;
            return thread_hide_from_debugger_set(ThreadHandle, 1);
        case ThreadNameInformation:
        case ThreadWineNativeThreadName:
            if (ThreadInformationLength < sizeof(THREAD_NAME_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            thread_name_set(ThreadHandle, &((THREAD_NAME_INFORMATION *)ThreadInformation)->ThreadName);
            return STATUS_SUCCESS;
        case ThreadWow64Context:
#if defined(MYOS_HAS_WOW64)
            if (myos_wow64_is_process())
            {
                void *teb = (ThreadHandle == (HANDLE)(intptr_t)-2) ? (void *)NtCurrentTeb()
                                                                   : (void *)thread_teb_address(ThreadHandle);
                return myos_wow64_set_context(teb, ThreadInformation, ThreadInformationLength);
            }
#endif
            return STATUS_NOT_SUPPORTED;
        case ThreadZeroTlsCell: {
            /* Wine: clear the given TLS slot in every thread of the current
             * process (kernelbase TlsFree relies on this). */
            ULONG index;
            int pid = current_process_id();
            int self_tid = current_thread_id();
            uintptr_t own_teb = (uintptr_t)NtCurrentTeb();

            if (!ThreadInformation || ThreadInformationLength != sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            if ((intptr_t)ThreadHandle != -2 && (intptr_t)ThreadHandle != -1) {
                int tid = 0;
                if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
                    return STATUS_INVALID_HANDLE;
                if (tid != self_tid) return STATUS_ACCESS_DENIED;
            }
            index = *(ULONG *)ThreadInformation;
            if (index >= 64 + 1024) return STATUS_INVALID_PARAMETER;

            /* Collect candidate TEBs under the lock, but write to them only
             * after releasing it: a fault on a stale TEB inside the locked
             * region would dispatch an exception that re-enters ntdll and
             * deadlocks on thread_meta_lock (salamand.exe freeze). */
            uintptr_t tebs[256];
            int teb_count = 0;
            thread_meta_lock_acquire();
            for (thread_meta_t *m = thread_meta_head; m && teb_count < 256; m = m->next) {
                uintptr_t teb = m->teb_address;
                if (m->gone || m->owner_pid != pid || !teb) continue;
                if (m->exited) continue;
                if (m->tid != self_tid && !myos_task_alive((uint32_t)m->tid)) { thread_meta_gone_nolock(m); continue; }
                /* Only real TEB aliases of this process (never the remote/
                 * placeholder address a child's initial thread is registered with). */
                if (teb != own_teb && teb < MYOS_TEB_ALIAS_BASE) continue;
                tebs[teb_count++] = teb;
            }
            thread_meta_lock_release();
            for (int i = 0; i < teb_count; i++) {
                uintptr_t teb = tebs[i];
                if (myos_vm_page_prot((const void *)(teb + 0x1480)) < 0) continue;   /* unmapped */
                if (teb == own_teb) own_teb = 0;
                if (index < 64) {
                    ((void **)(teb + 0x1480))[index] = NULL;
                } else {
                    void **expansion = *(void ***)(teb + 0x1780);
                    if (expansion && myos_vm_page_prot((const void *)expansion) >= 0)
                        expansion[index - 64] = NULL;
                }
            }
            if (own_teb) {
                if (index < 64) {
                    ((void **)(own_teb + 0x1480))[index] = NULL;
                } else {
                    void **expansion = *(void ***)(own_teb + 0x1780);
                    if (expansion) expansion[index - 64] = NULL;
                }
            }
            return STATUS_SUCCESS;
        }
        case ThreadIdealProcessor:
            if (ThreadInformationLength != sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!ThreadInformation || *(ULONG *)ThreadInformation > 64)
                return STATUS_INVALID_PARAMETER;
            /* only a wish, the scheduler takes the processor that is free; the answer is the one before (64 = only ask) */
            if ((intptr_t)ThreadHandle == -2) {
                unsigned char before = *THREAD_IDEAL_PROCESSOR;
                if (*(ULONG *)ThreadInformation < 64) *THREAD_IDEAL_PROCESSOR = (unsigned char)*(ULONG *)ThreadInformation;
                return (NTSTATUS)before;
            }
            return STATUS_SUCCESS;
        case ThreadEnableAlignmentFaultFixup:
            if (ThreadInformationLength != sizeof(UCHAR))
                return STATUS_INFO_LENGTH_MISMATCH;
            return STATUS_SUCCESS;
        case ThreadPowerThrottlingState:
        case ThreadManageWritesToExecutableMemory:
            return STATUS_SUCCESS;
        case ThreadPagePriority:
            /* SetThreadInformation(ThreadMemoryPriority): 1 (very low) .. 5 (normal).  The memory
             * manager has no page priorities; the value is accepted and a query answers "normal". */
            if (ThreadInformationLength != sizeof(ULONG)) return STATUS_INFO_LENGTH_MISMATCH;
            if (!ThreadInformation || *(ULONG *)ThreadInformation < 1 || *(ULONG *)ThreadInformation > 5)
                return STATUS_INVALID_PARAMETER;
            return STATUS_SUCCESS;
        case ThreadGroupInformation: {
            const GROUP_AFFINITY *aff = (const GROUP_AFFINITY *)ThreadInformation;
            if (!aff || ThreadInformationLength != sizeof(*aff))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (aff->Group != 0) return STATUS_INVALID_PARAMETER;
            return thread_affinity_set(ThreadHandle, aff->Mask);
        }
        case ThreadQuerySetWin32StartAddress: {
            int tid = 0;
            thread_meta_t *meta;
            if (!ThreadInformation || ThreadInformationLength != sizeof(void *))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
                return STATUS_INVALID_HANDLE;
            meta = thread_meta_lookup(tid);
            if (meta) meta->start_address = *(void **)ThreadInformation;
            return STATUS_SUCCESS;
        }
        default:
            return STATUS_NOT_IMPLEMENTED;
    }
}

/* --------------------------------------------------------------------------
 * NtSuspendThread / NtResumeThread — see ntdll_myos_stubs.c (Tier 2)
 * -------------------------------------------------------------------------- */

/* --------------------------------------------------------------------------
 * NtGetCurrentProcessorNumber
 * -------------------------------------------------------------------------- */
ULONG __stdcall NtGetCurrentProcessorNumber(void)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtGetCurrentProcessorNumber"); DBG_END_ARGS();
    return 0; /* Single CPU on MyOS */
}
