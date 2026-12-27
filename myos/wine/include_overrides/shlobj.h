/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* shlobj.h — Minimal shell object stubs for Wine win32u on MyOS
 * Avoids pulling in the massive COM/OLE dependency chain from Wine's shlobj.h.
 */
#ifndef _SHLOBJ_H_
#define _SHLOBJ_H_

#include "windef.h"

/* Known folder IDs */
#define CSIDL_DESKTOP        0x0000
#define CSIDL_FONTS          0x0014
#define CSIDL_WINDOWS        0x0024
#define CSIDL_APPDATA        0x001a
#define CSIDL_LOCAL_APPDATA  0x001c

/* SHGetFolderPath flags */
#define SHGFP_TYPE_CURRENT   0
#define SHGFP_TYPE_DEFAULT   1

/* DROPFILES — drag/drop file list header */
typedef struct _DROPFILES {
    DWORD  pFiles;
    POINT  pt;
    BOOL   fNC;
    BOOL   fWide;
} DROPFILES, *LPDROPFILES;

/* OLE drop effects */
#ifndef DROPEFFECT_NONE
#define DROPEFFECT_NONE   0
#define DROPEFFECT_COPY   1
#define DROPEFFECT_MOVE   2
#define DROPEFFECT_LINK   4
#endif

#endif /* _SHLOBJ_H_ */
