/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* win32u's own calls into ntdll (x86-64 build, 2026-12-23).
 *
 * On Windows this part of the system runs in the kernel: a program that patches ntdll's Nt* entries
 * (Office's App-V layer redirects every registry and file call that way) does not reach it.  Here
 * win32u is a DLL that imports the same exports, so inside an Office program the display settings
 * it wrote to and read from the registry went through App-V's private copy: a monitor without a
 * work area, or the graphics card of an earlier machine - Word ended at its first start after a
 * boot ("Failed to find gpu with path ...", then exit code 0x10833c0).
 *
 * ntdll exports its functions a second time under these names, pointing at the functions
 * themselves and not at the patchable system call stubs (ntdll_myos/gen_x64_syscalls.py reads
 * this list).  A service win32u starts to use belongs into the list. */
#ifndef MYOS_NT_DIRECT_H
#define MYOS_NT_DIRECT_H
#define NtAllocateVirtualMemory __myos_direct_NtAllocateVirtualMemory
#define NtClose __myos_direct_NtClose
#define NtCreateEvent __myos_direct_NtCreateEvent
#define NtCreateFile __myos_direct_NtCreateFile
#define NtCreateKey __myos_direct_NtCreateKey
#define NtCreateMutant __myos_direct_NtCreateMutant
#define NtDelayExecution __myos_direct_NtDelayExecution
#define NtDeleteKey __myos_direct_NtDeleteKey
#define NtDeleteValueKey __myos_direct_NtDeleteValueKey
#define NtDeviceIoControlFile __myos_direct_NtDeviceIoControlFile
#define NtEnumerateKey __myos_direct_NtEnumerateKey
#define NtEnumerateValueKey __myos_direct_NtEnumerateValueKey
#define NtFreeVirtualMemory __myos_direct_NtFreeVirtualMemory
#define NtMapViewOfSection __myos_direct_NtMapViewOfSection
#define NtOpenFile __myos_direct_NtOpenFile
#define NtOpenKey __myos_direct_NtOpenKey
#define NtOpenKeyEx __myos_direct_NtOpenKeyEx
#define NtOpenSection __myos_direct_NtOpenSection
#define NtQueryDirectoryFile __myos_direct_NtQueryDirectoryFile
#define NtQueryInformationProcess __myos_direct_NtQueryInformationProcess
#define NtQueryInformationToken __myos_direct_NtQueryInformationToken
#define NtQueryKey __myos_direct_NtQueryKey
#define NtQueryObject __myos_direct_NtQueryObject
#define NtQueryPerformanceCounter __myos_direct_NtQueryPerformanceCounter
#define NtQuerySystemInformation __myos_direct_NtQuerySystemInformation
#define NtQuerySystemTime __myos_direct_NtQuerySystemTime
#define NtQueryValueKey __myos_direct_NtQueryValueKey
#define NtQueryVirtualMemory __myos_direct_NtQueryVirtualMemory
#define NtReleaseMutant __myos_direct_NtReleaseMutant
#define NtResumeThread __myos_direct_NtResumeThread
#define NtSetEvent __myos_direct_NtSetEvent
#define NtSetValueKey __myos_direct_NtSetValueKey
#define NtUnmapViewOfSection __myos_direct_NtUnmapViewOfSection
#define NtWaitForMultipleObjects __myos_direct_NtWaitForMultipleObjects
#define NtWaitForSingleObject __myos_direct_NtWaitForSingleObject
#define NtYieldExecution __myos_direct_NtYieldExecution
#endif
