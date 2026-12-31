/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* MyOS (0367): the dark kinds of the visual style ("DarkMode_Explorer::Button").  Windows' style file has them beside the usual ones; ours has none, so a dark kind is the usual class seen with other
 * eyes: every colour, in a property or in a picture, is turned round.  Which classes have a dark kind and what they look like is measured on Windows 11 (build/apptest/apps/darkcls.c), when a window
 * gets them, too (darkwin.c). */

#include <stdarg.h>
#include <stdlib.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "uxtheme.h"
#include "vsstyle.h"
#include "vssym32.h"

#include "msstyles.h"

enum { DARK_PLAIN = 1, DARK_BUTTON, DARK_INPUT, DARK_SCROLL, DARK_HEADER, DARK_LIST, DARK_MENU, DARK_THUMB, DARK_ARROW };

static const struct { const WCHAR *app, *name; int kind; } dark_classes[] =
{
    { L"DarkMode_Explorer", L"Button", DARK_BUTTON }, { L"DarkMode_Explorer", L"ListView", DARK_LIST }, { L"DarkMode_Explorer", L"Progress", DARK_PLAIN }, { L"DarkMode_Explorer", L"ScrollBar", DARK_SCROLL },
    { L"DarkMode_Explorer", L"Spin", DARK_BUTTON }, { L"DarkMode_Explorer", L"TaskDialog", DARK_PLAIN }, { L"DarkMode_Explorer", L"Tooltip", DARK_MENU }, { L"DarkMode_Explorer", L"TreeView", DARK_LIST },
    { L"DarkMode_Explorer", L"CommandModule", DARK_MENU },
    { L"DarkMode_CFD", L"Combobox", DARK_INPUT }, { L"DarkMode_CFD", L"Edit", DARK_INPUT },
    { L"DarkMode_ItemsView", L"Header", DARK_HEADER }, { L"DarkMode_ItemsView", L"ListView", DARK_LIST },
    { L"DarkMode_DarkTheme", L"Button", DARK_BUTTON }, { L"DarkMode_DarkTheme", L"Combobox", DARK_INPUT }, { L"DarkMode_DarkTheme", L"Edit", DARK_INPUT }, { L"DarkMode_DarkTheme", L"Header", DARK_HEADER },
    { L"DarkMode_DarkTheme", L"Listbox", DARK_LIST }, { L"DarkMode_DarkTheme", L"ListView", DARK_LIST }, { L"DarkMode_DarkTheme", L"Progress", DARK_PLAIN }, { L"DarkMode_DarkTheme", L"Rebar", DARK_PLAIN },
    { L"DarkMode_DarkTheme", L"ScrollBar", DARK_SCROLL }, { L"DarkMode_DarkTheme", L"Spin", DARK_BUTTON }, { L"DarkMode_DarkTheme", L"Status", DARK_PLAIN }, { L"DarkMode_DarkTheme", L"Tab", DARK_PLAIN },
    { L"DarkMode_DarkTheme", L"TaskDialog", DARK_PLAIN }, { L"DarkMode_DarkTheme", L"Toolbar", DARK_PLAIN }, { L"DarkMode_DarkTheme", L"Tooltip", DARK_MENU }, { L"DarkMode_DarkTheme", L"TreeView", DARK_LIST },
    { L"DarkMode", L"Menu", DARK_MENU }, { L"DarkMode", L"Toolbar", DARK_MENU }, { L"DarkMode", L"CommandModule", DARK_MENU },
    { L"DarkMode_InfoPaneToolbar", L"Toolbar", DARK_MENU },
};

/* 0 when this class has no dark kind */
int UXTHEME_DarkKind(const WCHAR *app, const WCHAR *name)
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(dark_classes); i++)
        if (!wcsicmp(dark_classes[i].app, app) && !wcsicmp(dark_classes[i].name, name)) return dark_classes[i].kind;
    return 0;
}

COLORREF UXTHEME_DarkColor(int kind, COLORREF color)
{
    const int r = GetRValue(color), g = GetGValue(color), b = GetBValue(color), high = max(r, max(g, b)), low = min(r, min(g, b)), light = (30 * r + 59 * g + 11 * b) / 100;
    int v;

    if (high - low <= 20)                    /* grey: a light one becomes dark and the other way round */
    {
        v = 255 - light * 9 / 10;
        switch (kind)
        {
        case DARK_BUTTON: if (light >= 0xf0) v = 0x33; else if (light >= 0x60) v = 0x9b; break;
        case DARK_INPUT:  if (light >= 0xf0) v = 0x38; else if (light >= 0x60) v = 0x9b; break;
        case DARK_SCROLL: if (light >= 0xe6) v = 0x17; break;
        case DARK_HEADER: if (light >= 0xf0) v = 0x19; else if (light >= 0xc0) v = 0x63; break;
        case DARK_MENU:   if (light >= 0xe6) v = 0x2b; break;
        case DARK_THUMB:  if (light >= 0x90) v = 0x4d; break;
        case DARK_ARROW:  if (light >= 0x90) v = 0x17; break;
        }
        return RGB(v, v, v);
    }
    if (light >= 190)                        /* a light tint: the pointer is above it, it is pressed or chosen.  In the dark that is a grey */
    {
        v = kind == DARK_LIST ? 0x4d + (241 - light) * 13 / 10 : 0x45 + (236 - light) * 5 / 2;
        v = max(0x41, min(0x83, v));
        return RGB(v, v, v);
    }
    if (b == high && b - r > 40)             /* the colour of the style's own: pressed, chosen, or the pointer is above it */
    {
        if (kind == DARK_BUTTON && b == 255 && r < 0x2c) return RGB(0x66, 0x66, 0x66);
        if (kind == DARK_MENU) return RGB(0x41, 0x41, 0x41);
        if (kind == DARK_THUMB) return RGB(0x6b, 0x6b, 0x6b);
        if (kind == DARK_ARROW) return RGB(0x37, 0x37, 0x37);
        return RGB(0x60, 0xcd, 0xff);
    }
    return RGB(r + (255 - r) * 2 / 5, g + (255 - g) * 2 / 5, b + (255 - b) * 2 / 5);
}

/* the colour of a text: always a light one, whatever the usual kind says (color: none = CLR_NONE) */
COLORREF UXTHEME_DarkTextColor(int kind, COLORREF color)
{
    if (color != CLR_NONE)
    {
        color = UXTHEME_DarkColor(kind, color);
        if (GetGValue(color) >= 0x90) return color;
    }
    return kind == DARK_HEADER ? RGB(0xde, 0xde, 0xde) : RGB(255, 255, 255);
}

/* a picture of the style, just loaded: 32 bits with premultiplied alpha, or 24 bits with one colour for what is not drawn */
void UXTHEME_DarkBitmap(int kind, const WCHAR *name, HBITMAP bitmap, BOOL alpha)
{
    DIBSECTION dib;
    int x, y, stride, bytes;

    if (kind == DARK_SCROLL) kind = wcsstr(name, L"thumb") ? DARK_THUMB : wcsstr(name, L"arrows") ? DARK_ARROW : DARK_SCROLL;       /* they have no frame in the dark */
    if (GetObjectW(bitmap, sizeof(dib), &dib) != sizeof(dib) || !dib.dsBm.bmBits) return;
    if (dib.dsBm.bmBitsPixel != 32 && dib.dsBm.bmBitsPixel != 24) return;
    bytes = dib.dsBm.bmBitsPixel / 8;
    stride = (dib.dsBm.bmWidth * dib.dsBm.bmBitsPixel + 31) / 32 * 4;
    for (y = 0; y < dib.dsBm.bmHeight; y++)
    {
        BYTE *p = (BYTE *)dib.dsBm.bmBits + y * stride;

        for (x = 0; x < dib.dsBm.bmWidth; x++, p += bytes)
        {
            const int a = alpha && bytes == 4 ? p[3] : 255;
            COLORREF c;

            if (!a) continue;
            c = RGB(min(255, p[2] * 255 / a), min(255, p[1] * 255 / a), min(255, p[0] * 255 / a));
            if (!alpha && c == DEFAULT_TRANSPARENT_COLOR) continue;
            c = UXTHEME_DarkColor(kind, c);
            p[2] = GetRValue(c) * a / 255;
            p[1] = GetGValue(c) * a / 255;
            p[0] = GetBValue(c) * a / 255;
        }
    }
}
