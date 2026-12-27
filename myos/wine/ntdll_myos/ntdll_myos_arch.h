/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_arch.h - architecture-specific inline helpers shared by the MyOS
 * ntdll / win32u backends.  x86_64: TEB via %gs, TSC via rdtsc.  AArch64
 * (Windows ARM64 ABI): TEB in x18, counter via cntvct_el0, syscalls via
 * `svc #0` with the MyOS syscall number in x16 (see arch/aarch64/pe_arm.c).
 *
 * TEB offsets used: 0x08 StackBase, 0x30 Self, 0x48 ClientId.UniqueThread,
 * 0x60 Peb (identical on x64 and ARM64). */
#ifndef NTDLL_MYOS_ARCH_H
#define NTDLL_MYOS_ARCH_H

#include <stdint.h>
#include "../../kernel/syscall_abi.h"

#if defined(__aarch64__)

static inline void *myos_arch_teb(void)
{
    void *teb;
    __asm__ volatile("mov %0, x18" : "=r"(teb));
    return teb;
}
static inline uintptr_t myos_arch_teb_read(unsigned off)
{
    void *teb = myos_arch_teb();
    return teb ? *(volatile uintptr_t *)((char *)teb + off) : 0;
}
static inline void myos_arch_teb_write(unsigned off, uintptr_t v)
{
    void *teb = myos_arch_teb();
    if (teb) *(volatile uintptr_t *)((char *)teb + off) = v;
}
/* TEB->Self: 0 when no TEB has been set up for this thread yet */
static inline void *myos_arch_teb_self(void) { return (void *)myos_arch_teb_read(0x30); }
static inline uintptr_t myos_arch_sp(void)
{
    uintptr_t sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    return sp;
}
static inline uint64_t myos_arch_cycles(void)
{
    uint64_t v;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(v));
    return v;
}
static inline void myos_arch_pause(void) { __asm__ volatile("yield"); }
static inline void myos_arch_breakpoint(void) { __asm__ volatile("brk #0xf000"); }

/* raw MyOS syscalls (number = position in kernel/syscall_list.h) */
static inline long long myos_arch_syscall(int nr, long long a1, long long a2, long long a3, long long a4)
{
    register long long x0 __asm__("x0") = a1;
    register long long x1 __asm__("x1") = a2;
    register long long x2 __asm__("x2") = a3;
    register long long x3 __asm__("x3") = a4;
    register long long x16 __asm__("x16") = (long long)MYOS_SYSCALL_ENCODE(nr);
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x16) : "memory");
    return x0;
}

#else /* x86_64 */

static inline void *myos_arch_teb(void)
{
    void *teb;
    __asm__ volatile("movq %%gs:0x30, %0" : "=r"(teb));
    return teb;
}
static inline uintptr_t myos_arch_teb_read(unsigned off)
{
    uintptr_t v;
    switch (off) {
    case 0x08: __asm__ volatile("movq %%gs:0x08, %0" : "=r"(v)); return v;
    case 0x30: __asm__ volatile("movq %%gs:0x30, %0" : "=r"(v)); return v;
    case 0x48: __asm__ volatile("movq %%gs:0x48, %0" : "=r"(v)); return v;
    case 0x60: __asm__ volatile("movq %%gs:0x60, %0" : "=r"(v)); return v;
    default: { char *teb = (char *)myos_arch_teb(); return teb ? *(uintptr_t *)(teb + off) : 0; }
    }
}
static inline void myos_arch_teb_write(unsigned off, uintptr_t v)
{
    if (off == 0x48) { __asm__ volatile("movq %0, %%gs:0x48" :: "r"(v) : "memory"); return; }
    { char *teb = (char *)myos_arch_teb(); if (teb) *(uintptr_t *)(teb + off) = v; }
}
static inline void *myos_arch_teb_self(void) { return myos_arch_teb(); }
static inline uintptr_t myos_arch_sp(void)
{
    uintptr_t sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    return sp;
}
static inline uint64_t myos_arch_cycles(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static inline void myos_arch_pause(void) { __asm__ volatile("pause"); }
static inline void myos_arch_breakpoint(void) { __asm__ volatile("int $3"); }

static inline long long myos_arch_syscall(int nr, long long a1, long long a2, long long a3, long long a4)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r10 __asm__("r10") = a1;
    register long long r8  __asm__("r8")  = a3;
    register long long r9  __asm__("r9")  = a4;
    __asm__ volatile("syscall"
        : "=a"(ret), "+r"(r10) : "a"(enc), "d"(a2), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return ret;
}

#endif

/* Windows system directory of this architecture's Wine tree on the shared MyOS image */
#if defined(MYOS_ARM64EC)
/* x86-64 process on ARM: ARM64EC system files; what is not there is taken from the x86-64
 * tree (C:\WINDOWS\SYSTEM32) and runs in the emulator */
#define MYOS_WINE_SYSTEM32_DIR "C:\\ARM64\\X64\\WINDOWS\\SYSTEM32\\"
#define MYOS_WINE_DLL_PATH_W L"C:\\;C:\\ARM64\\X64\\WINDOWS\\SYSTEM32;C:\\WINDOWS;C:\\WINDOWS\\SYSTEM32"
#elif defined(__aarch64__)
#define MYOS_WINE_SYSTEM32_DIR "C:\\ARM64\\WINDOWS\\SYSTEM32\\"
#define MYOS_WINE_DLL_PATH_W L"C:\\;C:\\ARM64\\WINDOWS;C:\\ARM64\\WINDOWS\\SYSTEM32"
#else
#define MYOS_WINE_SYSTEM32_DIR "C:\\WINDOWS\\SYSTEM32\\"
#endif

/* thread id cached in TEB.ClientId.UniqueThread (0 if unset) */
static inline uintptr_t myos_arch_fast_tid(void) { return myos_arch_teb_read(0x48); }
static inline void myos_arch_set_fast_tid(uintptr_t v) { myos_arch_teb_write(0x48, v); }

#endif /* NTDLL_MYOS_ARCH_H */
