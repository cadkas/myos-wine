/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * win32u_myos_init.c — Initialization entry point for win32u_myos.dll
 *
 * This DLL contains Wine's win32u code compiled for MyOS, plus our
 * server shim and display driver. It initializes everything in the
 * correct order on DLL_PROCESS_ATTACH.
 */

#include <stdint.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winternl.h"

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

/* Forward declarations from shim modules */
extern void myos_server_shim_init( void );
extern void myos_driver_init( void );
extern void myos_win32u_thread_detach( void );

/* Forward declarations from Wine win32u code */
extern void gdi_init( void );
extern void shared_session_init( void );

/* From class.c — must be set before any alloc_dc_attr calls */
extern SYSTEM_BASIC_INFORMATION system_info;

/* Use myos_print for debug output */
__declspec(dllimport) int myos_print(const char *str);

#define WINE_STARTUP_LOG_COMPONENT "WIN32U"
#include "startup_log.h"

/* ========================================================================
 * DLL entry point
 * ======================================================================== */

BOOL WINAPI DllMain( HINSTANCE inst, DWORD reason, void *reserved )
{
    (void)inst;
    (void)reserved;

    switch (reason) {
    case DLL_PROCESS_ATTACH:
        wine_startup_log_event("DllMain PROCESS_ATTACH enter");
        if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT) myos_print("[win32u_myos] DLL_PROCESS_ATTACH\n");

        /* 0. Populate system_info early — alloc_dc_attr needs AllocationGranularity */
        NtQuerySystemInformation( 0 /* SystemBasicInformation */, &system_info,
                                  sizeof(system_info), NULL );
        wine_startup_log_event("NtQuerySystemInformation SystemBasicInformation done");

        /* 1. Initialize server shim (window/handle tables, session memory) */
        myos_server_shim_init();
        wine_startup_log_event("myos_server_shim_init done");

        /* 1.5 Map shared session for client-side user handle validation */
        shared_session_init();
        wine_startup_log_event("shared_session_init done");

        /* 2. Initialize GDI subsystem (handle table, stock objects)
         *    This is Wine's gdi_init() from gdiobj.c */
        gdi_init();
        wine_startup_log_event("gdi_init done");

        /* 3. Initialize display driver (register with Wine) */
        myos_driver_init();
        wine_startup_log_event("myos_driver_init done");

        if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT) myos_print("[win32u_myos] Initialization complete\n");
        wine_startup_log_event("DllMain PROCESS_ATTACH leave");
        break;

    case DLL_PROCESS_DETACH:
        /* reserved != NULL: the process is terminating.  NtTerminateProcess(0) has ended every other
         * thread already, some of them maybe inside a USER call or their own DLL_THREAD_DETACH
         * (thread_detach -> destroy_thread_windows -> user_lock): locks they held stay held.  MSDN's
         * rule for this case: do not clean up, let the system reclaim everything.  thread_detach here
         * waited for the USER lock of a killed JVM thread until the kernel's 10 s exit deadline
         * (java -version on ARM, 2026-11-23).  So nothing that takes a lock or asks WIN32SRV:
         * win32srv_process_exit drops the process's windows and queues anyway.  reserved == NULL
         * (FreeLibrary) leaves the threads' state alone as before. */
        break;

    case DLL_THREAD_ATTACH:
        break;

    case DLL_THREAD_DETACH:
        myos_win32u_thread_detach();
        break;
    }

    return TRUE;
}
