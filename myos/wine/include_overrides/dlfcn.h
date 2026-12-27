/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* dlfcn.h - dlopen/dlsym/dlclose shim for Wine on MyOS
 * Routes to myos_dlopen/myos_dlsym/myos_dlclose syscalls
 * which call pe_dlopen/pe_dlsym/pe_dlclose in the kernel.
 */
#ifndef _DLFCN_H
#define _DLFCN_H

#include <stdint.h>

#define RTLD_NOW    2
#define RTLD_LAZY   1
#define RTLD_GLOBAL 0x100

#ifdef MYOS_ARM64EC
/* ARM64EC modules are loaded by ntdll's loader (signal_arm64ec.c), not by the kernel's */
extern void *myos_ec_dlopen(const char *name);
extern void *myos_ec_dlsym(void *module, const char *name);
static inline void *dlopen(const char *file, int mode) { (void)mode; return myos_ec_dlopen(file); }
static inline void *dlsym(void *handle, const char *name) { return myos_ec_dlsym(handle, name); }
static inline int dlclose(void *handle) { (void)handle; return 0; }
static inline char *dlerror(void) { return "dlopen: library not found"; }
#else
/* Provided by myos_thunks.c (MYOS.DLL) */
extern __declspec(dllimport) int   myos_dlopen(const char *filename);
extern __declspec(dllimport) void *myos_dlsym(int dll_handle, const char *symbol);
extern __declspec(dllimport) int   myos_dlclose(int dll_handle);

static inline void *dlopen(const char *file, int mode)
{
    (void)mode;
    if (!file) return (void*)0;
    int handle = myos_dlopen(file);
    if (handle <= 0) return (void*)0;
    return (void*)(uintptr_t)handle;
}

static inline void *dlsym(void *handle, const char *name)
{
    if (!handle || !name) return (void*)0;
    return myos_dlsym((int)(uintptr_t)handle, name);
}

static inline int dlclose(void *handle)
{
    if (!handle) return -1;
    return myos_dlclose((int)(uintptr_t)handle);
}

static inline char *dlerror(void)
{
    return "dlopen: library not found";
}
#endif /* MYOS_ARM64EC */

#endif
