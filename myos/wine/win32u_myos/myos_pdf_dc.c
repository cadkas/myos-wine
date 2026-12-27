/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* myos_pdf_dc.c - the device context of the PDF printer (the "Unix side" of our
 * wineps.drv, wine/myospdf/wineps_pdf.c).
 *
 * gdi32 asks the printer driver for a DC (wine_driver_open_dc); the driver needs a
 * struct gdi_dc_funcs inside win32u for it.  It lives here, in the 64-bit win32u, so
 * that the 64-bit driver (calls __myos_pdf_open_dc directly) and the 32-bit driver of a
 * WoW64 process (through its Unix call, ntdll_myos_wow64_unix.c) share it.
 *
 * The DC only answers what the paper looks like - size, resolution, "no raster fonts".
 * Nothing is drawn through it: gdi32 records the pages as enhanced metafiles.  A
 * memory DC made from it (CreateCompatibleDC) keeps these answers below the bitmap
 * driver; the print processor plays the pages into such a DC so that fonts are chosen
 * exactly as they were while the program laid the page out. */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winternl.h"
#include "ntstatus.h"
#include "ntgdi.h"
#include "wine/gdi_driver.h"

struct pdf_physdev
{
    struct gdi_physdev dev;
    int dpi, w, h;            /* pixels */
    int wmm, hmm;             /* millimetres */
};

static const struct gdi_dc_funcs pdf_funcs;

/* the driver hands over a complete DEVMODE: paper width / length in tenths of a
 * millimetre, orientation, print quality = dots per inch */
static void pdf_dev_setup(struct pdf_physdev *p, const DEVMODEW *dm)
{
    int w10 = 2100, h10 = 2970, dpi = 300;
    if (dm && dm->dmSize >= FIELD_OFFSET(DEVMODEW, dmFormName))
    {
        static const short papers[][3] = { { DMPAPER_A4, 2100, 2970 }, { DMPAPER_LETTER, 2159, 2794 }, { DMPAPER_LEGAL, 2159, 3556 },
            { DMPAPER_A3, 2970, 4200 }, { DMPAPER_A5, 1480, 2100 }, { DMPAPER_B5, 1820, 2570 }, { DMPAPER_EXECUTIVE, 1841, 2667 } };
        int known = 0;
        for (int i = 0; i < 7 && !known; i++)
            if ((dm->dmFields & DM_PAPERSIZE) && dm->dmPaperSize == papers[i][0]) { w10 = papers[i][1]; h10 = papers[i][2]; known = 1; }
        if (!known && dm->dmPaperWidth >= 250 && dm->dmPaperWidth <= 12000 && dm->dmPaperLength >= 250 && dm->dmPaperLength <= 12000)
        { w10 = dm->dmPaperWidth; h10 = dm->dmPaperLength; }
        if (dm->dmOrientation == DMORIENT_LANDSCAPE) { int t = w10; w10 = h10; h10 = t; }
        if (dm->dmPrintQuality >= 72 && dm->dmPrintQuality <= 1200) dpi = dm->dmPrintQuality;
    }
    p->dpi = dpi;
    p->w = (w10 * dpi + 127) / 254;
    p->h = (h10 * dpi + 127) / 254;
    p->wmm = (w10 + 5) / 10;
    p->hmm = (h10 + 5) / 10;
}

static BOOL pdf_CreateCompatibleDC(PHYSDEV orig, PHYSDEV *dev)
{
    struct pdf_physdev *o = (struct pdf_physdev *)orig, *p = calloc(1, sizeof(*p));
    if (!p) return FALSE;
    p->dpi = o->dpi; p->w = o->w; p->h = o->h; p->wmm = o->wmm; p->hmm = o->hmm;
    push_dc_driver(dev, &p->dev, &pdf_funcs);
    return TRUE;
}
static BOOL pdf_CreateDC(PHYSDEV *dev, LPCWSTR device, LPCWSTR output, const DEVMODEW *devmode)
{
    struct pdf_physdev *p = calloc(1, sizeof(*p));
    if (!p) return FALSE;
    pdf_dev_setup(p, devmode);
    push_dc_driver(dev, &p->dev, &pdf_funcs);
    return TRUE;
}
static BOOL pdf_DeleteDC(PHYSDEV dev)
{
    free(dev);
    return TRUE;
}
static BOOL pdf_ResetDC(PHYSDEV dev, const DEVMODEW *devmode)
{
    pdf_dev_setup((struct pdf_physdev *)dev, devmode);
    return TRUE;
}
static INT pdf_GetDeviceCaps(PHYSDEV dev, INT cap)
{
    struct pdf_physdev *p = (struct pdf_physdev *)dev;
    switch (cap)
    {
    case DRIVERVERSION:   return 0x4000;
    case TECHNOLOGY:      return DT_RASPRINTER;
    case HORZSIZE:        return p->wmm;
    case VERTSIZE:        return p->hmm;
    case HORZRES:         return p->w;
    case VERTRES:         return p->h;
    case DESKTOPHORZRES:  return p->w;
    case DESKTOPVERTRES:  return p->h;
    case BITSPIXEL:       return 32;
    case PLANES:          return 1;
    case NUMCOLORS:       return -1;
    case NUMPENS:         return 10;
    case NUMBRUSHES:      return -1;
    case NUMFONTS:        return 0;
    case TEXTCAPS:        return TC_CR_ANY | TC_VA_ABLE;      /* no TC_RA_ABLE: outline fonts only */
    case RASTERCAPS:      return RC_BITBLT | RC_BITMAP64 | RC_GDI20_OUTPUT | RC_DIBTODEV | RC_STRETCHBLT | RC_STRETCHDIB | RC_DI_BITMAP;
    case ASPECTX:         return p->dpi;
    case ASPECTY:         return p->dpi;
    case ASPECTXY:        return (p->dpi * 1414) / 1000;
    case LOGPIXELSX:      return p->dpi;
    case LOGPIXELSY:      return p->dpi;
    case PHYSICALWIDTH:   return p->w;
    case PHYSICALHEIGHT:  return p->h;
    case PHYSICALOFFSETX: return 0;
    case PHYSICALOFFSETY: return 0;
    case SCALINGFACTORX:  return 0;
    case SCALINGFACTORY:  return 0;
    case SIZEPALETTE:     return 0;
    case NUMRESERVED:     return 0;
    case COLORRES:        return 24;
    default:
        dev = GET_NEXT_PHYSDEV(dev, pGetDeviceCaps);
        return dev->funcs->pGetDeviceCaps(dev, cap);
    }
}
static const struct gdi_dc_funcs pdf_funcs =
{
    .pCreateCompatibleDC = pdf_CreateCompatibleDC,
    .pCreateDC = pdf_CreateDC,
    .pDeleteDC = pdf_DeleteDC,
    .pGetDeviceCaps = pdf_GetDeviceCaps,
    .pResetDC = pdf_ResetDC,
    .priority = GDI_PRIORITY_GRAPHICS_DRV,
};

HDC __myos_pdf_open_dc(const WCHAR *device, const DEVMODEW *devmode, const WCHAR *output)
{
    UNICODE_STRING dev_str, out_str;
    if (device) { dev_str.Buffer = (WCHAR *)device; dev_str.Length = dev_str.MaximumLength = (USHORT)(wcslen(device) * sizeof(WCHAR)); }
    if (output) { out_str.Buffer = (WCHAR *)output; out_str.Length = out_str.MaximumLength = (USHORT)(wcslen(output) * sizeof(WCHAR)); }
    return NtGdiOpenDCW(device ? &dev_str : NULL, devmode, output ? &out_str : NULL,
                        WINE_GDI_DRIVER_VERSION, 0, (HANDLE)&pdf_funcs, NULL, NULL);
}
