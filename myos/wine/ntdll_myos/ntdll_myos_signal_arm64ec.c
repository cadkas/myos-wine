/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_signal_arm64.c - MyOS exception/signal bridge for ARM64
 *
 * ARM64 counterpart of ntdll_myos_signal.c.  Wine's own signal_arm64.c and
 * unwind.c (compiled into this ntdll.dll, linked first) provide
 * RtlCaptureContext, RtlRaiseException, RtlUnwind(Ex), RtlVirtualUnwind,
 * RtlLookupFunctionEntry, KiUser*Dispatcher and the setjmp/longjmp pair.
 * This file only supplies the MyOS pieces: NtRaiseException, NtContinue
 * (user-mode context restore), the __TRY jump-slot bridge and crash logging.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_debug.h"
#include "ntdll_myos_arch.h"
#include "dll_debug.h"

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);

#ifndef MYOS_WINE_EXCEPTION_DEBUG
#define MYOS_WINE_EXCEPTION_DEBUG 0
#endif
#ifndef MYOS_WINE_NTCONTINUE_DEBUG
#define MYOS_WINE_NTCONTINUE_DEBUG 1
#endif

extern int ntdll_fast_tid(void);   /* TEB based thread id, ntdll_myos_thread.c */

enum myos_signal_syscall_nr {
#define SYSCALL_ENTRY(id, name, handler) id,
#include "../../kernel/syscall_list.h"
#undef SYSCALL_ENTRY
};

typedef struct _EXCEPTION_RECORD {
    ULONG ExceptionCode;
    ULONG ExceptionFlags;
    struct _EXCEPTION_RECORD *ExceptionRecord;
    PVOID ExceptionAddress;
    ULONG NumberParameters;
    uintptr_t ExceptionInformation[15];
} EXCEPTION_RECORD, *PEXCEPTION_RECORD;

typedef struct __attribute__((aligned(16))) _ARM64_NEON128 {
    ULONGLONG Low;
    LONGLONG High;
} ARM64_NEON128;

/* Windows ARM64 CONTEXT (0x390 bytes).  X[29] = Fp, X[30] = Lr. */
typedef struct __attribute__((aligned(16))) _CONTEXT {
    ULONG ContextFlags;          /* 0x000 */
    ULONG Cpsr;                  /* 0x004 */
    ULONGLONG X[31];             /* 0x008  X0..X28, Fp (0xf0), Lr (0xf8) */
    ULONGLONG Sp;                /* 0x100 */
    ULONGLONG Pc;                /* 0x108 */
    ARM64_NEON128 V[32];         /* 0x110 */
    ULONG Fpcr;                  /* 0x310 */
    ULONG Fpsr;                  /* 0x314 */
    ULONG Bcr[8];                /* 0x318 */
    ULONGLONG Bvr[8];            /* 0x338 */
    ULONG Wcr[2];                /* 0x378 */
    ULONGLONG Wvr[2];            /* 0x380 */
} CONTEXT, *PCONTEXT;            /* 0x390 */

typedef struct _EXCEPTION_POINTERS {
    PEXCEPTION_RECORD ExceptionRecord;
    PCONTEXT ContextRecord;
} EXCEPTION_POINTERS, *PEXCEPTION_POINTERS;

#define CONTEXT_ARM64           0x00400000L
#define CONTEXT_CONTROL         (CONTEXT_ARM64 | 0x00000001L)
#define CONTEXT_INTEGER         (CONTEXT_ARM64 | 0x00000002L)
#define CONTEXT_FLOATING_POINT  (CONTEXT_ARM64 | 0x00000004L)
#define CONTEXT_FULL            (CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT)

#define CTX_FP(c) ((c)->X[29])
#define CTX_LR(c) ((c)->X[30])

/* ARM64 .pdata entry: BeginAddress + packed/unpacked unwind data */
typedef struct _RUNTIME_FUNCTION {
    ULONG BeginAddress;
    ULONG UnwindData;
} RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;

#define EXCEPTION_NONCONTINUABLE 0x01
#define STATUS_WINE_EXCEPTION_RAISED 0x80000100
#ifndef DBG_EXCEPTION_HANDLED
#define DBG_EXCEPTION_HANDLED ((NTSTATUS)0x00010001L)
#endif
#ifndef DBG_CONTINUE
#define DBG_CONTINUE ((NTSTATUS)0x00010002L)
#endif
#ifndef DBG_EXCEPTION_NOT_HANDLED
#define DBG_EXCEPTION_NOT_HANDLED ((NTSTATUS)0x80010001L)
#endif

extern void __stdcall RtlCaptureContext(PCONTEXT ctx);
extern NTSTATUS __stdcall NtQueryInformationThread(HANDLE ThreadHandle, THREADINFOCLASS ThreadInformationClass,
                                                   PVOID ThreadInformation, ULONG ThreadInformationLength,
                                                   PULONG ReturnLength);
extern NTSTATUS __stdcall NtTerminateProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus);
NTSTATUS __stdcall NtContinue(PCONTEXT context, UCHAR TestAlert);
NTSTATUS __stdcall NtRaiseException(PEXCEPTION_RECORD record, PCONTEXT context, UCHAR FirstChance);
extern void NTDLL_longjmp(void *buf, int retval);
extern PRUNTIME_FUNCTION __stdcall RtlLookupFunctionEntry(ULONGLONG ControlPc, ULONGLONG *ImageBase, void *HistoryTable);
extern void *__stdcall RtlVirtualUnwind(ULONG HandlerType, ULONGLONG ImageBase, ULONGLONG ControlPc,
                                        PRUNTIME_FUNCTION FunctionEntry, PCONTEXT ContextRecord,
                                        PVOID *HandlerData, ULONGLONG *EstablisherFrame, PVOID ContextPointers);
extern int ntdll_myos_current_process_id(void);

static int myos_signal_user_range_mapped(uintptr_t ptr, size_t size);
static void myos_log_exception_backtrace(PCONTEXT context);
static void myos_log_exception_ptrchase(PCONTEXT context);
static void myos_wine_exception_continue_syscall(void);

/* sp = a frame as the kernel builds it for a fault: CONTEXT at sp, EXCEPTION_RECORD at sp + 0x3b0 */
/* sp = an ARM64 CONTEXT whose Pc is x86-64 code */
__attribute__((naked, noreturn)) static void myos_enter_emulation_dispatcher(uintptr_t sp)
{
    __asm__("mov sp, x0\n\t"
            "b \"#KiUserEmulationDispatcher\"\n");
}

/* a naked C function: module-level assembly cannot define a function that C code of the same
 * file calls on ARM64EC (the compiler's weak '#name' declaration replaces the label) */
__attribute__((naked, noreturn)) void myos_enter_exception_dispatcher(uintptr_t sp)
{
    __asm__("mov sp, x0\n\t"
            "mov x29, #0\n\t"
            "mov x30, #0\n\t"
            "b \"#KiUserExceptionDispatcher\"\n");
}

/* ------------------------------------------------------------------------ */
/* logging                                                                   */

void myos_log_backtrace_here(void)
{
    CONTEXT ctx;
    memset(&ctx, 0, sizeof(ctx));
    RtlCaptureContext(&ctx);
    myos_log_exception_backtrace(&ctx);
}

static void myos_log_nt_exception(const char *tag, PEXCEPTION_RECORD record,
                                  PCONTEXT context, UCHAR first_chance,
                                  NTSTATUS status)
{
    char buf[360];
    uintptr_t p0 = 0, p1 = 0;
    unsigned params = 0;

    if (record)
    {
        params = record->NumberParameters;
        if (params > 0) p0 = record->ExceptionInformation[0];
        if (params > 1) p1 = record->ExceptionInformation[1];
    }
    snprintf(buf, sizeof(buf),
             "[NTDLL-EXC] %s pid=%u tid=%u first=%u code=0x%x flags=0x%x addr=%p "
             "pc=0x%llx sp=0x%llx x0=0x%llx lr=0x%llx params=%u p0=0x%llx p1=0x%llx\n",
             tag, (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), (unsigned)first_chance,
             record ? (unsigned)record->ExceptionCode : (unsigned)status,
             record ? (unsigned)record->ExceptionFlags : 0,
             record ? record->ExceptionAddress : NULL,
             context ? (unsigned long long)context->Pc : 0,
             context ? (unsigned long long)context->Sp : 0,
             context ? (unsigned long long)context->X[0] : 0,
             context ? (unsigned long long)CTX_LR(context) : 0,
             params, (unsigned long long)p0, (unsigned long long)p1);
    myos_print(buf);
    if (tag && tag[0] == 's') myos_log_exception_backtrace(context);
}

static void myos_log_hex_block(const char *tag, uintptr_t addr, size_t n)
{
    char line[128 * 2 + 80];
    int len;
    if (n > 128) n = 128;
    if (!myos_signal_user_range_mapped(addr, n)) return;
    len = snprintf(line, sizeof(line), "[PTRCHASE] %s %llx:", tag, (unsigned long long)addr);
    for (size_t i = 0; i < n; i++)
        len += snprintf(line + len, sizeof(line) - len, "%02x", ((unsigned char *)addr)[i]);
    line[len++] = '\n'; line[len] = 0;
    myos_print(line);
}
static void myos_log_chase_block(const char *tag, uintptr_t a, size_t n, int depth)
{
    if (a < 0x10000 || (a & 7) || !myos_signal_user_range_mapped(a, n)) return;
    myos_log_hex_block(tag, a, n);
    if (depth <= 0) return;
    for (size_t k = 0; k < n / 8; k++)
    {
        uintptr_t v = ((uintptr_t *)a)[k];
        char sub[48];
        if (v < 0x10000 || (v & 7) || !myos_signal_user_range_mapped(v, 64)) continue;
        snprintf(sub, sizeof(sub), "%s[%u]", tag, (unsigned)k);
        myos_log_chase_block(sub, v, depth >= 2 ? 128 : 64, depth - 1);
    }
}
static void myos_log_exception_ptrchase(PCONTEXT context)
{
    if (!context) return;
    myos_log_chase_block("fp",  CTX_FP(context) & ~7ULL, 128, 2);
    myos_log_chase_block("x19", context->X[19] & ~7ULL, 64, 1);
    myos_log_chase_block("x20", context->X[20] & ~7ULL, 64, 1);
    myos_log_chase_block("x21", context->X[21] & ~7ULL, 64, 1);
}

static int myos_signal_user_range_mapped(uintptr_t ptr, size_t size)
{
    uintptr_t start, end, page, last_page;

    if (!size) return 1;
    if (!ptr) return 0;
    start = ptr;
    end = start + size - 1u;
    if (end < start) return 0;
    if (end >= 0x0000800000000000ULL) return 0;      /* not a user-mode address */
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

/* ------------------------------------------------------------------------ */
/* __TRY / __EXCEPT bridge (ntdll_set_exception_jmp_buf & co.)               */

#define MYOS_EXCEPTION_JMP_SLOTS 128

typedef struct {
    volatile int tid;
    void *jmp;
    ULONG code;
    EXCEPTION_RECORD record;
    CONTEXT context;
    EXCEPTION_POINTERS pointers;
} myos_exception_jmp_slot_t;

static myos_exception_jmp_slot_t myos_exception_jmp_slots[MYOS_EXCEPTION_JMP_SLOTS];

static int myos_exception_current_tid(void)
{
    int tid = ntdll_fast_tid();
    if (tid <= 0) tid = (int)myos_get_pid();
    return tid;
}

static myos_exception_jmp_slot_t *myos_exception_get_jmp_slot(int create)
{
    int tid = myos_exception_current_tid();
    unsigned int i;

    if (tid <= 0) return NULL;
    for (i = 0; i < MYOS_EXCEPTION_JMP_SLOTS; i++)
        if (myos_exception_jmp_slots[i].tid == tid)
            return &myos_exception_jmp_slots[i];
    if (!create) return NULL;
    for (i = 0; i < MYOS_EXCEPTION_JMP_SLOTS; i++)
    {
        if (!myos_exception_jmp_slots[i].tid &&
            __sync_bool_compare_and_swap(&myos_exception_jmp_slots[i].tid, 0, tid))
        {
            myos_exception_jmp_slots[i].pointers.ExceptionRecord = &myos_exception_jmp_slots[i].record;
            myos_exception_jmp_slots[i].pointers.ContextRecord = &myos_exception_jmp_slots[i].context;
            return &myos_exception_jmp_slots[i];
        }
    }
    return NULL;
}

void __stdcall ntdll_set_exception_jmp_buf(void *jmp)
{
    myos_exception_jmp_slot_t *slot = myos_exception_get_jmp_slot(jmp != NULL);

    if (!slot) {
        if (MYOS_WINE_EXCEPTION_DEBUG) {
            char buf[120];
            snprintf(buf, sizeof(buf), "[NTDLL] exception jmp slot unavailable tid=%d jmp=%p\n",
                     myos_exception_current_tid(), jmp);
            myos_print(buf);
        }
        return;
    }
    slot->jmp = jmp;
    if (!jmp) {
        slot->code = 0;
        memset(&slot->record, 0, sizeof(slot->record));
        memset(&slot->context, 0, sizeof(slot->context));
    }
}

ULONG __stdcall ntdll_get_exception_jmp_code(void)
{
    myos_exception_jmp_slot_t *slot = myos_exception_get_jmp_slot(0);
    return slot ? slot->code : 0;
}

PEXCEPTION_POINTERS __stdcall ntdll_get_exception_jmp_pointers(void)
{
    myos_exception_jmp_slot_t *slot = myos_exception_get_jmp_slot(0);
    return slot ? &slot->pointers : NULL;
}

static void *myos_exception_capture_jmp_exception(PEXCEPTION_RECORD record, PCONTEXT context)
{
    myos_exception_jmp_slot_t *slot = myos_exception_get_jmp_slot(0);
    void *jmp;

    if (!slot || !slot->jmp) {
        if (MYOS_WINE_EXCEPTION_DEBUG) {
            char buf[160];
            snprintf(buf, sizeof(buf), "[NTDLL] exception jmp miss tid=%d slot=%p jmp=%p code=0x%x\n",
                     myos_exception_current_tid(), slot, slot ? slot->jmp : NULL,
                     record ? (unsigned)record->ExceptionCode : 0);
            myos_print(buf);
        }
        return NULL;
    }
    jmp = slot->jmp;
    slot->jmp = NULL;
    slot->code = record ? record->ExceptionCode : STATUS_UNSUCCESSFUL;
    memset(&slot->record, 0, sizeof(slot->record));
    memset(&slot->context, 0, sizeof(slot->context));
    if (record) memcpy(&slot->record, record, sizeof(slot->record));
    if (context) memcpy(&slot->context, context, sizeof(slot->context));
    slot->pointers.ExceptionRecord = &slot->record;
    slot->pointers.ContextRecord = &slot->context;
    return jmp;
}

BOOL __stdcall ntdll_try_exception_jmp(PEXCEPTION_RECORD record, PCONTEXT context)
{
    NTSTATUS status = record ? (NTSTATUS)record->ExceptionCode : STATUS_UNSUCCESSFUL;
    void *jmp;

    if (context && record && !record->ExceptionAddress)
        record->ExceptionAddress = (PVOID)(uintptr_t)context->Pc;

    jmp = myos_exception_capture_jmp_exception(record, context);
    if (!jmp) return FALSE;

    if (MYOS_WINE_EXCEPTION_DEBUG) {
        char buf[200];
        snprintf(buf, sizeof(buf), "[NTDLL] wine __TRY caught exception code=0x%x addr=%p pc=0x%llx sp=0x%llx\n",
                 (unsigned)status, record ? record->ExceptionAddress : NULL,
                 context ? (unsigned long long)context->Pc : 0,
                 context ? (unsigned long long)context->Sp : 0);
        myos_print(buf);
    }
    myos_wine_exception_continue_syscall();
    {
        /* Two kinds of jump buffers arrive here.  Try blocks of ARM64EC code (this ntdll, an
         * ARM64EC DLL) saved native registers with myos_ec_setjmpex.  x86-64 code (programs and
         * DLLs of the x86-64 build) called ntdll's _setjmp, whose buffer holds the x86-64
         * registers and an x86-64 return address: that one is restored by Wine's longjmp, which
         * continues in the emulator. */
        extern int myos_ec_is_code(uint64_t addr);
        extern void myos_ec_wine_longjmp(void *buf, int retval);   /* ntdll_myos_arm64ec.c */
        if (!myos_ec_is_code(((uint64_t *)jmp)[10])) myos_ec_wine_longjmp(jmp, 1);   /* _JUMP_BUFFER.Rip */
    }
    NTDLL_longjmp(jmp, 1);
    return TRUE;
}

/* tell the kernel that the current exception dispatch is over (nesting counter) */
static void myos_wine_exception_continue_syscall(void)
{
    myos_arch_syscall(NR_WINE_EXCEPTION_CONTINUE, 0, 0, 0, 0);
}

/* ------------------------------------------------------------------------ */
/* NtRaiseException / NtContinue                                             */

NTSTATUS ntdll_myos_debug_dispatch_exception_record(void *record_ptr, void *context_ptr, UCHAR first_chance)
{
    EXCEPTION_RECORD *record = (EXCEPTION_RECORD *)record_ptr;
    CONTEXT *context = (CONTEXT *)context_ptr;
    int pid, tid;
    UCHAR hidden_from_debugger = 0;

    if (!record) return DBG_EXCEPTION_NOT_HANDLED;
    pid = ntdll_myos_current_process_id();
    tid = myos_thread_self();
    if (tid <= 0) tid = pid;

    NtQueryInformationThread((HANDLE)(intptr_t)-2, ThreadHideFromDebugger,
                             &hidden_from_debugger, sizeof(hidden_from_debugger), NULL);
    if (!ntdll_debug_process_has_debug_port(pid) || hidden_from_debugger)
        return DBG_EXCEPTION_NOT_HANDLED;
    if (context && !record->ExceptionAddress)
        record->ExceptionAddress = (PVOID)(uintptr_t)context->Pc;
    return ntdll_debug_wait_for_exception(pid, tid, (NTSTATUS)record->ExceptionCode,
                                          record->ExceptionFlags, record->ExceptionRecord,
                                          record->ExceptionAddress, record->NumberParameters,
                                          record->ExceptionInformation, first_chance ? 1u : 0u);
}

NTSTATUS __stdcall NtRaiseException(PEXCEPTION_RECORD record, PCONTEXT context, UCHAR FirstChance)
{
    NTSTATUS status, debug_status;

    DBG_ENTER("NTDLL", "NtRaiseException");
    DBG_ARG_HEX("record", record); DBG_SEP();
    DBG_ARG_HEX("context", context); DBG_SEP();
    DBG_ARG_UINT("FirstChance", FirstChance);
    DBG_END_ARGS();

    status = record ? (NTSTATUS)record->ExceptionCode : STATUS_UNSUCCESSFUL;
    if (context && record && !record->ExceptionAddress)
        record->ExceptionAddress = (PVOID)(uintptr_t)context->Pc;

    myos_log_nt_exception("raise", record, context, FirstChance, status);

    if (FirstChance && record && context && ntdll_try_exception_jmp(record, context))
        return STATUS_SUCCESS;

    if (MYOS_WINE_NTCONTINUE_DEBUG) {
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[NTDLL] NtRaiseException pid=%u tid=%u code=0x%x addr=%p flags=0x%x first=%d pc=0x%llx sp=0x%llx\n",
                 (unsigned)myos_get_pid(), (unsigned)myos_thread_self(), (unsigned)status,
                 record ? record->ExceptionAddress : NULL,
                 record ? (unsigned)record->ExceptionFlags : 0, (int)FirstChance,
                 context ? (unsigned long long)context->Pc : 0,
                 context ? (unsigned long long)context->Sp : 0);
        myos_print(buf);
    }

    /* First-chance: Wine's dispatch_exception() (exception.c) runs the VEH/SEH
     * handlers and ends in NtContinue, or comes back here with FirstChance=0. */
    if (FirstChance && record && context) {
        extern NTSTATUS __attribute__((ms_abi)) dispatch_exception(EXCEPTION_RECORD *rec, CONTEXT *ctx);
        /* A 32-bit program's emulator raises the program's exception with the context it had
         * when it was entered, from deep inside generated code that no unwinder can walk.
         * The kernel of Windows starts the dispatcher on a new frame right below that
         * context's stack pointer, so the unwind to wow64.dll's handler never sees the frames
         * in between; do the same (the frames between here and there are given up). */
        {
            uintptr_t cur = (uintptr_t)__builtin_dwarf_cfa();   /* the top of this function's own frame */
            uintptr_t top = ((uintptr_t)context->Sp - 0x3b0 - sizeof(EXCEPTION_RECORD) - 0x20) & ~(uintptr_t)15;
            if (*(int *)((char *)myos_arch_teb_self() + 0x180c) /* WowTebOffset */ &&
                context->Sp > cur && top >= cur &&
                ((uintptr_t)context >= (uintptr_t)context->Sp || (uintptr_t)context + sizeof(CONTEXT) <= top))
            {
                memmove((void *)(top + 0x3b0), record, sizeof(EXCEPTION_RECORD));
                memmove((void *)top, context, sizeof(CONTEXT));
                myos_enter_exception_dispatcher(top);
            }
        }
#ifdef MYOS_ARM64EC
        /* The x86-64 emulator raises its program's exceptions (a fault in translated code, an
         * int3) from its own stack, with the program's registers in the context.  The dispatcher
         * must run on the program's stack, right below the context's stack pointer, as if the
         * kernel had delivered the exception there: the frame handlers are looked for between the
         * thread's stack limits, and they unwind (RtlUnwind) to frames of that stack.  Dispatched
         * from here, every frame was "invalid" and the unwinder ran off the emulator's stack. */
        {
            uintptr_t cur = (uintptr_t)__builtin_dwarf_cfa();
            char *teb = (char *)myos_arch_teb_self();
            uintptr_t base = *(uintptr_t *)(teb + 0x08), dealloc = *(uintptr_t *)(teb + 0x1478);
            uintptr_t top = ((uintptr_t)context->Sp - 0x3b0 - sizeof(EXCEPTION_RECORD) - 0x20) & ~(uintptr_t)15;
            if ((cur < dealloc || cur >= base) && top > dealloc + 0x2000 && (uintptr_t)context->Sp <= base)
            {
                memmove((void *)(top + 0x3b0), record, sizeof(EXCEPTION_RECORD));
                memmove((void *)top, context, sizeof(CONTEXT));
                myos_enter_exception_dispatcher(top);
            }
        }
#endif
        return dispatch_exception(record, context);
    }

    debug_status = ntdll_myos_debug_dispatch_exception_record(record, context, FALSE);
    if (debug_status == DBG_CONTINUE || debug_status == DBG_EXCEPTION_HANDLED)
    {
        if (context) NtContinue(context, FALSE);
        return debug_status;
    }

    myos_log_nt_exception("second-chance-terminate", record, context, FirstChance, status);
    if (record && (record->ExceptionCode == 0xC06D007E || record->ExceptionCode == 0xC06D007F) &&
        record->NumberParameters >= 1)
    {
        const char **dli = (const char **)(uintptr_t)record->ExceptionInformation[0];
        if (myos_signal_user_range_mapped((uintptr_t)dli, 72))
        {
            const char *dll = dli[3];
            const char *proc = dli[5];
            unsigned by_name = *(const unsigned *)(dli + 4);
            unsigned last_error = *(const unsigned *)(dli + 8);
            char line[300];
            snprintf(line, sizeof(line), "[NTDLL-EXC] delay-load failure dll='%s' import=%s hmod=%p lasterror=%u\n",
                     dll && myos_signal_user_range_mapped((uintptr_t)dll, 1) ? dll : "?",
                     by_name && proc && myos_signal_user_range_mapped((uintptr_t)proc, 1) ? proc : "(ordinal/none)",
                     (void *)dli[6], last_error);
            myos_print(line);
        }
    }
    {
        extern void ntdll_npipe_dump_rlog(void);
        extern void ntdll_iocp_dump_rlog(void);
        ntdll_npipe_dump_rlog();
        ntdll_iocp_dump_rlog();
        myos_log_exception_ptrchase(context);
    }
    NtTerminateProcess((HANDLE)(intptr_t)-1, status);
    for (;;) {}
}

/* Restore a user-mode CONTEXT and jump to its Pc.  X16 is used as the jump
 * scratch register (volatile IP0 on ARM64); everything else including the
 * NEON registers (when CONTEXT_FLOATING_POINT is set) comes from the context. */
__attribute__((naked, noreturn)) static void ntcontinue_restore_context(PCONTEXT context)
{
    __asm__ volatile(
        "ldr w1, [x0]\n\t"                  /* ContextFlags */
        "tbz w1, #2, 1f\n\t"                /* CONTEXT_FLOATING_POINT? */
        "ldr w2, [x0, #0x310]\n\t"
        "msr fpcr, x2\n\t"
        "ldr w2, [x0, #0x314]\n\t"
        "msr fpsr, x2\n\t"
        "add x2, x0, #0x110\n\t"
        "ldp q0,  q1,  [x2, #0x000]\n\t"
        "ldp q2,  q3,  [x2, #0x020]\n\t"
        "ldp q4,  q5,  [x2, #0x040]\n\t"
        "ldp q6,  q7,  [x2, #0x060]\n\t"
        "ldp q8,  q9,  [x2, #0x080]\n\t"
        "ldp q10, q11, [x2, #0x0a0]\n\t"
        "ldp q12, q13, [x2, #0x0c0]\n\t"
        "ldp q14, q15, [x2, #0x0e0]\n\t"
        "ldp q16, q17, [x2, #0x100]\n\t"
        "ldp q18, q19, [x2, #0x120]\n\t"
        "ldp q20, q21, [x2, #0x140]\n\t"
        "ldp q22, q23, [x2, #0x160]\n\t"
        "ldp q24, q25, [x2, #0x180]\n\t"
        "ldp q26, q27, [x2, #0x1a0]\n\t"
        "ldp q28, q29, [x2, #0x1c0]\n\t"
        "ldp q30, q31, [x2, #0x1e0]\n\t"
        "1:\n\t"
        "ldr w1, [x0, #0x04]\n\t"           /* Cpsr -> NZCV */
        "msr nzcv, x1\n\t"
        "ldr x1, [x0, #0x100]\n\t"          /* Sp */
        "mov sp, x1\n\t"
        "ldr x16, [x0, #0x108]\n\t"         /* Pc */
        "ldp x29, x30, [x0, #0xf0]\n\t"     /* Fp, Lr */
        "ldp x1,  x2,  [x0, #0x10]\n\t"
        "ldp x3,  x4,  [x0, #0x20]\n\t"
        "ldp x5,  x6,  [x0, #0x30]\n\t"
        "ldp x7,  x8,  [x0, #0x40]\n\t"
        "ldp x9,  x10, [x0, #0x50]\n\t"
        "ldp x11, x12, [x0, #0x60]\n\t"
        "ldp x13, x14, [x0, #0x70]\n\t"
        "ldr x15, [x0, #0x80]\n\t"          /* X15 (X16 at 0x88 is the scratch) */
        "ldr x17, [x0, #0x90]\n\t"          /* X17; x18 stays the TEB: a context that was an x86-64 one has none */
        "ldp x19, x20, [x0, #0xa0]\n\t"
        "ldp x21, x22, [x0, #0xb0]\n\t"
        "ldp x23, x24, [x0, #0xc0]\n\t"
        "ldp x25, x26, [x0, #0xd0]\n\t"
        "ldp x27, x28, [x0, #0xe0]\n\t"
        "ldr x0, [x0, #0x08]\n\t"           /* X0 */
        "br x16\n\t");
}

NTSTATUS __stdcall NtContinue(PCONTEXT context, UCHAR TestAlert)
{
    DBG_ENTER("NTDLL", "NtContinue");
    DBG_ARG_HEX("context", context); DBG_SEP();
    DBG_ARG_UINT("TestAlert", TestAlert);
    if (context)
    {
        DBG_SEP(); DBG_ARG_HEX("pc", context->Pc);
        DBG_SEP(); DBG_ARG_HEX("sp", context->Sp);
        DBG_SEP(); DBG_ARG_HEX("x0", context->X[0]);
        DBG_SEP(); DBG_ARG_HEX("x1", context->X[1]);
        DBG_SEP(); DBG_ARG_HEX("fp", CTX_FP(context));
        DBG_SEP(); DBG_ARG_HEX("lr", CTX_LR(context));
        DBG_SEP(); DBG_ARG_HEX("cpsr", context->Cpsr);
    }
    DBG_END_ARGS();

    if (!context) return STATUS_INVALID_PARAMETER;
    /* TestAlert (alertable): user APCs queued for this thread run first, like NtTestAlert.  The loader
     * enters the program through NtContinue(context, TRUE), and Windows runs there the APCs that DLLs
     * queued during their DLL_PROCESS_ATTACH.  The Cygwin / MSYS2 runtime creates its signal thread
     * that way (sigproc_init: QueueUserAPC(cygthread::async_create, GetCurrentThread())); without it
     * Git Bash had no signal thread and stopped at its first fork() (pipelines, subshells). */
    if (TestAlert) {
        extern void ntdll_myos_deliver_pending_apcs(void);
        ntdll_myos_deliver_pending_apcs();
    }

    if (MYOS_WINE_EXCEPTION_DEBUG) {
        char buf[200];
        snprintf(buf, sizeof(buf), "[NTDLL] NtContinue: Pc=0x%llx Sp=0x%llx X0=0x%llx Lr=0x%llx Cpsr=0x%x\n",
                 (unsigned long long)context->Pc, (unsigned long long)context->Sp,
                 (unsigned long long)context->X[0], (unsigned long long)CTX_LR(context),
                 (unsigned int)context->Cpsr);
        myos_print(buf);
    }
    if (!myos_signal_user_range_mapped((uintptr_t)context->Pc, 4) ||
        !myos_signal_user_range_mapped((uintptr_t)context->Sp, 8))
    {
        char buf[160];
        snprintf(buf, sizeof(buf), "[NTDLL] NtContinue: unmapped target Pc=0x%llx Sp=0x%llx\n",
                 (unsigned long long)context->Pc, (unsigned long long)context->Sp);
        myos_print(buf);
        return STATUS_INVALID_PARAMETER;
    }

    myos_wine_exception_continue_syscall();
    {
        /* The target is x86-64 code: the emulator takes over with this context (Wine's
         * signal_set_full_context) - a copy of it below the target stack pointer, entered
         * through KiUserEmulationDispatcher. */
        extern int myos_ec_is_code(uint64_t addr);
        if (!myos_ec_is_code(context->Pc)) {
            CONTEXT *uc = (CONTEXT *)(((uintptr_t)context->Sp - sizeof(CONTEXT)) & ~(uintptr_t)15);
            memcpy(uc, context, sizeof(CONTEXT));
            myos_enter_emulation_dispatcher((uintptr_t)uc);
        }
    }
    ntcontinue_restore_context(context);
}

/* ------------------------------------------------------------------------ */
/* function tables (Wine's unwind.c may also provide these; first wins)      */

UCHAR RtlAddFunctionTable(PRUNTIME_FUNCTION FunctionTable, ULONG EntryCount, ULONGLONG BaseAddress)
{
    (void)FunctionTable; (void)EntryCount; (void)BaseAddress;
    return 1;
}

UCHAR RtlDeleteFunctionTable(PRUNTIME_FUNCTION FunctionTable)
{
    (void)FunctionTable;
    return 1;
}

/* Unwind from the faulting context and print the return-address chain. */
static void myos_log_exception_backtrace(PCONTEXT context)
{
    CONTEXT ctx;
    char line[32 * 24 + 80];
    int len, i;

    if (!context) return;
    ctx = *context;
    len = snprintf(line, sizeof(line), "[NTDLL-EXC-BT]");
    for (i = 0; i < 32 && len < (int)sizeof(line) - 20; i++)
    {
        ULONGLONG base = 0, frame = 0, prev_pc = ctx.Pc;
        RUNTIME_FUNCTION *fn;
        void *data = NULL;
        int k = snprintf(line + len, sizeof(line) - len, " %llx", (unsigned long long)ctx.Pc);
        if (k < 0) break;
        len += k;
        if (!ctx.Pc || !myos_signal_user_range_mapped((uintptr_t)ctx.Sp, 8)) break;
        fn = RtlLookupFunctionEntry(ctx.Pc, &base, NULL);
        if (!fn)
        {
            /* leaf function: the return address is still in LR */
            ctx.Pc = CTX_LR(&ctx);
            CTX_LR(&ctx) = 0;
            if (!ctx.Pc || ctx.Pc == prev_pc) break;
            continue;
        }
        RtlVirtualUnwind(0 /* UNW_FLAG_NHANDLER */, base, ctx.Pc, fn, &ctx, &data, &frame, NULL);
        if (ctx.Pc == prev_pc) break;
    }
    line[len++] = '\n';
    line[len] = 0;
    myos_print(line);

    /* every qword on the faulting stack that points into a loaded image */
    {
        extern void * __stdcall RtlPcToFileHeader(void *pc, void **base);
        uintptr_t sp = (uintptr_t)context->Sp & ~7ULL;
        void *ntbase = NULL;
        int printed = 0;
        RtlPcToFileHeader((void *)myos_log_exception_backtrace, &ntbase);
        len = snprintf(line, sizeof(line), "[NTDLL-EXC-USTK] ntdll=%p", ntbase);
        for (uintptr_t off = 0; off < 0x8000 && printed < 200; off += 8)
        {
            uintptr_t v;
            void *base = NULL;
            if (!myos_signal_user_range_mapped(sp + off, 8)) break;
            v = *(uintptr_t *)(sp + off);
            if (v < 0x10000 || !myos_signal_user_range_mapped(v, 1)) continue;
            if (!RtlPcToFileHeader((void *)v, &base) || !base) continue;
            if (len > (int)sizeof(line) - 40)
            {
                line[len++] = '\n'; line[len] = 0; myos_print(line);
                len = snprintf(line, sizeof(line), "[NTDLL-EXC-USTK] ntdll=%p", ntbase);
            }
            len += snprintf(line + len, sizeof(line) - len, " +%lx=%llx", (unsigned long)off, (unsigned long long)v);
            printed++;
        }
        line[len++] = '\n';
        line[len] = 0;
        myos_print(line);
    }
}

/* x86-64 has the MYOS_BP logging breakpoints and the MYOS_EXC_TRACE first-chance log
 * (ntdll_myos_signal.c); the shared loader / dispatcher code calls these on every architecture */
void myos_bp_module_loaded(const WCHAR *name, void *base) { (void)name; (void)base; }
int myos_bp_exception(void *rec, void *context) { (void)rec; (void)context; return 0; }
void myos_log_first_chance(void *rec, void *context) { (void)rec; (void)context; }
