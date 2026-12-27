/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* myos_winver.h - the version of Windows that programs are told, in one place: kernel (PEB, shared page, registry), the Wine
 * backend's ntdll, MyOS' own kernel32, the shell's "ver", the SMB server and the Remote Desktop client.
 *
 * Windows 11 25H2 since 2026-12-25 (Windows 10 22H2 = 19045 before).  Things that go with the number:
 *   - the numbers of the NT system calls (wine/ntdll_myos/nt_services_x64.txt): programs that call the kernel themselves look
 *     them up in tables of their own by the build number;
 *   - the version of the system DLLs' files (Wine patch 0190), which programs read when they want to be sure;
 *   - from build 22000 on programs draw for Windows 11: rounded corners, the backdrop of the title bar (Mica).
 * The words in the registry are the ones of a real Windows 11, which still calls itself "Windows 10 Pro" there - programs
 * that show a name go by the build. */
#ifndef MYOS_WINVER_H
#define MYOS_WINVER_H

#define MYOS_WIN_MAJOR        10
#define MYOS_WIN_MINOR        0
#define MYOS_WIN_BUILD        26200
#define MYOS_WIN_REVISION     9711
#define MYOS_WIN_FILE_BUILD   26100         /* 25H2 is 24H2 with a switch thrown: its files and system calls have the older number */

#define MYOS_WIN_STR2(x) #x
#define MYOS_WIN_STR(x) MYOS_WIN_STR2(x)
#define MYOS_WIN_BUILD_STR    MYOS_WIN_STR(MYOS_WIN_BUILD)
#define MYOS_WIN_VERSION_STR  "10.0." MYOS_WIN_BUILD_STR                                     /* 10.0.26200 */
#define MYOS_WIN_DISPLAY      "25H2"
#define MYOS_WIN_BRANCH       "ge_release"
#define MYOS_WIN_LAB          "26100.ge_release.240331-1435"
#if defined(__aarch64__)
#define MYOS_WIN_LAB_EX       "26100.1.arm64fre.ge_release.240331-1435"
#else
#define MYOS_WIN_LAB_EX       "26100.1.amd64fre.ge_release.240331-1435"
#endif
#define MYOS_WIN_LCU          "10.0." MYOS_WIN_STR(MYOS_WIN_FILE_BUILD) "." MYOS_WIN_STR(MYOS_WIN_REVISION)

#endif
