/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_misc.c — Miscellaneous: system info, time, objects, loaders
 *
 * Maps NT system calls to MyOS:
 *   NtQuerySystemInformation    → myos_get_task_info / myos_uptime
 *   NtQueryPerformanceCounter   → KUSER_SHARED_DATA fast path
 *   NtQuerySystemTime           → myos_get_time
 *   NtDuplicateObject           → myos_handle_dup
 *   DbgPrint                    → myos_print
 *   Ldr* (loader functions)     → myos_dlopen/dlsym
 *   Rtl version functions
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_arch.h"
#include "ntdll_myos_job.h"
#include "ntdll_myos_debug.h"
#include "ntdll_myos_transaction.h"
#include "ntdll_myos_win32srv.h"
#include "dll_debug.h"
#include "../../lib/timezones.h"
extern void myos_print(const char *s);
extern int _snprintf(char *, unsigned long long, const char *, ...);

extern NTSTATUS __cdecl DbgPrint(const char *fmt, ...);

#define MYOS_QPC_FREQUENCY 10000000LL
#define MYOS_KUSER_SHARED_DATA_BASE 0x7ffe0000ULL
#define MYOS_KUSER_INTERRUPT_TIME   0x008u
#define MYOS_KUSER_SYSTEM_TIME      0x014u

#ifndef MYOS_WINE_DBGPRINT_DEBUG
#define MYOS_WINE_DBGPRINT_DEBUG MYOS_WINE_DEBUG
#endif

typedef struct _MYOS_RTL_SYSTEM_TIME {
    USHORT wYear;
    USHORT wMonth;
    USHORT wDayOfWeek;
    USHORT wDay;
    USHORT wHour;
    USHORT wMinute;
    USHORT wSecond;
    USHORT wMilliseconds;
} MYOS_RTL_SYSTEM_TIME;

typedef struct _MYOS_RTL_TIME_ZONE_INFORMATION {
    LONG Bias;
    WCHAR StandardName[32];
    MYOS_RTL_SYSTEM_TIME StandardDate;
    LONG StandardBias;
    WCHAR DaylightName[32];
    MYOS_RTL_SYSTEM_TIME DaylightDate;
    LONG DaylightBias;
} MYOS_RTL_TIME_ZONE_INFORMATION;

typedef struct _MYOS_RTL_DYNAMIC_TIME_ZONE_INFORMATION {
    LONG Bias;
    WCHAR StandardName[32];
    MYOS_RTL_SYSTEM_TIME StandardDate;
    LONG StandardBias;
    WCHAR DaylightName[32];
    MYOS_RTL_SYSTEM_TIME DaylightDate;
    LONG DaylightBias;
    WCHAR TimeZoneKeyName[128];
    UCHAR DynamicDaylightTimeDisabled;
} MYOS_RTL_DYNAMIC_TIME_ZONE_INFORMATION;

/* Monotonic microseconds without a syscall: the kernel publishes its TSC
 * calibration in the KUSER page (MyOS private offsets 0xF00/0xF08); until it
 * has calibrated we fall back to the myos_timer_get_monotonic_us syscall. */
#define MYOS_KUSER_TSC_PER_US 0xF00u
#define MYOS_KUSER_BOOT_TSC   0xF08u
#define MYOS_KUSER_TSC_TO_100NS 0xF28u          /* 2^64 * 10^7 / rate: the upper half of cycles * this = units of 100 ns (kernel of 2026-12-26 and later) */
static uint64_t myos_monotonic_100ns(void)      /* 0 = the kernel does not say */
{
    volatile uint8_t *page = (volatile uint8_t *)(uintptr_t)MYOS_KUSER_SHARED_DATA_BASE;
    uint64_t mul = *(volatile uint64_t *)(page + MYOS_KUSER_TSC_TO_100NS);
    if (!mul) return 0;
    return (uint64_t)(((unsigned __int128)(myos_arch_cycles() - *(volatile uint64_t *)(page + MYOS_KUSER_BOOT_TSC)) * mul) >> 64);
}
uint64_t ntdll_monotonic_us(void)
{
    volatile uint8_t *page = (volatile uint8_t *)(uintptr_t)MYOS_KUSER_SHARED_DATA_BASE;
    uint64_t per_us, exact = myos_monotonic_100ns();
    if (exact) return exact / 10;
    per_us = *(volatile uint64_t *)(page + MYOS_KUSER_TSC_PER_US);
    if (per_us) {
        uint64_t boot = *(volatile uint64_t *)(page + MYOS_KUSER_BOOT_TSC);
        return (myos_arch_cycles() - boot) / per_us;
    }
    return myos_timer_get_monotonic_us();
}

/* Computing time (units of 100 ns) in cycles of the processor's counter: what QueryThreadCycleTime /
 * QueryProcessCycleTime report; Chromium turns them back into time with the counter's frequency. */
uint64_t ntdll_myos_time_to_cycles(uint64_t t)
{
#if defined(__aarch64__)
    uint64_t hz;
    __asm__("mrs %0, cntfrq_el0" : "=r"(hz));
    return t / 10000000ULL * hz + t % 10000000ULL * hz / 10000000ULL;
#else
    uint64_t per_us = *(volatile uint64_t *)(uintptr_t)(MYOS_KUSER_SHARED_DATA_BASE + MYOS_KUSER_TSC_PER_US);
    return t / 10 * (per_us ? per_us : 2000) + t % 10 * (per_us ? per_us : 2000) / 10;
#endif
}

static uint64_t myos_read_kuser_time_100ns(uint32_t offset)
{
    volatile uint8_t *page = (volatile uint8_t *)(uintptr_t)MYOS_KUSER_SHARED_DATA_BASE;
    int32_t high1;
    int32_t high2;
    uint32_t low;

    do {
        high1 = *(volatile int32_t *)(page + offset + 4);
        low = *(volatile uint32_t *)(page + offset);
        high2 = *(volatile int32_t *)(page + offset + 8);
    } while (high1 != high2);

    return ((uint64_t)(uint32_t)high1 << 32) | low;
}

static void myos_copy_ascii_wstr(WCHAR *dst, size_t dst_chars, const char *src)
{
    size_t i = 0;

    if (!dst || !dst_chars) return;
    while (src && src[i] && i + 1 < dst_chars) {
        dst[i] = (WCHAR)(unsigned char)src[i];
        i++;
    }
    dst[i] = 0;
}

/* Time zone from the kernel (C:\MYOS\TIME.CFG via myos_time_info): Bias = -standard offset, the changes of the clock and Windows' names from the common list of
 * zones (lib/timezones.h), so Wine's RtlLocalTime* apply summer time.  Without the syscall (old kernel) everything stays UTC. */
static void myos_tz_change(const tz_change_t *c, MYOS_RTL_SYSTEM_TIME *t)
{
    t->wMonth = c->month; t->wDayOfWeek = c->wday; t->wDay = c->week; t->wHour = c->hour;
    if (c->hour == 24) { t->wHour = 23; t->wMinute = t->wSecond = 59; t->wMilliseconds = 999; }
}
static int myos_tz_fill(LONG *bias, WCHAR *std_name, MYOS_RTL_SYSTEM_TIME *st, LONG *std_bias,
                        WCHAR *dl_name, MYOS_RTL_SYSTEM_TIME *dl, LONG *dl_bias, char *zone_out)
{
    myos_time_info_t ti;
    memset(&ti, 0, sizeof(ti));
    if (myos_time_info(&ti) != 0 || !ti.zone[0]) {
        *bias = 0; *std_bias = 0; *dl_bias = 0;
        memset(st, 0, sizeof(*st)); memset(dl, 0, sizeof(*dl));
        myos_copy_ascii_wstr(std_name, 32, "UTC");
        myos_copy_ascii_wstr(dl_name, 32, "UTC");
        if (zone_out) { zone_out[0] = 'U'; zone_out[1] = 'T'; zone_out[2] = 'C'; zone_out[3] = 0; }
        return 0;
    }
    *bias = -ti.std_offset_min;
    *std_bias = 0;
    *dl_bias = ti.has_dst ? -60 : 0;
    memset(dl, 0, sizeof(*dl)); memset(st, 0, sizeof(*st));
    {
        const int zi = tz_find(ti.zone);
        const char *key = zi >= 0 ? tz_zones[zi].win : ti.zone, *dlt = zi >= 0 ? tz_zones[zi].dlt : ti.zone;
        const char *std = zi >= 0 && !tz_zones[zi].std && !tz_zones[zi].rule && key[0] == 'U' ? dlt : key;          /* "UTC" is called by its long name */
        tz_rule_t r;

        if (zi >= 0 && tz_changes(&tz_zones[zi], &r)) { myos_tz_change(&r.on, dl); myos_tz_change(&r.off, st); }
        myos_copy_ascii_wstr(std_name, 32, std);
        myos_copy_ascii_wstr(dl_name, 32, dlt);
        if (zone_out) { size_t i = 0; while (key[i] && i < 63) { zone_out[i] = key[i]; i++; } zone_out[i] = 0; }
    }
    return ti.has_dst;
}

static void myos_fill_utc_time_zone(MYOS_RTL_TIME_ZONE_INFORMATION *tz)
{
    memset(tz, 0, sizeof(*tz));
    myos_tz_fill(&tz->Bias, tz->StandardName, &tz->StandardDate, &tz->StandardBias,
                 tz->DaylightName, &tz->DaylightDate, &tz->DaylightBias, 0);
}

static void myos_fill_utc_dynamic_time_zone(MYOS_RTL_DYNAMIC_TIME_ZONE_INFORMATION *tz)
{
    char zone[64];
    memset(tz, 0, sizeof(*tz));
    int has_dst = myos_tz_fill(&tz->Bias, tz->StandardName, &tz->StandardDate, &tz->StandardBias,
                               tz->DaylightName, &tz->DaylightDate, &tz->DaylightBias, zone);
    myos_copy_ascii_wstr(tz->TimeZoneKeyName, 128, zone);
    tz->DynamicDaylightTimeDisabled = has_dst ? 0 : 1;
}

/* Assert handler for Wine code compiled with our assert.h override */
void __cdecl myos_assert_fail(const char *expr, const char *file, int line)
{
    (void)line;
    myos_print("[ntdll] ASSERT FAIL: ");
    myos_print(expr);
    myos_print(" in ");
    myos_print(file);
    myos_print("\n");
}

/* --------------------------------------------------------------------------
 * System information structures
 * -------------------------------------------------------------------------- */
typedef struct _SYSTEM_BASIC_INFORMATION {
    ULONG Reserved;
    ULONG TimerResolution;
    ULONG PageSize;
    ULONG NumberOfPhysicalPages;
    ULONG LowestPhysicalPageNumber;
    ULONG HighestPhysicalPageNumber;
    ULONG AllocationGranularity;
    uintptr_t MinimumUserModeAddress;
    uintptr_t MaximumUserModeAddress;
    uintptr_t ActiveProcessorsAffinityMask;
    UCHAR NumberOfProcessors;
} SYSTEM_BASIC_INFORMATION;

typedef struct _SYSTEM_TIMEOFDAY_INFORMATION {
    LARGE_INTEGER BootTime;
    LARGE_INTEGER CurrentTime;
    LARGE_INTEGER TimeZoneBias;
    ULONG TimeZoneId;
    ULONG Reserved;
    ULONGLONG BootTimeBias;
    ULONGLONG SleepTimeBias;
} SYSTEM_TIMEOFDAY_INFORMATION;

/* Head of SYSTEM_PERFORMANCE_INFORMATION (the rest stays zero) */
typedef struct _SYSTEM_PERFORMANCE_INFORMATION_HEAD_NPF {
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
    ULONG ReadOperationCount;
    ULONG WriteOperationCount;
    ULONG OtherOperationCount;
    ULONG AvailablePages;
    ULONG TotalCommittedPages;
    ULONG TotalCommitLimit;
    ULONG PeakCommitment;
} SYSTEM_PERFORMANCE_INFORMATION_HEAD_NPF;

typedef struct _SYSTEM_CPU_INFORMATION_NPF {
    USHORT ProcessorArchitecture;
    USHORT ProcessorLevel;
    USHORT ProcessorRevision;
    USHORT MaximumProcessors;
    ULONG  ProcessorFeatureBits;
} SYSTEM_CPU_INFORMATION_NPF;

typedef struct _SYSTEM_LOGICAL_PROCESSOR_INFORMATION_NPF {
    ULONG_PTR ProcessorMask;
    ULONG Relationship;
    union {
        struct { UCHAR Flags; } ProcessorCore;
        struct { ULONG NodeNumber; } NumaNode;
        struct { UCHAR Level; UCHAR Associativity; USHORT LineSize; ULONG Size; ULONG Type; } Cache;  /* CACHE_DESCRIPTOR */
        ULONGLONG Reserved[2];
    } u;
} SYSTEM_LOGICAL_PROCESSOR_INFORMATION_NPF;

/* the smallest data cache line: CTR_EL0.DminLine on ARM64 (the MyOS kernel lets EL0 read it,
 * SCTLR_EL1.UCT), 64 bytes elsewhere */
static USHORT myos_l1_line_size(void)
{
#if defined(__aarch64__) && !defined(__arm64ec__)
    unsigned long long ctr;
    unsigned dmin;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    dmin = (unsigned)((ctr >> 16) & 0xF);              /* log2 of the line in 4-byte words */
    if (dmin >= 2 && dmin <= 9) return (USHORT)(4u << dmin);
#endif
    return 64;
}

typedef struct _CLIENT_ID_NPF { HANDLE UniqueProcess; HANDLE UniqueThread; } CLIENT_ID_NPF;

typedef struct _SYSTEM_THREAD_INFORMATION_NPF {
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER CreateTime;
    ULONG         dwTickCount;
    void         *StartAddress;
    CLIENT_ID_NPF ClientId;
    ULONG         dwCurrentPriority;
    ULONG         dwBasePriority;
    ULONG         dwContextSwitches;
    ULONG         dwThreadState;
    ULONG         dwWaitReason;
    ULONG         dwUnknown;
} SYSTEM_THREAD_INFORMATION_NPF;

typedef struct _SYSTEM_PROCESS_INFORMATION_NPF {
    ULONG NextEntryOffset;
    ULONG dwThreadCount;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG HardFaultCount;
    ULONG NumberOfThreadsHighWatermark;
    ULONGLONG CycleTime;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UNICODE_STRING ProcessName;
    ULONG dwBasePriority;
    HANDLE UniqueProcessId;
    HANDLE ParentProcessId;
    ULONG HandleCount;
    ULONG SessionId;
    ULONG_PTR UniqueProcessKey;
    SIZE_T vmCounters[12];      /* VM_COUNTERS_EX: 11 SIZE_T + ULONG (padded) */
    ULONGLONG ioCounters[6];    /* IO_COUNTERS */
    SYSTEM_THREAD_INFORMATION_NPF ti[1];
} SYSTEM_PROCESS_INFORMATION_NPF;

static inline void myos_cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    uint32_t ra = 0, rb = 0, rc = 0, rd = 0;
#if defined(__x86_64__)
    __asm__ volatile("cpuid" : "=a"(ra), "=b"(rb), "=c"(rc), "=d"(rd) : "a"(leaf), "c"(sub));
#else
    (void)leaf; (void)sub;   /* no CPUID on ARM64: report no feature bits */
#endif
    if (a) *a = ra;
    if (b) *b = rb;
    if (c) *c = rc;
    if (d) *d = rd;
}

ULONG ntdll_myos_cpu_count(void);

static void myos_fill_cpu_information(SYSTEM_CPU_INFORMATION_NPF *cpu)
{
    uint32_t a = 0, c = 0, d = 0, family, model, stepping;
    ULONG features = 0x0400 /* CPU_FEATURE_X86 */;

    memset(cpu, 0, sizeof(*cpu));
    cpu->ProcessorArchitecture = 9; /* PROCESSOR_ARCHITECTURE_AMD64 */
    /* kernelbase's GetSystemInfo takes dwNumberOfProcessors from here, not from
     * SystemBasicInformation: with 1 here .NET still ran its single-processor allocation
     * path on the 8-CPU Surface although every other source said 8 */
    cpu->MaximumProcessors = (USHORT)ntdll_myos_cpu_count();
    myos_cpuid(1, 0, &a, NULL, &c, &d);
    family = (a >> 8) & 0xf;
    model = (a >> 4) & 0xf;
    stepping = a & 0xf;
    if (family == 0xf) family += (a >> 20) & 0xff;
    if (family == 0x6 || family >= 0xf) model |= ((a >> 16) & 0xf) << 4;
    cpu->ProcessorLevel = (USHORT)family;
    cpu->ProcessorRevision = (USHORT)((model << 8) | stepping);
    /* Wine CPU_FEATURE_* bits (ntdll/unix/system.c) */
    if (d & (1u << 4))  features |= 0x0002; /* TSC */
    if (d & (1u << 8))  features |= 0x0100; /* CX8 */
    if (d & (1u << 15)) features |= 0x0008; /* CMOV */
    if (d & (1u << 23)) features |= 0x0200; /* MMX */
    if (d & (1u << 24)) features |= 0x1000; /* FXSR */
    if (d & (1u << 11)) features |= 0x2000; /* SEP */
    if (d & (1u << 25)) features |= 0x4000; /* SSE */
    if (d & (1u << 26)) features |= 0x10000; /* SSE2 */
    if (d & (1u << 6))  features |= 0x2000000; /* PAE */
    if (d & (1u << 13)) features |= 0x0014; /* PGE */
    if (d & (1u << 3))  features |= 0x0024; /* PSE */
    if (d & (1u << 12)) features |= 0x0080; /* MTRR */
    if (d & (1u << 16)) features |= 0x0800; /* PAT */
    if (c & (1u << 0))  features |= 0x80000; /* SSE3 */
    if (c & (1u << 13)) features |= 0x100000; /* CX128 */
    if (c & (1u << 26)) features |= 0x800000; /* XSAVE */
    cpu->ProcessorFeatureBits = features;
}

static void myos_cpu_brand_string(char brand[49])
{
    uint32_t max_ext = 0;
    memset(brand, 0, 49);
    myos_cpuid(0x80000000u, 0, &max_ext, NULL, NULL, NULL);
    if (max_ext >= 0x80000004u) {
        uint32_t *out = (uint32_t *)brand;
        for (uint32_t i = 0; i < 3; i++)
            myos_cpuid(0x80000002u + i, 0, &out[i * 4], &out[i * 4 + 1], &out[i * 4 + 2], &out[i * 4 + 3]);
        brand[48] = 0;
    } else {
        strcpy(brand, "MyOS x86-64 CPU");
    }
}

static const char *myos_process_name_from_path(const char *name)
{
    const char *base = name;
    for (const char *p = name; *p; p++)
        if (*p == '\\' || *p == '/') base = p + 1;
    return base;
}

/* SystemProcessInformation: enumerate MyOS tasks, group threads (tasks whose
 * owner_pid differs from their pid) under their owning process, and emit
 * SYSTEM_PROCESS_INFORMATION entries with one SYSTEM_THREAD_INFORMATION per
 * thread plus the process name as an appended UNICODE_STRING. */
static NTSTATUS myos_query_system_process_information(PVOID buffer, ULONG length, PULONG ret_len)
{
    int cap = 1024;                 /* tasks = threads and processes; a machine in full use has more than 1024 */
    myos_task_info_t *tasks;
    uint32_t *owner;
    int count;
    ULONG needed = 0;
    ULONG pos = 0;
    ULONG last_entry = (ULONG)-1;
    NTSTATUS status = STATUS_SUCCESS;

    for (;;) {
        tasks = (myos_task_info_t *)myos_alloc((uint32_t)((sizeof(*tasks) + sizeof(uint32_t)) * (unsigned)cap));
        if (!tasks) return STATUS_NO_MEMORY;
        owner = (uint32_t *)(tasks + cap);
        count = myos_task_enum(tasks, cap);
        if (count < cap || cap >= 65536) break;
        myos_free(tasks);
        cap *= 2;
    }
    if (count < 0) count = 0;

    for (int i = 0; i < count; i++) {
        myos_task_identity_t id;
        owner[i] = tasks[i].pid;
        if (myos_task_query_identity(tasks[i].pid, &id) == 0 && id.owner_pid)
            owner[i] = id.owner_pid;
    }

    for (int i = 0; i < count; i++) {
        ULONG threads = 0, name_bytes, entry;
        SYSTEM_PROCESS_INFORMATION_NPF *spi;
        const char *name;
        myos_task_identity_t id;

        if (owner[i] != tasks[i].pid) continue;   /* thread, not a process leader */
        for (int j = 0; j < count; j++) if (owner[j] == tasks[i].pid) threads++;
        if (!threads) threads = 1;

        char full_exe[260];
        if (myos_task_exe_path(tasks[i].pid, full_exe, sizeof(full_exe)) == 0 && full_exe[0])
            name = myos_process_name_from_path(full_exe);
        else
            name = myos_process_name_from_path(tasks[i].name);
        name_bytes = (ULONG)strlen(name) * sizeof(WCHAR);
        entry = (ULONG)offsetof(SYSTEM_PROCESS_INFORMATION_NPF, ti) +
                threads * (ULONG)sizeof(SYSTEM_THREAD_INFORMATION_NPF) +
                name_bytes + sizeof(WCHAR);
        entry = (entry + 7) & ~7u;
        needed += entry;
        if (!buffer || pos + entry > length) { status = STATUS_INFO_LENGTH_MISMATCH; continue; }

        spi = (SYSTEM_PROCESS_INFORMATION_NPF *)((char *)buffer + pos);
        memset(spi, 0, entry);
        if (last_entry != (ULONG)-1)
            ((SYSTEM_PROCESS_INFORMATION_NPF *)((char *)buffer + last_entry))->NextEntryOffset = pos - last_entry;
        spi->NextEntryOffset = 0;
        spi->dwThreadCount = threads;
        spi->dwBasePriority = tasks[i].priority ? tasks[i].priority : 8;
        spi->UniqueProcessId = (HANDLE)(uintptr_t)tasks[i].pid;
        if (myos_task_query_identity(tasks[i].pid, &id) == 0)
            spi->ParentProcessId = (HANDLE)(uintptr_t)id.parent_pid;
        spi->HandleCount = 1;
        { int session = myos_session_ctl(0, tasks[i].pid, 0); spi->SessionId = session > 0 ? (ULONG)session : 0; }
        {   /* creation times like GetProcessTimes / GetThreadTimes (absolute FILETIME, the kernel's) */
            uint64_t tm[4];
            if (myos_task_times(tasks[i].pid, 1, tm) == 0) {
                spi->CreationTime.QuadPart = (LONGLONG)tm[0];
                spi->KernelTime.QuadPart = (LONGLONG)tm[2];
                spi->UserTime.QuadPart = (LONGLONG)tm[3];
                spi->CycleTime = ntdll_myos_time_to_cycles(tm[2] + tm[3]);
            }
        }
        {
            ULONG t = 0;
            for (int j = 0; j < count && t < threads; j++) {
                uint64_t tm[4];
                if (owner[j] != tasks[i].pid) continue;
                if (myos_task_times(tasks[j].pid, 0, tm) == 0) {
                    spi->ti[t].CreateTime.QuadPart = (LONGLONG)tm[0];
                    spi->ti[t].KernelTime.QuadPart = (LONGLONG)tm[2];
                    spi->ti[t].UserTime.QuadPart = (LONGLONG)tm[3];
                }
                spi->ti[t].ClientId.UniqueProcess = (HANDLE)(uintptr_t)tasks[i].pid;
                spi->ti[t].ClientId.UniqueThread = (HANDLE)(uintptr_t)tasks[j].pid;
                spi->ti[t].dwCurrentPriority = tasks[j].priority ? tasks[j].priority : 8;
                spi->ti[t].dwBasePriority = spi->ti[t].dwCurrentPriority;
                spi->ti[t].dwThreadState = (tasks[j].state == 1) ? 2 /* Running */ : 5 /* Waiting */;
                t++;
            }
            if (!t) {
                spi->ti[0].ClientId.UniqueProcess = (HANDLE)(uintptr_t)tasks[i].pid;
                spi->ti[0].ClientId.UniqueThread = (HANDLE)(uintptr_t)tasks[i].pid;
            }
        }
        {
            WCHAR *wname = (WCHAR *)((char *)spi + offsetof(SYSTEM_PROCESS_INFORMATION_NPF, ti) +
                                     threads * sizeof(SYSTEM_THREAD_INFORMATION_NPF));
            for (ULONG k = 0; k < name_bytes / sizeof(WCHAR); k++) wname[k] = (WCHAR)(unsigned char)name[k];
            wname[name_bytes / sizeof(WCHAR)] = 0;
            spi->ProcessName.Buffer = wname;
            spi->ProcessName.Length = (USHORT)name_bytes;
            spi->ProcessName.MaximumLength = (USHORT)(name_bytes + sizeof(WCHAR));
        }
        last_entry = pos;
        pos += entry;
    }

    myos_free(tasks);
    if (ret_len) *ret_len = needed;
    return status;
}

typedef struct _SYSTEM_TIME_ADJUSTMENT_INFORMATION_NPF {
    ULONG TimeAdjustment;
    ULONG TimeIncrement;
    UCHAR Enable;
} SYSTEM_TIME_ADJUSTMENT_INFORMATION_NPF;

#define ObjectHandleFlagInformationClass 4
#define ObjectBasicInformationClass      0
#define ObjectNameInformationClass       1
#define ObjectTypeInformationClass       2
#define K32_HANDLE_OFFSET                0x100

typedef struct _OBJECT_HANDLE_FLAG_INFORMATION_NPF {
    UCHAR Inherit;
    UCHAR ProtectFromClose;
} OBJECT_HANDLE_FLAG_INFORMATION_NPF;

NTSTATUS __stdcall NtQueryObject(HANDLE Handle, ULONG ObjectInformationClass, PVOID ObjectInformation, ULONG ObjectInformationLength, PULONG ReturnLength);

/* HANDLE_FLAG_PROTECT_FROM_CLOSE: NtClose refuses such a handle until the flag is taken away again (probe build/apptest/apps/protclose.c).  win32u
 * keeps the event of each thread's message queue that way: it stands in the program's own handle table, and a program that closes a number twice
 * must not hit it.  A bit for each handle of the kernel's table, a list for the others (files, sections ...). */
#define PROTECT_KERNEL_HANDLES 0x4000
static volatile LONG protect_bits[PROTECT_KERNEL_HANDLES / 32];
static HANDLE volatile protect_list[256];
static volatile LONG protect_list_used;

int ntdll_handle_is_protected(HANDLE handle)
{
    uintptr_t v = (uintptr_t)myos_nth_canon(handle);
    LONG i;

    if (v < PROTECT_KERNEL_HANDLES * 4) return (int)((ULONG)protect_bits[v >> 7] >> (v >> 2 & 31)) & 1;
    for (i = protect_list_used - 1; i >= 0; i--) if ((uintptr_t)protect_list[i] == v) return 1;
    return 0;
}

int ntdll_handle_protect(HANDLE handle, int on)          /* 0 = the list is full */
{
    uintptr_t v = (uintptr_t)myos_nth_canon(handle);
    LONG i, n;

    if (v < PROTECT_KERNEL_HANDLES * 4) {
        LONG bit = (LONG)(1u << (v >> 2 & 31));
        if (on) __sync_fetch_and_or(&protect_bits[v >> 7], bit);
        else __sync_fetch_and_and(&protect_bits[v >> 7], ~bit);
        return 1;
    }
    if (ntdll_handle_is_protected(handle) == !!on) return 1;
    for (i = 0; i < 256; i++) {
        if (!__sync_bool_compare_and_swap(&protect_list[i], on ? NULL : (HANDLE)v, on ? (HANDLE)v : NULL)) continue;
        if (on) while ((n = protect_list_used) <= i) __sync_bool_compare_and_swap(&protect_list_used, n, i + 1);
        return 1;
    }
    return !on;
}

typedef struct _OBJECT_BASIC_INFORMATION_NPF {
    ULONG Attributes;
    ACCESS_MASK GrantedAccess;
    ULONG HandleCount;
    ULONG PointerCount;
    ULONG PagedPoolUsage;
    ULONG NonPagedPoolUsage;
    ULONG Reserved[3];
    ULONG NameInformationLength;
    ULONG TypeInformationLength;
    ULONG SecurityDescriptorLength;
    LARGE_INTEGER CreateTime;
} OBJECT_BASIC_INFORMATION_NPF;

typedef struct _OBJECT_NAME_INFORMATION_NPF {
    UNICODE_STRING Name;
} OBJECT_NAME_INFORMATION_NPF;

typedef struct _GENERIC_MAPPING_NPF {
    ACCESS_MASK GenericRead;
    ACCESS_MASK GenericWrite;
    ACCESS_MASK GenericExecute;
    ACCESS_MASK GenericAll;
} GENERIC_MAPPING_NPF;

typedef struct _OBJECT_TYPE_INFORMATION_NPF {
    UNICODE_STRING TypeName;
    ULONG TotalNumberOfObjects;
    ULONG TotalNumberOfHandles;
    ULONG TotalPagedPoolUsage;
    ULONG TotalNonPagedPoolUsage;
    ULONG TotalNamePoolUsage;
    ULONG TotalHandleTableUsage;
    ULONG HighWaterNumberOfObjects;
    ULONG HighWaterNumberOfHandles;
    ULONG HighWaterPagedPoolUsage;
    ULONG HighWaterNonPagedPoolUsage;
    ULONG HighWaterNamePoolUsage;
    ULONG HighWaterHandleTableUsage;
    ULONG InvalidAttributes;
    GENERIC_MAPPING_NPF GenericMapping;
    ULONG ValidAccessMask;
    UCHAR SecurityRequired;
    UCHAR MaintainHandleCount;
    UCHAR TypeIndex;
    char  ReservedByte;
    ULONG PoolType;
    ULONG DefaultPagedPoolCharge;
    ULONG DefaultNonPagedPoolCharge;
} OBJECT_TYPE_INFORMATION_NPF;

extern int ntdll_get_dir_handle_path(HANDLE handle, char *out, size_t out_len);
extern int ntdll_get_file_handle_path(HANDLE handle, char *out, size_t out_len);
extern int ntdll_get_fd_from_handle(HANDLE handle);
extern HANDLE ntdll_wrap_fd_handle(int fd);
extern int ntdll_win32srv_handle_get_inherit(HANDLE handle, int *inherit_out);
extern int ntdll_win32srv_handle_set_inherit(HANDLE handle, int inherit);
extern NTSTATUS ntdll_win32srv_duplicate_handle(HANDLE handle, HANDLE *out_handle);
extern int ntdll_sync_duplicate_named_handle(HANDLE source, HANDLE target);
extern int ntdll_sync_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars);
extern NTSTATUS ntdll_sync_make_temporary(HANDLE handle);
extern int ntdll_keyed_event_handle_in_range(HANDLE handle);
extern int ntdll_keyed_event_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars);
extern NTSTATUS ntdll_keyed_event_make_temporary(HANDLE handle);
extern int ntdll_iocp_handle_in_range(HANDLE handle);
extern int ntdll_iocp_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars);
extern NTSTATUS ntdll_iocp_make_temporary(HANDLE handle);
extern int ntdll_lpc_handle_in_range(HANDLE handle);
extern int ntdll_lpc_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars);
extern int ntdll_lpc_get_handle_inherit(HANDLE handle, int *inherit_out);
extern NTSTATUS ntdll_lpc_set_handle_inherit(HANDLE handle, int inherit);
extern NTSTATUS ntdll_lpc_duplicate_handle(HANDLE handle, HANDLE *out_handle);
extern int ntdll_wait_packet_handle_in_range(HANDLE handle);
extern int ntdll_wait_packet_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars);
extern int ntdll_wait_packet_get_handle_inherit(HANDLE handle, int *inherit_out);
extern NTSTATUS ntdll_wait_packet_set_handle_inherit(HANDLE handle, int inherit);
extern NTSTATUS ntdll_wait_packet_duplicate_handle(HANDLE handle, HANDLE *out_handle);
extern NTSTATUS ntdll_wait_packet_make_temporary(HANDLE handle);
extern int ntdll_timer_is_handle(HANDLE handle);
extern int ntdll_timer_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars);
extern ULONG ntdll_timer_get_handle_count(HANDLE handle);
extern NTSTATUS ntdll_timer_duplicate_handle(HANDLE handle, HANDLE *out_handle);
extern NTSTATUS ntdll_timer_make_temporary(HANDLE handle);
extern void ntdll_myos_copy_handle_security(HANDLE source, HANDLE dest);

static ULONG g_system_flags_information;
static SYSTEM_TIME_ADJUSTMENT_INFORMATION_NPF g_system_time_adjustment = { 156250, 156250, 1 };

static int is_srv_object_handle(HANDLE handle)
{
    return wsr_is_client_handle(handle);
}

static HANDLE normalize_object_handle(HANDLE handle)
{
    intptr_t value = (intptr_t)handle;
    int raw, decoded;

    if (value <= 0) return handle;
    if (is_srv_object_handle(handle)) return handle;

    /* No "+0x100" decoding any more: it mapped a number that is no kernel handle (a closed one
     * too) to the live handle number - 0x100 - an early MyOS kernel32 biased its handles, nothing
     * does now, and a closed number duplicated / described / re-flagged an unrelated handle. */
    (void)raw; (void)decoded;
    return handle;
}

/* A thread handle and a process handle are both kernel task handles; the main thread's id is the
 * process id, so the kernel object does not tell them apart.  The handles NtOpenThread and
 * NtCreateThreadEx hand out (and their copies) are noted here: NtQueryObject answers "Thread" for
 * them (Wine's ntoskrnl.exe finds its thread objects by that type name). */
static unsigned char thread_handle_bits[0x4000 / 8];

void ntdll_handle_note_thread(HANDLE handle, int on)
{
    intptr_t v = (intptr_t)handle;
    unsigned i;
    if (v <= 0 || v >= 0x10000) return;
    i = (unsigned)v >> 2;
    if (on) __sync_fetch_and_or(&thread_handle_bits[i >> 3], (unsigned char)(1u << (i & 7)));
    else if (thread_handle_bits[i >> 3] & (1u << (i & 7)))
        __sync_fetch_and_and(&thread_handle_bits[i >> 3], (unsigned char)~(1u << (i & 7)));
}

int ntdll_handle_is_thread(HANDLE handle)
{
    intptr_t v = (intptr_t)handle;
    unsigned i;
    if (v <= 0 || v >= 0x10000) return 0;
    i = (unsigned)v >> 2;
    return (thread_handle_bits[i >> 3] >> (i & 7)) & 1;
}

static const WCHAR *object_type_name_for_handle(HANDLE handle)
{
    intptr_t value = (intptr_t)handle;
    int type = 0;
    char path[260];

    if (value == -1) return L"Process";
    if (value == -2) return L"Thread";
    if (ntdll_job_is_handle(handle)) return L"Job";
    if (ntdll_debug_is_handle(handle)) return L"DebugObject";
    if (ntdll_transaction_is_handle(handle)) return ntdll_transaction_get_type_name(handle);
    if (ntdll_timer_is_handle(handle)) return L"Timer";
    if (ntdll_keyed_event_handle_in_range(handle)) return L"KeyedEvent";
    if (ntdll_iocp_handle_in_range(handle)) return L"IoCompletion";
    if (ntdll_lpc_handle_in_range(handle)) return L"Port";
    { extern int ntdll_alpc_is_port(HANDLE); if (ntdll_alpc_is_port(handle)) return L"ALPC Port"; }
    if (ntdll_wait_packet_handle_in_range(handle)) return L"WaitCompletionPacket";
    if (is_srv_object_handle(handle)) return L"Event";
    /* Sections, console pseudo handles and sockets have no kernel handle
     * type; Chromium's IPC refuses to transfer handles whose type it does
     * not recognise ("Cannot transfer disallowed handle type: Unknown"),
     * which broke Firefox's tab creation. */
    {
        extern int console_is_handle(HANDLE h);
        extern int ntdll_afd_is_handle(HANDLE h);
        extern int ntdll_section_handle_is_valid(HANDLE h);
        extern const WCHAR *ntdll_section_type_name(HANDLE h);
        extern int ntdll_registry_handle_in_range(HANDLE h);
        if (ntdll_section_handle_is_valid(handle)) return ntdll_section_type_name(handle);
        if (ntdll_registry_handle_in_range(handle)) return L"Key";
        if (console_is_handle(handle)) return L"File";
        if (ntdll_afd_is_handle(handle)) return L"File";
    }
    if (ntdll_get_dir_handle_path(handle, path, sizeof(path)) == 0) return L"File";
    if (ntdll_get_file_handle_path(handle, path, sizeof(path)) == 0) return L"File";
    /* NT file handles (0x4000..0xEFFF) wrap a kernel fd; pipes, devices and
     * mailslots have no tracked path but are still "File" objects.  Chromium
     * IPC refused to pass such a pipe handle to the content process
     * ("Cannot transfer disallowed handle type: Unknown") and the child then
     * exited with a channel error and was relaunched. */
    if (value >= 0x10000 && value < 0x10000 + (0xB000 << 2)) {   /* NT file handles (A4 step 2) */
        extern int ntdll_get_fd_from_handle(HANDLE handle);
        int fd = ntdll_get_fd_from_handle(handle);
        if (fd >= 0) return L"File";
    }

    if (value > 0) type = myos_handle_get_type((int)value);
    switch (type) {
    case MYOS_HANDLE_TYPE_EVENT: return L"Event";
    case MYOS_HANDLE_TYPE_PIPE:
    case MYOS_HANDLE_TYPE_NPIPE:
    case MYOS_HANDLE_TYPE_FILE: return L"File";
    case MYOS_HANDLE_TYPE_MUTEX: return L"Mutant";
    case MYOS_HANDLE_TYPE_SEM: return L"Semaphore";
    case MYOS_HANDLE_TYPE_TASK: {
        myos_task_identity_t ident;
        int id = myos_handle_get_id((int)value);
        if (ntdll_handle_is_thread(handle)) return L"Thread";
        if (id > 0 && myos_task_query_identity((uint32_t)id, &ident) == 0 && (ident.flags & MYOS_TASK_IDENTITY_FLAG_THREAD))
            return L"Thread";
        return L"Process";
    }
    case MYOS_HANDLE_TYPE_IOCP: return L"IoCompletion";
    case MYOS_HANDLE_TYPE_MSGQ: return L"Port";
    case MYOS_HANDLE_TYPE_TOKEN: return L"Token";
    default:
        {
            /* Chromium IPC refuses to transfer handles of unknown type and the
             * content process then dies with "channel error"; log what we
             * failed to classify so the type can be added above. */
            static int unknown_logged;
            if (unknown_logged < 20) {
                char line[120];
                unknown_logged++;
                _snprintf(line, sizeof(line), "[OBJTYPE] unknown handle %p kernel-type=%d pid=%d\n",
                          handle, type, (int)myos_get_pid());
                line[sizeof(line) - 1] = 0;
                myos_print(line);
            }
        }
        return L"Unknown";
    }
}

static ULONG object_name_needed(const WCHAR *name)
{
    ULONG chars = (ULONG)ntdll_wcslen(name);
    return sizeof(OBJECT_NAME_INFORMATION_NPF) + (chars + 1) * sizeof(WCHAR);
}

static NTSTATUS object_query_name(HANDLE handle, PVOID info, ULONG len, PULONG retlen)
{
    char path[520];
    WCHAR nt_name[532];
    WCHAR *dst;
    ULONG needed;
    int matched = 0;

    nt_name[0] = 0;
    if (ntdll_job_is_handle(handle)) {
        if (ntdll_job_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_debug_is_handle(handle)) {
        if (ntdll_debug_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_transaction_is_handle(handle)) {
        if (ntdll_transaction_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_timer_is_handle(handle)) {
        if (ntdll_timer_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_sync_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) == 0) {
        matched = 1;
    }
    if (!matched && ntdll_keyed_event_handle_in_range(handle)) {
        if (ntdll_keyed_event_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_iocp_handle_in_range(handle)) {
        if (ntdll_iocp_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_lpc_handle_in_range(handle)) {
        if (ntdll_lpc_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (!matched && ntdll_wait_packet_handle_in_range(handle)) {
        if (ntdll_wait_packet_get_nt_name(handle, nt_name, sizeof(nt_name) / sizeof(nt_name[0])) < 0) {
            if (retlen) *retlen = 0;
            return STATUS_INVALID_HANDLE;
        }
        matched = 1;
    }
    if (is_srv_object_handle(handle) && ntdll_win32srv_handle_get_inherit(handle, NULL) < 0) {
        if (retlen) *retlen = 0;
        return STATUS_INVALID_HANDLE;
    }
    if (!matched) {   /* a redirected std pipe: the name an NPFS pipe has (Cygwin's handle_to_fn) */
        extern int console_std_pipe_name(HANDLE h, WCHAR *out, int cap);
        if (console_std_pipe_name(handle, nt_name, (int)(sizeof(nt_name) / sizeof(nt_name[0]))) > 0) matched = 1;
    }
    if (!matched &&
        (ntdll_get_dir_handle_path(handle, path, sizeof(path)) == 0 ||
         ntdll_get_file_handle_path(handle, path, sizeof(path)) == 0)) {
        nt_name[0] = '\\';
        nt_name[1] = '?';
        nt_name[2] = '?';
        nt_name[3] = '\\';
        char_to_wchar(nt_name + 4, path, (int)(sizeof(nt_name) / sizeof(nt_name[0])) - 4);
    }

    needed = object_name_needed(nt_name);
    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_INFO_LENGTH_MISMATCH;
    if (!info) return STATUS_INVALID_PARAMETER;

    dst = (WCHAR *)((char *)info + sizeof(OBJECT_NAME_INFORMATION_NPF));
    ntdll_wcscpy(dst, nt_name);
    ((OBJECT_NAME_INFORMATION_NPF *)info)->Name.Buffer = dst;
    ((OBJECT_NAME_INFORMATION_NPF *)info)->Name.Length = (USHORT)(ntdll_wcslen(nt_name) * sizeof(WCHAR));
    ((OBJECT_NAME_INFORMATION_NPF *)info)->Name.MaximumLength =
        (USHORT)(((ULONG)ntdll_wcslen(nt_name) + 1) * sizeof(WCHAR));
    return STATUS_SUCCESS;
}

static NTSTATUS object_query_type(HANDLE handle, PVOID info, ULONG len, PULONG retlen)
{
    if (ntdll_job_handle_in_range(handle) && !ntdll_job_is_handle(handle)) {
        if (retlen) *retlen = 0;
        return STATUS_INVALID_HANDLE;
    }
    if (ntdll_debug_handle_in_range(handle) && !ntdll_debug_is_handle(handle)) {
        if (retlen) *retlen = 0;
        return STATUS_INVALID_HANDLE;
    }
    if (ntdll_transaction_handle_in_range(handle) && !ntdll_transaction_is_handle(handle)) {
        if (retlen) *retlen = 0;
        return STATUS_INVALID_HANDLE;
    }
    if (ntdll_keyed_event_handle_in_range(handle) ||
        ntdll_lpc_handle_in_range(handle) ||
        ntdll_iocp_handle_in_range(handle) ||
        ntdll_wait_packet_handle_in_range(handle)) {
        /* Synthetic ntdll-side handles are self-validating. */
    }
    /* the pseudo handles of the current process (-1) and thread (-2) are no server handles */
    if ((intptr_t)handle != -1 && (intptr_t)handle != -2 &&
        is_srv_object_handle(handle) && ntdll_win32srv_handle_get_inherit(handle, NULL) < 0) {
        if (retlen) *retlen = 0;
        return STATUS_INVALID_HANDLE;
    }

    const WCHAR *type_name = object_type_name_for_handle(handle);
    ULONG name_chars = (ULONG)ntdll_wcslen(type_name);
    ULONG needed = sizeof(OBJECT_TYPE_INFORMATION_NPF) + (name_chars + 1) * sizeof(WCHAR);
    WCHAR *dst;
    OBJECT_TYPE_INFORMATION_NPF *type_info = (OBJECT_TYPE_INFORMATION_NPF *)info;

    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_INFO_LENGTH_MISMATCH;
    if (!info) return STATUS_INVALID_PARAMETER;

    memset(type_info, 0, sizeof(*type_info));
    dst = (WCHAR *)((char *)info + sizeof(*type_info));
    ntdll_wcscpy(dst, type_name);
    type_info->TypeName.Buffer = dst;
    type_info->TypeName.Length = (USHORT)(name_chars * sizeof(WCHAR));
    type_info->TypeName.MaximumLength = (USHORT)((name_chars + 1) * sizeof(WCHAR));
    type_info->TotalNumberOfObjects = 1;
    type_info->TotalNumberOfHandles = 1;
    type_info->MaintainHandleCount = 1;
    return STATUS_SUCCESS;
}

static int section_handle_index(HANDLE h);
static NTSTATUS object_query_basic(HANDLE handle, PVOID info, ULONG len, PULONG retlen)
{
    OBJECT_BASIC_INFORMATION_NPF *basic = (OBJECT_BASIC_INFORMATION_NPF *)info;
    ULONG inherit = 0;
    ULONG name_len = object_name_needed(L"");
    ULONG type_len = sizeof(OBJECT_TYPE_INFORMATION_NPF) +
                     ((ULONG)ntdll_wcslen(object_type_name_for_handle(handle)) + 1) * sizeof(WCHAR);
    ULONG handle_count = 1;
    int srv_inherit = 0;

    if (retlen) *retlen = sizeof(*basic);
    if (!info) return STATUS_INVALID_PARAMETER;
    if (len < sizeof(*basic)) return STATUS_INFO_LENGTH_MISMATCH;

    memset(basic, 0, sizeof(*basic));
    if (ntdll_job_is_handle(handle)) {
        if (ntdll_job_get_handle_inherit(handle, &srv_inherit) < 0)
            return STATUS_INVALID_HANDLE;
        inherit = srv_inherit ? OBJ_INHERIT : 0;
        handle_count = ntdll_job_get_handle_count(handle);
        if (!handle_count) handle_count = 1;
    } else if (ntdll_debug_is_handle(handle)) {
        if (ntdll_debug_get_handle_inherit(handle, &srv_inherit) < 0)
            return STATUS_INVALID_HANDLE;
        inherit = srv_inherit ? OBJ_INHERIT : 0;
        handle_count = ntdll_debug_get_handle_count(handle);
        if (!handle_count) handle_count = 1;
        basic->GrantedAccess = ntdll_debug_get_granted_access(handle);
    } else if (ntdll_transaction_is_handle(handle)) {
        if (ntdll_transaction_get_handle_inherit(handle, &srv_inherit) < 0)
            return STATUS_INVALID_HANDLE;
        inherit = srv_inherit ? OBJ_INHERIT : 0;
        handle_count = ntdll_transaction_get_handle_count(handle);
        if (!handle_count) handle_count = 1;
    } else if (ntdll_timer_is_handle(handle)) {
        handle_count = ntdll_timer_get_handle_count(handle);
        if (!handle_count) handle_count = 1;
    } else if (ntdll_wait_packet_handle_in_range(handle)) {
        if (ntdll_wait_packet_get_handle_inherit(handle, &srv_inherit) < 0)
            return STATUS_INVALID_HANDLE;
        inherit = srv_inherit ? OBJ_INHERIT : 0;
    } else if (ntdll_lpc_handle_in_range(handle)) {
        if (ntdll_lpc_get_handle_inherit(handle, &srv_inherit) < 0)
            return STATUS_INVALID_HANDLE;
        inherit = srv_inherit ? OBJ_INHERIT : 0;
    } else if (is_srv_object_handle(handle)) {
        if (ntdll_win32srv_handle_get_inherit(handle, &srv_inherit) < 0)
            return STATUS_INVALID_HANDLE;
        inherit = srv_inherit ? OBJ_INHERIT : 0;
    } else if ((intptr_t)handle > 0) {
        inherit = (myos_handle_get_inheritable((int)(intptr_t)handle) > 0) ? OBJ_INHERIT : 0;
    }
    basic->Attributes = inherit;
    basic->HandleCount = handle_count;
    basic->PointerCount = 1;
    basic->NameInformationLength = name_len;
    basic->TypeInformationLength = type_len;
    if (section_handle_index(handle) >= 0) {
        /* STANDARD_RIGHTS_READ|SECTION_QUERY|SECTION_MAP_READ for the read-only
         * alias, SECTION_ALL_ACCESS otherwise (Chromium compares this). */
        extern int ntdll_section_handle_is_readonly(HANDLE h);
        basic->GrantedAccess = ntdll_section_handle_is_readonly(handle) ? 0x00000005 : 0x0002001F;   /* never WRITE_DAC: Firefox rejects such handles as unsafe */   /* Chromium compares read-only handles for equality with SECTION_MAP_READ|SECTION_QUERY */
    } else if (!basic->GrantedAccess) {
        /* file, directory and pipe handles: the rights they were opened with, generic ones mapped
         * (it said 0 - a handle without any right) */
        extern int ntdll_myos_file_granted_access(HANDLE h, ACCESS_MASK *access);
        ACCESS_MASK granted;
        if (ntdll_myos_file_granted_access(handle, &granted)) basic->GrantedAccess = granted;
    }
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtQuerySystemInformation
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtQuerySystemTime(PLARGE_INTEGER SystemTime);

/* ---- SMBIOS for GetSystemFirmwareTable('RSMB') (SystemFirmwareTableInformation, class 76) ----
 * Wine's WMI provider (wbemprox) builds Win32_Processor, Win32_BIOS, Win32_BaseBoard, Win32_
 * ComputerSystemProduct ... from it.  Without a table it listed no processor, and Python's
 * platform module (platform.system() - pip calls it at every start) died with KeyError
 * 'Architecture' on every machine fast enough to finish its WMI query within 100 ms (the Surface;
 * under QEMU the query timed out and Python took the environment).  The same machine the other
 * classes describe (one processor), built like Wine's create_smbios_data(). */
static unsigned char smbios_table[768];
static unsigned smbios_table_len;            /* prologue + structures, 0 = not built yet */

/* one structure: its formatted part (handle filled in here) and up to 6 strings (empty ones
 * are left out - their index field must then be 0: the caller passes the indexes it used) */
static unsigned smbios_put(unsigned pos, unsigned char *s, unsigned slen, const char *const *str, unsigned nstr,
                           unsigned short *handle)
{
    unsigned i, need = slen + 2;
    for (i = 0; i < nstr; i++) need += (unsigned)strlen(str[i]) + 1;
    if (pos + need > sizeof(smbios_table)) return pos;
    s[2] = (unsigned char)(*handle & 0xff); s[3] = (unsigned char)(*handle >> 8);
    (*handle)++;
    memcpy(smbios_table + pos, s, slen); pos += slen;
    for (i = 0; i < nstr; i++) { unsigned l = (unsigned)strlen(str[i]) + 1; memcpy(smbios_table + pos, str[i], l); pos += l; }
    if (!nstr) smbios_table[pos++] = 0;
    smbios_table[pos++] = 0;                 /* the double NUL that ends the string set */
    return pos;
}

static void smbios_build(void)
{
    unsigned char s[64];
    unsigned short handle = 0;
    unsigned pos = 8;                         /* behind the prologue */
    char brand[49], vendor[13] = "";
    uint64_t cpu_id = 0;
    const char *str[6];

    myos_cpu_brand_string(brand);
#if defined(__x86_64__) || defined(__i386__)
    {
        unsigned a, b, c, d;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(0), "c"(0));
        memcpy(vendor, &b, 4); memcpy(vendor + 4, &d, 4); memcpy(vendor + 8, &c, 4); vendor[12] = 0;
        __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(1), "c"(0));
        cpu_id = ((uint64_t)d << 32) | a;
    }
#else
    strcpy(vendor, "ARM");
#endif
    if (!vendor[0]) strcpy(vendor, "MyOS");
    if (!brand[0]) strcpy(brand, "Processor");

    /* type 0 BIOS: vendor 1, version 2, start 0xe000, date 3, characteristics "not supported" */
    memset(s, 0, sizeof(s));
    s[0] = 0; s[1] = 24; s[4] = 1; s[5] = 2; s[6] = 0x00; s[7] = 0xe0; s[8] = 3; s[10] = 0x08;
    s[20] = s[21] = s[22] = s[23] = 0xff;
    str[0] = "MyOS"; str[1] = "1.0"; str[2] = "11/22/2026";
    pos = smbios_put(pos, s, 24, str, 3, &handle);
    /* type 1 system: vendor 1, product 2, version 3, serial 4, uuid 0, wake-up "power switch" */
    memset(s, 0, sizeof(s));
    s[0] = 1; s[1] = 27; s[4] = 1; s[5] = 2; s[6] = 3; s[7] = 4; s[24] = 0x06;
    str[0] = "MyOS"; str[1] = "MyOS"; str[2] = "1.0"; str[3] = "0";
    pos = smbios_put(pos, s, 27, str, 4, &handle);
    /* type 3 chassis (handle 2, the board refers to it): vendor 1, desktop, version 2, serial 3 */
    memset(s, 0, sizeof(s));
    s[0] = 3; s[1] = 21; s[4] = 1; s[5] = 3; s[6] = 2; s[7] = 3; s[9] = s[10] = s[11] = s[12] = 0x03;
    s[20] = 3;
    str[0] = "MyOS"; str[1] = "1.0"; str[2] = "0";
    pos = smbios_put(pos, s, 21, str, 3, &handle);
    /* type 2 base board: vendor 1, product 2, version 3, serial 4, hosting + removable, chassis
     * handle 2, motherboard */
    memset(s, 0, sizeof(s));
    s[0] = 2; s[1] = 15; s[4] = 1; s[5] = 2; s[6] = 3; s[7] = 4; s[9] = 0x05; s[11] = 2; s[13] = 0x0a;
    str[0] = "MyOS"; str[1] = "MyOS"; str[2] = "1.0"; str[3] = "0";
    pos = smbios_put(pos, s, 15, str, 4, &handle);
    /* type 4 processor: socket 1, central processor, family "other", manufacturer 2, id = CPUID 1,
     * version 3 (the brand string), enabled, one core and one thread like the other classes say,
     * 64-bit */
    memset(s, 0, sizeof(s));
    s[0] = 4; s[1] = 48; s[4] = 1; s[5] = 3; s[6] = 1; s[7] = 2;
    memcpy(s + 8, &cpu_id, 8);
    s[16] = 3; s[24] = 0x41; s[25] = 2;
    s[26] = s[27] = s[28] = s[29] = s[30] = s[31] = 0xff;
    s[35] = 1; s[36] = 1; s[37] = 1; s[38] = 1 << 2; s[40] = 1; s[42] = 1; s[44] = 1; s[46] = 1;
    str[0] = "CPU0"; str[1] = vendor; str[2] = brand;
    pos = smbios_put(pos, s, 48, str, 3, &handle);
    /* type 32 system boot information, type 127 end of table */
    memset(s, 0, sizeof(s));
    s[0] = 32; s[1] = 11;
    pos = smbios_put(pos, s, 11, str, 0, &handle);
    memset(s, 0, sizeof(s));
    s[0] = 127; s[1] = 4;
    pos = smbios_put(pos, s, 4, str, 0, &handle);

    smbios_table[0] = 0; smbios_table[1] = 3; smbios_table[2] = 0; smbios_table[3] = 0;   /* SMBIOS 3.0 */
    {
        uint32_t len = pos - 8;
        memcpy(smbios_table + 4, &len, 4);
    }
    __sync_synchronize();
    smbios_table_len = pos;
}

/* SystemFirmwareTableInformation: ProviderSignature, Action (0 enumerate, 1 get), TableID,
 * TableBufferLength, TableBuffer[].  'RSMB' = the SMBIOS table above; 'ACPI' / 'FIRM' have no
 * tables here (an empty enumeration, "not found" for a get). */
static NTSTATUS myos_query_firmware_table(void *info, ULONG len, PULONG ret_len)
{
    ULONG *f = (ULONG *)info;
    ULONG need, data_len;
    const unsigned char *data = NULL;

    if (ret_len) *ret_len = 16;
    if (!info || len < 16) return STATUS_INFO_LENGTH_MISMATCH;
    if (f[0] != 0x52534d42 /* RSMB */ && f[0] != 0x41435049 /* ACPI */ && f[0] != 0x4649524d /* FIRM */)
        return STATUS_NOT_IMPLEMENTED;
    if (f[0] == 0x52534d42) {
        if (!smbios_table_len) smbios_build();
        data = smbios_table;
    }
    if (f[0] == 0x41435049 && f[1] == 1) {    /* ACPI: one table by signature, through the kernel's driver
                                                 host operation (administrators: the driver host, which
                                                 AMD's display driver reads its video BIOS through - VFCT) */
        struct { unsigned int bus, dev, fn, off, len, value; unsigned long long phys, size, va; } r;
        extern long long __cdecl __myos_drv_ctl(unsigned int op, void *request);
        memset(&r, 0, sizeof(r));
        r.value = f[2];
        if (__myos_drv_ctl(31 /* MYOS_DRV_ACPI_TABLE */, &r) != 0) return (NTSTATUS)0xC0000225;   /* STATUS_NOT_FOUND */
        need = 16 + r.len;
        f[3] = r.len;
        if (ret_len) *ret_len = need;
        if (len < need) return STATUS_BUFFER_TOO_SMALL;
        r.va = (unsigned long long)(ULONG_PTR)((unsigned char *)info + 16); r.size = r.len;
        if (__myos_drv_ctl(31, &r) != 0) return (NTSTATUS)0xC0000225;
        {
            static LONG logged;
            char sig[5] = { 0 }, msg[96];
            memcpy(sig, &f[2], 4);
            if (++logged <= 16) { snprintf(msg, sizeof(msg), "[FWTABLE] ACPI %s: %u bytes\n", sig, r.len); myos_print(msg); }
        }
        return STATUS_SUCCESS;
    }
    if (f[1] == 0) {                          /* enumerate: the table ids */
        data_len = data ? 4 : 0;
        need = 16 + data_len;
        f[3] = data_len;
        if (ret_len) *ret_len = need;
        if (len < need) return STATUS_BUFFER_TOO_SMALL;
        if (data_len) memset((unsigned char *)info + 16, 0, 4);
        return STATUS_SUCCESS;
    }
    if (f[1] != 1) return STATUS_NOT_IMPLEMENTED;
    if (!data) return (NTSTATUS)0xC0000225;   /* STATUS_NOT_FOUND */
    data_len = smbios_table_len;
    need = 16 + data_len;
    f[3] = data_len;
    if (ret_len) *ret_len = need;
    if (len < need) return STATUS_BUFFER_TOO_SMALL;
    memcpy((unsigned char *)info + 16, data, data_len);
    return STATUS_SUCCESS;
}

/* Processors Wine programs are told about (SystemBasicInformation, logical processor and
 * performance information, affinity masks, PEB->NumberOfProcessors): the CPUs the kernel has
 * online (KUSER_SHARED_DATA.ActiveProcessorCount, set by smp.c; SMP.CFG cpus=N limits it), or
 * MYOS_WINE_CPUS=N (1..64).  ntdll answered 1 on every machine until 2026-11-23: on the 8-CPU
 * Surface .NET then used its single-processor allocation helpers (no lock prefix) while its threads
 * ran in parallel - PowerShell hung in GlobalAllocLock or crashed; Java chose SerialGC. */
ULONG ntdll_myos_cpu_count(void)
{
    static volatile LONG cached;
    LONG n = cached;
    if (n <= 0)
    {
        const char *e = myos_getenv("MYOS_WINE_CPUS");
        ULONG k = *(volatile ULONG *)(uintptr_t)(0x7ffe0000 + 0x3c0);   /* KUSER ActiveProcessorCount */
        int v = 0;
        n = (k >= 1 && k <= 64) ? (LONG)k : 1;
        while (e && *e >= '0' && *e <= '9' && v < 1000) v = v * 10 + (*e++ - '0');
        if (v >= 1) n = v > 64 ? 64 : v;
        cached = n;
    }
    return (ULONG)n;
}

ULONG_PTR ntdll_myos_cpu_mask(void)
{
    ULONG n = ntdll_myos_cpu_count();
    return n >= 64 ? ~(ULONG_PTR)0 : (((ULONG_PTR)1 << n) - 1);
}

/* The kernel modules of a Windows driver host (winedevice.exe): ntoskrnl.exe first, then hal.dll, then
 * every loaded .sys, with their real bases and sizes, as SystemModuleInformation reports them.  0 when
 * ntoskrnl.exe is not loaded in this process (an ordinary program).  myosdxg.sys is reported a second
 * time as dxgkrnl.sys - it plays that part.  64-bit layouts only (LDR_DATA_TABLE_ENTRY: DllBase 0x30,
 * SizeOfImage 0x40, BaseDllName 0x58). */
struct myos_host_mod { char path[256]; uintptr_t base; ULONG size; };

static ULONG myos_driver_host_modules(struct myos_host_mod *out, ULONG max)
{
#if defined(__x86_64__) || defined(__aarch64__)
    uint8_t *teb, *peb, *ldr, *head, *link;
    int guard = 0, pass;
    ULONG n = 0;
    uintptr_t dxg_base = 0;
    ULONG dxg_size = 0;

    teb = (uint8_t *)myos_arch_teb_self();
    if (!teb || !(peb = *(uint8_t **)(teb + 0x60)) || !(ldr = *(uint8_t **)(peb + 0x18))) return 0;
    head = ldr + 0x10;
    /* pass 0: ntoskrnl.exe, pass 1: hal.dll, pass 2: *.sys */
    for (pass = 0; pass < 3; pass++)
    {
        guard = 0;
        for (link = *(uint8_t **)head; link && link != head && guard++ < 1024; link = *(uint8_t **)link)
        {
            uintptr_t base = *(uintptr_t *)(link + 0x30);
            ULONG size = *(ULONG *)(link + 0x40);
            USHORT len = *(USHORT *)(link + 0x58);
            const WCHAR *w = *(const WCHAR **)(link + 0x60);
            char name[80];
            ULONG k, nl = len / sizeof(WCHAR);
            int is_sys, want;
            if (!base || !w || !nl || nl >= sizeof(name)) continue;
            for (k = 0; k < nl; k++) name[k] = (w[k] < 0x80) ? (char)w[k] : '_';
            name[nl] = 0;
            is_sys = nl > 4 && !_stricmp(name + nl - 4, ".sys");
            want = (pass == 0) ? !_stricmp(name, "ntoskrnl.exe")
                 : (pass == 1) ? !_stricmp(name, "hal.dll") : is_sys;
            if (!want) continue;
            if (pass == 0 && n) continue;
            if (n >= max) break;
            snprintf(out[n].path, sizeof(out[n].path), (pass == 2) ? "\\SystemRoot\\System32\\drivers\\%s"
                                                                     : "\\SystemRoot\\system32\\%s", name);
            out[n].base = base;
            out[n].size = size;
            n++;
            if (!_stricmp(name, "myosdxg.sys")) { dxg_base = base; dxg_size = size; }
        }
        if (pass == 0 && !n) return 0;    /* no ntoskrnl.exe here: not a driver host */
    }
    if (dxg_base && n < max)
    {
        snprintf(out[n].path, sizeof(out[n].path), "\\SystemRoot\\System32\\drivers\\dxgkrnl.sys");
        out[n].base = dxg_base;
        out[n].size = dxg_size;
        n++;
    }
    return n;
#else
    (void)out; (void)max;
    return 0;
#endif
}

NTSTATUS __stdcall NtQuerySystemInformation(
    SYSTEM_INFORMATION_CLASS SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength,
    PULONG ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQuerySystemInformation");
    DBG_ARG_UINT("SystemInformationClass", SystemInformationClass);
    DBG_SEP(); DBG_ARG_HEX("SystemInformation", SystemInformation);
    DBG_SEP(); DBG_ARG_UINT("SystemInformationLength", SystemInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    switch (SystemInformationClass) {
        case SystemBasicInformation: {
            if (ReturnLength) *ReturnLength = sizeof(SYSTEM_BASIC_INFORMATION);
            if (SystemInformationLength < sizeof(SYSTEM_BASIC_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            SYSTEM_BASIC_INFORMATION *info = (SYSTEM_BASIC_INFORMATION *)SystemInformation;
            memset(info, 0, sizeof(*info));
            ULONG total_pages = myos_get_total_pages();
            if (!total_pages) total_pages = 262144;
            info->TimerResolution = 10000; /* 100Hz timer = 10ms */
            info->PageSize = 4096;
            info->NumberOfPhysicalPages = total_pages;
            info->LowestPhysicalPageNumber = 0;
            info->HighestPhysicalPageNumber = total_pages - 1;
            info->AllocationGranularity = 65536;
            info->MinimumUserModeAddress = 0x10000;
            info->MaximumUserModeAddress = 0x7FFFFFFEFFFF;
            info->ActiveProcessorsAffinityMask = ntdll_myos_cpu_mask();
            info->NumberOfProcessors = (UCHAR)ntdll_myos_cpu_count();
            if (ReturnLength) *ReturnLength = sizeof(*info);
            return STATUS_SUCCESS;
        }

        case SystemTimeOfDayInformation: {
            if (SystemInformationLength < sizeof(SYSTEM_TIMEOFDAY_INFORMATION))
                return STATUS_BUFFER_TOO_SMALL;
            SYSTEM_TIMEOFDAY_INFORMATION *info = (SYSTEM_TIMEOFDAY_INFORMATION *)SystemInformation;
            memset(info, 0, sizeof(*info));
            {
                LARGE_INTEGER now;
                uint64_t uptime_100ns = myos_read_kuser_time_100ns(MYOS_KUSER_INTERRUPT_TIME);
                now.QuadPart = 0;
                NtQuerySystemTime(&now);
                if (!uptime_100ns) uptime_100ns = myos_timer_get_monotonic_us() * 10ULL;
                info->CurrentTime.QuadPart = now.QuadPart;
                info->BootTime.QuadPart = (now.QuadPart > (int64_t)uptime_100ns)
                                        ? now.QuadPart - (int64_t)uptime_100ns : 0;
            }
            /* The local time offset (DST included) - Wine's RtlSystemTimeToLocalTime, and with it
             * kernelbase's GetLocalTime and FileTimeToLocalFileTime, subtract this bias.  It was 0:
             * every Windows program showed UTC as local time (Bitvise's log, file times in dialogs).
             * Asked from the kernel at most every 5 s (GetLocalTime is called often). */
            {
                static int64_t bias_100ns;
                static ULONG zone_id;
                static uint64_t asked_us;
                uint64_t now_us = myos_timer_get_monotonic_us();
                if (!asked_us || now_us - asked_us > 5000000ULL) {
                    myos_time_info_t ti;
                    memset(&ti, 0, sizeof(ti));
                    if (myos_time_info(&ti) == 0 && ti.zone[0]) {
                        bias_100ns = -(int64_t)ti.utc_offset_min * 60LL * 10000000LL;
                        zone_id = ti.has_dst ? (ti.dst ? 2 /* TIME_ZONE_ID_DAYLIGHT */ : 1 /* STANDARD */) : 0;
                    }
                    asked_us = now_us ? now_us : 1;
                }
                info->TimeZoneBias.QuadPart = bias_100ns;
                info->TimeZoneId = zone_id;
            }
            if (ReturnLength) *ReturnLength = sizeof(*info);
            return STATUS_SUCCESS;
        }

        case SystemProcessInformation:
            return myos_query_system_process_information(SystemInformation, SystemInformationLength,
                                                         ReturnLength);

        case (SYSTEM_INFORMATION_CLASS)1:     /* SystemCpuInformation */
        case (SYSTEM_INFORMATION_CLASS)63: {  /* SystemEmulationProcessorInformation: what a 32-bit program sees */
            SYSTEM_CPU_INFORMATION_NPF cpu;
            if (ReturnLength) *ReturnLength = sizeof(cpu);
            if (SystemInformationLength < sizeof(cpu)) return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            myos_fill_cpu_information(&cpu);
#if defined(__x86_64__)
            if (SystemInformationClass == (SYSTEM_INFORMATION_CLASS)63)
                cpu.ProcessorArchitecture = 0; /* PROCESSOR_ARCHITECTURE_INTEL */
#endif
            memcpy(SystemInformation, &cpu, sizeof(cpu));
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)62: {  /* SystemEmulationBasicInformation: the 2 GB of a 32-bit program */
            SYSTEM_BASIC_INFORMATION *info = (SYSTEM_BASIC_INFORMATION *)SystemInformation;
            if (SystemInformationLength < sizeof(SYSTEM_BASIC_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            memset(info, 0, sizeof(*info));
            ULONG total_pages = myos_get_total_pages();
            if (!total_pages) total_pages = 262144;
            info->TimerResolution = 10000;
            info->PageSize = 4096;
            info->NumberOfPhysicalPages = total_pages;
            info->LowestPhysicalPageNumber = 0;
            info->HighestPhysicalPageNumber = total_pages - 1;
            info->AllocationGranularity = 65536;
            info->MinimumUserModeAddress = 0x10000;
            info->MaximumUserModeAddress = 0x7FFEFFFF;
            info->ActiveProcessorsAffinityMask = ntdll_myos_cpu_mask();
            info->NumberOfProcessors = (UCHAR)ntdll_myos_cpu_count();
            if (ReturnLength) *ReturnLength = sizeof(*info);
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)73: {  /* SystemLogicalProcessorInformation */
            /* one core per processor (ntdll_myos_cpu_count), one NUMA node, one package, and the
             * caches class 107 reports too (L1 data, L1 instruction, L2).  The HotSpot JVM for
             * Windows on ARM64 takes its cache line size from the level-1 entry here; without one it
             * worked with -1 and refused to start ("AllocatePrefetchDistance (-8) must be between 0
             * and 512", "MinTLABSize (2048) must be greater than or equal to reserved area ..."). */
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_NPF info[69];
            static const struct { UCHAR level, assoc; ULONG size, type; } caches[3] = {
                { 1, 8, 32 * 1024, 2 /* CacheData */ }, { 1, 8, 32 * 1024, 1 /* CacheInstruction */ },
                { 2, 8, 1024 * 1024, 0 /* CacheUnified */ } };
            ULONG ncpu = ntdll_myos_cpu_count(), cnt = ncpu + 5, k;
            ULONG_PTR all = ntdll_myos_cpu_mask();
            USHORT line = myos_l1_line_size();
            if (ReturnLength) *ReturnLength = cnt * sizeof(info[0]);
            if (SystemInformationLength < cnt * sizeof(info[0])) return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memset(info, 0, cnt * sizeof(info[0]));
            for (k = 0; k < ncpu; k++) {
                info[k].ProcessorMask = (ULONG_PTR)1 << k; info[k].Relationship = 0; /* RelationProcessorCore */
                info[k].u.ProcessorCore.Flags = 0;
            }
            info[ncpu].ProcessorMask = all; info[ncpu].Relationship = 1; /* RelationNumaNode */
            info[ncpu].u.NumaNode.NodeNumber = 0;
            info[ncpu + 1].ProcessorMask = all; info[ncpu + 1].Relationship = 3; /* RelationProcessorPackage */
            for (k = 0; k < 3; k++) {
                SYSTEM_LOGICAL_PROCESSOR_INFORMATION_NPF *c = &info[ncpu + 2 + k];
                c->ProcessorMask = all; c->Relationship = 2;              /* RelationCache */
                c->u.Cache.Level = caches[k].level; c->u.Cache.Associativity = caches[k].assoc;
                c->u.Cache.LineSize = line; c->u.Cache.Size = caches[k].size; c->u.Cache.Type = caches[k].type;
            }
            memcpy(SystemInformation, info, cnt * sizeof(info[0]));
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)76:   /* SystemFirmwareTableInformation (SMBIOS) */
            return myos_query_firmware_table(SystemInformation, SystemInformationLength, ReturnLength);

        case (SYSTEM_INFORMATION_CLASS)105: {  /* SystemProcessorBrandString */
            char brand[49];
            ULONG len;
            myos_cpu_brand_string(brand);
            len = (ULONG)strlen(brand) + 1;
            if (ReturnLength) *ReturnLength = len;
            if (SystemInformationLength < len) return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, brand, len);
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)9: {  /* SystemFlagsInformation */
            if (SystemInformationLength < sizeof(ULONG)) {
                if (ReturnLength) *ReturnLength = sizeof(ULONG);
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            *(ULONG *)SystemInformation = g_system_flags_information;
            if (ReturnLength) *ReturnLength = sizeof(ULONG);
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)23: {  /* SystemInterruptInformation — Wine fills
                     * with random bytes as entropy source; cryptbase needs this. */
            /* The WHOLE buffer, whatever its size (Wine's ntdll: getrandom(info, size)).
             * cryptbase's SystemFunction036 (RtlGenRandom -> CryptGenRandom, BCryptGenRandom
             * with the system RNG, ProcessPrng, UuidCreate) asks for
             * sizeof(SYSTEM_INTERRUPT_INFORMATION) * NumberOfProcessors bytes and hands them out
             * one after the other.  Only 24 were filled: on the 8-CPU Surface 168 of every 192
             * "random" bytes were zero (cargo: libgit2 "failed to generate random seed"); under
             * QEMU with one CPU the 24 were the whole request and nothing showed. */
            ULONG len = SystemInformationLength;
            if (!len) {
                if (ReturnLength) *ReturnLength = 24;
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            for (ULONG done = 0; done < len; ) {        /* the kernel takes up to 1 MB per call */
                ULONG chunk = len - done > (1u << 20) ? (1u << 20) : len - done;
                if (myos_random_bytes((char *)SystemInformation + done, (uint32_t)chunk) < 0)
                    return STATUS_UNSUCCESSFUL;         /* never report unfilled bytes as random */
                done += chunk;
            }
            if (ReturnLength) *ReturnLength = len;
            return STATUS_SUCCESS;
        }

        case SystemPerformanceInformation: {  /* 2 — zeroed struct is acceptable */
            /* SYSTEM_PERFORMANCE_INFORMATION is ~312 bytes; callers just want a valid struct. */
            if (SystemInformationLength < 312) {
                if (ReturnLength) *ReturnLength = 312;
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memset(SystemInformation, 0, SystemInformationLength);
            {
                /* AvailablePages / TotalCommitLimit / TotalCommittedPages feed
                 * kernelbase GlobalMemoryStatusEx; without them it reports 0 free RAM. */
                SYSTEM_PERFORMANCE_INFORMATION_HEAD_NPF *perf =
                    (SYSTEM_PERFORMANCE_INFORMATION_HEAD_NPF *)SystemInformation;
                ULONG total = myos_get_total_pages();
                ULONG avail = myos_get_free_pages();
                if (!total) total = 262144;
                if (avail > total) avail = total;
                perf->AvailablePages = avail;
                perf->TotalCommitLimit = total;
                perf->TotalCommittedPages = total - avail;
                perf->PeakCommitment = total - avail;
                for (ULONG n = 0; n < ntdll_myos_cpu_count(); n++) {
                    uint64_t tm[4];
                    if (myos_task_times(n, 2, tm) == 0) perf->IdleTime.QuadPart += (LONGLONG)tm[0];
                }
            }
            if (ReturnLength) *ReturnLength = 312;
            return STATUS_SUCCESS;
        }

        case SystemProcessorPerformanceInformation: {  /* 8 */
            ULONG per_cpu = 48;  /* SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION, one per processor */
            ULONG need = per_cpu * ntdll_myos_cpu_count();
            if (SystemInformationLength < per_cpu) {
                if (ReturnLength) *ReturnLength = need;
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            if (need > SystemInformationLength) need = SystemInformationLength / per_cpu * per_cpu;
            memset(SystemInformation, 0, need);
            for (ULONG n = 0; n < need / per_cpu; n++) {        /* { IdleTime, KernelTime (idle included), UserTime, ... } */
                uint64_t tm[4];
                if (myos_task_times(n, 2, tm) == 0) memcpy((char *)SystemInformation + n * per_cpu, tm, 3 * sizeof(tm[0]));
            }
            if (ReturnLength) *ReturnLength = need;
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)28: {  /* SystemTimeAdjustmentInformation */
            if (SystemInformationLength < sizeof(g_system_time_adjustment)) {
                if (ReturnLength) *ReturnLength = sizeof(g_system_time_adjustment);
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, &g_system_time_adjustment, sizeof(g_system_time_adjustment));
            if (ReturnLength) *ReturnLength = sizeof(g_system_time_adjustment);
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)35: {  /* SystemKernelDebuggerInformation — {DebuggerEnabled=FALSE, DebuggerNotPresent=TRUE} */
            unsigned char kdi[2] = { 0, 1 };
            if (SystemInformationLength < sizeof(kdi)) {
                if (ReturnLength) *ReturnLength = sizeof(kdi);
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, kdi, sizeof(kdi));
            if (ReturnLength) *ReturnLength = sizeof(kdi);
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)37: {  /* SystemRegistryQuotaInformation — fake 32MB */
            ULONG q[3] = { 32*1024*1024, 32*1024*1024, 32*1024*1024 };
            if (SystemInformationLength < sizeof(q)) {
                if (ReturnLength) *ReturnLength = sizeof(q);
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, q, sizeof(q));
            if (ReturnLength) *ReturnLength = sizeof(q);
            return STATUS_SUCCESS;
        }

        case SystemCurrentTimeZoneInformation:
        case SystemTimeZoneInformation: {
            if (ReturnLength) *ReturnLength = sizeof(MYOS_RTL_TIME_ZONE_INFORMATION);
            if (SystemInformationLength < sizeof(MYOS_RTL_TIME_ZONE_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            myos_fill_utc_time_zone((MYOS_RTL_TIME_ZONE_INFORMATION *)SystemInformation);
            return STATUS_SUCCESS;
        }

        case SystemDynamicTimeZoneInformation: {
            if (ReturnLength) *ReturnLength = sizeof(MYOS_RTL_DYNAMIC_TIME_ZONE_INFORMATION);
            if (SystemInformationLength < sizeof(MYOS_RTL_DYNAMIC_TIME_ZONE_INFORMATION))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            myos_fill_utc_dynamic_time_zone((MYOS_RTL_DYNAMIC_TIME_ZONE_INFORMATION *)SystemInformation);
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)11:    /* SystemModuleInformation */
        case (SYSTEM_INFORMATION_CLASS)77: {  /* SystemModuleInformationEx (0x4d) */
            typedef struct {
                PVOID Section;
                PVOID MappedBase;
                PVOID ImageBase;
                ULONG ImageSize;
                ULONG Flags;
                USHORT LoadOrderIndex;
                USHORT InitOrderIndex;
                USHORT LoadCount;
                USHORT OffsetToFileName;
                UCHAR FullPathName[256];
            } RTL_PROC_MOD_INFO_NPF;
            typedef struct {
                USHORT NextOffset;
                USHORT Pad0;
                ULONG  Pad1;
                RTL_PROC_MOD_INFO_NPF BaseInfo;
                ULONG  ImageChecksum;
                ULONG  TimeDateStamp;
                PVOID  DefaultBase;
            } RTL_PROC_MOD_INFO_EX_NPF;

            static const struct {
                const char *path;
                uintptr_t base;
                ULONG size;
            } base_mods[] = {
                { "\\SystemRoot\\system32\\ntoskrnl.exe",        (uintptr_t)0xFFFFF80000100000ULL, 0x00A00000u },
                { "\\SystemRoot\\system32\\hal.dll",             (uintptr_t)0xFFFFF80000B00000ULL, 0x000A0000u },
                { "\\SystemRoot\\System32\\drivers\\dxgkrnl.sys",(uintptr_t)0xFFFFF80000C00000ULL, 0x00300000u },
                { "\\SystemRoot\\System32\\drivers\\acpi.sys",   (uintptr_t)0xFFFFF80000F00000ULL, 0x000C0000u },
                { "\\SystemRoot\\System32\\drivers\\pci.sys",    (uintptr_t)0xFFFFF80001000000ULL, 0x00080000u },
            };
            char extra_drv[8][256];
            ULONG extra_count = 0;
            /* In a Windows driver host (ntoskrnl.exe loaded in this process) the kernel modules are real
             * images of this process: report them with their real bases and sizes - drivers parse the
             * images they find there (Nvidia's nvlddmkm looks for exports of a module by name and read
             * the made-up 0xFFFFF800... base).  Programs keep the made-up list below. */
            struct myos_host_mod host_mods[32];
            ULONG host_count = myos_driver_host_modules(host_mods, 32);
            if (host_count) {
                ULONG hdr_off = (ULONG)sizeof(ULONG_PTR);
                ULONG entry_sz = (SystemInformationClass == (SYSTEM_INFORMATION_CLASS)11)
                                 ? (ULONG)sizeof(RTL_PROC_MOD_INFO_NPF) : (ULONG)sizeof(RTL_PROC_MOD_INFO_EX_NPF);
                ULONG needed = (SystemInformationClass == (SYSTEM_INFORMATION_CLASS)11)
                               ? hdr_off + host_count * entry_sz : host_count * entry_sz + (ULONG)sizeof(USHORT);
                if (ReturnLength) *ReturnLength = needed;
                if (SystemInformationClass == (SYSTEM_INFORMATION_CLASS)11 && SystemInformationLength >= hdr_off && SystemInformation)
                    *(ULONG *)SystemInformation = host_count;
                if (SystemInformationLength < needed) return STATUS_INFO_LENGTH_MISMATCH;
                if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
                memset(SystemInformation, 0, needed);
                for (ULONG i = 0; i < host_count; i++) {
                    RTL_PROC_MOD_INFO_NPF *m;
                    if (SystemInformationClass == (SYSTEM_INFORMATION_CLASS)11) {
                        *(ULONG *)SystemInformation = host_count;
                        m = (RTL_PROC_MOD_INFO_NPF *)((UCHAR *)SystemInformation + hdr_off) + i;
                    } else {
                        RTL_PROC_MOD_INFO_EX_NPF *e = (RTL_PROC_MOD_INFO_EX_NPF *)((UCHAR *)SystemInformation + i * entry_sz);
                        e->NextOffset = (USHORT)entry_sz;
                        e->DefaultBase = (PVOID)host_mods[i].base;
                        m = &e->BaseInfo;
                    }
                    m->ImageBase = (PVOID)host_mods[i].base;
                    m->ImageSize = host_mods[i].size;
                    m->Flags = 0x08004000u;
                    m->LoadOrderIndex = (USHORT)i;
                    m->InitOrderIndex = (USHORT)i;
                    m->LoadCount = 1;
                    strncpy((char *)m->FullPathName, host_mods[i].path, sizeof(m->FullPathName) - 1);
                    const char *slash = strrchr(host_mods[i].path, '\\');
                    m->OffsetToFileName = slash ? (USHORT)((slash - host_mods[i].path) + 1) : 0;
                }
                return STATUS_SUCCESS;
            }
            {
                myos_device_info_t devs[32];
                int ndev = myos_device_enum(devs, 32);
                for (int i = 0; i < ndev && extra_count < 8; i++) {
                    if (!devs[i].driver[0]) continue;
                    const char *d = devs[i].driver;
                    /* Extract base filename before any space (e.g. "igdkmdn64.sys (WDDM)") */
                    char name[64];
                    int k = 0;
                    while (d[k] && d[k] != ' ' && k < 60) { name[k] = d[k]; k++; }
                    name[k] = 0;
                    if (!k) continue;
                    /* Only include .sys kernel drivers (avoid duplicates) */
                    int is_sys = (k >= 4 && name[k - 4] == '.' &&
                                  (name[k - 3] == 's' || name[k - 3] == 'S') &&
                                  (name[k - 2] == 'y' || name[k - 2] == 'Y') &&
                                  (name[k - 1] == 's' || name[k - 1] == 'S'));
                    if (!is_sys) continue;
                    char full[256];
                    snprintf(full, sizeof(full), "\\SystemRoot\\System32\\drivers\\%s", name);
                    int dup = 0;
                    for (ULONG j = 0; j < extra_count; j++) {
                        if (strcmp(extra_drv[j], full) == 0) { dup = 1; break; }
                    }
                    if (!dup) {
                        strncpy(extra_drv[extra_count], full, sizeof(extra_drv[0]) - 1);
                        extra_drv[extra_count][sizeof(extra_drv[0]) - 1] = 0;
                        extra_count++;
                    }
                }
            }

            ULONG total_mods = (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])) + extra_count;
            if (SystemInformationClass == (SYSTEM_INFORMATION_CLASS)11) {
                ULONG hdr_off = (ULONG)sizeof(ULONG_PTR); /* ULONG NumberOfModules + pad on x64 */
                ULONG needed = hdr_off + total_mods * (ULONG)sizeof(RTL_PROC_MOD_INFO_NPF);
                if (ReturnLength) *ReturnLength = needed;
                if (SystemInformationLength < hdr_off) return STATUS_INFO_LENGTH_MISMATCH;
                if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
                memset(SystemInformation, 0, SystemInformationLength);
                *(ULONG *)SystemInformation = total_mods;
                if (SystemInformationLength < needed) return STATUS_INFO_LENGTH_MISMATCH;
                RTL_PROC_MOD_INFO_NPF *out = (RTL_PROC_MOD_INFO_NPF *)((UCHAR *)SystemInformation + hdr_off);
                for (ULONG i = 0; i < total_mods; i++) {
                    const char *p = (i < (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])))
                                    ? base_mods[i].path
                                    : extra_drv[i - (ULONG)(sizeof(base_mods) / sizeof(base_mods[0]))];
                    uintptr_t base = (i < (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])))
                                     ? base_mods[i].base
                                     : (uintptr_t)(0xFFFFF80002000000ULL + (uint64_t)i * 0x200000ULL);
                    ULONG sz = (i < (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])))
                               ? base_mods[i].size : 0x00100000u;
                    out[i].ImageBase = (PVOID)base;
                    out[i].ImageSize = sz;
                    out[i].Flags = 0x08004000u;
                    out[i].LoadOrderIndex = (USHORT)i;
                    out[i].InitOrderIndex = (USHORT)i;
                    out[i].LoadCount = 1;
                    strncpy((char *)out[i].FullPathName, p, sizeof(out[i].FullPathName) - 1);
                    const char *slash = strrchr(p, '\\');
                    out[i].OffsetToFileName = slash ? (USHORT)((slash - p) + 1) : 0;
                }
                return STATUS_SUCCESS;
            } else {
                /* SystemModuleInformationEx (77 / 0x4d): array of RTL_PROCESS_MODULE_INFORMATION_EX
                 * followed by a 2-byte/struct zero-NextOffset terminator. */
                ULONG entry_sz = (ULONG)sizeof(RTL_PROC_MOD_INFO_EX_NPF);
                ULONG needed = total_mods * entry_sz + (ULONG)sizeof(USHORT);
                if (ReturnLength) *ReturnLength = needed;
                if (SystemInformationLength < needed) return STATUS_INFO_LENGTH_MISMATCH;
                if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
                memset(SystemInformation, 0, needed);
                UCHAR *dst = (UCHAR *)SystemInformation;
                for (ULONG i = 0; i < total_mods; i++) {
                    RTL_PROC_MOD_INFO_EX_NPF *e = (RTL_PROC_MOD_INFO_EX_NPF *)(dst + i * entry_sz);
                    const char *p = (i < (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])))
                                    ? base_mods[i].path
                                    : extra_drv[i - (ULONG)(sizeof(base_mods) / sizeof(base_mods[0]))];
                    uintptr_t base = (i < (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])))
                                     ? base_mods[i].base
                                     : (uintptr_t)(0xFFFFF80002000000ULL + (uint64_t)i * 0x200000ULL);
                    ULONG sz = (i < (ULONG)(sizeof(base_mods) / sizeof(base_mods[0])))
                               ? base_mods[i].size : 0x00100000u;
                    e->NextOffset = (USHORT)entry_sz;
                    e->BaseInfo.ImageBase = (PVOID)base;
                    e->BaseInfo.ImageSize = sz;
                    e->BaseInfo.Flags = 0x08004000u;
                    e->BaseInfo.LoadOrderIndex = (USHORT)i;
                    e->BaseInfo.InitOrderIndex = (USHORT)i;
                    e->BaseInfo.LoadCount = 1;
                    strncpy((char *)e->BaseInfo.FullPathName, p, sizeof(e->BaseInfo.FullPathName) - 1);
                    const char *slash = strrchr(p, '\\');
                    e->BaseInfo.OffsetToFileName = slash ? (USHORT)((slash - p) + 1) : 0;
                    e->DefaultBase = (PVOID)base;
                }
                /* Trailing NextOffset = 0 is already zeroed by memset */
                return STATUS_SUCCESS;
            }
        }

        case (SYSTEM_INFORMATION_CLASS)88: {  /* SystemProcessIdInformation */
            typedef struct {
                PVOID ProcessId;
                UNICODE_STRING ImageName;
            } SYS_PID_INFO_NPF;
            if (ReturnLength) *ReturnLength = (ULONG)sizeof(SYS_PID_INFO_NPF);
            if (SystemInformationLength < (ULONG)sizeof(SYS_PID_INFO_NPF))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            SYS_PID_INFO_NPF *pinfo = (SYS_PID_INFO_NPF *)SystemInformation;
            int pid = (int)(uintptr_t)pinfo->ProcessId;
            char exe[260];
            exe[0] = 0;
            if (myos_task_exe_path(pid, exe, sizeof(exe)) <= 0 || !exe[0])
                return STATUS_INVALID_CID;
            /* Format as \Device\HarddiskVolume1\<path> */
            char ntpath[300];
            const char *rel = exe;
            if (rel[0] && rel[1] == ':') rel += 2;
            while (*rel == '\\' || *rel == '/') rel++;
            snprintf(ntpath, sizeof(ntpath), "\\Device\\HarddiskVolume1\\%s", rel);
            for (char *q = ntpath; *q; q++) if (*q == '/') *q = '\\';
            USHORT need_bytes = (USHORT)(strlen(ntpath) * 2);
            pinfo->ImageName.Length = need_bytes;
            if (pinfo->ImageName.MaximumLength < need_bytes + 2 || !pinfo->ImageName.Buffer) {
                pinfo->ImageName.MaximumLength = (USHORT)(need_bytes + 2);
                return STATUS_INFO_LENGTH_MISMATCH;
            }
            for (size_t i = 0; ntpath[i]; i++)
                pinfo->ImageName.Buffer[i] = (WCHAR)(unsigned char)ntpath[i];
            pinfo->ImageName.Buffer[need_bytes / 2] = 0;
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)90: {  /* SystemBootEnvironmentInformation */
            UCHAR boot_env[32];
            memset(boot_env, 0, sizeof(boot_env));
            /* GUID BootIdentifier (16B) + FirmwareType (ULONG=2 UEFI at +16) + BootFlags (8B at +24) */
            *(ULONG *)(boot_env + 16) = 2u; /* FirmwareTypeUefi */
            if (ReturnLength) *ReturnLength = sizeof(boot_env);
            if (SystemInformationLength < sizeof(boot_env))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, boot_env, sizeof(boot_env));
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)103: { /* SystemCodeIntegrityInformation */
            ULONG ci[2];
            if (ReturnLength) *ReturnLength = sizeof(ci);
            if (SystemInformationLength < sizeof(ci))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(ci, SystemInformation, sizeof(ci));
            if (ci[0] != sizeof(ci)) return STATUS_INFO_LENGTH_MISMATCH;
            ci[1] = 0x00000001u; /* CODEINTEGRITY_OPTION_ENABLED */
            memcpy(SystemInformation, ci, sizeof(ci));
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)107: { /* SystemLogicalProcessorInformationEx */
            /* Return a RelationGroup (4) record describing all online CPUs in group 0. */
            typedef struct {
                ULONG Relationship;
                ULONG Size;
                USHORT MaximumGroupCount;
                USHORT ActiveGroupCount;
                UCHAR Reserved[20];
                UCHAR MaximumProcessorCount;
                UCHAR ActiveProcessorCount;
                UCHAR Reserved2[38];
                ULONG_PTR ActiveProcessorMask;
            } SLPI_EX_GROUP_NPF;
            SLPI_EX_GROUP_NPF rec;
            memset(&rec, 0, sizeof(rec));
            ULONG ncpus = ntdll_myos_cpu_count();
            rec.Relationship = 4u; /* RelationGroup */
            rec.Size = (ULONG)sizeof(rec);
            rec.MaximumGroupCount = 1;
            rec.ActiveGroupCount = 1;
            rec.MaximumProcessorCount = (UCHAR)ncpus;
            rec.ActiveProcessorCount = (UCHAR)ncpus;
            rec.ActiveProcessorMask = ntdll_myos_cpu_mask();
            if (ReturnLength) *ReturnLength = (ULONG)sizeof(rec);
            if (SystemInformationLength < (ULONG)sizeof(rec))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, &rec, sizeof(rec));
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)149: { /* SystemKernelDebuggerInformationEx */
            UCHAR kdi_ex[3] = { 0, 0, 0 }; /* DebuggerAllowed=0, DebuggerEnabled=0, DebuggerPresent=0 */
            if (ReturnLength) *ReturnLength = sizeof(kdi_ex);
            if (SystemInformationLength < sizeof(kdi_ex))
                return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, kdi_ex, sizeof(kdi_ex));
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)58: {  /* SystemRecommendedSharedDataAlignment: how far apart the data of two processors should lie */
            /* A zero here (the default below) made CoreMessagingXP.dll (WinUI 3) take every block it had just sent for free: the next message
             * was written over the one before, and WhatsApp ended a few seconds after the first movement of the mouse. */
#if defined(__aarch64__) && !defined(__arm64ec__)
            ULONG apart = 128;                          /* measured on Windows 11 for ARM */
#else
            ULONG apart = 64;
#endif
            if (ReturnLength) *ReturnLength = sizeof(apart);
            if (SystemInformationLength < sizeof(apart)) return STATUS_INFO_LENGTH_MISMATCH;
            if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
            memcpy(SystemInformation, &apart, sizeof(apart));
            return STATUS_SUCCESS;
        }

        default: {
            /* what Windows 11 says to a class it does not have, does not carry out or does not give to ordinary programs (measured: probe sysclass) */
            static const unsigned char no_class[] = { 20, 26, 27, 30, 32, 34, 38, 39, 40, 41, 46, 47, 48, 49, 52, 54, 67, 68, 71, 74, 75, 78, 82, 84, 85, 89,
                93, 94, 97, 104, 106, 110, 111, 121, 125, 127, 129, 130, 131, 132, 142, 146, 152, 155, 161, 168, 170, 176, 177, 180, 187, 191, 203, 204,
                205, 210, 211, 212, 217, 218, 219, 220, 222, 223, 224, 225, 226, 231, 233, 238, 239, 240, 242, 245, 246, 248, 249, 251, 254, 255 };
            static const unsigned char no_code[] = { 4, 10, 13, 14, 15, 19, 25, 29, 96 };
            static const unsigned char no_access[] = { 56, 148, 162, 167, 173, 209, 235 };
            static const unsigned char no_support[] = { 6, 69, 95, 124, 135, 198, 232, 237 };
            static const unsigned char needs_query[] = { 72, 160, 175, 178, 181, 185, 230 };      /* these belong to NtQuerySystemInformationEx */
            static const unsigned char no_privilege[] = { 133, 214, 215, 247 };
            static ULONG told[8];
            ULONG cls = (ULONG)SystemInformationClass, i;
            for (i = 0; i < sizeof(no_class); i++) if (no_class[i] == cls) return STATUS_INVALID_INFO_CLASS;
            for (i = 0; i < sizeof(no_code); i++) if (no_code[i] == cls) return STATUS_NOT_IMPLEMENTED;
            for (i = 0; i < sizeof(no_access); i++) if (no_access[i] == cls) return STATUS_ACCESS_DENIED;
            for (i = 0; i < sizeof(no_support); i++) if (no_support[i] == cls) return STATUS_NOT_SUPPORTED;
            for (i = 0; i < sizeof(needs_query); i++) if (needs_query[i] == cls) return STATUS_INVALID_PARAMETER;
            for (i = 0; i < sizeof(no_privilege); i++) if (no_privilege[i] == cls) return STATUS_PRIVILEGE_NOT_HELD;
            if (cls >= 256) return STATUS_INVALID_INFO_CLASS;
            /* Windows has the class, this file has not: zeros, as ever - but not without a word (once per process and class) */
            if (!(__sync_fetch_and_or(&told[cls >> 5], 1u << (cls & 31)) & (1u << (cls & 31)))) {
                extern int ntdll_myos_current_process_id(void);
                char msg[128];
                snprintf(msg, sizeof(msg), "[NTDLL] system information class %u is missing here: %u zero bytes given (pid %d)\n", (unsigned)cls,
                         (unsigned)SystemInformationLength, ntdll_myos_current_process_id());
                myos_print(msg);
            }
            {
                /* the length Windows wants to have for it, where that is always the same one: { class, length, 1 = "buffer too small" instead of
                 * "wrong length", 2 = for each processor, 4 = exactly this length } */
                static const struct { unsigned short cls, len, kind; } known[] = {
                    { 7, 24, 4 }, { 21, 64, 0 }, { 24, 20, 4 }, { 33, 16, 0 }, { 36, 48, 0 }, { 42, 48, 2 }, { 43, 24, 0 }, { 50, 8, 4 },
                    { 59, 4, 4 }, { 61, 80, 2 }, { 65, 4, 0 }, { 70, 4, 4 }, { 80, 176, 0 }, { 81, 64, 0 }, { 83, 8, 3 }, { 86, 40, 0 }, { 87, 8, 4 },
                    { 92, 40, 4 }, { 98, 64, 1 }, { 99, 60, 1 }, { 100, 56, 0 }, { 108, 8, 3 }, { 112, 16, 1 }, { 114, 64, 4 }, { 115, 8, 0 },
                    { 116, 40, 1 }, { 117, 1096, 4 }, { 119, 64, 0 }, { 120, 64, 0 }, { 122, 8, 4 }, { 123, 32, 4 }, { 126, 32, 4 }, { 134, 32, 4 },
                    { 136, 48, 4 }, { 137, 48, 4 }, { 138, 176, 1 }, { 141, 72, 6 }, { 143, 24, 0 }, { 145, 2, 0 }, { 147, 1, 4 }, { 151, 4, 0 },
                    { 153, 32, 0 }, { 154, 32, 0 }, { 156, 128, 4 }, { 157, 24, 0 }, { 158, 1, 0 }, { 163, 1, 0 }, { 164, 32, 4 }, { 165, 16, 4 },
                    { 166, 8, 0 }, { 171, 460, 0 }, { 182, 56, 4 }, { 184, 24, 4 }, { 192, 32, 0 }, { 193, 8, 1 }, { 195, 8, 0 }, { 196, 4, 0 },
                    { 197, 8, 0 }, { 200, 64, 1 }, { 201, 8, 0 }, { 202, 1, 4 }, { 206, 8, 4 }, { 207, 4, 4 }, { 213, 8, 0 }, { 216, 32, 4 },
                    { 221, 4, 4 }, { 227, 1, 4 }, { 236, 4, 4 }, { 243, 16, 0 }, { 250, 16, 0 }, { 253, 12, 0 } };
                for (i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
                    ULONG need = known[i].len;
                    if (known[i].cls != cls) continue;
                    if (known[i].kind & 2) need *= ntdll_myos_cpu_count();
                    if (ReturnLength) *ReturnLength = need;
                    if ((known[i].kind & 4) && SystemInformationLength != need) return STATUS_INFO_LENGTH_MISMATCH;
                    if (SystemInformationLength < need) return (known[i].kind & 1) ? STATUS_BUFFER_TOO_SMALL : STATUS_INFO_LENGTH_MISMATCH;
                    if (!SystemInformation) return STATUS_ACCESS_VIOLATION;
                    memset(SystemInformation, 0, need);
                    return STATUS_SUCCESS;
                }
            }
            if (SystemInformation && SystemInformationLength > 0)
                memset(SystemInformation, 0, SystemInformationLength);
            if (ReturnLength) *ReturnLength = SystemInformationLength;
            return STATUS_SUCCESS;
        }
    }
}

NTSTATUS __stdcall NtSetSystemInformation(
    SYSTEM_INFORMATION_CLASS SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength)
{
    DBG_ENTER("NTDLL", "NtSetSystemInformation");
    DBG_ARG_UINT("SystemInformationClass", SystemInformationClass);
    DBG_SEP(); DBG_ARG_HEX("SystemInformation", SystemInformation);
    DBG_SEP(); DBG_ARG_UINT("SystemInformationLength", SystemInformationLength);
    DBG_END_ARGS();

    if (!SystemInformation && SystemInformationLength)
        return STATUS_ACCESS_VIOLATION;

    switch (SystemInformationClass) {
        case (SYSTEM_INFORMATION_CLASS)9: {  /* SystemFlagsInformation */
            if (SystemInformationLength < sizeof(ULONG))
                return STATUS_INFO_LENGTH_MISMATCH;
            g_system_flags_information = *(ULONG *)SystemInformation;
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)28: {  /* SystemTimeAdjustmentInformation */
            SYSTEM_TIME_ADJUSTMENT_INFORMATION_NPF *info;

            if (SystemInformationLength < sizeof(*info))
                return STATUS_INFO_LENGTH_MISMATCH;
            info = (SYSTEM_TIME_ADJUSTMENT_INFORMATION_NPF *)SystemInformation;
            g_system_time_adjustment.TimeAdjustment = info->TimeAdjustment;
            g_system_time_adjustment.TimeIncrement = info->TimeIncrement;
            g_system_time_adjustment.Enable = info->Enable ? 1 : 0;
            return STATUS_SUCCESS;
        }

        case (SYSTEM_INFORMATION_CLASS)35: /* SystemKernelDebuggerInformation */
        case (SYSTEM_INFORMATION_CLASS)37: /* SystemRegistryQuotaInformation */
            return STATUS_NOT_SUPPORTED;

        default:
            return STATUS_NOT_IMPLEMENTED;
    }
}

/* --------------------------------------------------------------------------
 * NtQueryPerformanceCounter — High-resolution timer
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtQueryPerformanceCounter(
    PLARGE_INTEGER PerformanceCounter,
    PLARGE_INTEGER PerformanceFrequency)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryPerformanceCounter"); DBG_ARG_HEX("PerformanceCounter", PerformanceCounter); DBG_SEP(); DBG_ARG_HEX("PerformanceFrequency", PerformanceFrequency); DBG_END_ARGS();
    if (!PerformanceCounter) return STATUS_INVALID_PARAMETER;

    /* the TSC with the kernel's calibration: 100-ns resolution.  The KUSER interrupt time moves once per tick (1 ms),
       so a KeStallExecutionProcessor(1) - a busy loop on this counter - took up to a millisecond, and Windows kernel
       drivers' polling loops (Intel's display driver: thousands of 1-us stalls in a mode set) took seconds */
    uint64_t qpc_100ns;
    {
        volatile uint8_t *page = (volatile uint8_t *)(uintptr_t)MYOS_KUSER_SHARED_DATA_BASE;
        uint64_t per_us = *(volatile uint64_t *)(page + MYOS_KUSER_TSC_PER_US);
        if (per_us) {
            qpc_100ns = myos_monotonic_100ns();
            if (!qpc_100ns) {
                uint64_t d = myos_arch_cycles() - *(volatile uint64_t *)(page + MYOS_KUSER_BOOT_TSC);
                qpc_100ns = d / per_us * 10ULL + (d % per_us) * 10ULL / per_us;
            }
            /* Windows' counter never runs backwards, also between CPUs.  The kernel sets the APs' TSCs to the
               BSP's at boot, but some 100 cycles of difference remain (ThinkPad E14 G5: one 100-ns tick back now
               and then).  A value just below the last one this process handed out (< 1 ms) is raised to it;
               a larger step back is a real clock change and passes. */
            {
                static volatile uint64_t qpc_last;
                for (;;) {
                    uint64_t last = qpc_last;
                    if (qpc_100ns < last && last - qpc_100ns < 10000ULL) { qpc_100ns = last; break; }
                    if (qpc_100ns <= last) break;                          /* a big step back: passes */
                    if (__sync_bool_compare_and_swap(&qpc_last, last, qpc_100ns)) break;
                }
            }
        } else {
            qpc_100ns = myos_read_kuser_time_100ns(MYOS_KUSER_INTERRUPT_TIME);
            if (!qpc_100ns) qpc_100ns = myos_timer_get_monotonic_us() * 10ULL;
        }
    }
    PerformanceCounter->QuadPart = (int64_t)qpc_100ns;

    if (PerformanceFrequency) {
        PerformanceFrequency->QuadPart = MYOS_QPC_FREQUENCY;
    }

    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtQuerySystemTime / NtSetSystemTime
 * -------------------------------------------------------------------------- */
NTSTATUS __stdcall NtQuerySystemTime(PLARGE_INTEGER SystemTime)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQuerySystemTime"); DBG_ARG_HEX("SystemTime", SystemTime); DBG_END_ARGS();
    if (!SystemTime) return STATUS_INVALID_PARAMETER;

    /* The kernel timer keeps the RTC-based wall clock (100ns since 1601) in
     * KUSER_SHARED_DATA.SystemTime; read it with the seqlock protocol. */
    uint64_t now = myos_read_kuser_time_100ns(MYOS_KUSER_SYSTEM_TIME);
    if (!now) {
        /* Shared page not populated (very early boot): fall back to the RTC. */
        myos_rtc_time_t rtc;
        if (myos_rtc_read(&rtc) == 0 && rtc.year >= 1601) {
            static const int mdays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            int64_t days = 0;
            for (int y = 1601; y < rtc.year; y++)
                days += 365 + (((y % 4 == 0 && y % 100 != 0) || (y % 400 == 0)) ? 1 : 0);
            for (int m = 1; m < rtc.month && m <= 12; m++) {
                days += mdays[m];
                if (m == 2 && ((rtc.year % 4 == 0 && rtc.year % 100 != 0) || (rtc.year % 400 == 0))) days++;
            }
            days += (rtc.day ? rtc.day : 1) - 1;
            now = (uint64_t)((days * 86400LL + rtc.hours * 3600LL + rtc.minutes * 60LL + rtc.seconds) * 10000000LL);
        } else {
            now = myos_timer_get_monotonic_us() * 10ULL + 116444736000000000ULL;
        }
    }
    SystemTime->QuadPart = (int64_t)now;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetSystemTime(PLARGE_INTEGER SystemTime, PLARGE_INTEGER PreviousTime)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetSystemTime"); DBG_ARG_HEX("SystemTime", SystemTime); DBG_SEP(); DBG_ARG_HEX("PreviousTime", PreviousTime); DBG_END_ARGS();
    (void)SystemTime;
    if (PreviousTime) NtQuerySystemTime(PreviousTime);
    return STATUS_PRIVILEGE_NOT_HELD; /* Cannot set time */
}

/* --------------------------------------------------------------------------
 * NtDuplicateObject — Duplicate a handle
 * -------------------------------------------------------------------------- */
#ifndef DUPLICATE_CLOSE_SOURCE
#define DUPLICATE_CLOSE_SOURCE 0x00000001
#endif

/* A section handle and its read-only alias (+ 4) name the same kernel mapping; the kernel keeps one reference per handle and has to know which
 * kind of handle one belongs to, or a close takes the other one's (kernel/fmapping.c pick_ref). */
static int section_ref_access(int readonly)
{
    return readonly ? (MYOS_FMAP_ACC_R | MYOS_FMAP_ALIAS) : (MYOS_FMAP_ACC_R | MYOS_FMAP_ACC_W);
}

int ntdll_section_ref_close(int id, int readonly)
{
    if (readonly && myos_fmap_transfer_ref(id, -1, 0, MYOS_FMAP_ACC_R, MYOS_FMAP_ACC_R) >= 0) return 0;     /* the alias' own reference goes */
    return myos_close_file_mapping(id);
}

static NTSTATUS duplicate_object_internal_impl(
    HANDLE SourceProcessHandle,
    HANDLE SourceHandle,
    HANDLE TargetProcessHandle,
    HANDLE *TargetHandle,
    ACCESS_MASK DesiredAccess,
    ULONG HandleAttributes,
    ULONG Options);

#ifndef MYOS_DUP_TRACE
#define MYOS_DUP_TRACE 0   /* trace every cross-process DuplicateHandle on serial */
#endif

static NTSTATUS duplicate_object_internal(
    HANDLE SourceProcessHandle,
    HANDLE SourceHandle,
    HANDLE TargetProcessHandle,
    HANDLE *TargetHandle,
    ACCESS_MASK DesiredAccess,
    ULONG HandleAttributes,
    ULONG Options)
{
    NTSTATUS status = duplicate_object_internal_impl(SourceProcessHandle, SourceHandle,
                                                     TargetProcessHandle, TargetHandle,
                                                     DesiredAccess, HandleAttributes, Options);
#if MYOS_DUP_TRACE
    {
        extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
        extern int ntdll_myos_current_process_id(void);
        int self = ntdll_myos_current_process_id();
        int spid = 0, tpid = 0;
        int sres = ntdll_myos_resolve_process_handle(SourceProcessHandle, &spid);
        int tres = ntdll_myos_resolve_process_handle(TargetProcessHandle, &tpid);
        if ((sres && spid != self) || (tres && tpid != self) || !NT_SUCCESS(status) ||
            (intptr_t)SourceHandle < 0x10000 ||
            (intptr_t)SourceProcessHandle != -1 || (intptr_t)TargetProcessHandle != -1) {
            char line[200];
            _snprintf(line, sizeof(line),
                      "[NTDLL-DUP] pid=%d src=%p(sp=%p:%d/%d) tgt(tp=%p:%d/%d) opt=%lx acc=%lx -> %p st=%lx\n",
                      self, SourceHandle, SourceProcessHandle, sres, spid,
                      TargetProcessHandle, tres, tpid, (unsigned long)Options,
                      (unsigned long)DesiredAccess,
                      (TargetHandle && NT_SUCCESS(status)) ? *TargetHandle : (HANDLE)0,
                      (unsigned long)status);
            myos_print(line);
            if (!NT_SUCCESS(status)) {
                extern void myos_log_backtrace_here(void);
                myos_log_backtrace_here();
            }
        }
    }
#endif
    return status;
}

static NTSTATUS duplicate_object_internal_impl(
    HANDLE SourceProcessHandle,
    HANDLE SourceHandle,
    HANDLE TargetProcessHandle,
    HANDLE *TargetHandle,
    ACCESS_MASK DesiredAccess,
    ULONG HandleAttributes,
    ULONG Options)
{
    HANDLE original_source = SourceHandle;
    int fd;
    int cross_pid = 0;      /* != 0: duplicate INTO that other process */

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDuplicateObject");
    DBG_ARG_HEX("SourceProcessHandle", SourceProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("SourceHandle", SourceHandle);
    DBG_SEP(); DBG_ARG_HEX("TargetProcessHandle", TargetProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("TargetHandle", TargetHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("HandleAttributes", HandleAttributes);
    DBG_SEP(); DBG_ARG_UINT("Options", Options);
    DBG_END_ARGS();
    (void)SourceProcessHandle;
    (void)DesiredAccess; (void)HandleAttributes; (void)Options;

    if (!TargetHandle) return STATUS_INVALID_PARAMETER;
    {   /* both process handles must name a process: a source process that did not resolve was taken
         * for "this process" (and DUPLICATE_CLOSE_SOURCE then closed in the caller) */
        extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
        int p = 0;
        if (!ntdll_myos_resolve_process_handle(SourceProcessHandle, &p) || p <= 0) return STATUS_INVALID_HANDLE;
        p = 0;
        if (!ntdll_myos_resolve_process_handle(TargetProcessHandle, &p) || p <= 0) return STATUS_INVALID_HANDLE;
    }
    {
        extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
        extern int ntdll_myos_current_process_id(void);
        int target_pid = 0;
        int src_pid = 0;
        if (ntdll_myos_resolve_process_handle(TargetProcessHandle, &target_pid) &&
            target_pid > 0 && target_pid != ntdll_myos_current_process_id())
            cross_pid = target_pid;

        if (ntdll_job_handle_in_range(SourceHandle) &&
            (cross_pid || (ntdll_myos_resolve_process_handle(SourceProcessHandle, &src_pid) &&
                           src_pid != ntdll_myos_current_process_id())))
            return STATUS_NOT_SUPPORTED;

        /* Foreign SOURCE process (Chromium IPC: the privileged parent pulls
         * the handles a content process attached to a message with
         * DuplicateHandle(child_process, child_handle, self, ...)).  File
         * descriptors and kernel handles are per process, so the copy has to
         * be made from the source's table.  Server (win32srv) handles and
         * section ids are global and need no special treatment. */
#ifndef MYOS_DUP_FROM_FOREIGN
#define MYOS_DUP_FROM_FOREIGN 1   /* bisect: foreign-source DuplicateHandle support */
#endif
        if (MYOS_DUP_FROM_FOREIGN &&
            ntdll_myos_resolve_process_handle(SourceProcessHandle, &src_pid) &&
            src_pid > 0 && src_pid != ntdll_myos_current_process_id()) {
            intptr_t sv = (intptr_t)SourceHandle;
            int src_fd = ntdll_get_fd_from_handle(SourceHandle);
            if (src_fd >= 0) {
                int dup = myos_file_dup_from_process((uint32_t)src_pid, src_fd);
                if (dup < 0) {
                    char line[96];
                    _snprintf(line, sizeof(line), "[NTDLL-DUP] file fd=%d <- pid=%d FAILED\n", src_fd, src_pid);
                    myos_print(line);
                    return STATUS_INVALID_HANDLE;
                }
                if (cross_pid) {
                    /* source and target both foreign: hop through the caller */
                    int dup2 = myos_file_dup_to_process(dup, (uint32_t)cross_pid);
                    myos_fclose(dup);
                    if (dup2 < 0) return STATUS_INVALID_HANDLE;
                    dup = dup2;
                }
                *TargetHandle = ntdll_wrap_fd_handle(dup);
                return STATUS_SUCCESS;
            }
            if (sv > 0 && sv < (intptr_t)MYOS_NTH_KERNEL_END /* kernel handle table (A4 step 2) */) {
                int dup = myos_handle_dup_from_process((uint32_t)src_pid, (int)sv);
                if (dup < 0) {
                    char line[96];
                    _snprintf(line, sizeof(line), "[NTDLL-DUP] handle=%d <- pid=%d FAILED\n", (int)sv, src_pid);
                    myos_print(line);
                    return STATUS_INVALID_HANDLE;
                }
                if (cross_pid) {
                    int dup2 = myos_handle_dup_to_process(dup, (uint32_t)cross_pid);
                    myos_handle_close(dup);
                    if (dup2 < 0) return STATUS_INVALID_HANDLE;
                    dup = dup2;
                }
                *TargetHandle = (HANDLE)(intptr_t)dup;
                return STATUS_SUCCESS;
            }
            /* other kinds (sections, server handles, ...) are process independent */
        }
    }
    {   /* a symbolic link of this process (ntdll_myos_stubs.c): into another process = a kernel
         * reference there (Cygwin's exec stub hands the new program its "winpid.<PID>" link this way
         * right before it exits), in this process = a second handle */
        extern int ntdll_objdir_duplicate_handle(HANDLE handle, int target_pid, HANDLE *out, NTSTATUS *st);
        extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
        extern int ntdll_myos_current_process_id(void);
        int spid = 0;
        NTSTATUS st;
        if (!(ntdll_myos_resolve_process_handle(SourceProcessHandle, &spid) && spid > 0 &&
              spid != ntdll_myos_current_process_id()) &&
            ntdll_objdir_duplicate_handle(SourceHandle, cross_pid, TargetHandle, &st))
            return st;
    }
    {   /* a socket (ntdll_myos_afd.c table): one more handle = one more kernel reference.
         * Win32-OpenSSH duplicates the accepted socket (WSADuplicateSocketW to its own pid =
         * DuplicateHandle) before it hands it to sshd-session.exe; this failed, Wine's
         * WS_DuplicateSocket ignored it and WSASocketW returned socket 0. */
        extern int ntdll_afd_is_handle(HANDLE h);
        extern NTSTATUS ntdll_afd_duplicate(HANDLE h, HANDLE *out, int inherit);
        if (ntdll_afd_is_handle(SourceHandle)) {
            if (cross_pid) {
                static int afd_cross_logs;
                if (afd_cross_logs++ < 8) {
                    char line[120];
                    _snprintf(line, sizeof(line), "[NTDLL-DUP] socket %p into pid %d: not supported (inherit it instead)\n",
                              SourceHandle, cross_pid);
                    myos_print(line);
                }
                return STATUS_NOT_SUPPORTED;
            }
            return ntdll_afd_duplicate(SourceHandle, TargetHandle, (HandleAttributes & OBJ_INHERIT) != 0);
        }
    }
    fd = ntdll_get_fd_from_handle(SourceHandle);
    if (fd >= 0) {
        /* File descriptors live in their own table (not the unified handle
         * table), so duplicate them through the fileio dup path.  With a
         * foreign target process (Chromium IPC attaches file handles to
         * messages via DuplicateHandle(target)) the copy must land in the
         * target's table; the fd number returned is valid there and the
         * 0x400+fd wrapping is the same in every process.  Before this the
         * copy always went into the caller, the child received a dangling
         * value and died with IPDL "File handle not found in message". */
        extern int ntdll_file_dup_allowed(int src_fd, ACCESS_MASK desired_access, ULONG options);
        extern void ntdll_file_dup_track(int src_fd, int dst_fd, ACCESS_MASK desired_access, ULONG options);
        int dup;
        if (!ntdll_file_dup_allowed(fd, DesiredAccess, Options)) return STATUS_ACCESS_DENIED;
        dup = myos_file_dup_to_process(fd, cross_pid ? (uint32_t)cross_pid : myos_get_pid());
        if (!cross_pid && dup >= 0) ntdll_file_dup_track(fd, dup, DesiredAccess, Options);
        if (dup < 0) {
            extern void ntdll_fd_close_dump(int fd);
            char line[160];
            _snprintf(line, sizeof(line), "[NTDLL-DUP] file fd=%d -> pid=%d FAILED (tid=%lu handle=%p caller=%p)\n", fd,
                      cross_pid ? cross_pid : (int)myos_get_pid(), (unsigned long)myos_thread_self(),
                      original_source, __builtin_return_address(0));
            myos_print(line);
            ntdll_fd_close_dump(fd);
            return STATUS_INVALID_HANDLE;
        }
        *TargetHandle = ntdll_wrap_fd_handle(dup);
        if (!cross_pid) ntdll_myos_copy_handle_security(original_source, *TargetHandle);
        return STATUS_SUCCESS;
    }
    {
        extern int ntdll_registry_handle_in_range(HANDLE handle);
        extern NTSTATUS ntdll_registry_duplicate_handle(HANDLE handle, HANDLE *out);
        if (ntdll_registry_handle_in_range(SourceHandle))
            return ntdll_registry_duplicate_handle(SourceHandle, TargetHandle);
    }
    {
        /* Section handles encode the kernel mapping id (ntdll_myos_handles.h: 0x40000 + (id << 3),
         * + 4 = read-only alias).  A duplicate is one more kernel reference;
         * the same handle value comes back and each copy is closed once.
         * Firefox: SharedMemory::CloneReadOnly does DuplicateHandle with
         * GENERIC_READ|FILE_MAP_READ on every startup and asserts on failure. */
        int sec_id = myos_nth_section_id(SourceHandle);
        int src_ro = myos_nth_section_readonly(SourceHandle);
        if (sec_id >= 0) {
            extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
            extern int ntdll_myos_current_process_id(void);
            int id = sec_id;
            int target_pid = 0;
            /* The duplicate is read-only when the source already is, or when
             * the caller asks for an access mask without write rights
             * (Firefox: SharedMemory::CloneReadOnly, DuplicateHandle with
             * GENERIC_READ|FILE_MAP_READ). DUPLICATE_SAME_ACCESS keeps it. */
            int readonly = src_ro ||
                           (!(Options & 0x2 /* DUPLICATE_SAME_ACCESS */) &&
                            !(DesiredAccess & (0x2 /* SECTION_MAP_WRITE */ | 0x40000000 /* GENERIC_WRITE */ |
                                               0x10000000 /* GENERIC_ALL */ | 0x000F0000 /* STANDARD_RIGHTS_ALL incl. WRITE_DAC */)));
            /* More access than the source has is refused, as Windows does.
             * Chromium tells a read-only shared memory handle from a writable
             * one by exactly this: DuplicateHandle(FILE_MAP_WRITE) must fail
             * on the read-only one (PlatformSharedMemoryRegion::Take CHECKs
             * it - every Chrome process stopped there). */
            if (src_ro && !(Options & 0x2 /* DUPLICATE_SAME_ACCESS */) &&
                (DesiredAccess & (0x2 /* SECTION_MAP_WRITE */ | 0x40000000 /* GENERIC_WRITE */ | 0x10000000 /* GENERIC_ALL */)))
                return STATUS_ACCESS_DENIED;
            HANDLE result = (HANDLE)myos_nth_section(id, readonly);
            int src_pid = 0, pulled = 0;
            /* A foreign SOURCE process (Chromium's broker pulls the sections its children attached to
             * a message: DuplicateHandle(child_process, h, ...)): the reference comes from that
             * process's - the kernel checks that it holds one and that we may reach it.  Mapping ids
             * are global, but since 2026-11-23 a process reaches a mapping only through a reference
             * of its own. */
            if (ntdll_myos_resolve_process_handle(SourceProcessHandle, &src_pid) &&
                src_pid > 0 && src_pid != ntdll_myos_current_process_id()) {
                if (Options & DUPLICATE_CLOSE_SOURCE) {
                    int from = (int)(intptr_t)SourceProcessHandle;
                    int to = (int)(intptr_t)TargetProcessHandle;
                    int granted;
                    if (!TargetProcessHandle) return STATUS_INVALID_HANDLE;
                    granted = myos_fmap_transfer_ref(id, from, to, src_ro ? MYOS_FMAP_ACC_R : (MYOS_FMAP_ACC_R | MYOS_FMAP_ACC_W),
                            readonly ? MYOS_FMAP_ACC_R : (MYOS_FMAP_ACC_R | MYOS_FMAP_ACC_W));
                    if (granted < 0) return STATUS_INVALID_HANDLE;
                    *TargetHandle = (HANDLE)myos_nth_section(id, !(granted & MYOS_FMAP_ACC_W));
                    return STATUS_SUCCESS;
                }
                if (myos_fmap_dup_from((unsigned int)src_pid, id, section_ref_access(readonly)) < 0) {
                    char line[128];
                    _snprintf(line, sizeof(line), "[NTDLL-SECTION] dup id=%d <- pid=%d refused\n", id, src_pid);
                    myos_print(line);
                    return STATUS_INVALID_HANDLE;
                }
                pulled = 1;
            }
            if (ntdll_myos_resolve_process_handle(TargetProcessHandle, &target_pid) &&
                target_pid > 0 && target_pid != ntdll_myos_current_process_id()) {
                /* Duplicate INTO another process (Chromium IPC hands shared
                 * memory to content processes this way): add the mapping
                 * reference for the target; the id is global, so the same
                 * handle value is valid there. */
                {
                    /* a read-only handle gives the target read access only: the kernel maps its views
                     * copy-on-write (Chromium's CloneReadOnly memory is writable for its creator only) */
                    int rc = myos_fmap_inherit_ex(id, (unsigned int)target_pid, section_ref_access(readonly));
                    char line[128];
                    _snprintf(line, sizeof(line), "[NTDLL-SECTION] dup id=%d -> pid=%d readonly=%d rc=%d%s\n", id, target_pid, readonly, rc,
                              pulled ? " (pulled)" : "");
                    myos_print(line);
                    if (pulled) ntdll_section_ref_close(id, readonly);     /* our copy only passed through */
                    if (rc < 0) return STATUS_INVALID_HANDLE;
                }
                *TargetHandle = result;
                return STATUS_SUCCESS;
            }
            if (TargetProcessHandle && TargetProcessHandle != (HANDLE)(intptr_t)-1 &&
                !(target_pid > 0 && target_pid == ntdll_myos_current_process_id())) {
                static int unresolved_logged;
                if (unresolved_logged < 20) {
                    char line[160];
                    unresolved_logged++;
                    _snprintf(line, sizeof(line), "[NTDLL-SECTION] dup id=%d target proc handle %p did not resolve (pid=%d) - duplicated locally\n",
                              id, TargetProcessHandle, target_pid);
                    myos_print(line);
                }
            }
            if (!pulled && myos_fmap_dup_ex(id, section_ref_access(readonly)) < 0)
                return STATUS_INVALID_HANDLE;
            *TargetHandle = result;
            return STATUS_SUCCESS;
        }
    }
    SourceHandle = normalize_object_handle(SourceHandle);
    if (myos_nth_winobj_index(SourceHandle) >= 0) {
        /* window station / desktop: WIN32SRV makes the second handle, for this process or the
         * target (the numbers are the server's; a sandbox broker hands both to its child) */
        uint32_t dup = 0, st = WSR_STATUS_FAILED;
        if (win32srv_winobj_dup((uint32_t)(uintptr_t)myos_nth_canon(SourceHandle), (uint32_t)cross_pid, &dup, &st) < 0 ||
            st != WSR_STATUS_SUCCESS || !dup) {
            char line[128];
            _snprintf(line, sizeof(line), "[NTDLL-DUP] window station / desktop handle %p -> pid=%d failed (status 0x%x)\n",
                      SourceHandle, cross_pid, (unsigned)st);
            myos_print(line);
            return st == WSR_STATUS_ACCESS_DENIED ? STATUS_ACCESS_DENIED : STATUS_INVALID_HANDLE;
        }
        *TargetHandle = (HANDLE)(uintptr_t)dup;
        return STATUS_SUCCESS;
    }
    if (cross_pid) {
        extern int ntdll_dir_duplicate_to_process(HANDLE handle, int target_pid, HANDLE *out);
        if (ntdll_dir_duplicate_to_process(SourceHandle, cross_pid, TargetHandle))
            return *TargetHandle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    } else {
        extern int ntdll_dir_duplicate_handle(HANDLE handle, ACCESS_MASK desired_access, ULONG options, HANDLE *out);
        extern int ntdll_iocp_duplicate_handle(HANDLE handle, HANDLE *out);
        if (ntdll_dir_duplicate_handle(SourceHandle, DesiredAccess, Options, TargetHandle) ||
            ntdll_iocp_duplicate_handle(SourceHandle, TargetHandle)) {
            if (!*TargetHandle) return STATUS_INSUFFICIENT_RESOURCES;
            ntdll_myos_copy_handle_security(original_source, *TargetHandle);
            return STATUS_SUCCESS;
        }
    }
    if (cross_pid && !is_srv_object_handle(SourceHandle) &&
        !ntdll_timer_is_handle(SourceHandle) && !ntdll_job_is_handle(SourceHandle) &&
        !ntdll_debug_is_handle(SourceHandle) && !ntdll_transaction_is_handle(SourceHandle) &&
        !ntdll_wait_packet_handle_in_range(SourceHandle) && !ntdll_lpc_handle_in_range(SourceHandle)) {
        /* Kernel object (event, pipe, named pipe, mutex, ...): copy into the
         * target's handle table.  Handle numbers are per process, so the
         * value returned by the kernel is the one valid in the target. */
        int dup = myos_handle_dup_to_process((int)(intptr_t)SourceHandle | (HandleAttributes & OBJ_INHERIT ? MYOS_HANDLE_DUP_INHERIT : 0),
                                             (uint32_t)cross_pid);
        if (dup < 0) {
            char line[96];
            _snprintf(line, sizeof(line), "[NTDLL-DUP] handle=%d -> pid=%d FAILED\n",
                      (int)(intptr_t)SourceHandle, cross_pid);
            myos_print(line);
            return STATUS_INVALID_HANDLE;
        }
        *TargetHandle = (HANDLE)(intptr_t)dup;
        return STATUS_SUCCESS;
    }
    if (cross_pid) {
        char line[96];
        _snprintf(line, sizeof(line), "[NTDLL-DUP] cross-process dup of handle=%p kind unsupported (pid=%d)\n",
                  SourceHandle, cross_pid);
        myos_print(line);
    }
    if (is_srv_object_handle(SourceHandle)) {
        NTSTATUS status = ntdll_win32srv_duplicate_handle(SourceHandle, TargetHandle);
        if (!NT_SUCCESS(status)) return status;
        if (ntdll_sync_duplicate_named_handle(SourceHandle, *TargetHandle) < 0)
            return STATUS_INVALID_HANDLE;
        ntdll_myos_copy_handle_security(original_source, *TargetHandle);
        return status;
    }

    if (ntdll_timer_is_handle(SourceHandle)) {
        NTSTATUS status = ntdll_timer_duplicate_handle(SourceHandle, TargetHandle);
        if (NT_SUCCESS(status)) ntdll_myos_copy_handle_security(original_source, *TargetHandle);
        return status;
    }

    if (ntdll_job_is_handle(SourceHandle)) {
        NTSTATUS status = ntdll_job_duplicate_handle(SourceHandle, TargetHandle, (HandleAttributes & OBJ_INHERIT) != 0);
        if (NT_SUCCESS(status)) ntdll_myos_copy_handle_security(SourceHandle, *TargetHandle);
        return status;
    }
    if (ntdll_debug_is_handle(SourceHandle)) {
        NTSTATUS status = ntdll_debug_duplicate_handle(SourceHandle, TargetHandle);
        if (NT_SUCCESS(status)) ntdll_myos_copy_handle_security(SourceHandle, *TargetHandle);
        return status;
    }
    if (ntdll_transaction_is_handle(SourceHandle)) {
        NTSTATUS status = ntdll_transaction_duplicate_handle(SourceHandle, TargetHandle);
        if (NT_SUCCESS(status)) ntdll_myos_copy_handle_security(SourceHandle, *TargetHandle);
        return status;
    }
    if (ntdll_wait_packet_handle_in_range(SourceHandle)) {
        NTSTATUS status = ntdll_wait_packet_duplicate_handle(SourceHandle, TargetHandle);
        if (NT_SUCCESS(status)) ntdll_myos_copy_handle_security(SourceHandle, *TargetHandle);
        return status;
    }
    if (ntdll_lpc_handle_in_range(SourceHandle)) {
        NTSTATUS status = ntdll_lpc_duplicate_handle(SourceHandle, TargetHandle);
        if (NT_SUCCESS(status)) ntdll_myos_copy_handle_security(SourceHandle, *TargetHandle);
        return status;
    }

    int src = (int)(intptr_t)SourceHandle;
    int dup;
    dup = myos_handle_dup(src);
    if (dup < 0) return STATUS_INVALID_HANDLE;
    {
        extern int ntdll_sync_is_wrapped_handle(int h);
        extern void ntdll_sync_mark_wrapped_handle(int h, int on);
        if (ntdll_sync_is_wrapped_handle(src)) ntdll_sync_mark_wrapped_handle(dup, 1);
    }
    ntdll_handle_note_thread((HANDLE)(intptr_t)dup, ntdll_handle_is_thread((HANDLE)(intptr_t)src));

    *TargetHandle = (HANDLE)(intptr_t)dup;
    if (!(Options & 2u /* DUPLICATE_SAME_ACCESS */) && myos_handle_get_type(dup) == MYOS_HANDLE_TYPE_TASK) {
        extern BOOL ntdll_myos_restrict_process_vm(HANDLE handle, ACCESS_MASK desired);
        if (!ntdll_myos_restrict_process_vm(*TargetHandle, DesiredAccess)) {
            myos_handle_close(dup);
            *TargetHandle = NULL;
            return STATUS_INVALID_HANDLE;
        }
    }
    if (ntdll_sync_duplicate_named_handle(SourceHandle, *TargetHandle) < 0) {
        myos_handle_close(dup);
        return STATUS_INVALID_HANDLE;
    }
    ntdll_myos_copy_handle_security(original_source, *TargetHandle);
    return STATUS_SUCCESS;
}

extern void ntdll_myos_register_thread_handle(int tid);

/* DUPLICATE_CLOSE_SOURCE: the handle goes away in the process it came from.
 * With a foreign source (Chromium's broker pulls handles out of its child
 * processes this way) that is NOT the caller: closing the number here killed
 * an unrelated handle of the caller that happened to have the same value -
 * the browser lost an event and stopped in a failed wait.  Handle-table
 * objects are closed in the source through the kernel. A foreign section has
 * already moved under the mapping lock. Foreign file handles live until close or exit. */
static NTSTATUS duplicate_close_source(HANDLE source_process, HANDLE source)
{
    extern NTSTATUS __stdcall NtClose(HANDLE);
    extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
    extern int ntdll_myos_current_process_id(void);
    int pid = 0;
    intptr_t v = (intptr_t)source;

    /* a source process handle that does not resolve closes nothing (it closed the number in the
     * caller - an unrelated handle of the caller with the same value) */
    if (!ntdll_myos_resolve_process_handle(source_process, &pid) || pid <= 0)
        return STATUS_INVALID_HANDLE;
    if (pid == ntdll_myos_current_process_id())
        return NtClose(source);
    if (v > 0 && v < (intptr_t)MYOS_NTH_KERNEL_END /* kernel handle table (A4 step 2) */)
        myos_handle_close_in_process((uint32_t)pid, (int)v);
    return STATUS_SUCCESS;
}

/* NtDuplicateObject with the option/attribute handling Wine's server does:
 * OBJ_INHERIT marks the new handle inheritable and DUPLICATE_CLOSE_SOURCE
 * closes the source handle (both are used by kernelbase DuplicateHandle for
 * std-handle inheritance and ConvertToGlobalHandle-style code). */
NTSTATUS __stdcall NtDuplicateObject(
    HANDLE SourceProcessHandle,
    HANDLE SourceHandle,
    HANDLE TargetProcessHandle,
    HANDLE *TargetHandle,
    ACCESS_MASK DesiredAccess,
    ULONG HandleAttributes,
    ULONG Options)
{
    if (TargetHandle) *TargetHandle = 0;
    extern NTSTATUS __stdcall NtClose(HANDLE);
    HANDLE target = NULL;
    NTSTATUS status;

    HANDLE unreturned;
    if (!TargetHandle) {
        if (Options & DUPLICATE_CLOSE_SOURCE) {
            int id = myos_nth_section_id(SourceHandle);
            if (id >= 0 && SourceProcessHandle && (intptr_t)SourceProcessHandle != -1) {
                int access = myos_nth_section_readonly(SourceHandle) ? MYOS_FMAP_ACC_R : (MYOS_FMAP_ACC_R | MYOS_FMAP_ACC_W);
                return myos_fmap_transfer_ref(id, (int)(intptr_t)SourceProcessHandle, 0, access,
                        MYOS_FMAP_ACC_R) >= 0 ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
            }
            return duplicate_close_source(SourceProcessHandle, SourceHandle);
        }
        /* No target handle: Windows makes the duplicate and does not return its value ("for
         * backward compatibility" - it lives in the target until that process ends).  Cygwin's exec
         * stub hands the new program its "winpid.<PID>" link this way right before it exits; with
         * STATUS_INVALID_PARAMETER the link died with the stub and the program was missing from
         * Cygwin's process list (Ctrl+C, kill of a process group, ps). */
        TargetHandle = &unreturned;
    }

    {   /* the NUL device's pseudo handle means the same in every process (ntdll_myos_file.c) */
        extern int ntdll_is_nul_handle(HANDLE handle);
        if (ntdll_is_nul_handle(SourceHandle)) {
            *TargetHandle = SourceHandle;
            return STATUS_SUCCESS;
        }
    }
    {   /* the console's pseudo handles (0xFFF0-0xFFF2 input/output/error, 0xFFC0 reference) name the
         * same console in every process, so a duplicate is the same value (closing one is a no-op).
         * Git for Windows' winansi_init duplicates _get_osfhandle(1) when stdout is a console: it
         * died with "DuplicateHandle failed" and then hung in its exit handler.  The pseudo-console
         * handles (console_is_handle's other ranges) keep their own lifetime: not here. */
        intptr_t v = (intptr_t)myos_nth_canon(SourceHandle);   /* tag bits (A4 step 3) */
        extern int console_is_std_pipe(HANDLE h);
        /* the redirected std pipes (0xFFE9/0xFFEA) too: libuv duplicates fds 0-2 in uv_pipe_open */
        if ((v >= (0xFFF0 << 2) && v <= (0xFFF2 << 2)) || MYOS_NTH_IS_CONSOLE_REF(v) || v == MYOS_NTH_CONSOLE_CONN || console_is_std_pipe(SourceHandle)) {
            *TargetHandle = (HANDLE)v;
            return STATUS_SUCCESS;
        }
    }

    if ((intptr_t)SourceHandle == -2 || (intptr_t)SourceHandle == -1) {
        /* Pseudo handles (GetCurrentThread / GetCurrentProcess): hand out a real
         * task handle, as Wine's server does. Common pattern for APC targets. */
        int id = ((intptr_t)SourceHandle == -2) ? myos_thread_self() : 0;
        int h;
        if (id <= 0) id = (int)myos_get_pid();
        h = myos_handle_wrap(MYOS_HANDLE_TYPE_TASK, id);
        if (h <= 0) return STATUS_INSUFFICIENT_RESOURCES;
        if ((intptr_t)SourceHandle == -2) ntdll_myos_register_thread_handle(id);
        *TargetHandle = (HANDLE)(intptr_t)h;
        if (HandleAttributes & OBJ_INHERIT) myos_handle_set_inheritable(h, 1);
        return STATUS_SUCCESS;
    }

    if ((Options & 4 /* DUPLICATE_SAME_ATTRIBUTES */) && (intptr_t)SourceProcessHandle == -1) {
        OBJECT_HANDLE_FLAG_INFORMATION_NPF flags;
        if (!NtQueryObject(SourceHandle, ObjectHandleFlagInformationClass, &flags, sizeof(flags), NULL))
            HandleAttributes = (HandleAttributes & ~(ULONG)OBJ_INHERIT) | (flags.Inherit ? OBJ_INHERIT : 0);
    }
    status = duplicate_object_internal(SourceProcessHandle, SourceHandle, TargetProcessHandle,
                                       &target, DesiredAccess, HandleAttributes, Options);
    if (!NT_SUCCESS(status)) return status;
    *TargetHandle = target;
    if ((intptr_t)SourceProcessHandle == -1 && (intptr_t)TargetProcessHandle == -1) { extern void ntdll_alpc_copied(HANDLE, HANDLE); ntdll_alpc_copied(SourceHandle, target); }

    if ((intptr_t)TargetProcessHandle == -1 && ntdll_get_fd_from_handle(target) >= 0) {
        /* a file handle of this process: its flag is ntdll's (the fd number is no kernel handle -
         * myos_handle_set_inheritable(fd) marked whichever kernel handle had that number) */
        extern void ntdll_file_inherit_note(HANDLE h, int on);
        ntdll_file_inherit_note(target, (HandleAttributes & OBJ_INHERIT) != 0);
    } else if (HandleAttributes & OBJ_INHERIT) {
        extern int ntdll_afd_is_handle(HANDLE h);
        extern int ntdll_myos_resolve_process_handle(HANDLE h, int *pid);
        extern int ntdll_myos_current_process_id(void);
        extern int ntdll_section_handle_is_valid(HANDLE h);
        extern int ntdll_section_handle_set_inherit(HANDLE h, int inherit);
        int fd = ntdll_get_fd_from_handle(target);
        int h = (fd >= 0) ? fd : (int)(intptr_t)target;
        int tp = 0;
        if (ntdll_section_handle_is_valid(target)) {
            /* a section (0x40000 + (id << 3)) is no kernel handle-table entry: its inherit flag is ntdll's
             * (Cygwin's exec passes its pinfo section as such a duplicate; without the flag the new
             * program did not inherit it and could not take its Cygwin pid over) */
            if (ntdll_myos_resolve_process_handle(TargetProcessHandle, &tp) && tp == ntdll_myos_current_process_id())
                ntdll_section_handle_set_inherit(target, 1);
        } else if (fd < 0 && h > 0 && !is_srv_object_handle(normalize_object_handle(target)) &&
            !ntdll_afd_is_handle(target) &&     /* sockets keep the flag in their table entry */
            ntdll_myos_resolve_process_handle(TargetProcessHandle, &tp) && tp == ntdll_myos_current_process_id()) {   /* elsewhere the kernel has done it */
            extern int ntdll_dir_inherit_flag(HANDLE handle, int set), ntdll_iocp_inherit_flag(HANDLE handle, int set);
            if (ntdll_dir_inherit_flag(target, 1) < 0 && ntdll_iocp_inherit_flag(target, 1) < 0)
                myos_handle_set_inheritable(h, 1);
        }
    }
    if (Options & DUPLICATE_CLOSE_SOURCE)
        duplicate_close_source(SourceProcessHandle, SourceHandle);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * NtQueryObject / NtSetInformationObject
 * -------------------------------------------------------------------------- */
/* Section handles (0x40000 + (id<<3) for id<4096, 0x10000000 + ((id-4096)<<3) for id>=4096)
 * are not kernel handle-table entries, so their HANDLE_FLAG_INHERIT lives here in an on-demand
 * chunked bitset (no fixed 4096 cap; bit = section id * 2, + 1 for the read-only alias: the "code" of a handle below).
 * NtCreateUserProcess turns the flag / an explicit handle list into references of the child. */
#define SECTION_INHERIT_CHUNK_BITS  32768u
#define SECTION_INHERIT_CHUNK_BYTES (SECTION_INHERIT_CHUNK_BITS / 8u)   /* 4 KB per chunk */
#define SECTION_INHERIT_MAX_CHUNKS  2048u                                /* two bits per section: its handle, its read-only alias */
static unsigned char *section_inherit_chunks[SECTION_INHERIT_MAX_CHUNKS];
static int section_inherit_hi_chunk = -1;

static int section_handle_index(HANDLE h)
{
    int id = myos_nth_section_id(h);
    return (id >= 0 && (uint32_t)id < MYOS_NTH_SECTION_MAX_IDS) ? id * 2 + (myos_nth_section_readonly(h) ? 1 : 0) : -1;
}

static int section_inherit_get_bit(int id)
{
    uint32_t c, b;
    unsigned char *ch;
    if (id < 0 || (uint32_t)id >= SECTION_INHERIT_MAX_CHUNKS * SECTION_INHERIT_CHUNK_BITS) return 0;
    c = (uint32_t)id / SECTION_INHERIT_CHUNK_BITS;
    b = (uint32_t)id % SECTION_INHERIT_CHUNK_BITS;
    ch = __atomic_load_n(&section_inherit_chunks[c], __ATOMIC_ACQUIRE);
    return ch ? ((ch[b >> 3] >> (b & 7u)) & 1) : 0;
}

static void section_inherit_set_bit(int id, int inherit)
{
    uint32_t c, b;
    unsigned char *ch;
    if (id < 0 || (uint32_t)id >= SECTION_INHERIT_MAX_CHUNKS * SECTION_INHERIT_CHUNK_BITS) return;
    c = (uint32_t)id / SECTION_INHERIT_CHUNK_BITS;
    b = (uint32_t)id % SECTION_INHERIT_CHUNK_BITS;
    ch = __atomic_load_n(&section_inherit_chunks[c], __ATOMIC_ACQUIRE);
    if (!ch) {
        if (!inherit) return;
        unsigned char *nb = (unsigned char *)myos_mmap(NULL, SECTION_INHERIT_CHUNK_BYTES,
                                                       MYOS_PROT_READ | MYOS_PROT_WRITE, 0);
        if (!nb) return;
        memset(nb, 0, SECTION_INHERIT_CHUNK_BYTES);
        unsigned char *expected = NULL;
        if (!__atomic_compare_exchange_n(&section_inherit_chunks[c], &expected, nb, 0,
                                         __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            myos_munmap(nb, SECTION_INHERIT_CHUNK_BYTES);
            ch = expected;
        } else {
            ch = nb;
            int hi = __atomic_load_n(&section_inherit_hi_chunk, __ATOMIC_RELAXED);
            while ((int)c > hi &&
                   !__atomic_compare_exchange_n(&section_inherit_hi_chunk, &hi, (int)c, 0,
                                                __ATOMIC_RELEASE, __ATOMIC_RELAXED)) ;
        }
    }
    if (inherit) ch[b >> 3] |= (unsigned char)(1u << (b & 7u));
    else ch[b >> 3] &= (unsigned char)~(1u << (b & 7u));
}

int ntdll_section_handle_is_valid(HANDLE h)
{
    return section_handle_index(h) >= 0;
}

int ntdll_section_handle_get_inherit(HANDLE h)
{
    int i = section_handle_index(h);
    return i < 0 ? -1 : section_inherit_get_bit(i);
}

int ntdll_section_handle_set_inherit(HANDLE h, int inherit)
{
    int i = section_handle_index(h);
    if (i < 0) return -1;
    section_inherit_set_bit(i, inherit);
    return 0;
}

int ntdll_section_handle_code(HANDLE h) { return section_handle_index(h); }

/* the reference behind one inherited handle: a read-only alias gives the child no more than reading */
int ntdll_section_inherit_code_to(int code, uint32_t child_pid)
{
    return myos_fmap_inherit_ex(code >> 1, child_pid, section_ref_access(code & 1));
}

void ntdll_section_inherit_all_to(uint32_t child_pid)
{
    int hi = __atomic_load_n(&section_inherit_hi_chunk, __ATOMIC_ACQUIRE);
    for (int c = 0; c <= hi; c++) {
        unsigned char *ch = __atomic_load_n(&section_inherit_chunks[c], __ATOMIC_ACQUIRE);
        if (!ch) continue;
        for (uint32_t byte = 0; byte < SECTION_INHERIT_CHUNK_BYTES; byte++) {
            unsigned char v = ch[byte];
            if (!v) continue;
            for (uint32_t bit = 0; bit < 8u; bit++)
                if (v & (1u << bit))
                    ntdll_section_inherit_code_to((int)((uint32_t)c * SECTION_INHERIT_CHUNK_BITS + byte * 8u + bit), child_pid);
        }
    }
}

/* The codes of the handles ntdll_section_inherit_all_to() hands to a child: "=MyOSSections=" (ntdll_myos_process.c) */
int ntdll_section_inheritable_ids(int *out, int cap)
{
    int n = 0;
    int hi = __atomic_load_n(&section_inherit_hi_chunk, __ATOMIC_ACQUIRE);
    for (int c = 0; c <= hi && n < cap; c++) {
        unsigned char *ch = __atomic_load_n(&section_inherit_chunks[c], __ATOMIC_ACQUIRE);
        if (!ch) continue;
        for (uint32_t byte = 0; byte < SECTION_INHERIT_CHUNK_BYTES && n < cap; byte++) {
            unsigned char v = ch[byte];
            if (!v) continue;
            for (uint32_t bit = 0; bit < 8u && n < cap; bit++)
                if (v & (1u << bit))
                    out[n++] = (int)((uint32_t)c * SECTION_INHERIT_CHUNK_BITS + byte * 8u + bit);
        }
    }
    return n;
}

/* The child's side (wine_src/dlls/ntdll/env.c): the sections it inherited stay inheritable - Windows
 * keeps a handle's inherit flag across inheritance, and this table starts empty in every process, so
 * a child did not hand them on (Git Bash's fork child exec'd sleep / ps without the user shared
 * region; with the file-mapping references of round 11 they could no longer map it).  spec = "code,code,..." */
void ntdll_section_inherit_install(const char *spec)
{
    while (spec && *spec) {
        int code = 0, any = 0;
        while (*spec >= '0' && *spec <= '9' && code < (int)(2 * MYOS_NTH_SECTION_MAX_IDS)) { code = code * 10 + (*spec - '0'); spec++; any = 1; }
        if (any && code >= 0 && (uint32_t)code < 2 * MYOS_NTH_SECTION_MAX_IDS) section_inherit_set_bit(code, 1);
        while (*spec && (*spec < '0' || *spec > '9')) spec++;
    }
}

/* File handles (0x4000 + fd) live in the kernel's fd table, not in the handle table, so the
 * handle-table calls do not know them: GetHandleInformation / SetHandleInformation failed with
 * "invalid handle" on every open file.  Chromium's mojo checks each handle it receives in a
 * message with GetHandleInformation - a message carrying files (the GPU process gets its shader
 * cache files that way) was rejected, the connection to the browser dropped and the GPU process
 * left, to be started again for ever.  The inherit flag is remembered per process; file
 * handles are handed to children by explicit duplication, not by this flag. */
extern int nt_handle_to_myos_dir(HANDLE handle);
static unsigned char file_handle_inherit_bits[8192 / 8];
/* sockets: ntdll_myos_afd.c */
extern int ntdll_afd_is_handle(HANDLE h);
extern int ntdll_afd_get_handle_inherit(HANDLE h, int *inherit);
extern int ntdll_afd_set_handle_inherit(HANDLE h, int inherit);

static int file_handle_flag_slot(HANDLE handle)
{
    extern int ntdll_get_fd_from_handle(HANDLE handle);
    int fd = ntdll_get_fd_from_handle(handle);
    if (fd < 0 || fd >= 8192) return -1;
    if (myos_feof(fd) < 0) return -1;      /* not an open file of this process */
    return fd;
}

/* Inheritance of file handles (0x4000 + fd): the flag per fd - SetHandleInformation, NtCreateFile /
 * NtOpenFile with OBJ_INHERIT, NtDuplicateObject; it goes when the fd is closed (numbers come back).
 * At process creation the flagged files (or the ones in an explicit handle list) are placed in the
 * child under the same numbers (myos_file_inherit). */
void ntdll_file_inherit_note(HANDLE h, int on)
{
    int slot = file_handle_flag_slot(h);
    if (slot < 0) return;
    if (on) file_handle_inherit_bits[slot >> 3] |= (unsigned char)(1u << (slot & 7));
    else file_handle_inherit_bits[slot >> 3] &= (unsigned char)~(1u << (slot & 7));
}

void ntdll_file_inherit_forget_fd(int fd)
{
    if (fd >= 0 && fd < 8192) file_handle_inherit_bits[fd >> 3] &= (unsigned char)~(1u << (fd & 7));
}

void ntdll_file_inherit_to(uint32_t child_pid, const int *list, int n)
{
    int fds[256], k = 0;
    if (list) {
        for (int i = 0; i < n && k < 256; i++) fds[k++] = list[i];
    } else {
        for (int b = 0; b < 8192 / 8 && k < 256; b++) {
            if (!file_handle_inherit_bits[b]) continue;
            for (int bit = 0; bit < 8 && k < 256; bit++) {
                int fd = b * 8 + bit;
                if (!(file_handle_inherit_bits[b] & (1u << bit))) continue;
                if (myos_feof(fd) < 0) { ntdll_file_inherit_forget_fd(fd); continue; }   /* closed meanwhile */
                fds[k++] = fd;
            }
        }
    }
    if (k > 0 && myos_file_inherit(child_pid, fds, k) < 0) {
        char m[128];
        _snprintf(m, sizeof(m), "[NTCREATE-INHERIT] pid %d -> %u: the kernel refused %d inheritable file(s)\n",
                  (int)myos_get_pid(), (unsigned)child_pid, k);
        m[sizeof(m) - 1] = 0;
        myos_print(m);
    }
}

NTSTATUS __stdcall NtQueryObject(
    HANDLE Handle, ULONG ObjectInformationClass,
    PVOID ObjectInformation, ULONG ObjectInformationLength, PULONG ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryObject");
    DBG_ARG_HEX("Handle", Handle);
    DBG_SEP(); DBG_ARG_UINT("ObjectInformationClass", ObjectInformationClass);
    DBG_SEP(); DBG_ARG_HEX("ObjectInformation", ObjectInformation);
    DBG_SEP(); DBG_ARG_UINT("ObjectInformationLength", ObjectInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    Handle = normalize_object_handle(Handle);
    if (ObjectInformationClass == ObjectNameInformationClass) {   /* a driver's own device object: its NT name */
        extern int ntdll_devobj_name(HANDLE, WCHAR *, unsigned);
        WCHAR devname[160];
        int chars = ntdll_devobj_name(Handle, devname, 160);
        if (chars >= 0) {
            UNICODE_STRING *us = ObjectInformation;
            ULONG need = sizeof(UNICODE_STRING) + (chars + 1) * sizeof(WCHAR);
            if (ReturnLength) *ReturnLength = need;
            if (!us || ObjectInformationLength < need) return STATUS_INFO_LENGTH_MISMATCH;
            us->Buffer = (WCHAR *)(us + 1); us->Length = (USHORT)(chars * sizeof(WCHAR)); us->MaximumLength = us->Length + sizeof(WCHAR);
            memcpy(us->Buffer, devname, (chars + 1) * sizeof(WCHAR));
            return STATUS_SUCCESS;
        }
    }
    {   /* the NUL device (pseudo handle): no flags, a plain file object */
        extern int ntdll_is_nul_handle(HANDLE handle);
        if (ntdll_is_nul_handle(Handle) &&
            (ObjectInformationClass == ObjectHandleFlagInformationClass || ObjectInformationClass == 0 /* basic */)) {
            ULONG need = ObjectInformationClass == 0 ? 56 /* OBJECT_BASIC_INFORMATION */ : 2;
            if (ReturnLength) *ReturnLength = need;
            if (!ObjectInformation || ObjectInformationLength < need) return STATUS_INFO_LENGTH_MISMATCH;
            memset(ObjectInformation, 0, need);
            return STATUS_SUCCESS;
        }
    }
    if (ObjectInformationClass == ObjectHandleFlagInformationClass) {
        OBJECT_HANDLE_FLAG_INFORMATION_NPF *info =
            (OBJECT_HANDLE_FLAG_INFORMATION_NPF *)ObjectInformation;
        int inherit = 0;

        if (ReturnLength) *ReturnLength = sizeof(*info);
        if (!info) return STATUS_INVALID_PARAMETER;
        if (ObjectInformationLength < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;

        if (ntdll_job_is_handle(Handle)) {
            if (ntdll_job_get_handle_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (ntdll_debug_is_handle(Handle)) {
            if (ntdll_debug_get_handle_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (ntdll_transaction_is_handle(Handle)) {
            if (ntdll_transaction_get_handle_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (ntdll_wait_packet_handle_in_range(Handle)) {
            if (ntdll_wait_packet_get_handle_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (ntdll_lpc_handle_in_range(Handle)) {
            if (ntdll_lpc_get_handle_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (myos_nth_winobj_index(Handle) >= 0) {   /* window station / desktop (A4 step 4) */
            if (ntdll_win32srv_raw_handle_get_inherit((uint32_t)(uintptr_t)Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (is_srv_object_handle(Handle)) {
            if (ntdll_win32srv_handle_get_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (ntdll_afd_is_handle(Handle)) {        /* sockets (libuv: Node.js, Bun) */
            if (ntdll_afd_get_handle_inherit(Handle, &inherit) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (section_handle_index(Handle) >= 0) {
            myos_file_mapping_info_t section;
            if (myos_query_file_mapping(myos_nth_section_id(Handle), &section) < 0) return STATUS_INVALID_HANDLE;
            inherit = ntdll_section_handle_get_inherit(Handle);
        } else if (file_handle_flag_slot(Handle) >= 0) {
            inherit = (file_handle_inherit_bits[file_handle_flag_slot(Handle) >> 3] >> (file_handle_flag_slot(Handle) & 7)) & 1;
        } else if (nt_handle_to_myos_dir(Handle) >= 0) {
            extern int ntdll_dir_inherit_flag(HANDLE handle, int set);
            if ((inherit = ntdll_dir_inherit_flag(Handle, -1)) < 0) return STATUS_INVALID_HANDLE;
        } else if (ntdll_iocp_handle_in_range(Handle)) {
            extern int ntdll_iocp_inherit_flag(HANDLE handle, int set);
            inherit = ntdll_iocp_inherit_flag(Handle, -1);
        } else {
            inherit = myos_handle_get_inheritable((int)(intptr_t)Handle);
            if (inherit < 0) return STATUS_INVALID_HANDLE;
        }

        info->Inherit = (inherit > 0) ? 1 : 0;
        info->ProtectFromClose = (UCHAR)ntdll_handle_is_protected(Handle);
        return STATUS_SUCCESS;
    }

    switch (ObjectInformationClass) {
    case ObjectBasicInformationClass:
        return object_query_basic(Handle, ObjectInformation, ObjectInformationLength, ReturnLength);
    case ObjectNameInformationClass:
        return object_query_name(Handle, ObjectInformation, ObjectInformationLength, ReturnLength);
    case ObjectTypeInformationClass:
        return object_query_type(Handle, ObjectInformation, ObjectInformationLength, ReturnLength);
    default:
        if (ReturnLength) *ReturnLength = 0;
        return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtSetInformationObject(
    HANDLE Handle, ULONG ObjectInformationClass,
    PVOID ObjectInformation, ULONG ObjectInformationLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationObject");
    DBG_ARG_HEX("Handle", Handle);
    DBG_SEP(); DBG_ARG_UINT("ObjectInformationClass", ObjectInformationClass);
    DBG_SEP(); DBG_ARG_HEX("ObjectInformation", ObjectInformation);
    DBG_SEP(); DBG_ARG_UINT("ObjectInformationLength", ObjectInformationLength);
    DBG_END_ARGS();
    Handle = normalize_object_handle(Handle);
    {   /* the NUL device (pseudo handle): flags are accepted and have no effect */
        extern int ntdll_is_nul_handle(HANDLE handle);
        if (ntdll_is_nul_handle(Handle) && ObjectInformationClass == ObjectHandleFlagInformationClass)
            return STATUS_SUCCESS;
    }
    if (ObjectInformationClass == ObjectHandleFlagInformationClass) {
        OBJECT_HANDLE_FLAG_INFORMATION_NPF *info =
            (OBJECT_HANDLE_FLAG_INFORMATION_NPF *)ObjectInformation;

        if (!info) return STATUS_INVALID_PARAMETER;
        if (ObjectInformationLength < sizeof(*info)) return STATUS_INFO_LENGTH_MISMATCH;
        if (info->ProtectFromClose || ntdll_handle_is_protected(Handle)) {
            OBJECT_HANDLE_FLAG_INFORMATION_NPF now;
            NTSTATUS status = NtQueryObject(Handle, ObjectHandleFlagInformationClass, &now, sizeof(now), NULL);   /* is there such a handle? */
            if (status) return status;
            if (!ntdll_handle_protect(Handle, info->ProtectFromClose)) return STATUS_INSUFFICIENT_RESOURCES;
        }

        if (ntdll_job_is_handle(Handle)) {
            return ntdll_job_set_handle_inherit(Handle, info->Inherit ? 1 : 0);
        }
        if (ntdll_debug_is_handle(Handle)) {
            return ntdll_debug_set_handle_inherit(Handle, info->Inherit ? 1 : 0);
        }
        if (ntdll_transaction_is_handle(Handle)) {
            return ntdll_transaction_set_handle_inherit(Handle, info->Inherit ? 1 : 0);
        }
        if (ntdll_wait_packet_handle_in_range(Handle)) {
            return ntdll_wait_packet_set_handle_inherit(Handle, info->Inherit ? 1 : 0);
        }
        if (ntdll_lpc_handle_in_range(Handle)) {
            return ntdll_lpc_set_handle_inherit(Handle, info->Inherit ? 1 : 0);
        }

        if (myos_nth_winobj_index(Handle) >= 0) {   /* window station / desktop (A4 step 4) */
            if (ntdll_win32srv_raw_handle_set_inherit((uint32_t)(uintptr_t)Handle, info->Inherit ? 1 : 0) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (is_srv_object_handle(Handle)) {
            if (ntdll_win32srv_handle_set_inherit(Handle, info->Inherit ? 1 : 0) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (ntdll_afd_is_handle(Handle)) {        /* sockets (libuv: Node.js, Bun) */
            if (ntdll_afd_set_handle_inherit(Handle, info->Inherit ? 1 : 0) < 0)
                return STATUS_INVALID_HANDLE;
        } else if (section_handle_index(Handle) >= 0) {
            ntdll_section_handle_set_inherit(Handle, info->Inherit ? 1 : 0);
        } else if (file_handle_flag_slot(Handle) >= 0) {
            int slot = file_handle_flag_slot(Handle);
            if (info->Inherit) file_handle_inherit_bits[slot >> 3] |= (unsigned char)(1u << (slot & 7));
            else file_handle_inherit_bits[slot >> 3] &= (unsigned char)~(1u << (slot & 7));
        } else if (nt_handle_to_myos_dir(Handle) >= 0) {
            extern int ntdll_dir_inherit_flag(HANDLE handle, int set);      /* folder handles are not passed on, the flag is only kept */
            if (ntdll_dir_inherit_flag(Handle, info->Inherit ? 1 : 0) < 0) return STATUS_INVALID_HANDLE;
        } else if (ntdll_iocp_handle_in_range(Handle)) {
            extern int ntdll_iocp_inherit_flag(HANDLE handle, int set);
            ntdll_iocp_inherit_flag(Handle, info->Inherit ? 1 : 0);
        } else if (myos_handle_set_inheritable((int)(intptr_t)Handle, info->Inherit ? 1 : 0) < 0) {
            static int fail_log;
            if (fail_log++ < 16) {
                char line[128];
                _snprintf(line, sizeof(line), "[NTDLL] SetHandleInformation: unsupported handle %p (inherit=%d)\n", Handle, (int)info->Inherit);
                myos_print(line);
            }
            return STATUS_INVALID_HANDLE;
        }
        return STATUS_SUCCESS;
    }

    (void)Handle; (void)ObjectInformation;
    (void)ObjectInformationLength;
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS __stdcall NtMakeTemporaryObject(HANDLE Handle)
{
    int fd;
    char path[260];

    DBG_ENTER("NTDLL", "NtMakeTemporaryObject");
    DBG_ARG_HEX("Handle", Handle);
    DBG_END_ARGS();

    Handle = normalize_object_handle(Handle);

    if (ntdll_job_is_handle(Handle))
        return ntdll_job_make_temporary(Handle);
    if (ntdll_debug_is_handle(Handle))
        return ntdll_debug_make_temporary(Handle);
    if (ntdll_transaction_is_handle(Handle))
        return ntdll_transaction_make_temporary(Handle);
    if (ntdll_timer_is_handle(Handle))
        return ntdll_timer_make_temporary(Handle);
    {
        NTSTATUS status = ntdll_sync_make_temporary(Handle);
        if (NT_SUCCESS(status)) return status;
    }
    if (ntdll_wait_packet_handle_in_range(Handle))
        return ntdll_wait_packet_make_temporary(Handle);
    if (ntdll_keyed_event_handle_in_range(Handle))
        return ntdll_keyed_event_make_temporary(Handle);
    if (ntdll_iocp_handle_in_range(Handle))
        return ntdll_iocp_make_temporary(Handle);

    if (ntdll_lpc_handle_in_range(Handle))
        return STATUS_SUCCESS;
    {
        extern int ntdll_objlink_make_temporary(HANDLE handle);
        if (ntdll_objlink_make_temporary(Handle)) return STATUS_SUCCESS;
    }

    if (myos_nth_winobj_index(Handle) >= 0)   /* window station / desktop (A4 step 4) */
        return (ntdll_win32srv_raw_handle_get_inherit((uint32_t)(uintptr_t)Handle, NULL) < 0) ?
               STATUS_INVALID_HANDLE : STATUS_SUCCESS;
    if (is_srv_object_handle(Handle))
        return (ntdll_win32srv_handle_get_inherit(Handle, NULL) < 0) ? STATUS_INVALID_HANDLE : STATUS_SUCCESS;

    if (ntdll_get_dir_handle_path(Handle, path, sizeof(path)) == 0 ||
        ntdll_get_file_handle_path(Handle, path, sizeof(path)) == 0)
        return STATUS_SUCCESS;

    fd = ntdll_get_fd_from_handle(Handle);
    if (fd >= 0) return STATUS_SUCCESS;

    if (myos_handle_get_inheritable((int)(intptr_t)Handle) >= 0 ||
        myos_handle_get_type((int)(intptr_t)Handle) != 0)
        return STATUS_SUCCESS;

    return STATUS_INVALID_HANDLE;
}

NTSTATUS __stdcall NtQueryTimerResolution(PULONG MinimumResolution,
                                           PULONG MaximumResolution,
                                           PULONG CurrentResolution)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryTimerResolution");
    DBG_ARG_HEX("MinimumResolution", MinimumResolution);
    DBG_SEP(); DBG_ARG_HEX("MaximumResolution", MaximumResolution);
    DBG_SEP(); DBG_ARG_HEX("CurrentResolution", CurrentResolution);
    DBG_END_ARGS();
    if (MinimumResolution) *MinimumResolution = 156250;  /* ~15.6ms */
    if (MaximumResolution) *MaximumResolution = 5000;    /* 0.5ms */
    if (CurrentResolution) *CurrentResolution = 10000;   /* 1ms */
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetTimerResolution(ULONG DesiredResolution,
                                         UCHAR SetResolution,
                                         PULONG CurrentResolution)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetTimerResolution");
    DBG_ARG_UINT("DesiredResolution", DesiredResolution);
    DBG_SEP(); DBG_ARG_UINT("SetResolution", SetResolution);
    DBG_SEP(); DBG_ARG_HEX("CurrentResolution", CurrentResolution);
    DBG_END_ARGS();
    (void)DesiredResolution; (void)SetResolution;
    if (CurrentResolution) *CurrentResolution = 10000;
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * RtlGetSystemTimePrecise / RtlQueryPerformanceCounter
 * -------------------------------------------------------------------------- */
LONGLONG __stdcall RtlGetSystemTimePrecise(void)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGetSystemTimePrecise"); DBG_END_ARGS();
    LARGE_INTEGER t;
    NtQuerySystemTime(&t);
    return t.QuadPart;
}

UCHAR __stdcall RtlQueryPerformanceCounter(PLARGE_INTEGER pc)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryPerformanceCounter"); DBG_ARG_HEX("pc", pc); DBG_END_ARGS();
    NtQueryPerformanceCounter(pc, NULL);
    return 1;
}

UCHAR __stdcall RtlQueryPerformanceFrequency(PLARGE_INTEGER freq)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryPerformanceFrequency"); DBG_ARG_HEX("freq", freq); DBG_END_ARGS();
    if (freq) freq->QuadPart = MYOS_QPC_FREQUENCY;
    return 1;
}

/* --------------------------------------------------------------------------
 * Locale defaults
 *
 * Wine's locale/resource code keeps mutable user/system locale and UI
 * language state.  actctx/resource lookup uses these values as part of
 * language fallback, so hard-coded success stubs are too weak here.
 * -------------------------------------------------------------------------- */
static ULONG ntdll_user_default_locale = 0x0409;   /* en-US */
static ULONG ntdll_system_default_locale = 0x0409; /* en-US */
static USHORT ntdll_user_default_ui_language = 0x0409;

/* The language of this machine for Windows programs = the language MyOS itself is set to, by the
 * desktop's rule (userland/gui/ui_scale.c): C:\MYOS\LOCALE.CFG "lang=xx" when it has one, else German
 * with the German keyboard layout (C:\MYOS\KEYBOARD.CFG "layout=de"), else English.  MYOS_LANG in the
 * environment overrides both for one program.
 * Until 2026-11-29 every Windows program was told en-US: a program installed in the system's language
 * looked for English resources that are not there (Microsoft Word, installed as de-de, searched
 * Office16\1033\WWINTL.DLL and quit without a word; .NET programs formatted dates the American way). */
static int cfg_line_value(const char *text, const char *key, char *out, int cap)
{
    size_t kl = strlen(key);
    const char *p = text;
    while (*p) {
        if ((p == text || p[-1] == '\n' || p[-1] == '\r') && !strncmp(p, key, kl) && p[kl] == '=') {
            int n = 0;
            p += kl + 1;
            while (*p && *p != '\r' && *p != '\n' && *p != ' ' && n < cap - 1) out[n++] = *p++;
            out[n] = 0;
            return 1;
        }
        p++;
    }
    return 0;
}

ULONG ntdll_myos_configured_lcid(void)
{
    extern const char *myos_getenv(const char *key);
    extern int myos_read_file(const char *path, unsigned char *buf, unsigned int max);
    static const struct { const char *name; ULONG lcid; } langs[] = {
        { "de-at", 0x0c07 }, { "de-ch", 0x0807 }, { "de", 0x0407 },
        { "en-gb", 0x0809 }, { "en", 0x0409 },
        { "fr", 0x040c }, { "it", 0x0410 }, { "es", 0x0c0a }, { "nl", 0x0413 }, { "pl", 0x0415 },
        { "pt-br", 0x0416 }, { "pt", 0x0816 }, { "sv", 0x041d }, { "da", 0x0406 }, { "nb", 0x0414 },
        { "fi", 0x040b }, { "cs", 0x0405 }, { "tr", 0x041f }, { "ru", 0x0419 }, { "uk", 0x0422 },
        { "hu", 0x040e }, { "ro", 0x0418 }, { "el", 0x0408 },
    };
    static volatile ULONG cached;
    char buf[512], lang[24];
    const char *e;
    int n;

    if (cached) return cached;
    lang[0] = 0;
    e = myos_getenv("MYOS_LANG");
    if (e && *e) { strncpy(lang, e, sizeof(lang) - 1); lang[sizeof(lang) - 1] = 0; }
    if (!lang[0]) {
        n = myos_read_file("C:\\MYOS\\LOCALE.CFG", (unsigned char *)buf, sizeof(buf) - 1);
        if (n > 0) { buf[n] = 0; cfg_line_value(buf, "lang", lang, sizeof(lang)); }
    }
    if (!lang[0]) {
        n = myos_read_file("C:\\MYOS\\KEYBOARD.CFG", (unsigned char *)buf, sizeof(buf) - 1);
        if (n > 0) { buf[n] = 0; cfg_line_value(buf, "layout", lang, sizeof(lang)); }
        if (strcmp(lang, "de")) lang[0] = 0;            /* only the German layout implies a language */
    }
    for (n = 0; lang[n]; n++) {
        if (lang[n] >= 'A' && lang[n] <= 'Z') lang[n] += 32;
        if (lang[n] == '_') lang[n] = '-';
    }
    cached = 0x0409;
    for (n = 0; lang[0] && n < (int)(sizeof(langs) / sizeof(langs[0])); n++) {
        size_t l = strlen(langs[n].name);
        if (!strncmp(lang, langs[n].name, l) && (!lang[l] || lang[l] == '-')) { cached = langs[n].lcid; break; }
    }
    return cached;
}

static void ntdll_locale_defaults_init(void)
{
    static volatile int done;
    ULONG lcid;
    if (done) return;
    lcid = ntdll_myos_configured_lcid();
    if (!__sync_lock_test_and_set(&done, 1)) {
        ntdll_user_default_locale = lcid;
        ntdll_system_default_locale = lcid;
        ntdll_user_default_ui_language = (USHORT)lcid;
    }
}

NTSTATUS __stdcall NtQueryDefaultLocale(UCHAR UserProfile, PULONG DefaultLocaleId)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryDefaultLocale"); DBG_ARG_UINT("UserProfile", UserProfile); DBG_SEP(); DBG_ARG_HEX("DefaultLocaleId", DefaultLocaleId); DBG_END_ARGS();
    ntdll_locale_defaults_init();
    if (DefaultLocaleId)
        *DefaultLocaleId = UserProfile ? ntdll_user_default_locale
                                       : ntdll_system_default_locale;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryInstallUILanguage(PUSHORT InstallUILanguageId)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryInstallUILanguage"); DBG_ARG_HEX("InstallUILanguageId", InstallUILanguageId); DBG_END_ARGS();
    ntdll_locale_defaults_init();
    if (InstallUILanguageId)
        *InstallUILanguageId = (USHORT)ntdll_system_default_locale;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtQueryDefaultUILanguage(PUSHORT DefaultUILanguageId)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryDefaultUILanguage"); DBG_ARG_HEX("DefaultUILanguageId", DefaultUILanguageId); DBG_END_ARGS();
    ntdll_locale_defaults_init();
    if (DefaultUILanguageId)
        *DefaultUILanguageId = ntdll_user_default_ui_language;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetDefaultLocale(UCHAR UserProfile, ULONG DefaultLocaleId)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetDefaultLocale"); DBG_ARG_UINT("UserProfile", UserProfile); DBG_SEP(); DBG_ARG_UINT("DefaultLocaleId", DefaultLocaleId); DBG_END_ARGS();
    ntdll_locale_defaults_init();

    if (UserProfile)
        ntdll_user_default_locale = DefaultLocaleId;
    else
        ntdll_system_default_locale = DefaultLocaleId;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtSetDefaultUILanguage(USHORT DefaultUILanguageId)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetDefaultUILanguage");
    DBG_ARG_UINT("DefaultUILanguageId", DefaultUILanguageId);
    DBG_END_ARGS();
    ntdll_locale_defaults_init();

    ntdll_user_default_ui_language = DefaultUILanguageId;
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * DbgPrint — Debug output
 *
 * NOTE: The actual implementation lives in wine_src/dlls/ntdll/rtl.c, which
 * wins at link time (Wine PE objects come first in the link line and the
 * linker uses --allow-multiple-definition). The version here is kept as a
 * fallback for when rtl.c isn't built. The real serial-output redirection
 * happens in vDbgPrintExWithPrefix() in rtl.c.
 * -------------------------------------------------------------------------- */
extern int _snprintf(char *, unsigned long long, const char *, ...);
extern int _vsnprintf(char *, unsigned long long, const char *, __builtin_va_list);
extern ULONG __stdcall NtGetTickCount(void);

#ifndef MYOS_WINE_LOADER_DEBUG
#define MYOS_WINE_LOADER_DEBUG 0
#endif
#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

static ULONG myos_debug_last_tick;
static int myos_debug_at_line_start = 1;

static int myos_debug_drop_message(const char *msg)
{
    if (!msg) return 0;
    if (!MYOS_WINE_LOADER_DEBUG && strstr(msg, "[WINE-LDR]"))
    {
        if (strstr(msg, "LdrInitializeThunk")) return 0;
        if (strstr(msg, "failed") || strstr(msg, "missing") ||
            strstr(msg, "invalid") || strstr(msg, "could not"))
            return 0;
        return 1;
    }
    return 0;
}

static int myos_debug_format_prefix(char *buf, unsigned long long size)
{
    ULONG ticks = NtGetTickCount();
    ULONG prev = myos_debug_last_tick;
    ULONG delta = prev ? ticks - prev : 0;
    int ret;

    myos_debug_last_tick = ticks;
    ret = _snprintf(buf, size, "[WINE-DBG t=%lu.%03lu +%lu.%03lu] ",
                    ticks / 1000, ticks % 1000, delta / 1000, delta % 1000);
    if (ret < 0 || (unsigned long long)ret >= size)
    {
        buf[size - 1] = 0;
        return strlen(buf);
    }
    return ret;
}

static void myos_debug_print_with_ticks(const char *msg)
{
    if (!msg) return;
    if (myos_debug_drop_message(msg)) return;

    while (*msg)
    {
        const char *end = msg;
        char line[640];
        int pos = 0;
        unsigned long long chunk_len;

        if (myos_debug_at_line_start)
            pos = myos_debug_format_prefix(line, sizeof(line));

        while (*end && *end != '\n') end++;
        if (*end == '\n') end++;

        chunk_len = end - msg;
        if (chunk_len >= sizeof(line) - pos)
            chunk_len = sizeof(line) - pos - 1;
        memcpy(line + pos, msg, chunk_len);
        pos += chunk_len;
        line[pos] = 0;
        if (MYOS_WINE_DEBUG_OUTPUT) myos_print(line);
        else myos_wine_debug_pulse();

        myos_debug_at_line_start = pos > 0 && line[pos - 1] == '\n';
        msg = end;
    }
}

NTSTATUS __cdecl DbgPrint(const char *fmt, ...)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "DbgPrint"); DBG_ARG_STR("fmt", fmt); DBG_END_ARGS();
    if (MYOS_WINE_DEBUG && MYOS_WINE_DBGPRINT_DEBUG && fmt) {
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        buf[sizeof(buf) - 1] = 0;
        myos_debug_print_with_ticks(buf);
    }
    return STATUS_SUCCESS;
}

/* _myos_dbgprint — formatting wrapper for debug macros in debug.h override.
 * Avoids DbgPrint type conflict between winternl.h (NTSTATUS) and debug.h. */
int __cdecl _myos_dbgprint(const char *fmt, ...)
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DBGPRINT_DEBUG && fmt) {
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        buf[sizeof(buf) - 1] = 0;
        myos_debug_print_with_ticks(buf);
    }
    return 0;
}

int __cdecl _myos_errprint(const char *fmt, ...)
{
    if (fmt) {
        char buf[512];
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        buf[sizeof(buf) - 1] = 0;
        myos_debug_print_with_ticks(buf);
    }
    return 0;
}

NTSTATUS __cdecl DbgPrintEx(ULONG ComponentId, ULONG Level, const char *fmt, ...)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "DbgPrintEx");
    DBG_ARG_UINT("ComponentId", ComponentId);
    DBG_SEP(); DBG_ARG_UINT("Level", Level);
    DBG_SEP(); DBG_ARG_STR("fmt", fmt);
    DBG_END_ARGS();
    (void)ComponentId; (void)Level;
    if (MYOS_WINE_DEBUG && MYOS_WINE_DBGPRINT_DEBUG && fmt) myos_debug_print_with_ticks(fmt);
    return STATUS_SUCCESS;
}

/* --------------------------------------------------------------------------
 * Loader functions (Ldr*)
 *
 * Owned by Wine loader.c once that file is part of the build. Keep the old
 * MyOS loader bridge out of the link to avoid dual ownership.
 * -------------------------------------------------------------------------- */
#if 0
NTSTATUS __stdcall LdrGetDllHandle(
    LPCWSTR DllPath, PULONG DllCharacteristics,
    PUNICODE_STRING DllName, PVOID *DllHandle)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrGetDllHandle");
    DBG_ARG_WSTR("DllPath", DllPath);
    DBG_SEP(); DBG_ARG_HEX("DllCharacteristics", DllCharacteristics);
    DBG_SEP(); DBG_ARG_HEX("DllName", DllName);
    DBG_SEP(); DBG_ARG_HEX("DllHandle", DllHandle);
    DBG_END_ARGS();
    (void)DllPath; (void)DllCharacteristics;
    if (!DllName || !DllHandle) return STATUS_INVALID_PARAMETER;

    char name[256];
    wchar_to_char(name, DllName->Buffer, sizeof(name));

    { char l[200]; snprintf(l, sizeof(l), "[LDR-MYOS] LdrGetDllHandle(%s) via kernel loader\n", name); myos_print(l); }
    void *h = (void *)(intptr_t)myos_dlopen(name);
    if (!h) return STATUS_DLL_NOT_FOUND;
    { extern void ntdll_myos_image_layout_changed(void); ntdll_myos_image_layout_changed(); }   /* VirtualQuery's image-free windows */

    *DllHandle = h;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall LdrGetProcedureAddress(
    PVOID DllHandle, PVOID FunctionName, USHORT Ordinal, PVOID *FunctionAddress)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrGetProcedureAddress");
    DBG_ARG_HEX("DllHandle", DllHandle);
    DBG_SEP(); DBG_ARG_HEX("FunctionName", FunctionName);
    DBG_SEP(); DBG_ARG_UINT("Ordinal", Ordinal);
    DBG_SEP(); DBG_ARG_HEX("FunctionAddress", FunctionAddress);
    DBG_END_ARGS();
    (void)Ordinal;
    if (!DllHandle || !FunctionAddress) return STATUS_INVALID_PARAMETER;

    int h = (int)(intptr_t)DllHandle;
    const char *name = NULL;

    /* FunctionName is a STRING structure {USHORT Length, USHORT MaxLen, char *Buffer} */
    if (FunctionName) {
        typedef struct { USHORT Length; USHORT MaximumLength; char *Buffer; } ANSI_STRING;
        ANSI_STRING *as = (ANSI_STRING *)FunctionName;
        name = as->Buffer;
    }

    if (!name) return STATUS_ENTRYPOINT_NOT_FOUND;

    void *addr = (void *)(intptr_t)myos_dlsym(h, name);
    if (!addr) return STATUS_ENTRYPOINT_NOT_FOUND;

    *FunctionAddress = addr;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall LdrLoadDll(
    LPCWSTR PathToFile, PULONG DllCharacteristics,
    PUNICODE_STRING DllFileName, PVOID *DllHandle)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrLoadDll");
    DBG_ARG_WSTR("PathToFile", PathToFile);
    DBG_SEP(); DBG_ARG_HEX("DllCharacteristics", DllCharacteristics);
    DBG_SEP(); DBG_ARG_HEX("DllFileName", DllFileName);
    DBG_SEP(); DBG_ARG_HEX("DllHandle", DllHandle);
    DBG_END_ARGS();
    (void)PathToFile; (void)DllCharacteristics;
    return LdrGetDllHandle(NULL, NULL, DllFileName, DllHandle);
}

NTSTATUS __stdcall LdrUnloadDll(PVOID DllHandle)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrUnloadDll"); DBG_ARG_HEX("DllHandle", DllHandle); DBG_END_ARGS();
    if (!DllHandle) return STATUS_INVALID_PARAMETER;
    int h = (int)(intptr_t)DllHandle;
    myos_dlclose(h);
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall LdrRegisterDllNotification(ULONG Flags, PVOID NotificationFunction,
                                               PVOID Context, PVOID *Cookie)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrRegisterDllNotification");
    DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("NotificationFunction", NotificationFunction);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_SEP(); DBG_ARG_HEX("Cookie", Cookie);
    DBG_END_ARGS();
    (void)Flags; (void)NotificationFunction; (void)Context;
    if (Cookie) *Cookie = (PVOID)(intptr_t)1;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall LdrUnregisterDllNotification(PVOID Cookie)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrUnregisterDllNotification"); DBG_ARG_HEX("Cookie", Cookie); DBG_END_ARGS();
    (void)Cookie;
    return STATUS_SUCCESS;
}
#endif

/* --------------------------------------------------------------------------
 * RtlImageNtHeader / RtlImageDirectoryEntryToData / RtlPcToFileHeader
 * -------------------------------------------------------------------------- */
PVOID __stdcall RtlImageNtHeader(PVOID BaseAddress)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlImageNtHeader"); DBG_ARG_HEX("BaseAddress", BaseAddress); DBG_END_ARGS();
    if (!BaseAddress) return NULL;
    /* DOS header at base, PE header at e_lfanew offset */
    uint16_t magic = *(uint16_t *)BaseAddress;
    if (magic != 0x5A4D) return NULL; /* MZ */
    uint32_t pe_offset = *(uint32_t *)((char *)BaseAddress + 0x3C);
    return (char *)BaseAddress + pe_offset;
}

PVOID __stdcall RtlImageRvaToVa(
    PVOID NtHeaders, PVOID Base, ULONG Rva, PVOID *LastRvaSection);

PVOID __stdcall RtlImageDirectoryEntryToData(
    PVOID BaseAddress, UCHAR MappedAsImage, USHORT DirectoryEntry, PULONG Size)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlImageDirectoryEntryToData");
    DBG_ARG_HEX("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("MappedAsImage", MappedAsImage);
    DBG_SEP(); DBG_ARG_UINT("DirectoryEntry", DirectoryEntry);
    DBG_SEP(); DBG_ARG_HEX("Size", Size);
    DBG_END_ARGS();
    if (Size) *Size = 0;
    if (!BaseAddress) return NULL;

    if ((uintptr_t)BaseAddress & 1)
        MappedAsImage = 0;

    unsigned char *base = (unsigned char *)((uintptr_t)BaseAddress & ~(uintptr_t)3);
    if (*(uint16_t *)base != 0x5A4D) return NULL; /* 'MZ' */
    uint32_t e_lfanew = *(uint32_t *)(base + 0x3C);
    unsigned char *nt = base + e_lfanew;
    if (*(uint32_t *)nt != 0x00004550) return NULL; /* 'PE\0\0' */

    /* NT headers layout:
     *   +0  Signature (4)
     *   +4  FileHeader (20)  -> SizeOfOptionalHeader at offset +0x10 (USHORT)
     *   +24 OptionalHeader — Magic at offset 0
     *        PE32  (0x10B) : NumberOfRvaAndSizes at optional+0x5C, DataDirectory at optional+0x60
     *        PE32+ (0x20B) : NumberOfRvaAndSizes at optional+0x6C, DataDirectory at optional+0x70
     */
    uint16_t opt_size  = *(uint16_t *)(nt + 4 + 0x10);
    unsigned char *opt = nt + 24;
    uint16_t magic = *(uint16_t *)opt;
    uint32_t num_rva, dd_off, size_of_headers;
    if (magic == 0x20B) {
        if (opt_size < 0x70) return NULL;
        num_rva = *(uint32_t *)(opt + 0x6C);
        dd_off = 0x70;
    }
    else if (magic == 0x10B) {
        if (opt_size < 0x60) return NULL;
        num_rva = *(uint32_t *)(opt + 0x5C);
        dd_off = 0x60;
    }
    else return NULL;
    size_of_headers = *(uint32_t *)(opt + 0x3C);

    if ((USHORT)DirectoryEntry >= num_rva) return NULL;
    if (dd_off + ((uint32_t)DirectoryEntry + 1) * 8 > opt_size) return NULL;
    unsigned char *dd = opt + dd_off + (uint32_t)DirectoryEntry * 8;
    uint32_t va  = *(uint32_t *)(dd + 0);
    uint32_t sz  = *(uint32_t *)(dd + 4);
    if (!va) return NULL;
    if (Size) *Size = sz;
    if (MappedAsImage || va < size_of_headers)
        return (PVOID)(base + va);

    return RtlImageRvaToVa(nt, base, va, NULL);
}

PVOID __stdcall RtlPcToFileHeader(PVOID PcValue, PVOID *BaseOfImage)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlPcToFileHeader"); DBG_ARG_HEX("PcValue", PcValue); DBG_SEP(); DBG_ARG_HEX("BaseOfImage", BaseOfImage); DBG_END_ARGS();
    (void)PcValue;
    if (BaseOfImage) *BaseOfImage = NULL;
    return NULL;
}

/* MyOS: Mesa iris (C:\WINDOWS\SYSTEM32\IRIS\opengl32.dll + libgallium_wgl.dll) instead of the system-wide
 * llvmpipe when the Intel GPU driver runs (myos_gpu_ctl INFO answers) - unless MYOS_GL=soft / llvmpipe.
 * The loader (search_dll_file) asks this when it reaches the system directory, so a program that brings
 * its own opengl32.dll keeps it (the application directory comes first).  Cached per process. */
static int myos_gpu_kind(void)
{
    static int state = -1;
    if (state < 0)
    {
        extern const char *myos_getenv(const char *name);
        const char *e = myos_getenv("MYOS_GL");
        int kind = 0;
        if (!(e && (e[0] == 's' || e[0] == 'S' || e[0] == 'l' || e[0] == 'L')))
        {
            unsigned char info[256];
            if (myos_gpu_ctl(0, (uint64_t)(uintptr_t)info) == 0) kind = 1;                /* GPU_OP_INFO: the Intel GPU's driver */
            else if (myos_gpu_ctl(0x100, (uint64_t)(uintptr_t)info) == 0) kind = 2;       /* SVGA_OP_INFO: the 3D of VMware's or VirtualBox' display adapter */
        }
        state = kind;
    }
    return state;
}

int myos_iris_selected(void) { return myos_gpu_kind() == 1; }

/* The same folder's libgallium_wgl.dll has the driver for the display adapter of a virtual machine, too (drivers/vmsvga3d.c,
 * build/mesa_iris/svga).  There the system's own opengl32.dll stays: it loads that library by name. */
int myos_gpu_library(void) { return myos_gpu_kind() != 0; }

/* A debug switch of this process: its environment, else a line NAME=VALUE of C:\\MYOS\\DEBUG.ENV.
 * Services get their environment from the service manager, not from the terminal that would have
 * set the switch (MYOS_BP, MYOS_EXC_TRACE, MYOS_WAIT_TRACE, MYOS_NSYNC_TRACE, MYOS_NTFAIL_TRACE ...);
 * the file reaches every Wine process started while it exists.  A line may start with a part of the
 * program's path and a '|' ("ClickToRun|MYOS_BP=..."): then it counts only for such programs. */
/* MYOS_NPIPE_NAMES=1 (environment or C:\\MYOS\\DEBUG.ENV): one line per named-pipe create, client
 * open and WaitNamedPipe with the pipe's name and the result - "which pipe does the client look for,
 * and does the server ever make it" (the I/O trace MYOS_NPIPE_TRACE has no names of failed opens). */
void ntdll_npipe_name_trace(const char *op, const char *name, long result)
{
    extern const char *myos_dbgenv(const char *key);
    static int on = -1;
    char line[400];
    if (on < 0) { const char *v = myos_dbgenv("MYOS_NPIPE_NAMES"); on = (v && v[0] && v[0] != '0'); }
    if (!on) return;
    _snprintf(line, sizeof(line) - 1, "[NPNAME] pid=%d tid=%d %s '%s' -> %ld\n",
              (int)myos_get_pid(), (int)myos_thread_self(), op, name ? name : "", result);
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}

const char *myos_dbgenv(const char *key)
{
    extern const char *myos_getenv(const char *key);
    extern int myos_read_file(const char *path, unsigned char *buf, unsigned int max);
    static char file[2048];
    static char exe[300];
    static volatile int state;        /* 0 not read, 1 read, 2 no file */
    const char *v = myos_getenv(key);
    size_t kl, i;

    if (v && *v) return v;
    if (state == 0) {
        int n = myos_read_file("C:\\MYOS\\DEBUG.ENV", (unsigned char *)file, sizeof(file) - 2);
        if (n <= 0) { state = 2; return v; }
        file[n] = 0;
        for (i = 0; i < (size_t)n; i++) if (file[i] == 13 || file[i] == 10) file[i] = 0;
        file[n + 1] = 0;
        if (myos_task_exe_path(myos_get_pid(), exe, sizeof(exe) - 1) < 0) exe[0] = 0;
        for (i = 0; exe[i]; i++) if (exe[i] >= 'A' && exe[i] <= 'Z') exe[i] += 32;
        state = 1;
    }
    if (state != 1) return v;
    kl = strlen(key);
    for (i = 0; i < sizeof(file) - 2; ) {
        const char *line = file + i, *bar;
        size_t ll = strlen(line);
        if (!ll) { if (!file[i + 1]) break; i++; continue; }
        bar = strchr(line, '|');
        if (bar) {                                   /* "part of the program path|NAME=VALUE" */
            char pat[80]; size_t pl = (size_t)(bar - line), k;
            if (pl >= sizeof(pat)) pl = sizeof(pat) - 1;
            for (k = 0; k < pl; k++) pat[k] = (line[k] >= 'A' && line[k] <= 'Z') ? line[k] + 32 : line[k];
            pat[pl] = 0;
            line = strstr(exe, pat) ? bar + 1 : NULL;
        }
        if (line && !strncmp(line, key, kl) && line[kl] == '=') return line + kl + 1;
        i += ll + 1;
    }
    return v;
}
