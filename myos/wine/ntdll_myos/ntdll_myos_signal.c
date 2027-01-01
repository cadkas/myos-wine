/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_signal.c - MyOS exception/signal bridge for x86_64
 *
 * Keep this file narrowly focused on the low-level MyOS pieces that Wine's
 * PE ntdll cannot provide itself. Wine's own signal_x86_64.c supplies the
 * full AMD64 SEH/unwind machinery and must not be shadowed by local stubs.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_debug.h"
#include "dll_debug.h"

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);

#ifndef MYOS_WINE_EXCEPTION_DEBUG
#define MYOS_WINE_EXCEPTION_DEBUG 0
#endif
#ifndef MYOS_WINE_NTCONTINUE_DEBUG
#define MYOS_WINE_NTCONTINUE_DEBUG 1
#endif

extern int ntdll_fast_tid(void);   /* TEB based thread id, ntdll_myos_thread.c */
extern const char *myos_dbgenv(const char *key);   /* environment, else C:\MYOS\DEBUG.ENV */

#include "../../kernel/syscall_abi.h"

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

typedef struct __attribute__((aligned(16))) _M128A {
    LONGLONG Low;
    ULONGLONG High;
} M128A, *PM128A;

typedef struct _CONTEXT {
    ULONGLONG P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;
    ULONG ContextFlags;
    ULONG MxCsr;
    USHORT SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
    ULONG EFlags;
    ULONGLONG Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    ULONGLONG Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi;
    ULONGLONG R8, R9, R10, R11, R12, R13, R14, R15;
    ULONGLONG Rip;
    union {
        UCHAR FltSave[0x200];
        struct {
            M128A Header[2];
            M128A Legacy[8];
            M128A Xmm0, Xmm1, Xmm2, Xmm3, Xmm4, Xmm5, Xmm6, Xmm7;
            M128A Xmm8, Xmm9, Xmm10, Xmm11, Xmm12, Xmm13, Xmm14, Xmm15;
        };
    };
    M128A VectorRegister[26];
    ULONGLONG VectorControl;
    ULONGLONG DebugControl;
    ULONGLONG LastBranchToRip;
    ULONGLONG LastBranchFromRip;
    ULONGLONG LastExceptionToRip;
    ULONGLONG LastExceptionFromRip;
} CONTEXT, *PCONTEXT;

typedef struct _EXCEPTION_POINTERS {
    PEXCEPTION_RECORD ExceptionRecord;
    PCONTEXT ContextRecord;
} EXCEPTION_POINTERS, *PEXCEPTION_POINTERS;

#define CONTEXT_AMD64  0x00100000L
#define CONTEXT_CONTROL (CONTEXT_AMD64 | 0x00000001L)
#define CONTEXT_INTEGER (CONTEXT_AMD64 | 0x00000002L)
#define CONTEXT_FULL   (CONTEXT_CONTROL | CONTEXT_INTEGER)

typedef struct _RUNTIME_FUNCTION {
    ULONG BeginAddress;
    ULONG EndAddress;
    ULONG UnwindData;
} RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;

typedef struct _UNWIND_HISTORY_TABLE {
    ULONG Count;
    UCHAR LocalHint;
    UCHAR GlobalHint;
    UCHAR Search;
    UCHAR Once;
    ULONGLONG LowAddress;
    ULONGLONG HighAddress;
    struct {
        ULONGLONG ImageBase;
        PRUNTIME_FUNCTION FunctionEntry;
    } Entry[12];
} UNWIND_HISTORY_TABLE, *PUNWIND_HISTORY_TABLE;

NTSTATUS __stdcall NtRaiseException(PEXCEPTION_RECORD record, PCONTEXT context, UCHAR FirstChance);
extern NTSTATUS __stdcall NtQueryInformationThread(HANDLE ThreadHandle, THREADINFOCLASS ThreadInformationClass,
                                                   PVOID ThreadInformation, ULONG ThreadInformationLength,
                                                   PULONG ReturnLength);

typedef struct {
    uint8_t version_flags;
    uint8_t size_of_prolog;
    uint8_t count_of_codes;
    uint8_t frame_reg_offset;
} __attribute__((packed)) myos_unwind_info_t;

typedef union {
    struct { uint8_t code_offset; uint8_t unwind_op_info; };
    uint16_t frame_offset;
} myos_unwind_code_t;

#define MYOS_UNW_FLAG_EHANDLER  0x01
#define MYOS_UNW_FLAG_UHANDLER  0x02
#define MYOS_UNW_FLAG_CHAININFO 0x04

#define MYOS_UWOP_PUSH_NONVOL      0
#define MYOS_UWOP_ALLOC_LARGE      1
#define MYOS_UWOP_ALLOC_SMALL      2
#define MYOS_UWOP_SET_FPREG        3
#define MYOS_UWOP_SAVE_NONVOL      4
#define MYOS_UWOP_SAVE_NONVOL_FAR  5
#define MYOS_UWOP_SAVE_XMM128      8
#define MYOS_UWOP_SAVE_XMM128_FAR  9
#define MYOS_UWOP_PUSH_MACHFRAME   10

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

extern NTSTATUS __stdcall NtTerminateProcess(HANDLE ProcessHandle, NTSTATUS ExitStatus);
extern NTSTATUS __stdcall NtContinue(PCONTEXT context, UCHAR TestAlert);
extern void NTDLL_longjmp(void *buf, int retval);
extern void __stdcall RtlUnwindEx(PVOID TargetFrame, PVOID TargetIp,
                                  PEXCEPTION_RECORD ExceptionRecord, PVOID ReturnValue,
                                  PCONTEXT ContextRecord, PVOID HistoryTable);
extern LONG __stdcall RtlVirtualUnwind2(ULONG HandlerType, ULONGLONG ImageBase,
                                        ULONGLONG ControlPc, PRUNTIME_FUNCTION FunctionEntry,
                                        PCONTEXT ContextRecord, UCHAR *MachineFrameUnwound,
                                        PVOID *HandlerData, ULONGLONG *EstablisherFrame,
                                        PVOID ContextPointers, ULONGLONG *LowLimit,
                                        ULONGLONG *HighLimit, PVOID *HandlerRoutine,
                                        ULONG Flags);
extern void *__stdcall RtlImageNtHeader(PVOID BaseAddress);
extern int ntdll_myos_current_process_id(void);

static int myos_signal_user_range_mapped(uintptr_t ptr, size_t size);

static void myos_log_exception_backtrace(PCONTEXT context);
static void myos_log_exception_ptrchase(PCONTEXT context);

static void myos_log_nt_exception(const char *tag, PEXCEPTION_RECORD record, PCONTEXT context,
                                  UCHAR first_chance, NTSTATUS status);
#if defined(__x86_64__) && !defined(__arm64ec__)
/* MYOS_BP=module.dll+RVA[,module.dll+RVA...] (hex, up to 8): logging breakpoints for code without
 * sources or debug output.  module.dll@WORD+RVA: only the one with WORD in its path (when two
 * libraries have one name).  When the module is loaded an int3 is written at each address; every
 * time one is reached the registers are logged ("[BP] module+rva rax=..."; at the instruction
 * behind a call, rax is what the callee returned) and the breakpoint is set again.  At most 40 lines per breakpoint. */
typedef struct { char mod[80]; unsigned int rva; unsigned char *addr; unsigned char orig; unsigned char len; unsigned int hits; } myos_bp_t;
static myos_bp_t myos_bps[8];
static int myos_bp_count = -1;
static myos_bp_t *volatile myos_bp_rearm;

static void myos_bp_poke(unsigned char *addr, unsigned char value)
{
    PVOID base = addr; SIZE_T size = 1; ULONG old = 0;
    if (NtProtectVirtualMemory((HANDLE)(intptr_t)-1, &base, &size, PAGE_EXECUTE_READWRITE, &old)) return;
    *addr = value;
    base = addr; size = 1;
    NtProtectVirtualMemory((HANDLE)(intptr_t)-1, &base, &size, old, &old);
}

/* MYOS_NTSYS_TRACE=1: the first 400 NT system calls of the program with their arguments ([NT-SYSCALL]); =N: 400 from the Nth on */
int myos_ntsys_trace = 0;

void myos_ntsys_log(unsigned int svc, unsigned long long a0, unsigned long long a1,
                    unsigned long long a2, unsigned long long a3, int missing)
{
    static volatile int ntsys_log_count = 0;
    if (!myos_ntsys_trace) return;
    {
        int n = __sync_add_and_fetch(&ntsys_log_count, 1) - (myos_ntsys_trace > 1 ? myos_ntsys_trace : 0);
        if (n < 1 || n > 400) return;
    }
    char buf[192];
    snprintf(buf, sizeof(buf), "[NT-SYSCALL] %ssvc=0x%04x a0=0x%llx a1=0x%llx a2=0x%llx a3=0x%llx\n",
             missing ? "MISSING " : "", svc, a0, a1, a2, a3);
    myos_print(buf);
}

static void myos_bp_parse(void)
{
    extern const char *myos_getenv(const char *key);
    const char *e = myos_dbgenv("MYOS_NTSYS_TRACE");
    for (myos_ntsys_trace = 0; e && *e >= '0' && *e <= '9' && myos_ntsys_trace < 100000000; e++) myos_ntsys_trace = myos_ntsys_trace * 10 + *e - '0';
    e = myos_dbgenv("MYOS_WATCH_ADDR");
    /* MYOS_WATCH_ADDR=hex: a hardware write watchpoint on 8 bytes of this process, armed at its
     * first library load; every write is a [WATCH] line of the kernel (writer's rip, new value) */
    if (e && *e)
    {
        extern int myos_debug_watch_write(unsigned long long addr);
        unsigned long long a = 0;
        if (e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) e += 2;
        for (;; e++)
        {
            int d = (*e >= '0' && *e <= '9') ? *e - '0' : (*e >= 'a' && *e <= 'f') ? *e - 'a' + 10 : (*e >= 'A' && *e <= 'F') ? *e - 'A' + 10 : -1;
            if (d < 0) break;
            a = a * 16 + d;
        }
        if (a) myos_debug_watch_write(a & ~7ULL);
    }
    e = myos_dbgenv("MYOS_BP");
    myos_bp_count = 0;
    while (e && *e && myos_bp_count < 8)
    {
        myos_bp_t *b = &myos_bps[myos_bp_count];
        int n = 0;
        while (*e && *e != '+' && *e != ',' && n < 79) { char c = *e++; b->mod[n++] = (c >= 'A' && c <= 'Z') ? c + 32 : c; }
        b->mod[n] = 0;
        if (*e != '+') break;
        e++;
        b->rva = 0;
        if (e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) e += 2;     /* "module+0x1234" too */
        for (;; e++)
        {
            int d = (*e >= '0' && *e <= '9') ? *e - '0' : (*e >= 'a' && *e <= 'f') ? *e - 'a' + 10 : (*e >= 'A' && *e <= 'F') ? *e - 'A' + 10 : -1;
            if (d < 0) break;
            b->rva = b->rva * 16 + d;
        }
        b->len = 0;
        if (*e == ':') { e++; while (*e >= '0' && *e <= '9') b->len = b->len * 10 + (*e++ - '0'); }
        if (n && b->rva) myos_bp_count++;
        if (*e == ',') e++;
    }
}

/* called by the loader for every library a program loads itself */
void myos_bp_module_loaded(const WCHAR *name, void *base)
{
    const WCHAR *p, *leaf = name;
    char line[160];
    if (myos_bp_count < 0) myos_bp_parse();
    if (!myos_bp_count || !name || !base) return;
    /* a module that came in as a dependency of another one never passes here by its own name:
     * every load also looks the still unset breakpoints' modules up among the loaded ones */
    for (int i = 0; i < myos_bp_count; i++)
    {
        extern NTSTATUS __stdcall LdrGetDllHandle(const WCHAR *path, ULONG flags, const UNICODE_STRING *name, void **base);
        myos_bp_t *b = &myos_bps[i];
        WCHAR wname[80]; UNICODE_STRING us; void *mbase = NULL; int k;
        if (b->addr || strchr(b->mod, '@')) continue;
        for (k = 0; b->mod[k] && k < 79; k++) wname[k] = (WCHAR)(unsigned char)b->mod[k];
        wname[k] = 0;
        us.Buffer = wname; us.Length = (USHORT)(k * sizeof(WCHAR)); us.MaximumLength = (USHORT)((k + 1) * sizeof(WCHAR));
        if (LdrGetDllHandle(NULL, 0, &us, &mbase) != 0 || !mbase) continue;
        b->addr = (unsigned char *)mbase + b->rva;
        b->orig = *b->addr;
        myos_bp_poke(b->addr, 0xCC);
        snprintf(line, sizeof(line), "[BP] set %s+%x at %p (was %02x; found loaded)\n", b->mod, b->rva, b->addr, b->orig);
        myos_print(line);
    }
    for (p = name; *p; p++) if (*p == '\\' || *p == '/') leaf = p + 1;
    for (int i = 0; i < myos_bp_count; i++)
    {
        myos_bp_t *b = &myos_bps[i];
        int k = 0;
        if (b->addr) continue;
        while (b->mod[k] && leaf[k] && (char)((leaf[k] >= 'A' && leaf[k] <= 'Z') ? leaf[k] + 32 : leaf[k]) == b->mod[k]) k++;
        if ((b->mod[k] && b->mod[k] != '@') || leaf[k]) continue;
        if (b->mod[k])
        {
            const char *want = b->mod + k + 1; int yes = 0;
            for (p = name; *p && !yes; p++) { int j = 0; while (want[j] && p[j] && (char)((p[j] >= 'A' && p[j] <= 'Z') ? p[j] + 32 : p[j]) == want[j]) j++; yes = !want[j]; }
            if (!yes) continue;
        }
        b->addr = (unsigned char *)base + b->rva;
        b->orig = *b->addr;
        myos_bp_poke(b->addr, 0xCC);
        snprintf(line, sizeof(line), "[BP] set %s+%x at %p (was %02x)\n", b->mod, b->rva, b->addr, b->orig);
        myos_print(line);
    }
}

/* [*]REG[+HEX|-HEX] (rax rbx rcx rdx rsi rdi rsp rbp r8..r15): the register's value plus the offset, with a leading '*' the
 * pointer that lies there (0 = not readable).  Returns what follows in the text, NULL = no such operand. */
static const char *myos_bp_operand(const char *q, PCONTEXT c, uintptr_t *out)
{
    static const char *const names[] = { "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rsp", "rbp",
                                         "r10", "r11", "r12", "r13", "r14", "r15", "r8", "r9" };
    const uintptr_t vals[] = { c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi, c->Rsp, c->Rbp,
                               c->R10, c->R11, c->R12, c->R13, c->R14, c->R15, c->R8, c->R9 };
    int deref = 0, ok = 0;
    uintptr_t a = 0;
    while (*q == '*' && deref < 4) { deref++; q++; }
    for (unsigned n = 0; n < sizeof(names) / sizeof(names[0]) && !ok; n++)
    {
        size_t l = strlen(names[n]);
        if (!strncmp(q, names[n], l)) { a = vals[n]; q += l; ok = 1; }
    }
    if (!ok) return NULL;
    if (*q == '+' || *q == '-')
    {
        int neg = *q++ == '-';
        uintptr_t off = 0;
        for (; ; q++)
        {
            int d = *q >= '0' && *q <= '9' ? *q - '0' : *q >= 'a' && *q <= 'f' ? *q - 'a' + 10 : -1;
            if (d < 0) break;
            off = off * 16 + (uintptr_t)d;
        }
        a = neg ? a - off : a + off;
    }
    while (deref--) a = myos_signal_user_range_mapped(a, 8) ? *(uintptr_t *)a : 0;
    while (*q == '>')                            /* >HEX: the pointer that many bytes behind what was found ("*rsp+38>8": the second member of the structure an argument points at) */
    {
        uintptr_t off = 0;
        for (q++; ; q++)
        {
            int d = *q >= '0' && *q <= '9' ? *q - '0' : *q >= 'a' && *q <= 'f' ? *q - 'a' + 10 : -1;
            if (d < 0) break;
            off = off * 16 + (uintptr_t)d;
        }
        a = a && myos_signal_user_range_mapped(a + off, 8) ? *(uintptr_t *)(a + off) : 0;
    }
    *out = a;
    return q;
}

/* MYOS_BP_IF=[*]REG[+HEX|-HEX]:TEXT: a hit counts (and is logged) only when TEXT lies there; for sites that are passed
 * by thousands of objects of which one is meant ("*rsi+1a8:blink.mojom.FrameWidgetHost" = the interface's name). */
static int myos_bp_wanted(PCONTEXT c)
{
    const char *t = myos_dbgenv("MYOS_BP_IF");
    uintptr_t a = 0;
    size_t l;
    if (!t || !*t) return 1;
    if (!(t = myos_bp_operand(t, c, &a)) || *t++ != ':') return 1;
    l = strlen(t);
    return a && myos_signal_user_range_mapped(a, l) && !memcmp((const void *)a, t, l);
}

/* 1 = the exception was one of our breakpoints: continue with the context.  No single stepping
 * (the trap flag would already count inside the return into the context): the instruction under
 * the breakpoint is put back and a helper breakpoint behind it (":LEN" in MYOS_BP, default 2 bytes;
 * so the instruction must not be a jump or call) sets the real one again. */
int myos_bp_exception(void *rec, void *context)
{
    PEXCEPTION_RECORD r = rec;
    PCONTEXT c = context;
    char line[420];
    static unsigned char *volatile helper;
    static unsigned char helper_orig;
    unsigned char *ip, *ip1;
    if (myos_bp_count <= 0 || !r || !c || r->ExceptionCode != 0x80000003) return 0;
    ip = (unsigned char *)(uintptr_t)c->Rip; ip1 = ip - 1;
    if (helper && (ip == helper || ip1 == helper) && myos_bp_rearm)
    {
        myos_bp_t *b = myos_bp_rearm;
        unsigned char *h = helper;
        myos_bp_poke(h, helper_orig);
        helper = NULL; myos_bp_rearm = NULL;
        myos_bp_poke(b->addr, 0xCC);
        c->Rip = (uintptr_t)h;
        return 1;
    }
    for (int i = 0; i < myos_bp_count; i++)
    {
        myos_bp_t *b = &myos_bps[i];
        if (!b->addr || (ip != b->addr && ip1 != b->addr)) continue;
        if (myos_bp_wanted(c) && b->hits++ < 40)
        {
            snprintf(line, sizeof(line),
                     "[BP] %s+%x rax=%llx rcx=%llx rdx=%llx r8=%llx r9=%llx rbx=%llx rsi=%llx rdi=%llx rsp=%llx "
                     "rbp=%llx r10=%llx r11=%llx r12=%llx r13=%llx r14=%llx r15=%llx tid=%x\n",
                     b->mod, b->rva, (unsigned long long)c->Rax, (unsigned long long)c->Rcx, (unsigned long long)c->Rdx,
                     (unsigned long long)c->R8, (unsigned long long)c->R9, (unsigned long long)c->Rbx,
                     (unsigned long long)c->Rsi, (unsigned long long)c->Rdi, (unsigned long long)c->Rsp,
                     (unsigned long long)c->Rbp, (unsigned long long)c->R10, (unsigned long long)c->R11,
                     (unsigned long long)c->R12, (unsigned long long)c->R13, (unsigned long long)c->R14,
                     (unsigned long long)c->R15, (unsigned int)myos_thread_self());
            myos_print(line);
            /* MYOS_BP_BT=1: the stack at the breakpoint ([NTDLL-EXC-BT] format) */
            {
                extern const char *myos_getenv(const char *key);
                const char *t = myos_dbgenv("MYOS_BP_BT");
                if (t && *t == '1') myos_log_exception_backtrace(c);
            }
            /* MYOS_BP_MEM=[*]REG[+HEX|-HEX]: 96 bytes at the register's value plus the offset (rax rbx
             * rcx rdx rsi rdi rsp rbp r8..r15); with a leading '*' the 8 bytes there are a pointer and
             * the dump shows what it points at (a local that holds an object: *rbp-41); up to four '*'.
             * MYOS_BP_WATCH=<the same form>: a hardware write watchpoint on the 8 bytes there, armed at
             * every hit (the newest one counts): "who clears this member later" - the [WATCH] lines of
             * the kernel log name the writer. */
            const char *m = myos_dbgenv("MYOS_BP_WATCH"), *next;
            uintptr_t a = 0;
            if (m && myos_bp_operand(m, c, &a) && a)
            {
                extern int myos_debug_watch_write(unsigned long long addr);
                myos_debug_watch_write(a & ~7ULL);
                snprintf(line, sizeof(line), "[BP]   watch %s=%llx armed (now %llx)\n", m, (unsigned long long)a,
                         myos_signal_user_range_mapped(a, 8) ? (unsigned long long)*(uintptr_t *)(a & ~7ULL) : 0ULL);
                myos_print(line);
            }
            for (m = myos_dbgenv("MYOS_BP_MEM"); m && (next = myos_bp_operand(m, c, &a)) != NULL; m = *next == ',' ? next + 1 : NULL)      /* (several places: with commas between them) */
            {
                int k = snprintf(line, sizeof(line), "[BP]   %.*s=%llx:", (int)(next - m), m, (unsigned long long)a);
                if (a && myos_signal_user_range_mapped(a, 96))
                    for (int j = 0; j < 96 && k < (int)sizeof(line) - 4; j++)
                        k += snprintf(line + k, sizeof(line) - k, j % 8 ? "%02x" : " %02x", ((unsigned char *)a)[j]);
                else k += snprintf(line + k, sizeof(line) - k, " not readable");
                snprintf(line + k, sizeof(line) - k, "\n");
                myos_print(line);
            }
        }
        myos_bp_poke(b->addr, b->orig);
        c->Rip = (uintptr_t)b->addr;
        if (!helper)
        {
            helper = b->addr + (b->len ? b->len : 2);
            helper_orig = *helper;
            myos_bp_rearm = b;
            myos_bp_poke(helper, 0xCC);
        }
        return 1;
    }
    return 0;
}
#else
void myos_bp_module_loaded(const WCHAR *name, void *base) { (void)name; (void)base; }
int myos_bp_exception(void *rec, void *context) { (void)rec; (void)context; return 0; }
#endif

#if defined(__x86_64__) && !defined(__arm64ec__)
static void myos_log_clr_messages(PCONTEXT context, unsigned int hr);
#endif

/* a C++ exception: the name of its type, the first numbers in it (C++/WinRT and WIL keep their HRESULT there), the text of a std::exception */
static void myos_log_cpp_exception(PEXCEPTION_RECORD r)
{
    uintptr_t object = r->ExceptionInformation[1], info = r->ExceptionInformation[2], base, list, one, type, text;
    char line[420], name[90] = "?", what[120] = "";
    unsigned int n[8] = {0}, i;

    if (r->ExceptionCode != 0xe06d7363 || r->NumberParameters < 4) return;
    if (!info) { snprintf(line, sizeof(line), "[NTDLL-EXC-CPP] tid=%u thrown again\n", (unsigned)myos_thread_self()); myos_print(line); return; }
    base = r->ExceptionInformation[3];
    if (myos_signal_user_range_mapped(info, 16) && myos_signal_user_range_mapped(list = base + *(unsigned int *)(info + 12), 8)
            && myos_signal_user_range_mapped(one = base + *(unsigned int *)(list + 4), 8) && myos_signal_user_range_mapped(type = base + *(unsigned int *)(one + 4), 20))
    {
        for (i = 0; i < sizeof(name) - 1 && myos_signal_user_range_mapped(type + 16 + i, 1) && *(char *)(type + 16 + i); i++) name[i] = *(char *)(type + 16 + i);
        name[i] = 0;
    }
    if (object && myos_signal_user_range_mapped(object, sizeof(n))) for (i = 0; i < 8; i++) n[i] = ((unsigned int *)object)[i];
    text = (uintptr_t)n[3] << 32 | n[2];
    if (text >= 0x10000 && myos_signal_user_range_mapped(text, 1))
    {
        for (i = 0; i < sizeof(what) - 1 && myos_signal_user_range_mapped(text + i, 1) && *(unsigned char *)(text + i) >= 0x20 && *(unsigned char *)(text + i) < 0x7f; i++) what[i] = *(char *)(text + i);
        what[i] = 0;
        if (i < 3) what[0] = 0;
    }
    snprintf(line, sizeof(line), "[NTDLL-EXC-CPP] tid=%u %s: %08x %08x %08x %08x %08x %08x %08x %08x \"%s\"\n", (unsigned)myos_thread_self(), name,
             n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7], what);
    myos_print(line);
}

/* MYOS_EXC_TRACE=1: an exception at its first dispatch, with the stack of the throw */
void myos_log_first_chance(void *rec, void *context)
{
    PEXCEPTION_RECORD r = rec;
    myos_log_nt_exception("first-chance", r, context, 1, r ? (NTSTATUS)r->ExceptionCode : 0);
    if (r) myos_log_cpp_exception(r);
    if (context) myos_log_exception_backtrace(context);
#if defined(__x86_64__) && !defined(__arm64ec__)
    if (r && r->ExceptionCode == 0xe0434352 && context) myos_log_clr_messages(context, r->NumberParameters ? (unsigned int)r->ExceptionInformation[0] : 0);
#endif
}

#if defined(__x86_64__) && !defined(__arm64ec__)
/* The text of a .NET Framework exception (code 0xe0434352 carries only its HRESULT): the thrown object
 * is still referred to from the throwing thread's stack.  Every stack word that looks like a managed
 * Exception (method table pointer, _message at +0x20 = a String: length at +8, UTF-16 text at +0xc) is
 * printed with its message and the message of its inner exception (+0x30) - "[NTDLL-EXC-CLR] ...".
 * A heuristic for diagnosis only (64-bit .NET Framework 4.x layout).
 * .NET 5 and newer: _message at +0x10, the inner exception at +0x20; such an object is known by the HRESULT that is thrown, which stands
 * among its last fields. */
static int myos_clr_string(uintptr_t s, char *out, int cap)
{
    unsigned int len, i, n = 0;
    const unsigned short *w;
    if (!s || (s & 7) || !myos_signal_user_range_mapped(s, 16)) return 0;
    len = *(unsigned int *)(s + 8);
    if (len < 3 || len > 600 || !myos_signal_user_range_mapped(s, 12 + len * 2)) return 0;
    w = (const unsigned short *)(s + 12);
    for (i = 0; i < len && n < (unsigned int)cap - 1; i++)
    {
        unsigned short c = w[i];
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c < 0x20 || (c >= 0x7f && c < 0xa0) || c >= 0x3000) { if (i < 8) return 0; c = '?'; }
        out[n++] = c < 0x7f ? (char)c : '?';
    }
    out[n] = 0;
    return 1;
}

static void myos_log_clr_messages(PCONTEXT context, unsigned int hr)
{
    uintptr_t sp = context->Rsp & ~7ULL, seen[4];
    int found = 0;
    for (unsigned int i = 0; i < 0x600 && found < 4; i++)
    {
        uintptr_t p, mt, in;
        char msg[420], line[600];
        int dup = 0;
        if (!(i & 0x1ff) && !myos_signal_user_range_mapped(sp + i * 8, 0x1000)) break;
        p = *(uintptr_t *)(sp + i * 8);
        if (p < 0x10000 || (p & 7) || !myos_signal_user_range_mapped(p, 0x60)) continue;
        mt = *(uintptr_t *)p;
        if (mt < 0x10000 || (mt & 7) || !myos_signal_user_range_mapped(mt, 16)) continue;
        if (hr && myos_signal_user_range_mapped(p, 0xa0))                /* .NET 5 ... */
        {
            int is = 0;
            for (int k = 0x58; k < 0x98 && !is; k += 4) is = *(unsigned int *)(p + k) == hr;
            if (is && myos_clr_string(*(uintptr_t *)(p + 0x10), msg, sizeof(msg)))
            {
                for (int k = 0; k < found; k++) if (seen[k] == p) dup = 1;
                if (dup) continue;
                seen[found++] = p;
                snprintf(line, sizeof(line), "[NTDLL-EXC-CLR] tid=%u \"%s\"\n", (unsigned)myos_thread_self(), msg);
                myos_print(line);
                in = *(uintptr_t *)(p + 0x20);
                if (in >= 0x10000 && !(in & 7) && myos_signal_user_range_mapped(in, 0x60) && myos_clr_string(*(uintptr_t *)(in + 0x10), msg, sizeof(msg)))
                {
                    snprintf(line, sizeof(line), "[NTDLL-EXC-CLR]   because of \"%s\"\n", msg);
                    myos_print(line);
                }
                continue;
            }
        }
        if (!myos_clr_string(*(uintptr_t *)(p + 0x20), msg, sizeof(msg))) continue;
        for (int k = 0; k < found; k++) if (seen[k] == p) dup = 1;
        if (dup) continue;
        seen[found++] = p;
        snprintf(line, sizeof(line), "[NTDLL-EXC-CLR] tid=%u object %llx: %s\n",
                 (unsigned)myos_thread_self(), (unsigned long long)p, msg);
        myos_print(line);
        in = *(uintptr_t *)(p + 0x30);
        if (in >= 0x10000 && !(in & 7) && myos_signal_user_range_mapped(in, 0x60) &&
            myos_clr_string(*(uintptr_t *)(in + 0x20), msg, sizeof(msg)))
        {
            snprintf(line, sizeof(line), "[NTDLL-EXC-CLR]   inner %llx: %s\n", (unsigned long long)in, msg);
            myos_print(line);
        }
    }
}
#endif

/* Log the caller's stack ([NTDLL-EXC-BT]/[NTDLL-EXC-USTK] format, symbolizable
 * with the same tooling as crash traces).  Used by env-gated diagnostics. */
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
    uintptr_t p0 = 0;
    uintptr_t p1 = 0;
    unsigned params = 0;

    if (record)
    {
        params = record->NumberParameters;
        if (params > 0) p0 = record->ExceptionInformation[0];
        if (params > 1) p1 = record->ExceptionInformation[1];
    }

    snprintf(buf, sizeof(buf),
             "[NTDLL-EXC] %s pid=%u tid=%u first=%u code=0x%x flags=0x%x addr=%p "
             "rip=0x%llx rsp=0x%llx rcx=0x%llx params=%u p0=0x%llx p1=0x%llx\n",
             tag,
             (unsigned)myos_get_pid(),
             (unsigned)myos_thread_self(),
             (unsigned)first_chance,
             record ? (unsigned)record->ExceptionCode : (unsigned)status,
             record ? (unsigned)record->ExceptionFlags : 0,
             record ? record->ExceptionAddress : NULL,
             context ? (unsigned long long)context->Rip : 0,
             context ? (unsigned long long)context->Rsp : 0,
             context ? (unsigned long long)context->Rcx : 0,
             params,
             (unsigned long long)p0,
             (unsigned long long)p1);
    myos_print(buf);
    if (record && record->ExceptionCode == STATUS_ACCESS_VIOLATION && params > 1)
    {
        extern void myos_freed_lookup(uintptr_t addr);
        myos_freed_lookup(p1);   /* MYOS_FREE_TRACE: who released that memory */
    }
    /* the other registers of an unhandled exception: a window procedure that faults at its start
     * still has the window and the message in callee-saved registers */
    if (context && !first_chance)
    {
        snprintf(buf, sizeof(buf),
                 "[NTDLL-EXC-REGS] rax=%llx rbx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx r8=%llx r9=%llx "
                 "r10=%llx r11=%llx r12=%llx r13=%llx r14=%llx r15=%llx\n",
                 (unsigned long long)context->Rax, (unsigned long long)context->Rbx, (unsigned long long)context->Rdx,
                 (unsigned long long)context->Rsi, (unsigned long long)context->Rdi, (unsigned long long)context->Rbp,
                 (unsigned long long)context->R8, (unsigned long long)context->R9, (unsigned long long)context->R10,
                 (unsigned long long)context->R11, (unsigned long long)context->R12, (unsigned long long)context->R13,
                 (unsigned long long)context->R14, (unsigned long long)context->R15);
        myos_print(buf);
    }
    /* Firefox MOZ_CRASH: `mov [gMozCrashReason], rax; int3` leaves the reason pointer in rax and
     * &gMozCrashReason in rcx - print the reason text (otherwise only visible in a debugger) */
    if (record && record->ExceptionCode == 0x80000003 && context)
    {
        const char *reason = NULL;
        if (context->Rcx && myos_signal_user_range_mapped((uintptr_t)context->Rcx, sizeof(void *)))
            reason = *(const char **)(uintptr_t)context->Rcx;
        if (!reason && context->Rax && myos_signal_user_range_mapped((uintptr_t)context->Rax, 1))
            reason = (const char *)(uintptr_t)context->Rax;
        if (reason && myos_signal_user_range_mapped((uintptr_t)reason, 1))
        {
            char line[260];
            int k = snprintf(line, sizeof(line), "[NTDLL-EXC] crash reason: ");
            for (int i = 0; i < 200 && k < (int)sizeof(line) - 3; i++)
            {
                if (!myos_signal_user_range_mapped((uintptr_t)reason + i, 1)) break;
                char ch = reason[i];
                if (!ch) break;
                line[k++] = (ch >= 0x20 && ch < 0x7f) ? ch : '?';
            }
            line[k++] = '\n'; line[k] = 0;
            myos_print(line);
        }
    }
    if (tag && tag[0] == 's') myos_log_exception_backtrace(context);
}

/* Crash-time pointer chase: hex-dump 64 bytes at each pointer-like register
 * and, one level deeper, 64 bytes at every user pointer found in that block.
 * Printed only from the second-chance path (post-mortem inspection of e.g.
 * an IPC MessageReader / Message object without a debugger). */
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
    myos_log_chase_block("rbp", context->Rbp & ~7ULL, 128, 2);
    myos_log_chase_block("rbx", context->Rbx & ~7ULL, 64, 1);
    myos_log_chase_block("r12", context->R12 & ~7ULL, 64, 1);
    myos_log_chase_block("r13", context->R13 & ~7ULL, 64, 1);
}

static int myos_signal_user_range_mapped(uintptr_t ptr, size_t size)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t page;
    uintptr_t last_page;

    if (!size) return 1;
    if (!ptr) return 0;
    start = ptr;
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

static unsigned int myos_signal_low_pc_unwind_logs;

static void myos_wine_exception_continue_syscall(void);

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
            char buf[128];
            snprintf(buf, sizeof(buf), "[NTDLL] exception jmp set failed tid=%d jmp=%p\n",
                     myos_exception_current_tid(), jmp);
            myos_print(buf);
        }
        return;
    }
    slot->jmp = jmp;
    if (MYOS_WINE_EXCEPTION_DEBUG) {
        char buf[160];
        snprintf(buf, sizeof(buf), "[NTDLL] exception jmp set tid=%d slot=%p jmp=%p\n",
                 myos_exception_current_tid(), slot, jmp);
        myos_print(buf);
    }
    if (jmp)
    {
        slot->code = 0;
        memset(&slot->record, 0, sizeof(slot->record));
        memset(&slot->context, 0, sizeof(slot->context));
        slot->pointers.ExceptionRecord = &slot->record;
        slot->pointers.ContextRecord = &slot->context;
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
        record->ExceptionAddress = (PVOID)(uintptr_t)context->Rip;

    jmp = myos_exception_capture_jmp_exception(record, context);
    if (!jmp)
        return FALSE;

    if (MYOS_WINE_EXCEPTION_DEBUG) {
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[NTDLL] wine __TRY caught exception code=0x%x addr=%p rip=0x%llx rsp=0x%llx\n",
                 (unsigned)status,
                 record ? record->ExceptionAddress : NULL,
                 context ? (unsigned long long)context->Rip : 0,
                 context ? (unsigned long long)context->Rsp : 0);
        myos_print(buf);
    }

    myos_wine_exception_continue_syscall();
    NTDLL_longjmp(jmp, 1);
    return TRUE;
}

static void myos_wine_exception_continue_syscall(void)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(NR_WINE_EXCEPTION_CONTINUE);
    __asm__ volatile(
        "mov %%rcx, %%r10\n\t"
        "syscall"
        : "=a"(ret)
        : "a"(enc), "c"(0)
        : "r10", "r11", "memory"
    );
    (void)ret;
}

static ULONGLONG get_ctx_reg(PCONTEXT ctx, int reg)
{
    switch (reg)
    {
    case 0: return ctx->Rax;
    case 1: return ctx->Rcx;
    case 2: return ctx->Rdx;
    case 3: return ctx->Rbx;
    case 4: return ctx->Rsp;
    case 5: return ctx->Rbp;
    case 6: return ctx->Rsi;
    case 7: return ctx->Rdi;
    case 8: return ctx->R8;
    case 9: return ctx->R9;
    case 10: return ctx->R10;
    case 11: return ctx->R11;
    case 12: return ctx->R12;
    case 13: return ctx->R13;
    case 14: return ctx->R14;
    case 15: return ctx->R15;
    default: return 0;
    }
}

static void set_ctx_reg(PCONTEXT ctx, int reg, ULONGLONG value)
{
    switch (reg)
    {
    case 0: ctx->Rax = value; break;
    case 1: ctx->Rcx = value; break;
    case 2: ctx->Rdx = value; break;
    case 3: ctx->Rbx = value; break;
    case 4: ctx->Rsp = value; break;
    case 5: ctx->Rbp = value; break;
    case 6: ctx->Rsi = value; break;
    case 7: ctx->Rdi = value; break;
    case 8: ctx->R8 = value; break;
    case 9: ctx->R9 = value; break;
    case 10: ctx->R10 = value; break;
    case 11: ctx->R11 = value; break;
    case 12: ctx->R12 = value; break;
    case 13: ctx->R13 = value; break;
    case 14: ctx->R14 = value; break;
    case 15: ctx->R15 = value; break;
    }
}

__attribute__((unused)) static void *myos_virtual_unwind(ULONGLONG image_base, PRUNTIME_FUNCTION func,
                                 PCONTEXT ctx, void **handler_data,
                                 ULONGLONG *establisher_frame)
{
    myos_unwind_info_t *info = NULL;
    myos_unwind_code_t *codes = NULL;
    ULONGLONG frame_base = ctx->Rsp;
    int machframe_seen = 0;
    uint8_t flags = 0;

    if (establisher_frame) *establisher_frame = frame_base;
    if (handler_data) *handler_data = NULL;

    for (;;)
    {
        int frame_reg;
        int i;

        info = (myos_unwind_info_t *)(uintptr_t)(image_base + func->UnwindData);
        codes = (myos_unwind_code_t *)((uint8_t *)info + 4);
        flags = info->version_flags >> 3;
        frame_reg = info->frame_reg_offset & 0x0f;

        if (frame_reg)
            frame_base = get_ctx_reg(ctx, frame_reg) -
                         (ULONGLONG)((info->frame_reg_offset >> 4) & 0x0f) * 16;

        for (i = 0; i < info->count_of_codes; )
        {
            uint8_t op = codes[i].unwind_op_info & 0x0f;
            uint8_t op_info = codes[i].unwind_op_info >> 4;
            switch (op)
            {
            case MYOS_UWOP_PUSH_NONVOL:
                set_ctx_reg(ctx, op_info, *(ULONGLONG *)(uintptr_t)ctx->Rsp);
                ctx->Rsp += 8;
                i += 1;
                break;
            case MYOS_UWOP_ALLOC_SMALL:
                ctx->Rsp += (ULONGLONG)op_info * 8 + 8;
                i += 1;
                break;
            case MYOS_UWOP_ALLOC_LARGE:
                if (op_info == 0)
                {
                    ctx->Rsp += (ULONGLONG)codes[i + 1].frame_offset * 8;
                    i += 2;
                }
                else
                {
                    ctx->Rsp += *(uint32_t *)&codes[i + 1];
                    i += 3;
                }
                break;
            case MYOS_UWOP_SET_FPREG:
                ctx->Rsp = frame_base;
                if (establisher_frame) *establisher_frame = frame_base;
                i += 1;
                break;
            case MYOS_UWOP_SAVE_NONVOL:
                set_ctx_reg(ctx, op_info,
                            *(ULONGLONG *)(uintptr_t)(frame_base + (ULONGLONG)codes[i + 1].frame_offset * 8));
                i += 2;
                break;
            case MYOS_UWOP_SAVE_NONVOL_FAR:
                set_ctx_reg(ctx, op_info,
                            *(ULONGLONG *)(uintptr_t)(frame_base + *(uint32_t *)&codes[i + 1]));
                i += 3;
                break;
            case MYOS_UWOP_SAVE_XMM128:
                i += 2;
                break;
            case MYOS_UWOP_SAVE_XMM128_FAR:
                i += 3;
                break;
            case MYOS_UWOP_PUSH_MACHFRAME:
                /* Hardware/kernel-pushed frame: RIP, CS, RFLAGS, old RSP, SS.
                 * OpInfo=1 means there's an error code pushed first (skip it). */
                if (op_info) ctx->Rsp += 8;
                ctx->Rip = *(ULONGLONG *)(uintptr_t)ctx->Rsp;
                ctx->Rsp = *(ULONGLONG *)(uintptr_t)(ctx->Rsp + 24);
                machframe_seen = 1;
                i += 1;
                break;
            default:
                i += 1;
                break;
            }
        }

        if (!(flags & MYOS_UNW_FLAG_CHAININFO))
            break;

        /* Chained entries are part of the same function unwind. Process all
         * chained opcodes before popping the caller return address. */
        {
            uint32_t aligned = (info->count_of_codes + 1) & ~1u;
            func = (PRUNTIME_FUNCTION)&codes[aligned];
        }
    }

    /* Only do the standard "pop return address" if PUSH_MACHFRAME was NOT
     * encountered — MACHFRAME already set RIP/RSP from the hardware frame. */
    if (!machframe_seen)
    {
        ctx->Rip = *(ULONGLONG *)(uintptr_t)ctx->Rsp;
        ctx->Rsp += 8;
    }

    if (flags & (MYOS_UNW_FLAG_EHANDLER | MYOS_UNW_FLAG_UHANDLER))
    {
        uint32_t aligned = (info->count_of_codes + 1) & ~1u;
        uint32_t *handler_rva = (uint32_t *)&codes[aligned];
        if (handler_data) *handler_data = handler_rva + 1;
        return (void *)(uintptr_t)(image_base + *handler_rva);
    }

    return NULL;
}

void __stdcall RtlUnwind(PVOID TargetFrame, PVOID TargetIp,
                         PEXCEPTION_RECORD ExceptionRecord, PVOID ReturnValue)
{
    CONTEXT context;

    DBG_ENTER("NTDLL", "RtlUnwind");
    DBG_ARG_HEX("TargetFrame", TargetFrame);
    DBG_SEP(); DBG_ARG_HEX("TargetIp", TargetIp);
    DBG_SEP(); DBG_ARG_HEX("ExceptionRecord", ExceptionRecord);
    DBG_SEP(); DBG_ARG_HEX("ReturnValue", ReturnValue);
    DBG_END_ARGS();

    RtlUnwindEx(TargetFrame, TargetIp, ExceptionRecord, ReturnValue, &context, NULL);
}

/* ---- dynamic function tables: unwind data of code that is not part of an image ----
 * Just-in-time compilers register their code here: RtlAddFunctionTable (a fixed table),
 * RtlAddGrowableFunctionTable (a table that gets more entries) and
 * RtlInstallFunctionTableCallback (the owner is asked per address).  They were stubs: every frame
 * of JIT code looked like a leaf function to the exception dispatcher, the frames above it were
 * walked with a wrong stack pointer - .NET up to 8 (which raises managed exceptions through SEH)
 * died in a stack cookie check at its first throw. */
typedef PRUNTIME_FUNCTION (__stdcall *myos_dyn_callback_t)(ULONGLONG pc, PVOID context);
typedef struct
{
    int kind;                       /* 0 free, 1 fixed, 2 growable, 3 callback */
    ULONGLONG base, end;            /* address range (callback, growable); base of the RVAs */
    PRUNTIME_FUNCTION funcs;
    ULONG count, max_count;
    ULONGLONG id;                   /* callback: TableIdentifier */
    myos_dyn_callback_t callback;
    PVOID context;
} myos_dyn_table_t;
#define MYOS_DYN_TABLES 512
static myos_dyn_table_t myos_dyn_tables[MYOS_DYN_TABLES];
static volatile int myos_dyn_lock;
static volatile int myos_dyn_used;         /* highest index in use + 1 */

static void myos_dyn_enter(void) { while (__sync_lock_test_and_set(&myos_dyn_lock, 1)) myos_task_yield(); }
static void myos_dyn_leave(void) { __sync_lock_release(&myos_dyn_lock); }

static myos_dyn_table_t *myos_dyn_alloc(void)
{
    for (int i = 0; i < MYOS_DYN_TABLES; i++)
        if (!myos_dyn_tables[i].kind)
        {
            if (i >= myos_dyn_used) myos_dyn_used = i + 1;
            return &myos_dyn_tables[i];
        }
    return NULL;
}

static PRUNTIME_FUNCTION myos_dyn_search(PRUNTIME_FUNCTION funcs, ULONG count, ULONGLONG base, ULONGLONG pc)
{
    int min = 0, max = (int)count - 1;
    while (min <= max)
    {
        int pos = (min + max) / 2;
        if (pc < base + funcs[pos].BeginAddress) max = pos - 1;
        else if (pc >= base + funcs[pos].EndAddress) min = pos + 1;
        else
        {
            PRUNTIME_FUNCTION f = &funcs[pos];
            while (f->UnwindData & 1) f = (PRUNTIME_FUNCTION)(uintptr_t)(base + (f->UnwindData & ~1u));   /* chained entry */
            return f;
        }
    }
    return NULL;
}

static PRUNTIME_FUNCTION myos_dyn_lookup(ULONGLONG pc, ULONGLONG *image_base)
{
    PRUNTIME_FUNCTION found = NULL;
    myos_dyn_callback_t cb = NULL;
    PVOID cb_context = NULL;
    ULONGLONG cb_base = 0;

    if (!myos_dyn_used) return NULL;
    myos_dyn_enter();
    for (int i = 0; i < myos_dyn_used && !found && !cb; i++)
    {
        myos_dyn_table_t *t = &myos_dyn_tables[i];
        switch (t->kind)
        {
        case 1:
            if (t->count && pc >= t->base + t->funcs[0].BeginAddress && pc < t->base + t->funcs[t->count - 1].EndAddress &&
                (found = myos_dyn_search(t->funcs, t->count, t->base, pc))) *image_base = t->base;
            break;
        case 2:
            if (pc >= t->base && pc < t->end && (found = myos_dyn_search(t->funcs, t->count, t->base, pc))) *image_base = t->base;
            break;
        case 3:
            if (pc >= t->base && pc < t->end) { cb = t->callback; cb_context = t->context; cb_base = t->base; }
            break;
        }
    }
    myos_dyn_leave();
    if (cb && (found = cb(pc, cb_context))) *image_base = cb_base;      /* called without the lock: it may take its own */
    return found;
}

/* images first (the kernel knows their .pdata), then the dynamic tables */
static void *myos_lookup_fe(ULONGLONG pc, ULONGLONG *image_base)
{
    void *entry = myos_lookup_function_entry(pc, image_base);
    if (!entry) entry = myos_dyn_lookup(pc, image_base);
    /* An indirect entry (UnwindData bit 0: the rest is the RVA of another RUNTIME_FUNCTION) stands
     * for the function it points at - the cold part of a function the compiler split (profile-guided
     * builds: clr.dll of the .NET Framework).  Windows' RtlLookupFunctionEntry returns the target.
     * Handed out as it was, its "unwind information" was read at an odd address as garbage and the
     * frame unwound to itself: the 64-bit .NET Framework hung at its first internal C++ exception. */
    if (entry && image_base) {
        PRUNTIME_FUNCTION f = (PRUNTIME_FUNCTION)entry;
        int hops = 0;
        while ((f->UnwindData & 1) && hops++ < 8)
            f = (PRUNTIME_FUNCTION)(uintptr_t)(*image_base + (f->UnwindData & ~1u));
        entry = f;
    }
    return entry;
}

UCHAR __stdcall RtlAddFunctionTable(PRUNTIME_FUNCTION FunctionTable, ULONG EntryCount, ULONGLONG BaseAddress)
{
    myos_dyn_table_t *t;
    if (!FunctionTable) return 0;
    myos_dyn_enter();
    if ((t = myos_dyn_alloc()))
    {
        t->base = BaseAddress; t->end = 0; t->funcs = FunctionTable; t->count = t->max_count = EntryCount;
        t->id = 0; t->callback = NULL; t->context = NULL;
        t->kind = 1;
    }
    myos_dyn_leave();
    return t != NULL;
}

UCHAR __stdcall RtlDeleteFunctionTable(PRUNTIME_FUNCTION FunctionTable)
{
    UCHAR ret = 0;
    myos_dyn_enter();
    for (int i = 0; i < myos_dyn_used; i++)
    {
        myos_dyn_table_t *t = &myos_dyn_tables[i];
        if ((t->kind == 1 && t->funcs == FunctionTable) ||
            (t->kind == 3 && t->id == (ULONGLONG)(uintptr_t)FunctionTable)) { t->kind = 0; ret = 1; break; }
    }
    myos_dyn_leave();
    return ret;
}

NTSTATUS __stdcall RtlAddGrowableFunctionTable(void **DynamicTable, void *FunctionTable, ULONG EntryCount,
                                               ULONG MaximumEntryCount, ULONG_PTR RangeBase, ULONG_PTR RangeEnd)
{
    myos_dyn_table_t *t;
    if (!DynamicTable || !FunctionTable) return STATUS_INVALID_PARAMETER;
    myos_dyn_enter();
    if ((t = myos_dyn_alloc()))
    {
        t->base = RangeBase; t->end = RangeEnd; t->funcs = FunctionTable; t->count = EntryCount; t->max_count = MaximumEntryCount;
        t->id = 0; t->callback = NULL; t->context = NULL;
        t->kind = 2;
    }
    myos_dyn_leave();
    if (!t) return STATUS_NO_MEMORY;
    *DynamicTable = t;
    return STATUS_SUCCESS;
}

void __stdcall RtlGrowFunctionTable(void *DynamicTable, ULONG NewEntryCount)
{
    myos_dyn_table_t *t = DynamicTable;
    if (t < myos_dyn_tables || t >= myos_dyn_tables + MYOS_DYN_TABLES) return;
    myos_dyn_enter();
    if (t->kind == 2 && NewEntryCount > t->count && NewEntryCount <= t->max_count) t->count = NewEntryCount;
    myos_dyn_leave();
}

void __stdcall RtlDeleteGrowableFunctionTable(void *DynamicTable)
{
    myos_dyn_table_t *t = DynamicTable;
    if (t < myos_dyn_tables || t >= myos_dyn_tables + MYOS_DYN_TABLES) return;
    myos_dyn_enter();
    if (t->kind == 2) t->kind = 0;
    myos_dyn_leave();
}

UCHAR __stdcall RtlInstallFunctionTableCallback(ULONG_PTR TableIdentifier, ULONG_PTR BaseAddress, ULONG Length,
                                                  void *Callback, PVOID Context, const WCHAR *OutOfProcessCallbackDll)
{
    myos_dyn_table_t *t;
    (void)OutOfProcessCallbackDll;
    if ((TableIdentifier & 3) != 3 || !Callback) return FALSE;     /* Windows asks for the two low bits */
    myos_dyn_enter();
    if ((t = myos_dyn_alloc()))
    {
        t->base = BaseAddress; t->end = BaseAddress + Length; t->funcs = NULL; t->count = t->max_count = 0;
        t->id = TableIdentifier; t->callback = (myos_dyn_callback_t)Callback; t->context = Context;
        t->kind = 3;
    }
    myos_dyn_leave();
    return t != NULL;
}

PRUNTIME_FUNCTION __stdcall RtlLookupFunctionEntry(ULONGLONG ControlPc,
                                                   ULONGLONG *ImageBase,
                                                   PUNWIND_HISTORY_TABLE HistoryTable)
{
    PRUNTIME_FUNCTION entry;
    ULONGLONG base = 0;

    DBG_ENTER("NTDLL", "RtlLookupFunctionEntry");
    DBG_ARG_HEX("ControlPc", ControlPc);
    DBG_SEP(); DBG_ARG_HEX("ImageBase", ImageBase);
    DBG_SEP(); DBG_ARG_HEX("HistoryTable", HistoryTable);
    DBG_END_ARGS();

    if (ControlPc < 0x10000)
    {
        if (ImageBase) *ImageBase = 0;
        (void)HistoryTable;
        return NULL;
    }

    entry = (PRUNTIME_FUNCTION)myos_lookup_fe(ControlPc, &base);
    if (ImageBase) *ImageBase = base;
    (void)HistoryTable;

    /* Debug trace for SEH diagnosis (gated on DLL_DEBUG=1). */
    if (_dll_dbg > 0)
    {
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[SEH-DBG] RtlLookupFunctionEntry(0x%llx) -> entry=%p base=0x%llx\n",
                 (unsigned long long)ControlPc, entry, (unsigned long long)base);
        myos_print(buf);
        if (entry) {
            snprintf(buf, sizeof(buf),
                     "[SEH-DBG]   entry: begin=0x%x end=0x%x unwind=0x%x\n",
                     entry->BeginAddress, entry->EndAddress, entry->UnwindData);
            myos_print(buf);
        }
    }

    DBG_ENTER("NTDLL-RET", "RtlLookupFunctionEntry");
    DBG_ARG_HEX("ControlPc", ControlPc);
    DBG_SEP(); DBG_ARG_HEX("entry", entry);
    DBG_SEP(); DBG_ARG_HEX("base", base);
    DBG_END_ARGS();
    return entry;
}

/* ---- the complete unwinder (after Wine's dlls/ntdll/unwind.c, x86-64 part) ----
 * The first version here walked all unwind codes whatever the program counter was and knew neither
 * epilogues, saved XMM registers nor the context pointers.  Runtimes that unwind their own frames
 * with RtlVirtualUnwind depend on all of them: the .NET runtime builds the register set a catch /
 * finally block runs with from the *pointers* (KNONVOLATILE_CONTEXT_POINTERS) - without them a
 * finally block ran with rbp = 0. */
typedef struct { unsigned char offset; unsigned char code : 4; unsigned char info : 4; } myos_uw_op_t;
typedef struct
{
    unsigned char version : 3, flags : 5;
    unsigned char prolog;
    unsigned char count;
    unsigned char frame_reg : 4, frame_offset : 4;
    myos_uw_op_t opcodes[1];
} myos_uw_info_t;
typedef struct { void *FloatingContext[16]; ULONGLONG *IntegerContext[16]; } myos_uw_ctx_ptrs_t;

#define MYOS_UW_INT(ctx, reg)  (((ULONGLONG *)((char *)(ctx) + 0x78))[reg])              /* CONTEXT.Rax ... R15 */
#define MYOS_UW_XMM(ctx, reg)  ((char *)(ctx) + 0x1a0 + (reg) * 16)                      /* CONTEXT.Xmm0 ... */

static void myos_uw_set_int(PCONTEXT ctx, myos_uw_ctx_ptrs_t *p, int reg, ULONGLONG *val)
{
    MYOS_UW_INT(ctx, reg) = *val;
    if (p) p->IntegerContext[reg] = val;
}

static void myos_uw_set_xmm(PCONTEXT ctx, myos_uw_ctx_ptrs_t *p, int reg, void *val)
{
    memcpy(MYOS_UW_XMM(ctx, reg), val, 16);
    if (p) p->FloatingContext[reg] = val;
}

static int myos_uw_op_size(myos_uw_op_t op)
{
    switch (op.code)
    {
    case 1: return 2 + (op.info != 0);          /* UWOP_ALLOC_LARGE */
    case 4: case 8: case 6: return 2;           /* SAVE_NONVOL, SAVE_XMM128, EPILOG */
    case 5: case 9: return 3;                   /* SAVE_NONVOL_FAR, SAVE_XMM128_FAR */
    default: return 1;
    }
}

static void *myos_lookup_fe(ULONGLONG pc, ULONGLONG *image_base);
static const void *myos_uw_main_start(const RUNTIME_FUNCTION *f, ULONGLONG base)
{
    while (f->UnwindData)
    {
        const myos_uw_info_t *info = (const myos_uw_info_t *)(uintptr_t)(base + f->UnwindData);
        if (!(info->flags & 4)) break;
        f = (const RUNTIME_FUNCTION *)&info->opcodes[(info->count + 1) & ~1];
    }
    return (const char *)(uintptr_t)base + f->BeginAddress;
}

static int myos_uw_in_function(const unsigned char *pc, ULONGLONG base, const RUNTIME_FUNCTION *function)
{
    PRUNTIME_FUNCTION f;
    ULONGLONG pc_base = 0;
    if ((ULONGLONG)(uintptr_t)pc - base >= function->BeginAddress && (ULONGLONG)(uintptr_t)pc - base < function->EndAddress) return 1;
    if (!(f = (PRUNTIME_FUNCTION)myos_lookup_fe((ULONGLONG)(uintptr_t)pc, &pc_base))) return 0;
    return myos_uw_main_start(f, pc_base) == myos_uw_main_start(function, base);
}

static int myos_uw_inside_epilog(const unsigned char *pc, ULONGLONG base, const RUNTIME_FUNCTION *function)
{
    if (!myos_signal_user_range_mapped((uintptr_t)pc, 16)) return 0;
    /* add or lea must be the first instruction, and it must have a rex.W prefix */
    if ((pc[0] & 0xf8) == 0x48)
    {
        switch (pc[1])
        {
        case 0x81: if (pc[0] == 0x48 && pc[2] == 0xc4) { pc += 7; break; } return 0;   /* add $nnnn,%rsp */
        case 0x83: if (pc[0] == 0x48 && pc[2] == 0xc4) { pc += 4; break; } return 0;   /* add $n,%rsp */
        case 0x8d:                                                                       /* lea n(reg),%rsp */
            if (pc[0] & 0x06) return 0;
            if (((pc[2] >> 3) & 7) != 4) return 0;
            if ((pc[2] & 7) == 4) return 0;
            if ((pc[2] >> 6) == 1) { pc += 4; break; }
            if ((pc[2] >> 6) == 2) { pc += 7; break; }
            return 0;
        }
    }
    for (;;)
    {
        unsigned char rex = 0;
        if (!myos_signal_user_range_mapped((uintptr_t)pc, 8)) return 0;
        if ((*pc & 0xf0) == 0x40) rex = *pc++ & 0x0f;
        switch (*pc)
        {
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:   /* pop */
            pc++;
            continue;
        case 0xc2: case 0xc3: return 1;                                                 /* ret */
        case 0xe9: pc += 5 + *(int *)(pc + 1); return !myos_uw_in_function(pc, base, function);
        case 0xeb: pc += 2 + (signed char)pc[1]; return !myos_uw_in_function(pc, base, function);
        case 0xf3: return pc[1] == 0xc3;                                                /* rep; ret */
        case 0xff:                                                                      /* jmp */
            if (rex && rex != 8) return 0;
            if (pc[1] == 0x25) return 1;
            return rex && ((pc[1] >> 3) & 7) == 4;
        }
        return 0;
    }
}

static void myos_uw_interpret_epilog(const unsigned char *pc, PCONTEXT ctx, myos_uw_ctx_ptrs_t *p)
{
    for (;;)
    {
        unsigned char rex = 0;
        if ((*pc & 0xf0) == 0x40) rex = *pc++ & 0x0f;
        switch (*pc)
        {
        case 0x58: case 0x59: case 0x5a: case 0x5b: case 0x5c: case 0x5d: case 0x5e: case 0x5f:
            myos_uw_set_int(ctx, p, *pc - 0x58 + (rex & 1) * 8, (ULONGLONG *)(uintptr_t)ctx->Rsp);
            ctx->Rsp += 8;
            pc++;
            continue;
        case 0x81: ctx->Rsp += *(int *)(pc + 2); pc += 6; continue;
        case 0x83: ctx->Rsp += (signed char)pc[2]; pc += 3; continue;
        case 0x8d:
            if ((pc[1] >> 6) == 1) { ctx->Rsp = MYOS_UW_INT(ctx, (pc[1] & 7) + (rex & 1) * 8) + (signed char)pc[2]; pc += 3; }
            else { ctx->Rsp = MYOS_UW_INT(ctx, (pc[1] & 7) + (rex & 1) * 8) + *(int *)(pc + 2); pc += 6; }
            continue;
        case 0xc2:
            ctx->Rip = *(ULONGLONG *)(uintptr_t)ctx->Rsp;
            ctx->Rsp += 8 + *(unsigned short *)(pc + 1);
            return;
        case 0xe9: case 0xeb: case 0xc3: case 0xf3: case 0xff:
            ctx->Rip = *(ULONGLONG *)(uintptr_t)ctx->Rsp;
            ctx->Rsp += 8;
            return;
        }
        return;
    }
}

/* returns the handler for the asked phase (type: 1 exception search, 2 unwind), or NULL */
static void *myos_virtual_unwind_full(ULONG type, ULONGLONG base, ULONGLONG pc, PRUNTIME_FUNCTION function,
                                      PCONTEXT ctx, void **data, ULONGLONG *frame_ret, myos_uw_ctx_ptrs_t *p)
{
    myos_uw_info_t *info;
    const unsigned char *hdata;
    ULONGLONG frame, off, dummy_frame;
    unsigned int i, prolog_offset;
    int mach_frame = 0, chained = 0;
    void *dummy_data;

    if (!frame_ret) frame_ret = &dummy_frame;
    if (!data) data = &dummy_data;
    frame = *frame_ret = ctx->Rsp;
    *data = NULL;

    for (;;)
    {
        info = (myos_uw_info_t *)(uintptr_t)(base + function->UnwindData);
        hdata = (const unsigned char *)&info->opcodes[(info->count + 1) & ~1];
        if (info->version != 1 && info->version != 2) return NULL;

        if (info->frame_reg) frame = MYOS_UW_INT(ctx, info->frame_reg) - info->frame_offset * 16;

        if (pc >= base + function->BeginAddress && pc < base + function->BeginAddress + info->prolog)
            prolog_offset = (unsigned int)(pc - base - function->BeginAddress);
        else
        {
            prolog_offset = ~0u;
            if (!chained && info->count && myos_uw_inside_epilog((const unsigned char *)(uintptr_t)pc, base, function))
            {
                myos_uw_interpret_epilog((const unsigned char *)(uintptr_t)pc, ctx, p);
                *frame_ret = info->frame_reg ? ctx->Rsp - 8 : frame;
                return NULL;
            }
        }

        for (i = 0; i < info->count; i += myos_uw_op_size(info->opcodes[i]))
        {
            if (prolog_offset < info->opcodes[i].offset) continue;   /* not executed yet */
            switch (info->opcodes[i].code)
            {
            case 0:  /* UWOP_PUSH_NONVOL */
                myos_uw_set_int(ctx, p, info->opcodes[i].info, (ULONGLONG *)(uintptr_t)ctx->Rsp);
                ctx->Rsp += 8;
                break;
            case 1:  /* UWOP_ALLOC_LARGE */
                if (info->opcodes[i].info) ctx->Rsp += *(unsigned int *)&info->opcodes[i + 1];
                else ctx->Rsp += *(unsigned short *)&info->opcodes[i + 1] * 8;
                break;
            case 2:  /* UWOP_ALLOC_SMALL */
                ctx->Rsp += (info->opcodes[i].info + 1) * 8;
                break;
            case 3:  /* UWOP_SET_FPREG */
                ctx->Rsp = *frame_ret = frame;
                break;
            case 4:  /* UWOP_SAVE_NONVOL */
                off = frame + *(unsigned short *)&info->opcodes[i + 1] * 8;
                myos_uw_set_int(ctx, p, info->opcodes[i].info, (ULONGLONG *)(uintptr_t)off);
                break;
            case 5:  /* UWOP_SAVE_NONVOL_FAR */
                off = frame + *(unsigned int *)&info->opcodes[i + 1];
                myos_uw_set_int(ctx, p, info->opcodes[i].info, (ULONGLONG *)(uintptr_t)off);
                break;
            case 8:  /* UWOP_SAVE_XMM128 */
                off = frame + *(unsigned short *)&info->opcodes[i + 1] * 16;
                myos_uw_set_xmm(ctx, p, info->opcodes[i].info, (void *)(uintptr_t)off);
                break;
            case 9:  /* UWOP_SAVE_XMM128_FAR */
                off = frame + *(unsigned int *)&info->opcodes[i + 1];
                myos_uw_set_xmm(ctx, p, info->opcodes[i].info, (void *)(uintptr_t)off);
                break;
            case 10: /* UWOP_PUSH_MACHFRAME */
                if (info->opcodes[i].info) ctx->Rsp += 8;
                ctx->Rip = *(ULONGLONG *)(uintptr_t)ctx->Rsp;
                ctx->Rsp = *(ULONGLONG *)(uintptr_t)(ctx->Rsp + 24);
                mach_frame = 1;
                break;
            default: /* UWOP_EPILOG (version 2) and unknown codes: nothing to do */
                break;
            }
        }

        if (!(info->flags & 4)) break;                      /* UNW_FLAG_CHAININFO */
        function = (PRUNTIME_FUNCTION)hdata;
        chained = 1;
    }

    if (!mach_frame)
    {
        ctx->Rip = *(ULONGLONG *)(uintptr_t)ctx->Rsp;
        ctx->Rsp += 8;
    }

    if (!(info->flags & type & 3)) return NULL;             /* no handler for this phase */
    if (prolog_offset != ~0u) return NULL;                  /* inside the prologue */
    *data = (void *)(hdata + 4);
    return (void *)(uintptr_t)(base + *(const unsigned int *)hdata);
}

PVOID __stdcall RtlVirtualUnwind(ULONG HandlerType, ULONGLONG ImageBase,
                                 ULONGLONG ControlPc, PRUNTIME_FUNCTION FunctionEntry,
                                 PCONTEXT ContextRecord, PVOID *HandlerData,
                                 ULONGLONG *EstablisherFrame, PVOID ContextPointers)
{
    PVOID handler;

    DBG_ENTER("NTDLL", "RtlVirtualUnwind");
    DBG_ARG_UINT("HandlerType", HandlerType);
    DBG_SEP(); DBG_ARG_HEX("ImageBase", ImageBase);
    DBG_SEP(); DBG_ARG_HEX("ControlPc", ControlPc);
    DBG_SEP(); DBG_ARG_HEX("FunctionEntry", FunctionEntry);
    DBG_SEP(); DBG_ARG_HEX("ContextRecord", ContextRecord);
    DBG_END_ARGS();

    if (!FunctionEntry || !ContextRecord)
    {
        ULONGLONG old_rsp;
        ULONGLONG next_rip;

        if (_dll_dbg > 0)
        {
            char buf[160];
            snprintf(buf, sizeof(buf),
                     "[SEH-DBG] RtlVirtualUnwind LEAF: pc=0x%llx rip=0x%llx rsp=0x%llx (no unwind codes)\n",
                     (unsigned long long)ControlPc,
                     ContextRecord ? (unsigned long long)ContextRecord->Rip : 0,
                     ContextRecord ? (unsigned long long)ContextRecord->Rsp : 0);
            myos_print(buf);
        }
        if (HandlerData) *HandlerData = NULL;
        if (!ContextRecord)
        {
            if (EstablisherFrame) *EstablisherFrame = 0;
            return NULL;
        }

        old_rsp = ContextRecord->Rsp;
        if (EstablisherFrame) *EstablisherFrame = old_rsp;

        /* Leaf functions have no unwind metadata. Windows unwinds them by
         * simulating a RET. Without this, Wine's SEH walker keeps retrying
         * the same low/bogus ControlPc forever after faults such as RIP=0x5. */
        if (!myos_signal_user_range_mapped((uintptr_t)old_rsp, sizeof(next_rip)))
        {
            if (ControlPc < 0x10000 && myos_signal_low_pc_unwind_logs++ < 16)
            {
                char buf[160];
                snprintf(buf, sizeof(buf),
                         "[SEH-LEAF] low pc=0x%llx rip=0x%llx rsp=0x%llx stack-unmapped\n",
                         (unsigned long long)ControlPc,
                         (unsigned long long)ContextRecord->Rip,
                         (unsigned long long)old_rsp);
                myos_print(buf);
            }
            if (EstablisherFrame) *EstablisherFrame = 0;
            ContextRecord->Rip = 0;
            return NULL;
        }
        next_rip = *(ULONGLONG *)(uintptr_t)old_rsp;
        if (ControlPc < 0x10000 && myos_signal_low_pc_unwind_logs++ < 16)
        {
            char buf[180];
            snprintf(buf, sizeof(buf),
                     "[SEH-LEAF] low pc=0x%llx rsp=0x%llx -> rip=0x%llx rsp=0x%llx\n",
                     (unsigned long long)ControlPc,
                     (unsigned long long)old_rsp,
                     (unsigned long long)next_rip,
                     (unsigned long long)(old_rsp + sizeof(next_rip)));
            myos_print(buf);
        }
        ContextRecord->Rip = next_rip;
        ContextRecord->Rsp = old_rsp + sizeof(next_rip);
        return NULL;
    }

    if (_dll_dbg > 0)
    {
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[SEH-DBG] RtlVirtualUnwind FULL: pc=0x%llx base=0x%llx rip=0x%llx rsp=0x%llx fe=%p\n",
                 (unsigned long long)ControlPc, (unsigned long long)ImageBase,
                 (unsigned long long)ContextRecord->Rip,
                 (unsigned long long)ContextRecord->Rsp, FunctionEntry);
        myos_print(buf);
    }

    handler = myos_virtual_unwind_full(HandlerType, ImageBase, ControlPc, FunctionEntry, ContextRecord,
                                       HandlerData, EstablisherFrame, (myos_uw_ctx_ptrs_t *)ContextPointers);

    if (_dll_dbg > 0)
    {
        char buf[160];
        snprintf(buf, sizeof(buf),
                 "[SEH-DBG] RtlVirtualUnwind DONE: new_rip=0x%llx new_rsp=0x%llx handler=%p\n",
                 (unsigned long long)ContextRecord->Rip,
                 (unsigned long long)ContextRecord->Rsp, handler);
        myos_print(buf);
    }
    DBG_ENTER("NTDLL-RET", "RtlVirtualUnwind");
    DBG_ARG_HEX("ControlPc", ControlPc);
    DBG_SEP(); DBG_ARG_HEX("handler", handler);
    DBG_SEP(); DBG_ARG_HEX("rip", ContextRecord ? ContextRecord->Rip : 0);
    DBG_SEP(); DBG_ARG_HEX("rsp", ContextRecord ? ContextRecord->Rsp : 0);
    DBG_SEP(); DBG_ARG_HEX("frame", EstablisherFrame ? *EstablisherFrame : 0);
    DBG_END_ARGS();
    return handler;
}

void __stdcall RtlCaptureContext(PCONTEXT ctx)
{
    ULONGLONG rflags = 0;
    USHORT seg_cs = 0, seg_ds = 0, seg_es = 0, seg_fs = 0, seg_gs = 0, seg_ss = 0;

    DBG_ENTER("NTDLL", "RtlCaptureContext");
    DBG_ARG_HEX("ctx", ctx);
    DBG_END_ARGS();

    if (!ctx) return;

    memset(ctx, 0, sizeof(*ctx));
    ctx->ContextFlags = CONTEXT_FULL;

    __asm__ volatile(
        "mov %%rax, %0\n"
        "mov %%rcx, %1\n"
        "mov %%rdx, %2\n"
        "mov %%rbx, %3\n"
        "mov %%rbp, %4\n"
        "mov %%rsi, %5\n"
        "mov %%rdi, %6\n"
        : "=m"(ctx->Rax), "=m"(ctx->Rcx), "=m"(ctx->Rdx),
          "=m"(ctx->Rbx), "=m"(ctx->Rbp), "=m"(ctx->Rsi), "=m"(ctx->Rdi));
    __asm__ volatile(
        "mov %%r8, %0\n"
        "mov %%r9, %1\n"
        "mov %%r10, %2\n"
        "mov %%r11, %3\n"
        "mov %%r12, %4\n"
        "mov %%r13, %5\n"
        "mov %%r14, %6\n"
        "mov %%r15, %7\n"
        : "=m"(ctx->R8), "=m"(ctx->R9), "=m"(ctx->R10), "=m"(ctx->R11),
          "=m"(ctx->R12), "=m"(ctx->R13), "=m"(ctx->R14), "=m"(ctx->R15));
    __asm__ volatile(
        "mov %%rsp, %0\n"
        "lea 0(%%rip), %1\n"
        : "=m"(ctx->Rsp), "=r"(ctx->Rip));

    __asm__ volatile("pushfq\n\tpopq %0" : "=r"(rflags));
    __asm__ volatile("mov %%cs, %0" : "=r"(seg_cs));
    __asm__ volatile("mov %%ds, %0" : "=r"(seg_ds));
    __asm__ volatile("mov %%es, %0" : "=r"(seg_es));
    __asm__ volatile("mov %%fs, %0" : "=r"(seg_fs));
    __asm__ volatile("mov %%gs, %0" : "=r"(seg_gs));
    __asm__ volatile("mov %%ss, %0" : "=r"(seg_ss));

    ctx->EFlags = (ULONG)rflags;
    ctx->SegCs = seg_cs;
    ctx->SegDs = seg_ds;
    ctx->SegEs = seg_es;
    ctx->SegFs = seg_fs;
    ctx->SegGs = seg_gs;
    ctx->SegSs = seg_ss;
}

void __stdcall RtlRaiseException(PEXCEPTION_RECORD record)
{
    CONTEXT ctx;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "RtlRaiseException");
    DBG_ARG_HEX("record", record);
    DBG_END_ARGS();

    if (!record) return;

    RtlCaptureContext(&ctx);
    if (!record->ExceptionAddress) record->ExceptionAddress = (PVOID)(uintptr_t)ctx.Rip;
    status = NtRaiseException(record, &ctx, TRUE);
    NtTerminateProcess((HANDLE)(intptr_t)-1, status ? status : (NTSTATUS)record->ExceptionCode);
    for (;;) {}
}

void __stdcall RtlRaiseStatus(NTSTATUS status)
{
    EXCEPTION_RECORD record;

    DBG_ENTER("NTDLL", "RtlRaiseStatus");
    DBG_ARG_INT("status", status);
    DBG_END_ARGS();

    memset(&record, 0, sizeof(record));
    record.ExceptionCode = (ULONG)status;
    record.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    RtlRaiseException(&record);
}

NTSTATUS ntdll_myos_debug_dispatch_exception_record(void *record_ptr, void *context_ptr, UCHAR first_chance)
{
    EXCEPTION_RECORD *record = (EXCEPTION_RECORD *)record_ptr;
    CONTEXT *context = (CONTEXT *)context_ptr;
    int pid;
    int tid;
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
        record->ExceptionAddress = (PVOID)(uintptr_t)context->Rip;

    return ntdll_debug_wait_for_exception(pid, tid, (NTSTATUS)record->ExceptionCode,
                                          record->ExceptionFlags, record->ExceptionRecord,
                                          record->ExceptionAddress, record->NumberParameters,
                                          record->ExceptionInformation, first_chance ? 1u : 0u);
}

NTSTATUS __stdcall NtRaiseException(PEXCEPTION_RECORD record, PCONTEXT context, UCHAR FirstChance)
{
    NTSTATUS status;
    NTSTATUS debug_status;

    DBG_ENTER("NTDLL", "NtRaiseException");
    DBG_ARG_HEX("record", record);
    DBG_SEP();
    DBG_ARG_HEX("context", context);
    DBG_SEP();
    DBG_ARG_UINT("FirstChance", FirstChance);
    DBG_END_ARGS();

    status = record ? (NTSTATUS)record->ExceptionCode : STATUS_UNSUCCESSFUL;
    if (context && record && !record->ExceptionAddress)
        record->ExceptionAddress = (PVOID)(uintptr_t)context->Rip;

    myos_log_nt_exception("raise", record, context, FirstChance, status);

    if (FirstChance && record && context && ntdll_try_exception_jmp(record, context))
        return STATUS_SUCCESS;


    if (MYOS_WINE_NTCONTINUE_DEBUG) {
        char buf[200];
        snprintf(buf, sizeof(buf),
                 "[NTDLL] NtRaiseException pid=%u tid=%u code=0x%x addr=%p flags=0x%x first=%d rip=0x%llx rsp=0x%llx\n",
                 (unsigned)myos_get_pid(),
                 (unsigned)myos_thread_self(),
                 (unsigned)status,
                 record ? record->ExceptionAddress : NULL,
                 record ? (unsigned)record->ExceptionFlags : 0,
                 (int)FirstChance,
                 context ? (unsigned long long)context->Rip : 0,
                 context ? (unsigned long long)context->Rsp : 0);
        myos_print(buf);
    }

    /* First-chance: dispatch through Wine's VEH/SEH exception handlers.
     * dispatch_exception() (from Wine exception.c compiled into ntdll.dll) will:
     * - Call call_vectored_handlers → NtContinue if handled (never returns)
     * - Call call_seh_handlers → NtContinue if handled (never returns)
     * - Call NtRaiseException(rec, ctx, FALSE) for second-chance if unhandled */
    if (FirstChance && record && context) {
        extern NTSTATUS __attribute__((ms_abi)) dispatch_exception(EXCEPTION_RECORD *rec, CONTEXT *ctx);
        return dispatch_exception(record, context);
    }

    /* Second-chance (unhandled) — terminate the process. */
    debug_status = ntdll_myos_debug_dispatch_exception_record(record, context, FALSE);
    if (debug_status == DBG_CONTINUE || debug_status == DBG_EXCEPTION_HANDLED)
    {
        if (context) NtContinue(context, FALSE);
        return debug_status;
    }

    /* Nobody handled it.  On Windows the handler at the bottom of every thread's stack runs the
     * process's unhandled exception filter now (SetUnhandledExceptionFilter: a runtime's "Unhandled
     * exception ..." report, a crash reporter).  The frame walk does not always reach that handler
     * here (threads start in the backend's trampoline; a walk that ends in frames without unwind
     * data), so the filter is given its chance once per thread before the process ends. */
    if (record && context)
    {
        extern LONG __attribute__((ms_abi)) call_unhandled_exception_filter(EXCEPTION_POINTERS *eptr);
        static volatile unsigned int filter_tid;
        unsigned int tid = (unsigned int)myos_thread_self();
        if (filter_tid != tid)
        {
            EXCEPTION_POINTERS ep = { record, context };
            LONG r;
            filter_tid = tid;
            r = call_unhandled_exception_filter(&ep);
            filter_tid = 0;
            if (r == -1 /* EXCEPTION_CONTINUE_EXECUTION */) { NtContinue(context, FALSE); return STATUS_SUCCESS; }
        }
    }

    myos_log_nt_exception("second-chance-terminate", record, context, FirstChance, status);
    /* VcppException(ERROR_SEVERITY_ERROR, ERROR_MOD_NOT_FOUND / ERROR_PROC_NOT_FOUND)
     * from the MSVC delay-load helper: say which DLL / import it was trying to
     * resolve (ExceptionInformation[0] -> DelayLoadInfo). */
    if (record && (record->ExceptionCode == 0xC06D007E || record->ExceptionCode == 0xC06D007F) &&
        record->NumberParameters >= 1)
    {
        const char **dli = (const char **)(uintptr_t)record->ExceptionInformation[0];
        if (myos_signal_user_range_mapped((uintptr_t)dli, 72))
        {
            const char *dll = dli[3];               /* szDll */
            const char *proc = dli[5];              /* dlp.szProcName (when imported by name) */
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
    /* the report once more at the end, so it survives a log that dropped the beginning */
    myos_log_nt_exception("second-chance-terminate (repeat)", record, context, FirstChance, status);
    NtTerminateProcess((HANDLE)(intptr_t)-1, status);
    for (;;) {}
}

/* __wine_spec_unimplemented_stub is now in Wine's exception.c (modified to
 * log-and-return instead of raising a NONCONTINUABLE exception). */

__attribute__((naked, noreturn)) static void ntcontinue_restore_context(PCONTEXT context)
{
    /* Restore the SSE state first when the context carries it
     * (CONTEXT_FLOATING_POINT = 0x8): MxCsr at 0x34, Xmm0..15 at 0x1a0.
     * Wine's RtlRestoreContext/RtlUnwindEx rely on non-volatile XMM6-15
     * coming back from the context. */
    __asm__ volatile(
        "mov %rcx, %r10\n\t"
        "testl $0x8, 0x30(%r10)\n\t"
        "jz 1f\n\t"
        "ldmxcsr 0x34(%r10)\n\t"
        "movups 0x1a0(%r10), %xmm0\n\t"
        "movups 0x1b0(%r10), %xmm1\n\t"
        "movups 0x1c0(%r10), %xmm2\n\t"
        "movups 0x1d0(%r10), %xmm3\n\t"
        "movups 0x1e0(%r10), %xmm4\n\t"
        "movups 0x1f0(%r10), %xmm5\n\t"
        "movups 0x200(%r10), %xmm6\n\t"
        "movups 0x210(%r10), %xmm7\n\t"
        "movups 0x220(%r10), %xmm8\n\t"
        "movups 0x230(%r10), %xmm9\n\t"
        "movups 0x240(%r10), %xmm10\n\t"
        "movups 0x250(%r10), %xmm11\n\t"
        "movups 0x260(%r10), %xmm12\n\t"
        "movups 0x270(%r10), %xmm13\n\t"
        "movups 0x280(%r10), %xmm14\n\t"
        "movups 0x290(%r10), %xmm15\n\t"
        "1:\n\t"
        "mov 0x98(%r10), %rsp\n\t"
        "sub $8, %rsp\n\t"
        "mov 0xf8(%r10), %rax\n\t"
        "mov %rax, (%rsp)\n\t"
        "mov 0x44(%r10), %eax\n\t"
        "push %rax\n\t"
        "popfq\n\t"
        "mov 0x78(%r10), %rax\n\t"
        "mov 0x80(%r10), %rcx\n\t"
        "mov 0x88(%r10), %rdx\n\t"
        "mov 0x90(%r10), %rbx\n\t"
        "mov 0xa0(%r10), %rbp\n\t"
        "mov 0xa8(%r10), %rsi\n\t"
        "mov 0xb0(%r10), %rdi\n\t"
        "mov 0xb8(%r10), %r8\n\t"
        "mov 0xc0(%r10), %r9\n\t"
        "mov 0xd8(%r10), %r12\n\t"
        "mov 0xe0(%r10), %r13\n\t"
        "mov 0xe8(%r10), %r14\n\t"
        "mov 0xf0(%r10), %r15\n\t"
        "mov 0xd0(%r10), %r11\n\t"
        "mov 0xc8(%r10), %r10\n\t"
        "ret\n\t");
}

NTSTATUS __stdcall NtContinue(PCONTEXT context, UCHAR TestAlert)
{
    DBG_ENTER("NTDLL", "NtContinue");
    DBG_ARG_HEX("context", context);
    DBG_SEP();
    DBG_ARG_UINT("TestAlert", TestAlert);
    if (context)
    {
        DBG_SEP(); DBG_ARG_HEX("rip", context->Rip);
        DBG_SEP(); DBG_ARG_HEX("rsp", context->Rsp);
        DBG_SEP(); DBG_ARG_HEX("rcx", context->Rcx);
        DBG_SEP(); DBG_ARG_HEX("rdx", context->Rdx);
        DBG_SEP(); DBG_ARG_HEX("rbx", context->Rbx);
        DBG_SEP(); DBG_ARG_HEX("rbp", context->Rbp);
        DBG_SEP(); DBG_ARG_HEX("rsi", context->Rsi);
        DBG_SEP(); DBG_ARG_HEX("rdi", context->Rdi);
        DBG_SEP(); DBG_ARG_HEX("r8", context->R8);
        DBG_SEP(); DBG_ARG_HEX("r9", context->R9);
        DBG_SEP(); DBG_ARG_HEX("r10", context->R10);
        DBG_SEP(); DBG_ARG_HEX("r11", context->R11);
        DBG_SEP(); DBG_ARG_HEX("rax", context->Rax);
        DBG_SEP(); DBG_ARG_HEX("eflags", context->EFlags);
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
        snprintf(buf, sizeof(buf),
                 "[NTDLL] NtContinue: Rip=0x%llx Rsp=0x%llx Rcx=0x%llx Rdx=0x%llx EFlags=0x%x\n",
                 (unsigned long long)context->Rip,
                 (unsigned long long)context->Rsp,
                 (unsigned long long)context->Rcx,
                 (unsigned long long)context->Rdx,
                 (unsigned int)context->EFlags);
        myos_print(buf);
    }

    myos_wine_exception_continue_syscall();
    ntcontinue_restore_context(context);
}

/* Unwind from the faulting context and print the return-address chain
 * ("[NTDLL-EXC-BT] rip rip ..."), so a crash in an app without a debugger
 * attached still tells which functions led there (symbolize offline). */
/* inside the current thread's stack (its whole reservation: DeallocationStack .. StackBase), 8-byte aligned */
static int myos_bt_on_stack(ULONGLONG p)
{
    /* 64-bit TEB: StackBase +0x08, StackLimit +0x10, DeallocationStack +0x1478 (myos_range_in_own_stack) */
    const unsigned char *teb;
    ULONGLONG lo, hi;
    __asm__ volatile ("movq %%gs:0x30, %0" : "=r"(teb));      /* this file is x86-64 only */
    if (!teb) return 0;
    hi = *(const ULONGLONG *)(teb + 0x08);
    lo = *(const ULONGLONG *)(teb + 0x1478);
    if (!lo) lo = *(const ULONGLONG *)(teb + 0x10);
    return !(p & 7) && lo && p >= lo && p + 8 <= hi;
}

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
        ULONGLONG base = 0, frame = 0;
        RUNTIME_FUNCTION *fn;
        void *data = NULL;
        int k = snprintf(line + len, sizeof(line) - len, " %llx", (unsigned long long)ctx.Rip);
        if (k < 0) break;
        len += k;
        /* the walk stops at the first frame whose stack pointer - or frame register, which the unwind
         * turns into the stack pointer - is not on this thread's stack: a frame the unwinder cannot
         * follow (code without unwind data taken for a leaf) left garbage there, and RtlVirtualUnwind
         * read [rsp] with rsp = 9 (a diagnostic took VS Code's main process down, 2026-11-23) */
        if (!myos_bt_on_stack(ctx.Rsp) || !myos_signal_user_range_mapped((uintptr_t)ctx.Rsp, 8)) break;
        fn = ctx.Rip ? RtlLookupFunctionEntry(ctx.Rip, &base, NULL) : NULL;
        if (!fn)
        {
            /* leaf function: return address is at [rsp] */
            ctx.Rip = *(ULONGLONG *)(uintptr_t)ctx.Rsp;
            ctx.Rsp += 8;
            continue;
        }
        {
            const unsigned char *ui = (const unsigned char *)(uintptr_t)(base + fn->UnwindData);
            int freg;
            if (!myos_signal_user_range_mapped((uintptr_t)ui, 4)) break;
            freg = ui[3] & 0x0f;                               /* UNWIND_INFO.FrameRegister */
            if (freg && !myos_bt_on_stack((&ctx.Rax)[freg])) break;
        }
        RtlVirtualUnwind(0 /* UNW_FLAG_NHANDLER */, base, ctx.Rip, fn, &ctx, &data, &frame, NULL);
    }
    line[len++] = '\n';
    line[len] = 0;
    myos_print(line);

    /* Second view: every qword on the faulting stack that points into a
     * loaded image (return addresses the unwinder could not follow). */
    {
        extern void * __stdcall RtlPcToFileHeader(void *pc, void **base);
        uintptr_t sp = (uintptr_t)context->Rsp & ~7ULL;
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

