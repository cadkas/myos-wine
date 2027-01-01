/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* present_place.h - where a picture the GPU has drawn (D3DKMTPresent) goes in a window's canvas.
 * myos_driver.c fills it in the program's thread and copies in any thread; dxghost.c keeps it in between. */
#ifndef MYOS_PRESENT_PLACE_H
#define MYOS_PRESENT_PLACE_H

struct myos_present_place
{
    HWND      hwnd;
    uint32_t *canvas;                    /* the canvas the place is meant for: another one = the window changed */
    int       stride, height;            /* its size, pixels */
    int       dst_x, dst_y;              /* the place in the canvas */
    int       src_x, src_y;              /* the part of the picture that is seen */
    int       w, h;
};

extern BOOL myos_dxg_present_place( HWND hwnd, int w, int h, int *pw, int *ph, struct myos_present_place *pl );
extern BOOL myos_dxg_present_copy( const struct myos_present_place *pl, const void *bits, UINT pitch_bytes );

/* a window of ours inside another process's window (Chrome's graphics process): the picture goes to the window manager as it is
 * (myos_layer.h) */
extern BOOL myos_layer_place( HWND hwnd, int w, int h );
extern BOOL myos_layer_own_place( HWND hwnd, int w, int h, int *pw, int *ph );
extern BOOL myos_layer_send( HWND hwnd, UINT section, UINT pitch, UINT token );
extern void myos_layer_wait( HWND hwnd, int keep );
extern int  myos_layer_returned( UINT *tokens, int max );

#endif
