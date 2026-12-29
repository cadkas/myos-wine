/*
 * Misc USER functions
 *
 * Copyright 1995 Thomas Sandford
 * Copyright 1997 Marcus Meissner
 * Copyright 1998 Turchanov Sergey
 * Copyright 2019 Micah N Gorrell for CodeWeavers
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

#include <stdarg.h>

#include "windef.h"
#include "wine/windef16.h"
#include "winbase.h"
#include "wingdi.h"
#include "controls.h"
#include "imm.h"
#include "user_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(win);

BOOL WINAPI ImmSetActiveContext(HWND, HIMC, BOOL);

#define IMM_INIT_MAGIC 0x19650412
static LRESULT (WINAPI *imm_ime_wnd_proc)( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, BOOL ansi);

/* USER signal proc flags and codes */
/* See UserSignalProc for comments */
#define USIG_FLAGS_WIN32          0x0001
#define USIG_FLAGS_GUI            0x0002
#define USIG_FLAGS_FEEDBACK       0x0004
#define USIG_FLAGS_FAULT          0x0008

#define USIG_DLL_UNLOAD_WIN16     0x0001
#define USIG_DLL_UNLOAD_WIN32     0x0002
#define USIG_FAULT_DIALOG_PUSH    0x0003
#define USIG_FAULT_DIALOG_POP     0x0004
#define USIG_DLL_UNLOAD_ORPHANS   0x0005
#define USIG_THREAD_INIT          0x0010
#define USIG_THREAD_EXIT          0x0020
#define USIG_PROCESS_CREATE       0x0100
#define USIG_PROCESS_INIT         0x0200
#define USIG_PROCESS_EXIT         0x0300
#define USIG_PROCESS_DESTROY      0x0400
#define USIG_PROCESS_RUNNING      0x0500
#define USIG_PROCESS_LOADED       0x0600

/***********************************************************************
 *		SignalProc32 (USER.391)
 *		UserSignalProc (USER32.@)
 *
 * The exact meaning of the USER signals is undocumented, but this
 * should cover the basic idea:
 *
 * USIG_DLL_UNLOAD_WIN16
 *     This is sent when a 16-bit module is unloaded.
 *
 * USIG_DLL_UNLOAD_WIN32
 *     This is sent when a 32-bit module is unloaded.
 *
 * USIG_DLL_UNLOAD_ORPHANS
 *     This is sent after the last Win3.1 module is unloaded,
 *     to allow removal of orphaned menus.
 *
 * USIG_FAULT_DIALOG_PUSH
 * USIG_FAULT_DIALOG_POP
 *     These are called to allow USER to prepare for displaying a
 *     fault dialog, even though the fault might have happened while
 *     inside a USER critical section.
 *
 * USIG_THREAD_INIT
 *     This is called from the context of a new thread, as soon as it
 *     has started to run.
 *
 * USIG_THREAD_EXIT
 *     This is called, still in its context, just before a thread is
 *     about to terminate.
 *
 * USIG_PROCESS_CREATE
 *     This is called, in the parent process context, after a new process
 *     has been created.
 *
 * USIG_PROCESS_INIT
 *     This is called in the new process context, just after the main thread
 *     has started execution (after the main thread's USIG_THREAD_INIT has
 *     been sent).
 *
 * USIG_PROCESS_LOADED
 *     This is called after the executable file has been loaded into the
 *     new process context.
 *
 * USIG_PROCESS_RUNNING
 *     This is called immediately before the main entry point is called.
 *
 * USIG_PROCESS_EXIT
 *     This is called in the context of a process that is about to
 *     terminate (but before the last thread's USIG_THREAD_EXIT has
 *     been sent).
 *
 * USIG_PROCESS_DESTROY
 *     This is called after a process has terminated.
 *
 *
 * The meaning of the dwFlags bits is as follows:
 *
 * USIG_FLAGS_WIN32
 *     Current process is 32-bit.
 *
 * USIG_FLAGS_GUI
 *     Current process is a (Win32) GUI process.
 *
 * USIG_FLAGS_FEEDBACK
 *     Current process needs 'feedback' (determined from the STARTUPINFO
 *     flags STARTF_FORCEONFEEDBACK / STARTF_FORCEOFFFEEDBACK).
 *
 * USIG_FLAGS_FAULT
 *     The signal is being sent due to a fault.
 */
WORD WINAPI UserSignalProc( UINT uCode, DWORD dwThreadOrProcessID,
                            DWORD dwFlags, HMODULE16 hModule )
{
    FIXME("(%04x, %08lx, %04lx, %04x)\n",
          uCode, dwThreadOrProcessID, dwFlags, hModule );
    /* FIXME: Should chain to GdiSignalProc now. */
    return 0;
}


/**********************************************************************
 * SetLastErrorEx [USER32.@]
 *
 * Sets the last-error code.
 *
 * RETURNS
 *    None.
 */
void WINAPI SetLastErrorEx(
    DWORD error, /* [in] Per-thread error code */
    DWORD type)  /* [in] Error type */
{
    TRACE("(0x%08lx, 0x%08lx)\n", error,type);
    switch(type) {
        case 0:
            break;
        case SLE_ERROR:
        case SLE_MINORERROR:
        case SLE_WARNING:
            /* Fall through for now */
        default:
            FIXME("(error=%08lx, type=%08lx): Unhandled type\n", error,type);
            break;
    }
    SetLastError( error );
}

/******************************************************************************
 * GetAltTabInfoA [USER32.@]
 */
BOOL WINAPI GetAltTabInfoA(HWND hwnd, int iItem, PALTTABINFO pati, LPSTR pszItemText, UINT cchItemText)
{
    FIXME("(%p, 0x%08x, %p, %p, 0x%08x)\n", hwnd, iItem, pati, pszItemText, cchItemText);
    return FALSE;
}

/******************************************************************************
 * GetAltTabInfoW [USER32.@]
 */
BOOL WINAPI GetAltTabInfoW(HWND hwnd, int iItem, PALTTABINFO pati, LPWSTR pszItemText, UINT cchItemText)
{
    FIXME("(%p, 0x%08x, %p, %p, 0x%08x)\n", hwnd, iItem, pati, pszItemText, cchItemText);
    return FALSE;
}

/******************************************************************************
 * SetDebugErrorLevel [USER32.@]
 * Sets the minimum error level for generating debugging events
 *
 * PARAMS
 *    dwLevel [I] Debugging error level
 *
 * RETURNS
 *    Nothing.
 */
VOID WINAPI SetDebugErrorLevel( DWORD dwLevel )
{
    FIXME("(%ld): stub\n", dwLevel);
}


/***********************************************************************
 *		SetWindowStationUser (USER32.@)
 */
DWORD WINAPI SetWindowStationUser(DWORD x1,DWORD x2)
{
    FIXME("(0x%08lx,0x%08lx),stub!\n",x1,x2);
    return 1;
}

/***********************************************************************
 *		RegisterLogonProcess (USER32.@)
 */
DWORD WINAPI RegisterLogonProcess(HANDLE hprocess,BOOL x)
{
    FIXME("(%p,%d),stub!\n",hprocess,x);
    return 1;
}

/***********************************************************************
 *		SetLogonNotifyWindow (USER32.@)
 */
DWORD WINAPI SetLogonNotifyWindow(HWINSTA hwinsta,HWND hwnd)
{
    FIXME("(%p,%p),stub!\n",hwinsta,hwnd);
    return 1;
}

/***********************************************************************
 *		RegisterSystemThread (USER32.@)
 */
void WINAPI RegisterSystemThread(DWORD flags, DWORD reserved)
{
    FIXME("(%08lx, %08lx)\n", flags, reserved);
}

/***********************************************************************
 *           RegisterShellHookWindow			[USER32.@]
 */
BOOL WINAPI RegisterShellHookWindow(HWND hWnd)
{
    FIXME("(%p): stub\n", hWnd);
    return FALSE;
}


/***********************************************************************
 *           DeregisterShellHookWindow			[USER32.@]
 */
BOOL WINAPI DeregisterShellHookWindow(HWND hWnd)
{
    FIXME("(%p): stub\n", hWnd);
    return FALSE;
}


/***********************************************************************
 *           RegisterTasklist   			[USER32.@]
 */
DWORD WINAPI RegisterTasklist (DWORD x)
{
    FIXME("0x%08lx\n",x);
    return TRUE;
}

/***********************************************************************
 *           GetAppCompatFlags   (USER32.@)
 */
DWORD WINAPI GetAppCompatFlags( HTASK hTask )
{
    FIXME("(%p) stub\n", hTask);
    return 0;
}

/***********************************************************************
 *           GetAppCompatFlags2   (USER32.@)
 */
DWORD WINAPI GetAppCompatFlags2( HTASK hTask )
{
    FIXME("(%p) stub\n", hTask);
    return 0;
}


/***********************************************************************
 *           AlignRects   (USER32.@)
 */
BOOL WINAPI AlignRects(LPRECT rect, DWORD b, DWORD c, DWORD d)
{
    FIXME("(%p, %ld, %ld, %ld): stub\n", rect, b, c, d);
    if (rect)
        FIXME("rect: %s\n", wine_dbgstr_rect(rect));
    /* Calls OffsetRect */
    return FALSE;
}


/***********************************************************************
 *		LoadLocalFonts (USER32.@)
 */
VOID WINAPI LoadLocalFonts(VOID)
{
    /* are loaded. */
    return;
}


/***********************************************************************
 *		User32InitializeImmEntryTable
 */
BOOL WINAPI User32InitializeImmEntryTable(DWORD magic)
{
    HMODULE imm32 = GetModuleHandleW(L"imm32.dll");

    TRACE("(%lx)\n", magic);

    if (!imm32 || magic != IMM_INIT_MAGIC)
        return FALSE;

    if (imm_ime_wnd_proc)
        return TRUE;

    /* this part is not compatible with native imm32.dll */
    imm_ime_wnd_proc = (void*)GetProcAddress(imm32, "__wine_ime_wnd_proc");
    if (!imm_ime_wnd_proc)
        FIXME("native imm32.dll not supported\n");
    return TRUE;
}

/**********************************************************************
 * WINNLSGetIMEHotkey [USER32.@]
 *
 */
UINT WINAPI WINNLSGetIMEHotkey(HWND hwnd)
{
    FIXME("hwnd %p: stub!\n", hwnd);
    return 0; /* unknown */
}

/**********************************************************************
 * WINNLSEnableIME [USER32.@]
 *
 */
BOOL WINAPI WINNLSEnableIME(HWND hwnd, BOOL enable)
{
    FIXME("hwnd %p enable %d: stub!\n", hwnd, enable);
    return TRUE; /* success (?) */
}

/**********************************************************************
 * WINNLSGetEnableStatus [USER32.@]
 *
 */
BOOL WINAPI WINNLSGetEnableStatus(HWND hwnd)
{
    FIXME("hwnd %p: stub!\n", hwnd);
    return TRUE; /* success (?) */
}

/**********************************************************************
 * SendIMEMessageExA [USER32.@]
 *
 */
LRESULT WINAPI SendIMEMessageExA(HWND hwnd, LPARAM lparam)
{
  FIXME("(%p,%Ix): stub\n", hwnd, lparam);
  SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
  return 0;
}

/**********************************************************************
 * SendIMEMessageExW [USER32.@]
 *
 */
LRESULT WINAPI SendIMEMessageExW(HWND hwnd, LPARAM lparam)
{
  FIXME("(%p,%Ix): stub\n", hwnd, lparam);
  SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
  return 0;
}

/**********************************************************************
 * DisableProcessWindowsGhosting [USER32.@]
 *
 */
VOID WINAPI DisableProcessWindowsGhosting(VOID)
{
  FIXME(": stub\n");
  SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
  return;
}

/**********************************************************************
 * UserHandleGrantAccess [USER32.@]
 *
 */
BOOL WINAPI UserHandleGrantAccess(HANDLE handle, HANDLE job, BOOL grant)
{
    FIXME("(%p,%p,%d): stub\n", handle, job, grant);
    return TRUE;
}

/**********************************************************************
 * RegisterPowerSettingNotification [USER32.@]
 */
HPOWERNOTIFY WINAPI RegisterPowerSettingNotification(HANDLE recipient, const GUID *guid, DWORD flags)
{
    FIXME("(%p,%s,%lx): stub\n", recipient, debugstr_guid(guid), flags);
    return (HPOWERNOTIFY)0xdeadbeef;
}

/**********************************************************************
 * UnregisterPowerSettingNotification [USER32.@]
 */
BOOL WINAPI UnregisterPowerSettingNotification(HPOWERNOTIFY handle)
{
    FIXME("(%p): stub\n", handle);
    return TRUE;
}

/**********************************************************************
 * RegisterSuspendResumeNotification (USER32.@)
 */
HPOWERNOTIFY WINAPI RegisterSuspendResumeNotification(HANDLE recipient, DWORD flags)
{
    FIXME("%p, %#lx: stub.\n", recipient, flags);
    return (HPOWERNOTIFY)0xdeadbeef;
}

/**********************************************************************
 * UnregisterSuspendResumeNotification (USER32.@)
 */
BOOL WINAPI UnregisterSuspendResumeNotification(HPOWERNOTIFY handle)
{
    FIXME("%p: stub.\n", handle);
    return TRUE;
}

/**********************************************************************
 * IsWindowRedirectedForPrint [USER32.@]
 */
BOOL WINAPI IsWindowRedirectedForPrint( HWND hwnd )
{
    FIXME("(%p): stub\n", hwnd);
    return FALSE;
}

/**********************************************************************
 * RegisterPointerDeviceNotifications [USER32.@]
 */
BOOL WINAPI RegisterPointerDeviceNotifications(HWND hwnd, BOOL notifyrange)
{
    FIXME("(%p %d): stub\n", hwnd, notifyrange);
    return TRUE;
}

/**********************************************************************
 * GetPointerDevices [USER32.@]
 */
BOOL WINAPI GetPointerDevices(UINT32 *device_count, POINTER_DEVICE_INFO *devices)
{
    FIXME("(%p %p): partial stub\n", device_count, devices);

    if (!device_count)
        return FALSE;

    if (devices)
        return FALSE;

    *device_count = 0;
    return TRUE;
}

/**********************************************************************
 * RegisterTouchHitTestingWindow [USER32.@]
 */
BOOL WINAPI RegisterTouchHitTestingWindow(HWND hwnd, ULONG value)
{
    FIXME("(%p %ld): stub\n", hwnd, value);
    return TRUE;
}

/* How far is a finger from a shape?  0 = on it, more than TOUCH_HIT_TESTING_PROXIMITY_FARTHEST - 1 = it does not touch
 * the shape at all; between them the part of the finger that covers the shape counts (measured on Windows 11). */
static void evaluate_proximity( const RECT *box, const TOUCH_HIT_TESTING_INPUT *input,
                                TOUCH_HIT_TESTING_PROXIMITY_EVALUATION *proximity )
{
    const RECT *finger = &input->boundingBox;
    POINT pt = input->point;
    RECT both;

    proximity->adjustedPoint = pt;
    if (PtInRect( box, pt )) proximity->score = 0;
    else if (!IntersectRect( &both, box, finger )) proximity->score = TOUCH_HIT_TESTING_PROXIMITY_FARTHEST - 1;
    else
    {
        LONG part = MulDiv( (both.right - both.left) * 48, both.bottom - both.top,
                            max( 1, (finger->right - finger->left) * (finger->bottom - finger->top) ));

        proximity->score = max( 1, 43 - part );
        proximity->adjustedPoint.x = min( max( pt.x, box->left ), box->right - 1 );
        proximity->adjustedPoint.y = min( max( pt.y, box->top ), box->bottom - 1 );
    }
}

/**********************************************************************
 * EvaluateProximityToRect [USER32.@]
 */
BOOL WINAPI EvaluateProximityToRect(const RECT *box,
                                    const TOUCH_HIT_TESTING_INPUT *input,
                                    TOUCH_HIT_TESTING_PROXIMITY_EVALUATION *proximity)
{
    TRACE("(%s,%p,%p)\n", wine_dbgstr_rect(box), input, proximity);
    if (!box || !input || !proximity)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    evaluate_proximity( box, input, proximity );
    return TRUE;
}

/**********************************************************************
 * EvaluateProximityToPolygon [USER32.@]   (the box around the shape is taken)
 */
BOOL WINAPI EvaluateProximityToPolygon(UINT32 count, const POINT *points,
                                       const TOUCH_HIT_TESTING_INPUT *input,
                                       TOUCH_HIT_TESTING_PROXIMITY_EVALUATION *proximity)
{
    RECT box;
    UINT32 i;

    TRACE("(%u,%p,%p,%p)\n", count, points, input, proximity);
    if (count < 3 || !points || !input || !proximity)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    SetRect( &box, points[0].x, points[0].y, points[0].x, points[0].y );
    for (i = 1; i < count; i++)
    {
        box.left = min( box.left, points[i].x );
        box.top = min( box.top, points[i].y );
        box.right = max( box.right, points[i].x );
        box.bottom = max( box.bottom, points[i].y );
    }
    evaluate_proximity( &box, input, proximity );
    return TRUE;
}

/**********************************************************************
 * PackTouchHitTestingProximityEvaluation [USER32.@]
 */
LRESULT WINAPI PackTouchHitTestingProximityEvaluation(const TOUCH_HIT_TESTING_INPUT *input,
                                                      const TOUCH_HIT_TESTING_PROXIMITY_EVALUATION *proximity)
{
    FIXME("(%p,%p): stub\n", input, proximity);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return 0;
}

/**********************************************************************
 * GetPointerType [USER32.@]
 */
BOOL WINAPI GetPointerType(UINT32 id, POINTER_INPUT_TYPE *type)
{
    TRACE( "id %u, type %p\n", id, type );

    if (id != 1 || !type)       /* 1 is the mouse, always; there are no other pointers yet */
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }

    *type = PT_MOUSE;
    return TRUE;
}

BOOL WINAPI GetPointerInfo(UINT32 id, POINTER_INFO *info)
{
    UINT32 entries = 1, pointers = 1;

    TRACE( "id %u, info %p\n", id, info );

    if (!info)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    return NtUserGetPointerInfoList( id, PT_POINTER, 0, 0, sizeof(*info), &entries, &pointers, info );
}

/* A frame of pointers: the ones that moved at the same time.  There is one pointer here, and no history: a frame is that
 * pointer, its history is its last position. */
static BOOL pointer_frame( UINT32 *entries, UINT32 *count, void *info, BOOL (WINAPI *get)( UINT32, void * ), UINT32 id,
                           SIZE_T size )
{
    char buffer[max( sizeof(POINTER_TOUCH_INFO), sizeof(POINTER_PEN_INFO) )];

    if (!count || (info && !*count) || (info && entries && !*entries))
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    if (!get( id, buffer )) return FALSE;
    if (info) memcpy( info, buffer, size );
    if (entries) *entries = 1;
    *count = 1;
    return TRUE;
}

/**********************************************************************
 * GetPointerFrameInfo [USER32.@]
 */
BOOL WINAPI GetPointerFrameInfo( UINT32 id, UINT32 *count, POINTER_INFO *info )
{
    return pointer_frame( NULL, count, info, (void *)GetPointerInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerFrameInfoHistory [USER32.@]
 */
BOOL WINAPI GetPointerFrameInfoHistory( UINT32 id, UINT32 *entries, UINT32 *count, POINTER_INFO *info )
{
    return pointer_frame( entries, count, info, (void *)GetPointerInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerInfoHistory [USER32.@]
 */
BOOL WINAPI GetPointerInfoHistory( UINT32 id, UINT32 *entries, POINTER_INFO *info )
{
    return pointer_frame( NULL, entries, info, (void *)GetPointerInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerFramePenInfo [USER32.@]
 */
BOOL WINAPI GetPointerFramePenInfo( UINT32 id, UINT32 *count, POINTER_PEN_INFO *info )
{
    return pointer_frame( NULL, count, info, (void *)GetPointerPenInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerFramePenInfoHistory [USER32.@]
 */
BOOL WINAPI GetPointerFramePenInfoHistory( UINT32 id, UINT32 *entries, UINT32 *count, POINTER_PEN_INFO *info )
{
    return pointer_frame( entries, count, info, (void *)GetPointerPenInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerPenInfoHistory [USER32.@]
 */
BOOL WINAPI GetPointerPenInfoHistory( UINT32 id, UINT32 *entries, POINTER_PEN_INFO *info )
{
    return pointer_frame( NULL, entries, info, (void *)GetPointerPenInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerFrameTouchInfo [USER32.@]
 */
BOOL WINAPI GetPointerFrameTouchInfo( UINT32 id, UINT32 *count, POINTER_TOUCH_INFO *info )
{
    return pointer_frame( NULL, count, info, (void *)GetPointerTouchInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerFrameTouchInfoHistory [USER32.@]
 */
BOOL WINAPI GetPointerFrameTouchInfoHistory( UINT32 id, UINT32 *entries, UINT32 *count, POINTER_TOUCH_INFO *info )
{
    return pointer_frame( entries, count, info, (void *)GetPointerTouchInfo, id, sizeof(*info) );
}

/**********************************************************************
 * GetPointerInputTransform [USER32.@]   (no window here turns or stretches what a pointer tells)
 */
BOOL WINAPI GetPointerInputTransform( UINT32 id, UINT32 count, INPUT_TRANSFORM *transform )
{
    return NtUserGetPointerInputTransform( id, count, transform );
}

/**********************************************************************
 * SkipPointerFrameMessages [USER32.@]
 */
BOOL WINAPI SkipPointerFrameMessages( UINT32 id )
{
    POINTER_INFO info;

    if (GetPointerInfo( id, &info )) return TRUE;
    SetLastError( ERROR_ACCESS_DENIED );
    return FALSE;
}

/**********************************************************************
 * GetWindowBand [USER32.@]   (all windows of programs are in the band of the desktop)
 */
BOOL WINAPI GetWindowBand( HWND hwnd, DWORD *band )
{
    TRACE( "(%p,%p)\n", hwnd, band );
    if (!IsWindow( hwnd ))
    {
        SetLastError( ERROR_INVALID_WINDOW_HANDLE );
        return FALSE;
    }
    if (!band)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    *band = 1;
    return TRUE;
}

/**********************************************************************
 * IsWindowInDestroy [USER32.@]
 */
BOOL WINAPI IsWindowInDestroy( HWND hwnd )
{
    if (!IsWindow( hwnd )) SetLastError( ERROR_INVALID_WINDOW_HANDLE );
    return FALSE;
}

/**********************************************************************
 * IsCoreWindow [USER32.2572]   (windows of UWP programs do not exist here)
 */
BOOL WINAPI IsCoreWindow( HWND hwnd )
{
    if (!IsWindow( hwnd )) SetLastError( ERROR_INVALID_WINDOW_HANDLE );
    return FALSE;
}

/**********************************************************************
 * IsShellFrameWindow [USER32.2573]
 */
BOOL WINAPI IsShellFrameWindow( HWND hwnd )
{
    if (!IsWindow( hwnd )) SetLastError( ERROR_INVALID_PARAMETER );
    return FALSE;
}

/**********************************************************************
 * IsShellManagedWindow [USER32.2574]
 */
BOOL WINAPI IsShellManagedWindow( HWND hwnd )
{
    if (!IsWindow( hwnd )) SetLastError( ERROR_INVALID_PARAMETER );
    return FALSE;
}

/**********************************************************************
 * IsImmersiveProcess [USER32.@]
 */
BOOL WINAPI IsImmersiveProcess( HANDLE process )
{
    TRACE( "(%p)\n", process );
    return FALSE;
}

LRESULT WINAPI ImeWndProcA( HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam )
{
    if (!imm_ime_wnd_proc) return DefWindowProcA(hwnd, msg, wParam, lParam);
    return imm_ime_wnd_proc( hwnd, msg, wParam, lParam, TRUE );
}

LRESULT WINAPI ImeWndProcW( HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam )
{
    if (!imm_ime_wnd_proc) return DefWindowProcW(hwnd, msg, wParam, lParam);
    return imm_ime_wnd_proc( hwnd, msg, wParam, lParam, FALSE );
}

/**********************************************************************
 * GetPointerDevice [USER32.@]   (MyOS: no pointer devices beyond the mouse)
 */
BOOL WINAPI GetPointerDevice(HANDLE device, POINTER_DEVICE_INFO *info)
{
    FIXME("(%p %p): stub\n", device, info);
    SetLastError(ERROR_NO_DATA);
    return FALSE;
}

#ifndef TPM_WORKAREA
#define TPM_WORKAREA 0x10000
#endif
/**********************************************************************
 * CalculatePopupWindowPosition [USER32.@]
 *
 * MyOS: where a popup of a given size goes for an anchor point - aligned to the point as the
 * TPM_* flags say, kept inside the monitor (its work area with TPM_WORKAREA) and out of the
 * rectangle to exclude, the way TrackPopupMenuEx places a menu.
 */
BOOL WINAPI CalculatePopupWindowPosition(const POINT *anchor, const SIZE *size, UINT flags,
                                         RECT *exclude, RECT *position)
{
    MONITORINFO info;
    HMONITOR monitor;
    RECT area, r;
    LONG w, h;

    TRACE("(%p %p %#x %p %p)\n", anchor, size, flags, exclude, position);

    if (!anchor || !size || !position || size->cx < 0 || size->cy < 0)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    w = size->cx;
    h = size->cy;

    info.cbSize = sizeof(info);
    monitor = MonitorFromPoint(*anchor, MONITOR_DEFAULTTONEAREST);
    if (!monitor || !GetMonitorInfoW(monitor, &info))
    {
        SetRect(&info.rcMonitor, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        info.rcWork = info.rcMonitor;
    }
    area = (flags & TPM_WORKAREA) ? info.rcWork : info.rcMonitor;

    if (flags & TPM_CENTERALIGN) r.left = anchor->x - w / 2;
    else if (flags & TPM_RIGHTALIGN) r.left = anchor->x - w;
    else r.left = anchor->x;
    if (flags & TPM_VCENTERALIGN) r.top = anchor->y - h / 2;
    else if (flags & TPM_BOTTOMALIGN) r.top = anchor->y - h;
    else r.top = anchor->y;

    /* a popup that would leave the area on one side opens to the other side of the point */
    if (r.left + w > area.right && !(flags & (TPM_CENTERALIGN | TPM_RIGHTALIGN)) && anchor->x - w >= area.left)
        r.left = anchor->x - w;
    if (r.left < area.left && (flags & TPM_RIGHTALIGN) && anchor->x + w <= area.right)
        r.left = anchor->x;
    if (r.top + h > area.bottom && !(flags & (TPM_VCENTERALIGN | TPM_BOTTOMALIGN)) && anchor->y - h >= area.top)
        r.top = anchor->y - h;
    if (r.top < area.top && (flags & TPM_BOTTOMALIGN) && anchor->y + h <= area.bottom)
        r.top = anchor->y;

    if (r.left + w > area.right) r.left = area.right - w;
    if (r.left < area.left) r.left = area.left;
    if (r.top + h > area.bottom) r.top = area.bottom - h;
    if (r.top < area.top) r.top = area.top;
    r.right = r.left + w;
    r.bottom = r.top + h;

    if (exclude)
    {
        RECT hit;
        if (IntersectRect(&hit, &r, exclude))
        {
            /* move it beside (or, with TPM_VERTICAL, above / below) the excluded rectangle, on the
             * side where it fits; when it fits nowhere it stays where it is */
            BOOL moved = FALSE;
            if (!(flags & TPM_VERTICAL))
            {
                if (exclude->right + w <= area.right) { r.left = exclude->right; moved = TRUE; }
                else if (exclude->left - w >= area.left) { r.left = exclude->left - w; moved = TRUE; }
            }
            if (!moved)
            {
                if (exclude->bottom + h <= area.bottom) { r.top = exclude->bottom; moved = TRUE; }
                else if (exclude->top - h >= area.top) { r.top = exclude->top - h; moved = TRUE; }
            }
            if (!moved && (flags & TPM_VERTICAL))
            {
                if (exclude->right + w <= area.right) r.left = exclude->right;
                else if (exclude->left - w >= area.left) r.left = exclude->left - w;
            }
            r.right = r.left + w;
            r.bottom = r.top + h;
        }
    }

    *position = r;
    return TRUE;
}

/* the scale programs of an awareness see the screen with; there is one screen, so all of it has the same */
static UINT context_dpi( DPI_AWARENESS_CONTEXT context )
{
    UINT dpi = GetDpiFromDpiAwarenessContext( context );
    DPI_AWARENESS_CONTEXT old;

    if (dpi) return dpi;
    old = SetThreadDpiAwarenessContext( DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 );
    dpi = GetDpiForSystem();
    SetThreadDpiAwarenessContext( old );
    return dpi;
}

/**********************************************************************
 *           TransformPoint   (USER32.2557)
 *
 * MyOS (0241): a place on the screen, from the coordinates of one awareness into those of another.  Asked for by the
 * title bar of the Windows App SDK for every movement of the mouse.
 */
BOOL WINAPI TransformPoint( POINT *point, DPI_AWARENESS_CONTEXT to, DPI_AWARENESS_CONTEXT from )
{
    UINT dpi_to, dpi_from;

    TRACE( "%p %p %p\n", point, to, from );

    if (!point || GetAwarenessFromDpiAwarenessContext( to ) == DPI_AWARENESS_INVALID
            || GetAwarenessFromDpiAwarenessContext( from ) == DPI_AWARENESS_INVALID)
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    dpi_to = context_dpi( to );
    dpi_from = context_dpi( from );
    if (dpi_to != dpi_from && dpi_from)
    {
        point->x = MulDiv( point->x, dpi_to, dpi_from );
        point->y = MulDiv( point->y, dpi_to, dpi_from );
    }
    return TRUE;
}
