/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * myos_thunks.c - MyOS syscall thunks for win32u_myos.dll
 *
 * Provides the 11 myos_* functions that win32u_myos.dll needs,
 * implemented as direct SYSCALL instructions so the DLL doesn't
 * need to import from myos.dll (which is kernel-provided and not
 * available to Wine's LdrLoadDll).
 *
 * Build as a separate DLL (myos.dll) placed in WINE/ so Wine's
 * loader can find it as a dependency of win32u_myos.dll.
 */

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint64_t fb_addr;
    uint64_t bb_addr;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t pitch;
    uint32_t fb_size;
} myos_fb_info_t;

typedef struct {
    int x, y, buttons;
} myos_mouse_state_t;

#include "../../kernel/syscall_abi.h"

enum myos_syscall_nr {
#define SYSCALL_ENTRY(id, name, handler) id,
#include "../../kernel/syscall_list.h"
#undef SYSCALL_ENTRY
};

#if defined(__aarch64__)
/* MyOS ARM64 syscall ABI: tagged number in x16, args x0-x5, result x0 */
#define MYOS_SVC_INLINE(NAME) static inline long long NAME(int nr, long long a1, long long a2, long long a3, long long a4, long long a5, long long a6) {     register long long x0 __asm__("x0") = a1; register long long x1 __asm__("x1") = a2;     register long long x2 __asm__("x2") = a3; register long long x3 __asm__("x3") = a4;     register long long x4 __asm__("x4") = a5; register long long x5 __asm__("x5") = a6;     register long long x16 __asm__("x16") = (long long)MYOS_SYSCALL_ENCODE(nr);     __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16) : "memory");     return x0; }
MYOS_SVC_INLINE(myos_svc6)
static inline long long myos_syscall0(int nr) { return myos_svc6(nr, 0, 0, 0, 0, 0, 0); }
static inline long long myos_syscall1(int nr, long long a1) { return myos_svc6(nr, a1, 0, 0, 0, 0, 0); }
static inline long long myos_syscall2(int nr, long long a1, long long a2) { return myos_svc6(nr, a1, a2, 0, 0, 0, 0); }
static inline long long myos_syscall4(int nr, long long a1, long long a2, long long a3, long long a4)
{ return myos_svc6(nr, a1, a2, a3, a4, 0, 0); }
#else
static inline long long myos_syscall0(int nr)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    __asm__ volatile(
        "mov %%rcx, %%r10\n\t"
        "syscall"
        : "=a"(ret)
        : "a"(enc)
        : "rcx", "r10", "r11", "memory"
    );
    return ret;
}

static inline long long myos_syscall1(int nr, long long a1)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    __asm__ volatile(
        "mov %%rcx, %%r10\n\t"
        "syscall"
        : "=a"(ret)
        : "a"(enc), "c"(a1)
        : "r10", "r11", "memory"
    );
    return ret;
}

static inline long long myos_syscall2(int nr, long long a1, long long a2)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    __asm__ volatile(
        "mov %%rcx, %%r10\n\t"
        "syscall"
        : "=a"(ret)
        : "a"(enc), "c"(a1), "d"(a2)
        : "r10", "r11", "memory"
    );
    return ret;
}

static inline long long myos_syscall4(int nr, long long a1, long long a2, long long a3, long long a4)
{
    long long ret;
    uint32_t enc = MYOS_SYSCALL_ENCODE(nr);
    register long long r8  __asm__("r8")  = a3;
    register long long r9  __asm__("r9")  = a4;
    __asm__ volatile(
        "mov %%rcx, %%r10\n\t"
        "syscall"
        : "=a"(ret)
        : "a"(enc), "c"(a1), "d"(a2), "r"(r8), "r"(r9)
        : "r10", "r11", "memory"
    );
    return ret;
}
#endif

__declspec(dllexport) void myos_print(const char *str)
{
    myos_syscall1(NR_PRINT, (long long)(uintptr_t)str);
}

__declspec(dllexport) char myos_getkey(void)
{
    return (char)myos_syscall0(NR_GETKEY);
}

__declspec(dllexport) int myos_haskey(void)
{
    return (int)myos_syscall0(NR_HASKEY);
}

__declspec(dllexport) int myos_get_fb_info(myos_fb_info_t *info)
{
    return (int)myos_syscall1(NR_GET_FB_INFO, (long long)(uintptr_t)info);
}

__declspec(dllexport) int myos_map_fb_user(void)
{
    return (int)myos_syscall0(NR_MAP_FB_USER);
}

__declspec(dllexport) int myos_is_gui_active(void)
{
    return (int)myos_syscall0(NR_IS_GUI_ACTIVE);
}

__declspec(dllexport) int myos_get_mouse_state(myos_mouse_state_t *state)
{
    return (int)myos_syscall1(NR_GET_MOUSE_STATE, (long long)(uintptr_t)state);
}

__declspec(dllexport) int myos_mutex_create(void)
{
    return (int)myos_syscall0(NR_MUTEX_CREATE);
}

__declspec(dllexport) int myos_mutex_create_ex(int flags)
{
    return (int)myos_syscall1(NR_MUTEX_CREATE_EX, (long long)flags);
}

__declspec(dllexport) int myos_mutex_lock(int mutex_id)
{
    return (int)myos_syscall1(NR_MUTEX_LOCK, (long long)mutex_id);
}

__declspec(dllexport) int myos_mutex_unlock(int mutex_id)
{
    return (int)myos_syscall1(NR_MUTEX_UNLOCK, (long long)mutex_id);
}

__declspec(dllexport) void myos_mutex_destroy(int mutex_id)
{
    myos_syscall1(NR_MUTEX_DESTROY, (long long)mutex_id);
}

__declspec(dllexport) void *myos_mmap(void *addr, unsigned int size, unsigned int prot, unsigned int flags)
{
    return (void *)(uintptr_t)myos_syscall4(NR_MMAP,
        (long long)(uintptr_t)addr, (long long)size,
        (long long)prot, (long long)flags);
}

__declspec(dllexport) int myos_dlopen(const char *filename)
{
    return (int)myos_syscall1(NR_DLOPEN, (long long)(uintptr_t)filename);
}

__declspec(dllexport) void *myos_dlsym(int dll_handle, const char *symbol)
{
    return (void *)(uintptr_t)myos_syscall2(NR_DLSYM, (long long)dll_handle, (long long)(uintptr_t)symbol);
}

__declspec(dllexport) int myos_dlclose(int dll_handle)
{
    return (int)myos_syscall1(NR_DLCLOSE, (long long)dll_handle);
}

/* --- Task sleep --- */

__declspec(dllexport) void myos_task_sleep(int ms)
{
    myos_syscall1(NR_TASK_SLEEP, (long long)ms);
}

/* --- Shared memory --- */

__declspec(dllexport) void *myos_alloc_shared(unsigned int size)
{
    return (void *)(uintptr_t)myos_syscall1(NR_ALLOC_SHARED, (long long)size);
}

/* --- Task identity --- */

__declspec(dllexport) int myos_get_pid(void)
{
    return (int)myos_syscall0(NR_GET_PID);
}

/* --- Window registration (for cleanup on task exit) --- */

__declspec(dllexport) int myos_register_window(unsigned int win_id)
{
    return (int)myos_syscall1(NR_REGISTER_WINDOW, (long long)win_id);
}

__declspec(dllexport) int myos_unregister_window(unsigned int win_id)
{
    return (int)myos_syscall1(NR_UNREGISTER_WINDOW, (long long)win_id);
}

/* --- Message queues --- */

__declspec(dllexport) int myos_msgq_create(const char *name)
{
    return (int)myos_syscall1(NR_MSGQ_CREATE, (long long)(uintptr_t)name);
}

__declspec(dllexport) int myos_msgq_open(const char *name)
{
    return (int)myos_syscall1(NR_MSGQ_OPEN, (long long)(uintptr_t)name);
}

__declspec(dllexport) int myos_msgq_send(int qid, unsigned int type, const void *buf, unsigned int size)
{
    return (int)myos_syscall4(NR_MSGQ_SEND, (long long)qid, (long long)type,
                              (long long)(uintptr_t)buf, (long long)size);
}

/* 6-arg syscalls: naked functions to preserve user stack layout for args 5+6 */

#if defined(__aarch64__)
__declspec(dllexport) int myos_msgq_recv(int qid, unsigned int filter, void *buf,
                                          unsigned int max_size, unsigned int *out_type,
                                          unsigned int *out_sender)
{
    return (int)myos_svc6(NR_MSGQ_RECV, qid, filter, (long long)(uintptr_t)buf, max_size,
                          (long long)(uintptr_t)out_type, (long long)(uintptr_t)out_sender);
}
#else
__attribute__((naked))
__declspec(dllexport) int myos_msgq_recv(int qid, unsigned int filter, void *buf,
                                          unsigned int max_size, unsigned int *out_type,
                                          unsigned int *out_sender)
{
    __asm__ volatile(
        "mov %%rcx,%%r10\n\t"
        "mov %0,%%eax\n\t"
        "syscall\n\t"
        "ret"
        :
        : "i"(NR_MSGQ_RECV)
        : "rax", "r10");
}
#endif

#if defined(__aarch64__)
__declspec(dllexport) int myos_msgq_try_recv(int qid, unsigned int filter, void *buf,
                                          unsigned int max_size, unsigned int *out_type,
                                          unsigned int *out_sender)
{
    return (int)myos_svc6(NR_MSGQ_TRY_RECV, qid, filter, (long long)(uintptr_t)buf, max_size,
                          (long long)(uintptr_t)out_type, (long long)(uintptr_t)out_sender);
}
#else
__attribute__((naked))
__declspec(dllexport) int myos_msgq_try_recv(int qid, unsigned int filter, void *buf,
                                              unsigned int max_size, unsigned int *out_type,
                                              unsigned int *out_sender)
{
    __asm__ volatile(
        "mov %%rcx,%%r10\n\t"
        "mov %0,%%eax\n\t"
        "syscall\n\t"
        "ret"
        :
        : "i"(NR_MSGQ_TRY_RECV)
        : "rax", "r10");
}
#endif

__declspec(dllexport) int myos_msgq_close(int qid)
{
    return (int)myos_syscall1(NR_MSGQ_CLOSE, (long long)qid);
}

__declspec(dllexport) int myos_msgq_try_send(int qid, unsigned int type, const void *buf, unsigned int size)
{
    return (int)myos_syscall4(NR_MSGQ_TRY_SEND, (long long)qid, (long long)type,
                              (long long)(uintptr_t)buf, (long long)size);
}

/* --- Uptime --- */

__declspec(dllexport) uint32_t myos_uptime(void)
{
    return (uint32_t)myos_syscall0(NR_UPTIME);
}

__declspec(dllexport) uint64_t myos_timer_get_monotonic_us(void)
{
    return (uint64_t)myos_syscall0(NR_TIMER_GET_MONOTONIC_US);
}

/* --- Events --- */

__declspec(dllexport) int myos_event_create(int manual_reset, int initial_state)
{
    return (int)myos_syscall2(NR_EVENT_CREATE, (long long)manual_reset, (long long)initial_state);
}

__declspec(dllexport) int myos_event_set(int handle)
{
    return (int)myos_syscall1(NR_EVENT_SET, (long long)handle);
}

__declspec(dllexport) int myos_event_reset(int handle)
{
    return (int)myos_syscall1(NR_EVENT_RESET, (long long)handle);
}

int __attribute__((stdcall)) DllMain(void *hinstDLL, unsigned long fdwReason, void *lpvReserved)
{
    (void)hinstDLL; (void)fdwReason; (void)lpvReserved;
    return 1;
}
