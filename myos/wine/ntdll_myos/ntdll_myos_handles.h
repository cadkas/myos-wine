/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_handles.h - the NT handle values ntdll gives programs (A4, 2026-11-24).
 *
 * Windows: every handle value is a multiple of 4, and the object manager ignores the two low bits
 * (OBJ_HANDLE_TAGBITS) - programs may use them as tags.  Cygwin's set_unit does
 * shared_info_state[MAX_CONS_DEV]++ one past the array, onto shared_info_mutex, and lives with it
 * because h + 1 still names the same mutex there.
 *
 * Step 1 (this header): every range ntdll alone interprets is a multiple of 4 and decodes with the
 * two low bits ignored:
 *   0x00040000 .. 0x00047FFC   sections (ids 0..4095): + (mapping id << 3), + 4 = read-only alias
 *   0x10000000 .. 0x1FFFFFFC   sections (ids >= 4096): + ((id - 4096) << 3), + 4 = read-only alias (33.5M ids)
 *   0x00048000 .. 0x0004BFFC   AFD sockets: + (slot << 2)
 *   0x0004C000 .. 0x0004FFFC   object-directory symbolic links: + (index << 2)
 *   0x00050000 .. 0x00053FFC   object directories: + (index << 2)
 *   0x00054000 .. 0x00057FFC   file-system directory handles (ntdll_myos_file.c): + (index << 2)
 *   0x00058000 .. 0x0005BFFC   job objects: sequential values, step 4
 *   0x0005C000 .. 0x0005FFFC   LPC / ALPC ports: + (slot << 2)
 *   0x00060000 .. 0x00063FFC   \Device\Nsi: + (n << 2)
 *   0x00064000 .. 0x00067FFC   D3DKMT shared resources (GFXSRV, userland/gfxsrv_proto.h)
 *   0x00068000 .. 0x00077FFC   window stations / desktops: WIN32SRV window-object numbers, + (n << 2)
 *                              (step 4; WSR_WINOBJ_HANDLE_BASE in userland/win32srv_proto.h)
 *   0x23000000 ..              debug objects, sequential, step 4
 *   0x26000000 / 0x27000000 / 0x28000000 / 0x2a000000 + (slot << 2)
 *                              keyed events / completion ports / wait completion packets / APC reserve
 *   0x30000000 .. 0x33FFFFFC   TM / TX / RM / EN, sequential, step 4
 *   0x7F000000 .. 0x7FFDFFFC   registry keys, sequential, step 4, starting over at the end
 *                              (values still open are skipped; ntdll_myos_registry.c)
 *   bit 31 (sign-extended)     WIN32SRV objects: server numbers from 0x1004, step 4 (ntdll masks
 *                              their tag bits in step 3)
 * Not yet (step 2, together with the kernel): kernel handle-table values (1..0x3FFF), the NT file
 * handles (0x4000 + fd) and the console / std pseudo handles (0xFFE8..0xFFF4) - the kernel decodes
 * those too (std handles of a new process, process parameters).
 * Every value stays below 2^31, so a 32-bit (WoW64) process sees the same numbers.
 */
#ifndef NTDLL_MYOS_HANDLES_H
#define NTDLL_MYOS_HANDLES_H

#include <stdint.h>

#define MYOS_NTH_SECTION_BASE     0x40000u
#define MYOS_NTH_SECTION_IDS      0x1000u
#define MYOS_NTH_SECTION_EXT_BASE 0x10000000u
#define MYOS_NTH_SECTION_EXT_IDS  0x02000000u /* 33,554,432 extended section ids: 0x10000000..0x1FFFFFFC */
#define MYOS_NTH_SECTION_MAX_IDS  (MYOS_NTH_SECTION_IDS + MYOS_NTH_SECTION_EXT_IDS)
#define MYOS_NTH_AFD_BASE       0x48000u
#define MYOS_NTH_AFD_SLOTS      0x1000u
#define MYOS_NTH_SYMLINK_BASE   0x4C000u
#define MYOS_NTH_SYMLINK_SLOTS  0x1000u
#define MYOS_NTH_OBJDIR_BASE    0x50000u
#define MYOS_NTH_OBJDIR_SLOTS   0x1000u
#define MYOS_NTH_FSDIR_BASE     0x54000u
#define MYOS_NTH_FSDIR_SLOTS    0x1000u
#define MYOS_NTH_JOB_BASE       0x58000u
#define MYOS_NTH_JOB_LAST       0x5BFFCu
#define MYOS_NTH_LPC_BASE       0x5C000u
#define MYOS_NTH_LPC_SLOTS      0x1000u
#define MYOS_NTH_NSI_BASE       0x60000u
#define MYOS_NTH_WINOBJ_BASE    0x68000u      /* = WSR_WINOBJ_HANDLE_BASE (A4 step 4) */
#define MYOS_NTH_WINOBJ_SLOTS   0x4000u       /* = WSR_WINOBJ_HANDLE_SLOTS */
#define MYOS_NTH_DEVFILE_BASE   0x78000u      /* files on devices of kernel drivers (ntdll_myos_device.c) */
#define MYOS_NTH_DEVFILE_SLOTS  0x400u
#define MYOS_NTH_DEVOBJ_BASE    0x79000u      /* driver process: its own device objects, for their name (ObOpenObjectByPointer) */
#define MYOS_NTH_DEVOBJ_SLOTS   0x40u
#define MYOS_NTH_NTSYS_BASE     0x7C000u      /* EventPair / WorkerFactory / Partition / Profile / Activity handles (ntdll_myos_syscalls.c) */
#define MYOS_NTH_NTSYS_SLOTS    0x1000u
#define MYOS_NTH_BIG_STRIDE     0x01000000u   /* the windows of the 0x2x000000 / 0x3x000000 ranges */

/* The name under which a symbolic link of the object namespace is published to other processes.
 * \??\X, \DosDevices\X and \GLOBAL??\X are one directory on Windows and names there compare
 * without case (a device interface link is created with a lower-case class GUID and opened with
 * an upper-case one): they become \DOSDEVICES\<X in upper case>.  Other paths stay as they are
 * (Cygwin lists and parses names below \BaseNamedObjects).  Returns 0 when it does not fit. */
static inline int myos_objlink_canon(const char *path, char *out, int cap)
{
    static const char *const pres[3] = { "\\??\\", "\\DOSDEVICES\\", "\\GLOBAL??\\" };
    static const char canon[] = "\\DOSDEVICES\\";
    int k, i, n;
    for (k = 0; k < 3; k++) {
        for (i = 0; pres[k][i]; i++) {
            char c = path[i];
            if (c >= 'a' && c <= 'z') c -= 32;
            if (c != pres[k][i]) break;
        }
        if (pres[k][i]) continue;
        for (n = 0; canon[n]; n++) { if (n >= cap - 1) return 0; out[n] = canon[n]; }
        for (; path[i]; i++, n++) {
            char c = path[i];
            if (n >= cap - 1) return 0;
            out[n] = (c >= 'a' && c <= 'z') ? c - 32 : c;
        }
        out[n] = 0;
        return 1;
    }
    for (n = 0; path[n]; n++) { if (n >= cap - 1) return 0; out[n] = path[n]; }
    out[n] = 0;
    return 1;
}

/* base + (index << 2) */
static inline void *myos_nth_make(uintptr_t base, uint32_t index)
{
    return (void *)(base + ((uintptr_t)index << 2));
}

/* the index of h in [base, base + slots * 4), the two low bits ignored; -1 = not in the range */
static inline int myos_nth_index(const void *h, uintptr_t base, uint32_t slots)
{
    uintptr_t v = (uintptr_t)h;
    if (v < base || v - base >= ((uintptr_t)slots << 2)) return -1;
    return (int)((v - base) >> 2);
}

/* sequential values: the next one, step 4 */
static inline uintptr_t myos_nth_take(uintptr_t *next)
{
    uintptr_t v = *next;
    *next = v + 4;
    return v;
}

/* h with the two tag bits cleared: positive values and WIN32SRV client handles (bit 31, sign-extended:
 * <= -0x10000); the pseudo handles -1 (process), -2 (thread), -3..-6 (tokens) stay as they are */
static inline void *myos_nth_canon(const void *h)
{
    intptr_t v = (intptr_t)h;
    return (v > 0 || v <= -0x10000) ? (void *)(uintptr_t)(v & ~(intptr_t)3) : (void *)h;
}

/* sections: id < 0x1000 -> 0x40000 + (id << 3); id >= 0x1000 -> 0x10000000 + ((id - 0x1000) << 3); + 4 = read-only alias */
static inline void *myos_nth_section(int id, int readonly)
{
    uintptr_t ro = readonly ? 4u : 0u;
    if ((uint32_t)id < MYOS_NTH_SECTION_IDS)
        return (void *)(MYOS_NTH_SECTION_BASE + ((uintptr_t)(uint32_t)id << 3) + ro);
    return (void *)(MYOS_NTH_SECTION_EXT_BASE + (((uintptr_t)(uint32_t)id - MYOS_NTH_SECTION_IDS) << 3) + ro);
}

static inline int myos_nth_section_id(const void *h)
{
    uintptr_t v = (uintptr_t)h;
    if (v >= MYOS_NTH_SECTION_BASE && v - MYOS_NTH_SECTION_BASE < ((uintptr_t)MYOS_NTH_SECTION_IDS << 3))
        return (int)((v - MYOS_NTH_SECTION_BASE) >> 3);
    if (v >= MYOS_NTH_SECTION_EXT_BASE && v - MYOS_NTH_SECTION_EXT_BASE < ((uintptr_t)MYOS_NTH_SECTION_EXT_IDS << 3))
        return (int)(MYOS_NTH_SECTION_IDS + ((v - MYOS_NTH_SECTION_EXT_BASE) >> 3));
    return -1;
}

static inline int myos_nth_section_readonly(const void *h)
{
    return myos_nth_section_id(h) >= 0 && (((uintptr_t)h) & 4u) != 0;
}

/* ---- A4 step 2: kernel handles, NT file handles, console pseudo handles ----
 * The kernel numbers its handle table like Windows: value = index << 2, the low bits ignored.  ntdll's
 * file and console values follow the same rule, NT value = compact << 2, where "compact" is the old
 * numbering the kernel still uses inside (std handles of a new process are packed compact):
 *   kernel handle-table values  0x00004 .. 0x0FFFC   (compact 1 .. 0x3FFF = table index)
 *   NT file handles             0x10000 .. 0x3BFFC   (compact 0x4000 + fd, fd < 0xB000)
 *   pseudo-console handles      0x3F400 / 0x3F800 + (n << 2)   (compact 0xFD00 / 0xFE00 + n)
 *   NUL, std pipes, console     0x3FF80 (NUL), 0x3FFA0/A4/A8 (std pipes), 0x3FFC0/C4/C8 (in/out/err),
 *                               0x3FFCC (pipe device); 0x3FF00 (console reference), 0x3FF04 (connection)
 *   raw-id handles              0x08000000 + (id << 2)   (a thread / process id when the kernel table was full)
 */
#define MYOS_NTH_KERNEL_END     0x10000u
/* The console reference = ConsoleHandle of the process parameters.  On Windows it is one of the first handles of a process, so
 * every console handle opened later has a larger value, and programs rely on it: Bun (Claude Code) opens CONIN$ and duplicates the
 * handle until it is not below ConsoleHandle.  With 0x3FFD0, above the console's own handles, whose duplicates are the same value,
 * it did that for ever and filled the memory (2026-12-23).  0x3FFD0 is still understood: an older kernel hands it out. */
#define MYOS_NTH_CONSOLE_REF    (0xFFC0 << 2)
#define MYOS_NTH_IS_CONSOLE_REF(v) ((v) == MYOS_NTH_CONSOLE_REF || (v) == (0xFFF4 << 2))
/* kernelbase's connection to its console: closing it is what FreeConsole does */
#define MYOS_NTH_CONSOLE_CONN   (0xFFC1 << 2)
#define MYOS_NTH_FILE_BASE      0x10000u
#define MYOS_NTH_FILE_FDS       0xB000u
#define MYOS_NTH_RAWID_BASE     0x08000000u
#define MYOS_NTH_RAWID_SLOTS    0x02000000u

static inline void *myos_nth_rawid(int id)
{
    return myos_nth_make(MYOS_NTH_RAWID_BASE, (uint32_t)id);
}

static inline int myos_nth_rawid_id(const void *h)
{
    return myos_nth_index(h, MYOS_NTH_RAWID_BASE, MYOS_NTH_RAWID_SLOTS);
}

/* a window-station / desktop handle (WIN32SRV window object, A4 step 4): its index, -1 = no such value */
static inline int myos_nth_winobj_index(const void *h)
{
    return myos_nth_index(h, MYOS_NTH_WINOBJ_BASE, MYOS_NTH_WINOBJ_SLOTS);
}

/* a value of the kernel handle table (step 2: tag bits are the kernel's business) */
static inline int myos_nth_is_kernel(const void *h)
{
    intptr_t v = (intptr_t)h;
    return v > 0 && (uintptr_t)v < MYOS_NTH_KERNEL_END;
}

#endif /* NTDLL_MYOS_HANDLES_H */
