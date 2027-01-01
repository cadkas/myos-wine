/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_nsi.c - \Device\Nsi (the Network Store Interface) and dnsapi.dll's Unix side
 *
 * Wine's iphlpapi.dll (GetAdaptersAddresses, GetAdaptersInfo, GetIfTable(2), GetIpAddrTable,
 * GetIpForwardTable(2), GetBestRoute, ConvertInterface*, NotifyAddrChange, ...) reads every
 * table through nsi.dll, which sends IOCTL_NSIPROXY_WINE_* to the device \\.\Nsi.  On Linux the
 * driver nsiproxy.sys answers them from getifaddrs / netlink / /proc; here the tables come from
 * the kernel's network configuration (myos_net_getconfig / myos_net_getconfig6, myos_wlan_ctl):
 *
 *   index 1  "Loopback Pseudo-Interface 1": 127.0.0.1/8, ::1/128
 *   index 2  the machine's network adapter ("Ethernet" or "WLAN"), when there is one: its IPv4
 *            address with default / subnet / host routes, its IPv6 link-local and global address
 *            with their routes
 *
 * Tables (wine/nsi.h): NDIS ifinfo + index-to-luid; IPv4/IPv6 unicast, forward, interface,
 * compartment, ipstats and icmpstats (zero counters), TCP connections and UDP sockets with their processes
 * (myos_net_conns).  The IPv4/IPv6 neighbour tables enumerate empty.  The
 * structures are Wine's; nsi.dll of a 32-bit (WoW64) process sends the same layouts, so one
 * implementation serves both.  IOCTL_NSIPROXY_WINE_CHANGE_NOTIFICATION (NotifyAddrChange,
 * NotifyIpInterfaceChange, ...) stays pending until the configuration changes (a watcher thread
 * compares it every 2 s), the request is cancelled or the handle is closed.
 *
 * Second half: dnsapi.dll's Unix library (DnsQueryConfig: DNS servers and search list;
 * DnsQuery_*: a DNS client over the MyOS UDP / TCP sockets).  GetAdaptersAddresses asks
 * DnsQueryConfig for the servers of every adapter and fails as a whole when that fails.
 */

#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "dll_debug.h"
#include <stddef.h>
#include "../../userland/netnames.h"
#define NSI_NAME 96

extern int __attribute__((cdecl)) _snprintf(char *str, size_t len, const char *format, ...);
extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
extern NTSTATUS __stdcall NtResetEvent(HANDLE, PVOID);
extern NTSTATUS __stdcall NtQuerySystemTime(PLARGE_INTEGER SystemTime);
extern void *RtlFindExportedRoutineByName(void *module, const char *name);

#ifndef STATUS_INSUFFICIENT_RESOURCES
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#endif
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#endif

#define NSI_IOCTL_ENUMERATE_ALL       0x00121000u   /* CTL_CODE(FILE_DEVICE_NETWORK, 0x400, METHOD_BUFFERED, 0) */
#define NSI_IOCTL_GET_ALL_PARAMETERS  0x00121004u
#define NSI_IOCTL_GET_PARAMETER       0x00121008u
#define NSI_IOCTL_ICMP_ECHO           0x0012100Cu
#define NSI_IOCTL_CHANGE_NOTIFICATION 0x00121010u

/* ======================================================================================
 * The structures (wine/nsi.h, ifdef.h, nldef.h).  The sizes are checked against Wine's own
 * headers by build/nsi_layout_check.sh.
 * ====================================================================================== */

typedef struct { uint32_t d1; uint16_t d2, d3; uint8_t d4[8]; } nsi_guid_t;

#define NSI_STR_CHARS 257                                      /* IF_MAX_STRING_SIZE + 1 */
typedef struct { uint16_t len; uint16_t str[NSI_STR_CHARS]; } nsi_counted_string_t;   /* IF_COUNTED_STRING */
typedef struct { uint16_t len; uint8_t addr[32]; } nsi_phys_addr_t;                     /* IF_PHYSICAL_ADDRESS */

typedef struct {
    nsi_guid_t network_guid;
    uint32_t admin_status;
    nsi_counted_string_t alias;
    nsi_phys_addr_t phys_addr;
    uint16_t pad;
    nsi_counted_string_t name2;
    uint32_t unk;
} nsi_ifinfo_rw_t;

typedef struct {
    uint32_t oper_status;
    uint32_t flags;                 /* bit 1: not_media_conn */
    uint32_t media_conn_state;
    uint32_t unk;
    uint32_t mtu;
    uint64_t xmit_speed;
    uint64_t rcv_speed;
    uint64_t unk2[3];
    uint64_t counters[18];          /* in_discards .. out_bcast_octs */
    uint64_t unk4;
} nsi_ifinfo_dyn_t;

typedef struct {
    uint32_t if_index;
    nsi_counted_string_t descr;
    uint32_t type;
    uint32_t access_type;
    uint32_t unk;
    uint32_t conn_type;
    nsi_guid_t if_guid;
    uint16_t conn_present;
    nsi_phys_addr_t perm_phys_addr;
    uint32_t flags;                 /* bit 0: hw */
    uint32_t media_type;
    uint32_t phys_medium_type;
} nsi_ifinfo_static_t;

typedef struct { uint64_t luid; uint8_t addr[4]; uint32_t pad; } nsi_ipv4_unicast_key_t;
typedef struct { uint64_t luid; uint8_t addr[16]; } nsi_ipv6_unicast_key_t;
typedef struct {
    uint32_t preferred_lifetime, valid_lifetime, prefix_origin, suffix_origin, on_link_prefix, unk[2];
} nsi_unicast_rw_t;
typedef struct { uint32_t scope_id, dad_state; } nsi_unicast_dyn_t;
typedef struct { uint64_t creation_time; } nsi_unicast_static_t;

typedef struct {
    uint32_t unk; uint8_t prefix[4]; uint8_t prefix_len; uint8_t unk2[3]; uint32_t unk3[3];
    uint64_t luid; uint64_t luid2; uint8_t next_hop[4]; uint32_t pad;
} nsi_ipv4_forward_key_t;
typedef struct {
    uint32_t unk; uint8_t prefix[16]; uint8_t prefix_len; uint8_t unk2[3]; uint32_t unk3[3]; uint32_t pad;
    uint64_t luid; uint64_t luid2; uint8_t next_hop[16];
} nsi_ipv6_forward_key_t;
typedef struct {
    uint32_t site_prefix_len, valid_lifetime, preferred_lifetime, metric, protocol;
    uint8_t loopback, autoconf, publish, immortal;
    uint8_t unk[4];
    uint32_t unk2;
} nsi_forward_rw_t;
typedef struct { uint32_t age; uint32_t unk[3]; uint8_t addr2[4]; } nsi_ipv4_forward_dyn_t;
typedef struct { uint32_t age; uint32_t unk[3]; uint8_t addr2[16]; } nsi_ipv6_forward_dyn_t;
typedef struct { uint32_t origin; uint32_t if_index; } nsi_forward_static_t;

typedef struct { uint64_t luid; } nsi_ip_interface_key_t;
typedef struct {
    uint32_t unk1[5];
    uint32_t router_discovery_behaviour;
    uint32_t unk2;
    uint32_t metric;
    uint32_t base_reachable_time;
    uint32_t retransmit_time;
    uint32_t path_mtu_discovery_timeout;
    uint32_t dad_transmits;
    uint32_t link_local_address_behavior;
    uint32_t link_local_address_timeout;
    uint32_t zone_indices[16];      /* ScopeLevelCount */
    uint32_t mtu;
    uint32_t site_prefix_len;
    uint32_t unk3[28];
} nsi_ip_interface_rw_t;
typedef struct {
    uint32_t if_index;
    uint32_t unk1;
    uint32_t supports_wakeup_patterns;
    uint32_t reachable_time;
    uint32_t connected;
    uint32_t unk2[3];
    uint8_t  transmit_offload;      /* NL_INTERFACE_OFFLOAD_ROD: eight BOOLEAN bit fields */
    uint8_t  pad[3];
    uint32_t unk3[13];
} nsi_ip_interface_dyn_t;
typedef struct { uint32_t unk[8]; } nsi_ip_interface_static_t;

typedef struct { uint32_t not_forwarding, unk, default_ttl, unk2; } nsi_ip_cmpt_rw_t;
typedef struct { uint32_t num_ifs, num_routes, unk, num_addrs; } nsi_ip_cmpt_dyn_t;

typedef struct { uint16_t length; uint16_t pad; uint32_t type; uint8_t guid[16]; } nsi_moduleid_t;   /* NPI_MODULEID */
typedef struct {
    nsi_moduleid_t module;
    uint32_t first_arg, second_arg, table, key_size, rw_size, dynamic_size, static_size, count;
} nsi_enum_in_t;
typedef struct {
    nsi_moduleid_t module;
    uint32_t first_arg, table, key_size, rw_size, dynamic_size, static_size;
    uint8_t key[];
} nsi_get_all_in_t;
typedef struct {
    nsi_moduleid_t module;
    uint32_t first_arg, table, key_size, param_type, data_offset;
    uint8_t key[];
} nsi_get_param_in_t;
typedef struct { nsi_moduleid_t module; uint32_t table; } nsi_notify_in_t;

_Static_assert(sizeof(nsi_counted_string_t) == 516, "IF_COUNTED_STRING");
_Static_assert(sizeof(nsi_phys_addr_t) == 34, "IF_PHYSICAL_ADDRESS");
_Static_assert(sizeof(nsi_ifinfo_rw_t) == 1092, "nsi_ndis_ifinfo_rw");
_Static_assert(sizeof(nsi_ifinfo_dyn_t) == 216, "nsi_ndis_ifinfo_dynamic");
_Static_assert(sizeof(nsi_ifinfo_static_t) == 600, "nsi_ndis_ifinfo_static");
_Static_assert(offsetof(nsi_ifinfo_static_t, if_guid) == 536, "if_guid");
_Static_assert(offsetof(nsi_ifinfo_static_t, perm_phys_addr) == 554, "perm_phys_addr");
_Static_assert(sizeof(nsi_ipv4_unicast_key_t) == 16 && sizeof(nsi_ipv6_unicast_key_t) == 24, "unicast keys");
_Static_assert(sizeof(nsi_unicast_rw_t) == 28, "nsi_ip_unicast_rw");
_Static_assert(sizeof(nsi_ipv4_forward_key_t) == 48 && sizeof(nsi_ipv6_forward_key_t) == 72, "forward keys");
_Static_assert(offsetof(nsi_ipv6_forward_key_t, luid) == 40, "ipv6 forward luid");
_Static_assert(sizeof(nsi_forward_rw_t) == 32, "nsi_ip_forward_rw");
_Static_assert(sizeof(nsi_ipv4_forward_dyn_t) == 20 && sizeof(nsi_ipv6_forward_dyn_t) == 32, "forward dynamic");
_Static_assert(sizeof(nsi_ip_interface_rw_t) == 240, "nsi_ip_interface_rw");
_Static_assert(sizeof(nsi_ip_interface_dyn_t) == 88, "nsi_ip_interface_dynamic");
_Static_assert(sizeof(nsi_moduleid_t) == 24, "NPI_MODULEID");
_Static_assert(sizeof(nsi_enum_in_t) == 56, "nsiproxy_enumerate_all");
_Static_assert(offsetof(nsi_get_all_in_t, key) == 48, "nsiproxy_get_all_parameters");
_Static_assert(offsetof(nsi_get_param_in_t, key) == 44, "nsiproxy_get_parameter");

#define IF_TYPE_ETHERNET_CSMACD   6
#define IF_TYPE_SOFTWARE_LOOPBACK 24
#define IF_TYPE_IEEE80211         71

/* ======================================================================================
 * The interfaces, from the kernel's configuration
 * ====================================================================================== */

typedef struct {
    uint32_t index;
    uint32_t type;                  /* IF_TYPE_* */
    uint64_t luid;
    nsi_guid_t guid;
    int      up;                    /* operational, medium connected */
    uint32_t mtu;
    uint64_t speed;
    uint32_t metric;                /* interface metric */
    uint8_t  mac[6];
    int      mac_len;
    const char *alias, *descr;
    uint8_t  ip4[4], gw4[4];
    int      plen4, has_ip4, has_gw4;
    uint8_t  ll6[16], ip6[16], gw6[16];
    int      plen6, has_ll6, has_ip6, has_gw6;
} nsi_if_t;

typedef struct {
    nsi_if_t ifs[2];
    int      count;
    char     nic_descr[NSI_NAME], wlan_descr[NSI_NAME];
} nsi_snap_t;

static volatile int nsi_lock_word;
static void nsi_lock(void)   { while (__sync_lock_test_and_set(&nsi_lock_word, 1)) myos_sleep(0); }
static void nsi_unlock(void) { __sync_lock_release(&nsi_lock_word); }

static int nsi_nonzero(const uint8_t *p, int n)
{
    for (int i = 0; i < n; i++) if (p[i]) return 1;
    return 0;
}

static uint64_t nsi_make_luid(uint32_t type, uint32_t netluid_index)
{
    return ((uint64_t)type << 48) | ((uint64_t)(netluid_index & 0xffffff) << 24);
}

static int nsi_prefix_len(const uint8_t *mask, int n)
{
    int len = 0;
    for (int i = 0; i < n; i++)
        for (int b = 7; b >= 0; b--) {
            if (!(mask[i] & (1 << b))) return len;
            len++;
        }
    return len;
}

static void nsi_mask_prefix(uint8_t *out, const uint8_t *addr, int n, int plen)
{
    for (int i = 0; i < n; i++) {
        int bits = plen - i * 8;
        uint8_t m = bits >= 8 ? 0xff : bits <= 0 ? 0 : (uint8_t)(0xff << (8 - bits));
        out[i] = addr[i] & m;
    }
}

static int nsi_contains(const char *s, const char *sub)
{
    for (; *s; s++) {
        int i = 0;
        while (sub[i] && s[i] == sub[i]) i++;
        if (!sub[i]) return 1;
    }
    return 0;
}

/* the wired adapter's name (Windows' driver names for the models MyOS drives); cached for 10 s,
 * a device scan (index 0) reads the PCI configuration of every function */
static char nsi_wired_name[NSI_NAME];
static char nsi_wlan_name[NSI_NAME];
static int nsi_wired_have = -1;
static uint32_t nsi_wired_time;

/* the adapters in use: is there a wired one, and what are the wired one and the WLAN adapter called (userland/netnames.h) */
static void nsi_adapter_lookup(int *have, char *name, char *wlan, int cap)
{
    uint32_t now = myos_uptime();
    nsi_lock();
    int fresh = nsi_wired_have >= 0 && now - nsi_wired_time < 1000;
    if (fresh) {
        *have = nsi_wired_have;
        memcpy(name, nsi_wired_name, (size_t)cap); name[cap - 1] = 0;
        memcpy(wlan, nsi_wlan_name, (size_t)cap); wlan[cap - 1] = 0;
    }
    nsi_unlock();
    if (fresh) return;

    myos_device_info_t d;
    const char *lan = NULL, *radio = NULL;
    for (uint32_t i = 0; i < 512 && myos_device_enum(i, &d) == 0; i++) {
        if (!(d.flags & 1)) continue;
        int usb = d.bus == MYOS_DEV_BUS_USB;
        int is_wlan = (d.bus == MYOS_DEV_BUS_PCI && (d.class_code >> 8) == 0x0280) ||
                      (usb && d.driver[0] && !nsi_contains(d.driver, "usb-") && net_name(1, d.vendor, d.device, 1) != NULL);
        int is_lan = (d.bus == MYOS_DEV_BUS_PCI && (d.class_code >> 8) == 0x0200) || (d.bus == MYOS_DEV_BUS_VIRTIO && d.class_code == 1) || (usb && nsi_contains(d.driver, "usb-net"));
        if (is_wlan && !radio) radio = net_name(usb, d.vendor, d.device, 1);
        if (is_lan && !lan) lan = net_name(usb, d.vendor, d.device, 0);
    }
    int any = lan != NULL;
    if (!lan) lan = "MyOS network adapter";
    if (!radio) radio = "Wireless LAN Adapter";
    nsi_lock();
    nsi_wired_have = any;
    nsi_wired_time = now;
    size_t n = 0;
    while (lan[n] && n + 1 < sizeof(nsi_wired_name)) { nsi_wired_name[n] = lan[n]; n++; }
    nsi_wired_name[n] = 0;
    n = 0;
    while (radio[n] && n + 1 < sizeof(nsi_wlan_name)) { nsi_wlan_name[n] = radio[n]; n++; }
    nsi_wlan_name[n] = 0;
    *have = any;
    memcpy(name, nsi_wired_name, (size_t)cap); name[cap - 1] = 0;
    memcpy(wlan, nsi_wlan_name, (size_t)cap); wlan[cap - 1] = 0;
    nsi_unlock();
}

static void nsi_snapshot(nsi_snap_t *s)
{
    myos_net_config_t c;
    myos_net_config6_t c6;
    char wlan[256];
    nsi_if_t *lo, *nic;

    memset(s, 0, sizeof(*s));
    memset(&c, 0, sizeof(c));
    memset(&c6, 0, sizeof(c6));
    myos_net_getconfig(&c);
    myos_net_getconfig6(&c6);

    lo = &s->ifs[0];
    lo->index = 1;
    lo->type = IF_TYPE_SOFTWARE_LOOPBACK;
    lo->luid = nsi_make_luid(IF_TYPE_SOFTWARE_LOOPBACK, 0);
    lo->guid.d1 = 0x4d594f53; lo->guid.d2 = 1; lo->guid.d3 = IF_TYPE_SOFTWARE_LOOPBACK;
    { static const uint8_t g[8] = { 0xb1, 0x5e, 0x80, 0x6e, 0x6f, 0x6e, 0x69, 0x63 }; memcpy(lo->guid.d4, g, 8); }
    lo->up = 1;
    lo->mtu = 0xffffffff;
    lo->speed = 1073741824;
    lo->metric = 75;
    lo->alias = "Loopback Pseudo-Interface 1";
    lo->descr = "Software Loopback Interface 1";
    lo->ip4[0] = 127; lo->ip4[3] = 1; lo->plen4 = 8; lo->has_ip4 = 1;
    lo->ip6[15] = 1; lo->plen6 = 128; lo->has_ip6 = 1;
    s->count = 1;

    int has_mac = nsi_nonzero(c.mac, 6);
    int has_ll6 = nsi_nonzero(c6.linklocal, 16);
    if (!has_mac && !c.ip && !has_ll6 && !c6.configured6) return;

    wlan[0] = 0;
    int wlan_rc = myos_wlan_ctl(3, wlan, sizeof(wlan));
    wlan[sizeof(wlan) - 1] = 0;
    int wired = 0;
    nsi_adapter_lookup(&wired, s->nic_descr, s->wlan_descr, NSI_NAME);
    int wifi = !(c.flags & 0x02 /* MYOS_NET_WIRED */) && wlan_rc >= 0 && (nsi_contains(wlan, ", connected") || !wired);

    nic = &s->ifs[1];
    nic->index = 2;
    nic->type = wifi ? IF_TYPE_IEEE80211 : IF_TYPE_ETHERNET_CSMACD;
    nic->luid = nsi_make_luid(nic->type, 1);
    nic->guid.d1 = 0x4d594f53; nic->guid.d2 = 2; nic->guid.d3 = (uint16_t)nic->type;
    nic->guid.d4[0] = 0x80; nic->guid.d4[1] = 0x6e;
    memcpy(nic->guid.d4 + 2, c.mac, 6);
    nic->up = c.ip != 0 || c6.configured6;
    nic->mtu = 1500;
    nic->speed = wifi ? 866700000ULL : 1000000000ULL;
    nic->metric = wifi ? 35 : 25;
    memcpy(nic->mac, c.mac, 6);
    nic->mac_len = has_mac ? 6 : 0;
    nic->alias = wifi ? "WLAN" : "Ethernet";
    nic->descr = wifi ? s->wlan_descr : s->nic_descr;
    if (c.ip) {
        memcpy(nic->ip4, &c.ip, 4);
        nic->plen4 = c.netmask ? nsi_prefix_len((const uint8_t *)&c.netmask, 4) : 24;
        nic->has_ip4 = 1;
        if (c.gateway) { memcpy(nic->gw4, &c.gateway, 4); nic->has_gw4 = 1; }
    }
    if (has_ll6) { memcpy(nic->ll6, c6.linklocal, 16); nic->has_ll6 = 1; }
    if (c6.configured6 && nsi_nonzero(c6.ip6, 16)) {
        memcpy(nic->ip6, c6.ip6, 16);
        nic->plen6 = (c6.prefix_len && c6.prefix_len <= 128) ? c6.prefix_len : 64;
        nic->has_ip6 = 1;
    }
    if (c6.configured6 && nsi_nonzero(c6.gateway6, 16)) { memcpy(nic->gw6, c6.gateway6, 16); nic->has_gw6 = 1; }
    s->count = 2;
}

static uint32_t nsi_fingerprint(const nsi_snap_t *s)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < s->count; i++) {
        const nsi_if_t *f = &s->ifs[i];
        const uint8_t *parts[6] = { f->ip4, f->gw4, f->ll6, f->ip6, f->gw6, f->mac };
        const int lens[6] = { 4, 4, 16, 16, 16, 6 };
        for (int p = 0; p < 6; p++)
            for (int k = 0; k < lens[p]; k++) h = (h ^ parts[p][k]) * 16777619u;
        h = (h ^ (uint32_t)(f->type | f->up << 8 | f->plen4 << 9 | f->plen6 << 16)) * 16777619u;
    }
    return (h ^ (uint32_t)s->count) * 16777619u;
}

static uint64_t nsi_boot_time(void)
{
    LARGE_INTEGER now;
    now.QuadPart = 0;
    NtQuerySystemTime(&now);
    return (uint64_t)now.QuadPart - (uint64_t)myos_uptime() * 100000ULL;   /* 10 ms ticks -> 100 ns */
}

static const nsi_if_t *nsi_find_luid(const nsi_snap_t *s, uint64_t luid)
{
    for (int i = 0; i < s->count; i++) if (s->ifs[i].luid == luid) return &s->ifs[i];
    return NULL;
}

/* ======================================================================================
 * NDIS ifinfo
 * ====================================================================================== */

static void nsi_counted_string(nsi_counted_string_t *str, const char *value)
{
    int n = 0;
    memset(str, 0, sizeof(*str));
    if (value)
        for (; value[n] && n < NSI_STR_CHARS - 1; n++) str->str[n] = (uint8_t)value[n];
    str->len = (uint16_t)(n * 2);
}

static void nsi_ifinfo_fill(const nsi_if_t *f, uint64_t *key, nsi_ifinfo_rw_t *rw, nsi_ifinfo_dyn_t *dyn, nsi_ifinfo_static_t *st)
{
    int loop = f->type == IF_TYPE_SOFTWARE_LOOPBACK;
    if (key) *key = f->luid;
    if (rw) {
        memset(rw, 0, sizeof(*rw));
        rw->admin_status = 1;                                   /* MIB_IF_ADMIN_STATUS_UP */
        nsi_counted_string(&rw->alias, f->alias);
        rw->phys_addr.len = (uint16_t)f->mac_len;
        memcpy(rw->phys_addr.addr, f->mac, (size_t)f->mac_len);
        nsi_counted_string(&rw->name2, NULL);
    }
    if (dyn) {
        memset(dyn, 0, sizeof(*dyn));
        dyn->oper_status = f->up ? 1 : 2;                       /* IfOperStatusUp / Down */
        dyn->flags = f->up ? 0 : 2;                             /* not_media_conn */
        dyn->media_conn_state = f->up ? 1 : 2;                  /* MediaConnectStateConnected / Disconnected */
        dyn->mtu = f->mtu;
        dyn->xmit_speed = dyn->rcv_speed = f->up ? f->speed : 0;
    }
    if (st) {
        memset(st, 0, sizeof(*st));
        st->if_index = f->index;
        nsi_counted_string(&st->descr, f->descr);
        st->type = f->type;
        st->access_type = loop ? 1 : 2;                         /* NET_IF_ACCESS_LOOPBACK / BROADCAST */
        st->conn_type = 1;                                      /* NET_IF_CONNECTION_DEDICATED */
        st->if_guid = f->guid;
        st->conn_present = !loop;
        st->perm_phys_addr.len = (uint16_t)f->mac_len;
        memcpy(st->perm_phys_addr.addr, f->mac, (size_t)f->mac_len);
        st->flags = loop ? 0 : 1;                               /* hw */
        st->media_type = 0;                                     /* NdisMedium802_3 */
        st->phys_medium_type = loop ? 0 : f->type == IF_TYPE_IEEE80211 ? 9 : 14;   /* Native802_11 / 802_3 */
    }
}

/* ======================================================================================
 * IP rows
 * ====================================================================================== */

typedef struct {
    const nsi_if_t *f;
    uint8_t addr[16];
    int plen;
    uint32_t prefix_origin, suffix_origin, scope_id;
} nsi_uni_row_t;

static int nsi_unicast_rows(const nsi_snap_t *s, int v6, nsi_uni_row_t *rows)
{
    int n = 0;
    for (int i = 0; i < s->count; i++) {
        const nsi_if_t *f = &s->ifs[i];
        int loop = f->type == IF_TYPE_SOFTWARE_LOOPBACK;
        if (!v6) {
            if (!f->has_ip4) continue;
            memset(&rows[n], 0, sizeof(rows[n]));
            rows[n].f = f;
            memcpy(rows[n].addr, f->ip4, 4);
            rows[n].plen = f->plen4;
            rows[n].prefix_origin = rows[n].suffix_origin = loop ? 2 : 3;     /* WellKnown / Dhcp */
            n++;
            continue;
        }
        if (f->has_ip6) {
            memset(&rows[n], 0, sizeof(rows[n]));
            rows[n].f = f;
            memcpy(rows[n].addr, f->ip6, 16);
            rows[n].plen = f->plen6;
            rows[n].prefix_origin = loop ? 2 : 4;                             /* WellKnown / RouterAdvertisement */
            rows[n].suffix_origin = loop ? 2 : 4;                             /* WellKnown / LinkLayerAddress */
            n++;
        }
        if (f->has_ll6) {
            memset(&rows[n], 0, sizeof(rows[n]));
            rows[n].f = f;
            memcpy(rows[n].addr, f->ll6, 16);
            rows[n].plen = 64;
            rows[n].prefix_origin = 2;                                        /* WellKnown */
            rows[n].suffix_origin = 4;                                        /* LinkLayerAddress */
            rows[n].scope_id = f->index;
            n++;
        }
    }
    return n;
}

static void nsi_unicast_fill(const nsi_uni_row_t *r, int v6, void *key, nsi_unicast_rw_t *rw, nsi_unicast_dyn_t *dyn,
                             nsi_unicast_static_t *st, uint64_t boot)
{
    if (key) {
        if (v6) {
            nsi_ipv6_unicast_key_t *k = key;
            k->luid = r->f->luid;
            memcpy(k->addr, r->addr, 16);
        } else {
            nsi_ipv4_unicast_key_t *k = key;
            k->luid = r->f->luid;
            memcpy(k->addr, r->addr, 4);
            k->pad = 0;
        }
    }
    if (rw) {
        memset(rw, 0, sizeof(*rw));
        rw->preferred_lifetime = rw->valid_lifetime = 0xffffffff;
        rw->prefix_origin = r->prefix_origin;
        rw->suffix_origin = r->suffix_origin;
        rw->on_link_prefix = (uint32_t)r->plen;
    }
    if (dyn) {
        dyn->scope_id = r->scope_id;
        dyn->dad_state = 4;                                                   /* IpDadStatePreferred */
    }
    if (st) st->creation_time = boot;
}

typedef struct {
    const nsi_if_t *f;
    uint8_t prefix[16];
    int plen;
    uint8_t next_hop[16];
    uint32_t metric, protocol;
    int loopback;
} nsi_fwd_row_t;

static void nsi_fwd_add(nsi_fwd_row_t *rows, int *n, const nsi_if_t *f, const uint8_t *prefix, int alen, int plen,
                        const uint8_t *nh, uint32_t metric, uint32_t protocol)
{
    nsi_fwd_row_t *r = &rows[(*n)++];
    memset(r, 0, sizeof(*r));
    r->f = f;
    nsi_mask_prefix(r->prefix, prefix, alen, plen);
    r->plen = plen;
    if (nh) memcpy(r->next_hop, nh, (size_t)alen);
    r->metric = metric;
    r->protocol = protocol;
    r->loopback = f->type == IF_TYPE_SOFTWARE_LOOPBACK;
}

/* MIB_IPPROTO_LOCAL 2 = on-link, MIB_IPPROTO_NETMGMT 3 = the gateway; metric = route + interface
 * metric, which GetAdaptersAddresses reports as the adapter metric (the smallest) */
static int nsi_forward_rows(const nsi_snap_t *s, int v6, nsi_fwd_row_t *rows)
{
    static const uint8_t zero[16];
    int n = 0;
    for (int i = 0; i < s->count; i++) {
        const nsi_if_t *f = &s->ifs[i];
        uint32_t onlink = 256 + f->metric;
        if (!v6) {
            if (!f->has_ip4) continue;
            if (f->type == IF_TYPE_SOFTWARE_LOOPBACK) {
                nsi_fwd_add(rows, &n, f, f->ip4, 4, 8, NULL, onlink, 2);
                nsi_fwd_add(rows, &n, f, f->ip4, 4, 32, NULL, onlink, 2);
                continue;
            }
            if (f->has_gw4) nsi_fwd_add(rows, &n, f, zero, 4, 0, f->gw4, f->metric, 3);
            nsi_fwd_add(rows, &n, f, f->ip4, 4, f->plen4, NULL, onlink, 2);
            nsi_fwd_add(rows, &n, f, f->ip4, 4, 32, NULL, onlink, 2);
            continue;
        }
        if (f->type == IF_TYPE_SOFTWARE_LOOPBACK) {
            if (f->has_ip6) nsi_fwd_add(rows, &n, f, f->ip6, 16, 128, NULL, onlink, 2);
            continue;
        }
        if (f->has_gw6) nsi_fwd_add(rows, &n, f, zero, 16, 0, f->gw6, f->metric, 3);
        if (f->has_ll6) {
            nsi_fwd_add(rows, &n, f, f->ll6, 16, 64, NULL, onlink, 2);
            nsi_fwd_add(rows, &n, f, f->ll6, 16, 128, NULL, onlink, 2);
        }
        if (f->has_ip6) {
            nsi_fwd_add(rows, &n, f, f->ip6, 16, f->plen6, NULL, onlink, 2);
            nsi_fwd_add(rows, &n, f, f->ip6, 16, 128, NULL, onlink, 2);
        }
    }
    return n;
}

static void nsi_forward_fill(const nsi_fwd_row_t *r, int v6, void *key, nsi_forward_rw_t *rw, void *dyn, nsi_forward_static_t *st)
{
    if (key) {
        if (v6) {
            nsi_ipv6_forward_key_t *k = key;
            memset(k, 0, sizeof(*k));
            memcpy(k->prefix, r->prefix, 16);
            k->prefix_len = (uint8_t)r->plen;
            k->luid = k->luid2 = r->f->luid;
            memcpy(k->next_hop, r->next_hop, 16);
        } else {
            nsi_ipv4_forward_key_t *k = key;
            memset(k, 0, sizeof(*k));
            memcpy(k->prefix, r->prefix, 4);
            k->prefix_len = (uint8_t)r->plen;
            k->luid = k->luid2 = r->f->luid;
            memcpy(k->next_hop, r->next_hop, 4);
        }
    }
    if (rw) {
        memset(rw, 0, sizeof(*rw));
        rw->valid_lifetime = rw->preferred_lifetime = 0xffffffff;
        rw->metric = r->metric;
        rw->protocol = r->protocol;
        rw->loopback = (uint8_t)r->loopback;
        rw->autoconf = 1;
        rw->immortal = 1;
    }
    if (dyn) memset(dyn, 0, v6 ? sizeof(nsi_ipv6_forward_dyn_t) : sizeof(nsi_ipv4_forward_dyn_t));
    if (st) {
        st->origin = 0;                                                       /* NlroManual */
        st->if_index = r->f->index;
    }
}

static int nsi_interface_has_family(const nsi_if_t *f, int v6)
{
    return v6 ? (f->has_ll6 || f->has_ip6) : f->has_ip4;
}

static void nsi_interface_fill(const nsi_if_t *f, int v6, void *key, nsi_ip_interface_rw_t *rw, nsi_ip_interface_dyn_t *dyn,
                               nsi_ip_interface_static_t *st)
{
    int loop = f->type == IF_TYPE_SOFTWARE_LOOPBACK;
    if (key) ((nsi_ip_interface_key_t *)key)->luid = f->luid;
    if (rw) {
        memset(rw, 0, sizeof(*rw));
        rw->metric = f->metric;
        rw->base_reachable_time = 30000;
        rw->retransmit_time = 1000;
        rw->path_mtu_discovery_timeout = 600000;
        rw->dad_transmits = loop ? 0 : v6 ? 1 : 3;
        rw->link_local_address_behavior = v6 ? 1 : 2;                         /* LinkLocalAlwaysOn / Delayed */
        rw->link_local_address_timeout = v6 ? 0 : 6500;
        rw->zone_indices[1] = rw->zone_indices[2] = rw->zone_indices[3] = f->index;   /* interface, link, subnet */
        rw->zone_indices[4] = rw->zone_indices[5] = rw->zone_indices[8] = 1;          /* admin, site, organization */
        rw->mtu = f->mtu;
        rw->site_prefix_len = 64;
    }
    if (dyn) {
        memset(dyn, 0, sizeof(*dyn));
        dyn->if_index = f->index;
        dyn->connected = f->up;
        dyn->reachable_time = 30000;
    }
    if (st) memset(st, 0, sizeof(*st));
}

/* ======================================================================================
 * Tables
 * ====================================================================================== */

/* --- TCP connections and UDP sockets with their processes (GetExtendedTcpTable, GetExtendedUdpTable, netstat).  Steam looks up
 * who is behind every connection to its own ports and refused its own window, because the list was empty (2026-12-24). --- */

typedef union { struct { uint16_t family, port; uint32_t addr; } v4; struct { uint16_t family, port; uint32_t flow; uint8_t addr[16]; uint32_t scope; } v6; } nsi_inet_t;   /* SOCKADDR_INET */
typedef struct { nsi_inet_t local, remote; } nsi_tcp_conn_key_t;
typedef struct { uint32_t state, unk[5]; } nsi_tcp_conn_dyn_t;
typedef struct { uint32_t unk[3], pid; uint64_t create_time, mod_info; } nsi_tcp_conn_static_t;
typedef struct { uint32_t pid, unk; uint64_t create_time; uint32_t flags, unk2; uint64_t mod_info; } nsi_udp_static_t;
_Static_assert(sizeof(nsi_inet_t) == 28 && sizeof(nsi_tcp_conn_key_t) == 56, "SOCKADDR_INET, nsi_tcp_conn_key");
_Static_assert(sizeof(nsi_tcp_conn_dyn_t) == 24 && sizeof(nsi_tcp_conn_static_t) == 32 && sizeof(nsi_udp_static_t) == 32, "nsi_tcp_conn_dynamic / _static, nsi_udp_endpoint_static");

static void nsi_inet_fill(nsi_inet_t *out, const myos_sockaddr_t *a)
{
    memset(out, 0, sizeof(*out));
    out->v4.port = (uint16_t)(a->port << 8 | a->port >> 8);
    if (a->family == MYOS_AF_INET6) { out->v6.family = 23; memcpy(out->v6.addr, a->v6, 16); }
    else { out->v4.family = 2; out->v4.addr = a->v4; }
}

/* the kernel's list, *count entries (the caller frees it); NULL = none or no memory */
static myos_net_conn_t *nsi_conns(int *count)
{
    myos_net_conn_t *list = NULL;
    int n = 0;
    *count = 0;
    for (int tries = 0; tries < 4; tries++) {
        int cap = n + 32;                                                     /* it may have grown meanwhile */
        if (list) myos_free(list);
        if (!(list = myos_alloc((uint32_t)cap * sizeof(*list)))) return NULL;
        if ((n = myos_net_conns(list, cap)) < 0) break;
        if (n <= cap) { *count = n; return list; }
    }
    myos_free(list);
    return NULL;
}

/* does the entry belong into table `table` of the TCP or UDP module? */
static int nsi_conn_wanted(const myos_net_conn_t *c, int udp, uint32_t table)
{
    if (udp) return c->type == MYOS_SOCK_UDP;
    if (c->type != MYOS_SOCK_TCP) return 0;
    return table == 5 ? c->state == 2 : table == 4 ? c->state != 2 : 1;          /* 4: everything that does not listen, TIME_WAIT too */
}

enum { NSI_MOD_NONE = -1, NSI_MOD_IPV4 = 0x00, NSI_MOD_IPV6 = 0x01, NSI_MOD_UDP = 0x02, NSI_MOD_TCP = 0x03, NSI_MOD_NDIS = 0x11 };

enum { K_IFINFO, K_INDEX_LUID, K_CMPT, K_ICMPSTATS, K_IPSTATS, K_INTERFACE, K_UNICAST, K_NEIGHBOUR, K_FORWARD,
       K_TCP_STATS, K_TCP_CONNS, K_UDP_STATS, K_UDP_ENDPOINTS };

typedef struct {
    int module;
    uint32_t table;
    int kind;
    uint32_t sizes[4];      /* key, rw, dynamic, static; checked when `strict` */
    int strict;
} nsi_table_t;

#define V4 NSI_MOD_IPV4
#define V6 NSI_MOD_IPV6
static const nsi_table_t nsi_tables[] = {
    { NSI_MOD_NDIS, 0,  K_IFINFO,     { 8, sizeof(nsi_ifinfo_rw_t), sizeof(nsi_ifinfo_dyn_t), sizeof(nsi_ifinfo_static_t) }, 1 },
    { NSI_MOD_NDIS, 2,  K_INDEX_LUID, { 4, 0, 0, 8 }, 1 },
    { V4, 2,  K_CMPT,      { 4, sizeof(nsi_ip_cmpt_rw_t), sizeof(nsi_ip_cmpt_dyn_t), 0 }, 0 },
    { V6, 2,  K_CMPT,      { 4, sizeof(nsi_ip_cmpt_rw_t), sizeof(nsi_ip_cmpt_dyn_t), 0 }, 0 },
    { V4, 3,  K_ICMPSTATS, { 0, 0, 0, 0 }, 0 },
    { V6, 3,  K_ICMPSTATS, { 0, 0, 0, 0 }, 0 },
    { V4, 6,  K_IPSTATS,   { 0, 0, 0, 0 }, 0 },
    { V6, 6,  K_IPSTATS,   { 0, 0, 0, 0 }, 0 },
    { V4, 7,  K_INTERFACE, { 8, sizeof(nsi_ip_interface_rw_t), sizeof(nsi_ip_interface_dyn_t), sizeof(nsi_ip_interface_static_t) }, 1 },
    { V6, 7,  K_INTERFACE, { 8, sizeof(nsi_ip_interface_rw_t), sizeof(nsi_ip_interface_dyn_t), sizeof(nsi_ip_interface_static_t) }, 1 },
    { V4, 10, K_UNICAST,   { sizeof(nsi_ipv4_unicast_key_t), sizeof(nsi_unicast_rw_t), sizeof(nsi_unicast_dyn_t), sizeof(nsi_unicast_static_t) }, 1 },
    { V6, 10, K_UNICAST,   { sizeof(nsi_ipv6_unicast_key_t), sizeof(nsi_unicast_rw_t), sizeof(nsi_unicast_dyn_t), sizeof(nsi_unicast_static_t) }, 1 },
    { V4, 11, K_NEIGHBOUR, { 0, 0, 0, 0 }, 0 },
    { V6, 11, K_NEIGHBOUR, { 0, 0, 0, 0 }, 0 },
    { V4, 16, K_FORWARD,   { sizeof(nsi_ipv4_forward_key_t), sizeof(nsi_forward_rw_t), sizeof(nsi_ipv4_forward_dyn_t), sizeof(nsi_forward_static_t) }, 1 },
    { V6, 16, K_FORWARD,   { sizeof(nsi_ipv6_forward_key_t), sizeof(nsi_forward_rw_t), sizeof(nsi_ipv6_forward_dyn_t), sizeof(nsi_forward_static_t) }, 1 },
    { NSI_MOD_TCP, 0, K_TCP_STATS,  { 0, 0, 0, 0 }, 0 },
    { NSI_MOD_TCP, 3, K_TCP_CONNS,  { sizeof(nsi_tcp_conn_key_t), 0, sizeof(nsi_tcp_conn_dyn_t), sizeof(nsi_tcp_conn_static_t) }, 1 },       /* all */
    { NSI_MOD_TCP, 4, K_TCP_CONNS,  { sizeof(nsi_tcp_conn_key_t), 0, sizeof(nsi_tcp_conn_dyn_t), sizeof(nsi_tcp_conn_static_t) }, 1 },       /* connected */
    { NSI_MOD_TCP, 5, K_TCP_CONNS,  { sizeof(nsi_tcp_conn_key_t), 0, sizeof(nsi_tcp_conn_dyn_t), sizeof(nsi_tcp_conn_static_t) }, 1 },       /* listening */
    { NSI_MOD_UDP, 0, K_UDP_STATS,  { 0, 0, 0, 0 }, 0 },
    { NSI_MOD_UDP, 1, K_UDP_ENDPOINTS, { sizeof(nsi_inet_t), 0, 0, sizeof(nsi_udp_static_t) }, 1 },
};
#undef V4
#undef V6

static int nsi_module(const nsi_moduleid_t *m)
{
    static const uint8_t tail[12] = { 0x1a, 0x9b, 0xd4, 0x11, 0x91, 0x23, 0x00, 0x50, 0x04, 0x77, 0x59, 0xbc };
    uint32_t d1;
    if (m->type != 1) return NSI_MOD_NONE;                                    /* MIT_GUID */
    memcpy(&d1, m->guid, 4);
    if ((d1 & 0xffffff00u) != 0xeb004a00u || memcmp(m->guid + 4, tail, sizeof(tail))) return NSI_MOD_NONE;
    return (int)(d1 & 0xff);
}

static const nsi_table_t *nsi_find_table(const nsi_moduleid_t *m, uint32_t table)
{
    int mod = nsi_module(m);
    if (mod == NSI_MOD_NONE) return NULL;
    for (size_t i = 0; i < sizeof(nsi_tables) / sizeof(nsi_tables[0]); i++)
        if (nsi_tables[i].module == mod && nsi_tables[i].table == table) return &nsi_tables[i];
    return NULL;
}

static int nsi_sizes_ok(const nsi_table_t *t, const uint32_t sizes[4])
{
    if (!t->strict) return 1;
    for (int i = 0; i < 4; i++)
        if (sizes[i] && sizes[i] != t->sizes[i]) return 0;
    return 1;
}

/* one row of a table, by index; 0 = no such row */
typedef struct {
    const nsi_table_t *t;
    int v6;
    const nsi_snap_t *snap;
    nsi_uni_row_t uni[6];
    nsi_fwd_row_t fwd[12];
    const nsi_if_t *ifs[2];
    int n;
    uint64_t boot;
} nsi_rows_t;

static void nsi_rows_init(nsi_rows_t *r, const nsi_table_t *t, const nsi_snap_t *snap)
{
    memset(r, 0, sizeof(*r));
    r->t = t;
    r->v6 = t->module == NSI_MOD_IPV6;
    r->snap = snap;
    switch (t->kind) {
    case K_IFINFO:
        for (int i = 0; i < snap->count; i++) r->ifs[r->n++] = &snap->ifs[i];
        break;
    case K_INTERFACE:
        for (int i = 0; i < snap->count; i++)
            if (nsi_interface_has_family(&snap->ifs[i], r->v6)) r->ifs[r->n++] = &snap->ifs[i];
        break;
    case K_UNICAST:
        r->n = nsi_unicast_rows(snap, r->v6, r->uni);
        r->boot = nsi_boot_time();
        break;
    case K_FORWARD:
        r->n = nsi_forward_rows(snap, r->v6, r->fwd);
        break;
    default:
        r->n = 0;
        break;
    }
}

static void nsi_rows_fill(const nsi_rows_t *r, int i, void *key, void *rw, void *dyn, void *st)
{
    switch (r->t->kind) {
    case K_IFINFO:    nsi_ifinfo_fill(r->ifs[i], key, rw, dyn, st); break;
    case K_INTERFACE: nsi_interface_fill(r->ifs[i], r->v6, key, rw, dyn, st); break;
    case K_UNICAST:   nsi_unicast_fill(&r->uni[i], r->v6, key, rw, dyn, st, r->boot); break;
    case K_FORWARD:   nsi_forward_fill(&r->fwd[i], r->v6, key, rw, dyn, st); break;
    }
}

/* the row a key names, -1 = none */
static int nsi_rows_find(const nsi_rows_t *r, const uint8_t *key, uint32_t key_size)
{
    for (int i = 0; i < r->n; i++) {
        uint8_t k[80];
        if (key_size > sizeof(k) || key_size != r->t->sizes[0]) return -1;
        memset(k, 0, sizeof(k));
        nsi_rows_fill(r, i, k, NULL, NULL, NULL);
        if (r->t->kind == K_UNICAST) {
            /* luid + address; the IPv4 key's pad is not compared */
            uint32_t cmp = r->v6 ? 24 : 12;
            if (!memcmp(k, key, cmp)) return i;
        } else if (!memcmp(k, key, key_size)) return i;
    }
    return -1;
}

/* ---- IOCTL_NSIPROXY_WINE_ENUMERATE_ALL ---- */

static NTSTATUS nsi_enumerate(const void *inbuf, ULONG in_len, void *outbuf, ULONG out_len, uintptr_t *info)
{
    const nsi_enum_in_t *in = inbuf;
    const nsi_table_t *t;
    uint32_t sizes[4], cap, num;
    uint8_t *out = outbuf, *key, *rw, *dyn, *st;
    int want;

    if (!in || in_len != sizeof(*in)) return STATUS_INVALID_PARAMETER;
    sizes[0] = in->key_size; sizes[1] = in->rw_size; sizes[2] = in->dynamic_size; sizes[3] = in->static_size;
    cap = in->count;
    if (!out || (uint64_t)out_len < 4 + ((uint64_t)sizes[0] + sizes[1] + sizes[2] + sizes[3]) * cap)
        return STATUS_INVALID_PARAMETER;
    if (!(t = nsi_find_table(&in->module, in->table))) return STATUS_INVALID_PARAMETER;
    if (t->kind == K_INDEX_LUID || t->kind == K_CMPT || t->kind == K_ICMPSTATS || t->kind == K_IPSTATS ||
        t->kind == K_TCP_STATS || t->kind == K_UDP_STATS)
        return STATUS_INVALID_PARAMETER;                                     /* no enumeration (as in Wine) */
    if (!nsi_sizes_ok(t, sizes)) return STATUS_INVALID_PARAMETER;

    want = sizes[0] || sizes[1] || sizes[2] || sizes[3];
    key = out + 4;
    rw = key + (size_t)sizes[0] * cap;
    dyn = rw + (size_t)sizes[1] * cap;
    st = dyn + (size_t)sizes[2] * cap;

    if (t->kind == K_TCP_CONNS || t->kind == K_UDP_ENDPOINTS) {
        int udp = t->kind == K_UDP_ENDPOINTS, count;
        myos_net_conn_t *list = nsi_conns(&count);
        num = 0;
        for (int i = 0; i < count; i++) {
            const myos_net_conn_t *c = &list[i];
            if (!nsi_conn_wanted(c, udp, t->table)) continue;
            if (want && num < cap) {
                if (sizes[0]) nsi_inet_fill((nsi_inet_t *)(key + (size_t)sizes[0] * num), &c->local);
                if (sizes[0] && !udp) nsi_inet_fill(&((nsi_tcp_conn_key_t *)key)[num].remote, &c->remote);
                if (sizes[2]) { nsi_tcp_conn_dyn_t *d = &((nsi_tcp_conn_dyn_t *)dyn)[num]; memset(d, 0, sizeof(*d)); d->state = c->state; }
                if (sizes[3] && udp) { nsi_udp_static_t *s = &((nsi_udp_static_t *)st)[num]; memset(s, 0, sizeof(*s)); s->pid = c->pid; }
                if (sizes[3] && !udp) { nsi_tcp_conn_static_t *s = &((nsi_tcp_conn_static_t *)st)[num]; memset(s, 0, sizeof(*s)); s->pid = c->pid; }
            }
            num++;
        }
        if (list) myos_free(list);
        *info = out_len;
        *(uint32_t *)out = !want || num <= cap ? num : cap;
        return !want || num <= cap ? STATUS_SUCCESS : STATUS_BUFFER_OVERFLOW;
    }

    nsi_snap_t snap;
    nsi_rows_t rows;
    nsi_snapshot(&snap);
    nsi_rows_init(&rows, t, &snap);
    num = (uint32_t)rows.n;
    for (uint32_t i = 0; want && i < num && i < cap; i++)
        nsi_rows_fill(&rows, (int)i,
                      sizes[0] ? key + (size_t)sizes[0] * i : NULL,
                      sizes[1] ? rw + (size_t)sizes[1] * i : NULL,
                      sizes[2] ? dyn + (size_t)sizes[2] * i : NULL,
                      sizes[3] ? st + (size_t)sizes[3] * i : NULL);
    *info = out_len;
    if (!want || num <= cap) {
        *(uint32_t *)out = num;
        return STATUS_SUCCESS;
    }
    *(uint32_t *)out = cap;
    return STATUS_BUFFER_OVERFLOW;
}

/* the whole rw / dynamic / static part of a row of `t` into `parts` (each at its size) */
static NTSTATUS nsi_get_parts(const nsi_table_t *t, const uint8_t *key, uint32_t key_size,
                              void *rw, uint32_t rw_size, void *dyn, uint32_t dyn_size, void *st, uint32_t st_size)
{
    nsi_snap_t snap;
    nsi_snapshot(&snap);

    if (rw) memset(rw, 0, rw_size);
    if (dyn) memset(dyn, 0, dyn_size);
    if (st) memset(st, 0, st_size);

    switch (t->kind) {
    case K_IFINFO: {
        uint64_t luid;
        const nsi_if_t *f;
        if (key_size != 8) return STATUS_INVALID_PARAMETER;
        memcpy(&luid, key, 8);
        if (!(f = nsi_find_luid(&snap, luid))) return STATUS_OBJECT_NAME_NOT_FOUND;
        nsi_ifinfo_fill(f, NULL, rw, dyn, st);
        return STATUS_SUCCESS;
    }
    case K_INTERFACE:
    case K_UNICAST:
    case K_FORWARD: {
        nsi_rows_t rows;
        int i;
        nsi_rows_init(&rows, t, &snap);
        if ((i = nsi_rows_find(&rows, key, key_size)) < 0) return STATUS_NOT_FOUND;
        nsi_rows_fill(&rows, i, NULL, rw, dyn, st);
        return STATUS_SUCCESS;
    }
    case K_CMPT: {
        uint32_t k = 0;
        if (key_size == 4) memcpy(&k, key, 4);
        if (k != 1) return STATUS_NOT_SUPPORTED;
        if (rw && rw_size >= sizeof(nsi_ip_cmpt_rw_t)) {
            nsi_ip_cmpt_rw_t *c = rw;
            c->not_forwarding = 1;
            c->default_ttl = 128;
        }
        if (dyn && dyn_size >= sizeof(nsi_ip_cmpt_dyn_t)) {
            nsi_ip_cmpt_dyn_t *c = dyn;
            nsi_uni_row_t uni[6];
            nsi_fwd_row_t fwd[12];
            int v6 = t->module == NSI_MOD_IPV6;
            c->num_ifs = (uint32_t)snap.count;
            c->num_routes = (uint32_t)nsi_forward_rows(&snap, v6, fwd);
            c->num_addrs = (uint32_t)nsi_unicast_rows(&snap, v6, uni);
        }
        return STATUS_SUCCESS;
    }
    case K_IPSTATS:
        if (st && st_size >= 4) *(uint32_t *)st = 60;                        /* reasm_timeout */
        return STATUS_SUCCESS;
    case K_TCP_STATS:
        if (st && st_size >= 16) {
            uint32_t *v = st;
            v[0] = 4; v[1] = 300; v[2] = 120000; v[3] = 0xffffffff;           /* MIB_TCP_RTO_VANJ, min, max, max conns */
        }
        return STATUS_SUCCESS;
    case K_ICMPSTATS:
    case K_UDP_STATS:
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

/* ---- IOCTL_NSIPROXY_WINE_GET_ALL_PARAMETERS ---- */

static NTSTATUS nsi_get_all(const void *inbuf, ULONG in_len, void *outbuf, ULONG out_len, uintptr_t *info)
{
    const nsi_get_all_in_t *in = inbuf;
    const nsi_table_t *t;
    uint32_t sizes[4];
    uint8_t *out = outbuf;
    NTSTATUS status;

    if (!in || in_len < offsetof(nsi_get_all_in_t, key) || in_len < offsetof(nsi_get_all_in_t, key) + (uint64_t)in->key_size)
        return STATUS_INVALID_PARAMETER;
    if ((uint64_t)out_len < (uint64_t)in->rw_size + in->dynamic_size + in->static_size || (!out && out_len))
        return STATUS_INVALID_PARAMETER;
    if (!(t = nsi_find_table(&in->module, in->table))) return STATUS_INVALID_PARAMETER;
    if (t->kind == K_INDEX_LUID || t->kind == K_NEIGHBOUR || t->kind == K_TCP_CONNS || t->kind == K_UDP_ENDPOINTS) return STATUS_INVALID_PARAMETER;
    sizes[0] = 0; sizes[1] = in->rw_size; sizes[2] = in->dynamic_size; sizes[3] = in->static_size;
    if (!nsi_sizes_ok(t, sizes) || (t->strict && in->key_size != t->sizes[0])) return STATUS_INVALID_PARAMETER;

    status = nsi_get_parts(t, in->key, in->key_size,
                           in->rw_size ? out : NULL, in->rw_size,
                           in->dynamic_size ? out + in->rw_size : NULL, in->dynamic_size,
                           in->static_size ? out + in->rw_size + in->dynamic_size : NULL, in->static_size);
    *info = status == STATUS_SUCCESS ? out_len : 0;
    return status;
}

/* ---- IOCTL_NSIPROXY_WINE_GET_PARAMETER ---- */

static NTSTATUS nsi_get_param(const void *inbuf, ULONG in_len, void *out, ULONG out_len, uintptr_t *info)
{
    const nsi_get_param_in_t *in = inbuf;
    const nsi_table_t *t;
    uint8_t part[2304];
    uint32_t part_size;
    NTSTATUS status;

    if (!in || in_len < offsetof(nsi_get_param_in_t, key) || in_len < offsetof(nsi_get_param_in_t, key) + (uint64_t)in->key_size)
        return STATUS_INVALID_PARAMETER;
    if (in->param_type > 2 || (!out && out_len)) return STATUS_INVALID_PARAMETER;
    if (!(t = nsi_find_table(&in->module, in->table))) return STATUS_INVALID_PARAMETER;

    if (t->kind == K_INDEX_LUID) {
        uint32_t index;
        nsi_snap_t snap;
        if (in->param_type != 2 || out_len != 8 || in->data_offset || in->key_size != 4) return STATUS_INVALID_PARAMETER;
        memcpy(&index, in->key, 4);
        nsi_snapshot(&snap);
        for (int i = 0; i < snap.count; i++)
            if (snap.ifs[i].index == index) {
                memcpy(out, &snap.ifs[i].luid, 8);
                *info = out_len;
                return STATUS_SUCCESS;
            }
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (t->kind != K_IFINFO && t->kind != K_INTERFACE && t->kind != K_UNICAST && t->kind != K_FORWARD)
        return STATUS_INVALID_PARAMETER;
    if (in->key_size != t->sizes[0]) return STATUS_INVALID_PARAMETER;
    part_size = t->sizes[in->param_type + 1];
    if (!part_size || part_size > sizeof(part) || (uint64_t)in->data_offset + out_len > part_size)
        return STATUS_INVALID_PARAMETER;

    status = nsi_get_parts(t, in->key, in->key_size,
                           in->param_type == 0 ? part : NULL, part_size,
                           in->param_type == 1 ? part : NULL, part_size,
                           in->param_type == 2 ? part : NULL, part_size);
    if (status != STATUS_SUCCESS) return status;
    memcpy(out, part + in->data_offset, out_len);
    *info = out_len;
    return STATUS_SUCCESS;
}

/* ======================================================================================
 * Handles and change notifications
 * ====================================================================================== */

#define NSI_HANDLE_BASE  MYOS_NTH_NSI_BASE   /* + (n << 2): ntdll_myos_handles.h */
#define NSI_MAX_HANDLES  64
#define NSI_MAX_NOTIFY   64

static uint8_t nsi_handle_used[NSI_MAX_HANDLES];
static HANDLE nsi_handle_port[NSI_MAX_HANDLES];      /* FileCompletionInformation (IcmpCreateFile binds one) */
static ULONG_PTR nsi_handle_key[NSI_MAX_HANDLES];

typedef struct {
    int      used;
    HANDLE   handle;
    HANDLE   event;
    void    *iosb;                  /* myos_iosb_async_ptr() value */
    uint32_t fp;                    /* configuration when the request was made */
} nsi_notify_t;

static nsi_notify_t nsi_notify[NSI_MAX_NOTIFY];
static int nsi_watcher_started;

static int nsi_slot(HANDLE h)
{
    return myos_nth_index(h, NSI_HANDLE_BASE, NSI_MAX_HANDLES);   /* tag bits ignored */
}

int ntdll_nsi_is_handle(HANDLE h)
{
    int i = nsi_slot(h);
    return i >= 0 && nsi_handle_used[i];
}

NTSTATUS ntdll_nsi_open(HANDLE *out)
{
    nsi_lock();
    for (int i = 0; i < NSI_MAX_HANDLES; i++) {
        if (nsi_handle_used[i]) continue;
        nsi_handle_used[i] = 1;
        nsi_handle_port[i] = NULL;
        nsi_handle_key[i] = 0;
        nsi_unlock();
        *out = (HANDLE)(uintptr_t)(NSI_HANDLE_BASE + 4 * i);
        return STATUS_SUCCESS;
    }
    nsi_unlock();
    return STATUS_INSUFFICIENT_RESOURCES;
}

extern void myos_store_iosb_guarded(void *stored, NTSTATUS status, ULONG_PTR information);     /* wine_src/dlls/ntdll/sync.c */

/* complete the requests picked by `pick` (handle, request or changed configuration) */
extern void ntdll_afd_addresses_changed(HANDLE h);
static int nsi_complete(HANDLE h, void *iosb_user, int changed_only, uint32_t fp, NTSTATUS status)
{
    nsi_notify_t done[NSI_MAX_NOTIFY];
    int n = 0;
    nsi_lock();
    for (int i = 0; i < NSI_MAX_NOTIFY; i++) {
        nsi_notify_t *r = &nsi_notify[i];
        if (!r->used) continue;
        if (changed_only) {
            if (r->fp == fp) continue;
        } else {
            if (h && r->handle != h) continue;
            if (iosb_user && myos_iosb_async_user(r->iosb) != iosb_user) continue;
        }
        done[n++] = *r;
        r->used = 0;
    }
    nsi_unlock();
    for (int i = 0; i < n; i++) {
        if (done[i].iosb) myos_store_iosb_guarded(done[i].iosb, status, 0);
        else if (status == STATUS_SUCCESS) ntdll_afd_addresses_changed(done[i].handle);
        if (done[i].event) NtSetEvent(done[i].event, NULL);
    }
    return n;
}

static void nsi_watcher(void *arg)
{
    (void)arg;
    for (;;) {
        int any = 0;
        myos_sleep(200);                                                     /* 2 s */
        nsi_lock();
        for (int i = 0; i < NSI_MAX_NOTIFY && !any; i++) any = nsi_notify[i].used;
        nsi_unlock();
        if (!any) continue;
        nsi_snap_t snap;
        nsi_snapshot(&snap);
        nsi_complete(NULL, NULL, 1, nsi_fingerprint(&snap), STATUS_SUCCESS);
    }
}

/* also for a socket (SIO_ADDRESS_LIST_CHANGE, ntdll_myos_afd.c); without an IOSB the socket itself is told */
NTSTATUS ntdll_nsi_address_change(HANDLE h, HANDLE event, void *io)
{
    void *stored = io ? myos_iosb_async_ptr(io) : NULL;
    int start = 0, slot = -1;
    nsi_snap_t snap;

    nsi_snapshot(&snap);
    if (event) NtResetEvent(event, NULL);                                     /* before the watcher can see it */
    nsi_lock();
    for (int i = 0; i < NSI_MAX_NOTIFY; i++)
        if (!nsi_notify[i].used) { slot = i; break; }
        else if (!io && nsi_notify[i].handle == h && !nsi_notify[i].iosb) { nsi_unlock(); return STATUS_PENDING; }        /* asked already */
    if (slot >= 0) {
        nsi_notify[slot].used = 1;
        nsi_notify[slot].handle = h;
        nsi_notify[slot].event = event;
        nsi_notify[slot].iosb = stored;
        nsi_notify[slot].fp = nsi_fingerprint(&snap);
        if (!nsi_watcher_started) start = nsi_watcher_started = 1;
    }
    nsi_unlock();
    if (slot < 0) return STATUS_INSUFFICIENT_RESOURCES;
    if (start && myos_thread_create(nsi_watcher, NULL, 64 * 1024) < 0) {
        nsi_lock();
        nsi_watcher_started = 0;
        nsi_unlock();
    }
    if (io) myos_iosb_async_pending(io, stored);
    return STATUS_PENDING;
}
static NTSTATUS nsi_request_notification(HANDLE h, HANDLE event, void *io, const void *inbuf, ULONG in_len)
{
    const nsi_notify_in_t *in = inbuf;
    if (!in || in_len < sizeof(*in) || !nsi_find_table(&in->module, in->table)) return STATUS_INVALID_PARAMETER;
    return ntdll_nsi_address_change(h, event, io);
}

int ntdll_nsi_cancel(HANDLE h, void *iosb_user)
{
    return nsi_complete(h, iosb_user, 0, 0, STATUS_CANCELLED);
}

NTSTATUS ntdll_nsi_close(HANDLE h)
{
    int i = nsi_slot(h);
    if (i < 0 || !nsi_handle_used[i]) return STATUS_INVALID_HANDLE;
    nsi_complete(h, NULL, 0, 0, STATUS_CANCELLED);
    nsi_lock();
    nsi_handle_used[i] = 0;
    nsi_handle_port[i] = NULL;
    nsi_unlock();
    return STATUS_SUCCESS;
}

/* NtSetInformationFile(FileCompletionInformation): IcmpCreateFile calls BindIoCompletionCallback on
 * its \\.\Nsi handle and fails without it; asynchronous echo requests complete through that port */
NTSTATUS ntdll_nsi_set_completion(HANDLE h, HANDLE port, ULONG_PTR key)
{
    int i = nsi_slot(h);
    if (i < 0 || !nsi_handle_used[i]) return STATUS_INVALID_HANDLE;
    nsi_lock();
    nsi_handle_port[i] = port;
    nsi_handle_key[i] = key;
    nsi_unlock();
    return STATUS_SUCCESS;
}

/* ======================================================================================
 * IOCTL_NSIPROXY_WINE_ICMP_ECHO (IcmpSendEcho / IcmpSendEcho2(Ex), Icmp6SendEcho2): the kernel's
 * myos_icmp_echo, any number at a time.  The kernel sends its own bytes (as many as the caller has);
 * the reply carries the caller's request data as Windows' echo would.  Reply layout = nsiproxy's
 * icmp_echo_reply_32 / _64 (by the caller's bitness), IPv6 = ICMPV6_ECHO_REPLY (36 bytes in both).
 * ====================================================================================== */

typedef struct {
    uint8_t  src[28], dst[28];      /* SOCKADDR_INET */
    uint64_t user_reply_ptr;
    uint8_t  bits, ttl, tos, flags;
    uint32_t opt_size, req_size, timeout;
    int32_t  hop_limit;
    uint8_t  data[];
} nsi_icmp_in_t;
_Static_assert(offsetof(nsi_icmp_in_t, user_reply_ptr) == 56 && offsetof(nsi_icmp_in_t, data) == 84, "nsiproxy_icmp_echo");

#define IP_SUCCESS          0
#define IP_BUF_TOO_SMALL    11001
#define IP_DEST_NET_UNREACHABLE  11002
#define IP_DEST_HOST_UNREACHABLE 11003
#define IP_DEST_PROT_UNREACHABLE 11004
#define IP_DEST_PORT_UNREACHABLE 11005
#define IP_PACKET_TOO_BIG        11009
#define IP_REQ_TIMED_OUT    11010
#define IP_TTL_EXPIRED_TRANSIT   11013
#define IP_GENERAL_FAILURE  11050
#define NSI_ICMP_MAX_DATA   65500

typedef struct {
    uint32_t dst;                   /* network order, as the kernel stores addresses */
    int      v6;                    /* Icmp6SendEcho2: dst6 / scope instead */
    uint8_t  dst6[16];
    uint32_t scope;
    uint32_t timeout_ms;
    int      bits;
    uint8_t  ttl;                   /* 0 = as usual */
    uint64_t user_reply_ptr;
    uint8_t *out;
    uint32_t out_len;
    uint32_t req_size;
    HANDLE   event, port;
    ULONG_PTR key;
    void    *apc_ctx;
    void    *iosb;                  /* myos_iosb_async_ptr() */
    uint8_t  data[];                /* the request data (the caller frees its input buffer) */
} nsi_icmp_req_t;

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

/* the echo itself + the reply structure; returns the bytes of the reply */
static uint32_t nsi_icmp_run(const nsi_icmp_req_t *r)
{
    uint32_t hdr = r->v6 ? 36 : r->bits == 32 ? 28 : 40, status, rtt = 0;
    myos_icmp_echo_t e;

    if (r->out_len < hdr) return 0;
    memset(&e, 0, sizeof(e));
    e.family = r->v6 ? MYOS_AF_INET6 : MYOS_AF_INET;
    e.ttl = r->ttl;
    e.size = r->req_size > 65000 ? 65000 : (uint16_t)r->req_size;
    e.timeout_ms = r->timeout_ms ? r->timeout_ms : 1;
    if (r->v6) memcpy(e.addr, r->dst6, 16); else memcpy(e.addr, &r->dst, 4);
    switch (myos_icmp_echo(&e)) {
    case MYOS_ECHO_OK:          status = IP_SUCCESS; rtt = e.rtt_us / 1000; break;
    case MYOS_ECHO_EXPIRED:     status = IP_TTL_EXPIRED_TRANSIT; rtt = e.rtt_us / 1000; break;
    case MYOS_ECHO_UNREACHABLE: status = e.code == 0 ? IP_DEST_NET_UNREACHABLE : e.code == 2 ? IP_DEST_PROT_UNREACHABLE : e.code == 3 ? IP_DEST_PORT_UNREACHABLE : IP_DEST_HOST_UNREACHABLE; break;
    case MYOS_ECHO_TOO_BIG:     status = IP_PACKET_TOO_BIG; break;
    case MYOS_ECHO_NOT_SENT:    status = IP_GENERAL_FAILURE; break;
    default:                    status = IP_REQ_TIMED_OUT; break;
    }
    if (status == IP_SUCCESS && hdr + r->req_size > r->out_len) status = IP_BUF_TOO_SMALL;

    memset(r->out, 0, hdr);
    if (r->v6) {
        /* ICMPV6_ECHO_REPLY: IPV6_ADDRESS_EX (packed: port, flowinfo, addr at 6, scope at 22),
         * Status at 28, RoundTripTime at 32, the data behind the 36-byte structure */
        memcpy(r->out + 6, e.addr, 16);                  /* who answered */
        put32(r->out + 22, r->scope);
        put32(r->out + 28, status);
        put32(r->out + 32, rtt);
        if (status != IP_SUCCESS) return hdr;
        memcpy(r->out + hdr, r->data, r->req_size);
        return hdr + r->req_size;
    }
    memcpy(r->out, e.addr, 4);                           /* who answered: the computer or a router on the way */
    put32(r->out + 4, status);
    put32(r->out + 8, rtt);
    if (status == IP_REQ_TIMED_OUT || status == IP_GENERAL_FAILURE) { put32(r->out, 0); return hdr; }
    put16(r->out + 14, 1);                               /* num_of_pkts */
    if (status != IP_SUCCESS) { r->out[r->bits == 32 ? 20 : 24] = e.ttl; return hdr; }
    put16(r->out + 12, r->req_size);                     /* data_size */
    if (r->bits == 32) {
        put32(r->out + 16, (uint32_t)(r->user_reply_ptr + hdr));   /* data_ptr */
        r->out[20] = e.ttl;                                           /* opts.ttl */
        put32(r->out + 24, (uint32_t)(r->user_reply_ptr + hdr));   /* opts.options_ptr */
    } else {
        put64(r->out + 16, r->user_reply_ptr + hdr);
        r->out[24] = e.ttl;
        put64(r->out + 32, r->user_reply_ptr + hdr);
    }
    memcpy(r->out + hdr, r->data, r->req_size);
    return hdr + r->req_size;
}

extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);

static void nsi_icmp_thread(void *arg)
{
    nsi_icmp_req_t *r = arg;
    uint32_t len = nsi_icmp_run(r);
    NTSTATUS st = len ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    myos_iosb_async_set(r->iosb, st, len);
    if (r->event) NtSetEvent(r->event, NULL);
    if (r->port && r->apc_ctx) NtSetIoCompletion(r->port, r->key, (ULONG_PTR)r->apc_ctx, st, len);
    myos_free(r);
    myos_thread_exit(0);
}

static NTSTATUS nsi_icmp_echo(HANDLE h, HANDLE event, void *apc_ctx, void *io, const void *inbuf, ULONG in_len,
                              void *out, ULONG out_len, uintptr_t *info)
{
    const nsi_icmp_in_t *in = inbuf;
    nsi_icmp_req_t *r;
    uint32_t data_off;
    int slot = nsi_slot(h);

    if (!in || in_len < offsetof(nsi_icmp_in_t, data)) return STATUS_INVALID_PARAMETER;
    data_off = (in->opt_size + 3) & ~3u;
    if (in->req_size > NSI_ICMP_MAX_DATA || (uint64_t)in_len < offsetof(nsi_icmp_in_t, data) + (uint64_t)data_off + in->req_size)
        return STATUS_INVALID_PARAMETER;
    {
        unsigned family = in->dst[0] | in->dst[1] << 8;                    /* SOCKADDR_INET.si_family */
        uint32_t min_out = family == 23 ? 36u : in->bits == 32 ? 28u : 40u;
        if (family != 2 && family != 23) return STATUS_INVALID_PARAMETER;
        if (!out || out_len < min_out) return STATUS_INVALID_PARAMETER;
        if (!(r = myos_alloc((uint32_t)(sizeof(*r) + in->req_size)))) return STATUS_NO_MEMORY;
        memset(r, 0, sizeof(*r));
        if (family == 23) {
            r->v6 = 1;
            memcpy(r->dst6, in->dst + 8, 16);                                 /* SOCKADDR_IN6.sin6_addr */
            memcpy(&r->scope, in->dst + 24, 4);
            if (!nsi_nonzero(r->dst6, 16)) { myos_free(r); return (NTSTATUS)0xC00002A0L; }
        } else {
            memcpy(&r->dst, in->dst + 4, 4);
            if (!r->dst) { myos_free(r); return (NTSTATUS)0xC00002A0L; }  /* STATUS_INVALID_ADDRESS_WILDCARD */
        }
    }
    r->timeout_ms = in->timeout;
    r->ttl = in->ttl ? in->ttl : r->v6 && in->hop_limit > 0 && in->hop_limit < 256 ? (uint8_t)in->hop_limit : 0;
    r->bits = in->bits == 32 ? 32 : 64;
    r->user_reply_ptr = in->user_reply_ptr;
    r->out = out;
    r->out_len = out_len;
    r->req_size = in->req_size;
    memcpy(r->data, in->data + data_off, in->req_size);

    if (!apc_ctx) {                                       /* IcmpSendEcho: answer in this thread */
        uint32_t len = nsi_icmp_run(r);
        myos_free(r);
        *info = len;
        return len ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    }
    /* IcmpSendEcho2(Ex) with an event / APC: iphlpapi passes its context as ApcContext and waits
     * for the packet on the port it bound with BindIoCompletionCallback */
    r->event = event;
    r->apc_ctx = apc_ctx;
    r->iosb = myos_iosb_async_ptr(io);
    nsi_lock();
    if (slot >= 0) { r->port = nsi_handle_port[slot]; r->key = nsi_handle_key[slot]; }
    nsi_unlock();
    if (event) NtResetEvent(event, NULL);
    myos_iosb_async_pending(io, r->iosb);
    if (myos_thread_create(nsi_icmp_thread, r, 64 * 1024) < 0) {
        myos_free(r);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_PENDING;
}

/* NtDeviceIoControlFile on an \Device\Nsi handle.  STATUS_PENDING = the request completes later
 * (change notification, asynchronous echo); everything else completed synchronously with *info
 * bytes. */
NTSTATUS ntdll_nsi_ioctl(HANDLE h, HANDLE event, void *apc_ctx, void *io, ULONG code,
                         PVOID in, ULONG in_len, PVOID out, ULONG out_len, uintptr_t *info)
{
    static int logged;
    NTSTATUS status;

    *info = 0;
    switch (code) {
    case NSI_IOCTL_ENUMERATE_ALL:       status = nsi_enumerate(in, in_len, out, out_len, info); break;
    case NSI_IOCTL_GET_ALL_PARAMETERS:  status = nsi_get_all(in, in_len, out, out_len, info); break;
    case NSI_IOCTL_GET_PARAMETER:       status = nsi_get_param(in, in_len, out, out_len, info); break;
    case NSI_IOCTL_CHANGE_NOTIFICATION: return nsi_request_notification(h, event, io, in, in_len);
    case NSI_IOCTL_ICMP_ECHO:
        status = nsi_icmp_echo(h, event, apc_ctx, io, in, in_len, out, out_len, info);
        if (status == STATUS_PENDING) return status;
        break;
    default:                            status = STATUS_INVALID_DEVICE_REQUEST; break;
    }
    if (status != STATUS_SUCCESS && status != STATUS_BUFFER_OVERFLOW && logged < 16) {
        char line[160];
        const nsi_enum_in_t *e = in;
        logged++;
        _snprintf(line, sizeof(line) - 1, "[NSI] pid %u ioctl %#x module %#x table %u: status %#x\n",
                  myos_get_pid(), (unsigned)code, in && in_len >= 28 ? (unsigned)e->module.guid[0] : 0u,
                  in && in_len >= 28 ? (unsigned)((const nsi_notify_in_t *)in)->table : 0u, (unsigned)status);
        line[sizeof(line) - 1] = 0;
        myos_log_write(line);
    }
    return status;
}

/* ======================================================================================
 * dnsapi.dll's Unix library (dlls/dnsapi/libresolv.c): server list, search list, queries
 * ====================================================================================== */

#define DNS_ERR_FORMAT        9001   /* DNS_ERROR_RCODE_FORMAT_ERROR */
#define DNS_ERR_SERVFAIL      9002   /* DNS_ERROR_RCODE_SERVER_FAILURE */
#define DNS_ERR_NAME          9003   /* DNS_ERROR_RCODE_NAME_ERROR */
#define DNS_ERR_REFUSED       9005   /* DNS_ERROR_RCODE_REFUSED */
#define DNS_ERR_NO_SERVERS    9852   /* DNS_ERROR_NO_DNS_SERVERS */
#define WIN_ERR_MORE_DATA     234
#define WIN_ERR_INVALID_NAME  123
#define WIN_ERR_NO_MEMORY     8
#define DNS_OPT_ACCEPT_TRUNCATED 0x1
#define DNS_OPT_TCP_ONLY         0x2
#define DNS_OPT_NO_RECURSION     0x4
#define WS_AF_INET   2
#define WS_AF_INET6  23

typedef struct { WCHAR *list; uint32_t *len; } dns_searchlist_params_t;
typedef struct { uint16_t family; void *addrs; uint32_t *len; } dns_serverlist_params_t;
typedef struct { const char *name; uint16_t type; uint32_t options; void *buf; uint32_t *len; } dns_query_params_t;

typedef struct { int v6; uint8_t addr[16]; } dns_server_t;

static uint32_t dns_override[3];   /* DnsQuery's pExtra server list (set_serverlist), stays like _res */
static int dns_override_n;

/* the servers of the machine (or the list a query set), in `family` (0 = both); with
 * `gateway_fallback` the IPv4 gateway when nothing else is known (QEMU's / home routers' DNS) */
static int dns_servers(dns_server_t *out, int max, uint16_t family, int gateway_fallback)
{
    myos_net_config_t c;
    myos_net_config6_t c6;
    int n = 0;

    memset(&c, 0, sizeof(c));
    memset(&c6, 0, sizeof(c6));
    nsi_lock();
    int ov = dns_override_n;
    uint32_t ovs[3] = { dns_override[0], dns_override[1], dns_override[2] };
    nsi_unlock();
    if (ov) {
        for (int i = 0; i < ov && n < max; i++) {
            if (family == WS_AF_INET6) break;
            memset(&out[n], 0, sizeof(out[n]));
            memcpy(out[n].addr, &ovs[i], 4);
            n++;
        }
        return n;
    }
    myos_net_getconfig(&c);
    myos_net_getconfig6(&c6);
    if (c.dns && family != WS_AF_INET6 && n < max) {
        memset(&out[n], 0, sizeof(out[n]));
        memcpy(out[n].addr, &c.dns, 4);
        n++;
    }
    if (c6.configured6 && nsi_nonzero(c6.dns6, 16) && family != WS_AF_INET && n < max) {
        out[n].v6 = 1;
        memcpy(out[n].addr, c6.dns6, 16);
        n++;
    }
    if (!n && gateway_fallback && c.gateway && family != WS_AF_INET6 && max > 0) {
        memset(&out[0], 0, sizeof(out[0]));
        memcpy(out[0].addr, &c.gateway, 4);
        n = 1;
    }
    return n;
}

static NTSTATUS dns_get_searchlist(void *args)
{
    dns_searchlist_params_t *p = args;
    uint32_t needed = sizeof(WCHAR);                                          /* no domains: the terminator */
    if (!p->list || *p->len < needed) {
        *p->len = needed;
        return p->list ? WIN_ERR_MORE_DATA : 0;
    }
    *p->len = needed;
    p->list[0] = 0;
    return 0;
}

/* DNS_ADDR_ARRAY: 32-byte header, then DNS_ADDR entries of 64 bytes (MaxSa[32], 8 DWORDs) */
#define DNS_ARRAY_SIZE(n) (32u + 64u * (uint32_t)(n))

static NTSTATUS dns_get_serverlist(void *args)
{
    dns_serverlist_params_t *p = args;
    dns_server_t srv[4];
    uint8_t *a = p->addrs;
    int all = dns_servers(srv, 4, 0, 0);
    int n;

    if (!a && p->family != WS_AF_INET && p->family != WS_AF_INET6) {
        *p->len = DNS_ARRAY_SIZE(all);
        return 0;
    }
    /* Wine answers DNS_ERROR_NO_DNS_SERVERS when nothing matches; GetAdaptersAddresses then fails
     * as a whole (it passes that error on) - an empty list keeps it working without a network */
    n = dns_servers(srv, 4, p->family == WS_AF_INET || p->family == WS_AF_INET6 ? p->family : 0, 0);
    if (!a || *p->len < DNS_ARRAY_SIZE(n)) {
        *p->len = DNS_ARRAY_SIZE(n);
        return a ? WIN_ERR_MORE_DATA : 0;
    }
    *p->len = DNS_ARRAY_SIZE(n);
    memset(a, 0, DNS_ARRAY_SIZE(n));
    memcpy(a + 0, &n, 4);                                                     /* MaxCount */
    memcpy(a + 4, &n, 4);                                                     /* AddrCount */
    for (int i = 0; i < n; i++) {
        uint8_t *e = a + DNS_ARRAY_SIZE(i);
        uint32_t salen;
        if (srv[i].v6) {
            e[0] = WS_AF_INET6;                                               /* SOCKADDR_IN6 */
            memcpy(e + 8, srv[i].addr, 16);
            salen = 28;
        } else {
            e[0] = WS_AF_INET;                                                /* SOCKADDR_IN */
            memcpy(e + 4, srv[i].addr, 4);
            salen = 16;
        }
        memcpy(e + 32, &salen, 4);                                            /* Data.DnsAddrUserDword[0] */
    }
    return 0;
}

static NTSTATUS dns_set_serverlist(void *args)
{
    const uint32_t *ip4_array = args;                                         /* IP4_ARRAY: count, addresses */
    if (!ip4_array || !ip4_array[0]) return 0;
    nsi_lock();
    dns_override_n = ip4_array[0] > 3 ? 3 : (int)ip4_array[0];
    for (int i = 0; i < dns_override_n; i++) dns_override[i] = ip4_array[1 + i];
    nsi_unlock();
    return 0;
}

/* the query message; returns its length, -1 = the name cannot be sent */
static int dns_build_query(const char *name, uint16_t type, int recurse, uint16_t id, uint8_t *q, int cap)
{
    int pos = 12, total = 0;
    if (!name) return -1;
    memset(q, 0, 12);
    q[0] = (uint8_t)(id >> 8); q[1] = (uint8_t)id;
    q[2] = recurse ? 0x01 : 0x00;                                             /* RD */
    q[5] = 1;                                                                 /* QDCOUNT */
    while (*name) {
        const char *dot = name;
        int len;
        while (*dot && *dot != '.') dot++;
        len = (int)(dot - name);
        if (len == 0) {
            if (*dot == '.' && dot[1]) return -1;                             /* empty label inside the name */
            break;
        }
        if (len > 63 || pos + 1 + len + 5 > cap) return -1;
        total += len + 1;
        if (total > 253) return -1;
        q[pos++] = (uint8_t)len;
        memcpy(q + pos, name, (size_t)len);
        pos += len;
        name = *dot ? dot + 1 : dot;
    }
    q[pos++] = 0;
    q[pos++] = (uint8_t)(type >> 8); q[pos++] = (uint8_t)type;
    q[pos++] = 0; q[pos++] = 1;                                               /* class IN */
    return pos;
}

static int dns_reply_matches(const uint8_t *r, int n, uint16_t id)
{
    return n >= 12 && r[0] == (uint8_t)(id >> 8) && r[1] == (uint8_t)id && (r[2] & 0x80);
}

static int dns_wait_readable(int s, uint32_t deadline)
{
    for (;;) {
        int left = (int)((deadline - myos_uptime()) * 10);
        myos_pollfd_t pfd;
        if ((int32_t)(deadline - myos_uptime()) <= 0) return 0;
        pfd.fd = s; pfd.events = MYOS_POLL_IN; pfd.revents = 0;
        int r = myos_net_poll(&pfd, 1, left > 0 ? left : 1);
        if (r < 0) return -1;
        if (r > 0) return (pfd.revents & (MYOS_POLL_IN | MYOS_POLL_HUP | MYOS_POLL_ERR)) ? 1 : 0;
    }
}

static int dns_udp(const dns_server_t *srv, const uint8_t *q, int qlen, uint16_t id, uint8_t *r, int cap, uint32_t ms)
{
    int s = srv->v6 ? myos_net_socket2(MYOS_AF_INET6, MYOS_SOCK_UDP) : myos_net_socket(MYOS_SOCK_UDP);
    uint32_t deadline = myos_uptime() + (ms + 9) / 10;
    int n = -1;
    if (s < 0) return -1;
    if (srv->v6) {
        myos_sockaddr_t a;
        memset(&a, 0, sizeof(a));
        a.family = MYOS_AF_INET6;
        a.port = 53;
        memcpy(a.v6, srv->addr, 16);
        if (myos_net_sendto2(s, &a, q, (uint16_t)qlen) < 0) goto done;
    } else {
        uint32_t ip;
        memcpy(&ip, srv->addr, 4);
        if (myos_net_sendto(s, ip, 53, q, (uint16_t)qlen) < 0) goto done;
    }
    while (dns_wait_readable(s, deadline) > 0) {
        int got;
        if (srv->v6) {
            myos_sockaddr_t from;
            got = myos_net_recvfrom2(s, r, (uint16_t)cap, &from);
        } else {
            uint32_t from_ip;
            uint16_t from_port;
            got = myos_net_recvfrom(s, r, (uint16_t)cap, &from_ip, &from_port);
        }
        if (dns_reply_matches(r, got, id)) { n = got; break; }
    }
done:
    myos_net_close(s);
    return n;
}

static int dns_recv_all(int s, uint8_t *buf, int want, uint32_t deadline)
{
    int got = 0;
    while (got < want) {
        if (dns_wait_readable(s, deadline) <= 0) return -1;
        int r = myos_net_recv(s, buf + got, (uint16_t)(want - got > 0xffff ? 0xffff : want - got));
        if (r <= 0) return -1;
        got += r;
    }
    return got;
}

static int dns_tcp(const dns_server_t *srv, const uint8_t *q, int qlen, uint16_t id, uint8_t *r, int cap, uint32_t ms)
{
    int s = myos_net_socket2(srv->v6 ? MYOS_AF_INET6 : MYOS_AF_INET, MYOS_SOCK_TCP);
    uint32_t deadline = myos_uptime() + (ms + 9) / 10;
    uint8_t msg[2 + 512], lenb[2];
    myos_sockaddr_t a;
    int n = -1, len, sent = 0;

    if (s < 0) return -1;
    memset(&a, 0, sizeof(a));
    a.family = srv->v6 ? MYOS_AF_INET6 : MYOS_AF_INET;
    a.port = 53;
    if (srv->v6) memcpy(a.v6, srv->addr, 16); else memcpy(&a.v4, srv->addr, 4);
    if (qlen > 512 || myos_net_connect2(s, &a) < 0) goto done;
    msg[0] = (uint8_t)(qlen >> 8); msg[1] = (uint8_t)qlen;
    memcpy(msg + 2, q, (size_t)qlen);
    while (sent < qlen + 2) {
        int w = myos_net_send(s, msg + sent, (uint16_t)(qlen + 2 - sent));
        if (w <= 0) goto done;
        sent += w;
    }
    if (dns_recv_all(s, lenb, 2, deadline) != 2) goto done;
    len = lenb[0] << 8 | lenb[1];
    if (len < 12) goto done;
    if (len > cap) len = cap;                                                 /* the rest stays unread */
    if (dns_recv_all(s, r, len, deadline) != len || !dns_reply_matches(r, len, id)) goto done;
    n = len;
done:
    myos_net_close(s);
    return n;
}

static volatile uint32_t dns_id_seq;

static NTSTATUS dns_query(void *args)
{
    dns_query_params_t *p = args;
    dns_server_t srv[4];
    uint8_t q[300];
    uint8_t *r;
    int nsrv, qlen, n = -1, cap = 65535;
    uint16_t id = (uint16_t)(myos_uptime() * 2654435761u ^ myos_get_pid() * 40503u ^ __sync_add_and_fetch(&dns_id_seq, 1) * 977u);
    NTSTATUS ret;

    if (!p || !p->len) return 87;                                             /* ERROR_INVALID_PARAMETER */
    qlen = dns_build_query(p->name, p->type, !(p->options & DNS_OPT_NO_RECURSION), id, q, sizeof(q));
    if (qlen < 0) return WIN_ERR_INVALID_NAME;
    nsrv = dns_servers(srv, 4, 0, 1);
    if (!nsrv) return DNS_ERR_NO_SERVERS;
    if (!(r = myos_alloc((uint32_t)cap))) return WIN_ERR_NO_MEMORY;

    for (int round = 0; round < 2 && n < 0; round++)
        for (int i = 0; i < nsrv && n < 0; i++) {
            if (!(p->options & DNS_OPT_TCP_ONLY)) {
                n = dns_udp(&srv[i], q, qlen, id, r, 512, 2500);
                if (n >= 12 && (r[2] & 0x02) && !(p->options & DNS_OPT_ACCEPT_TRUNCATED)) {
                    int t = dns_tcp(&srv[i], q, qlen, id, r, cap, 5000);
                    if (t >= 12) n = t;                                       /* else keep the truncated reply */
                }
            } else
                n = dns_tcp(&srv[i], q, qlen, id, r, cap, 5000);
        }

    if (n < 12) ret = DNS_ERR_SERVFAIL;                                       /* no answer: TRY_AGAIN */
    else {
        int rcode = r[3] & 0x0f, ancount = r[6] << 8 | r[7];
        /* res_query's rules: an error code or an empty answer is a failure (h_errno, mapped
         * like Wine's map_h_errno) */
        if (rcode == 3 || (rcode == 0 && !ancount)) ret = DNS_ERR_NAME;       /* HOST_NOT_FOUND / NO_DATA */
        else if (rcode == 2) ret = DNS_ERR_SERVFAIL;                          /* TRY_AGAIN */
        else if (rcode != 0) ret = DNS_ERR_REFUSED;                           /* NO_RECOVERY */
        else {
            uint32_t copy = (uint32_t)n < *p->len ? (uint32_t)n : *p->len;
            if (p->buf) memcpy(p->buf, r, copy);
            *p->len = copy;
            ret = 0;
        }
    }
    myos_free(r);
    return ret;
}

typedef NTSTATUS (*nsi_unixlib_entry_t)(void *args);
static const nsi_unixlib_entry_t dnsapi_unix_funcs[] = {
    dns_get_searchlist,
    dns_get_serverlist,
    dns_set_serverlist,
    dns_query,
};

void *ntdll_dnsapi_unix_handle(void)
{
    return (void *)dnsapi_unix_funcs;
}

int ntdll_dnsapi_module_is_dnsapi(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "DnsQueryConfig") &&
           RtlFindExportedRoutineByName(module, "DnsExtractRecordsFromMessage_UTF8");
}

NTSTATUS ntdll_dnsapi_unix_call(unsigned int code, void *args)
{
    if (code >= sizeof(dnsapi_unix_funcs) / sizeof(dnsapi_unix_funcs[0])) return (NTSTATUS)0xC0000002L;
    return dnsapi_unix_funcs[code](args);
}

/* ---- msv1_0.dll (NTLM): Wine's Unix side runs Samba's ntlm_auth helper; there is none here.
 * The library exists so that msv1_0 loads and secur32 lists the NTLM and Negotiate packages -
 * Windows always has them, and programs register or select them without ever running them
 * (RpcServerRegisterAuthInfo / RpcBindingSetAuthInfo on local RPC: Office's Click-to-Run
 * service stopped with 0x6d3).  A real NTLM exchange fails when the context is made. ---- */
static NTSTATUS msv_fail(void *args) { (void)args; return (NTSTATUS)0xC00000BBL; /* STATUS_NOT_SUPPORTED */ }
static NTSTATUS msv_cleanup(void *args) { (void)args; return 0; }
static const nsi_unixlib_entry_t msv1_0_unix_funcs[] = {
    msv_fail,       /* unix_chat */
    msv_cleanup,    /* unix_cleanup */
    msv_fail,       /* unix_fork */
};
void *ntdll_msv1_0_unix_handle(void) { return (void *)msv1_0_unix_funcs; }
int ntdll_msv1_0_module_is_msv1_0(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "SpLsaModeInitialize") &&
           RtlFindExportedRoutineByName(module, "Msv1_0SubAuthenticationPresent");
}
NTSTATUS ntdll_msv1_0_unix_call(unsigned int code, void *args)
{
    if (code >= sizeof(msv1_0_unix_funcs) / sizeof(msv1_0_unix_funcs[0])) return (NTSTATUS)0xC0000002L;
    return msv1_0_unix_funcs[code](args);
}
