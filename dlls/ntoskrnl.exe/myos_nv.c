/*
 * MyOS: kernel-mode API Nvidia's display driver (nvlddmkm.sys) and its PCI filter (nvpciflt.sys)
 * import and Wine's ntoskrnl lacked or only had as stubs that raise an exception.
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

extern void WINAPI ExFreePool( void *ptr );
extern PDEVICE_OBJECT WINAPI IoGetLowerDeviceObject( PDEVICE_OBJECT device );   /* MyOS 0095 */
extern void ObReferenceObject( void *obj );                                        /* ntoskrnl.c */
extern ULONGLONG WINAPI KeQueryInterruptTime( void );

/* ---- data exports ------------------------------------------------------------------------------ */
ULONG_PTR KiBugCheckData[5];
/* Everything a driver in the driver host touches is its "kernel" memory (buffers of programs are copied
 * into the host's memory before a driver sees them), so no address above the null page counts as a user
 * address: Nvidia's resource manager refused its own parameter blocks as user pointers otherwise. */
void *MmHighestUserAddress = (void *)(ULONG_PTR)0xffff;
void *MmSystemRangeStart   = (void *)(ULONG_PTR)0x10000;

/* ---- registry callbacks: accepted, never called (nothing reports registry operations) ---------- */
static LONG cm_cookie;

NTSTATUS WINAPI CmRegisterCallbackEx( void *function, const UNICODE_STRING *altitude, void *driver,
                                      void *context, LARGE_INTEGER *cookie, void *reserved )
{
    TRACE( "%p %p %p %p %p\n", function, altitude, driver, context, cookie );
    if (!function || !cookie) return STATUS_INVALID_PARAMETER;
    cookie->QuadPart = InterlockedIncrement( &cm_cookie );
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI CmCallbackGetKeyObjectID( LARGE_INTEGER *cookie, void *object, ULONG_PTR *id,
                                          UNICODE_STRING **name )
{
    return STATUS_INVALID_PARAMETER;
}

/* ---- lookaside lists ------------------------------------------------------------------------------ */
static void * WINAPI lookaside_default_allocate( POOL_TYPE type, SIZE_T size, ULONG tag, LOOKASIDE_LIST_EX *list )
{
    return ExAllocatePoolWithTag( type, size, tag );
}

static void WINAPI lookaside_default_free( void *entry, LOOKASIDE_LIST_EX *list )
{
    ExFreePool( entry );
}

NTSTATUS WINAPI ExInitializeLookasideListEx( LOOKASIDE_LIST_EX *list, PALLOCATE_FUNCTION_EX allocate,
                                             PFREE_FUNCTION_EX free, POOL_TYPE type, ULONG flags,
                                             SIZE_T size, ULONG tag, USHORT depth )
{
    GENERAL_LOOKASIDE_POOL *l = &list->L;

    TRACE( "%p %p %p %u %#lx %Iu %#lx %u\n", list, allocate, free, type, flags, size, tag, depth );
    memset( l, 0, sizeof(*l) );
    RtlInitializeSListHead( &l->ListHead );
    l->Depth = 32;           /* the inline ExFreeToLookasideListEx keeps at most Depth entries */
    l->MaximumDepth = 256;
    l->Type = type | flags;
    l->Tag = tag;
    l->Size = (ULONG)size;
    l->AllocateEx = allocate ? allocate : lookaside_default_allocate;
    l->FreeEx = free ? free : lookaside_default_free;
    InitializeListHead( &l->ListEntry );
    return STATUS_SUCCESS;
}

void WINAPI ExDeleteLookasideListEx( LOOKASIDE_LIST_EX *list )
{
    void *entry;

    TRACE( "%p\n", list );
    while ((entry = RtlInterlockedPopEntrySList( &list->L.ListHead )))
        list->L.FreeEx( entry, list );
}

/* ---- resources --------------------------------------------------------------------------------- */
void * WINAPI ExEnterCriticalRegionAndAcquireResourceExclusive( ERESOURCE *resource )
{
    KeEnterCriticalRegion();
    ExAcquireResourceExclusiveLite( resource, TRUE );
    return KeGetCurrentThread();
}

void WINAPI ExReleaseResourceAndLeaveCriticalRegion( ERESOURCE *resource )
{
    ExReleaseResourceForThreadLite( resource, (ERESOURCE_THREAD)KeGetCurrentThread() );
    KeLeaveCriticalRegion();
}

/* ---- time -------------------------------------------------------------------------------------- */
ULONG WINAPI ExQueryTimerResolution( ULONG *maximum, ULONG *minimum, ULONG *current )
{
    /* 100-ns units; the MyOS kernel ticks at 1000 Hz */
    if (maximum) *maximum = 156250;
    if (minimum) *minimum = 5000;
    if (current) *current = 10000;
    return 10000;
}

ULONGLONG WINAPI KeQueryUnbiasedInterruptTime( void )
{
    ULONGLONG t;
    if (!QueryUnbiasedInterruptTime( &t )) t = KeQueryInterruptTime();
    return t;
}

/* ---- work items with the work item in the callback ---------------------------------------------- */
struct myos_work_item_view          /* the start of ntoskrnl.c's struct _IO_WORKITEM */
{
    DEVICE_OBJECT *device;
};

typedef void (WINAPI *work_routine_ex)( void *io_object, void *context, PIO_WORKITEM item );

struct work_ex
{
    work_routine_ex routine;
    void *context;
    PIO_WORKITEM item;
    DEVICE_OBJECT *device;
};

static void WINAPI run_work_ex( TP_CALLBACK_INSTANCE *instance, void *arg )
{
    struct work_ex w = *(struct work_ex *)arg;

    HeapFree( GetProcessHeap(), 0, arg );
    w.routine( w.device, w.context, w.item );
    if (w.device) ObDereferenceObject( w.device );
}

void WINAPI IoQueueWorkItemEx( PIO_WORKITEM item, void *routine, WORK_QUEUE_TYPE type, void *context )
{
    struct work_ex *w = HeapAlloc( GetProcessHeap(), 0, sizeof(*w) );

    TRACE( "%p %p %u %p\n", item, routine, type, context );
    if (!w) { ERR( "out of memory, work item %p not queued\n", item ); return; }
    w->routine = routine;
    w->context = context;
    w->item = item;
    w->device = ((struct myos_work_item_view *)item)->device;
    if (w->device) ObReferenceObject( w->device );
    if (!TrySubmitThreadpoolCallback( run_work_ex, w, NULL ))
    {
        ERR( "work item %p not queued\n", item );
        if (w->device) ObDereferenceObject( w->device );
        HeapFree( GetProcessHeap(), 0, w );
    }
}

/* ---- processor topology ------------------------------------------------------------------------- */
NTSTATUS WINAPI KeQueryLogicalProcessorRelationship( PROCESSOR_NUMBER *number, LOGICAL_PROCESSOR_RELATIONSHIP rel,
                                                     SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *info, ULONG *length )
{
    DWORD len;

    if (!length) return STATUS_INVALID_PARAMETER;
    len = *length;
    if (GetLogicalProcessorInformationEx( rel, info, &len ))
    {
        *length = len;
        return STATUS_SUCCESS;
    }
    *length = len;
    return GetLastError() == ERROR_INSUFFICIENT_BUFFER ? STATUS_INFO_LENGTH_MISMATCH : STATUS_INVALID_PARAMETER;
}

/* ---- resource descriptors -----------------------------------------------------------------------
 * Windows packs CM_PARTIAL_RESOURCE_DESCRIPTOR to 4 bytes (Wine's wdm.h does not): Type at 0,
 * Flags at 2, Start at 4, Length at 12.  IO_RESOURCE_DESCRIPTOR: Option 0, Type 1, Flags 4,
 * Length 8, Alignment 12, MinimumAddress 16, MaximumAddress 24. */
#define RES_PORT          1
#define RES_MEMORY        3
#define RES_MEMORY_LARGE  7
#define LARGE_40          0x200
#define LARGE_48          0x400
#define LARGE_64          0x800

static ULONGLONG large_length( USHORT flags, ULONG length )
{
    if (flags & LARGE_40) return (ULONGLONG)length << 8;
    if (flags & LARGE_48) return (ULONGLONG)length << 16;
    if (flags & LARGE_64) return (ULONGLONG)length << 32;
    return length;
}

static NTSTATUS encode_length( UCHAR type, ULONGLONG length, UCHAR *type_out, USHORT *flags, ULONG *len_out )
{
    *flags &= ~(LARGE_40 | LARGE_48 | LARGE_64);
    if (length <= 0xffffffffULL)
    {
        *type_out = (type == RES_MEMORY_LARGE) ? RES_MEMORY : type;
        *len_out = (ULONG)length;
        return STATUS_SUCCESS;
    }
    if (type == RES_PORT) return STATUS_INVALID_PARAMETER;
    *type_out = RES_MEMORY_LARGE;
    if (!(length & 0xff) && (length >> 8) <= 0xffffffffULL) { *flags |= LARGE_40; *len_out = (ULONG)(length >> 8); }
    else if (!(length & 0xffff) && (length >> 16) <= 0xffffffffULL) { *flags |= LARGE_48; *len_out = (ULONG)(length >> 16); }
    else if (!(length & 0xffffffffULL)) { *flags |= LARGE_64; *len_out = (ULONG)(length >> 32); }
    else return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

ULONGLONG WINAPI RtlCmDecodeMemIoResource( void *descriptor, ULONGLONG *start )
{
    UCHAR *d = descriptor;
    USHORT flags = *(USHORT *)(d + 2);
    ULONG length = *(ULONG *)(d + 12);

    if (start) *start = *(ULONGLONG *)(d + 4);
    switch (d[0])
    {
    case RES_PORT: case RES_MEMORY: return length;
    case RES_MEMORY_LARGE: return large_length( flags, length );
    default: return 0;
    }
}

NTSTATUS WINAPI RtlCmEncodeMemIoResource( void *descriptor, UCHAR type, ULONGLONG length, ULONGLONG start )
{
    UCHAR *d = descriptor;
    USHORT flags = *(USHORT *)(d + 2);
    UCHAR t;
    ULONG len;
    NTSTATUS status = encode_length( type, length, &t, &flags, &len );

    if (status) return status;
    d[0] = t;
    *(USHORT *)(d + 2) = flags;
    *(ULONGLONG *)(d + 4) = start;
    *(ULONG *)(d + 12) = len;
    return STATUS_SUCCESS;
}

ULONGLONG WINAPI RtlIoDecodeMemIoResource( void *descriptor, ULONGLONG *alignment, ULONGLONG *minimum,
                                           ULONGLONG *maximum )
{
    UCHAR *d = descriptor;
    USHORT flags = *(USHORT *)(d + 4);
    ULONG length = *(ULONG *)(d + 8), align = *(ULONG *)(d + 12);

    if (minimum) *minimum = *(ULONGLONG *)(d + 16);
    if (maximum) *maximum = *(ULONGLONG *)(d + 24);
    switch (d[1])
    {
    case RES_PORT: case RES_MEMORY:
        if (alignment) *alignment = align;
        return length;
    case RES_MEMORY_LARGE:
        if (alignment) *alignment = large_length( flags, align );
        return large_length( flags, length );
    default:
        if (alignment) *alignment = 0;
        return 0;
    }
}

NTSTATUS WINAPI RtlIoEncodeMemIoResource( void *descriptor, UCHAR type, ULONGLONG length, ULONGLONG alignment,
                                          ULONGLONG minimum, ULONGLONG maximum )
{
    UCHAR *d = descriptor;
    USHORT flags = *(USHORT *)(d + 4);
    UCHAR t;
    ULONG len;
    NTSTATUS status = encode_length( type, length, &t, &flags, &len );

    if (status) return status;
    if (t == RES_MEMORY_LARGE)
    {
        int shift = (flags & LARGE_40) ? 8 : (flags & LARGE_48) ? 16 : 32;
        alignment >>= shift;
    }
    if (alignment > 0xffffffffULL) return STATUS_INVALID_PARAMETER;
    d[1] = t;
    *(USHORT *)(d + 4) = flags;
    *(ULONG *)(d + 8) = len;
    *(ULONG *)(d + 12) = (ULONG)alignment;
    *(ULONGLONG *)(d + 16) = minimum;
    *(ULONGLONG *)(d + 24) = maximum;
    return STATUS_SUCCESS;
}

/* ---- IRPs and device stacks ---------------------------------------------------------------------- */
static NTSTATUS WINAPI forward_done( DEVICE_OBJECT *device, IRP *irp, void *context )
{
    KeSetEvent( context, IO_NO_INCREMENT, FALSE );
    return STATUS_MORE_PROCESSING_REQUIRED;
}

BOOLEAN WINAPI IoForwardIrpSynchronously( DEVICE_OBJECT *device, IRP *irp )
{
    KEVENT event;
    NTSTATUS status;

    TRACE( "%p %p\n", device, irp );
    KeInitializeEvent( &event, NotificationEvent, FALSE );
    IoCopyCurrentIrpStackLocationToNext( irp );
    IoSetCompletionRoutine( irp, forward_done, &event, TRUE, TRUE, TRUE );
    status = IoCallDriver( device, irp );
    if (status == STATUS_PENDING)
        KeWaitForSingleObject( &event, Executive, KernelMode, FALSE, NULL );
    return TRUE;
}

DEVICE_OBJECT * WINAPI IoGetDeviceAttachmentBaseRef( DEVICE_OBJECT *device )
{
    DEVICE_OBJECT *cur = device, *lower;

    ObReferenceObject( cur );
    while ((lower = IoGetLowerDeviceObject( cur )))   /* referenced */
    {
        ObDereferenceObject( cur );
        cur = lower;
    }
    return cur;
}

void WINAPI IoRequestDeviceEject( DEVICE_OBJECT *device )
{
    FIXME( "%p: no device ejection in the driver host\n", device );
}

void WINAPI IoInvalidateDeviceState( DEVICE_OBJECT *device )
{
    TRACE( "%p\n", device );
}

/* ---- dispatcher objects, APCs --------------------------------------------------------------------- */
LONG WINAPI KeReadStateSemaphore( PRKSEMAPHORE semaphore )
{
    return semaphore->Header.SignalState;
}

BOOLEAN WINAPI KeInsertQueueApc( void *apc, void *arg1, void *arg2, LONG increment )
{
    static LONG once;
    if (!InterlockedExchange( &once, 1 )) FIXME( "%p: kernel APCs are not delivered in the driver host\n", apc );
    return FALSE;
}

/* ---- reserved mappings: the pages of an MDL are already mapped in the driver host -------------- */
void * WINAPI MmAllocateMappingAddress( SIZE_T size, ULONG tag )
{
    return VirtualAlloc( NULL, size, MEM_RESERVE, PAGE_NOACCESS );
}

void WINAPI MmFreeMappingAddress( void *base, ULONG tag )
{
    if (base) VirtualFree( base, 0, MEM_RELEASE );
}

void * WINAPI MmMapLockedPagesWithReservedMapping( void *base, ULONG tag, MDL *mdl, MEMORY_CACHING_TYPE cache )
{
    return MmMapLockedPagesSpecifyCache( mdl, KernelMode, cache, NULL, FALSE, 0 );
}

void WINAPI MmUnmapReservedMapping( void *base, ULONG tag, MDL *mdl )
{
}

/* ---- quotas, impersonation, names, security ---------------------------------------------------- */
void WINAPI PsChargePoolQuota( void *process, POOL_TYPE type, SIZE_T amount )
{
}

void WINAPI PsReturnPoolQuota( void *process, POOL_TYPE type, SIZE_T amount )
{
}

void * WINAPI PsReferenceImpersonationToken( void *thread, BOOLEAN *copy, BOOLEAN *effective_only, void *level )
{
    return NULL;   /* no thread of the driver host impersonates */
}

void WINAPI PsDereferenceImpersonationToken( void *token )
{
    if (token) ObDereferenceObject( token );
}

NTSTATUS WINAPI RtlVolumeDeviceToDosName( void *volume_device, UNICODE_STRING *dos_name )
{
    return STATUS_NOT_FOUND;
}

NTSTATUS WINAPI SeCaptureSecurityDescriptor( PSECURITY_DESCRIPTOR input, KPROCESSOR_MODE mode, POOL_TYPE pool,
                                             BOOLEAN force, PSECURITY_DESCRIPTOR *output )
{
    ULONG len;
    void *copy;
    NTSTATUS status;

    if (!output) return STATUS_INVALID_PARAMETER;
    *output = NULL;
    if (!input) return STATUS_SUCCESS;
    len = RtlLengthSecurityDescriptor( input );
    if (!len || !(copy = ExAllocatePoolWithTag( pool, len, 0x63655353 /* "SSec" */ )))
        return STATUS_INSUFFICIENT_RESOURCES;
    if (((SECURITY_DESCRIPTOR_RELATIVE *)input)->Control & SE_SELF_RELATIVE)
        memcpy( copy, input, len );
    else if ((status = RtlMakeSelfRelativeSD( input, copy, &len )))
    {
        ExFreePool( copy );
        return status;
    }
    *output = copy;
    return STATUS_SUCCESS;
}
