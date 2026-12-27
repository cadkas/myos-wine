/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include "myos.h"
#include "wine/server.h"
#include "../ntdll_myos/ntdll_myos_wineserver.h"

#ifndef MYOS_WINE_SERVER_BACKEND_WINESERVER
#define MYOS_WINE_SERVER_BACKEND_WINESERVER 0
#endif

extern unsigned int __cdecl myos_server_shim_call(void *req_ptr);

static int backend_name_is(const char *value, const char *name)
{
    while (*value && *name)
    {
        char a = *value;
        char b = *name;

        if (a >= 'A' && a <= 'Z') a = a - 'A' + 'a';
        if (b >= 'A' && b <= 'Z') b = b - 'A' + 'a';
        if (a != b) return 0;
        value++;
        name++;
    }
    return !*value && !*name;
}

static int use_wineserver_backend(void)
{
    /* cached: this selector runs on every request and getenv is a syscall (222k calls per Firefox load) */
    static const char *override_cached;
    static int override_known;
    if (!override_known) { override_cached = myos_getenv("MYOS_WINE_SERVER_BACKEND"); override_known = 1; }
    const char *override = override_cached;

    if (override && override[0])
    {
        if (backend_name_is(override, "wineserver")) return 1;
        if (backend_name_is(override, "shim")) return 0;
    }

#if MYOS_WINE_SERVER_BACKEND_WINESERVER
    return 1;
#else
    return 0;
#endif
}

int __cdecl myos_win32u_server_uses_wineserver(void)
{
    return use_wineserver_backend();
}

static void log_backend_once(int wineserver)
{
    static int logged;

    if (logged) return;
    logged = 1;
    myos_print(wineserver ?
               "[WIN32U-BACKEND] wine_server_call -> wineserver\n" :
               "[WIN32U-BACKEND] wine_server_call -> shim\n");
}

unsigned int __cdecl wine_server_call(void *req_ptr)
{
    int wineserver = use_wineserver_backend();

    log_backend_once(wineserver);
    if (wineserver)
        return myos_wineserver_transport_call(req_ptr);
    return myos_server_shim_call(req_ptr);
}

int __cdecl myos_wine_server_runtime_send_fd(unsigned int server_tid, int fd)
{
    int wineserver = use_wineserver_backend();

    log_backend_once(wineserver);
    if (wineserver)
        return myos_wineserver_transport_send_fd(server_tid, fd);
    return 0;
}
