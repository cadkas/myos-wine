/*
 * MyOS: hardware access for drivers in the user-mode driver host.
 *
 * The MyOS kernel hands a driver process PCI configuration space, the memory
 * BARs of a device, contiguous DMA memory and the device's interrupt through
 * one system call (kernel/drvhost.c, reached through ntdll's __myos_drv_ctl).
 * This file puts the kernel-mode API on top of it: MmMapIoSpace,
 * MmAllocateContiguousMemory*, MmGetPhysicalAddress, IoConnectInterrupt,
 * KeSynchronizeExecution, and the helpers hal.dll uses for HalGetBusData*.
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

/* kernel/drvhost.h */
#define DRV_PCI_READ    1
#define DRV_PCI_WRITE   2
#define DRV_MAP_IO      3
#define DRV_DMA_ALLOC   4
#define DRV_UNMAP       5
#define DRV_IRQ_ATTACH  6
#define DRV_IRQ_WAIT    7
#define DRV_IRQ_DETACH  8
#define DRV_PCI_BAR    11
#define DRV_PAGES      25      /* MyOS (0080): frames of ordinary memory, pinned */

struct drv_req
{
    unsigned int bus, dev, fn;
    unsigned int off, len, value;
    unsigned __int64 phys, size, va;
};

static LONGLONG drv_call( unsigned int op, struct drv_req *req )
{
    static LONGLONG (__cdecl *call)( unsigned int, void * );
    static int looked;

    if (!looked)
    {
        call = (void *)GetProcAddress( GetModuleHandleA( "ntdll.dll" ), "__myos_drv_ctl" );
        looked = 1;
    }
    return call ? call( op, req ) : -1;
}

/* ---- PCI configuration space (hal.dll: HalGetBusDataByOffset / HalSetBusDataByOffset) ---- */

/* devices a driver looked at, with their interrupt line: IoConnectInterrupt gets
 * no device, only the vector HalGetInterruptVector made from that line */
static struct { unsigned int bus, dev, fn, line; } seen[32];
static unsigned int nseen;
static CRITICAL_SECTION hw_cs = { NULL, -1, 0, 0, 0, 0 };

static void note_device( unsigned int bus, unsigned int dev, unsigned int fn )
{
    struct drv_req r = { bus, dev, fn, 0x3c, 1 };
    unsigned int i;

    if (drv_call( DRV_PCI_READ, &r )) return;
    EnterCriticalSection( &hw_cs );
    for (i = 0; i < nseen; i++) if (seen[i].bus == bus && seen[i].dev == dev && seen[i].fn == fn) break;
    if (i == nseen && nseen < ARRAY_SIZE(seen)) nseen++;
    if (i < nseen) { seen[i].bus = bus; seen[i].dev = dev; seen[i].fn = fn; seen[i].line = r.value & 0xff; }
    LeaveCriticalSection( &hw_cs );
}

/* slot = PCI_SLOT_NUMBER: device in bits 0-4, function in bits 5-7.  Returns the bytes
 * transferred; 0 = no such bus, 2 with vendor id 0xffff = empty slot (as the HAL does). */
ULONG WINAPI MyosHwPciConfig( ULONG bus, ULONG slot, void *buffer, ULONG offset, ULONG length, BOOL write )
{
    unsigned int dev = slot & 0x1f, fn = (slot >> 5) & 7;
    unsigned char *p = buffer;
    struct drv_req r = { bus, dev, fn, 0, 2 };
    ULONG done = 0;

    if (bus > 255 || !buffer) return 0;
    if (drv_call( DRV_PCI_READ, &r ) || (r.value & 0xffff) == 0xffff)
    {
        if (!write && !offset && length >= 2) { p[0] = p[1] = 0xff; return 2; }
        return 0;
    }
    while (done < length && offset + done < 4096)   /* MyOS (0097): PCIe extended space through ECAM */
    {
        unsigned int at = offset + done, n = length - done;

        if ((at & 1) || n < 2) n = 1;
        else if ((at & 2) || n < 4) n = 2;
        else n = 4;
        r.off = at; r.len = n;
        if (write)
        {
            r.value = 0;
            memcpy( &r.value, p + done, n );
            if (drv_call( DRV_PCI_WRITE, &r )) break;
        }
        else
        {
            if (drv_call( DRV_PCI_READ, &r )) break;
            memcpy( p + done, &r.value, n );
        }
        done += n;
    }
    if (!write) note_device( bus, dev, fn );
    return done;
}

/* base and size of BAR `index` of a PCI function, as the kernel assigned it; flags: bit 0 = I/O
 * ports, bit 1 = 64-bit (the next index is its upper half).  FALSE = no such BAR. */
BOOL WINAPI MyosHwPciBar( ULONG bus, ULONG slot, ULONG index, ULONGLONG *base, ULONGLONG *size, ULONG *flags )
{
    struct drv_req r = { bus, slot & 0x1f, (slot >> 5) & 7 };

    r.off = index;
    if (drv_call( DRV_PCI_BAR, &r ) || !r.size) return FALSE;
    *base = r.phys; *size = r.size; *flags = r.value;
    return TRUE;
}

/* the vector IoConnectInterrupt is to be called with for a device's interrupt line */
ULONG WINAPI MyosHwInterruptVector( ULONG bus, ULONG line )
{
    ULONG ret = 0;
    unsigned int i;

    EnterCriticalSection( &hw_cs );
    for (i = nseen; i-- > 0;)
        if (seen[i].bus == bus && seen[i].line == line) { ret = 0x100 + i; break; }
    LeaveCriticalSection( &hw_cs );
    return ret;
}

/* ---- device memory and DMA memory ---- */

/* a virtio driver allocates one block per queue: 64 were too few for virtio-serial (64 queues + buffers) */
static struct { void *va; unsigned __int64 phys; SIZE_T size; } dma[1024];

/***********************************************************************
 *           MmMapIoSpace   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmMapIoSpace( PHYSICAL_ADDRESS addr, SIZE_T size, DWORD cache )
{
    struct drv_req r = { ~0u, 0, 0 };          /* the kernel finds the device by the address range */

    r.phys = addr.QuadPart; r.size = size;
    r.value = cache;                           /* MmWriteCombined (2): a graphics aperture */
    if (drv_call( DRV_MAP_IO, &r ))
    {
        WARN( "no device memory at %s, %Iu bytes\n", wine_dbgstr_longlong(addr.QuadPart), size );
        return NULL;
    }
    TRACE( "%s, %Iu bytes -> %p\n", wine_dbgstr_longlong(addr.QuadPart), size, (void *)(ULONG_PTR)r.va );
    return (void *)(ULONG_PTR)r.va;
}

/***********************************************************************
 *           MmUnmapIoSpace   (NTOSKRNL.EXE.@)
 */
VOID WINAPI MmUnmapIoSpace( PVOID base, SIZE_T size )
{
    struct drv_req r = { 0 };

    r.va = (ULONG_PTR)base;
    drv_call( DRV_UNMAP, &r );
}

static void *alloc_contiguous_cache( SIZE_T size, MEMORY_CACHING_TYPE cache )
{
    struct drv_req r = { 0 };
    unsigned int i;

    r.size = size;
    r.value = (cache == MmWriteCombined) ? 2u : (cache == MmNonCached) ? 3u : 0u;
    if (!size || drv_call( DRV_DMA_ALLOC, &r )) return NULL;
    EnterCriticalSection( &hw_cs );
    for (i = 0; i < ARRAY_SIZE(dma); i++) if (!dma[i].va) break;
    if (i < ARRAY_SIZE(dma)) { dma[i].va = (void *)(ULONG_PTR)r.va; dma[i].phys = r.phys; dma[i].size = (size + 0xfff) & ~(SIZE_T)0xfff; }
    LeaveCriticalSection( &hw_cs );
    if (i == ARRAY_SIZE(dma)) { drv_call( DRV_UNMAP, &r ); return NULL; }
    return (void *)(ULONG_PTR)r.va;
}

static void *alloc_contiguous( SIZE_T size )
{
    return alloc_contiguous_cache( size, MmCached );
}

/***********************************************************************
 *           MmAllocateContiguousMemory   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmAllocateContiguousMemory( SIZE_T size, PHYSICAL_ADDRESS highest )
{
    if ((ULONGLONG)highest.QuadPart < 0xffffffffull) FIXME( "limit %s: memory below 4 GB is handed out\n", wine_dbgstr_longlong(highest.QuadPart) );
    return alloc_contiguous_cache( size, MmCached );
}

/***********************************************************************
 *           MmAllocateContiguousMemorySpecifyCache   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmAllocateContiguousMemorySpecifyCache( SIZE_T size, PHYSICAL_ADDRESS lowest, PHYSICAL_ADDRESS highest,
                                                     PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache )
{
    return alloc_contiguous_cache( size, cache );
}

/***********************************************************************
 *           MmFreeContiguousMemory   (NTOSKRNL.EXE.@)
 */
VOID WINAPI MmFreeContiguousMemory( PVOID base )
{
    struct drv_req r = { 0 };
    unsigned int i;

    if (!base) return;
    EnterCriticalSection( &hw_cs );
    for (i = 0; i < ARRAY_SIZE(dma); i++) if (dma[i].va == base) { dma[i].va = NULL; break; }
    LeaveCriticalSection( &hw_cs );
    r.va = (ULONG_PTR)base;
    drv_call( DRV_UNMAP, &r );
}

/***********************************************************************
 *           MmFreeContiguousMemorySpecifyCache   (NTOSKRNL.EXE.@)
 */
VOID WINAPI MmFreeContiguousMemorySpecifyCache( PVOID base, SIZE_T size, MEMORY_CACHING_TYPE cache )
{
    MmFreeContiguousMemory( base );
}

/***********************************************************************
 *           MmAllocatePagesForMdlEx   (NTOSKRNL.EXE.@)
 *
 * Physical pages that belong to the caller until MmFreePagesFromMdl: an MDL whose page frame numbers
 * (8 bytes each behind the header, as Windows x64 lays them out) name them.  The pages are zeroed,
 * lie below 4 GB and are mapped (MappedSystemVa).  As on Windows the MDL may describe fewer bytes
 * than asked for - one run of pages is taken, and when memory is tight a shorter one.
 * A memory balloon driver hands such pages to the host.
 */
PHYSICAL_ADDRESS WINAPI MmGetPhysicalAddress( void *va );

PMDL WINAPI MmAllocatePagesForMdlEx( PHYSICAL_ADDRESS low, PHYSICAL_ADDRESS high, PHYSICAL_ADDRESS skip,
                                     SIZE_T size, MEMORY_CACHING_TYPE cache, ULONG flags )
{
    SIZE_T pages = (size + 0xfff) >> 12, i;
    ULONGLONG phys = 0;
    ULONG_PTR *pfn;
    void *va = NULL;
    MDL *mdl;

    if (!pages) return NULL;
    if (pages > 16384) pages = 16384;               /* one block of the driver host: 64 MB (graphics drivers) */
    while (pages)
    {
        if ((va = alloc_contiguous_cache( pages << 12, cache )))
        {
            phys = MmGetPhysicalAddress( va ).QuadPart;
            if (phys && (ULONGLONG)high.QuadPart >= phys + (pages << 12) - 1 && (ULONGLONG)low.QuadPart <= phys) break;
            MmFreeContiguousMemory( va );           /* outside the range the caller can use */
            return NULL;
        }
        pages >>= 1;
    }
    if (!pages) return NULL;
    if (!(mdl = ExAllocatePool( NonPagedPool, sizeof(*mdl) + pages * sizeof(ULONG_PTR) )))
    {
        MmFreeContiguousMemory( va );
        return NULL;
    }
    memset( mdl, 0, sizeof(*mdl) );
    mdl->Size = sizeof(*mdl) + pages * sizeof(ULONG_PTR);
    mdl->MdlFlags = 0x0002 /* MDL_PAGES_LOCKED */ | 0x0001 /* MDL_MAPPED_TO_SYSTEM_VA */;
    mdl->MappedSystemVa = va;
    mdl->StartVa = va;
    mdl->ByteCount = pages << 12;
    pfn = (ULONG_PTR *)(mdl + 1);
    for (i = 0; i < pages; i++) pfn[i] = (phys >> 12) + i;
    return mdl;
}

/***********************************************************************
 *           MmFreePagesFromMdl   (NTOSKRNL.EXE.@)
 *
 * The pages go back; the MDL itself is the caller's to free (ExFreePool).
 */
VOID WINAPI MmFreePagesFromMdl( PMDL mdl )
{
    if (!mdl || !mdl->MappedSystemVa) return;
    MmFreeContiguousMemory( mdl->MappedSystemVa );
    mdl->MappedSystemVa = NULL;
}

/***********************************************************************
 *           KeGetProcessorIndexFromNumber   (NTOSKRNL.EXE.@)
 *
 * One processor group: a processor's index is its number.
 */
ULONG WINAPI KeGetProcessorIndexFromNumber( PROCESSOR_NUMBER *number )
{
    if (!number || number->Group || number->Number >= KeQueryActiveProcessorCountEx( 0 )) return ~0u;
    return number->Number;
}

/***********************************************************************
 *           KeGetProcessorNumberFromIndex   (NTOSKRNL.EXE.@)
 */
NTSTATUS WINAPI KeGetProcessorNumberFromIndex( ULONG index, PROCESSOR_NUMBER *number )
{
    if (!number || index >= KeQueryActiveProcessorCountEx( 0 )) return STATUS_INVALID_PARAMETER;
    number->Group = 0;
    number->Number = index;
    number->Reserved = 0;
    return STATUS_SUCCESS;
}

/***********************************************************************
 *           ExInterlockedInsertTailList   (NTOSKRNL.EXE.@)
 *
 * Returns the entry that was the list's last one, NULL for an empty list.
 */
LIST_ENTRY * WINAPI ExInterlockedInsertTailList( LIST_ENTRY *head, LIST_ENTRY *entry, KSPIN_LOCK *lock )
{
    LIST_ENTRY *last;
    KIRQL irql;

    KeAcquireSpinLock( lock, &irql );
    last = head->Blink;
    entry->Flink = head;
    entry->Blink = last;
    last->Flink = entry;
    head->Blink = entry;
    KeReleaseSpinLock( lock, irql );
    return last == head ? NULL : last;
}

/***********************************************************************
 *           WmiTraceMessage   (NTOSKRNL.EXE.@)
 *
 * Software tracing (WPP) of a driver: nobody listens.
 */
NTSTATUS WINAPIV WmiTraceMessage( ULONG64 logger, ULONG flags, const GUID *guid, USHORT number, ... )
{
    return STATUS_SUCCESS;
}

/***********************************************************************
 *           WmiQueryTraceInformation   (NTOSKRNL.EXE.@)
 */
NTSTATUS WINAPI WmiQueryTraceInformation( ULONG class, void *info, ULONG len, ULONG *needed, void *buffer )
{
    if (needed) *needed = 0;
    return STATUS_NOT_SUPPORTED;
}

/***********************************************************************
 *           MmGetPhysicalAddress   (NTOSKRNL.EXE.@)
 */
PHYSICAL_ADDRESS WINAPI MmGetPhysicalAddress( void *va )
{
    PHYSICAL_ADDRESS ret;
    unsigned int i;

    ret.QuadPart = 0;
    EnterCriticalSection( &hw_cs );
    for (i = 0; i < ARRAY_SIZE(dma); i++)
        if (dma[i].va && (char *)va >= (char *)dma[i].va && (char *)va < (char *)dma[i].va + dma[i].size)
        {
            ret.QuadPart = dma[i].phys + ((char *)va - (char *)dma[i].va);
            break;
        }
    LeaveCriticalSection( &hw_cs );
    if (!ret.QuadPart && va)
    {
        /* MyOS (0080): ordinary memory - the kernel pins the page and names its frame */
        unsigned __int64 pfn = 0;
        struct drv_req r = { 0 };
        r.va = (ULONG_PTR)va; r.size = 1; r.phys = (ULONG_PTR)&pfn; r.len = 1;
        if (!drv_call( DRV_PAGES, &r ) && pfn) ret.QuadPart = (LONGLONG)(pfn << 12) | ((ULONG_PTR)va & 0xfff);
    }
    if (!ret.QuadPart) FIXME( "%p: no physical address\n", va );
    return ret;
}

/* ---- interrupts ---- */

typedef BOOLEAN (WINAPI *service_routine)( void *interrupt, void *context );
typedef BOOLEAN (WINAPI *synchronize_routine)( void *context );

struct interrupt
{
    unsigned int     id;
    service_routine  routine;
    void            *context;
    CRITICAL_SECTION cs;          /* the interrupt's spin lock */
    HANDLE           thread;
    LONG             stop;
    ULONG            fired;       /* MyOS: the messages (bit i = message i) of the interrupts being served */
};

static DWORD WINAPI interrupt_thread( void *arg )
{
    struct interrupt *intr = arg;

    while (!intr->stop)
    {
        struct drv_req r = { 0 };
        LONGLONG ret;

        r.value = intr->id; r.size = 500;
        ret = drv_call( DRV_IRQ_WAIT, &r );
        if (ret < 0) break;
        if (ret > 0 || intr->stop) continue;
        intr->fired = r.off;
        EnterCriticalSection( &intr->cs );
        intr->routine( intr, intr->context );
        LeaveCriticalSection( &intr->cs );
    }
    return 0;
}

/***********************************************************************
 *           IoConnectInterrupt   (NTOSKRNL.EXE.@)
 */
NTSTATUS WINAPI IoConnectInterrupt( void **object, void *routine, void *context, KSPIN_LOCK *lock, ULONG vector,
                                    KIRQL irql, KIRQL sync_irql, ULONG mode, BOOLEAN share,
                                    KAFFINITY affinity, BOOLEAN save_float )
{
    struct interrupt *intr;
    struct drv_req r = { 0 };
    unsigned int i = vector - 0x100;

    TRACE( "routine %p, context %p, vector %#lx\n", routine, context, vector );
    if (object) *object = NULL;
    EnterCriticalSection( &hw_cs );
    if (vector < 0x100 || i >= nseen) i = ~0u;
    else { r.bus = seen[i].bus; r.dev = seen[i].dev; r.fn = seen[i].fn; }
    LeaveCriticalSection( &hw_cs );
    if (i == ~0u || !object || !routine) return STATUS_INVALID_PARAMETER;
    if (drv_call( DRV_IRQ_ATTACH, &r ))
    {
        WARN( "no interrupt for PCI %02x:%02x.%x\n", r.bus, r.dev, r.fn );
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!(intr = calloc( 1, sizeof(*intr) ))) return STATUS_NO_MEMORY;
    intr->id = r.value; intr->routine = routine; intr->context = context;
    InitializeCriticalSection( &intr->cs );
    if (!(intr->thread = CreateThread( NULL, 0, interrupt_thread, intr, 0, NULL )))
    {
        drv_call( DRV_IRQ_DETACH, &r );
        DeleteCriticalSection( &intr->cs );
        free( intr );
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *object = intr;
    return STATUS_SUCCESS;
}

/***********************************************************************
 *           IoDisconnectInterrupt   (NTOSKRNL.EXE.@)
 */
VOID WINAPI IoDisconnectInterrupt( void *object )
{
    struct interrupt *intr = object;
    struct drv_req r = { 0 };

    if (!intr) return;
    InterlockedExchange( &intr->stop, 1 );
    r.value = intr->id;
    drv_call( DRV_IRQ_DETACH, &r );
    WaitForSingleObject( intr->thread, 5000 );
    CloseHandle( intr->thread );
    DeleteCriticalSection( &intr->cs );
    free( intr );
}

/***********************************************************************
 *           KeSynchronizeExecution   (NTOSKRNL.EXE.@)
 */
BOOLEAN WINAPI KeSynchronizeExecution( void *object, void *routine, void *context )
{
    struct interrupt *intr = object;
    BOOLEAN ret;

    EnterCriticalSection( &intr->cs );
    ret = ((synchronize_routine)routine)( context );
    LeaveCriticalSection( &intr->cs );
    return ret;
}

/* ---- IoConnectInterruptEx ---- */

/* bus, device, function of the PCI device at the bottom of a device stack: asked from its bus
 * driver (capabilities: Address = device << 16 | function; bus information: the bus number) */
extern DEVICE_OBJECT * WINAPI IoGetAttachedDevice( DEVICE_OBJECT *device );

static BOOL pdo_location( DEVICE_OBJECT *pdo, struct drv_req *r )
{
    DEVICE_CAPABILITIES caps;
    IO_STACK_LOCATION *sp;
    IO_STATUS_BLOCK io;
    KEVENT event;
    IRP *irp;

    if (!pdo) return FALSE;
    memset( &caps, 0, sizeof(caps) );
    caps.Size = sizeof(caps); caps.Version = 1; caps.Address = ~0u; caps.UINumber = ~0u;
    KeInitializeEvent( &event, NotificationEvent, FALSE );
    if (!(irp = IoBuildSynchronousFsdRequest( IRP_MJ_PNP, pdo, NULL, 0, NULL, &event, &io ))) return FALSE;
    sp = IoGetNextIrpStackLocation( irp );
    sp->MinorFunction = IRP_MN_QUERY_CAPABILITIES;
    sp->Parameters.DeviceCapabilities.Capabilities = &caps;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    if (IoCallDriver( pdo, irp ) == STATUS_PENDING) KeWaitForSingleObject( &event, Executive, KernelMode, FALSE, NULL );
    if (io.Status || caps.Address == ~0u) return FALSE;
    r->dev = (caps.Address >> 16) & 0x1f; r->fn = caps.Address & 7; r->bus = 0;

    KeInitializeEvent( &event, NotificationEvent, FALSE );
    if ((irp = IoBuildSynchronousFsdRequest( IRP_MJ_PNP, pdo, NULL, 0, NULL, &event, &io )))
    {
        sp = IoGetNextIrpStackLocation( irp );
        sp->MinorFunction = IRP_MN_QUERY_BUS_INFORMATION;
        irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
        if (IoCallDriver( pdo, irp ) == STATUS_PENDING) KeWaitForSingleObject( &event, Executive, KernelMode, FALSE, NULL );
        if (!io.Status && io.Information)
        {
            r->bus = ((struct { GUID type; ULONG legacy; ULONG number; } *)io.Information)->number;   /* PNP_BUS_INFORMATION */
            ExFreePool( (void *)io.Information );
        }
    }
    return TRUE;
}

/* MyOS (0098): bus number and address (device << 16 | function) of a PCI device for
 * IoGetDeviceProperty, asked from the bus driver like pdo_location */
BOOL myos_device_bus_address( DEVICE_OBJECT *device, ULONG *bus, ULONG *address )
{
    struct drv_req r;
    memset( &r, 0, sizeof(r) );
    if (!pdo_location( device, &r )) return FALSE;
    if (bus) *bus = r.bus;
    if (address) *address = (r.dev << 16) | r.fn;
    return TRUE;
}

typedef BOOLEAN (WINAPI *message_routine)( void *interrupt, void *context, ULONG message );

struct interrupt_ex
{
    struct interrupt base;          /* must be first: KeSynchronizeExecution, IoDisconnectInterrupt */
    message_routine  msg_routine;
    void            *msg_context;
    ULONG            nmsg;          /* messages with a vector of their own (MSI-X); 1 = one for the whole device */
    struct                          /* IO_INTERRUPT_MESSAGE_INFO */
    {
        KIRQL  UnifiedIrql;
        ULONG  MessageCount;
        struct
        {
            PHYSICAL_ADDRESS MessageAddress;
            KAFFINITY        TargetProcessorSet;
            void            *InterruptObject;
            ULONG            MessageData;
            ULONG            Vector;
            KIRQL            Irql;
            ULONG            Mode;
            ULONG            Polarity;
        } MessageInfo[8];
    } table;
};

static BOOLEAN WINAPI message_thunk( void *interrupt, void *context )
{
    struct interrupt_ex *ex = context;
    BOOLEAN ours = FALSE;
    ULONG i, fired = ex->base.fired;

    if (ex->nmsg <= 1) return ex->msg_routine( interrupt, ex->msg_context, 0 );
    /* several messages: the kernel says which arrived (nothing = they were reported the round before) */
    for (i = 0; i < ex->nmsg; i++)
        if ((fired & (1u << i)) && ex->msg_routine( interrupt, ex->msg_context, i )) ours = TRUE;
    return ours;
}

/* want: how many messages of the device the caller can tell apart (MSI-X; the kernel grants up to that) */
static NTSTATUS connect_device_interrupt_n( DEVICE_OBJECT *pdo, struct interrupt_ex **ret, void *routine, void *context, ULONG want )
{
    struct interrupt_ex *ex;
    struct drv_req r = { 0 };

    if (!pdo_location( IoGetAttachedDevice( pdo ), &r )) return STATUS_INVALID_DEVICE_REQUEST;
    r.len = want;
    if (drv_call( DRV_IRQ_ATTACH, &r )) return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!(ex = calloc( 1, sizeof(*ex) ))) { drv_call( DRV_IRQ_DETACH, &r ); return STATUS_NO_MEMORY; }
    ex->nmsg = (r.len >= 1 && r.len <= 8 && want > 1) ? r.len : 1;
    ex->base.id = r.value; ex->base.routine = routine; ex->base.context = context;
    InitializeCriticalSection( &ex->base.cs );
    *ret = ex;
    return STATUS_SUCCESS;
}

static NTSTATUS connect_device_interrupt( DEVICE_OBJECT *pdo, struct interrupt_ex **ret, void *routine, void *context )
{
    return connect_device_interrupt_n( pdo, ret, routine, context, 1 );
}

static NTSTATUS start_interrupt( struct interrupt_ex *ex )
{
    struct drv_req r = { 0 };

    if ((ex->base.thread = CreateThread( NULL, 0, interrupt_thread, &ex->base, 0, NULL ))) return STATUS_SUCCESS;
    r.value = ex->base.id;
    drv_call( DRV_IRQ_DETACH, &r );
    DeleteCriticalSection( &ex->base.cs );
    free( ex );
    return STATUS_INSUFFICIENT_RESOURCES;
}

/* IO_CONNECT_INTERRUPT_PARAMETERS, the three forms drivers use */
struct connect_params
{
    ULONG Version;
    union
    {
        struct
        {
            DEVICE_OBJECT *PhysicalDeviceObject; void **InterruptObject; void *ServiceRoutine; void *ServiceContext;
            KSPIN_LOCK *SpinLock; KIRQL SynchronizeIrql; BOOLEAN FloatingSave; BOOLEAN ShareVector; ULONG Vector;
            KIRQL Irql; ULONG InterruptMode; KAFFINITY ProcessorEnableMask; USHORT Group;
        } FullySpecified;
        struct
        {
            DEVICE_OBJECT *PhysicalDeviceObject; void **InterruptObject; void *ServiceRoutine; void *ServiceContext;
            KSPIN_LOCK *SpinLock; KIRQL SynchronizeIrql; BOOLEAN FloatingSave;
        } LineBased;
        struct
        {
            DEVICE_OBJECT *PhysicalDeviceObject; void **ConnectionContext; void *MessageServiceRoutine; void *ServiceContext;
            KSPIN_LOCK *SpinLock; KIRQL SynchronizeIrql; BOOLEAN FloatingSave; void *FallBackServiceRoutine;
        } MessageBased;
    };
};

/***********************************************************************
 *           IoConnectInterruptEx   (NTOSKRNL.EXE.@)
 */
NTSTATUS WINAPI IoConnectInterruptEx( struct connect_params *params )
{
    struct interrupt_ex *ex;
    NTSTATUS status;

    if (!params) return STATUS_INVALID_PARAMETER;
    TRACE( "version %lu\n", params->Version );
    switch (params->Version)
    {
    case 1: /* CONNECT_FULLY_SPECIFIED */
    case 4: /* CONNECT_FULLY_SPECIFIED_GROUP */
        if (params->FullySpecified.Vector >= 0x100)
            return IoConnectInterrupt( params->FullySpecified.InterruptObject, params->FullySpecified.ServiceRoutine,
                                       params->FullySpecified.ServiceContext, params->FullySpecified.SpinLock,
                                       params->FullySpecified.Vector, params->FullySpecified.Irql,
                                       params->FullySpecified.SynchronizeIrql, params->FullySpecified.InterruptMode,
                                       params->FullySpecified.ShareVector, params->FullySpecified.ProcessorEnableMask,
                                       params->FullySpecified.FloatingSave );
        /* fall through: no vector from a translated resource - the device decides */
    case 2: /* CONNECT_LINE_BASED */
        if (!params->LineBased.InterruptObject || !params->LineBased.ServiceRoutine) return STATUS_INVALID_PARAMETER;
        *params->LineBased.InterruptObject = NULL;
        if ((status = connect_device_interrupt( params->LineBased.PhysicalDeviceObject, &ex,
                                                params->LineBased.ServiceRoutine, params->LineBased.ServiceContext )))
            return status;
        if ((status = start_interrupt( ex ))) return status;
        *params->LineBased.InterruptObject = ex;
        return STATUS_SUCCESS;
    case 3: /* CONNECT_MESSAGE_BASED */
    case 5: /* CONNECT_MESSAGE_BASED_PASSIVE */
        if (!params->MessageBased.ConnectionContext) return STATUS_INVALID_PARAMETER;
        *params->MessageBased.ConnectionContext = NULL;
        if (!params->MessageBased.MessageServiceRoutine)
        {
            if (!params->MessageBased.FallBackServiceRoutine) return STATUS_INVALID_PARAMETER;
            if ((status = connect_device_interrupt( params->MessageBased.PhysicalDeviceObject, &ex,
                                                    params->MessageBased.FallBackServiceRoutine, params->MessageBased.ServiceContext )))
                return status;
            if ((status = start_interrupt( ex ))) return status;
            params->Version = 2;                         /* connected the line-based way */
            *params->MessageBased.ConnectionContext = ex;
            return STATUS_SUCCESS;
        }
        if ((status = connect_device_interrupt_n( params->MessageBased.PhysicalDeviceObject, &ex, message_thunk, NULL, 8 )))
            return status;
        ex->base.context = ex;
        ex->msg_routine = params->MessageBased.MessageServiceRoutine;
        ex->msg_context = params->MessageBased.ServiceContext;
        ex->table.UnifiedIrql = 5; ex->table.MessageCount = ex->nmsg;
        {
            ULONG m;
            for (m = 0; m < ex->nmsg; m++)
            {
                ex->table.MessageInfo[m].TargetProcessorSet = 1; ex->table.MessageInfo[m].InterruptObject = ex;
                ex->table.MessageInfo[m].Irql = 5; ex->table.MessageInfo[m].Mode = 1 /* Latched */;
                ex->table.MessageInfo[m].MessageData = m; ex->table.MessageInfo[m].Vector = m;
            }
        }
        if ((status = start_interrupt( ex ))) return status;
        *params->MessageBased.ConnectionContext = &ex->table;
        return STATUS_SUCCESS;
    }
    return STATUS_NOT_SUPPORTED;
}

/***********************************************************************
 *           IoDisconnectInterruptEx   (NTOSKRNL.EXE.@)
 */
VOID WINAPI IoDisconnectInterruptEx( struct { ULONG Version; void *ConnectionContext; } *params )
{
    void *object;

    if (!params || !(object = params->ConnectionContext)) return;
    if (params->Version == 3 || params->Version == 5)        /* the message table lies inside the interrupt object */
        object = CONTAINING_RECORD( object, struct interrupt_ex, table );
    IoDisconnectInterrupt( object );
}

/* ---- DMA adapters ----
 * A driver's DMA goes through a bounce buffer: contiguous memory below 4 GB from the kernel whose
 * physical address the device gets.  The driver's own buffer is ordinary process memory (not pinned,
 * no known physical address); its bytes are copied in before a transfer to the device and out after
 * a transfer from it.  Common buffers are that memory directly. */

struct dma_adapter;
struct sg_element { PHYSICAL_ADDRESS Address; ULONG Length; ULONG_PTR Reserved; };
struct sg_list { ULONG NumberOfElements; ULONG_PTR Reserved; struct sg_element Elements[1]; };
struct bounce { void *va; unsigned __int64 phys; void *user; ULONG length; struct sg_list sg; };

typedef void (WINAPI *list_control)( DEVICE_OBJECT *device, IRP *irp, struct sg_list *sg, void *context );
typedef ULONG (WINAPI *driver_control)( DEVICE_OBJECT *device, IRP *irp, void *map_base, void *context );

struct dma_operations
{
    ULONG Size;
    void   (WINAPI *PutDmaAdapter)( struct dma_adapter * );
    void * (WINAPI *AllocateCommonBuffer)( struct dma_adapter *, ULONG, PHYSICAL_ADDRESS *, BOOLEAN );
    void   (WINAPI *FreeCommonBuffer)( struct dma_adapter *, ULONG, PHYSICAL_ADDRESS, void *, BOOLEAN );
    NTSTATUS (WINAPI *AllocateAdapterChannel)( struct dma_adapter *, DEVICE_OBJECT *, ULONG, driver_control, void * );
    BOOLEAN (WINAPI *FlushAdapterBuffers)( struct dma_adapter *, MDL *, void *, void *, ULONG, BOOLEAN );
    void   (WINAPI *FreeAdapterChannel)( struct dma_adapter * );
    void   (WINAPI *FreeMapRegisters)( struct dma_adapter *, void *, ULONG );
    PHYSICAL_ADDRESS (WINAPI *MapTransfer)( struct dma_adapter *, MDL *, void *, void *, ULONG *, BOOLEAN );
    ULONG  (WINAPI *GetDmaAlignment)( struct dma_adapter * );
    ULONG  (WINAPI *ReadDmaCounter)( struct dma_adapter * );
    NTSTATUS (WINAPI *GetScatterGatherList)( struct dma_adapter *, DEVICE_OBJECT *, MDL *, void *, ULONG, list_control, void *, BOOLEAN );
    void   (WINAPI *PutScatterGatherList)( struct dma_adapter *, struct sg_list *, BOOLEAN );
    NTSTATUS (WINAPI *CalculateScatterGatherList)( struct dma_adapter *, MDL *, void *, ULONG, ULONG *, ULONG * );
    NTSTATUS (WINAPI *BuildScatterGatherList)( struct dma_adapter *, DEVICE_OBJECT *, MDL *, void *, ULONG, list_control, void *, BOOLEAN, void *, ULONG );
    NTSTATUS (WINAPI *BuildMdlFromScatterGatherList)( struct dma_adapter *, struct sg_list *, MDL *, MDL ** );
};
struct dma_adapter { USHORT Version; USHORT Size; struct dma_operations *DmaOperations; };

static struct bounce *bounce_alloc( void *user, ULONG length, BOOLEAN to_device )
{
    struct bounce *b;

    if (!length || !(b = calloc( 1, sizeof(*b) ))) return NULL;
    if (!(b->va = alloc_contiguous( length ))) { free( b ); return NULL; }
    b->phys = MmGetPhysicalAddress( b->va ).QuadPart;
    b->user = user; b->length = length;
    if (to_device && user) memcpy( b->va, user, length );
    b->sg.NumberOfElements = 1;
    b->sg.Elements[0].Address.QuadPart = b->phys;
    b->sg.Elements[0].Length = length;
    return b;
}

static void bounce_free( struct bounce *b, BOOLEAN to_device )
{
    if (!to_device && b->user) memcpy( b->user, b->va, b->length );      /* what the device wrote */
    MmFreeContiguousMemory( b->va );
    free( b );
}

static void WINAPI dma_put_adapter( struct dma_adapter *adapter ) { free( adapter ); }

static void * WINAPI dma_alloc_common( struct dma_adapter *adapter, ULONG length, PHYSICAL_ADDRESS *logical, BOOLEAN cache )
{
    void *va = alloc_contiguous( length );

    if (va && logical) *logical = MmGetPhysicalAddress( va );
    return va;
}

static void WINAPI dma_free_common( struct dma_adapter *adapter, ULONG length, PHYSICAL_ADDRESS logical, void *va, BOOLEAN cache )
{
    MmFreeContiguousMemory( va );
}

static NTSTATUS WINAPI dma_get_sg( struct dma_adapter *adapter, DEVICE_OBJECT *device, MDL *mdl, void *va, ULONG length,
                                   list_control routine, void *context, BOOLEAN to_device )
{
    struct bounce *b;

    if (!routine) return STATUS_INVALID_PARAMETER;
    if (!(b = bounce_alloc( va, length, to_device ))) return STATUS_INSUFFICIENT_RESOURCES;
    routine( device, device ? device->CurrentIrp : NULL, &b->sg, context );
    return STATUS_SUCCESS;
}

static void WINAPI dma_put_sg( struct dma_adapter *adapter, struct sg_list *sg, BOOLEAN to_device )
{
    if (sg) bounce_free( CONTAINING_RECORD( sg, struct bounce, sg ), to_device );
}

static NTSTATUS WINAPI dma_calc_sg( struct dma_adapter *adapter, MDL *mdl, void *va, ULONG length, ULONG *size, ULONG *regs )
{
    if (size) *size = sizeof(struct sg_list);
    if (regs) *regs = (length + 0xfff) >> 12;
    return STATUS_SUCCESS;
}

static NTSTATUS WINAPI dma_build_sg( struct dma_adapter *adapter, DEVICE_OBJECT *device, MDL *mdl, void *va, ULONG length,
                                     list_control routine, void *context, BOOLEAN to_device, void *buffer, ULONG buffer_len )
{
    return dma_get_sg( adapter, device, mdl, va, length, routine, context, to_device );    /* the list lives with its bounce buffer */
}

static NTSTATUS WINAPI dma_alloc_channel( struct dma_adapter *adapter, DEVICE_OBJECT *device, ULONG regs, driver_control routine, void *context )
{
    struct bounce *b;

    if (!routine) return STATUS_INVALID_PARAMETER;
    if (!(b = calloc( 1, sizeof(*b) ))) return STATUS_INSUFFICIENT_RESOURCES;
    if (routine( device, device ? device->CurrentIrp : NULL, b, context ) != 1 /* DeallocateObjectKeepRegisters */ && !b->va) free( b );
    return STATUS_SUCCESS;
}

static PHYSICAL_ADDRESS WINAPI dma_map_transfer( struct dma_adapter *adapter, MDL *mdl, void *map_base, void *va, ULONG *length, BOOLEAN to_device )
{
    struct bounce *b = map_base;
    PHYSICAL_ADDRESS ret;

    ret.QuadPart = 0;
    if (!b || !length || !*length) return ret;
    if (b->va) MmFreeContiguousMemory( b->va );
    if (!(b->va = alloc_contiguous( *length ))) return ret;
    b->phys = MmGetPhysicalAddress( b->va ).QuadPart;
    b->user = va; b->length = *length;
    if (to_device && va) memcpy( b->va, va, *length );
    ret.QuadPart = b->phys;
    return ret;
}

static BOOLEAN WINAPI dma_flush( struct dma_adapter *adapter, MDL *mdl, void *map_base, void *va, ULONG length, BOOLEAN to_device )
{
    struct bounce *b = map_base;

    if (b && b->va && !to_device && b->user) memcpy( b->user, b->va, min( length, b->length ) );
    return TRUE;
}

static void WINAPI dma_free_regs( struct dma_adapter *adapter, void *map_base, ULONG regs )
{
    struct bounce *b = map_base;

    if (!b) return;
    if (b->va) MmFreeContiguousMemory( b->va );
    free( b );
}

static void WINAPI dma_free_channel( struct dma_adapter *adapter ) { }
static ULONG WINAPI dma_alignment( struct dma_adapter *adapter ) { return 1; }
static ULONG WINAPI dma_counter( struct dma_adapter *adapter ) { return 0; }
static NTSTATUS WINAPI dma_mdl_from_sg( struct dma_adapter *adapter, struct sg_list *sg, MDL *original, MDL **target )
{
    return STATUS_NOT_SUPPORTED;
}

static struct dma_operations dma_ops =
{
    sizeof(struct dma_operations), dma_put_adapter, dma_alloc_common, dma_free_common, dma_alloc_channel, dma_flush,
    dma_free_channel, dma_free_regs, dma_map_transfer, dma_alignment, dma_counter, dma_get_sg, dma_put_sg,
    dma_calc_sg, dma_build_sg, dma_mdl_from_sg
};

/***********************************************************************
 *           IoGetDmaAdapter   (NTOSKRNL.EXE.@)
 */
void * WINAPI IoGetDmaAdapter( DEVICE_OBJECT *pdo, void *description, ULONG *map_registers )
{
    struct dma_adapter *adapter;

    if (!(adapter = calloc( 1, sizeof(*adapter) ))) return NULL;
    adapter->Version = 1; adapter->Size = sizeof(*adapter); adapter->DmaOperations = &dma_ops;
    if (map_registers) *map_registers = 1024;            /* 4 MB per transfer: the kernel's DMA block limit */
    TRACE( "adapter %p for %p\n", adapter, pdo );
    return adapter;
}

/***********************************************************************
 *           MmMapIoSpaceEx   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmMapIoSpaceEx( PHYSICAL_ADDRESS addr, SIZE_T size, ULONG protect )
{
    DWORD cache = (protect & 0x400 /* PAGE_WRITECOMBINE */) ? 2 /* MmWriteCombined */ : 0 /* MmNonCached */;
    return MmMapIoSpace( addr, size, cache );
}

/* Bug check callbacks: a driver wants to be told when the system stops with a bug check.  A driver
 * host is a process; nothing here ever calls them.  The records are marked as inserted. */
struct bugcheck_record { LIST_ENTRY entry; void *routine; void *buffer; ULONG length; UCHAR *component; ULONG_PTR checksum; UCHAR state; };
struct bugcheck_reason_record { LIST_ENTRY entry; void *routine; UCHAR *component; ULONG_PTR checksum; ULONG reason; UCHAR state; };

/***********************************************************************
 *           KeRegisterBugCheckCallback   (NTOSKRNL.EXE.@)
 */
BOOLEAN WINAPI KeRegisterBugCheckCallback( struct bugcheck_record *record, void *routine, void *buffer, ULONG length, UCHAR *component )
{
    TRACE( "%p %p\n", record, routine );
    if (!record || record->state == 1) return FALSE;
    record->routine = routine; record->buffer = buffer; record->length = length; record->component = component;
    record->state = 1;      /* BufferInserted */
    return TRUE;
}

/***********************************************************************
 *           KeDeregisterBugCheckCallback   (NTOSKRNL.EXE.@)
 */
BOOLEAN WINAPI KeDeregisterBugCheckCallback( struct bugcheck_record *record )
{
    if (!record || record->state != 1) return FALSE;
    record->state = 0;
    return TRUE;
}

/***********************************************************************
 *           KeRegisterBugCheckReasonCallback   (NTOSKRNL.EXE.@)
 */
BOOLEAN WINAPI KeRegisterBugCheckReasonCallback( struct bugcheck_reason_record *record, void *routine, ULONG reason, UCHAR *component )
{
    TRACE( "%p %p reason %lu\n", record, routine, reason );
    if (!record || record->state == 1) return FALSE;
    record->routine = routine; record->reason = reason; record->component = component;
    record->state = 1;
    return TRUE;
}

/***********************************************************************
 *           KeDeregisterBugCheckReasonCallback   (NTOSKRNL.EXE.@)
 */
BOOLEAN WINAPI KeDeregisterBugCheckReasonCallback( struct bugcheck_reason_record *record )
{
    if (!record || record->state != 1) return FALSE;
    record->state = 0;
    return TRUE;
}

#ifdef __x86_64__
/***********************************************************************
 *           KeGetCurrentIrql   (NTOSKRNL.EXE.@)
 *
 * The driver host runs every driver thread at PASSIVE_LEVEL.
 */
/* MyOS (0079): the IRQL a driver thread is at, by thread id (a few dozen threads; slots are claimed
 * once and kept - a reused thread id finds its slot at PASSIVE_LEVEL again because every raise is undone) */
static struct { volatile LONG_PTR tid; KIRQL irql; } irql_tab[512];
static KIRQL irql_spare;

KIRQL *myos_irql_slot(void)
{
    LONG_PTR tid = (LONG_PTR)NtCurrentTeb()->ClientId.UniqueThread;
    unsigned int h = (unsigned int)(tid >> 2), i;

    for (i = 0; i < ARRAY_SIZE(irql_tab); i++)
    {
        unsigned int k = (h + i) % ARRAY_SIZE(irql_tab);
        LONG_PTR cur = irql_tab[k].tid;
        if (cur == tid) return &irql_tab[k].irql;
        if (!cur && !InterlockedCompareExchangePointer( (void **)&irql_tab[k].tid, (void *)tid, NULL ))
        {
            irql_tab[k].irql = 0;
            return &irql_tab[k].irql;
        }
    }
    return &irql_spare;
}

KIRQL WINAPI myos_KeGetCurrentIrql(void)
{
    return *myos_irql_slot();
}

/* MyOS (0117): one raised thread per processor number.  A thread going from below DISPATCH_LEVEL to
 * DISPATCH_LEVEL or above first becomes the owner of its (0115) processor number, waiting while another thread
 * with that number is raised; going back below DISPATCH_LEVEL gives it up.  Every IRQL change of the host goes
 * through myos_irql_set (KfRaiseIrql, KeLowerIrql, spin locks, MyosHwRaiseIrql / MyosHwLowerIrql). */
extern ULONG myos_thread_processor_id(void);
static volatile LONG_PTR cpu_owner[64];

static void cpu_claim(void)
{
    LONG_PTR tid = (LONG_PTR)NtCurrentTeb()->ClientId.UniqueThread, cur;
    ULONG n = myos_thread_processor_id() % ARRAY_SIZE(cpu_owner);
    LARGE_INTEGER t0, t, f;
    ULONG spins = 0;

    t0.QuadPart = 0;
    for (;;)
    {
        cur = cpu_owner[n];
        if (cur == tid) return;
        if (!cur && !InterlockedCompareExchangePointer( (void **)&cpu_owner[n], (void *)tid, NULL )) return;
        if (++spins < 200) { YieldProcessor(); continue; }
        NtYieldExecution();
        NtQueryPerformanceCounter( &t, &f );
        if (!t0.QuadPart) t0 = t;
        else if (f.QuadPart && t.QuadPart - t0.QuadPart > 5 * f.QuadPart)
        {   /* the owner has been raised for 5 s - it died raised, or it is not coming back: take over */
            ERR( "processor %lu: thread %04lx raised for 5 s - thread %04lx goes on\n", n, (ULONG)cur, (ULONG)tid );
            if (InterlockedCompareExchangePointer( (void **)&cpu_owner[n], (void *)tid, (void *)cur ) == (void *)cur) return;
            t0.QuadPart = 0;
        }
    }
}

static void cpu_release(void)
{
    LONG_PTR tid = (LONG_PTR)NtCurrentTeb()->ClientId.UniqueThread;
    ULONG n = myos_thread_processor_id() % ARRAY_SIZE(cpu_owner);
    InterlockedCompareExchangePointer( (void **)&cpu_owner[n], NULL, (void *)tid );
}

KIRQL myos_irql_set( KIRQL irql )
{
    KIRQL *s = myos_irql_slot(), old = *s;
    if (old < 2 && irql >= 2) cpu_claim();
    *s = irql;
    if (old >= 2 && irql < 2) cpu_release();
    return old;
}

KIRQL WINAPI MyosHwRaiseIrql( KIRQL irql )
{
    KIRQL old = *myos_irql_slot();
    if (irql > old) myos_irql_set( irql );
    return old;
}

void WINAPI MyosHwLowerIrql( KIRQL irql )
{
    myos_irql_set( irql );
}
#endif

/* single bits of a bitmap (stubs in Wine's ntoskrnl; drivers keep port and queue numbers in bitmaps) */
struct myos_bitmap { ULONG size; ULONG *buffer; };

/***********************************************************************
 *           RtlTestBit   (NTOSKRNL.EXE.@)
 */
BOOLEAN WINAPI myos_RtlTestBit( struct myos_bitmap *map, ULONG bit )
{
    return map && bit < map->size && (map->buffer[bit / 32] >> (bit % 32)) & 1;
}

/***********************************************************************
 *           RtlSetBit   (NTOSKRNL.EXE.@)
 */
void WINAPI myos_RtlSetBit( struct myos_bitmap *map, ULONG bit )
{
    if (map && bit < map->size) map->buffer[bit / 32] |= 1u << (bit % 32);
}

/***********************************************************************
 *           RtlClearBit   (NTOSKRNL.EXE.@)
 */
void WINAPI myos_RtlClearBit( struct myos_bitmap *map, ULONG bit )
{
    if (map && bit < map->size) map->buffer[bit / 32] &= ~(1u << (bit % 32));
}

/* ---- MyOS (0078): ETW, high-resolution Ex timers and a few more - for the Windows Intel graphics
 * driver (igdkmdn64.sys) in the WDDM host. ---- */

/* the highest user-mode address + 1 page, as on 64-bit Windows (drivers compare user pointers with it) */
ULONG_PTR myos_MmUserProbeAddress = 0x7fffffff0000;

/* Event Tracing for Windows: nobody listens here.  A registration succeeds with a handle that is
 * never enabled, so drivers skip their tracing. */
NTSTATUS WINAPI myos_EtwRegister( const GUID *provider, void *callback, void *context, ULONGLONG *handle )
{
    static LONG next;
    if (handle) *handle = 0x4d79000000000000ull | (ULONG)InterlockedIncrement( &next );
    return STATUS_SUCCESS;
}
BOOLEAN WINAPI myos_EtwProviderEnabled( ULONGLONG handle, UCHAR level, ULONGLONG keyword ) { return FALSE; }
NTSTATUS WINAPI myos_EtwWrite( ULONGLONG handle, const void *desc, const GUID *activity, ULONG count, void *data )
{
    return STATUS_SUCCESS;
}
NTSTATUS WINAPI myos_EtwWriteTransfer( ULONGLONG handle, const void *desc, const GUID *activity, const GUID *related,
                                       ULONG count, void *data )
{
    return STATUS_SUCCESS;
}

/* Ex timers (Windows 8.1): a KTIMER with a DPC that calls the driver's callback.  Due time and period
 * are in 100 ns units (negative due time = relative), KeSetTimerEx takes the period in ms. */
struct myos_ex_timer
{
    KTIMER timer;
    KDPC dpc;
    void (WINAPI *callback)( struct myos_ex_timer *, void * );
    void *context;
};

static void WINAPI ex_timer_dpc( KDPC *dpc, void *ctx, void *a1, void *a2 )
{
    struct myos_ex_timer *t = ctx;
    if (t->callback) t->callback( t, t->context );
}

struct myos_ex_timer * WINAPI myos_ExAllocateTimer( void *callback, void *context, ULONG attributes )
{
    struct myos_ex_timer *t = ExAllocatePool( NonPagedPool, sizeof(*t) );
    if (!t) return NULL;
    memset( t, 0, sizeof(*t) );
    t->callback = callback;
    t->context = context;
    KeInitializeTimerEx( &t->timer, NotificationTimer );
    KeInitializeDpc( &t->dpc, ex_timer_dpc, t );
    return t;
}

BOOLEAN WINAPI myos_ExSetTimer( struct myos_ex_timer *t, LONGLONG due, LONGLONG period, void *params )
{
    LARGE_INTEGER d;
    LONG ms = period > 0 ? (LONG)(period / 10000) : 0;
    if (!t) return FALSE;
    if (period > 0 && !ms) ms = 1;
    d.QuadPart = due;
    return KeSetTimerEx( &t->timer, d, ms, &t->dpc );
}

BOOLEAN WINAPI myos_ExCancelTimer( struct myos_ex_timer *t, void *params )
{
    return t ? KeCancelTimer( &t->timer ) : FALSE;
}

BOOLEAN WINAPI myos_ExDeleteTimer( struct myos_ex_timer *t, BOOLEAN cancel, BOOLEAN wait, void *params )
{
    BOOLEAN was = FALSE;
    if (!t) return FALSE;
    was = KeCancelTimer( &t->timer );      /* MyOS (0375): always, its memory goes */
    ExFreePool( t );
    return was;
}

/* the file the driver was loaded from (the caller frees the buffer with ExFreePool) */
NTSTATUS WINAPI myos_IoQueryFullDriverPath( DRIVER_OBJECT *driver, UNICODE_STRING *path )
{
    LDR_DATA_TABLE_ENTRY *ldr;
    void *base = NULL;
    if (!driver || !path) return STATUS_INVALID_PARAMETER;
    if (!RtlPcToFileHeader( (void *)driver->DriverInit, &base ) || !base ||
        LdrFindEntryForAddress( base, &ldr )) return STATUS_NOT_FOUND;
    path->Length = ldr->FullDllName.Length;
    path->MaximumLength = ldr->FullDllName.Length + sizeof(WCHAR);
    if (!(path->Buffer = ExAllocatePool( PagedPool, path->MaximumLength ))) return STATUS_NO_MEMORY;
    memcpy( path->Buffer, ldr->FullDllName.Buffer, path->Length );
    path->Buffer[path->Length / sizeof(WCHAR)] = 0;
    return STATUS_SUCCESS;
}

/* a threaded DPC runs at passive level on Windows - here every DPC runs on a thread anyway */
void WINAPI myos_KeInitializeThreadedDpc( KDPC *dpc, void *routine, void *context )
{
    KeInitializeDpc( dpc, routine, context );
}

/* WBINVD: not possible (and not needed) in the user-mode driver host */
BOOLEAN WINAPI myos_KeInvalidateAllCaches( void ) { return TRUE; }

BOOLEAN WINAPI myos_KeSetCoalescableTimer( KTIMER *timer, LARGE_INTEGER due, ULONG period, ULONG tolerable, KDPC *dpc )
{
    return KeSetTimerEx( timer, due, (LONG)period, dpc );
}

/* power settings (lid, display timeout ...): accepted, never reported */
/* MyOS (0083): SeExports - the privilege LUIDs and well-known SIDs drivers read through the data export */
#define MYOS_SID(name, auth, n, ...) \
    static struct { BYTE Revision, SubAuthorityCount; SID_IDENTIFIER_AUTHORITY IdentifierAuthority; DWORD SubAuthority[n]; } \
    name = { 1, n, { { 0, 0, 0, 0, 0, auth } }, { __VA_ARGS__ } }
MYOS_SID( se_null_sid, 0, 1, 0 );
MYOS_SID( se_world_sid, 1, 1, 0 );
MYOS_SID( se_local_sid, 2, 1, 0 );
MYOS_SID( se_creator_owner_sid, 3, 1, 0 );
MYOS_SID( se_creator_group_sid, 3, 1, 1 );
static struct { BYTE Revision, SubAuthorityCount; SID_IDENTIFIER_AUTHORITY IdentifierAuthority; } se_nt_authority_sid = { 1, 0, { { 0, 0, 0, 0, 0, 5 } } };
MYOS_SID( se_dialup_sid, 5, 1, 1 );
MYOS_SID( se_network_sid, 5, 1, 2 );
MYOS_SID( se_batch_sid, 5, 1, 3 );
MYOS_SID( se_interactive_sid, 5, 1, 4 );
MYOS_SID( se_local_system_sid, 5, 1, 18 );
MYOS_SID( se_admins_sid, 5, 2, 32, 544 );
MYOS_SID( se_users_sid, 5, 2, 32, 545 );
MYOS_SID( se_guests_sid, 5, 2, 32, 546 );
MYOS_SID( se_power_users_sid, 5, 2, 32, 547 );
MYOS_SID( se_account_ops_sid, 5, 2, 32, 548 );
MYOS_SID( se_system_ops_sid, 5, 2, 32, 549 );
MYOS_SID( se_print_ops_sid, 5, 2, 32, 550 );
MYOS_SID( se_backup_ops_sid, 5, 2, 32, 551 );
MYOS_SID( se_authenticated_users_sid, 5, 1, 11 );
MYOS_SID( se_restricted_sid, 5, 1, 12 );
MYOS_SID( se_anonymous_sid, 5, 1, 7 );
MYOS_SID( se_local_service_sid, 5, 1, 19 );
MYOS_SID( se_network_service_sid, 5, 1, 20 );
MYOS_SID( se_iuser_sid, 5, 1, 17 );
MYOS_SID( se_untrusted_sid, 16, 1, 0 );
MYOS_SID( se_low_sid, 16, 1, 4096 );
MYOS_SID( se_medium_sid, 16, 1, 8192 );
MYOS_SID( se_high_sid, 16, 1, 12288 );
MYOS_SID( se_system_mandatory_sid, 16, 1, 16384 );
MYOS_SID( se_owner_rights_sid, 3, 1, 4 );
MYOS_SID( se_all_app_packages_sid, 15, 2, 2, 1 );
MYOS_SID( se_user_mode_drivers_sid, 5, 6, 84, 0, 0, 0, 0, 0 );
MYOS_SID( se_proc_trust_win_tcb_sid, 19, 2, 1024, 8192 );
MYOS_SID( se_trusted_installer_sid, 5, 6, 80, 956008885, 3418522649, 1831038044, 1853292631, 2271478464 );
#define L(v) { (v), 0 }
static struct
{
    LUID priv[23];                /* SeCreateTokenPrivilege .. SeRemoteShutdownPrivilege */
    void *sid1[22];               /* SeNullSid .. SeAnonymousLogonSid */
    LUID priv2[3];                /* SeUndockPrivilege, SeSyncAgentPrivilege, SeEnableDelegationPrivilege */
    void *sid2[2];                /* SeLocalServiceSid, SeNetworkServiceSid */
    LUID priv3[8];                /* SeManageVolumePrivilege .. SeCreateSymbolicLinkPrivilege */
    void *sid3[11];               /* SeIUserSid .. SeOwnerRightsSid, SeAllAppPackagesSid, SeUserModeDriversSid,
                                     SeProcTrustWinTcbSid, SeTrustedInstallerSid */
    LUID priv4[1];                /* SeDelegateSessionUserImpersonatePrivilege */
} se_exports =
{
    { L(2), L(3), L(4), L(5), L(6), L(7), L(8), L(9), L(10), L(15), L(14), L(11), L(12), L(13), L(16), L(17), L(18),
      L(19), L(20), L(21), L(22), L(23), L(24) },
    { &se_null_sid, &se_world_sid, &se_local_sid, &se_creator_owner_sid, &se_creator_group_sid, &se_nt_authority_sid,
      &se_dialup_sid, &se_network_sid, &se_batch_sid, &se_interactive_sid, &se_local_system_sid, &se_admins_sid,
      &se_users_sid, &se_guests_sid, &se_power_users_sid, &se_account_ops_sid, &se_system_ops_sid, &se_print_ops_sid,
      &se_backup_ops_sid, &se_authenticated_users_sid, &se_restricted_sid, &se_anonymous_sid },
    { L(25), L(26), L(27) },
    { &se_local_service_sid, &se_network_service_sid },
    { L(28), L(29), L(30), L(31), L(32), L(33), L(34), L(35) },
    { &se_iuser_sid, &se_untrusted_sid, &se_low_sid, &se_medium_sid, &se_high_sid, &se_system_mandatory_sid,
      &se_owner_rights_sid, &se_all_app_packages_sid, &se_user_mode_drivers_sid, &se_proc_trust_win_tcb_sid,
      &se_trusted_installer_sid },
    { L(36) },
};
#undef L
void *SeExports = &se_exports;

/* MyOS (0082): the callback gets the setting's current value once at registration, as on Windows */
static const struct { GUID guid; ULONG value; const char *name; } power_settings[] = {
    { {0xba3e0f4d, 0xb817, 0x4094, {0xa2, 0xd1, 0xd5, 0x63, 0x79, 0xe6, 0xa0, 0xf3}}, 1, "lid switch (open)" },
    { {0x02731015, 0x4510, 0x4526, {0x99, 0xe6, 0xe5, 0xa1, 0x7e, 0xbd, 0x1a, 0xea}}, 1, "monitor power (on)" },
    { {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}}, 1, "console display state (on)" },
    { {0x2b84c20e, 0xad23, 0x4ddf, {0x93, 0xdb, 0x05, 0xff, 0xbd, 0x7e, 0xfc, 0xa5}}, 1, "session display status (on)" },
    { {0x5d3e9a59, 0xe9d5, 0x4b00, {0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48}}, 0, "power source (AC)" },
    /* MyOS (0147): unanswered, a driver takes 0 for these = "battery saver" */
    { {0x7ec1751b, 0x60ed, 0x4588, {0xaf, 0xb5, 0x98, 0x19, 0xd3, 0xd7, 0x7d, 0x90}}, 2, "AMD Power Slider (better performance)" },
    { {0x191f65b5, 0xd45c, 0x4a4f, {0x8a, 0xae, 0x1a, 0xb8, 0xbf, 0xd9, 0x80, 0xe6}}, 1, "ATI Powerplay (maximize performance)" },
    { {0xa1662ab2, 0x9d34, 0x4e53, {0xba, 0x8b, 0x26, 0x39, 0xb9, 0xe2, 0x08, 0x57}}, 3, "switchable graphics (maximize performance)" },
    { {0xe00958c0, 0xc213, 0x4ace, {0xac, 0x77, 0xfe, 0xcc, 0xed, 0x2e, 0xee, 0xa5}}, 0, "battery saver (off)" },
    { {0xa7ad8041, 0xb45a, 0x4cae, {0x87, 0xa3, 0xee, 0xcb, 0xb4, 0x68, 0xa9, 0xe1}}, 100, "battery percentage" },
    { {0x5ca83367, 0x6e45, 0x459f, {0xa2, 0x7b, 0x47, 0x6b, 0x1d, 0x01, 0xc9, 0x36}}, 0, "lid close action (nothing)" },
    { {0x99ff10e7, 0x23b1, 0x4c07, {0xa9, 0xd1, 0x5c, 0x32, 0x06, 0xd7, 0x41, 0xb4}}, 1, "lid open action (display on)" },
};
/* the power plan: its value is a GUID, the "balanced" plan's */
static const GUID power_plan_settings[] = {
    {0x245d8541, 0x3943, 0x4422, {0xb0, 0x25, 0x13, 0xa7, 0x84, 0xf6, 0x79, 0xb7}},
    {0x31f9f286, 0x5084, 0x42fe, {0xb7, 0x20, 0x2b, 0x02, 0x64, 0x99, 0x37, 0x63}},
};
static const GUID power_plan_balanced = {0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};

NTSTATUS WINAPI myos_PoRegisterPowerSettingCallback( DEVICE_OBJECT *dev, const GUID *setting, void *callback,
                                                     void *context, void **handle )
{
    static LONG next;
    unsigned int i;
    if (handle) *handle = (void *)(ULONG_PTR)(0x4d790000 | InterlockedIncrement( &next ));
    if (!setting) return STATUS_SUCCESS;
    for (i = 0; i < ARRAY_SIZE(power_plan_settings); i++)
    {
        if (!IsEqualGUID( setting, &power_plan_settings[i] )) continue;
        ERR( "power setting power plan: callback gets the balanced one\n" );
        if (callback)
        {
            GUID plan = power_plan_balanced;
            ((NTSTATUS (WINAPI *)(const GUID *, void *, ULONG, void *))callback)( setting, &plan, sizeof(plan), context );
        }
        return STATUS_SUCCESS;
    }
    for (i = 0; i < ARRAY_SIZE(power_settings); i++)
        if (IsEqualGUID( setting, &power_settings[i].guid )) break;
    if (i == ARRAY_SIZE(power_settings))
    {
        ERR( "power setting %s: no value given to the callback\n", debugstr_guid( setting ) );
        return STATUS_SUCCESS;
    }
    ERR( "power setting %s: callback gets %u\n", power_settings[i].name, (unsigned int)power_settings[i].value );
    if (callback)
    {
        ULONG value = power_settings[i].value;
        if (power_settings[i].guid.Data1 == 0x7ec1751b)
        {
            HKEY key;
            DWORD slider, size = sizeof(slider), type;
            if (!RegOpenKeyExW( HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Services\\DXGKrnl\\Parameters", 0, KEY_READ, &key ))
            {
                if (!RegQueryValueExW( key, L"PowerSlider", NULL, &type, (BYTE *)&slider, &size ) && type == REG_DWORD && slider <= 3)
                    ERR( "AMD Power Slider: %u by the registry\n", (unsigned int)(value = slider) );
                RegCloseKey( key );
            }
        }
        ((NTSTATUS (WINAPI *)(const GUID *, void *, ULONG, void *))callback)( setting, &value, sizeof(value), context );
    }
    return STATUS_SUCCESS;
}
NTSTATUS WINAPI myos_PoUnregisterPowerSettingCallback( void *handle ) { return STATUS_SUCCESS; }

/* ---- MyOS (0078, part 2): DPCs that run, kernel queues, physical memory ranges, partial MDLs ---- */

/* KeInsertQueueDpc: the DPC runs on one worker thread of the driver host (Wine's was a stub that never
 * ran it - an interrupt's deferred work was lost).  DpcListEntry links the queue. */
static KSPIN_LOCK dpc_lock;
static SINGLE_LIST_ENTRY *dpc_head, *dpc_tail;
static KEVENT dpc_event;
static LONG dpc_started;

static void WINAPI dpc_worker( void *arg )
{
    for (;;)
    {
        KDPC *dpc = NULL;
        KIRQL irql;
        KeWaitForSingleObject( &dpc_event, Executive, KernelMode, FALSE, NULL );
        for (;;)
        {
            KeAcquireSpinLock( &dpc_lock, &irql );
            if (dpc_head)
            {
                dpc = CONTAINING_RECORD( dpc_head, KDPC, DpcListEntry );
                dpc_head = dpc_head->Next;
                if (!dpc_head) dpc_tail = NULL;
                dpc->DpcListEntry.Next = NULL;
                dpc->DpcData = NULL;                     /* no longer queued */
            }
            else dpc = NULL;
            KeReleaseSpinLock( &dpc_lock, irql );
            if (!dpc) break;
            /* MyOS (0375): at DISPATCH_LEVEL, as on Windows: nobody else is raised with this processor number meanwhile (0117) */
#ifdef __x86_64__
            irql = MyosHwRaiseIrql( 2 );
#endif
            dpc->DeferredRoutine( dpc, dpc->DeferredContext, dpc->SystemArgument1, dpc->SystemArgument2 );
#ifdef __x86_64__
            MyosHwLowerIrql( irql );
#endif
        }
    }
}

BOOLEAN WINAPI myos_KeInsertQueueDpc( KDPC *dpc, void *arg1, void *arg2 )
{
    KIRQL irql;
    HANDLE thread;
    if (!InterlockedCompareExchange( &dpc_started, 1, 0 ))
    {
        KeInitializeSpinLock( &dpc_lock );
        KeInitializeEvent( &dpc_event, SynchronizationEvent, FALSE );
        if (!PsCreateSystemThread( &thread, THREAD_ALL_ACCESS, NULL, NULL, NULL, dpc_worker, NULL )) NtClose( thread );
        InterlockedExchange( &dpc_started, 2 );
    }
    while (dpc_started != 2) YieldProcessor();
    KeAcquireSpinLock( &dpc_lock, &irql );
    if (dpc->DpcData) { KeReleaseSpinLock( &dpc_lock, irql ); return FALSE; }   /* already queued */
    dpc->SystemArgument1 = arg1;
    dpc->SystemArgument2 = arg2;
    dpc->DpcData = (void *)1;
    dpc->DpcListEntry.Next = NULL;
    if (dpc_tail) dpc_tail->Next = &dpc->DpcListEntry; else dpc_head = &dpc->DpcListEntry;
    dpc_tail = &dpc->DpcListEntry;
    KeReleaseSpinLock( &dpc_lock, irql );
    KeSetEvent( &dpc_event, IO_NO_INCREMENT, FALSE );
    return TRUE;
}

BOOLEAN WINAPI myos_KeRemoveQueueDpc( KDPC *dpc )
{
    SINGLE_LIST_ENTRY **p, *prev = NULL;
    KIRQL irql;
    BOOLEAN found = FALSE;
    if (dpc_started != 2) return FALSE;
    KeAcquireSpinLock( &dpc_lock, &irql );
    for (p = &dpc_head; *p; prev = *p, p = &(*p)->Next)
        if (*p == &dpc->DpcListEntry)
        {
            *p = dpc->DpcListEntry.Next;
            if (dpc_tail == &dpc->DpcListEntry) dpc_tail = prev;
            dpc->DpcListEntry.Next = NULL;
            dpc->DpcData = NULL;
            found = TRUE;
            break;
        }
    KeReleaseSpinLock( &dpc_lock, irql );
    return found;
}

/* KQUEUE (0x40 bytes on x64: header, entry list at +0x18, current / maximum count, thread list).
 * One lock for all queues; a remover polls once a millisecond. */
struct myos_kqueue { UCHAR header[0x18]; LIST_ENTRY entries; ULONG current, maximum; LIST_ENTRY threads; };
static KSPIN_LOCK kq_lock;
static LONG kq_lock_init;
static void kq_init_lock( void ) { if (!InterlockedCompareExchange( &kq_lock_init, 1, 0 )) KeInitializeSpinLock( &kq_lock ); }

void WINAPI myos_KeInitializeQueue( struct myos_kqueue *q, ULONG count )
{
    kq_init_lock();
    memset( q, 0, sizeof(*q) );
    q->header[0] = 4;                                     /* QueueObject */
    InitializeListHead( &q->entries );
    InitializeListHead( &q->threads );
    q->maximum = count;
}

static LONG kq_insert( struct myos_kqueue *q, LIST_ENTRY *e, BOOLEAN head )
{
    KIRQL irql;
    LONG prev;
    KeAcquireSpinLock( &kq_lock, &irql );
    prev = q->current;
    if (head) InsertHeadList( &q->entries, e ); else InsertTailList( &q->entries, e );
    q->current++;
    KeReleaseSpinLock( &kq_lock, irql );
    return prev;
}
LONG WINAPI myos_KeInsertQueue( struct myos_kqueue *q, LIST_ENTRY *e ) { return kq_insert( q, e, FALSE ); }
LONG WINAPI myos_KeInsertHeadQueue( struct myos_kqueue *q, LIST_ENTRY *e ) { return kq_insert( q, e, TRUE ); }

LIST_ENTRY * WINAPI myos_KeRemoveQueue( struct myos_kqueue *q, KPROCESSOR_MODE mode, LARGE_INTEGER *timeout )
{
    LARGE_INTEGER now, end, ms;
    ms.QuadPart = -10000;
    if (timeout)
    {
        KeQuerySystemTime( &now );
        end.QuadPart = timeout->QuadPart < 0 ? now.QuadPart - timeout->QuadPart : timeout->QuadPart;
    }
    for (;;)
    {
        LIST_ENTRY *e = NULL;
        KIRQL irql;
        KeAcquireSpinLock( &kq_lock, &irql );
        if (!IsListEmpty( &q->entries )) { e = RemoveHeadList( &q->entries ); q->current--; }
        KeReleaseSpinLock( &kq_lock, irql );
        if (e) return e;
        if (timeout)
        {
            KeQuerySystemTime( &now );
            if (now.QuadPart >= end.QuadPart) return (LIST_ENTRY *)(ULONG_PTR)STATUS_TIMEOUT;
        }
        KeDelayExecutionThread( KernelMode, FALSE, &ms );
    }
}

LIST_ENTRY * WINAPI myos_KeRundownQueue( struct myos_kqueue *q )
{
    LIST_ENTRY *first = NULL, *last;
    KIRQL irql;
    KeAcquireSpinLock( &kq_lock, &irql );
    if (!IsListEmpty( &q->entries ))
    {
        first = q->entries.Flink; last = q->entries.Blink;
        last->Flink = first; first->Blink = last;          /* the entries stay a ring without the head */
        InitializeListHead( &q->entries );
        q->current = 0;
    }
    KeReleaseSpinLock( &kq_lock, irql );
    return first;
}

BOOLEAN WINAPI myos_KePulseEvent( KEVENT *event, KPRIORITY increment, BOOLEAN wait )
{
    LONG prev = KeSetEvent( event, increment, FALSE );
    KeResetEvent( event );
    return prev != 0;
}

/* physical memory: one range up to the highest page the system reports (the caller frees it) */
typedef struct { PHYSICAL_ADDRESS BaseAddress; LARGE_INTEGER NumberOfBytes; } myos_phys_range;
myos_phys_range * WINAPI myos_MmGetPhysicalMemoryRanges( void )
{
    SYSTEM_BASIC_INFORMATION sbi;
    myos_phys_range *r = ExAllocatePool( NonPagedPool, 2 * sizeof(*r) );
    if (!r) return NULL;
    memset( r, 0, 2 * sizeof(*r) );
    if (!NtQuerySystemInformation( SystemBasicInformation, &sbi, sizeof(sbi), NULL ))
    {
        r[0].BaseAddress.QuadPart = 0x1000;
        r[0].NumberOfBytes.QuadPart = ((LONGLONG)sbi.MmHighestPhysicalPage + 1) * 0x1000 - 0x1000;
    }
    return r;
}

/* a partial MDL: a part of the source's pages (PFN entries are 8 bytes on x64 Windows) */
void WINAPI myos_IoBuildPartialMdl( MDL *src, MDL *dst, void *va, ULONG len )
{
    ULONG_PTR start = (ULONG_PTR)src->StartVa + src->ByteOffset, first, n;
    if (!len) len = (ULONG)(start + src->ByteCount - (ULONG_PTR)va);
    dst->StartVa = (void *)((ULONG_PTR)va & ~(ULONG_PTR)0xfff);
    dst->ByteOffset = (ULONG)((ULONG_PTR)va & 0xfff);
    dst->ByteCount = len;
    dst->MdlFlags = (dst->MdlFlags & ~(MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)) | MDL_PARTIAL |
                    (src->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL));
    dst->MappedSystemVa = (src->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)) ? va : NULL;
    dst->Process = src->Process;
    first = ((ULONG_PTR)dst->StartVa - (ULONG_PTR)src->StartVa) >> 12;
    n = (dst->ByteOffset + len + 0xfff) >> 12;
    memcpy( (ULONG_PTR *)(dst + 1), (ULONG_PTR *)(src + 1) + first, n * sizeof(ULONG_PTR) );
}

NTSTATUS WINAPI myos_IoOpenDeviceInterfaceRegistryKey( UNICODE_STRING *link, ACCESS_MASK access, HANDLE *key )
{
    if (key) *key = NULL;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* tokens: the driver host runs as an administrator */
static ULONG_PTR dummy_token[16];
/* MyOS (0116): the host's primary token as a kernel object (drivers open it with ObOpenObjectByPointer and
 * query it; see wine/patches/README.md) */
extern NTSTATUS kernel_object_from_handle( HANDLE handle, POBJECT_TYPE type, void **ret );
extern void ObReferenceObject( void *obj );
extern POBJECT_TYPE SeTokenObjectType;
static void *myos_token_obj;
void * WINAPI myos_PsReferencePrimaryToken( void *process )
{
    void *obj = myos_token_obj;
    if (!obj)
    {
        HANDLE h;
        if (NtOpenProcessToken( NtCurrentProcess(), TOKEN_ALL_ACCESS, &h )) return dummy_token;
        if (kernel_object_from_handle( h, SeTokenObjectType, &obj ))
        {
            NtClose( h );
            return dummy_token;
        }
        ObReferenceObject( obj );   /* kept for the host's life; its handle stays open */
        if (InterlockedCompareExchangePointer( &myos_token_obj, obj, NULL ))
        {
            ObDereferenceObject( obj );
            obj = myos_token_obj;
        }
    }
    ObReferenceObject( obj );
    return obj;
}
void WINAPI myos_PsDereferencePrimaryToken( void *token )
{
    if (token && token != (void *)dummy_token) ObDereferenceObject( token );
}
BOOLEAN WINAPI myos_SeTokenIsAdmin( void *token ) { return TRUE; }
NTSTATUS WINAPI myos_SeQueryInformationToken( void *token, ULONG cls, void **info )
{
    if (info) *info = NULL;
    return STATUS_NOT_IMPLEMENTED;
}

/* MyOS (0080): the page frames of an MDL's buffer (MmProbeAndLockPages): pinned by the kernel, written as
 * 8-byte numbers behind the header (Windows x64; IoAllocateMdl makes room for them) */
BOOL myos_mdl_lock_pages( MDL *mdl )
{
    struct drv_req r = { 0 };
    ULONG_PTR start = (ULONG_PTR)mdl->StartVa + mdl->ByteOffset;
    SIZE_T pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES( start, mdl->ByteCount );

    if (!mdl->ByteCount) return TRUE;
    r.va = start & ~(ULONG_PTR)0xfff; r.size = pages << 12;
    r.phys = (ULONG_PTR)(mdl + 1); r.len = (unsigned int)pages;
    return !drv_call( DRV_PAGES, &r );
}

/* MyOS (0101): three imports of Intel's current display driver (igdkmdn64.sys 32.0.101.7088). */

/* settings of a tracing provider nobody listens to */
NTSTATUS WINAPI myos_EtwSetInformation( ULONGLONG handle, ULONG info_class, void *info, ULONG len )
{
    return STATUS_SUCCESS;
}

/* A copy that fails instead of faulting.  flags: 1 = the source is a physical address, 2 = a virtual one.
 * Physical addresses are reached through MmMapIoSpace, which gives device and firmware memory only. */
NTSTATUS WINAPI myos_MmCopyMemory( void *target, ULONGLONG source, SIZE_T len, ULONG flags, SIZE_T *done )
{
    SIZE_T got = 0;

    if (done) *done = 0;
    if (!target || !len) return STATUS_INVALID_PARAMETER;
    if (flags & 2)
    {
        if (!ReadProcessMemory( GetCurrentProcess(), (const void *)(ULONG_PTR)source, target, len, &got ) && !got)
            return STATUS_ACCESS_VIOLATION;
        if (done) *done = got;
        return got == len ? STATUS_SUCCESS : STATUS_PARTIAL_COPY;
    }
    if (flags & 1)
    {
        PHYSICAL_ADDRESS addr;
        ULONG off = (ULONG)(source & 0xfff);
        void *va;

        addr.QuadPart = source & ~(ULONGLONG)0xfff;
        if (!(va = MmMapIoSpace( addr, off + len, 0 )))
        {
            ERR( "MmCopyMemory: physical %s + %lu is not device or firmware memory - not copied\n",
                 wine_dbgstr_longlong(source), (unsigned long)len );
            return STATUS_INVALID_ADDRESS;
        }
        memcpy( target, (char *)va + off, len );
        MmUnmapIoSpace( va, off + len );
        if (done) *done = len;
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

/* a range whose protection must not change while a driver uses it: nothing is enforced here */
HANDLE WINAPI myos_MmSecureVirtualMemory( void *address, SIZE_T size, ULONG probe_mode )
{
    return address ? (HANDLE)((ULONG_PTR)address | 1) : NULL;
}
void WINAPI myos_MmUnsecureVirtualMemory( HANDLE handle )
{
}

/* MyOS (0102): the variant with flags (Windows 10 2004), found through MmGetSystemRoutineAddress */
HANDLE WINAPI myos_MmSecureVirtualMemoryEx( void *address, SIZE_T size, ULONG probe_mode, ULONG flags )
{
    return address ? (HANDLE)((ULONG_PTR)address | 1) : NULL;
}
