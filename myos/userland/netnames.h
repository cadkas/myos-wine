/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* netnames.h - what a network adapter is called: the names the makers' Windows drivers show (ipconfig, Device Manager, and through
 * GetAdaptersAddresses every Windows program).  Used by ntdll (NSI), ipconfig and devmgr.  net_name() never answers NULL. */
#ifndef MYOS_NETNAMES_H
#define MYOS_NETNAMES_H

static const struct { unsigned short ven, dev; const char *name; } net_names[] = {
    { 0x8086, 0x2723, "Intel(R) Wi-Fi 6 AX200 160MHz" },
    { 0x8086, 0x02f0, "Intel(R) Wi-Fi 6 AX201 160MHz" }, { 0x8086, 0x06f0, "Intel(R) Wi-Fi 6 AX201 160MHz" }, { 0x8086, 0x34f0, "Intel(R) Wi-Fi 6 AX201 160MHz" },
    { 0x8086, 0x3df0, "Intel(R) Wi-Fi 6 AX201 160MHz" }, { 0x8086, 0x43f0, "Intel(R) Wi-Fi 6 AX201 160MHz" }, { 0x8086, 0x4df0, "Intel(R) Wi-Fi 6 AX201 160MHz" },
    { 0x8086, 0xa0f0, "Intel(R) Wi-Fi 6 AX201 160MHz" },
    { 0x8086, 0x2725, "Intel(R) Wi-Fi 6E AX210 160MHz" }, { 0x8086, 0x2726, "Intel(R) Wi-Fi 6E AX211 160MHz" }, { 0x8086, 0x51f0, "Intel(R) Wi-Fi 6E AX211 160MHz" },
    { 0x8086, 0x51f1, "Intel(R) Wi-Fi 6E AX211 160MHz" }, { 0x8086, 0x54f0, "Intel(R) Wi-Fi 6E AX211 160MHz" }, { 0x8086, 0x7a70, "Intel(R) Wi-Fi 6E AX211 160MHz" },
    { 0x8086, 0x7af0, "Intel(R) Wi-Fi 6E AX211 160MHz" }, { 0x8086, 0x7e40, "Intel(R) Wi-Fi 6E AX211 160MHz" }, { 0x8086, 0x7f70, "Intel(R) Wi-Fi 6E AX211 160MHz" },
    { 0x8086, 0x272b, "Intel(R) Wi-Fi 7 BE200 320MHz" }, { 0x8086, 0xa840, "Intel(R) Wi-Fi 7 BE201 320MHz" },
    { 0x14c3, 0x7961, "MediaTek Wi-Fi 6 MT7921 Wireless LAN Card" }, { 0x14c3, 0x0608, "MediaTek Wi-Fi 6E MT7921K (RZ608) 80MHz Wireless LAN Card" },
    { 0x14c3, 0x7922, "MediaTek Wi-Fi 6E MT7922 (RZ616) 160MHz Wireless LAN Card" }, { 0x14c3, 0x0616, "MediaTek Wi-Fi 6E MT7922 (RZ616) 160MHz Wireless LAN Card" },
    { 0x14c3, 0x7920, "MediaTek Wi-Fi 6 MT7920 Wireless LAN Card" }, { 0x14c3, 0x7902, "MediaTek Wi-Fi 6E MT7902 Wireless LAN Card" },
    { 0x14c3, 0x7925, "MediaTek Wi-Fi 7 MT7925 Wireless LAN Card" }, { 0x14c3, 0x0717, "MediaTek Wi-Fi 7 MT7925 Wireless LAN Card" },
    { 0x14c3, 0x6639, "MediaTek Wi-Fi 7 MT7927 Wireless LAN Card" },
    { 0x10ec, 0xb852, "Realtek RTL8852BE WiFi 6 802.11ax PCIe Adapter" }, { 0x10ec, 0xb85b, "Realtek RTL8852BE WiFi 6 802.11ax PCIe Adapter" },
    { 0x10ec, 0xb520, "Realtek RTL8852BE-VT WiFi 6 802.11ax PCIe Adapter" }, { 0x10ec, 0xb851, "Realtek RTL8851BE WiFi 6 802.11ax PCIe Adapter" },
    { 0x10ec, 0x8852, "Realtek RTL8852AE WiFi 6 802.11ax PCIe Adapter" }, { 0x10ec, 0xa85a, "Realtek RTL8852AE WiFi 6 802.11ax PCIe Adapter" },
    { 0x10ec, 0xc852, "Realtek RTL8852CE WiFi 6E PCI-E NIC" }, { 0x10ec, 0x8922, "Realtek RTL8922AE WiFi 7 PCI-E NIC" }, { 0x10ec, 0x892b, "Realtek RTL8922AE WiFi 7 PCI-E NIC" },
    { 0x168c, 0x0042, "Qualcomm QCA9377 802.11ac Wireless Adapter" }, { 0x168c, 0x003e, "Qualcomm QCA61x4A 802.11ac Wireless Adapter" },
    { 0x17cb, 0x1101, "Qualcomm QCA6390 Wi-Fi 6 DBS WiFiCx Network Adapter" }, { 0x17cb, 0x1103, "Qualcomm WCN685x Wi-Fi 6E Dual Band Simultaneous (DBS) WiFiCx Network Adapter" },
    { 0x17cb, 0x1107, "Qualcomm FastConnect 7800 Wi-Fi 7 High Band Simultaneous (HBS) Network Adapter" },
    { 0x8086, 0x100e, "Intel(R) PRO/1000 MT Desktop Adapter" }, { 0x8086, 0x100f, "Intel(R) PRO/1000 MT Network Connection" },
    { 0x8086, 0x10d3, "Intel(R) 82574L Gigabit Network Connection" }, { 0x8086, 0x10c9, "Intel(R) 82576 Gigabit Dual Port Network Connection" },
    { 0x8086, 0x1533, "Intel(R) I210 Gigabit Network Connection" }, { 0x8086, 0x1539, "Intel(R) I211 Gigabit Network Connection" },
    { 0x8086, 0x15f2, "Intel(R) Ethernet Controller I225-LM" }, { 0x8086, 0x15f3, "Intel(R) Ethernet Controller I225-V" },
    { 0x8086, 0x125b, "Intel(R) Ethernet Controller I226-LM" }, { 0x8086, 0x125c, "Intel(R) Ethernet Controller I226-V" },
    { 0x8086, 0x1a1e, "Intel(R) Ethernet Connection (16) I219-LM" }, { 0x8086, 0x1a1f, "Intel(R) Ethernet Connection (16) I219-V" },
    { 0x10ec, 0x8139, "Realtek RTL8139C+ Fast Ethernet NIC" }, { 0x10ec, 0x8168, "Realtek PCIe GbE Family Controller" }, { 0x10ec, 0x8161, "Realtek PCIe GbE Family Controller" },
    { 0x10ec, 0x8125, "Realtek PCIe 2.5GbE Family Controller" }, { 0x10ec, 0x3000, "Killer E3000 2.5 Gigabit Ethernet Controller" }, { 0x10ec, 0x8126, "Realtek PCIe 5GbE Family Controller" },
    { 0x0bda, 0x8152, "Realtek USB FE Family Controller" }, { 0x0bda, 0x8153, "Realtek USB GbE Family Controller" }, { 0x0bda, 0x8156, "Realtek USB 2.5GbE Family Controller" },
    { 0x1af4, 0x1000, "Red Hat VirtIO Ethernet Adapter" }, { 0x1af4, 0x1041, "Red Hat VirtIO Ethernet Adapter" } };

static __attribute__((unused)) const char *net_name_known(unsigned ven, unsigned dev)            /* NULL: not in the list */
{
    for (unsigned i = 0; i < sizeof(net_names) / sizeof(net_names[0]); i++)
        if (net_names[i].ven == ven && net_names[i].dev == dev) return net_names[i].name;
    return (const char *)0;
}

static __attribute__((unused)) const char *net_name(int usb, unsigned ven, unsigned dev, int wifi)
{
    const char *n = net_name_known(ven, dev);
    if (n) return n;
    switch (ven) {
    case 0x8086: return wifi ? "Intel(R) Wi-Fi Adapter" : "Intel(R) Ethernet Connection";
    case 0x10ec: return wifi ? "Realtek Wireless LAN PCI-E NIC" : "Realtek PCIe GbE Family Controller";
    case 0x0bda: return wifi ? "Realtek Wireless LAN USB NIC" : "Realtek USB GbE Family Controller";
    case 0x14c3: case 0x0e8d: return "MediaTek Wireless LAN Card";
    case 0x168c: case 0x17cb: case 0x0cf3: return "Qualcomm Wireless Network Adapter";
    case 0x2357: return wifi ? "TP-Link Wireless USB Adapter" : "TP-Link USB Ethernet Adapter";
    case 0x0b05: return wifi ? "ASUS Wireless USB Adapter" : "ASUS USB Ethernet Adapter";
    case 0x1af4: return "Red Hat VirtIO Ethernet Adapter";
    }
    if (usb) return wifi ? "Wireless LAN USB Adapter" : "USB Ethernet Adapter";
    return wifi ? "Wireless LAN Adapter" : "MyOS network adapter";
}

#endif
