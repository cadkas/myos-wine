/*
 * Copyright 2011-2013 André Hentschel
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <stdio.h>
#include "netstat.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(netstat);

static const WCHAR tcpstatesW[][16] = {
    L"???",
    L"CLOSED",
    L"LISTENING",
    L"SYN_SENT",
    L"SYN_RCVD",
    L"ESTABLISHED",
    L"FIN_WAIT1",
    L"FIN_WAIT2",
    L"CLOSE_WAIT",
    L"CLOSING",
    L"LAST_ACK",
    L"TIME_WAIT",
    L"DELETE_TCB",
};

/* =========================================================================
 *  Output a unicode string. Ideally this will go to the console
 *  and hence required WriteConsoleW to output it, however if file i/o is
 *  redirected, it needs to be WriteFile'd using OEM (not ANSI) format
 * ========================================================================= */
static int WINAPIV NETSTAT_wprintf(const WCHAR *format, ...)
{
    static WCHAR *output_bufW = NULL;
    static char  *output_bufA = NULL;
    static BOOL  toConsole    = TRUE;
    static BOOL  traceOutput  = FALSE;
#define MAX_WRITECONSOLE_SIZE 65535

    va_list parms;
    DWORD   nOut;
    int len;
    DWORD   res = 0;

    /*
     * Allocate buffer to use when writing to console
     * Note: Not freed - memory will be allocated once and released when
     * netstat ends
     */

    if (!output_bufW) output_bufW = HeapAlloc(GetProcessHeap(), 0,
                                              MAX_WRITECONSOLE_SIZE*sizeof(WCHAR));
    if (!output_bufW) {
        WINE_FIXME("Out of memory - could not allocate 2 x 64 KB buffers\n");
        return 0;
    }

    va_start(parms, format);
    len = wvsprintfW(output_bufW, format, parms);
    va_end(parms);

    /* Try to write as unicode all the time we think it's a console */
    if (toConsole) {
        res = WriteConsoleW(GetStdHandle(STD_OUTPUT_HANDLE),
                            output_bufW, len, &nOut, NULL);
    }

    /* If writing to console has failed (ever) we assume it's file
       i/o so convert to OEM codepage and output                  */
    if (!res) {
        BOOL usedDefaultChar = FALSE;
        DWORD convertedChars;

        toConsole = FALSE;

        /*
         * Allocate buffer to use when writing to file. Not freed, as above
         */
        if (!output_bufA) output_bufA = HeapAlloc(GetProcessHeap(), 0,
                                                  MAX_WRITECONSOLE_SIZE);
        if (!output_bufA) {
            WINE_FIXME("Out of memory - could not allocate 2 x 64 KB buffers\n");
            return 0;
        }

        /* Convert to OEM, then output */
        convertedChars = WideCharToMultiByte(GetOEMCP(), 0, output_bufW,
                                             len, output_bufA, MAX_WRITECONSOLE_SIZE,
                                             "?", &usedDefaultChar);
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), output_bufA, convertedChars,
                  &nOut, FALSE);
    }

    /* Trace whether screen or console */
    if (!traceOutput) {
        WINE_TRACE("Writing to console? (%d)\n", toConsole);
        traceOutput = TRUE;
    }
    return nOut;
}

static WCHAR *NETSTAT_load_message(UINT id) {
    static WCHAR msg[2048];

    if (!LoadStringW(GetModuleHandleW(NULL), id, msg, ARRAY_SIZE(msg))) {
        WINE_FIXME("LoadString failed with %ld\n", GetLastError());
        lstrcpyW(msg, L"Failed!");
    }
    return msg;
}

static BOOL show_all, show_pid, show_program;       /* -a, -o, -b (MyOS, 0167) */

/* "address:port"; the port in network order */
static WCHAR *NETSTAT_endpoint(WCHAR *out, int family, const void *addr, DWORD scope, DWORD port)
{
    WCHAR ip[INET6_ADDRSTRLEN], zone[16] = L"";

    if (!InetNtopW(family, addr, ip, ARRAY_SIZE(ip))) lstrcpyW(ip, L"?");
    if (family == AF_INET6 && scope) swprintf(zone, ARRAY_SIZE(zone), L"%%%lu", scope);
    swprintf(out, MAX_HOSTNAME_LEN + 32, family == AF_INET6 ? L"[%s%s]:%d" : L"%s%s:%d", ip, zone, ntohs((WORD)port));
    return out;
}

static void NETSTAT_line(const WCHAR *proto, const WCHAR *local, const WCHAR *remote, const WCHAR *state, DWORD pid)
{
    if (show_pid) NETSTAT_wprintf(L"  %-6s %-22s %-22s %-15s %lu\n", proto, local, remote, state, pid);
    else if (*state) NETSTAT_wprintf(L"  %-6s %-22s %-22s %s\n", proto, local, remote, state);
    else NETSTAT_wprintf(L"  %-6s %-22s %s\n", proto, local, remote);
    if (show_program)
    {
        WCHAR path[MAX_PATH], *name = NULL;
        DWORD len = ARRAY_SIZE(path);
        HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;

        if (process && QueryFullProcessImageNameW(process, 0, path, &len)) name = wcsrchr(path, '\\');
        if (name) NETSTAT_wprintf(L" [%s]\n", name + 1);
        else NETSTAT_wprintf(L" Can not obtain ownership information\n");
        if (process) CloseHandle(process);
    }
}

/* a table of iphlpapi; the caller frees it */
static void *NETSTAT_table(BOOL udp, int family)
{
    void *table = NULL;
    DWORD size = 4096, err;

    do
    {
        HeapFree(GetProcessHeap(), 0, table);
        if (!(table = HeapAlloc(GetProcessHeap(), 0, size))) return NULL;
        err = udp ? GetExtendedUdpTable(table, &size, TRUE, family, UDP_TABLE_OWNER_PID, 0)
                  : GetExtendedTcpTable(table, &size, TRUE, family, TCP_TABLE_OWNER_PID_ALL, 0);
        size += 1024;           /* it may grow until the next call */
    } while (err == ERROR_INSUFFICIENT_BUFFER);
    if (!err) return table;
    HeapFree(GetProcessHeap(), 0, table);
    return NULL;
}

static void NETSTAT_conn_header(void)
{
    WCHAR local[22], remote[22], state[22];
    NETSTAT_wprintf(L"\n%s\n\n", NETSTAT_load_message(IDS_TCP_ACTIVE_CONN));
    lstrcpyW(local, NETSTAT_load_message(IDS_TCP_LOCAL_ADDR));
    lstrcpyW(remote, NETSTAT_load_message(IDS_TCP_REMOTE_ADDR));
    lstrcpyW(state, NETSTAT_load_message(IDS_TCP_STATE));
    if (show_pid) NETSTAT_wprintf(L"  %-6s %-22s %-22s %-15s PID\n", NETSTAT_load_message(IDS_TCP_PROTO), local, remote, state);
    else NETSTAT_wprintf(L"  %-6s %-22s %-22s %s\n", NETSTAT_load_message(IDS_TCP_PROTO), local, remote, state);
}

static void NETSTAT_eth_stats(void)
{
    PMIB_IFTABLE table;
    DWORD err, size, i;
    DWORD octets[2], ucastpkts[2], nucastpkts[2], discards[2], errors[2], unknown;
    WCHAR recv[19];

    size = sizeof(MIB_IFTABLE);
    do
    {
        table = HeapAlloc(GetProcessHeap(), 0, size);
        err = GetIfTable(table, &size, FALSE);
        if (err != NO_ERROR) HeapFree(GetProcessHeap(), 0, table);
    } while (err == ERROR_INSUFFICIENT_BUFFER);

    if (err) return;

    NETSTAT_wprintf(NETSTAT_load_message(IDS_ETH_STAT));
    NETSTAT_wprintf(L"\n\n");
    lstrcpyW(recv, NETSTAT_load_message(IDS_ETH_RECV));
    NETSTAT_wprintf(L"                           %-19s %s\n\n", recv, NETSTAT_load_message(IDS_ETH_SENT));

    octets[0] = octets[1] = 0;
    ucastpkts[0] = ucastpkts[1] = 0;
    nucastpkts[0] = nucastpkts[1] = 0;
    discards[0] = discards[1] = 0;
    errors[0] = errors[1] = 0;
    unknown = 0;

    for (i = 0; i < table->dwNumEntries; i++)
    {
        octets[0] += table->table[i].dwInOctets;
        octets[1] += table->table[i].dwOutOctets;
        ucastpkts[0] += table->table[i].dwInUcastPkts;
        ucastpkts[1] += table->table[i].dwOutUcastPkts;
        nucastpkts[0] += table->table[i].dwInNUcastPkts;
        nucastpkts[1] += table->table[i].dwOutNUcastPkts;
        discards[0] += table->table[i].dwInDiscards;
        discards[1] += table->table[i].dwOutDiscards;
        errors[0] += table->table[i].dwInErrors;
        errors[1] += table->table[i].dwOutErrors;
        unknown += table->table[i].dwInUnknownProtos;
    }

    NETSTAT_wprintf(L"%-20s %14lu %15lu\n", NETSTAT_load_message(IDS_ETH_BYTES), octets[0], octets[1]);
    NETSTAT_wprintf(L"%-20s %14lu %15lu\n", NETSTAT_load_message(IDS_ETH_UNICAST), ucastpkts[0], ucastpkts[1]);
    NETSTAT_wprintf(L"%-20s %14lu %15lu\n", NETSTAT_load_message(IDS_ETH_NUNICAST), nucastpkts[0], nucastpkts[1]);
    NETSTAT_wprintf(L"%-20s %14lu %15lu\n", NETSTAT_load_message(IDS_ETH_DISCARDS), discards[0], discards[1]);
    NETSTAT_wprintf(L"%-20s %14lu %15lu\n", NETSTAT_load_message(IDS_ETH_ERRORS), errors[0], errors[1]);
    NETSTAT_wprintf(L"%-20s %14lu\n\n", NETSTAT_load_message(IDS_ETH_UNKNOWN), unknown);

    HeapFree(GetProcessHeap(), 0, table);
}

static void NETSTAT_tcp_table(int family)
{
    WCHAR local[MAX_HOSTNAME_LEN + 32], remote[MAX_HOSTNAME_LEN + 32];
    void *data = NETSTAT_table(FALSE, family);
    DWORD i;

    if (!data) return;
    for (i = 0; i < *(DWORD *)data; i++)
    {
        const MIB_TCPROW_OWNER_PID *v4 = &((MIB_TCPTABLE_OWNER_PID *)data)->table[i];
        const MIB_TCP6ROW_OWNER_PID *v6 = &((MIB_TCP6TABLE_OWNER_PID *)data)->table[i];
        DWORD state = family == AF_INET6 ? v6->dwState : v4->dwState;

        if ((state == MIB_TCP_STATE_LISTEN && !show_all) || state >= ARRAY_SIZE(tcpstatesW)) continue;
        if (family == AF_INET6)
        {
            NETSTAT_endpoint(local, family, v6->ucLocalAddr, v6->dwLocalScopeId, v6->dwLocalPort);
            NETSTAT_endpoint(remote, family, v6->ucRemoteAddr, v6->dwRemoteScopeId, state == MIB_TCP_STATE_LISTEN ? 0 : v6->dwRemotePort);
        }
        else
        {
            NETSTAT_endpoint(local, family, &v4->dwLocalAddr, 0, v4->dwLocalPort);
            NETSTAT_endpoint(remote, family, &v4->dwRemoteAddr, 0, state == MIB_TCP_STATE_LISTEN ? 0 : v4->dwRemotePort);
        }
        NETSTAT_line(L"TCP", local, remote, tcpstatesW[state], family == AF_INET6 ? v6->dwOwningPid : v4->dwOwningPid);
    }
    HeapFree(GetProcessHeap(), 0, data);
}

static void NETSTAT_tcp_stats(void)
{
    MIB_TCPSTATS stats;

    if (GetTcpStatistics(&stats) == NO_ERROR)
    {
        NETSTAT_wprintf(L"\n%s\n\n", NETSTAT_load_message(IDS_TCP_STAT));
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_ACTIVE_OPEN), stats.dwActiveOpens);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_PASSIV_OPEN), stats.dwPassiveOpens);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_FAILED_CONN), stats.dwAttemptFails);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_RESET_CONN),  stats.dwEstabResets);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_CURR_CONN),   stats.dwCurrEstab);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_SEGM_RECV),   stats.dwInSegs);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_SEGM_SENT),   stats.dwOutSegs);
        NETSTAT_wprintf(L"  %-35s = %lu\n", NETSTAT_load_message(IDS_TCP_SEGM_RETRAN), stats.dwRetransSegs);
    }
}

static void NETSTAT_udp_table(int family)
{
    WCHAR local[MAX_HOSTNAME_LEN + 32];
    void *data = NETSTAT_table(TRUE, family);
    DWORD i;

    if (!data) return;
    for (i = 0; i < *(DWORD *)data; i++)
    {
        const MIB_UDPROW_OWNER_PID *v4 = &((MIB_UDPTABLE_OWNER_PID *)data)->table[i];
        const MIB_UDP6ROW_OWNER_PID *v6 = &((MIB_UDP6TABLE_OWNER_PID *)data)->table[i];

        if (family == AF_INET6) NETSTAT_endpoint(local, family, v6->ucLocalAddr, v6->dwLocalScopeId, v6->dwLocalPort);
        else NETSTAT_endpoint(local, family, &v4->dwLocalAddr, 0, v4->dwLocalPort);
        NETSTAT_line(L"UDP", local, L"*:*", L"", family == AF_INET6 ? v6->dwOwningPid : v4->dwOwningPid);
    }
    HeapFree(GetProcessHeap(), 0, data);
}

static void NETSTAT_udp_stats(void)
{
    MIB_UDPSTATS stats;

    if (GetUdpStatistics(&stats) == NO_ERROR)
    {
        NETSTAT_wprintf(L"\n%s\n\n", NETSTAT_load_message(IDS_UDP_STAT));
        NETSTAT_wprintf(L"  %-21s = %lu\n", NETSTAT_load_message(IDS_UDP_DGRAMS_RECV), stats.dwInDatagrams);
        NETSTAT_wprintf(L"  %-21s = %lu\n", NETSTAT_load_message(IDS_UDP_NO_PORTS), stats.dwNoPorts);
        NETSTAT_wprintf(L"  %-21s = %lu\n", NETSTAT_load_message(IDS_UDP_RECV_ERRORS), stats.dwInErrors);
        NETSTAT_wprintf(L"  %-21s = %lu\n", NETSTAT_load_message(IDS_UDP_DGRAMS_SENT),  stats.dwOutDatagrams);
    }
}

static NETSTATPROTOCOLS NETSTAT_get_protocol(WCHAR name[])
{
    if (!wcsicmp(name, L"IP")) return PROT_IP;
    if (!wcsicmp(name, L"IPv6")) return PROT_IPV6;
    if (!wcsicmp(name, L"ICMP")) return PROT_ICMP;
    if (!wcsicmp(name, L"ICMPv6")) return PROT_ICMPV6;
    if (!wcsicmp(name, L"TCP")) return PROT_TCP;
    if (!wcsicmp(name, L"TCPv6")) return PROT_TCPV6;
    if (!wcsicmp(name, L"UDP")) return PROT_UDP;
    if (!wcsicmp(name, L"UDPv6")) return PROT_UDPV6;
    return PROT_UNKNOWN;
}

static int NETSTAT_usage(void)
{
    NETSTAT_wprintf(L"\nNETSTAT [-a] [-b] [-e] [-n] [-o] [-p TCP|UDP|TCPv6|UDPv6] [-s] [seconds]\n\n"
                    L"  -a         connections and listening ports\n  -b         the program behind each of them\n  -e         Ethernet statistics\n"
                    L"  -n         addresses and ports as numbers\n  -o         the process behind each of them (PID)\n"
                    L"  -p         one protocol only\n  -s         statistics for each protocol\n  seconds    shows it again and again, Ctrl+C ends\n\n");
    return 1;
}

int __cdecl wmain(int argc, WCHAR *argv[])
{
    WSADATA wsa_data;
    BOOL output_stats = FALSE, eth_stats = FALSE;
    NETSTATPROTOCOLS protocol = PROT_UNKNOWN;
    DWORD interval = 0;
    int i;

    if (WSAStartup(MAKEWORD(2, 2), &wsa_data))
    {
        WINE_ERR("WSAStartup failed: %d\n", WSAGetLastError());
        return 1;
    }

    for (i = 1; i < argc; i++)
    {
        const WCHAR *p = argv[i];

        if (*p != '-' && *p != '/')
        {
            if ((interval = wcstoul(p, NULL, 10))) continue;
            return NETSTAT_usage();
        }
        if (!p[1]) return NETSTAT_usage();
        while (*++p) switch (towlower(*p))
        {
        case 'a': show_all = TRUE; break;
        case 'b': show_program = TRUE; break;
        case 'e': eth_stats = TRUE; break;
        case 'n': case 'f': case 'q': case 't': case 'x': case 'y': break;      /* numbers are what is shown anyway */
        case 'o': show_pid = TRUE; break;
        case 's': output_stats = TRUE; break;
        case 'p':
            if (++i >= argc || (protocol = NETSTAT_get_protocol(argv[i])) == PROT_UNKNOWN) return NETSTAT_usage();
            p = L"p";
            break;
        default: return NETSTAT_usage();
        }
    }

    for (;;)
    {
        if (eth_stats) NETSTAT_eth_stats();
        if (output_stats)
        {
            if (protocol == PROT_UNKNOWN || protocol == PROT_TCP) NETSTAT_tcp_stats();
            if (protocol == PROT_UNKNOWN || protocol == PROT_UDP) NETSTAT_udp_stats();
        }
        if ((!eth_stats && !output_stats) || (output_stats && protocol != PROT_UNKNOWN))
        {
            NETSTAT_conn_header();
            if (protocol == PROT_UNKNOWN || protocol == PROT_TCP) NETSTAT_tcp_table(AF_INET);
            if (protocol == PROT_UNKNOWN || protocol == PROT_TCPV6) NETSTAT_tcp_table(AF_INET6);
            if ((protocol == PROT_UNKNOWN && show_all) || protocol == PROT_UDP) NETSTAT_udp_table(AF_INET);
            if ((protocol == PROT_UNKNOWN && show_all) || protocol == PROT_UDPV6) NETSTAT_udp_table(AF_INET6);
        }
        if (!interval) break;
        Sleep(interval * 1000);
    }

    return 0;
}
