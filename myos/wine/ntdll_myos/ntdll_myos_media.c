/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_media.c - sound and film files for Windows programs.
 *
 * Wine's winegstreamer.dll (DirectShow, the transforms of Media Foundation) and winedmo.dll
 * (the file sources of Media Foundation) keep their work in Unix libraries that stand on
 * GStreamer and FFmpeg.  Here both are answered by myosmedia.dll, a 64-bit library with one
 * table of functions for each, once for 64-bit and once for 32-bit callers (whose structures
 * have short pointers).  It is loaded the first time one of the two asks.
 */
#include "ntdll_myos_helpers.h"
#include <stddef.h>
#include <stdint.h>

extern void *RtlFindExportedRoutineByName(void *module, const char *name);
extern NTSTATUS __stdcall LdrLoadDll(const uint16_t *path, uint32_t *flags, const void *name, void **module);

/* the table for a module, 0 = it is neither of the two, or myosmedia.dll is not there */
const void *ntdll_media_unix_handle(void *module, int wow64)
{
    static void *library;
    static const uint16_t name[] = L"myosmedia.dll";
    struct { uint16_t length, room; const uint16_t *text; } us = { sizeof(name) - 2, sizeof(name), name };
    int films;

    if (!module) return NULL;
    if (RtlFindExportedRoutineByName(module, "winegstreamer_create_wm_sync_reader")) films = 1;
    else if (RtlFindExportedRoutineByName(module, "winedmo_demuxer_check")) films = 0;
    else return NULL;
    if (!library && (LdrLoadDll(NULL, NULL, &us, &library) || !library)) {
        library = NULL;
        myos_print("[NTDLL] no sound and film files: myosmedia.dll is missing\n");
        return NULL;
    }
    return RtlFindExportedRoutineByName(library, films ? wow64 ? "myosmedia_gstreamer32" : "myosmedia_gstreamer" : wow64 ? "myosmedia_dmo32" : "myosmedia_dmo");
}
