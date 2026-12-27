/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_arm64ec.c - what an ARM64EC ntdll (x86-64 processes on the ARM kernel) needs from
 * the backend besides the code shared with ARM64.  Empty for every other architecture. */
#ifdef MYOS_ARM64EC
#include <stdint.h>
#include <stddef.h>

extern int myos_print(const char *s);

/* ---- system call numbers for the x86-64 emulator -------------------------------------------
 *
 * FEX calls four system calls "natively", around ntdll's public functions (which an x86-64
 * program may have patched, and which convert contexts): it reads *__wine_syscall_dispatcher
 * and numbers the Nt* exports of ntdll by their address order (all names that start with "Nt"
 * except NtGetTickCount), then calls the dispatcher with x8 = number, x9 = return address.
 * Wine's ntdll has system call stubs in that order; ours has C functions, so the same numbering
 * is built here as table 0 of KeServiceDescriptorTable, which myos_wine_syscall_dispatcher
 * walks.  The functions Wine wraps with emulator notifications are entered behind the wrapper
 * (they are built as syscall_Nt*, see ARM64EC_WRAPPED in wine/Makefile): a native caller passes
 * native ARM64 contexts and must not be reported to itself. */

typedef struct {
    void     **ServiceTable;
    void      *CounterTable;
    uintptr_t  ServiceLimit;
    void      *ArgumentTable;
} myos_service_table_t;
extern myos_service_table_t KeServiceDescriptorTable[4];

/* these names are renamed to syscall_Nt* by the build */
extern void NtAllocateVirtualMemory(void), NtAllocateVirtualMemoryEx(void), NtContinue(void), NtContinueEx(void);
extern void NtFlushInstructionCache(void), NtFreeVirtualMemory(void), NtGetContextThread(void);
extern void NtMapViewOfSection(void), NtMapViewOfSectionEx(void), NtProtectVirtualMemory(void);
extern void NtQuerySystemInformation(void), NtRaiseException(void), NtReadFile(void), NtSetContextThread(void);
extern void NtTerminateProcess(void), NtTerminateThread(void), NtUnmapViewOfSection(void), NtUnmapViewOfSectionEx(void);

static const struct { const char *name; void (*native)(void); } ec_wrapped[] = {
    { "NtAllocateVirtualMemory", NtAllocateVirtualMemory }, { "NtAllocateVirtualMemoryEx", NtAllocateVirtualMemoryEx },
    { "NtContinue", NtContinue }, { "NtContinueEx", NtContinueEx },
    { "NtFlushInstructionCache", NtFlushInstructionCache }, { "NtFreeVirtualMemory", NtFreeVirtualMemory },
    { "NtGetContextThread", NtGetContextThread }, { "NtMapViewOfSection", NtMapViewOfSection },
    { "NtMapViewOfSectionEx", NtMapViewOfSectionEx }, { "NtProtectVirtualMemory", NtProtectVirtualMemory },
    { "NtQuerySystemInformation", NtQuerySystemInformation }, { "NtRaiseException", NtRaiseException },
    { "NtReadFile", NtReadFile }, { "NtSetContextThread", NtSetContextThread },
    { "NtTerminateProcess", NtTerminateProcess }, { "NtTerminateThread", NtTerminateThread },
    { "NtUnmapViewOfSection", NtUnmapViewOfSection }, { "NtUnmapViewOfSectionEx", NtUnmapViewOfSectionEx },
};

#define EC_MAX_SYSCALLS 512
static void *ec_syscall_table[EC_MAX_SYSCALLS];

static int ec_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

extern void *myos_ec_redirect_in(void *module, void *ptr);   /* signal_arm64ec.c */

/* base = this ntdll */
void myos_ec_build_syscall_table(void *base_ptr)
{
    static struct { const char *name; uint32_t rva; } ent[EC_MAX_SYSCALLS];
    uint8_t *base = base_ptr;
    uint8_t *nt = base + *(uint32_t *)(base + 0x3c);
    uint32_t exp_rva = *(uint32_t *)(nt + 24 + 112);          /* PE32+: data directory 0 */
    uint8_t *exp;
    uint32_t n_names, *names, *funcs, count = 0;
    uint16_t *ords;

    if (KeServiceDescriptorTable[0].ServiceTable || !exp_rva) return;
    exp = base + exp_rva;
    n_names = *(uint32_t *)(exp + 24);
    funcs = (uint32_t *)(base + *(uint32_t *)(exp + 28));
    names = (uint32_t *)(base + *(uint32_t *)(exp + 32));
    ords = (uint16_t *)(base + *(uint32_t *)(exp + 36));
    for (uint32_t i = 0; i < n_names && count < EC_MAX_SYSCALLS; i++) {
        const char *name = (const char *)(base + names[i]);
        if (name[0] != 'N' || name[1] != 't' || ec_streq(name, "NtGetTickCount")) continue;
        ent[count].name = name;
        ent[count].rva = funcs[ords[i]];
        count++;
    }
    for (uint32_t i = 1; i < count; i++) {                    /* by address, like the emulator does */
        const char *name = ent[i].name; uint32_t rva = ent[i].rva; uint32_t j = i;
        while (j > 0 && ent[j - 1].rva > rva) { ent[j] = ent[j - 1]; j--; }
        ent[j].name = name; ent[j].rva = rva;
    }
    for (uint32_t i = 0; i < count; i++) {
        void *fn = myos_ec_redirect_in(base, base + ent[i].rva);   /* export = x86-64 thunk */
        for (unsigned k = 0; k < sizeof(ec_wrapped) / sizeof(ec_wrapped[0]); k++)
            if (ec_streq(ent[i].name, ec_wrapped[k].name)) { fn = (void *)ec_wrapped[k].native; break; }
        ec_syscall_table[i] = fn;
    }
    KeServiceDescriptorTable[0].ServiceLimit = count;
    KeServiceDescriptorTable[0].ServiceTable = ec_syscall_table;
}

/* ---- the code bitmap (PEB->EcCodeBitMap, set up by signal_arm64ec.c) ---------------------- */

/* end of the address space the map covers (set with the map, signal_arm64ec.c) */
uint64_t myos_ec_va_end;

static inline uint64_t *ec_bitmap(void)
{
    uint8_t *teb;
    __asm__("mov %0, x18" : "=r"(teb));
    return *(uint64_t **)(*(uint8_t **)(teb + 0x60) + 0x368);
}

/* is this address ARM64EC (native) code?  0 = x86-64 code for the emulator */
int myos_ec_is_code(uint64_t addr)
{
    uint64_t *map = ec_bitmap();
    uint64_t page = addr >> 12;
    if (!map || addr >= myos_ec_va_end) return 0;
    return (int)((map[page / 64] >> (page & 63)) & 1);
}

/* an allocation made with MEM_EXTENDED_PARAMETER_EC_CODE (the emulator's translated code) */
void myos_ec_mark_code(void *base, size_t size)
{
    uint64_t *map = ec_bitmap();
    uint64_t page = (uint64_t)(uintptr_t)base >> 12, end = ((uint64_t)(uintptr_t)base + size + 0xfff) >> 12;
    if (!map || end > (myos_ec_va_end >> 12)) return;
    for (; page < end; page++) map[page / 64] |= 1ULL << (page & 63);
}

/* released memory: whatever comes to these addresses next is x86-64 code until marked again */
void myos_ec_unmark_code(void *base, size_t size)
{
    uint64_t *map = ec_bitmap();
    uint64_t page = (uint64_t)(uintptr_t)base >> 12, end = ((uint64_t)(uintptr_t)base + size + 0xfff) >> 12;
    if (!map || end > (myos_ec_va_end >> 12)) return;
    while (page < end) {
        if (!(page & 63) && end - page >= 64) {          /* whole words: do not touch (and commit) map pages that hold nothing */
            if (map[page / 64]) map[page / 64] = 0;
            page += 64;
        } else { if (map[page / 64] & (1ULL << (page & 63))) map[page / 64] &= ~(1ULL << (page & 63)); page++; }
    }
}

/* an x86-64 jump buffer: signal_arm64ec.c restores it and continues in the emulator */
extern void myos_ec_longjmp_x64(void *buf, int retval);
void myos_ec_wine_longjmp(void *buf, int retval) { myos_ec_longjmp_x64(buf, retval); }

#endif /* MYOS_ARM64EC */
