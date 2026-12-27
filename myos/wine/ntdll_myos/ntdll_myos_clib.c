/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_clib.c — DLL entry point only
 *
 * All C library functions (memcpy, strlen, wcslen etc.) are now provided
 * by Wine's string.c and wcstring.c PE source files.
 * This file only provides the DLL entry point.
 */
#include <stdint.h>
#include <stddef.h>

typedef void *HANDLE;
typedef unsigned long DWORD;
typedef int BOOL;
typedef long NTSTATUS;

/* Wine's loader.c defines __wine_unix_call_dispatcher = NULL. On MyOS
 * there is no Unix host, so we install a stub that returns STATUS_UNSUCCESSFUL
 * (0xC0000001) to make Wine's virtual_unwind() fall through to RtlVirtualUnwind2
 * instead of crashing on a NULL function-pointer call. */
extern void *__wine_unix_call_dispatcher;
extern void *__wine_unix_call_dispatcher_arm64ec;
extern void __cdecl myos_registry_shutdown(void);

extern void *ntdll_afd_unix_handle(void);
extern NTSTATUS ntdll_afd_unix_call(unsigned int code, void *args);
extern void *ntdll_schannel_unix_handle(void);
extern NTSTATUS ntdll_schannel_unix_call(unsigned int code, void *args);
extern void *ntdll_crypt32_unix_handle(void);
extern void *ntdll_bcrypt_unix_handle(void);
extern NTSTATUS ntdll_bcrypt_unix_call(unsigned int code, void *args);
extern NTSTATUS ntdll_crypt32_unix_call(unsigned int code, void *args);
extern void *ntdll_dwrite_unix_handle(void);
extern NTSTATUS ntdll_dwrite_unix_call(unsigned int code, void *args);

static NTSTATUS __attribute__((ms_abi))
myos_unix_call_stub(void *handle, unsigned int code, void *args)
{
#if defined(MYOS_HAS_WOW64)
    {
        extern void *myos_wow64_ntdll_unix_handle(void);
        extern NTSTATUS myos_wow64_ntdll_unix_call(unsigned int code, void *args);
        extern int ntdll_wow64_unix_call(void *handle, unsigned int code, void *args, NTSTATUS *status);
        NTSTATUS wow_status;
        if (handle && handle == myos_wow64_ntdll_unix_handle())
            return myos_wow64_ntdll_unix_call(code, args);
        if (handle && ntdll_wow64_unix_call(handle, code, args, &wow_status))
            return wow_status;
    }
#endif
    if (handle && handle == ntdll_afd_unix_handle())
        return ntdll_afd_unix_call(code, args);
    if (handle && handle == ntdll_schannel_unix_handle())
        return ntdll_schannel_unix_call(code, args);
    if (handle && handle == ntdll_crypt32_unix_handle())
        return ntdll_crypt32_unix_call(code, args);
    if (handle && handle == ntdll_bcrypt_unix_handle())
        return ntdll_bcrypt_unix_call(code, args);
    if (handle && handle == ntdll_dwrite_unix_handle())
        return ntdll_dwrite_unix_call(code, args);
    {
        /* Generic unix library DLL (winemyos.drv, ...): the handle is the
         * module's exported __wine_unix_call_funcs[] table. */
        extern int myos_generic_unixlib_is_handle(const void *handle);
        typedef NTSTATUS (*unixlib_entry_fn)(void *args);
        if (handle && myos_generic_unixlib_is_handle(handle))
            return ((const unixlib_entry_fn *)handle)[code](args);
    }
    (void)handle; (void)code; (void)args;
    return (NTSTATUS)0xC0000001L; /* STATUS_UNSUCCESSFUL */
}

#ifdef MYOS_ARM64EC
/* ARM64EC: the x86-64 emulator is loaded before anything calls ntdll's entry point and asks
 * for the dispatcher at once; signal_arm64ec.c initialises the ARM64EC pointer with a thunk
 * that jumps through the pointer itself (Wine's Unix side swaps the two at start). */
void myos_ec_unix_dispatch_init(void) {
    __wine_unix_call_dispatcher_arm64ec = (void *)myos_unix_call_stub;
    __wine_unix_call_dispatcher = (void *)myos_unix_call_stub;
}
#endif

BOOL __stdcall DllMainCRTStartup(HANDLE hDll, DWORD reason, void *reserved) {
    (void)hDll; (void)reserved;
    if (reason == 1 /* DLL_PROCESS_ATTACH */) {
        /* Install Unix call dispatcher stub — overrides loader.c's NULL init. */
        if (!__wine_unix_call_dispatcher)
            __wine_unix_call_dispatcher = (void *)myos_unix_call_stub;
        if (!__wine_unix_call_dispatcher_arm64ec)
            __wine_unix_call_dispatcher_arm64ec = (void *)myos_unix_call_stub;
    } else if (reason == 0 /* DLL_PROCESS_DETACH */ && !reserved) {
        /* only on an unload: at process termination (reserved != NULL) the other threads are gone,
         * possibly holding the registry caches' locks, and the kernel closes every handle anyway
         * (MSDN's rule; since 2026-11-23 the detach really runs at exit, see NtTerminateProcess) */
        myos_registry_shutdown();
    }
    return 1;
}
BOOL __stdcall DllMain(HANDLE hDll, DWORD reason, void *reserved) {
    return DllMainCRTStartup(hDll, reason, reserved);
}
