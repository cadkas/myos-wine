/*
 * MyOS: kernel-mode API a large display miniport needs (AMD's amdkmdag.sys).
 *
 * Push locks (as SRW locks: same size, zero = free), rundown protection, the
 * device / driver data directories, IoOpenDriverRegistryKey, precise system
 * time, try-spinlock, MDLs over I/O space, lower-device lookup, subject
 * context, and data exports.  Wine's ntoskrnl had these missing or as stubs
 * that raise an exception, which ends the driver host.
 *
 * Copyright 2026 MyOS project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winreg.h"
#include "ddk/wdm.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(ntoskrnl);

extern NTSTATUS WINAPI IoUnregisterPlugPlayNotification( void *notification );
extern int __cdecl _snwprintf( WCHAR *buf, size_t count, const WCHAR *fmt, ... );

/* ---- data exports ------------------------------------------------------------------------------ */
CCHAR KeNumberProcessors = 1;

void myos_kmd_init(void)
{
    SYSTEM_INFO si;
    GetSystemInfo( &si );
    KeNumberProcessors = (CCHAR)(si.dwNumberOfProcessors > 64 ? 64 : si.dwNumberOfProcessors);
}

/* ---- push locks: an SRWLOCK is one pointer, zero = free, like EX_PUSH_LOCK ------------------- */
void WINAPI ExInitializePushLock( void *lock )            { *(void **)lock = NULL; }
void WINAPI ExAcquirePushLockExclusiveEx( void *lock, ULONG flags ) { AcquireSRWLockExclusive( lock ); }
void WINAPI ExAcquirePushLockSharedEx( void *lock, ULONG flags )    { AcquireSRWLockShared( lock ); }
void WINAPI ExReleasePushLockExclusiveEx( void *lock, ULONG flags ) { ReleaseSRWLockExclusive( lock ); }
void WINAPI ExReleasePushLockSharedEx( void *lock, ULONG flags )    { ReleaseSRWLockShared( lock ); }

/* ---- rundown protection: one pointer-sized count, bit 0 = rundown active, count in steps of 2 - */
void WINAPI ExInitializeRundownProtection( LONG_PTR *ref )   { *ref = 0; }
void WINAPI ExReInitializeRundownProtection( LONG_PTR *ref ) { InterlockedExchangePointer( (void **)ref, NULL ); }
void WINAPI ExRundownCompleted( LONG_PTR *ref )              { InterlockedExchangePointer( (void **)ref, (void *)1 ); }

BOOLEAN WINAPI ExAcquireRundownProtection( LONG_PTR *ref )
{
    for (;;)
    {
        LONG_PTR v = *(volatile LONG_PTR *)ref;
        if (v & 1) return FALSE;
        if (InterlockedCompareExchangePointer( (void **)ref, (void *)(v + 2), (void *)v ) == (void *)v) return TRUE;
    }
}

void WINAPI ExReleaseRundownProtection( LONG_PTR *ref )
{
    for (;;)
    {
        LONG_PTR v = *(volatile LONG_PTR *)ref;
        if (InterlockedCompareExchangePointer( (void **)ref, (void *)(v - 2), (void *)v ) == (void *)v) return;
    }
}

void WINAPI ExWaitForRundownProtectionRelease( LONG_PTR *ref )
{
    for (;;)
    {
        LONG_PTR v = *(volatile LONG_PTR *)ref;
        if (InterlockedCompareExchangePointer( (void **)ref, (void *)(v | 1), (void *)v ) == (void *)v) break;
    }
    while (*(volatile LONG_PTR *)ref & ~(LONG_PTR)1) Sleep( 1 );
}

/* ---- lists, spin locks, time ------------------------------------------------------------------- */
LIST_ENTRY * WINAPI ExInterlockedInsertHeadList( LIST_ENTRY *head, LIST_ENTRY *entry, KSPIN_LOCK *lock )
{
    LIST_ENTRY *first;
    KIRQL irql;
    KeAcquireSpinLock( lock, &irql );
    first = head->Flink;
    entry->Flink = first;
    entry->Blink = head;
    first->Blink = entry;
    head->Flink = entry;
    KeReleaseSpinLock( lock, irql );
    return first == head ? NULL : first;
}

BOOLEAN WINAPI KeTryToAcquireSpinLockAtDpcLevel( KSPIN_LOCK *lock )
{
    return InterlockedCompareExchangePointer( (void **)lock, (void *)1, (void *)0 ) == NULL;
}

void WINAPI KeQuerySystemTimePrecise( LARGE_INTEGER *time )
{
    NtQuerySystemTime( time );
}

/* ---- objects, devices ---------------------------------------------------------------------------- */
void WINAPI ObDereferenceObjectDeferDelete( void *obj )
{
    ObDereferenceObject( obj );
}

#define MAX_ATTACH 256
static struct { DEVICE_OBJECT *upper, *lower; } attach_tab[MAX_ATTACH];
static SRWLOCK attach_lock = SRWLOCK_INIT;

/* called by IoAttachDeviceToDeviceStack: remember who sits under whom */
void myos_note_attach( DEVICE_OBJECT *upper, DEVICE_OBJECT *lower )
{
    int i, free_i = -1;
    AcquireSRWLockExclusive( &attach_lock );
    for (i = 0; i < MAX_ATTACH; i++)
    {
        if (attach_tab[i].upper == upper) { attach_tab[i].lower = lower; free_i = -2; break; }
        if (!attach_tab[i].upper && free_i == -1) free_i = i;
    }
    if (free_i >= 0) { attach_tab[free_i].upper = upper; attach_tab[free_i].lower = lower; }
    ReleaseSRWLockExclusive( &attach_lock );
}

DEVICE_OBJECT * WINAPI IoGetLowerDeviceObject( DEVICE_OBJECT *device )
{
    DEVICE_OBJECT *lower = NULL;
    int i;
    AcquireSRWLockShared( &attach_lock );
    for (i = 0; i < MAX_ATTACH; i++) if (attach_tab[i].upper == device) { lower = attach_tab[i].lower; break; }
    ReleaseSRWLockShared( &attach_lock );
    if (lower) ObfReferenceObject( lower );
    return lower;
}

NTSTATUS WINAPI IoAttachDeviceToDeviceStackSafe( DEVICE_OBJECT *source, DEVICE_OBJECT *target, DEVICE_OBJECT **attached )
{
    DEVICE_OBJECT *t = IoAttachDeviceToDeviceStack( source, target );
    if (attached) *attached = t;
    return t ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

NTSTATUS WINAPI IoEnumerateDeviceObjectList( DRIVER_OBJECT *driver, DEVICE_OBJECT **list, ULONG size, ULONG *count )
{
    DEVICE_OBJECT *d;
    ULONG n = 0, cap = size / sizeof(DEVICE_OBJECT *);
    for (d = driver->DeviceObject; d; d = d->NextDevice) n++;
    if (count) *count = n;
    if (n > cap) return STATUS_BUFFER_TOO_SMALL;
    n = 0;
    for (d = driver->DeviceObject; d; d = d->NextDevice) { ObfReferenceObject( d ); list[n++] = d; }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI IoVolumeDeviceToDosName( void *device, UNICODE_STRING *name )
{
    FIXME( "%p - not supported\n", device );
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS WINAPI IoWMIQueryAllData( void *block, ULONG *size, void *buffer )
{
    return STATUS_WMI_GUID_NOT_FOUND;
}

void WINAPI IoWriteErrorLogEntry( void *entry )
{
    TRACE( "%p\n", entry );                    /* IoAllocateErrorLogEntry hands out NULL: nothing to log */
}

NTSTATUS WINAPI IoUnregisterPlugPlayNotificationEx( void *notification )
{
    return IoUnregisterPlugPlayNotification( notification );
}

/* ---- directories and registry keys of a driver ---------------------------------------------- */
static NTSTATUS open_dir( const WCHAR *path, HANDLE *handle )
{
    WCHAR full[MAX_PATH], *p;
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES attr;
    IO_STATUS_BLOCK io;
    lstrcpyW( full, L"\\??\\" );
    GetSystemDirectoryW( full + 4, MAX_PATH - 64 );
    lstrcatW( full, L"\\DriverData\\" );
    lstrcatW( full, path );
    for (p = full + 7; *p; p++)                /* make the parents */
        if (*p == '\\') { *p = 0; CreateDirectoryW( full + 4, NULL ); *p = '\\'; }
    CreateDirectoryW( full + 4, NULL );
    RtlInitUnicodeString( &us, full );
    InitializeObjectAttributes( &attr, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL );
    return NtCreateFile( handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &attr, &io, NULL, FILE_ATTRIBUTE_DIRECTORY,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN_IF,
                         FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0 );
}

static const WCHAR *driver_short_name( DRIVER_OBJECT *driver )
{
    const WCHAR *n = driver && driver->DriverName.Buffer ? driver->DriverName.Buffer : L"driver";
    const WCHAR *s = wcsrchr( n, '\\' );
    return s ? s + 1 : n;
}

NTSTATUS WINAPI IoGetDriverDirectory( DRIVER_OBJECT *driver, ULONG type, ULONG flags, HANDLE *handle )
{
    WCHAR path[200];
    lstrcpyW( path, driver_short_name( driver ) );
    return open_dir( path, handle );
}

NTSTATUS WINAPI IoGetDeviceDirectory( DEVICE_OBJECT *pdo, ULONG type, ULONG flags, void *reserved, HANDLE *handle )
{
    WCHAR path[200];
    _snwprintf( path, 200, L"Devices\\%p", pdo );
    return open_dir( path, handle );
}

NTSTATUS WINAPI IoOpenDriverRegistryKey( DRIVER_OBJECT *driver, ULONG type, ACCESS_MASK access, ULONG flags, HANDLE *handle )
{
    WCHAR path[300];
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES attr;
    _snwprintf( path, 300, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\%s\\%s", driver_short_name( driver ),
               type == 0 ? L"Parameters" : L"State" );
    RtlInitUnicodeString( &us, path );
    InitializeObjectAttributes( &attr, &us, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL );
    return NtCreateKey( handle, access ? access : KEY_ALL_ACCESS, &attr, 0, NULL, 0, NULL );
}

/* ---- memory ------------------------------------------------------------------------------------------ */
typedef struct { PHYSICAL_ADDRESS addr; SIZE_T bytes; } myos_phys_range;

NTSTATUS WINAPI MmAllocateMdlForIoSpace( myos_phys_range *list, SIZE_T count, MDL **out )
{
    SIZE_T total = 0, i;
    ULONG64 *pfn;
    MDL *mdl;
    ULONG k = 0;
    for (i = 0; i < count; i++) total += list[i].bytes;
    if (!count || !total || total > 0x7fffffff) return STATUS_INVALID_PARAMETER;
    if (!(mdl = IoAllocateMdl( NULL, (ULONG)total, FALSE, FALSE, NULL ))) return STATUS_INSUFFICIENT_RESOURCES;
    pfn = (ULONG64 *)(mdl + 1);
    for (i = 0; i < count; i++)
    {
        ULONG64 a = list[i].addr.QuadPart & ~(ULONG64)0xfff, end = list[i].addr.QuadPart + list[i].bytes;
        for (; a < end; a += 0x1000) pfn[k++] = a >> 12;
    }
    mdl->ByteOffset = (ULONG)(list[0].addr.QuadPart & 0xfff);
    mdl->MdlFlags |= MDL_IO_SPACE | MDL_PAGES_LOCKED;
    *out = mdl;
    return STATUS_SUCCESS;
}

void * WINAPI MmLockPagableDataSection( void *addr )
{
    return addr;
}

/* ---- processes, security ----------------------------------------------------------------------- */
LONGLONG WINAPI PsGetProcessCreateTimeQuadPart( void *process )
{
    return 0;
}

char * WINAPI PsGetProcessImageFileName( void *process )
{
    static char name[] = "System";
    return name;
}

void WINAPI SeCaptureSubjectContext( SECURITY_SUBJECT_CONTEXT *ctx )
{
    memset( ctx, 0, sizeof(*ctx) );
}
void WINAPI SeLockSubjectContext( SECURITY_SUBJECT_CONTEXT *ctx )    { }
void WINAPI SeUnlockSubjectContext( SECURITY_SUBJECT_CONTEXT *ctx )  { }
void WINAPI SeReleaseSubjectContext( SECURITY_SUBJECT_CONTEXT *ctx ) { }

/* ---- names ------------------------------------------------------------------------------------------- */
#ifdef _WIN64
void WINAPI FsRtlDissectName( UNICODE_STRING path, UNICODE_STRING *first, UNICODE_STRING *rest )
{
    USHORT n = path.Length / sizeof(WCHAR), i = 0, s;
    first->Length = first->MaximumLength = 0; first->Buffer = NULL;
    rest->Length = rest->MaximumLength = 0; rest->Buffer = NULL;
    if (!n) return;
    if (path.Buffer[0] == '\\') i++;
    s = i;
    while (i < n && path.Buffer[i] != '\\') i++;
    first->Buffer = path.Buffer + s;
    first->Length = first->MaximumLength = (i - s) * sizeof(WCHAR);
    if (i < n)
    {
        rest->Buffer = path.Buffer + i + 1;
        rest->Length = rest->MaximumLength = (n - i - 1) * sizeof(WCHAR);
    }
}
#endif
