/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* svga_uapi.h - 3D through the display adapter of VMware's products and of VirtualBox (VMSVGA with "3D acceleration"): the operations from 0x100 on of the system call
 * myos_gpu_ctl(op, arg).  Kernel: drivers/vmsvga3d.c; users: Mesa's driver "svga" (build/mesa_svga), SVGATEST.EXE.
 *
 * A program makes memory objects (guest memory the adapter reads and writes), surfaces that lie in them, and contexts; then it hands over commands of the adapter (the numbers from
 * 1040 on of its public description).  The numbers a program gets are the adapter's own, so its commands are not rewritten: the kernel checks that every object named in them is the
 * program's.  Commands are worked off in the order they were handed over, those of all programs one after another; each hand-over gets a number ("fence").
 *
 * Plain C types, the same layout in 64- and 32-bit programs.  Results >= 0 are success, negative ones the GPU_E* of gpu_uapi.h. */
#ifndef SVGA_UAPI_H
#define SVGA_UAPI_H

#include <stdint.h>

enum {
    SVGA_OP_INFO        = 0x100,    /* svga_info_t *: GPU_ENODEV = no 3D in this machine */
    SVGA_OP_DEVCAPS     = 0x101,    /* svga_devcaps_t *: what the adapter can do, a list of 32-bit values */
    SVGA_OP_MEM_NEW     = 0x102,    /* svga_mem_t *: bytes in, id out: zero-filled */
    SVGA_OP_MEM_END     = 0x103,    /* id: the program needs it no longer (surfaces that lie in it keep it) */
    SVGA_OP_SURFACE_NEW = 0x104,    /* svga_surface_t *: id out */
    SVGA_OP_SURFACE_END = 0x105,    /* id */
    SVGA_OP_CONTEXT_NEW = 0x106,    /* 0; returns the id */
    SVGA_OP_CONTEXT_END = 0x107,    /* id */
    SVGA_OP_SUBMIT      = 0x108,    /* svga_submit_t * */
    SVGA_OP_WAIT        = 0x109,    /* svga_wait_t * */
    SVGA_OP_MEM_MAP     = 0x10a,    /* svga_mem_t *: id in, addr out: where it lies in the program (once; it stays there until its end) */
    /* for the window manager alone (drivers/vmsvga_screen.c): */
    SVGA_OP_PLANES      = 0x10b,    /* svga_planes_t *: from the next picture of the screen on these pictures of programs lie over it, copied there by the adapter */
    SVGA_OP_PICTURE     = 0x10c,    /* svga_picture_t *: what a program's picture is, and pixels of it */
    SVGA_OP_PARTS       = 0x10d,    /* svga_parts_t *: pixels of it by and by */
    /* for administrators: */
    SVGA_OP_PACE        = 0x10e     /* large pictures of the screen follow each other after so many microseconds at the earliest; 0 = as the driver thinks best.  For tests */
};

#define SVGA_NO_ID  0xffffffffu

typedef struct {
    uint32_t version;               /* 1 */
    uint32_t host;                  /* 1 VMware, 2 VirtualBox, 0 somebody else */
    uint32_t caps, caps2;           /* the adapter's registers of that name */
    uint32_t mem_max;               /* bytes of the largest memory object */
    uint32_t mem_kb;                /* what one program may hold in them, in KB */
    uint32_t submit_max;            /* bytes handed over at once */
    uint32_t devcaps;               /* how many values SVGA_OP_DEVCAPS gives */
    uint32_t pci_id;                /* device << 16 | vendor */
    uint32_t submits, sleeps, wakes, errors;    /* since the start of the system: hand-overs, waits that slept, interrupts, commands the adapter refused */
    uint32_t ring_next, ring_stop;  /* the older way to the adapter, by which it hears of changes of the picture: where the next command goes, how far the host has got */
    uint32_t reserved;
} svga_info_t;

typedef struct { uint64_t values; uint32_t count, got; } svga_devcaps_t;        /* values: user pointer to uint32_t[count] */

typedef struct { uint64_t bytes, addr; uint32_t id, pad; } svga_mem_t;

typedef struct {
    uint64_t flags;                 /* the 64 flags of a surface */
    uint32_t format, mips, samples, pattern, quality, filter;
    uint32_t w, h, d, layers, stride;
    uint32_t mem;                   /* the memory object it lies in, SVGA_NO_ID = a command says so later */
    uint32_t id, pad;               /* out */
} svga_surface_t;

typedef struct {
    uint64_t commands;              /* user pointer */
    uint32_t bytes, context;
    uint32_t flags;                 /* 0 */
    uint32_t fence;                 /* out: the number of this hand-over */
    uint32_t done;                  /* out: everything up to this number is finished */
    uint32_t bad_at;                /* out with GPU_EINVAL: here begins the command that was refused */
} svga_submit_t;

typedef struct {
    uint32_t fence;                 /* 0 = whatever this program has handed over */
    uint32_t timeout_ms;            /* 0 = only ask: GPU_ETIME = not yet */
    uint32_t done;                  /* out: everything up to this number is finished */
    uint32_t mem;                   /* not 0: until the adapter has done everything that names this memory object or a surface that lies in it (fence is not looked at) */
} svga_wait_t;

/* A picture of a program is a surface of its (format B8G8R8A8, one level, one layer). */
#define SVGA_PLANES 4
#define SVGA_PARTS  8
typedef struct { int32_t x, y, w, h; } svga_rect_t;
typedef struct {
    int32_t  pid;                   /* whose picture */
    uint32_t surface;
    int32_t  x, y;                  /* where its first pixel lies on the screen */
    uint32_t nparts, window;        /* (window: for the caller) */
    svga_rect_t seen;               /* the part of the surface that is the picture; where a part reaches beyond it, up to SVGA_FRAME pixels, its outer pixels go on */
    svga_rect_t part[SVGA_PARTS];   /* where it is seen (on the screen; no part lies over another one); the desktop's own picture is not shown there */
} svga_plane_t;
#define SVGA_FRAME 32
typedef struct { uint32_t n, pad; svga_plane_t plane[SVGA_PLANES]; } svga_planes_t;
/* The same for a real graphics card (drivers/card_planes.c): .surface = the section MyosDxgA_<surface> of the display driver's host the picture lies in, map = the window manager's
 * number of that mapping, pitch = bytes to a row.  No part reaches beyond the picture. */
#define SVGA_OP_CARD_PLANES 0x110u      /* card_planes_t *: negative = the window manager draws them itself */
typedef struct { svga_plane_t p; int32_t map; uint32_t pitch; } card_plane_t;
typedef struct { uint32_t n, pad; card_plane_t plane[SVGA_PLANES]; } card_planes_t;

typedef struct {
    uint64_t to;                    /* user pointer, w * h pixels in rows of pitch bytes; w == 0: only the question what it is */
    int32_t  pid;
    uint32_t surface;
    int32_t  x, y, w, h;
    uint32_t pitch;
    uint32_t width, height;         /* out: its size */
    uint32_t pad;
} svga_picture_t;

/* Several parts of a picture without waiting for them. */
#define SVGA_SOME 24
typedef struct {
    uint64_t to;                    /* user pointer: pixel x, y of the surface belongs to to + (y - y0) * pitch + (x - x0) * 4; 0 = they are not wanted any more */
    uint32_t pitch;
    int32_t  x0, y0;
    int32_t  pid;
    uint32_t surface;
    uint32_t ticket;                /* 0 = begin: out: their number.  With a number: 0 = they are there now, GPU_ETIME = not yet, else = there is no such */
    uint32_t n, pad;
    svga_rect_t part[SVGA_SOME];    /* (looked at when it begins) */
} svga_parts_t;

/* No system call: the OpenGL library asks __myos_picture() of win32u_myos.dll where its picture goes (wine/win32u_myos/myos_layer.h); 32-bit programs come through ntdll, with
 * SVGA_WINDOW as the number of the call. */
#define SVGA_WINDOW 0x200
enum { SVGA_WINDOW_PLACE = 1, SVGA_WINDOW_SEND, SVGA_WINDOW_WAIT };
typedef struct {
    uint32_t op, hwnd;
    int32_t  w, h;                  /* PLACE: a picture of this size is ready.  1 = the window manager takes it, and it is to have */
    int32_t  pw, ph;                /* ... this size (programs that are drawn at another scale) */
    uint32_t surface, token;        /* SEND: it is in this surface; the sender's name for it */
    uint32_t keep;                  /* WAIT: until the window manager has at most so many of this window's */
    uint32_t n, back[7];            /* ... and the names of those that came back (of all windows) */
} svga_window_t;

#endif
