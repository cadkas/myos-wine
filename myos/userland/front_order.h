/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* front_order.h - the order of the Windows programs' windows on the screen, in shared memory.
 *
 * The window manager (gui.dll in DESKTOP.EXE, wm.c front_order_tick) writes it whenever it changes: the front window first, only windows
 * that can be seen (not minimized, on the current virtual desktop).  WIN32SRV reads it (windows_note_front) for programs that ask for
 * the windows of all programs: EnumWindows, FindWindow and GetWindow go from the front to the back on Windows, and a browser that
 * believes its window lies behind another one stops drawing.  win32u looks here which window comes next when a program closes, hides or
 * minimizes the one in front (window.c activate_other_window); MyOS programs' windows are in the list for that. */
#ifndef FRONT_ORDER_H
#define FRONT_ORDER_H

#include <stdint.h>

#define FRONT_ORDER_SHM  "myos_front_order"
#define FRONT_ORDER_MAX  1000u
#define FRONT_ORDER_NATIVE 0x80000000u       /* | the window manager's number: a MyOS program's window */

typedef struct {
    volatile uint32_t seq;                   /* odd while it is being written */
    uint32_t wm_pid;
    uint32_t count;
    uint32_t windows[FRONT_ORDER_MAX];       /* HWND, or a MyOS program's */
} front_order_t;

#endif
