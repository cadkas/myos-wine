/*
 * Dwmapi
 *
 * Copyright 2007 Andras Kovacs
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
 *
 */

#include <stdarg.h>

#include "winternl.h"
#define COBJMACROS
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "dwmapi.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(dwmapi);


/**********************************************************************
 *           DwmIsCompositionEnabled         (DWMAPI.@)
 */
HRESULT WINAPI DwmIsCompositionEnabled(BOOL *enabled)
{
    RTL_OSVERSIONINFOEXW version;

    TRACE("%p\n", enabled);

    if (!enabled)
        return E_INVALIDARG;

    *enabled = FALSE;
    version.dwOSVersionInfoSize = sizeof(version);
    if (!RtlGetVersion(&version))
        *enabled = (version.dwMajorVersion > 6 || (version.dwMajorVersion == 6 && version.dwMinorVersion >= 3));

    return S_OK;
}

/**********************************************************************
 *           DwmEnableComposition         (DWMAPI.102)
 */
HRESULT WINAPI DwmEnableComposition(UINT uCompositionAction)
{
    FIXME("(%d) stub\n", uCompositionAction);

    return S_OK;
}

/**********************************************************************
 *           DwmExtendFrameIntoClientArea    (DWMAPI.@)
 */
HRESULT WINAPI DwmExtendFrameIntoClientArea(HWND hwnd, const MARGINS* margins)
{
    TRACE("(%p, %p)\n", hwnd, margins);

    if (!margins || !IsWindow(hwnd) || (GetWindowLongW(hwnd, GWL_STYLE) & (WS_CHILD | WS_POPUP)) == WS_CHILD) return E_INVALIDARG;

    /* MyOS: remember that the window asked for glass; the MyOS Wine driver blends a window's
     * alpha channel only then (or for layered windows) */
    if (hwnd && margins)
    {
        if (margins->cxLeftWidth || margins->cxRightWidth || margins->cyTopHeight || margins->cyBottomHeight)
        {
            /* bit 0: glass; bits 16..30: height of the strip at the top (a negative margin = the whole window) */
            int top = margins->cyTopHeight < 0 || margins->cxLeftWidth < 0 ? 0x7fff : min(margins->cyTopHeight, 0x7fff);
            SetPropW(hwnd, L"MyOSDwmGlass", (HANDLE)(((ULONG_PTR)top << 16) | 1));
        }
        else
            RemovePropW(hwnd, L"MyOSDwmGlass");
    }
    return S_OK;
}

/**********************************************************************
 *           DwmGetColorizationColor      (DWMAPI.@)
 */
HRESULT WINAPI DwmGetColorizationColor(DWORD *colorization, BOOL *opaque_blend)
{
    TRACE("(%p, %p)\n", colorization, opaque_blend);

    if (!colorization || !opaque_blend) return E_INVALIDARG;
    *colorization = 0xc40067c0;         /* the accent colour of MyOS */
    *opaque_blend = TRUE;
    return S_OK;
}

/**********************************************************************
 *        DwmInvalidateIconicBitmaps      (DWMAPI.@)
 */
HRESULT WINAPI DwmInvalidateIconicBitmaps(HWND hwnd)
{
    static BOOL once;

    if (!once++) FIXME("(%p) stub\n", hwnd);

    return S_OK;
}

/**********************************************************************
 *           DwmSetWindowAttribute         (DWMAPI.@)
 */
/* MyOS: win32u paints the frame the desktop compositor draws on Windows; it finds what the program asked for in
 * these window properties */
static void set_frame_property(HWND hwnd, const WCHAR *name, ULONG_PTR value)
{
    if ((ULONG_PTR)GetPropW(hwnd, name) == value) return;
    if (value) SetPropW(hwnd, name, (HANDLE)value);
    else RemovePropW(hwnd, name);
    if (IsWindowVisible(hwnd)) RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_NOCHILDREN);
}

/* Windows 11: 1 = can be set, 2 = can be read, 4 = a rectangle (margins) */
static unsigned int attribute_kind(DWORD attribute)
{
    static const unsigned char kinds[41] = { 0, 2, 1, 1, 1, 6, 1, 1, 0, 6, 1, 1, 1, 1, 2, 2, 3, 1, 0, 3, 3, 0,0,0,0,0,0,0,0,0,0,0,0, 3, 1, 1, 1, 2, 3, 1, 5 };

    return attribute < ARRAY_SIZE(kinds) ? kinds[attribute] : 0;
}

static BOOL is_control(HWND hwnd)
{
    return (GetWindowLongW(hwnd, GWL_STYLE) & (WS_CHILD | WS_POPUP)) == WS_CHILD;
}

HRESULT WINAPI DwmSetWindowAttribute(HWND hwnd, DWORD attributenum, LPCVOID attribute, DWORD size)
{
    static BOOL once;
    DWORD value;

    if (!IsWindow(hwnd)) return E_HANDLE;
    if (!attribute || size < sizeof(value)) return E_INVALIDARG;
    if (attribute_kind(attributenum) & 4 && size < sizeof(RECT)) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    if (attributenum != DWMWA_NCRENDERING_ENABLED && attributenum != DWMWA_CLOAKED && !(attribute_kind(attributenum) & 1)) return E_INVALIDARG;
    if (is_control(hwnd)) return E_HANDLE;
    if (!(attribute_kind(attributenum) & 1)) return E_INVALIDARG;
    {
        value = *(const DWORD *)attribute;
        switch (attributenum)
        {
        case DWMWA_NCRENDERING_POLICY:
            set_frame_property(hwnd, L"MyOSDwmNoFrame", value == DWMNCRP_DISABLED);
            return S_OK;
        case 19:    /* dark mode before Windows 10 20H1 */
        case DWMWA_USE_IMMERSIVE_DARK_MODE:
            set_frame_property(hwnd, L"MyOSDwmDark", !!value);
            return S_OK;
        case DWMWA_BORDER_COLOR:
        case DWMWA_CAPTION_COLOR:
        case DWMWA_TEXT_COLOR:
            /* 0xffffffff = the default colour, 0xfffffffe = none (outline only) */
            set_frame_property(hwnd, attributenum == DWMWA_BORDER_COLOR ? L"MyOSDwmBorder" :
                               attributenum == DWMWA_CAPTION_COLOR ? L"MyOSDwmCaption" : L"MyOSDwmText",
                               value >= 0xfffffffe ? 0 : (value & 0xffffff) | 0x1000000);
            return S_OK;
        case DWMWA_WINDOW_CORNER_PREFERENCE:
            if (value > 4) return E_INVALIDARG;
            set_frame_property(hwnd, L"MyOSDwmCorner", value);          /* 0 = as Windows likes, 1 = none, 2 = round, 3 = a little */
            return S_OK;
        case DWMWA_SYSTEMBACKDROP_TYPE:
            /* 2 = Mica, 3 = acrylic, 4 = Mica of the tabs; the driver lays the tone under what the program left transparent */
            set_frame_property(hwnd, L"MyOSBackdrop", value);
            return S_OK;
        }
    }

    if (!once++) FIXME("(%p, %lx, %p, %lx) stub\n", hwnd, attributenum, attribute, size);

    return S_OK;
}

/**********************************************************************
 *           DwmGetGraphicsStreamClient         (DWMAPI.@)
 */
HRESULT WINAPI DwmGetGraphicsStreamClient(UINT uIndex, UUID *pClientUuid)
{
    FIXME("(%d, %p) stub\n", uIndex, pClientUuid);

    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmGetTransportAttributes         (DWMAPI.@)
 */
HRESULT WINAPI DwmGetTransportAttributes(BOOL *pfIsRemoting, BOOL *pfIsConnected, DWORD *pDwGeneration)
{
    FIXME("(%p, %p, %p) stub\n", pfIsRemoting, pfIsConnected, pDwGeneration);

    return DWM_E_COMPOSITIONDISABLED;
}

/**********************************************************************
 *           DwmUnregisterThumbnail         (DWMAPI.@)
 */
HRESULT WINAPI DwmUnregisterThumbnail(HTHUMBNAIL thumbnail)
{
    FIXME("(%p) stub\n", thumbnail);

    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmEnableMMCSS         (DWMAPI.@)
 */
HRESULT WINAPI DwmEnableMMCSS(BOOL enableMMCSS)
{
    FIXME("(%d) stub\n", enableMMCSS);

    return S_OK;
}

/**********************************************************************
 *           DwmGetGraphicsStreamTransformHint         (DWMAPI.@)
 */
HRESULT WINAPI DwmGetGraphicsStreamTransformHint(UINT uIndex, MilMatrix3x2D *pTransform)
{
    FIXME("(%d, %p) stub\n", uIndex, pTransform);

    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmEnableBlurBehindWindow         (DWMAPI.@)
 */
HRESULT WINAPI DwmEnableBlurBehindWindow(HWND hWnd, const DWM_BLURBEHIND *pBlurBuf)
{
    FIXME("%p %p\n", hWnd, pBlurBuf);

    if (!pBlurBuf || !IsWindow(hWnd) || is_control(hWnd)) return E_INVALIDARG;
    return S_OK;
}

/**********************************************************************
 *           DwmDefWindowProc         (DWMAPI.@)
 */
BOOL WINAPI DwmDefWindowProc(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, LRESULT *plResult)
{
    static int i;

    if (!i++) FIXME("stub\n");

    return FALSE;
}

/**********************************************************************
 *           DwmGetWindowAttribute         (DWMAPI.@)
 */
HRESULT WINAPI DwmGetWindowAttribute(HWND hwnd, DWORD attribute, PVOID pv_attribute, DWORD size)
{
    BOOL enabled = FALSE;
    HRESULT hr;

    TRACE("(%p %ld %p %ld)\n", hwnd, attribute, pv_attribute, size);

    if (DwmIsCompositionEnabled(&enabled) == S_OK && !enabled)
        return E_HANDLE;
    if (!IsWindow(hwnd))
        return E_HANDLE;
    if (!pv_attribute || size < sizeof(DWORD)) return E_INVALIDARG;
    if (attribute_kind(attribute) & 4 && size < sizeof(RECT)) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    if ((attribute_kind(attribute) & 6) == 2)
    {
        DWORD value = 0;

        switch (attribute)
        {
        case DWMWA_NCRENDERING_ENABLED:
            value = (GetWindowLongW(hwnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION && !GetPropW(hwnd, L"MyOSDwmNoFrame");
            break;
        case 19:
        case DWMWA_USE_IMMERSIVE_DARK_MODE:
            value = !!GetPropW(hwnd, L"MyOSDwmDark");
            break;
        case DWMWA_WINDOW_CORNER_PREFERENCE:
            value = (DWORD_PTR)GetPropW(hwnd, L"MyOSDwmCorner");
            break;
        case DWMWA_VISIBLE_FRAME_BORDER_THICKNESS:
            value = max(1, GetDpiForWindow(hwnd) / 96);
            break;
        case DWMWA_SYSTEMBACKDROP_TYPE:
            value = (DWORD_PTR)GetPropW(hwnd, L"MyOSBackdrop");
            break;
        }
        *(DWORD *)pv_attribute = value;
        return S_OK;
    }

    switch (attribute) {
    case DWMWA_EXTENDED_FRAME_BOUNDS:
    {
        RECT *rect = (RECT *)pv_attribute;
        DPI_AWARENESS_CONTEXT context;

        if (is_control(hwnd))
            return E_HANDLE;

        /* DWM frame bounds are always in physical coords */
        context = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
        if (GetWindowRect(hwnd, rect))
            hr = S_OK;
        else
            hr = HRESULT_FROM_WIN32(GetLastError());

        SetThreadDpiAwarenessContext(context);
        break;
    }
    /* MyOS */
    case DWMWA_CAPTION_BUTTON_BOUNDS:
    {
        RECT *rect = pv_attribute, window;
        LONG style = GetWindowLongW(hwnd, GWL_STYLE);
        UINT dpi = GetDpiForWindow(hwnd);
        int frame, height, width;

        SetRectEmpty(rect);
        if ((style & (WS_CAPTION | WS_SYSMENU)) == (WS_CAPTION | WS_SYSMENU) && GetWindowRect(hwnd, &window))
        {
            frame = GetSystemMetricsForDpi((style & WS_THICKFRAME) ? SM_CXSIZEFRAME : SM_CXFIXEDFRAME, dpi) +
                    GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            height = GetSystemMetricsForDpi(SM_CYCAPTION, dpi);
            /* MyOS (0280): the window manager's buttons, 46 : 32, up to the window's right edge (userland/gui/wm.c, caption_btn_rect; there is no unseen
             * border as on Windows 11).  Top 0 and the height as measured there: build/apptest/apps/capbtn.c */
            width = (frame + height) * 46 / 32 * ((style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) ? 3 : 1);
            SetRect(rect, window.right - window.left - 1 - width, 0, window.right - window.left - 1, frame + height - 1);
        }
        hr = S_OK;
        break;
    }
    default:
        WARN("attribute %ld cannot be read.\n", attribute);
        hr = E_INVALIDARG;
        break;
    }

    return hr;
}

/**********************************************************************
 *           DwmRegisterThumbnail         (DWMAPI.@)
 */
HRESULT WINAPI DwmRegisterThumbnail(HWND dest, HWND src, PHTHUMBNAIL thumbnail_id)
{
    FIXME("(%p %p %p) stub\n", dest, src, thumbnail_id);

    if (!thumbnail_id || !IsWindow(dest) || !IsWindow(src) || dest == src || is_control(dest) || is_control(src) || src == GetDesktopWindow()) return E_INVALIDARG;
    return E_NOTIMPL;
}

static int get_display_frequency(void)
{
    DEVMODEW mode;
    BOOL ret;

    memset(&mode, 0, sizeof(mode));
    mode.dmSize = sizeof(mode);
    ret = EnumDisplaySettingsExW(NULL, ENUM_CURRENT_SETTINGS, &mode, 0);
    if (ret && mode.dmFields & DM_DISPLAYFREQUENCY && mode.dmDisplayFrequency)
    {
        return mode.dmDisplayFrequency;
    }
    else
    {
        WARN("Failed to query display frequency, returning a fallback value.\n");
        return 60;
    }
}

/**********************************************************************
 *           DwmGetCompositionTimingInfo         (DWMAPI.@)
 */
HRESULT WINAPI DwmGetCompositionTimingInfo(HWND hwnd, DWM_TIMING_INFO *info)
{
    LARGE_INTEGER performance_frequency, qpc;
    static int i, display_frequency;

    if (!info)
        return E_INVALIDARG;

    if (info->cbSize != sizeof(DWM_TIMING_INFO))
        return MILERR_MISMATCHED_SIZE;

    if(!i++) FIXME("(%p %p)\n", hwnd, info);

    memset(info, 0, info->cbSize);
    info->cbSize = sizeof(DWM_TIMING_INFO);

    display_frequency = get_display_frequency();
    info->rateRefresh.uiNumerator = display_frequency;
    info->rateRefresh.uiDenominator = 1;
    info->rateCompose.uiNumerator = display_frequency;
    info->rateCompose.uiDenominator = 1;

    QueryPerformanceFrequency(&performance_frequency);
    info->qpcRefreshPeriod = performance_frequency.QuadPart / display_frequency;

    QueryPerformanceCounter(&qpc);
    info->qpcVBlank = (qpc.QuadPart / info->qpcRefreshPeriod) * info->qpcRefreshPeriod;

    return S_OK;
}

/**********************************************************************
 *                  DwmFlush              (DWMAPI.@)
 */
HRESULT WINAPI DwmFlush(void)
{
    LARGE_INTEGER qpf, qpc, delay;
    LONG64 qpc_refresh_period;
    int display_frequency;
    static BOOL once;

    if (!once++)
        FIXME("stub.\n");
    else
        TRACE("stub.\n");

    display_frequency = get_display_frequency();
    if (display_frequency <= 0)
        display_frequency = 60;
    NtQueryPerformanceCounter(&qpc, &qpf);
    qpc_refresh_period = qpf.QuadPart / display_frequency;
    if (qpc_refresh_period <= 0)
        qpc_refresh_period = 1;
    delay.QuadPart = (qpc.QuadPart - ((qpc.QuadPart + qpc_refresh_period - 1) / qpc_refresh_period) * qpc_refresh_period)
            * 10000000 / qpf.QuadPart;
    /* MyOS (0093): NtDelayExecution truncates sub-1ms sleeps to yield, which causes a
     * tight yield storm in Intel ig11icd64.dll's DwmFlush() vblank thread. */
    if (delay.QuadPart > -10000)
        delay.QuadPart = -10000;
    NtDelayExecution(FALSE, &delay);

    return S_OK;
}

/**********************************************************************
 *           DwmAttachMilContent         (DWMAPI.@)
 */
HRESULT WINAPI DwmAttachMilContent(HWND hwnd)
{
    FIXME("(%p) stub\n", hwnd);
    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmDetachMilContent         (DWMAPI.@)
 */
HRESULT WINAPI DwmDetachMilContent(HWND hwnd)
{
    FIXME("(%p) stub\n", hwnd);
    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmUpdateThumbnailProperties         (DWMAPI.@)
 */
HRESULT WINAPI DwmUpdateThumbnailProperties(HTHUMBNAIL thumbnail, const DWM_THUMBNAIL_PROPERTIES *props)
{
    FIXME("(%p, %p) stub\n", thumbnail, props);
    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmSetPresentParameters         (DWMAPI.@)
 */
HRESULT WINAPI DwmSetPresentParameters(HWND hwnd, DWM_PRESENT_PARAMETERS *params)
{
    FIXME("(%p %p) stub\n", hwnd, params);
    return S_OK;
};

/**********************************************************************
 *           DwmSetIconicLivePreviewBitmap         (DWMAPI.@)
 */
HRESULT WINAPI DwmSetIconicLivePreviewBitmap(HWND hwnd, HBITMAP hbmp, POINT *pos, DWORD flags)
{
    FIXME("(%p %p %p %lx) stub\n", hwnd, hbmp, pos, flags);
    return S_OK;
};

/**********************************************************************
 *           DwmSetIconicThumbnail         (DWMAPI.@)
 */
HRESULT WINAPI DwmSetIconicThumbnail(HWND hwnd, HBITMAP hbmp, DWORD flags)
{
    FIXME("(%p %p %lx) stub\n", hwnd, hbmp, flags);
    return S_OK;
};

/**********************************************************************
 *           DwmpGetColorizationParameters         (DWMAPI.@)
 */
HRESULT WINAPI DwmpGetColorizationParameters(void *params)
{
    FIXME("(%p) stub\n", params);
    return E_NOTIMPL;
}

/**********************************************************************
 *           DwmShowContact         (DWMAPI.@)
 */
HRESULT WINAPI DwmShowContact(DWORD pointer_id, enum DWM_SHOWCONTACT showcontact)
{
    FIXME("pointer_id %#lx, showcontact %#x stub\n", pointer_id, showcontact);
    return S_OK;
}

/* MyOS (0119): return E_NOTIMPL instead of raising EXCEPTION_WINE_STUB when native GPU ICDs
 * (e.g. Nvidia nvoglv64.dll SwapBuffers) probe undocumented DWM shared-surface ordinals. */
HRESULT WINAPI DwmpDxGetWindowSharedSurface(HWND hwnd, UINT64 adapter_luid, HMONITOR hmon, DWORD flags,
                                            void *format, HANDLE *surface, UINT64 *update_id)
{
    if (surface) *surface = NULL;
    return E_NOTIMPL;
}

HRESULT WINAPI DwmpDxUpdateWindowSharedSurface(HWND hwnd, UINT64 update_id, DWORD flags, HMONITOR hmon,
                                               void *dirty_rect)
{
    return E_NOTIMPL;
}

HRESULT WINAPI DwmpDxBindSwapChain(HWND hwnd, HANDLE swapchain)
{
    return E_NOTIMPL;
}

HRESULT WINAPI DwmpDxUnbindSwapChain(HWND hwnd, HANDLE swapchain)
{
    return E_NOTIMPL;
}

HRESULT WINAPI DwmpDxgiIsThreadDesktopComposited(BOOL *composited)
{
    if (composited) *composited = FALSE;
    return S_OK;
}

HRESULT WINAPI DwmpDxUpdateWindowRedirectionBltSurface(HWND hwnd, void *info)
{
    return E_NOTIMPL;
}
