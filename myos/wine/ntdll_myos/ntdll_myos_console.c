/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_console.c — Console device driver IOCTLs for Wine compatibility
 *
 * Wine's kernelbase/console.c opens \Device\ConDrv\* and sends IOCTLs via
 * NtDeviceIoControlFile. We implement the IOCTLs directly here, mapping
 * them to MyOS keyboard/display syscalls.
 *
 * Console handles use a special range (0xFFF0-0xFFFF) to distinguish
 * them from regular file handles.
 */

#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_win32srv.h"
#include "dll_debug.h"

/* ============================================================================
 * Console handle constants
 * ============================================================================ */
/* NT value = the old number << 2 (A4 step 2, ntdll_myos_handles.h) */
#define CONSOLE_HANDLE_INPUT   (0xFFF0 << 2)
#define CONSOLE_HANDLE_OUTPUT  (0xFFF1 << 2)
#define CONSOLE_HANDLE_ERROR   (0xFFF2 << 2)
#define CONSOLE_HANDLE_REF     MYOS_NTH_CONSOLE_REF   /* console reference/connection/server (0xFFF3 = pipe device) */

/* The std handles of a program whose output goes into a pipe or a file (REMOTE, a pipeline,
 * "> file"; 2026-11-23): a pipe, not the console, as on Windows.  With the console handles
 * 0xFFF1/0xFFF2 there, GetFileType said "character device" and GetConsoleScreenBufferInfo
 * succeeded: Git for Windows took stdout for a terminal (pager "cannot spawn less", colours in
 * redirected output) and the UCRT's isatty() said yes for every redirected stream.  CONOUT$ stays
 * the console (0xFFF1): PowerShell's ConsoleHost asks it for the screen buffer even when its output
 * is redirected (failing that left its output empty).  env.c's init_user_process_params puts these
 * values into the process parameters (ntdll_console_redirect_std); 0xFFE0 is the NUL device. */
#define CONSOLE_STD_PIPE_IN    (0xFFE8 << 2)   /* a redirected stdin (stage 2: raw bulk reads, see console_read) */
#define CONSOLE_STD_PIPE_OUT   (0xFFE9 << 2)
#define CONSOLE_STD_PIPE_ERR   (0xFFEA << 2)

/* pseudo consoles (see "pseudo consoles" below): server and reference handles */
#define CON_PTY_MAX     32
#define CON_PTY_SERVER  (0xFE00 << 2)   /* + (n << 2), A4 step 2 */
#define CON_PTY_REF     (0xFD00 << 2)

/* Check if a handle is a console handle (the redirected std pipes included: they share the
 * console's pseudo-handle lifetime - closing is a no-op, a duplicate is the same value) */
int console_is_handle(HANDLE h) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "console_is_handle"); DBG_ARG_HEX("h", h); DBG_END_ARGS();
    intptr_t v = (intptr_t)h;
    return (v >= CONSOLE_HANDLE_INPUT && v <= CONSOLE_HANDLE_ERROR) || MYOS_NTH_IS_CONSOLE_REF(v) || v == MYOS_NTH_CONSOLE_CONN ||
           v == CONSOLE_STD_PIPE_IN || v == CONSOLE_STD_PIPE_OUT || v == CONSOLE_STD_PIPE_ERR ||
           (v >= CON_PTY_SERVER && v < CON_PTY_SERVER + (CON_PTY_MAX << 2)) || (v >= CON_PTY_REF && v < CON_PTY_REF + (CON_PTY_MAX << 2));
}

/* a redirected stdin/stdout/stderr (see CONSOLE_STD_PIPE_OUT) */
int console_is_std_pipe(HANDLE h) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    intptr_t v = (intptr_t)h;
    return v == CONSOLE_STD_PIPE_IN || v == CONSOLE_STD_PIPE_OUT || v == CONSOLE_STD_PIPE_ERR;
}

/* ---- the redirected stdin pipe (stage 2, 2026-11-23) ----
 * Reads go through myos_stdin_read in bulk, binary-safe (before: one myos_getkey per byte with line
 * editing - control bytes dropped, ESC sequences swallowed, NUL taken for EOF).  EOF is
 * STATUS_PIPE_BROKEN like a pipe whose writer closed (the CRTs, Python and libuv read it as EOF).
 * libuv (Node) opens a FILE_TYPE_PIPE stdin with uv_pipe_open and reads it with a zero-byte ReadFile
 * that blocks until data is there, PeekNamedPipe and a ReadFile of what is waiting; uv_read_stop
 * interrupts the blocked zero-byte read with CancelSynchronousIo and spins until it returns - so a
 * zero-byte read is a polling loop that honours a cancel request for its thread. */
#ifndef STATUS_PIPE_EMPTY
#define STATUS_PIPE_EMPTY ((NTSTATUS)0xC00000D9L)
#endif
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#endif
static volatile LONG std_in_nonblock;                  /* SetNamedPipeHandleState(PIPE_NOWAIT) */
#define STD_IN_CANCEL_SLOTS 16
static volatile LONG std_in_cancel_tid[STD_IN_CANCEL_SLOTS];

/* NtCancelSynchronousIoFile for thread tid: a zero-byte read of the stdin pipe it is in returns
 * STATUS_CANCELLED (returns 1 when such a read was waiting) */
int console_std_pipe_cancel_thread(DWORD tid)
{
    for (int i = 0; i < STD_IN_CANCEL_SLOTS; i++)
        if (std_in_cancel_tid[i] == (LONG)tid) {
            std_in_cancel_tid[i] = -(LONG)tid;          /* negative = cancel requested */
            return 1;
        }
    return 0;
}

static int std_in_wait_slot_take(DWORD tid)
{
    for (int i = 0; i < STD_IN_CANCEL_SLOTS; i++)
        if (__sync_bool_compare_and_swap(&std_in_cancel_tid[i], 0, (LONG)tid)) return i;
    return -1;
}

/* NtReadFile on the stdin pipe */
static NTSTATUS std_in_read(PVOID Buffer, ULONG Length, PIO_STATUS_BLOCK io)
{
    extern NTSTATUS __stdcall NtDelayExecution(UCHAR, PLARGE_INTEGER);
    int n;
    if (Length == 0 || std_in_nonblock) {
        DWORD tid = (DWORD)myos_thread_self();
        int slot = Length == 0 ? std_in_wait_slot_take(tid) : -1;
        NTSTATUS st;
        for (;;) {
            int a = myos_stdin_read(0, 0);
            if (a == -1) { st = STATUS_INVALID_HANDLE; break; }
            if (a == -2) { st = STATUS_PIPE_BROKEN; break; }
            if (a > 0) {
                if (Length == 0) { st = STATUS_SUCCESS; break; }
                goto take;                              /* non-blocking read with data */
            }
            if (std_in_nonblock) { st = STATUS_PIPE_EMPTY; break; }
            if (slot >= 0 && std_in_cancel_tid[slot] == -(LONG)tid) { st = STATUS_CANCELLED; break; }
            {
                LARGE_INTEGER d; d.QuadPart = -20000;   /* 2 ms */
                NtDelayExecution(FALSE, &d);
            }
        }
        if (slot >= 0) std_in_cancel_tid[slot] = 0;
        if (io) { io->Status = st; io->Information = 0; }
        return st;
    }
take:
    n = myos_stdin_read(Buffer, Length);
    if (n < 0) { if (io) { io->Status = STATUS_INVALID_HANDLE; io->Information = 0; } return STATUS_INVALID_HANDLE; }
    if (n == 0) { if (io) { io->Status = STATUS_PIPE_BROKEN; io->Information = 0; } return STATUS_PIPE_BROKEN; }
    if (io) { io->Status = STATUS_SUCCESS; io->Information = (ULONG_PTR)n; }
    return STATUS_SUCCESS;
}

/* NtSetInformationFile(FilePipeInformation) on the stdin pipe: completion mode 1 = PIPE_NOWAIT */
void console_std_pipe_set_mode(HANDLE h, ULONG read_mode, ULONG completion_mode)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    (void)read_mode;
    if ((intptr_t)h == CONSOLE_STD_PIPE_IN) std_in_nonblock = completion_mode == 1;
}

/* NtFsControlFile on a std pipe: FSCTL_PIPE_PEEK (0x11400C) on stdin = PeekNamedPipe: the bytes
 * waiting (the first 256 copied when there is room); EOF = STATUS_PIPE_BROKEN */
NTSTATUS console_std_pipe_fsctl(HANDLE h, PIO_STATUS_BLOCK io, ULONG code, PVOID out, ULONG outlen)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    if (code != 0x11400C || (intptr_t)h != CONSOLE_STD_PIPE_IN) {
        if (io) { io->Status = STATUS_INVALID_DEVICE_REQUEST; io->Information = 0; }
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    if (!out || outlen < 16) return STATUS_BUFFER_TOO_SMALL;
    int a = myos_stdin_read(0, 0);
    if (a == -2) { if (io) { io->Status = STATUS_PIPE_BROKEN; io->Information = 0; } return STATUS_PIPE_BROKEN; }
    if (a < 0) { if (io) { io->Status = STATUS_INVALID_HANDLE; io->Information = 0; } return STATUS_INVALID_HANDLE; }
    {
        ULONG *p = (ULONG *)out, copy = 0;
        p[0] = 3;                                       /* NamedPipeState: FILE_PIPE_CONNECTED_STATE */
        p[1] = (ULONG)a;                                /* ReadDataAvailable */
        p[2] = 0;                                       /* NumberOfMessages (byte pipe) */
        p[3] = 0;                                       /* MessageLength */
        if (a > 0 && outlen > 16) {
            ULONG room = outlen - 16;
            if (room > 256) room = 256;
            int got = myos_console_peek((char *)out + 16, (int)room);
            copy = got > 0 ? (ULONG)got : 0;
        }
        if (io) { io->Status = STATUS_SUCCESS; io->Information = 16 + copy; }
        return copy < (ULONG)a && outlen - 16 <= copy ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }
}

/* init_user_process_params (env.c): std handles the kernel set to the console while that stream
 * goes into a pipe or a file become the pipe handles above.  A pseudo console is a console.
 * MYOS_STD_PIPES=0 in the environment keeps the console handles (to compare / fall back). */
extern int _snprintf(char *buf, size_t n, const char *fmt, ...);
void ntdll_console_redirect_std(HANDLE *in, HANDLE *out, HANDLE *err)
{
    int r = myos_stdio_redirected();
    const char *sw = myos_getenv("MYOS_STD_PIPES");
    const char *tr = myos_getenv("MYOS_STD_TRACE");
    HANDLE i0 = in ? *in : 0, o0 = out ? *out : 0, e0 = err ? *err : 0;
    int off = sw && sw[0] == '0';

    if ((r & 2) && !(r & 8) && !off) {
        if (out && (intptr_t)*out == CONSOLE_HANDLE_OUTPUT) *out = (HANDLE)(intptr_t)CONSOLE_STD_PIPE_OUT;
        if (err && (intptr_t)*err == CONSOLE_HANDLE_ERROR) *err = (HANDLE)(intptr_t)CONSOLE_STD_PIPE_ERR;
    }
    /* bit 4: stderr has a pipe of its own (cmd's "2> f", or "> f" with stderr shown on the console by
     * the shell) - also when stdout stays the console (GUI terminal) */
    if ((r & 16) && !off && err && (intptr_t)*err == CONSOLE_HANDLE_ERROR)
        *err = (HANDLE)(intptr_t)CONSOLE_STD_PIPE_ERR;
    /* bit 0: stdin is a plain pipe (a pseudo console's input is typed text: no bit 0) */
    if ((r & 1) && !off && in && (intptr_t)*in == CONSOLE_HANDLE_INPUT && myos_stdin_read(0, 0) != -1)
        *in = (HANDLE)(intptr_t)CONSOLE_STD_PIPE_IN;
    if (tr && tr[0] == '1') {           /* MYOS_STD_TRACE=1: what every Wine process got (serial log) */
        char line[200];
        _snprintf(line, sizeof(line), "[STD-PIPES] pid %d redirected 0x%x in %p -> %p out %p -> %p err %p -> %p\n",
                  (int)myos_get_pid(), r, i0, in ? *in : 0, o0, out ? *out : 0, e0, err ? *err : 0);
        myos_print(line);
    }
}

/* NtQueryInformationFile / NtSetInformationFile on a redirected std pipe: what libuv (Node's
 * uv_pipe_open: FileAccessInformation, SetNamedPipeHandleState, FileModeInformation) and Cygwin
 * (fhandler_pipe: FilePipeLocalInformation) ask of a pipe.  A byte pipe, synchronous I/O, the
 * write end, connected, 64 KB quota (the kernel pipe buffer). */
NTSTATUS console_std_pipe_query(HANDLE h, PIO_STATUS_BLOCK io, PVOID info, ULONG len, ULONG cls)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    ULONG need = 0;
    switch (cls) {
    case 5:  need = 24; break;                      /* FileStandardInformation */
    case 8:  need = 4; break;                       /* FileAccessInformation */
    case 9:  need = 4 + 64 * sizeof(WCHAR); break;  /* FileNameInformation (checked below) */
    case 16: need = 4; break;                       /* FileModeInformation */
    case 18: need = 104; break;                     /* FileAllInformation (libuv's fstat: fs.readFileSync(0)) */
    case 23: need = 8; break;                       /* FilePipeInformation */
    case 24: need = 40; break;                      /* FilePipeLocalInformation */
    default:
        return STATUS_INVALID_PARAMETER;            /* positions, sizes of a file: not for a pipe */
    }
    if (cls != 9 && (!info || len < need)) return STATUS_INFO_LENGTH_MISMATCH;
    switch (cls) {
    case 5:
        memset(info, 0, 24);
        *(ULONG *)((char *)info + 16) = 1;          /* NumberOfLinks */
        break;
    case 8:                                         /* stdin: the read end, stdout/stderr: the write end */
        *(ULONG *)info = (intptr_t)h == CONSOLE_STD_PIPE_IN ? 0x120089 | 0x100 /* FILE_GENERIC_READ | FILE_WRITE_ATTRIBUTES */
                                                            : 0x120116 | 0x80;  /* FILE_GENERIC_WRITE | FILE_READ_ATTRIBUTES */
        break;
    case 18: {                                      /* Basic 40, Standard 24, Internal 8, Ea 4, Access 4, Position 8,
                                                     * Mode 4, Alignment 4, Name 4 + 0 characters */
        unsigned char *b = (unsigned char *)info;
        memset(b, 0, 104);
        *(ULONG *)(b + 32) = 0x80;                  /* FileAttributes: FILE_ATTRIBUTE_NORMAL */
        *(ULONG *)(b + 56) = 1;                     /* Standard.NumberOfLinks */
        *(ULONG *)(b + 76) = (intptr_t)h == CONSOLE_STD_PIPE_IN ? 0x120089 | 0x100 : 0x120116 | 0x80;   /* Access */
        *(ULONG *)(b + 88) = 0x20;                  /* Mode: FILE_SYNCHRONOUS_IO_NONALERT */
        need = 104;
        break;
    }
    case 16:
        *(ULONG *)info = 0x20;                      /* FILE_SYNCHRONOUS_IO_NONALERT */
        break;
    case 23:
        ((ULONG *)info)[0] = 0;                     /* FILE_PIPE_BYTE_STREAM_MODE */
        ((ULONG *)info)[1] = 0;                     /* FILE_PIPE_QUEUE_OPERATION */
        break;
    case 24: {
        ULONG *p = (ULONG *)info;
        memset(info, 0, 40);
        p[0] = 0;                                   /* NamedPipeType: byte stream */
        p[1] = 0;                                   /* NamedPipeConfiguration: inbound (CreatePipe) */
        p[2] = 1;                                   /* MaximumInstances */
        p[3] = 1;                                   /* CurrentInstances */
        p[4] = 0x10000;                             /* InboundQuota */
        p[5] = 0;                                   /* ReadDataAvailable */
        p[6] = 0x10000;                             /* OutboundQuota */
        p[7] = 0x10000;                             /* WriteQuotaAvailable */
        p[8] = 3;                                   /* NamedPipeState: FILE_PIPE_CONNECTED_STATE */
        p[9] = 0;                                   /* NamedPipeEnd: FILE_PIPE_CLIENT_END */
        if ((intptr_t)h == CONSOLE_STD_PIPE_IN) {   /* the read end: what waits, server end */
            int a = myos_stdin_read(0, 0);
            p[5] = a > 0 ? (ULONG)a : 0;
            p[7] = 0;
            p[8] = a == -2 ? 4 /* FILE_PIPE_CLOSING_STATE */ : 3;
            p[9] = 1;                               /* FILE_PIPE_SERVER_END */
        }
        break;
    }
    case 9: {                                       /* "\Win32Pipes.MyOS.<pid>.<1|2>" - no MSYS pty name */
        char nm[48]; WCHAR *w = (WCHAR *)((char *)info + 4);
        int n = 0, k;
        const char *p = "\\Win32Pipes.MyOS.";
        unsigned v = (unsigned)myos_get_pid(), d = 1000000000u;
        while (*p) nm[n++] = *p++;
        while (d > 1 && v / d == 0) d /= 10;
        for (; d; d /= 10) nm[n++] = (char)('0' + (v / d) % 10);
        nm[n++] = '.';
        nm[n++] = (intptr_t)h == CONSOLE_STD_PIPE_ERR ? '2' : (intptr_t)h == CONSOLE_STD_PIPE_IN ? '0' : '1';
        if (!info || len < 4 + sizeof(WCHAR)) return STATUS_INFO_LENGTH_MISMATCH;
        *(ULONG *)info = (ULONG)n * sizeof(WCHAR);
        for (k = 0; k < n && 4 + (ULONG)(k + 1) * sizeof(WCHAR) <= len; k++) w[k] = (WCHAR)(unsigned char)nm[k];
        if (k < n) { if (io) { io->Status = STATUS_BUFFER_OVERFLOW; io->Information = len; } return STATUS_BUFFER_OVERFLOW; }
        need = 4 + (ULONG)n * sizeof(WCHAR);
        break;
    }
    }
    if (io) { io->Status = STATUS_SUCCESS; io->Information = need; }
    return STATUS_SUCCESS;
}

/* NtQueryObject(ObjectNameInformation): the name a pipe of NPFS has */
int console_std_pipe_name(HANDLE h, WCHAR *out, int cap)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    const char *p = "\\Device\\NamedPipe\\Win32Pipes.MyOS.";
    unsigned v = (unsigned)myos_get_pid(), d = 1000000000u;
    int n = 0;
    if (!console_is_std_pipe(h) || cap < 64) return -1;
    while (*p) out[n++] = (WCHAR)*p++;
    while (d > 1 && v / d == 0) d /= 10;
    for (; d; d /= 10) out[n++] = (WCHAR)('0' + (v / d) % 10);
    out[n++] = '.';
    out[n++] = (intptr_t)h == CONSOLE_STD_PIPE_ERR ? '2' : (intptr_t)h == CONSOLE_STD_PIPE_IN ? '0' : '1';
    out[n] = 0;
    return n;
}

int console_is_input(HANDLE h) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "console_is_input"); DBG_ARG_HEX("h", h); DBG_END_ARGS();
    return (intptr_t)h == CONSOLE_HANDLE_INPUT;
}

int console_is_output(HANDLE h) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "console_is_output"); DBG_ARG_HEX("h", h); DBG_END_ARGS();
    intptr_t v = (intptr_t)h;
    return (v == CONSOLE_HANDLE_OUTPUT || v == CONSOLE_HANDLE_ERROR);
}

/* ============================================================================
 * IOCTL code definitions (must match wine/condrv.h CTL_CODE calculations)
 *
 * CTL_CODE(DeviceType, Function, Method, Access) =
 *   (DeviceType << 16) | (Access << 14) | (Function << 2) | Method
 *
 * FILE_DEVICE_CONSOLE = 0x50, METHOD_BUFFERED = 0
 * FILE_READ_ACCESS = 1, FILE_WRITE_ACCESS = 2, FILE_ANY_ACCESS = 0
 * ============================================================================ */
#define CONDRV_CTL(func, access) \
    ((0x50 << 16) | ((access) << 14) | ((func) << 2) | 0)

/* Common (0-2) */
#define MY_IOCTL_GET_MODE           CONDRV_CTL(0, 1)   /* 0x00504000 */
#define MY_IOCTL_SET_MODE           CONDRV_CTL(1, 2)   /* 0x00508004 */
#define MY_IOCTL_IS_UNIX            CONDRV_CTL(2, 0)   /* 0x00500008 */

/* Input (10-25) */
#define MY_IOCTL_READ_CONSOLE       CONDRV_CTL(10, 1)  /* 0x00504028 */
#define MY_IOCTL_READ_FILE          CONDRV_CTL(11, 1)  /* 0x0050402C */
#define MY_IOCTL_READ_INPUT         CONDRV_CTL(12, 1)  /* 0x00504030 */
#define MY_IOCTL_WRITE_INPUT        CONDRV_CTL(13, 2)  /* 0x00508034 */
#define MY_IOCTL_PEEK               CONDRV_CTL(14, 1)  /* 0x00504038 */
#define MY_IOCTL_GET_INPUT_INFO     CONDRV_CTL(15, 1)  /* 0x0050403C */
#define MY_IOCTL_SET_INPUT_INFO     CONDRV_CTL(16, 2)  /* 0x00508040 */
#define MY_IOCTL_GET_TITLE          CONDRV_CTL(17, 1)  /* 0x00504044 */
#define MY_IOCTL_SET_TITLE          CONDRV_CTL(18, 2)  /* 0x00508048 */
#define MY_IOCTL_CTRL_EVENT         CONDRV_CTL(19, 0)  /* 0x0050004C */
#define MY_IOCTL_BEEP               CONDRV_CTL(20, 0)  /* 0x00500050 */
#define MY_IOCTL_FLUSH              CONDRV_CTL(21, 0)  /* 0x00500054 */
#define MY_IOCTL_GET_WINDOW         CONDRV_CTL(22, 0)  /* 0x00500058 */
#define MY_IOCTL_GET_PROCESS_LIST   CONDRV_CTL(23, 0)  /* 0x0050005C */
#define MY_IOCTL_READ_CONSOLE_CTRL  CONDRV_CTL(24, 1)  /* 0x00504060 */
#define MY_IOCTL_GET_INPUT_COUNT    CONDRV_CTL(25, 1)  /* 0x00504064 */

/* Output (30-38) */
#define MY_IOCTL_WRITE_CONSOLE      CONDRV_CTL(30, 2)  /* 0x00508078 */
#define MY_IOCTL_WRITE_FILE         CONDRV_CTL(31, 2)  /* 0x0050807C */
#define MY_IOCTL_READ_OUTPUT        CONDRV_CTL(32, 1)  /* 0x00504080 */
#define MY_IOCTL_WRITE_OUTPUT       CONDRV_CTL(33, 2)  /* 0x00508084 */
#define MY_IOCTL_GET_OUTPUT_INFO    CONDRV_CTL(34, 1)  /* 0x00504088 */
#define MY_IOCTL_SET_OUTPUT_INFO    CONDRV_CTL(35, 2)  /* 0x0050808C */
#define MY_IOCTL_ACTIVATE           CONDRV_CTL(36, 2)  /* 0x00508090 */
#define MY_IOCTL_FILL_OUTPUT        CONDRV_CTL(37, 2)  /* 0x00508094 */
#define MY_IOCTL_SCROLL             CONDRV_CTL(38, 2)  /* 0x00508098 */

/* Connection (51+) */
#define MY_IOCTL_BIND_PID           CONDRV_CTL(51, 0)  /* 0x005000CC */

/* ============================================================================
 * Console state (2026-11-22: the console of a Windows program is the GUI terminal window -
 * VT sequences, UTF-8, keys as VT sequences - or the text console; see TERMINAL.EXE)
 * ============================================================================ */
static ULONG console_input_mode = 0x1F7;  /* ENABLE_PROCESSED_INPUT | ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ... */
static ULONG console_output_mode = 0x03;  /* ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT */
static ULONG console_input_cp = 437;
static ULONG console_output_cp = 437;
static short console_attr = 0x07;         /* light grey on black */
static short console_cursor_size = 25, console_cursor_visible = 1;
static WCHAR console_title[256] = { 'M','y','O','S',' ','C','o','n','s','o','l','e',0 };
static unsigned console_title_len = 12;
static int console_last_cols, console_last_rows;   /* WINDOW_BUFFER_SIZE_EVENT when they change */
static int con_none;                      /* this process has no console (see "which console a process has") */
static int con_number;                    /* counts the consoles it has had */
static int con_left;                      /* ... has left one that others still use: its old handles go on being console handles by name */
int console_is_none(void) { return con_none; }
int console_is_dead(void) { return con_none && !con_left; }

#define CON_IN_VT      0x0200             /* ENABLE_VIRTUAL_TERMINAL_INPUT */
#define CON_IN_WINDOW  0x0008             /* ENABLE_WINDOW_INPUT */
#define CON_IN_LINE    0x0002
#define CON_IN_ECHO    0x0004
#define CON_OUT_VT     0x0004             /* ENABLE_VIRTUAL_TERMINAL_PROCESSING */
#define CON_OUT_PLAIN_LF 0x0008           /* DISABLE_NEWLINE_AUTO_RETURN */

/* where output goes (myos_stdio_redirected): bit 2 = the GUI terminal (VT, UTF-8), bit 1 = a pipe
 * or file, neither = the text console */
static int con_redir(void) { return myos_stdio_redirected(); }
/* myos_getkey's 0: the end of a piped input, or of a pseudo console whose host is gone - its input
 * pipe has no writer any more (VS Code's pty host died: cmd.exe spun on myos_getkey for 45 minutes).
 * A NUL typed into a live pseudo console still has a writer; myos_stdin_read(0, 0) tells them apart.
 * The end of a pseudo console stays (con_pty_gone): every later read fails with STATUS_PIPE_BROKEN,
 * like a console whose connection broke on Windows. */
static int con_pty_gone;
static int con_input_end(int c) {
    if (c != 0) return 0;
    int r = con_redir();
    if (r & 1) return 1;
    if ((r & 8) && myos_stdin_read(0, 0) == -2) { con_pty_gone = 1; return 1; }
    return 0;
}
static int con_pty_check_gone(void) {           /* nothing waiting: is the host gone? */
    int r = con_redir();
    /* bit 0: stdin is a plain pipe (a native shell's pipeline inside the pseudo console) - then
     * myos_stdin_read answers for that pipe, and its end is not the end of the pseudo console */
    if (!con_pty_gone && (r & 8) && !(r & 1) && myos_stdin_read(0, 0) == -2) con_pty_gone = 1;
    return con_pty_gone;
}
static NTSTATUS con_broken(PIO_STATUS_BLOCK io) {
    if (io) { io->Status = STATUS_PIPE_BROKEN; io->Information = 0; }
    return STATUS_PIPE_BROKEN;
}
static int con_is_term(void) { return (con_redir() & 4) != 0; }

/* ---------------------------------------------------------------- pseudo console cursor
 * Behind a pseudo console there is no screen this process could ask for the cursor: conhost keeps
 * one, MyOS has no conhost.  The cursor is tracked here from everything this process writes
 * (text, CR/LF/BS/TAB, wrapping, the VT moves a program writes itself), GetConsoleScreenBufferInfo
 * reports it, and SetConsoleCursorPosition becomes a RELATIVE move (CUU/CUD + CR + CUF): a line
 * editor (cmd, PSReadLine) redraws its own line correctly even when other processes printed
 * meanwhile and the absolute numbers are off - before, every redraw jumped to the top left. */
static int pty_cx, pty_cy, pty_pend, pty_scx, pty_scy, pty_cols = 80, pty_rows = 25;
static int pty_esc, pty_priv, pty_np, pty_par[8];
static int con_is_pty(void) { return (con_redir() & 8) != 0; }
static void pty_clamp(void) {
    if (pty_cx < 0) pty_cx = 0;
    if (pty_cy < 0) pty_cy = 0;
    if (pty_cx >= pty_cols) pty_cx = pty_cols - 1;
    if (pty_cy >= pty_rows) pty_cy = pty_rows - 1;
}
static void pty_csi(unsigned char f) {
    int a = pty_par[0] ? pty_par[0] : 1;
    if (pty_priv) return;                            /* ?25l, ?1049h, ... move nothing */
    switch (f) {
    case 'H': case 'f': pty_cy = a - 1; pty_cx = (pty_np >= 1 && pty_par[1] ? pty_par[1] : 1) - 1; break;
    case 'A': pty_cy -= a; break;
    case 'B': case 'e': pty_cy += a; break;
    case 'C': case 'a': pty_cx += a; break;
    case 'D': pty_cx -= a; break;
    case 'E': pty_cy += a; pty_cx = 0; break;
    case 'F': pty_cy -= a; pty_cx = 0; break;
    case 'G': case '`': pty_cx = a - 1; break;
    case 'd': pty_cy = a - 1; break;
    case 's': pty_scx = pty_cx; pty_scy = pty_cy; return;
    case 'u': pty_cx = pty_scx; pty_cy = pty_scy; break;
    default: return;
    }
    pty_pend = 0;
    pty_clamp();
}
static void pty_track(const char *s, int n) {
    for (int i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (pty_esc) {
        case 1:
            pty_esc = 0;
            if (c == '[') { pty_esc = 2; pty_np = 0; pty_par[0] = 0; pty_priv = 0; }
            else if (c == ']' || c == 'P' || c == '_' || c == '^') pty_esc = 3;
            else if (c == '(' || c == ')' || c == '#') pty_esc = 5;
            else if (c == '7') { pty_scx = pty_cx; pty_scy = pty_cy; }
            else if (c == '8') { pty_cx = pty_scx; pty_cy = pty_scy; pty_pend = 0; }
            else if (c == 'M') { if (pty_cy > 0) pty_cy--; }
            else if (c == 'D' || c == 'E') { if (c == 'E') pty_cx = 0; if (pty_cy < pty_rows - 1) pty_cy++; }
            continue;
        case 2:
            if (c >= '0' && c <= '9') { pty_par[pty_np] = pty_par[pty_np] * 10 + (c - '0'); continue; }
            if (c == ';') { if (pty_np < 7) pty_par[++pty_np] = 0; continue; }
            if (c == '?' || c == '>' || c == '=' || c == '<') { pty_priv = 1; continue; }
            if (c >= 0x20 && c <= 0x2F) continue;
            pty_csi(c);
            pty_esc = 0;
            continue;
        case 3: if (c == 7) pty_esc = 0; else if (c == 27) pty_esc = 4; continue;
        case 4: pty_esc = c == '\\' ? 0 : 3; continue;
        case 5: pty_esc = 0; continue;
        }
        if (c == 27) { pty_esc = 1; continue; }
        if (c == '\r') { pty_cx = 0; pty_pend = 0; continue; }
        if (c == '\n') { pty_pend = 0; if (pty_cy < pty_rows - 1) pty_cy++; continue; }
        if (c == 8) { if (pty_pend) pty_pend = 0; else if (pty_cx > 0) pty_cx--; continue; }
        if (c == 9) { pty_cx = (pty_cx + 8) & ~7; if (pty_cx >= pty_cols) pty_cx = pty_cols - 1; continue; }
        if (c < 0x20 || c == 0x7F || (c & 0xC0) == 0x80) continue;   /* controls, UTF-8 continuation */
        if (pty_pend) { pty_cx = 0; pty_pend = 0; if (pty_cy < pty_rows - 1) pty_cy++; }
        if (pty_cx >= pty_cols - 1) { pty_cx = pty_cols - 1; pty_pend = 1; } else pty_cx++;
    }
}

/* ---------------------------------------------------------------- output */

/* A line feed goes to the beginning of the next line unless the program has said DISABLE_NEWLINE_AUTO_RETURN: on Windows conhost
 * does that in its own screen buffer and tells the terminal the result.  Here the terminal behind a pseudo console gets what the program
 * writes, and to a terminal LF is only "one line down": PowerShell's answers began below the end of what was typed (Windows Terminal). */
static void con_put(const char *s, int n) {
    static char last;
    int from = 0, i;
    if (n <= 0) return;
    if (!con_is_pty()) { myos_stdout_write(s, n); return; }
    if (!(console_output_mode & CON_OUT_PLAIN_LF)) {
        for (i = 0; i < n; i++) {
            if (s[i] != '\n' || (i ? s[i - 1] : last) == '\r') continue;
            if (i > from) { myos_stdout_write(s + from, i - from); pty_track(s + from, i - from); }
            myos_stdout_write("\r\n", 2);
            pty_track("\r\n", 2);
            from = i + 1;
        }
    }
    last = s[n - 1];
    if (from < n) { myos_stdout_write(s + from, n - from); pty_track(s + from, n - from); }
}
static void con_puts(const char *s) { int n = 0; while (s[n]) n++; con_put(s, n); }
static int con_utf8(uint32_t c, char *o) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | (c >> 6)); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) { o[0] = (char)(0xE0 | (c >> 12)); o[1] = (char)(0x80 | ((c >> 6) & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F)); return 3; }
    o[0] = (char)(0xF0 | (c >> 18)); o[1] = (char)(0x80 | ((c >> 12) & 0x3F)); o[2] = (char)(0x80 | ((c >> 6) & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}
static void con_itoa(int v, char *o) {
    char t[12]; int n = 0, k = 0;
    if (v < 0) { o[k++] = '-'; v = -v; }
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) o[k++] = t[--n];
    o[k] = 0;
}

/* UTF-16 text: UTF-8 for the GUI terminal and pipes, Latin-1 for the text console */
static void con_write_wide(const WCHAR *w, ULONG n) {
    char buf[512];
    int k = 0, utf8 = (con_redir() & 6) != 0;
    for (ULONG i = 0; i < n; i++) {
        uint32_t c = (uint16_t)w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && (uint16_t)w[i + 1] >= 0xDC00 && (uint16_t)w[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + ((uint16_t)w[i + 1] - 0xDC00);
            i++;
        }
        if (k > (int)sizeof(buf) - 5) { con_put(buf, k); k = 0; }
        if (utf8) k += con_utf8(c, buf + k);
        else buf[k++] = (char)(c < 0x100 ? c : '?');
    }
    con_put(buf, k);
}

static const uint16_t con_cp437[128] = {
    0x00C7,0x00FC,0x00E9,0x00E2,0x00E4,0x00E0,0x00E5,0x00E7,0x00EA,0x00EB,0x00E8,0x00EF,0x00EE,0x00EC,0x00C4,0x00C5,
    0x00C9,0x00E6,0x00C6,0x00F4,0x00F6,0x00F2,0x00FB,0x00F9,0x00FF,0x00D6,0x00DC,0x00A2,0x00A3,0x00A5,0x20A7,0x0192,
    0x00E1,0x00ED,0x00F3,0x00FA,0x00F1,0x00D1,0x00AA,0x00BA,0x00BF,0x2310,0x00AC,0x00BD,0x00BC,0x00A1,0x00AB,0x00BB,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255D,0x255C,0x255B,0x2510,
    0x2514,0x2534,0x252C,0x251C,0x2500,0x253C,0x255E,0x255F,0x255A,0x2554,0x2569,0x2566,0x2560,0x2550,0x256C,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256B,0x256A,0x2518,0x250C,0x2588,0x2584,0x258C,0x2590,0x2580,
    0x03B1,0x00DF,0x0393,0x03C0,0x03A3,0x03C3,0x00B5,0x03C4,0x03A6,0x0398,0x03A9,0x03B4,0x221E,0x03C6,0x03B5,0x2229,
    0x2261,0x00B1,0x2265,0x2264,0x2320,0x2321,0x00F7,0x2248,0x00B0,0x2219,0x00B7,0x221A,0x207F,0x00B2,0x25A0,0x00A0 };
static const uint16_t con_cp1252[32] = {
    0x20AC,0x81,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0160,0x2039,0x0152,0x8D,0x017D,0x8F,
    0x90,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x02DC,0x2122,0x0161,0x203A,0x0153,0x9D,0x017E,0x0178 };

/* a typed character for a program that reads bytes in the console's input code page (437, 1252; the others as 1252) */
static char con_to_cp(uint16_t c) {
    int i;
    if (c < 0x80) return (char)c;
    if (console_input_cp == 437) { for (i = 0; i < 128; i++) if (con_cp437[i] == c) return (char)(0x80 + i); return '?'; }
    if (c >= 0xA0 && c < 0x100) return (char)c;
    for (i = 0; i < 32; i++) if (con_cp1252[i] == c) return (char)(0x80 + i);
    return '?';
}

/* valid UTF-8 (a sequence cut off at the very end counts: the next write continues it) */
static int con_utf8_ok(const unsigned char *s, ULONG n) {
    for (ULONG i = 0; i < n; ) {
        unsigned char c = s[i];
        int k = c < 0x80 ? 0 : (c >= 0xC2 && c <= 0xDF) ? 1 : (c >= 0xE0 && c <= 0xEF) ? 2 : (c >= 0xF0 && c <= 0xF4) ? 3 : -1;
        if (k < 0) return 0;
        for (int j = 1; j <= k; j++) {
            if (i + j >= n) return 1;
            if ((s[i + j] & 0xC0) != 0x80) return 0;
        }
        i += k + 1;
    }
    return 1;
}

/* bytes of WriteFile / WriteConsoleA: the GUI terminal reads UTF-8, so text in the console's
 * OEM (437) or ANSI (1252) code page is converted; pipes, files and the text console get the bytes */
static void con_write_bytes(const char *s, ULONG n) {
    if (!con_is_term() || console_output_cp == 65001 || con_utf8_ok((const unsigned char *)s, n)) { con_put(s, (int)n); return; }
    char buf[512];
    int k = 0;
    for (ULONG i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        uint32_t u = c;
        if (c >= 0x80) u = console_output_cp == 1252 ? (c < 0xA0 ? con_cp1252[c - 0x80] : c) : con_cp437[c - 0x80];
        if (k > (int)sizeof(buf) - 5) { con_put(buf, k); k = 0; }
        k += con_utf8(u, buf + k);
    }
    con_put(buf, k);
}

/* a console attribute (FOREGROUND_BLUE 1, GREEN 2, RED 4, INTENSITY 8; BACKGROUND_* << 4) as SGR */
static int con_sgr(short attr, char *o) {
    static const int ansi[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };     /* console order BGR -> ANSI RGB */
    int fg = attr & 15, bg = (attr >> 4) & 15, k = 0;
    char t[12];
    const char *p = "\033[0";
    while (*p) o[k++] = *p++;
    if (fg != 7) { o[k++] = ';'; con_itoa((fg & 8 ? 90 : 30) + ansi[fg & 7], t); for (p = t; *p; p++) o[k++] = *p; }
    if (bg != 0) { o[k++] = ';'; con_itoa((bg & 8 ? 100 : 40) + ansi[bg & 7], t); for (p = t; *p; p++) o[k++] = *p; }
    if (attr & 0x4000) { o[k++] = ';'; o[k++] = '7'; }              /* COMMON_LVB_REVERSE_VIDEO */
    if (attr & 0x8000) { o[k++] = ';'; o[k++] = '4'; }              /* COMMON_LVB_UNDERSCORE */
    o[k++] = 'm';
    o[k] = 0;
    return k;
}
static int con_cup(int x, int y, char *o) {           /* CSI y+1 ; x+1 H */
    char t[12];
    int k = 0;
    o[k++] = 27; o[k++] = '[';
    con_itoa(y + 1, t); for (char *p = t; *p; p++) o[k++] = *p;
    o[k++] = ';';
    con_itoa(x + 1, t); for (char *p = t; *p; p++) o[k++] = *p;
    o[k++] = 'H';
    o[k] = 0;
    return k;
}
static void con_get_info(myos_console_info_t *ci) {
    if (myos_console_get_info(ci) != 0 || ci->cols <= 0 || ci->rows <= 0) {
        ci->cols = 80; ci->rows = 25; ci->cursor_x = 0; ci->cursor_y = 0; ci->flags = 0;
    }
    if (con_is_pty()) {                               /* the tracked cursor (see pty_track) */
        pty_cols = ci->cols;
        pty_rows = ci->rows;
        pty_clamp();
        ci->cursor_x = pty_cx;
        ci->cursor_y = pty_cy;
    }
}
/* cursor to (x, y): CUP, or in a pseudo console the relative move from the tracked position */
static void con_moveto(int x, int y) {
    char seq[48], t[12];
    if (!con_is_pty()) { con_put(seq, con_cup(x, y, seq)); return; }
    int k = 0, dy = y - pty_cy;
    if (dy) {
        seq[k++] = 27; seq[k++] = '[';
        con_itoa(dy < 0 ? -dy : dy, t);
        for (char *p = t; *p; p++) seq[k++] = *p;
        seq[k++] = dy < 0 ? 'A' : 'B';
    }
    seq[k++] = '\r';
    if (x > 0) {
        seq[k++] = 27; seq[k++] = '[';
        con_itoa(x, t);
        for (char *p = t; *p; p++) seq[k++] = *p;
        seq[k++] = 'C';
    }
    con_put(seq, k);                                  /* con_put tracks the move it writes */
}

/* ---------------------------------------------------------------- input
 * Keys arrive as bytes: characters (Latin-1), control characters and, for the special keys, the VT
 * sequences the GUI terminal sends (ESC [ A, ESC O P, ESC [ 3 ~ ...).  They become KEY_EVENT
 * records; with ENABLE_VIRTUAL_TERMINAL_INPUT every byte is a record of its own (Windows does the
 * same), the program reads the sequences itself.
 * The terminal behind a pseudo console sends its characters as UTF-8: one character, one record (two for a surrogate pair). */
typedef struct { uint16_t type, pad; uint32_t down; uint16_t repeat, vk, scan; uint16_t ch; uint32_t ctrl; } con_rec;
typedef char con_rec_size_check[sizeof(con_rec) == 20 ? 1 : -1];
#define CK_ALT   0x0002
#define CK_CTRL  0x0008
#define CK_SHIFT 0x0010
#define CK_ENH   0x0100

/* the character at b[0..n) as it was typed: its code, and how many bytes it takes (0: the rest has not come yet) */
static uint32_t con_typed_char(const unsigned char *b, int n, int *used) {
    uint32_t c = b[0];
    int k, i;
    *used = 1;
    if (c < 0xC2 || c > 0xF4 || !con_is_pty()) return c;
    k = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    c &= 0x3F >> k;
    for (i = 1; i <= k; i++) {
        if (i >= n) { *used = 0; return 0; }
        if ((b[i] & 0xC0) != 0x80) return b[0];
        c = c << 6 | (b[i] & 0x3F);
    }
    *used = k + 1;
    return c;
}

static void con_key_char(con_rec *r, unsigned char c) {
    r->type = 1; r->pad = 0; r->down = 1; r->repeat = 1; r->ch = c; r->ctrl = 0; r->scan = 0; r->vk = 0;
    if (c == '\r' || c == '\n') { r->vk = 0x0D; r->ch = '\r'; r->scan = 0x1C; }
    else if (c == 8 || c == 0x7F) { r->vk = 0x08; r->ch = 8; r->scan = 0x0E; }
    else if (c == '\t') { r->vk = 0x09; r->scan = 0x0F; }
    else if (c == 27) { r->vk = 0x1B; r->scan = 0x01; }
    else if (c == ' ') { r->vk = 0x20; r->scan = 0x39; }
    else if (c >= 1 && c <= 26) { r->vk = (uint16_t)('A' + c - 1); r->ctrl = CK_CTRL; }
    else if (c >= 'a' && c <= 'z') r->vk = (uint16_t)(c - 32);
    else if (c >= 'A' && c <= 'Z') { r->vk = c; r->ctrl = CK_SHIFT; }
    else if (c >= '0' && c <= '9') r->vk = c;
}
static int con_vt_mods(int m) {           /* xterm modifier parameter -> control key state */
    int s = 0;
    m -= 1;
    if (m & 1) s |= CK_SHIFT;
    if (m & 2) s |= CK_ALT;
    if (m & 4) s |= CK_CTRL;
    return s;
}
/* one key from b[0..n); returns the bytes it used (>= 1).  *second: the other half of a surrogate pair, or 0 */
static int con_parse_key(const unsigned char *b, int n, con_rec *r, WCHAR *second) {
    int used;
    uint32_t typed = con_typed_char(b, n, &used);
    *second = 0;
    con_key_char(r, b[0]);
    if (used > 1) {
        if (typed >= 0x10000) { *second = (WCHAR)(0xDC00 + (typed & 0x3FF)); typed = 0xD7C0 + (typed >> 10); }
        r->ch = (uint16_t)typed;
        return used;
    }
    if (console_input_mode & CON_IN_VT) return 1;
    if (b[0] != 27 || n < 2) return 1;
    if (b[1] == '[' || b[1] == 'O') {
        int i = 2, p1 = 0, p2 = 0, np = 0, cur = 0;
        while (i < n && ((b[i] >= '0' && b[i] <= '9') || b[i] == ';')) {
            if (b[i] == ';') { if (np == 0) p1 = cur; np++; cur = 0; }
            else cur = cur * 10 + (b[i] - '0');
            i++;
        }
        if (i >= n) return 1;                    /* incomplete: the ESC alone */
        if (np == 0) p1 = cur; else p2 = cur;
        unsigned char f = b[i];
        int vk = 0;
        switch (f) {
        case 'A': vk = 0x26; break;  case 'B': vk = 0x28; break;  case 'C': vk = 0x27; break;  case 'D': vk = 0x25; break;
        case 'H': vk = 0x24; break;  case 'F': vk = 0x23; break;  case 'Z': vk = 0x09; break;
        case 'P': vk = 0x70; break;  case 'Q': vk = 0x71; break;  case 'R': vk = 0x72; break;  case 'S': vk = 0x73; break;
        case '~':
            switch (p1) {
            case 1: case 7: vk = 0x24; break;  case 4: case 8: vk = 0x23; break;
            case 2: vk = 0x2D; break;  case 3: vk = 0x2E; break;  case 5: vk = 0x21; break;  case 6: vk = 0x22; break;
            case 15: vk = 0x74; break; case 17: vk = 0x75; break; case 18: vk = 0x76; break; case 19: vk = 0x77; break;
            case 20: vk = 0x78; break; case 21: vk = 0x79; break; case 23: vk = 0x7A; break; case 24: vk = 0x7B; break;
            }
            break;
        }
        if (!vk) return i + 1;                   /* an unknown sequence: swallowed */
        r->vk = (uint16_t)vk; r->ch = 0;
        r->ctrl = CK_ENH | (np ? con_vt_mods(p2) : (f >= 'A' && f <= 'D' && p1 > 1 ? con_vt_mods(p1) : 0));
        if (f == 'Z') { r->ch = '\t'; r->ctrl = CK_SHIFT; }
        if (vk >= 0x70) r->ctrl &= ~CK_ENH;
        return i + 1;
    }
    /* ESC + character: Alt+key */
    con_key_char(r, b[1]);
    r->ctrl |= CK_ALT;
    return 2;
}
/* resize events for programs that asked for window input */
static int con_resize_record(con_rec *r) {
    int cols, rows;
    if (!(console_input_mode & CON_IN_WINDOW)) return 0;
    if (myos_console_get_size(&cols, &rows) != 0) return 0;
    if (cols == console_last_cols && rows == console_last_rows) return 0;
    if (!console_last_cols) { console_last_cols = cols; console_last_rows = rows; return 0; }
    console_last_cols = cols; console_last_rows = rows;
    memset(r, 0, sizeof(*r));
    r->type = 4;                                 /* WINDOW_BUFFER_SIZE_EVENT: COORD dwSize */
    r->down = (uint32_t)(cols & 0xFFFF) | ((uint32_t)(rows & 0xFFFF) << 16);
    return 1;
}
/* A console whose window waits for something to show (all three streams of its program are redirected): a program that
 * reads keys there wants the user, window or not.  = the SW_ command it was to be shown with, once. */
static int con_show_on_read;
static void con_wants_keys(void) {
    int s = con_show_on_read;
    if (s) { con_show_on_read = 0; myos_console_ctl(MYOS_CONSOLE_SHOW, (uint64_t)s, 0, 0); }
}
/* the next key: from the bytes waiting (taken), blocking for the first one if `block` */
static WCHAR con_second;                    /* the second half of a surrogate pair waits for the next read */
static int con_next_key(con_rec *r, int block) {
    unsigned char b[64];
    int n, used, taken = 0;
    if (con_second) { con_key_char(r, 0); r->ch = con_second; con_second = 0; return 1; }
    n = myos_console_peek((char *)b, sizeof(b));
    if (n <= 0) {
        if (!block) return 0;
        con_wants_keys();
        int c = (unsigned char)myos_getkey();
        if (con_input_end(c)) return 0;             /* end of a piped input / a pseudo console */
        b[0] = (unsigned char)c;
        n = 1;
        taken = 1;
        int more = myos_console_peek((char *)b + 1, sizeof(b) - 1);
        if (more > 0) n += more;
    }
    con_typed_char(b, n, &used);
    if (!used) {                                    /* the rest of a character: its bytes are written at once, but may come in two pieces */
        while (taken < n) { myos_getkey(); taken++; }
        while (!used && n < 4) {
            int c = (unsigned char)myos_getkey();
            if (con_input_end(c)) return 0;
            b[n++] = (unsigned char)c;
            taken = n;
            con_typed_char(b, n, &used);
        }
    }
    used = con_parse_key(b, n, r, &con_second);
    for (int i = taken; i < used; i++) myos_getkey();
    return 1;
}

/* a typed line (ENABLE_LINE_INPUT): editing with Backspace, echo, special keys ignored; the rest
 * of a line longer than the caller's buffer comes with the next read (like Windows) */
static char con_line[4096];
static int con_line_len, con_line_pos;
static void con_echo(const char *s, int n) {
    if ((console_input_mode & CON_IN_ECHO) && !(con_redir() & 1)) con_put(s, n);
}
static int con_read_line_bytes(char *out, int cap);
/* the same as characters: what cannot be shown whole stays for the next read */
static int con_read_line_wide(WCHAR *out, int cap) {
    char t[1024];
    int n = con_read_line_bytes(t, cap < (int)sizeof(t) ? cap : (int)sizeof(t)), i = 0, k = 0, used;
    while (i < n) {
        uint32_t c = con_typed_char((const unsigned char *)t + i, n - i, &used);
        if (!used && con_line_pos < con_line_len && i) break;      /* cut in the middle by the size of the buffer */
        if (!used) { c = (unsigned char)t[i]; used = 1; }
        if (c >= 0x10000) {
            if (k + 2 > cap) break;
            out[k++] = (WCHAR)(0xD7C0 + (c >> 10));
            c = 0xDC00 + (c & 0x3FF);
        }
        out[k++] = (WCHAR)c;
        i += used;
    }
    con_line_pos -= n - i;
    return k;
}
static int con_read_line_bytes(char *out, int cap) {
    if (con_line_pos >= con_line_len) {
        con_line_len = con_line_pos = 0;
        con_wants_keys();
        if (!(console_input_mode & CON_IN_LINE)) {           /* raw: what is there, at least one byte */
            int c = (unsigned char)myos_getkey();
            if (con_input_end(c)) return 0;
            con_line[con_line_len++] = (char)c;
            unsigned char b[64];
            int more = myos_console_peek((char *)b, sizeof(b));
            for (int i = 0; i < more && con_line_len < (int)sizeof(con_line); i++) { myos_getkey(); con_line[con_line_len++] = (char)b[i]; }
            if (con_line_len == 1 && (unsigned char)con_line[0] == '\n') con_line[0] = '\r';
        } else {
            for (;;) {
                int c = (unsigned char)myos_getkey();
                if (con_input_end(c)) { if (!con_line_len) return 0; break; }
                if (c == '\r' || c == '\n') {
                    con_echo("\r\n", 2);
                    if (con_line_len < (int)sizeof(con_line) - 2) { con_line[con_line_len++] = '\r'; con_line[con_line_len++] = '\n'; }
                    break;
                }
                if (c == 8 || c == 0x7F) {
                    if (con_line_len > 0) {
                        con_line_len--;
                        while (con_line_len > 0 && con_is_pty() && ((unsigned char)con_line[con_line_len] & 0xC0) == 0x80) con_line_len--;
                        con_echo("\b \b", 3);
                    }
                    continue;
                }
                if (c == 27) {                                /* a special key's sequence: swallowed */
                    unsigned char b[16];
                    int n = myos_console_peek((char *)b, sizeof(b)), i = 0;
                    if (n > 0 && (b[0] == '[' || b[0] == 'O')) {
                        i = 1;
                        while (i < n && ((b[i] >= '0' && b[i] <= '9') || b[i] == ';')) i++;
                        if (i < n) i++;
                    }
                    for (int k = 0; k < i; k++) myos_getkey();
                    continue;
                }
                if (c < ' ' && c != '\t') continue;
                if (con_line_len < (int)sizeof(con_line) - 3) {
                    char e = (char)c;
                    con_line[con_line_len++] = e;
                    con_echo(&e, 1);
                }
            }
        }
    }
    int n = con_line_len - con_line_pos;
    if (n > cap) n = cap;
    memcpy(out, con_line + con_line_pos, n);
    con_line_pos += n;
    return n;
}

/* the console input handle can be waited on: a kernel event set while keys wait (libuv's raw mode
 * waits with RegisterWaitForSingleObject(stdin), .NET's KeyAvailable) */
int console_get_wait_handle(HANDLE h, HANDLE *out) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    static int ev = -1, ev_console;
    static volatile int ev_pipe = -1;
    if (!out) return 0;
    if (console_is_std_pipe(h)) {
        /* a redirected std pipe: a synchronous pipe without I/O in flight is signalled on Windows,
         * a wait on it returns at once - a manual-reset event made once in the set state */
        if (ev_pipe < 0) {
            /* a kernel handle: the wait passes it to myos_wait_single (A4 step 3 - the raw event id
             * was taken for the handle with that number) */
            int e = myos_event_create(1, 1), w;
            if (e < 0) return 0;
            w = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, e);
            myos_event_close(e);             /* the handle owns the event */
            if (w < 0) return 0;
            if (!__sync_bool_compare_and_swap(&ev_pipe, -1, w)) myos_handle_close(w);
        }
        *out = (HANDLE)(intptr_t)ev_pipe;
        return 1;
    }
    if ((intptr_t)h != CONSOLE_HANDLE_INPUT || con_none) return 0;
    if (ev < 0 || ev_console != con_number) { ev_console = con_number; ev = myos_console_input_event(); }
    if (ev < 0) return 0;
    *out = (HANDLE)(intptr_t)ev;
    return 1;
}

/* ---------------------------------------------------------------- pseudo consoles (ConPTY)
 * kernelbase's CreatePseudoConsole opens a console server (\Device\ConDrv\Server), a reference to
 * it, and starts "conhost.exe --headless --width W --height H --server 0xS" with the caller's two
 * pipes as standard handles; a child created with PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE gets the
 * reference as its ConsoleHandle.  MyOS has no console server process: ntdll keeps the pipes (no
 * conhost is started) and the child's console I/O goes straight to them - myos_pty_attach_next
 * makes the kernel give the child the named pipe endpoints as its standard input / output, and its
 * console output is VT text like conhost --headless writes it (VS Code's terminal, sshd sessions). */
static struct { int used, ready, in_ep, out_ep, cols, rows; unsigned gen; HANDLE in, out; } con_pty[CON_PTY_MAX];

/* a server handle for \Device\ConDrv\Server */
HANDLE console_pty_new_server(void) {
    for (int i = 0; i < CON_PTY_MAX; i++) {
        if (__sync_bool_compare_and_swap(&con_pty[i].used, 0, 1)) {
            con_pty[i].ready = 0;
            con_pty[i].gen++;                /* a signal reader of an earlier occupant must not resize this one */
            return (HANDLE)(intptr_t)(CON_PTY_SERVER + (i << 2));
        }
    }
    return (HANDLE)(intptr_t)CONSOLE_HANDLE_REF;               /* table full: a plain console */
}
static int con_pty_index(HANDLE h, int base) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    intptr_t v = (intptr_t)h;
    return (v >= base && v < base + (CON_PTY_MAX << 2)) ? (int)((v - base) >> 2) : -1;
}
/* an open relative to a pseudo console handle ("Reference" from the server; Input / Output from
 * the reference in the child); 0 = not a pseudo console handle */
HANDLE console_pty_relative(HANDLE root, const WCHAR *name, USHORT n) {
    root = (HANDLE)myos_nth_canon(root);   /* tag bits (A4 step 3) */
    int i = con_pty_index(root, CON_PTY_SERVER);
    if (i < 0) i = con_pty_index(root, CON_PTY_REF);
    if (i < 0) return 0;
    if (n && (name[0] | 0x20) == 'i') return (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;
    if (n && ((name[0] | 0x20) == 'o' || (name[0] | 0x20) == 's')) return (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
    if (n > 1 && (name[0] | 0x20) == 'c' && (name[1] | 0x20) == 'o') return (HANDLE)(intptr_t)MYOS_NTH_CONSOLE_CONN;
    if (n > 1 && (name[0] | 0x20) == 'c' && (name[1] | 0x20) == 'u') {
        for (USHORT k = 0; k + 1 < n; k++) {
            if ((name[k] | 0x20) == 'i' && (name[k + 1] | 0x20) == 'n') return (HANDLE)(intptr_t)CONSOLE_HANDLE_INPUT;
            if ((name[k] | 0x20) == 'o' && (name[k + 1] | 0x20) == 'u') return (HANDLE)(intptr_t)CONSOLE_HANDLE_OUTPUT;
        }
    }
    return (HANDLE)(intptr_t)(CON_PTY_REF + (i << 2));          /* Reference */
}
static int con_wnum(const WCHAR *s, int n, const char *key, int hex, int *out) {
    int kl = 0;
    while (key[kl]) kl++;
    for (int i = 0; i + kl <= n; i++) {
        int k = 0;
        while (k < kl && (char)s[i + k] == key[k]) k++;
        if (k < kl) continue;
        int j = i + kl, v = 0, any = 0;
        if (hex && j + 1 < n && s[j] == '0' && (s[j + 1] | 0x20) == 'x') j += 2;
        for (; j < n; j++) {
            int c = s[j], d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (hex && (c | 0x20) >= 'a' && (c | 0x20) <= 'f') d = (c | 0x20) - 'a' + 10;
            else break;
            v = v * (hex ? 16 : 10) + d;
            any = 1;
        }
        if (any) { *out = v; return 1; }
    }
    return 0;
}
/* The --signal pipe of a pseudo console server.  conpty.dll (VS Code's own copy, Windows Terminal)
 * sends ResizePseudoConsole there instead of the 0x7f0 ioctl Wine's kernelbase sends (wine/patches/
 * 0010): packed packets with a u16 id - 1 show/hide (4 bytes), 2 clear (4), 3 reparent (u16 + u64
 * HWND = 10), 8 resize (u16 id, s16 cols, s16 rows = 6), sizes as conpty.dll writes them.  A small
 * thread in the creating process reads our copy of the read end and ends at the writer's close
 * (ClosePseudoConsole); the pseudo console itself is still released by the close of its reference
 * (console_pty_close), whose slot a reader recognises by the generation. */
typedef struct { int index; unsigned gen; HANDLE handle; int ep; } con_pty_sig_t;

static void con_pty_apply_size(int i, unsigned gen, int cols, int rows) {
    if (i < 0 || i >= CON_PTY_MAX || !con_pty[i].used || con_pty[i].gen != gen || cols < 1 || rows < 1) return;
    con_pty[i].cols = cols;
    con_pty[i].rows = rows;
    if (con_pty[i].out_ep >= 0) myos_pty_resize(con_pty[i].out_ep, cols, rows);
}

static void con_pty_signal_reader(void *arg) {
    extern NTSTATUS __stdcall NtClose(HANDLE);
    con_pty_sig_t *s = (con_pty_sig_t *)arg;
    unsigned char buf[128];
    int have = 0;
    for (;;) {
        int n = myos_npipe_read(s->ep, buf + have, (int)sizeof(buf) - have);
        if (n <= 0) break;                             /* the writer closed it: ClosePseudoConsole */
        have += n;
        int k = 0;
        while (have - k >= 2) {
            int id = buf[k] | (buf[k + 1] << 8);
            int len = id == 8 ? 6 : id == 3 ? 10 : (id == 1 || id == 2) ? 4 : 0;
            if (!len) { k = have; break; }             /* unknown signal: drop what is buffered */
            if (have - k < len) break;                 /* the rest of this packet comes with the next read */
            if (id == 8)
                con_pty_apply_size(s->index, s->gen, (short)(buf[k + 2] | (buf[k + 3] << 8)),
                                   (short)(buf[k + 4] | (buf[k + 5] << 8)));
            k += len;
        }
        for (int j = k; j < have; j++) buf[j - k] = buf[j];
        have -= k;
    }
    NtClose(s->handle);
    myos_free(s);
    /* a myos_thread_create thread must not return: on ARM64 that jumps to address 0, and
     * ClosePseudoConsole ended its caller with 0xC0000005 (ptyeofprobe, 2026-11-24) */
    myos_thread_exit(0);
}

/* 1 = a reader runs on a copy of the server's --signal read end */
static int con_pty_start_signal_reader(int i, HANDLE sig) {
    extern NTSTATUS __stdcall NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, ACCESS_MASK, ULONG, ULONG);
    extern NTSTATUS __stdcall NtClose(HANDLE);
    extern int ntdll_get_named_pipe_handle_info(HANDLE, int *, ULONG *, ULONG *);
    HANDLE dup = 0;
    int ep = -1;
    con_pty_sig_t *s;
    if (NtDuplicateObject((HANDLE)-1, sig, (HANDLE)-1, &dup, 0, 0, 2) != STATUS_SUCCESS) return 0;
    if (ntdll_get_named_pipe_handle_info(dup, &ep, NULL, NULL) != 0 || ep < 0 ||
        !(s = (con_pty_sig_t *)myos_alloc(sizeof(*s)))) {
        NtClose(dup);
        return 0;
    }
    s->index = i;
    s->gen = con_pty[i].gen;
    s->handle = dup;
    s->ep = ep;
    if (myos_thread_create(con_pty_signal_reader, s, 64 * 1024) < 0) {
        myos_free(s);
        NtClose(dup);
        return 0;
    }
    return 1;
}

static int con_wis(const WCHAR *s, const char *text) {
    int i = 0;
    while (text[i] && s[i] == (WCHAR)text[i]) i++;
    return !text[i];
}
/* path ends in \name (any case) */
static int con_path_is(const char *path, int plen, const char *name) {
    int nl = 0;
    while (name[nl]) nl++;
    if (plen < nl || (plen > nl && path[plen - nl - 1] != '\\' && path[plen - nl - 1] != '/')) return 0;
    for (int k = 0; k < nl; k++) {
        char c = path[plen - nl + k];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != name[k]) return 0;
    }
    return 1;
}

static void con_set_title(const WCHAR *title, ULONG n)
{
    char buf[1100];
    int k = 0;
    if (n > 255) n = 255;
    if (n) memcpy(console_title, title, n * sizeof(WCHAR));
    console_title[n] = 0;
    console_title_len = (unsigned)n;
    k = n ? myos_wide_to_utf8(console_title, (int)n, buf, 779) : 0;
    buf[k > 0 ? k : 0] = 0;
    myos_console_ctl(MYOS_CONSOLE_SET_TITLE, (uint64_t)-1, (uint64_t)(uintptr_t)buf, 0);
    if (!con_is_term()) return;
    k = 0;
    buf[k++] = 27; buf[k++] = ']'; buf[k++] = '0'; buf[k++] = ';';
    for (ULONG i = 0; i < n; i++) {
        uint16_t c = (uint16_t)console_title[i];
        if (c < 0x20) continue;
        k += con_utf8(c, buf + k);
    }
    buf[k++] = 7;
    con_put(buf, k);
}
/* the first program in a pseudo console: the console is called as its creator said or, without that, as the program's file, and conhost
 * tells the terminal so at once (Windows Terminal writes it on the tab) */
void ntdll_console_first_title(const WCHAR *title, int chars)
{
    if (con_is_pty() && title && chars > 0) con_set_title(title, (ULONG)chars);
}

/* ---------------------------------------------------------------- which console a process has (2026-12-25)
 * Windows' rules, measured with build/apptest/apps/conspawn.c: a console program shares the console of the program that starts it;
 * when that one has none - as every program with windows - or asks for a new one (CREATE_NEW_CONSOLE), it gets a console and a
 * window of its own, with SW_HIDE or CREATE_NO_WINDOW one that nobody sees, with DETACHED_PROCESS none.  A program with windows
 * never starts with a console; it can take its parent's (AttachConsole) or make one (AllocConsole).
 * The creator's ntdll says what was asked for ("=MyOSStart=", process_env_add_start in ntdll_myos_process.c), ntdll_console_start
 * sets the child up before kernelbase looks at its parameters, and kernelbase's way to a new console - it starts conhost.exe -
 * ends in con_alloc: the window is TERMINAL.EXE /host, which shows what comes out of the pipe the console writes into. */
static int con_quiet;                     /* all three streams are redirected: the window comes when something is written into it */
static int con_at_x = -1, con_at_y = -1;  /* STARTUPINFO's place for it */

static void con_fresh(void) {             /* a console with nothing in it yet */
    con_none = 0; con_number++;
    con_pty_gone = 0; con_line_len = con_line_pos = 0;
    console_input_mode = 0x1F7; console_output_mode = 3;
    console_attr = 0x07; console_cursor_size = 25; console_cursor_visible = 1;
    console_last_cols = console_last_rows = 0;
    pty_cx = pty_cy = pty_pend = pty_esc = 0;
}

/* kind: 'N' a new console, 'H' one without a window, '0' none, 'I' the creator's, 'P' a pseudo console of the creator's, 0: a native program started this one, in its own
 * window or pipe.  no_std: the streams the creator left out on purpose (STARTF_USESTDHANDLES with zeros).  num: STARTUPINFO's
 * numbers or NULL.  Returns ConsoleHandle for the process parameters; std[] = its three streams */
HANDLE ntdll_console_start(int kind, int window_program, int no_std, HANDLE std[3], ULONG *flags, const ULONG *num)
{
    static const intptr_t con[3] = { CONSOLE_HANDLE_INPUT, CONSOLE_HANDLE_OUTPUT, CONSOLE_HANDLE_ERROR };
    int none = window_program || kind == '0', i;
    if (!myos_is_gui_active()) return (HANDLE)(intptr_t)CONSOLE_HANDLE_REF;        /* text mode: one console for everybody */
    if (num && (num[7] & 4)) { con_at_x = (int)num[0]; con_at_y = (int)num[1]; }   /* STARTF_USEPOSITION */
    if (none || kind == 'N' || kind == 'H') {
        for (i = 0; i < 3; i++) if ((intptr_t)std[i] == con[i]) std[i] = 0;
        *flags &= ~2u;
        myos_console_ctl(MYOS_CONSOLE_NONE, 1, 0, 0);
        con_none = 1;
        if (none) return 0;
        con_quiet = num && (num[7] & 0x100) && std[0] && std[1] && std[2];
        return (HANDLE)(intptr_t)(kind == 'N' ? -1 : -2);                          /* CONSOLE_HANDLE_ALLOC(_NO_WINDOW): kernelbase makes it */
    }
    for (i = 0; i < 3; i++) if ((no_std & (1 << i)) && (intptr_t)std[i] == con[i]) { std[i] = 0; *flags &= ~2u; }
    return (HANDLE)(intptr_t)CONSOLE_HANDLE_REF;
}

/* the window of a console is for the user at the screen: not for services, nor for a program that has gone to a window station of its
 * own first, as Cygwin does for the console nobody is to see */
static int con_may_have_window(void)
{
    static const char name[] = "WinSta0";
    wsr_winobj_info_t wi;
    uint32_t st = 1;
    WCHAR nm[64];
    int i;
    if (myos_session_ctl(0, (uint32_t)myos_get_pid(), 0) == 0) return 0;
    if (win32srv_winobj_context_get(WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION, 0, &wi, &st) < 0 || st || !wi.handle) return 1;
    memset(nm, 0, sizeof(nm));
    st = 1;
    if (win32srv_winobj_set_info(wi.handle, 0, 0, nm, sizeof(nm) - sizeof(WCHAR), &wi, &st) < 0 || st || !nm[0]) return 1;
    for (i = 0; name[i] && (nm[i] | 0x20) == (WCHAR)(name[i] | 0x20); i++) ;
    return !name[i] && !nm[i];
}

/* AllocConsole, or the start of a console program that gets one of its own.  num, title: of the STARTUPINFO kernelbase gives conhost */
static void con_alloc(int headless, const ULONG *num, const WCHAR *title, int title_chars)
{
    extern int _snprintf(char *, size_t, const char *, ...);
    ULONG fl = num ? num[7] : 0;
    int cols = 120, rows = 30, show = 1, rd = -1, wr = -1, pid, n;
    int quiet = con_quiet;
    char args[1200], t[780];
    const char *arch;

    con_quiet = 0;
    if (!myos_is_gui_active()) { con_none = 0; return; }          /* text mode: the console it was started in goes on */
    if ((fl & 8) && num[4] >= 10 && num[4] <= 256) cols = (int)num[4];
    if ((fl & 8) && num[5] >= 2 && num[5] <= 200) rows = (int)num[5];
    if (fl & 1) show = (int)(num[8] & 0xFFFF);
    n = title && title_chars > 0 ? myos_wide_to_utf8(title, title_chars, t, sizeof(t) - 1) : 0;
    if (n < 0) n = 0;
    t[n] = 0;
    if (!headless && show != 0 && !(con_redir() & 2) && con_may_have_window() && myos_pipe_create(&rd, &wr) >= 0) {
        arch = myos_getenv("MYOS_ARCH");
        _snprintf(args, sizeof(args) - 1, "/host %d %d %d %d %d %d %d %d %s", (int)myos_get_pid(), wr, cols, rows, show, con_at_x, con_at_y, quiet, t);
        args[sizeof(args) - 1] = 0;
        myos_set_wine_mode(0);
        pid = myos_start_task(arch && arch[0] == 'A' && arch[1] == 'R' ? "C:\\ARM64\\MYOS\\APPS\\TERMINAL.EXE" : "C:\\MYOS\\APPS\\TERMINAL.EXE", args);
        myos_set_wine_mode(1);
        if (pid <= 0 || myos_pipe_transfer_to_pid(rd, (uint32_t)pid) < 0 ||
            myos_console_ctl(MYOS_CONSOLE_NEW, (uint64_t)wr, (uint64_t)((uint32_t)cols | (uint32_t)rows << 16), 0) < 0) show = 0;
        myos_pipe_close(rd);
        myos_pipe_close(wr);
        con_at_x = con_at_y = -1;
    } else show = 0;
    con_show_on_read = quiet ? show : 0;
    if (!show) myos_console_ctl(MYOS_CONSOLE_NEW, (uint64_t)-1, headless ? 1 : 0, 0);
    con_fresh();
    if (n) myos_console_ctl(MYOS_CONSOLE_SET_TITLE, (uint64_t)-1, (uint64_t)(uintptr_t)t, 0);
    if (title && title_chars > 0) {
        if (title_chars > 255) title_chars = 255;
        memcpy(console_title, title, title_chars * sizeof(WCHAR));
        console_title[title_chars] = 0;
        console_title_len = (unsigned)title_chars;
    }
}
/* FreeConsole: kernelbase closes its connection */
static void con_free(void)
{
    if (con_none || !myos_is_gui_active()) return;
    con_left = myos_console_process_list(NULL, 0) > 1;
    myos_console_ctl(MYOS_CONSOLE_NONE, 0, 0, 0);
    con_none = 1;
}
/* AttachConsole(pid), 0xFFFFFFFF = the parent's */
static NTSTATUS con_attach(uint32_t pid)
{
    int64_t r = pid ? myos_console_ctl(MYOS_CONSOLE_JOIN, pid == 0xFFFFFFFFu ? 0 : pid, 0, 0) : -1;
    if (r < 0) return r == -2 ? STATUS_INVALID_HANDLE : STATUS_INVALID_PARAMETER;
    con_fresh();
    return STATUS_SUCCESS;
}

/* NtCreateUserProcess of conhost.exe for a pseudo console - or of OpenConsole.exe, which conpty.dll
 * starts (VS Code's terminal by default: terminal.integrated.windowsUseConptyDll): no process is
 * started, the pipes are kept; *process / *thread get signaled events (ClosePseudoConsole waits on
 * the "process").  1 = handled. */
int console_pty_conhost_hook(const char *path, const WCHAR *cmd, int cmd_chars, HANDLE std_in, HANDLE std_out,
                             const ULONG *num, const WCHAR *title, int title_chars, HANDLE *process, HANDLE *thread) {
    extern NTSTATUS __stdcall NtCreateEvent(HANDLE *, ACCESS_MASK, void *, int, unsigned char);
    extern NTSTATUS __stdcall NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, ACCESS_MASK, ULONG, ULONG);
    extern int _snprintf(char *, size_t, const char *, ...);
    extern int ntdll_get_named_pipe_handle_info(HANDLE, int *, ULONG *, ULONG *);
    int plen = 0, server = 0, sig = 0, w = 80, h = 25, i, reader = 0;
    const char *image;
    while (path[plen]) plen++;
    if (con_path_is(path, plen, "conhost.exe")) image = "conhost.exe";
    else if (con_path_is(path, plen, "openconsole.exe")) image = "OpenConsole.exe";
    else return 0;
    if (!cmd || !con_wnum(cmd, cmd_chars, "--server ", 1, &server)) {
        char line[96];
        _snprintf(line, sizeof(line) - 1, "[CONPTY] %s started without --server: not a pseudo console\n", image);
        line[sizeof(line) - 1] = 0;
        myos_print(line);
        return 0;
    }
    i = con_pty_index((HANDLE)(intptr_t)server, CON_PTY_SERVER);
    if (!con_wnum(cmd, cmd_chars, "--width ", 0, &w)) {             /* kernelbase's alloc_console */
        int headless = 0, k;
        for (k = 0; k + 10 <= cmd_chars && !headless; k++) headless = con_wis(cmd + k, "--headless");
        if (i >= 0) { con_pty[i].ready = 0; con_pty[i].in_ep = con_pty[i].out_ep = -1; }
        con_alloc(headless, num, title, title_chars);
        if (process) NtCreateEvent(process, 0x1F0003, NULL, 0, TRUE);
        if (thread) NtCreateEvent(thread, 0x1F0003, NULL, 0, TRUE);
        return 1;
    }
    if (i < 0) {
        char line[96];
        _snprintf(line, sizeof(line) - 1, "[CONPTY] %s for server 0x%x: not one of ours\n", image, server);
        line[sizeof(line) - 1] = 0;
        myos_print(line);
    }
    if (i >= 0) {
        con_wnum(cmd, cmd_chars, "--width ", 0, &w);
        con_wnum(cmd, cmd_chars, "--height ", 0, &h);
        con_pty[i].cols = w; con_pty[i].rows = h;
        con_pty[i].in_ep = con_pty[i].out_ep = -1;
        /* our own copies: kernelbase closes its handles once conhost runs */
        if (std_in && NtDuplicateObject((HANDLE)-1, std_in, (HANDLE)-1, &con_pty[i].in, 0, 0, 2) == STATUS_SUCCESS)
            ntdll_get_named_pipe_handle_info(con_pty[i].in, &con_pty[i].in_ep, NULL, NULL);
        if (std_out && NtDuplicateObject((HANDLE)-1, std_out, (HANDLE)-1, &con_pty[i].out, 0, 0, 2) == STATUS_SUCCESS)
            ntdll_get_named_pipe_handle_info(con_pty[i].out, &con_pty[i].out_ep, NULL, NULL);
        con_pty[i].ready = con_pty[i].in_ep >= 0 && con_pty[i].out_ep >= 0;
        if (con_wnum(cmd, cmd_chars, "--signal ", 1, &sig) && sig)
            reader = con_pty_start_signal_reader(i, (HANDLE)(intptr_t)sig);
        {
            char line[200];
            _snprintf(line, sizeof(line) - 1, "[CONPTY] pseudo console %d (%s): %dx%d, pipes %d/%d%s%s\n", i, image,
                      w, h, con_pty[i].in_ep, con_pty[i].out_ep, con_pty[i].ready ? "" : " (not named pipes: unsupported)",
                      reader ? ", signal reader" : sig ? ", no signal reader" : "");
            line[sizeof(line) - 1] = 0;
            myos_print(line);
        }
    }
    if (process) NtCreateEvent(process, 0x1F0003, NULL, 0, TRUE);
    if (thread) NtCreateEvent(thread, 0x1F0003, NULL, 0, TRUE);
    return 1;
}
/* NtClose of a pseudo console handle.  kernelbase closes the server right after "starting conhost"
 * and the reference last in ClosePseudoConsole: the reference ends the pseudo console here - our
 * copies of the two pipe ends go (the program reading the output pipe sees its end once the
 * children have gone too).  A child's ntdll has an empty table, its close of the inherited
 * reference value does nothing. */
void console_pty_close(HANDLE h) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    extern NTSTATUS __stdcall NtClose(HANDLE);
    if ((intptr_t)h == MYOS_NTH_CONSOLE_CONN) { con_free(); return; }
    int i = con_pty_index(h, CON_PTY_REF);
    if (i < 0 || !con_pty[i].used) return;
    HANDLE in = con_pty[i].in, out = con_pty[i].out;
    con_pty[i].in = con_pty[i].out = 0;
    con_pty[i].ready = 0;
    con_pty[i].in_ep = con_pty[i].out_ep = -1;
    __sync_synchronize();
    con_pty[i].used = 0;
    if (in) NtClose(in);
    if (out) NtClose(out);
}

/* ResizePseudoConsole (kernelbase, wine/patches/0010): the new size for the children attached to
 * the pseudo console behind this reference; 1 = it is one of ours */
static int console_pty_resize(HANDLE h, int cols, int rows) {
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    int i = con_pty_index(h, CON_PTY_REF);
    if (i < 0 || !con_pty[i].used || cols < 1 || rows < 1) return 0;
    con_pty_apply_size(i, con_pty[i].gen, cols, rows);
    return 1;
}

/* 1 = the ConsoleHandle of a child's parameters is a pseudo console of this process */
int console_pty_is_ref(HANDLE console_handle) {
    int i = con_pty_index((HANDLE)myos_nth_canon(console_handle), CON_PTY_REF);
    return i >= 0 && con_pty[i].ready;
}

/* before a child starts: a pseudo console reference as its ConsoleHandle hands it the pipes */
void console_pty_prepare_child(HANDLE console_handle) {
    console_handle = (HANDLE)myos_nth_canon(console_handle);   /* tag bits (A4 step 3) */
    int i = con_pty_index(console_handle, CON_PTY_REF);
    if (i < 0 || !con_pty[i].ready) return;
    myos_pty_attach_next(con_pty[i].in_ep, con_pty[i].out_ep, con_pty[i].cols, con_pty[i].rows);
}

/* ============================================================================
 * Console IOCTL dispatch
 * ============================================================================ */
static NTSTATUS con_done(PIO_STATUS_BLOCK io, ULONG info) {
    if (io) { io->Status = STATUS_SUCCESS; io->Information = info; }
    return STATUS_SUCCESS;
}

NTSTATUS console_ioctl(
    HANDLE FileHandle,
    PIO_STATUS_BLOCK IoStatusBlock,
    ULONG IoControlCode,
    PVOID InputBuffer, ULONG InputBufferLength,
    PVOID OutputBuffer, ULONG OutputBufferLength)
{
    FileHandle = (HANDLE)myos_nth_canon(FileHandle);   /* tag bits (A4 step 3) */
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "console_ioctl");
    DBG_ARG_HEX("FileHandle", FileHandle);
    DBG_SEP(); DBG_ARG_UINT("IoControlCode", IoControlCode);
    DBG_END_ARGS();
    /* a redirected std pipe is no console: GetConsoleMode, GetConsoleScreenBufferInfo,
     * WriteConsole ... fail with ERROR_INVALID_HANDLE as on a pipe (programs fall back to WriteFile) */
    if (console_is_std_pipe(FileHandle)) return STATUS_INVALID_HANDLE;
    if (con_none && IoControlCode != MY_IOCTL_BIND_PID && IoControlCode != 0x00501FC0) return STATUS_INVALID_HANDLE;
    switch (IoControlCode) {

    case 0x00501FC0: {                                       /* MyOS: ResizePseudoConsole, CTL_CODE(FILE_DEVICE_CONSOLE, 0x7f0, METHOD_BUFFERED, FILE_ANY_ACCESS) */
        if (!InputBuffer || InputBufferLength < 4) return STATUS_INVALID_PARAMETER;
        const short *sz = (const short *)InputBuffer;
        if (!console_pty_resize(FileHandle, sz[0], sz[1])) return STATUS_INVALID_HANDLE;
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_GET_MODE: {
        if (!OutputBuffer || OutputBufferLength < sizeof(ULONG))
            return STATUS_BUFFER_TOO_SMALL;
        /* a redirected stream is no console: GetConsoleMode fails like on Windows, so programs
         * (Python, git, cmd.exe's prompts) see a pipe and do not prompt, colour or echo */
        int redir = con_redir();
        if ((console_is_input(FileHandle) && (redir & 1)) || (!console_is_input(FileHandle) && (redir & 2)))
            return STATUS_INVALID_HANDLE;
        *(ULONG *)OutputBuffer = console_is_input(FileHandle) ? console_input_mode : console_output_mode;
        return con_done(IoStatusBlock, sizeof(ULONG));
    }

    case MY_IOCTL_SET_MODE: {
        if (!InputBuffer || InputBufferLength < sizeof(ULONG))
            return STATUS_INVALID_PARAMETER;
        ULONG mode = *(ULONG *)InputBuffer;
        if (console_is_input(FileHandle)) console_input_mode = mode;
        else {
            /* VT sequences are understood by the GUI terminal only: elsewhere programs fall back
             * to the console functions (libuv, PowerShell test this exactly so) */
            if ((mode & CON_OUT_VT) && !con_is_term()) return STATUS_INVALID_PARAMETER;
            console_output_mode = mode;
        }
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_IS_UNIX:
        return STATUS_NOT_SUPPORTED;

    case MY_IOCTL_READ_CONSOLE:
    case MY_IOCTL_READ_CONSOLE_CTRL: {
        /* READ_CONSOLE_CONTROL: DWORD wakeup mask + initial characters in, DWORD key state + text out */
        int ctl = IoControlCode == MY_IOCTL_READ_CONSOLE_CTRL;
        char *outp = (char *)OutputBuffer;
        ULONG cap = OutputBufferLength;
        if (ctl) { if (!outp || cap < 4) return STATUS_BUFFER_TOO_SMALL; *(uint32_t *)outp = 0; outp += 4; cap -= 4; }
        if (!outp || cap < sizeof(WCHAR)) return STATUS_BUFFER_TOO_SMALL;
        if (con_pty_gone && con_line_pos >= con_line_len) return con_broken(IoStatusBlock);
        int n = con_read_line_wide((WCHAR *)outp, cap / sizeof(WCHAR) > 1024 ? 1024 : (int)(cap / sizeof(WCHAR)));
        if (n == 0 && con_pty_gone) return con_broken(IoStatusBlock);
        return con_done(IoStatusBlock, (ULONG)n * sizeof(WCHAR) + (ctl ? 4 : 0));
    }

    case MY_IOCTL_READ_FILE: {
        if (!OutputBuffer || OutputBufferLength < 1)
            return STATUS_BUFFER_TOO_SMALL;
        int n;
        if (con_is_pty()) {                                 /* typed as UTF-8: as it is, or one byte for a character */
            if (console_input_cp == 65001) n = con_read_line_bytes((char *)OutputBuffer, (int)OutputBufferLength);
            else {
                WCHAR w[512];
                char *o = (char *)OutputBuffer;
                n = con_read_line_wide(w, OutputBufferLength < 512 ? (int)OutputBufferLength : 512);
                for (int i = 0; i < n; i++) o[i] = con_to_cp((uint16_t)w[i]);
            }
        } else if (console_input_cp == 65001) {             /* Latin-1 keys -> UTF-8 */
            char tmp[512];
            ULONG want = OutputBufferLength / 2;
            if (want < 1) want = 1;
            if (want > sizeof(tmp)) want = sizeof(tmp);
            int m = con_read_line_bytes(tmp, (int)want), k = 0;
            char *o = (char *)OutputBuffer;
            for (int i = 0; i < m && k < (int)OutputBufferLength - 1; i++) {
                unsigned char c = (unsigned char)tmp[i];
                if (c < 0x80) o[k++] = (char)c; else { o[k++] = (char)(0xC0 | (c >> 6)); o[k++] = (char)(0x80 | (c & 0x3F)); }
            }
            n = k;
        } else n = con_read_line_bytes((char *)OutputBuffer, (int)OutputBufferLength);
        if (n == 0 && con_pty_gone) return con_broken(IoStatusBlock);
        return con_done(IoStatusBlock, (ULONG)n);
    }

    case MY_IOCTL_READ_INPUT: {                              /* ReadConsoleInputW: blocks for one record */
        con_rec *r = (con_rec *)OutputBuffer;
        ULONG max = OutputBufferLength / sizeof(con_rec), got = 0;
        int wait = !(InputBuffer && InputBufferLength >= sizeof(ULONG) && (*(const ULONG *)InputBuffer & 2));   /* ReadConsoleInputEx, NOWAIT (Wine patch 0163) */
        if (!r || !max) return STATUS_BUFFER_TOO_SMALL;
        if (con_resize_record(&r[got])) got++;
        while (got < max && con_next_key(&r[got], got == 0 && wait)) got++;
        if (got == 0 && !wait && con_pty_check_gone()) return con_broken(IoStatusBlock);
        if (got == 0 && con_pty_gone) return con_broken(IoStatusBlock);
        return con_done(IoStatusBlock, got * sizeof(con_rec));
    }

    case MY_IOCTL_PEEK:                                      /* PeekConsoleInputW: nothing is taken */
    case MY_IOCTL_GET_INPUT_COUNT: {                         /* GetNumberOfConsoleInputEvents */
        /* an input-buffer request: a screen buffer does not answer it, as on Windows.  Python tells
         * console input from output handles by exactly this call (_get_console_type) */
        if (console_is_output(FileHandle)) return STATUS_INVALID_HANDLE;
        int count_only = IoControlCode == MY_IOCTL_GET_INPUT_COUNT;
        con_rec tmp, *r = count_only ? 0 : (con_rec *)OutputBuffer;
        WCHAR second = con_second;
        ULONG max = count_only ? 0x7FFFFFFF : OutputBufferLength / sizeof(con_rec), got = 0;
        if (count_only && (!OutputBuffer || OutputBufferLength < sizeof(ULONG))) return STATUS_BUFFER_TOO_SMALL;
        unsigned char b[64];
        int n = myos_console_peek((char *)b, sizeof(b)), i = 0;
        if (n <= 0 && con_pty_check_gone()) return con_broken(IoStatusBlock);
        while ((second || i < n) && got < max) {
            con_rec *to = r ? &r[got] : &tmp;
            if (second) { con_key_char(to, 0); to->ch = second; second = 0; }
            else i += con_parse_key(b + i, n - i, to, &second);
            got++;
        }
        if (count_only) { *(ULONG *)OutputBuffer = got; return con_done(IoStatusBlock, sizeof(ULONG)); }
        return con_done(IoStatusBlock, got * sizeof(con_rec));
    }

    case MY_IOCTL_FLUSH: {                                   /* FlushConsoleInputBuffer */
        unsigned char b[64];
        int n;
        while ((n = myos_console_peek((char *)b, sizeof(b))) > 0)
            for (int i = 0; i < n; i++) myos_getkey();
        con_line_len = con_line_pos = 0;
        con_second = 0;
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_WRITE_INPUT: {                             /* WriteConsoleInputW: keys for ourselves */
        const con_rec *r = (const con_rec *)InputBuffer;
        ULONG cnt = InputBufferLength / sizeof(con_rec);
        uint32_t pid = (uint32_t)myos_get_pid();
        for (ULONG i = 0; i < cnt; i++) {
            if (r[i].type != 1 || !r[i].down) continue;
            if (r[i].ch && r[i].ch < 0x100) myos_send_key(pid, (char)r[i].ch);
            else {
                const char *seq = 0;
                switch (r[i].vk) {
                case 0x26: seq = "\033[A"; break; case 0x28: seq = "\033[B"; break;
                case 0x27: seq = "\033[C"; break; case 0x25: seq = "\033[D"; break;
                case 0x24: seq = "\033[H"; break; case 0x23: seq = "\033[F"; break;
                case 0x2E: seq = "\033[3~"; break;
                }
                for (; seq && *seq; seq++) myos_send_key(pid, *seq);
            }
        }
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_WRITE_CONSOLE: {
        /* zero characters succeed as on Windows (WriteConsoleW(h, L"", 0, ...) is a console test) */
        if (!InputBufferLength) return con_done(IoStatusBlock, 0);
        if (!InputBuffer || InputBufferLength < sizeof(WCHAR))
            return STATUS_INVALID_PARAMETER;
        ULONG nchars = InputBufferLength / sizeof(WCHAR);
        con_write_wide((const WCHAR *)InputBuffer, nchars);
        return con_done(IoStatusBlock, nchars * sizeof(WCHAR));
    }

    case MY_IOCTL_WRITE_FILE: {
        if (!InputBufferLength) return con_done(IoStatusBlock, 0);
        if (!InputBuffer)
            return STATUS_INVALID_PARAMETER;
        con_write_bytes((const char *)InputBuffer, InputBufferLength);
        return con_done(IoStatusBlock, InputBufferLength);
    }

    case MY_IOCTL_GET_OUTPUT_INFO: {
        if (!OutputBuffer || OutputBufferLength < 36)
            return STATUS_BUFFER_TOO_SMALL;
        myos_console_info_t ci;
        con_get_info(&ci);
        short *out = (short *)OutputBuffer;
        memset(OutputBuffer, 0, OutputBufferLength);
        out[0] = console_cursor_size;
        out[1] = console_cursor_visible;
        out[2] = (short)ci.cursor_x;
        out[3] = (short)ci.cursor_y;
        out[4] = (short)ci.cols;                             /* the buffer is the window: no scrollback */
        out[5] = (short)ci.rows;
        out[6] = console_attr;
        out[7] = 0xF5;                                       /* popup attributes */
        out[8] = 0; out[9] = 0;
        out[10] = (short)(ci.cols - 1);
        out[11] = (short)(ci.rows - 1);
        out[12] = (short)ci.cols;
        out[13] = (short)ci.rows;
        out[14] = 8; out[15] = 16; out[16] = 400; out[17] = 0;
        if (OutputBufferLength >= 100) {                     /* colour table: the GUI terminal's (Campbell) */
            static const unsigned int campbell[16] = {
                0x0C0C0C, 0xDA3700, 0x0EA113, 0xDD963A, 0x1F0FC5, 0x981788, 0x009CC1, 0xCCCCCC,
                0x767676, 0xFF783B, 0x0CC616, 0xD6D661, 0x5648E7, 0x9E00B4, 0xA5F1F9, 0xF2F2F2 };
            memcpy((char *)OutputBuffer + 36, campbell, sizeof(campbell));
        }
        console_last_cols = ci.cols; console_last_rows = ci.rows;
        return con_done(IoStatusBlock, OutputBufferLength >= 100 ? 100 : 36);
    }

    case MY_IOCTL_SET_OUTPUT_INFO: {
        if (!InputBuffer || InputBufferLength < sizeof(unsigned int))
            return STATUS_INVALID_PARAMETER;
        unsigned int mask = *(unsigned int *)InputBuffer;
        const short *info = (const short *)((const char *)InputBuffer + sizeof(unsigned int));
        char seq[64];
        if (mask & 0x0001) {                                 /* CURSOR_GEOM */
            console_cursor_size = info[0];
            console_cursor_visible = info[1];
            if (con_is_term()) con_puts(info[1] ? "\033[?25h" : "\033[?25l");
        }
        if (mask & 0x0002) {                                 /* CURSOR_POS */
            if (con_is_term()) con_moveto(info[2], info[3]);
            else myos_set_cursor(info[2], info[3]);
        }
        if (mask & 0x0008) {                                 /* ATTR */
            console_attr = info[6];
            if (con_is_term()) con_put(seq, con_sgr(console_attr, seq));
            else myos_set_color((unsigned char)console_attr);
        }
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_FILL_OUTPUT: {                             /* FillConsoleOutputCharacter / Attribute */
        if (!InputBuffer || InputBufferLength < 24) return STATUS_INVALID_PARAMETER;
        const int *p = (const int *)InputBuffer;
        int x = p[0], y = p[1], mode = p[2], count = p[3];
        WCHAR ch = *(const WCHAR *)((const char *)InputBuffer + 20);
        short attr = *(const short *)((const char *)InputBuffer + 22);
        if (con_is_term() && mode != 1 && count > 0) {       /* characters (attributes alone cannot be set again) */
            myos_console_info_t ci;
            con_get_info(&ci);
            char seq[96], u[8];
            int ul = con_utf8((uint16_t)ch, u);
            con_puts("\0337");
            if (mode == 2) con_put(seq, con_sgr(attr, seq));
            while (count > 0 && y < ci.rows) {
                int n = ci.cols - x;
                if (n > count) n = count;
                if (n <= 0) break;
                con_moveto(x, y);
                if (ch == ' ') {                             /* erase n characters */
                    char t[12];
                    con_itoa(n, t);
                    con_puts("\033["); con_puts(t); con_puts("X");
                } else for (int i = 0; i < n; i++) con_put(u, ul);
                count -= n; x = 0; y++;
            }
            con_puts("\0338");
        }
        if (OutputBuffer && OutputBufferLength >= sizeof(unsigned int)) *(unsigned int *)OutputBuffer = (unsigned int)p[3];
        return con_done(IoStatusBlock, OutputBuffer ? sizeof(unsigned int) : 0);
    }

    case MY_IOCTL_WRITE_OUTPUT: {                            /* WriteConsoleOutputW and friends */
        if (!InputBuffer || InputBufferLength < 16) return STATUS_INVALID_PARAMETER;
        const unsigned int *p = (const unsigned int *)InputBuffer;
        int x = (int)p[0], y = (int)p[1], mode = (int)p[2], width = (int)p[3];
        const char *data = (const char *)InputBuffer + 16;
        int bytes = (int)InputBufferLength - 16;
        int esz = mode == 2 ? 4 : 2;                         /* CHAR_INFO or WCHAR / WORD */
        int count = bytes / esz;
        myos_console_info_t ci;
        con_get_info(&ci);
        int w = width > 0 ? width : (count > 0 ? count : 1);
        int h = width > 0 ? (count + width - 1) / width : 1;
        if (con_is_term() && mode != 1 && count > 0) {
            char seq[64], buf[512];
            int k = 0;
            short last = -1;
            con_puts("\0337");
            for (int row = 0; row < h; row++) {
                int cx = x, cy = y + row, n = width > 0 ? width : count;
                if (width == 0) { cx = x; cy = y; }
                if (cy >= ci.rows) break;
                con_moveto(cx, cy);
                for (int i = 0; i < n; i++) {
                    int idx = row * (width > 0 ? width : 0) + i;
                    if (idx >= count) break;
                    uint16_t c = *(const uint16_t *)(data + idx * esz);
                    if (mode == 2) {
                        short a = *(const short *)(data + idx * esz + 2);
                        if (a != last) { if (k) { con_put(buf, k); k = 0; } con_put(seq, con_sgr(a, seq)); last = a; }
                    }
                    if (k > (int)sizeof(buf) - 5) { con_put(buf, k); k = 0; }
                    k += con_utf8(c ? c : ' ', buf + k);
                    if (width == 0 && cx + i + 1 >= ci.cols) { con_put(buf, k); k = 0; break; }
                }
                if (k) { con_put(buf, k); k = 0; }
            }
            con_put(seq, con_sgr(console_attr, seq));
            con_puts("\0338");
        }
        if (OutputBuffer && OutputBufferLength >= 8) {       /* the rectangle that was written */
            short *rc = (short *)OutputBuffer;
            rc[0] = (short)x; rc[1] = (short)y;
            rc[2] = (short)(x + w - 1); rc[3] = (short)(y + h - 1);
            if (rc[2] > ci.cols - 1) rc[2] = (short)(ci.cols - 1);
            if (rc[3] > ci.rows - 1) rc[3] = (short)(ci.rows - 1);
            return con_done(IoStatusBlock, 8);
        }
        if (OutputBuffer && OutputBufferLength >= sizeof(unsigned int)) {
            *(unsigned int *)OutputBuffer = (unsigned int)count;
            return con_done(IoStatusBlock, sizeof(unsigned int));
        }
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_READ_OUTPUT: {                             /* the window cannot be read back: blanks */
        if (!OutputBuffer) return STATUS_BUFFER_TOO_SMALL;
        unsigned int mode = (InputBuffer && InputBufferLength >= 12) ? ((const unsigned int *)InputBuffer)[2] : 2;
        uint16_t *o = (uint16_t *)OutputBuffer;
        ULONG n = OutputBufferLength / 2;
        for (ULONG i = 0; i < n; i++) o[i] = mode == 1 ? 0x07 : (mode == 2 ? ((i & 1) ? 0x07 : ' ') : ' ');
        return con_done(IoStatusBlock, OutputBufferLength);
    }

    case MY_IOCTL_SCROLL: {                                  /* ScrollConsoleScreenBuffer: whole rows */
        if (!InputBuffer || InputBufferLength < 24) return STATUS_INVALID_PARAMETER;
        const short *s = (const short *)InputBuffer;         /* scroll L T R B, origin X Y, clip L T R B, fill */
        myos_console_info_t ci;
        con_get_info(&ci);
        int top = s[1], bottom = s[3], dy = s[5] - s[1];
        if (con_is_term() && s[0] <= 0 && s[2] >= ci.cols - 1 && s[4] == 0 && dy != 0) {
            int t = dy < 0 ? top + dy : top, b = dy < 0 ? bottom : bottom + dy;
            char seq[64], n1[12], n2[12], n3[12];
            if (t < 0) t = 0;
            if (b > ci.rows - 1) b = ci.rows - 1;
            con_itoa(t + 1, n1); con_itoa(b + 1, n2); con_itoa(dy < 0 ? -dy : dy, n3);
            con_puts("\0337\033["); con_puts(n1); con_puts(";"); con_puts(n2); con_puts("r");
            con_put(seq, con_sgr(*(const short *)((const char *)InputBuffer + 22), seq));
            con_puts("\033["); con_puts(n3); con_puts(dy < 0 ? "S" : "T");
            con_puts("\033[r");
            con_put(seq, con_sgr(console_attr, seq));
            con_puts("\0338");
        }
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_GET_INPUT_INFO: {
        if (!OutputBuffer || OutputBufferLength < 8)
            return STATUS_BUFFER_TOO_SMALL;
        unsigned int *info = (unsigned int *)OutputBuffer;
        info[0] = console_input_cp;
        info[1] = console_output_cp;
        return con_done(IoStatusBlock, 8);
    }

    case MY_IOCTL_SET_INPUT_INFO: {
        if (!InputBuffer || InputBufferLength < 12)
            return STATUS_INVALID_PARAMETER;
        const unsigned int *params = (const unsigned int *)InputBuffer;
        if (params[0] & 0x01) console_input_cp = params[1];
        if (params[0] & 0x02) console_output_cp = params[2];
        return con_done(IoStatusBlock, 0);
    }

    case MY_IOCTL_GET_TITLE: {
        /* struct condrv_title_params: the length in characters, then the text; kernelbase takes 8 bytes off the size it gets */
        if (!OutputBuffer || OutputBufferLength < 8) return STATUS_BUFFER_TOO_SMALL;
        unsigned int *title_params = (unsigned int *)OutputBuffer;
        {   /* the console's, whichever of its programs has set it */
            char t[780];
            int64_t tn = myos_console_ctl(MYOS_CONSOLE_GET_TITLE, (uint64_t)-1, (uint64_t)(uintptr_t)t, sizeof(t));
            if (tn >= 0) {
                int wn = myos_utf8_to_wide(t, (int)(tn < (int64_t)sizeof(t) ? tn : (int64_t)sizeof(t) - 1), console_title, 255);
                console_title_len = wn > 0 ? (unsigned)wn : 0;
                console_title[console_title_len] = 0;
            }
        }
        ULONG title_bytes = console_title_len * sizeof(WCHAR);
        title_params[0] = console_title_len;
        ULONG avail = OutputBufferLength - 8;
        if (avail > title_bytes) avail = title_bytes;
        if (avail > 0) memcpy((char *)OutputBuffer + sizeof(unsigned int), console_title, avail);
        return con_done(IoStatusBlock, 8 + avail);
    }

    case MY_IOCTL_SET_TITLE:                                 /* SetConsoleTitleW: the window title */
        con_set_title((const WCHAR *)InputBuffer, InputBuffer ? InputBufferLength / sizeof(WCHAR) : 0);
        return con_done(IoStatusBlock, 0);

    case MY_IOCTL_BEEP:
    case MY_IOCTL_ACTIVATE:
        return con_done(IoStatusBlock, 0);

    case MY_IOCTL_GET_WINDOW: {
        /* GetConsoleWindow (kernelbase reads 4 bytes): a stable value per console that is never a
         * valid Wine window - low word 0x12 lies below FIRST_USER_HANDLE (0x20), so ShowWindow & co
         * fail harmlessly -, and NULL for a process without a console (output into a plain pipe:
         * REMOTE, a redirection), as for a detached process on Windows.  The buffer used to stay
         * unwritten and kernelbase returned 4 bytes of its stack, another "window" per call:
         * Cygwin keys its console state on it (open_shared_console, cons_hwnd[]) and Git Bash hung
         * waiting for a console master thread it never created (2026-11-23). */
        myos_console_info_t ci;
        unsigned int win = 0;
        if (!OutputBuffer || OutputBufferLength < sizeof(win)) return STATUS_BUFFER_TOO_SMALL;
        if (myos_console_get_info(&ci) == 0 && !(ci.flags & 0x24)) {           /* 4: none, 0x20: CREATE_NO_WINDOW */
            unsigned int cid = ((unsigned int)ci.flags >> 8) & 0xFFFF;   /* console + 1; 0 = older kernel */
            win = (cid << 16) | 0x12;
        }
        *(unsigned int *)OutputBuffer = win;
        return con_done(IoStatusBlock, sizeof(win));
    }

    case MY_IOCTL_CTRL_EVENT:
        return STATUS_NOT_SUPPORTED;

    case MY_IOCTL_GET_PROCESS_LIST: {
        /* GetConsoleProcessList: the processes on this console (kernel: the caller first, then the
         * others newest first); STATUS_BUFFER_TOO_SMALL with the needed count in list[0] when the
         * buffer is short - kernelbase returns *list then, and Cygwin asks with room for 1 first.
         * NOT_SUPPORTED made Cygwin free and re-attach its console and give up (Git Bash hung). */
        extern int myos_console_process_list(uint32_t *pids, int max);
        uint32_t pids[128];
        ULONG cap = OutputBuffer ? OutputBufferLength / sizeof(uint32_t) : 0;
        int n = myos_console_process_list(pids, 128);
        if (n <= 0) return STATUS_INVALID_HANDLE;                   /* no console */
        if (n > 128) n = 128;
        if ((ULONG)n > cap) {
            if (cap >= 1) ((uint32_t *)OutputBuffer)[0] = (uint32_t)n;
            return STATUS_BUFFER_TOO_SMALL;
        }
        memcpy(OutputBuffer, pids, (size_t)n * sizeof(uint32_t));
        return con_done(IoStatusBlock, (ULONG)n * sizeof(uint32_t));
    }

    case MY_IOCTL_BIND_PID: {
        /* AttachConsole(pid).  In text mode a process keeps the console it has: then the call succeeds when pid is on that
         * console - ATTACH_PARENT_PROCESS whenever there is one.  Cygwin re-attaches to its console owner this way. */
        extern int myos_console_process_list(uint32_t *pids, int max);
        uint32_t pids[128], want;
        int n;
        if (!InputBuffer || InputBufferLength < sizeof(uint32_t)) return STATUS_INVALID_PARAMETER;
        want = *(uint32_t *)InputBuffer;
        if (con_none) { NTSTATUS st = con_attach(want); return st == STATUS_SUCCESS ? con_done(IoStatusBlock, 0) : st; }
        n = myos_console_process_list(pids, 128);
        if (n <= 0) return STATUS_INVALID_HANDLE;
        if (n > 128) n = 128;
        if (want == 0xFFFFFFFFu) return con_done(IoStatusBlock, 0);
        for (int i = 0; i < n; i++)
            if (pids[i] == want) return con_done(IoStatusBlock, 0);
        return STATUS_INVALID_HANDLE;
    }

    default:
        return STATUS_NOT_SUPPORTED;
    }
}

/* ============================================================================
 * Console read/write (called from NtReadFile/NtWriteFile for console handles)
 * ============================================================================ */
NTSTATUS console_read(HANDLE h, PVOID Buffer, ULONG Length, PIO_STATUS_BLOCK IoStatusBlock)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "console_read");
    DBG_ARG_HEX("h", h);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_END_ARGS();
    if ((intptr_t)h == CONSOLE_STD_PIPE_IN) return std_in_read(Buffer, Length, IoStatusBlock);
    if (con_none && !console_is_std_pipe(h)) return STATUS_INVALID_HANDLE;
    if (console_is_std_pipe(h)) return STATUS_ACCESS_DENIED;     /* the write end of a pipe */
    return console_ioctl(h, IoStatusBlock, MY_IOCTL_READ_FILE, NULL, 0, Buffer, Length);
}

NTSTATUS console_write(HANDLE h, const void *Buffer, ULONG Length, PIO_STATUS_BLOCK IoStatusBlock)
{
    h = (HANDLE)myos_nth_canon(h);   /* tag bits (A4 step 3) */
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "console_write");
    DBG_ARG_HEX("h", h);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_END_ARGS();
    if ((intptr_t)h == CONSOLE_STD_PIPE_ERR) {
        /* the redirected stderr: its own pipe when the shell gave it one, else the stdout stream
         * (the kernel decides); raw bytes like any pipe */
        if (Length && myos_stderr_write(Buffer, (int)Length) < 0) {
            if (IoStatusBlock) { IoStatusBlock->Status = STATUS_PIPE_BROKEN; IoStatusBlock->Information = 0; }
            return STATUS_PIPE_BROKEN;
        }
    } else if (con_none && !console_is_std_pipe(h)) return STATUS_INVALID_HANDLE;
    else if (Length) con_write_bytes((const char *)Buffer, Length);
    if (IoStatusBlock) {
        IoStatusBlock->Status = STATUS_SUCCESS;
        IoStatusBlock->Information = Length;
    }
    return STATUS_SUCCESS;
}
