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
    while (done < length && offset + done < 256)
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

static struct { void *va; unsigned __int64 phys; SIZE_T size; } dma[64];

/***********************************************************************
 *           MmMapIoSpace   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmMapIoSpace( PHYSICAL_ADDRESS addr, DWORD size, DWORD cache )
{
    struct drv_req r = { ~0u, 0, 0 };          /* the kernel finds the device by the address range */

    r.phys = addr.QuadPart; r.size = size;
    if (drv_call( DRV_MAP_IO, &r ))
    {
        WARN( "no device memory at %s, %lu bytes\n", wine_dbgstr_longlong(addr.QuadPart), size );
        return NULL;
    }
    TRACE( "%s, %lu bytes -> %p\n", wine_dbgstr_longlong(addr.QuadPart), size, (void *)(ULONG_PTR)r.va );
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

static void *alloc_contiguous( SIZE_T size )
{
    struct drv_req r = { 0 };
    unsigned int i;

    r.size = size;
    if (!size || drv_call( DRV_DMA_ALLOC, &r )) return NULL;
    EnterCriticalSection( &hw_cs );
    for (i = 0; i < ARRAY_SIZE(dma); i++) if (!dma[i].va) break;
    if (i < ARRAY_SIZE(dma)) { dma[i].va = (void *)(ULONG_PTR)r.va; dma[i].phys = r.phys; dma[i].size = (size + 0xfff) & ~(SIZE_T)0xfff; }
    LeaveCriticalSection( &hw_cs );
    if (i == ARRAY_SIZE(dma)) { drv_call( DRV_UNMAP, &r ); return NULL; }
    return (void *)(ULONG_PTR)r.va;
}

/***********************************************************************
 *           MmAllocateContiguousMemory   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmAllocateContiguousMemory( SIZE_T size, PHYSICAL_ADDRESS highest )
{
    if ((ULONGLONG)highest.QuadPart < 0xffffffffull) FIXME( "limit %s: memory below 4 GB is handed out\n", wine_dbgstr_longlong(highest.QuadPart) );
    return alloc_contiguous( size );
}

/***********************************************************************
 *           MmAllocateContiguousMemorySpecifyCache   (NTOSKRNL.EXE.@)
 */
PVOID WINAPI MmAllocateContiguousMemorySpecifyCache( SIZE_T size, PHYSICAL_ADDRESS lowest, PHYSICAL_ADDRESS highest,
                                                     PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache )
{
    return alloc_contiguous( size );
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
    if (!ret.QuadPart) FIXME( "%p is not memory from MmAllocateContiguousMemory: no physical address\n", va );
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
