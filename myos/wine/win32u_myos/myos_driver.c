/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * myos_driver.c — MyOS display driver for Wine win32u
 *
 * Implements struct user_driver_funcs to bridge Wine's windowing
 * system to the MyOS Window Manager.
 *
 * Rendering strategy:
 * - Top-level Wine windows get a real MyOS WM window (with titlebar, drag, etc.)
 * - Wine renders to a DIB surface; flush copies DIB → WM canvas shared memory
 * - WM composites all windows onto the framebuffer
 * - Without an active WM, visible Wine windows are refused instead of drawing
 *   directly to the framebuffer behind the shell.
 */

#include <stdint.h>
#include "../ntdll_myos/ntdll_myos_arch.h"
#include <string.h>
#include <stdlib.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winternl.h"
#include "ntstatus.h"
#include "wine/gdi_driver.h"
#include "wine/opengl_driver.h"

/* ========================================================================
 * MyOS syscall imports (from myos.dll / myos_thunks.c)
 * ======================================================================== */

__declspec(dllimport) int myos_print(const char *str);
__declspec(dllimport) int myos_get_fb_info(void *info_buf);
__declspec(dllimport) int myos_display_ctl(int op, unsigned int value);
__declspec(dllimport) const char *myos_getenv(const char *key);
__declspec(dllimport) int myos_is_gui_active(void);
__declspec(dllimport) int myos_get_mouse_state(void *state_buf);
__declspec(dllimport) int myos_haskey(void);
__declspec(dllimport) int myos_getkey(void);
__declspec(dllimport) void myos_task_yield(void);
__declspec(dllimport) uint64_t myos_timer_get_monotonic_us(void);
__declspec(dllimport) void *myos_alloc_shared(unsigned int size);
__declspec(dllimport) int myos_get_pid(void);
__declspec(dllimport) int myos_thread_self(void);
__declspec(dllimport) int myos_register_window(unsigned int win_id);
__declspec(dllimport) int myos_unregister_window(unsigned int win_id);

extern int myos_win32u_get_cursor_pos_fast( int *x, int *y );
extern int myos_win32u_get_input_state_fast( unsigned int *foreground,
                                             unsigned int *focus,
                                             unsigned int *active,
                                             unsigned int *capture );

#ifndef MYOS_WINE_HOTPATH_DEBUG
#define MYOS_WINE_HOTPATH_DEBUG 0
#endif

#if MYOS_WINE_HOTPATH_DEBUG
#define MYOS_HOTPATH_DBG(...) DbgPrint(__VA_ARGS__)
#else
#define MYOS_HOTPATH_DBG(...) do { } while (0)
#endif

#ifndef MYOS_WINE_WINDOW_PROBE
#define MYOS_WINE_WINDOW_PROBE 0
#endif

static int myos_window_probe_left = 120;

static void myos_window_probe(const char *line)
{
#if MYOS_WINE_WINDOW_PROBE
    if (!line || myos_window_probe_left <= 0) return;
    myos_window_probe_left--;
    myos_print(line);
#else
    (void)line;
#endif
}

static int wine_combo_log_enabled(void)
{
    return MYOS_WINE_DEBUG && MYOS_WINE_HOTPATH_DEBUG;
}

#define WINE_COMBO_LOGF(fmt, ...) do {                                      \
    if (wine_combo_log_enabled()) {                                         \
        char _combo_msg[640];                                               \
        uint64_t _combo_us = myos_timer_get_monotonic_us();                 \
        snprintf(_combo_msg, sizeof(_combo_msg),                            \
                 "[WINE-COMBO:DRV t=%llu.%03llu] " fmt "\n",              \
                 _combo_us / 1000000ULL, (_combo_us / 1000ULL) % 1000ULL,  \
                 ##__VA_ARGS__);                                            \
        myos_print(_combo_msg);                                             \
    }                                                                       \
} while (0)

__declspec(dllimport) int myos_input_ctl(int op, unsigned long long arg);
__declspec(dllimport) void myos_task_sleep(unsigned int ticks);
__declspec(dllimport) int myos_msgq_create(const char *name);
__declspec(dllimport) int myos_msgq_open(const char *name);
__declspec(dllimport) int myos_msgq_send(int qid, unsigned int type, const void *buf, unsigned int size);
__declspec(dllimport) int myos_msgq_recv(int qid, unsigned int filter, void *buf,
                                          unsigned int max_size, unsigned int *out_type,
                                          unsigned int *out_sender);
__declspec(dllimport) int myos_msgq_try_recv(int qid, unsigned int filter, void *buf,
                                              unsigned int max_size, unsigned int *out_type,
                                              unsigned int *out_sender);
__declspec(dllimport) int myos_msgq_close(int qid);
__declspec(dllimport) int myos_msgq_grant(int qid, unsigned int pid);
__declspec(dllimport) int myos_msgq_creator_pid(int qid);
__declspec(dllimport) int myos_handle_wrap(int type, int subsystem_id);
__declspec(dllimport) int myos_handle_close(int handle);
__declspec(dllimport) int myos_msgq_try_send(int qid, unsigned int type, const void *buf, unsigned int size);
typedef struct
{
    uint32_t flags;
    uint32_t capset_id;
    uint32_t capset_version;
    uint32_t capset_size;
    uint32_t scanout_width;
    uint32_t scanout_height;
    uint32_t max_submit_size;
} myos_gpu3d_info_t;

#define MYOS_GPU3D_INFO_DEVICE_PRESENT 0x00000001u
#define MYOS_GPU3D_INFO_VIRGL_ENABLED  0x00000004u
#define MYOS_GPU3D_INFO_DEVICE_FAILED  0x00000100u

__declspec(dllimport) int myos_gpu3d_query(myos_gpu3d_info_t *info);
#include "../../userland/gpu_uapi.h"
__declspec(dllimport) int64_t myos_gpu_ctl(int op, uint64_t arg);
extern NTSTATUS send_hardware_message( HWND hwnd, UINT flags, const INPUT *input, LPARAM lparam );
extern BOOL WINAPI NtUserRedrawWindow( HWND hwnd, const RECT *rect, HRGN hrgn, UINT flags );
extern BOOL WINAPI NtUserSetWindowPos( HWND hwnd, HWND after, INT x, INT y,
                                       INT cx, INT cy, UINT flags );
extern HBITMAP WINAPI NtGdiCreateBitmap( INT width, INT height, UINT planes,
                                         UINT bpp, const void *bits );
extern int myos_win32u_set_window_pos_msg_fast( unsigned int handle,
                                                unsigned int previous,
                                                int x, int y, int cx, int cy,
                                                unsigned int flags );
extern int myos_win32u_window_owner_tid_fast( unsigned int handle,
                                              unsigned int *owner_tid );
extern DWORD get_window_thread( HWND hwnd, DWORD *process );
extern struct client_surface *nulldrv_client_surface_create( HWND hwnd );

#define WINE_STARTUP_LOG_COMPONENT "DRV"
#include "startup_log.h"
#include "present_place.h"
/* thread id from TEB.ClientId.UniqueThread (gs:0x48) without a syscall; 0 if unset */
static inline int myos_fast_tid(void)
{
    uintptr_t v;
    v = myos_arch_fast_tid();
    return (int)v;
}

static uint64_t myos_driver_kuser_interrupt_time_100ns(void)
{
    volatile unsigned char *page = (volatile unsigned char *)(uintptr_t)0x7ffe0000ULL;
    int32_t high1, high2;
    uint32_t low;

    do {
        high1 = *(volatile int32_t *)(page + 0x00c);
        low = *(volatile uint32_t *)(page + 0x008);
        high2 = *(volatile int32_t *)(page + 0x010);
    } while (high1 != high2);

    return ((uint64_t)(uint32_t)high1 << 32) | low;
}

static uint64_t myos_driver_monotonic_us(void)
{
    uint64_t now_100ns = myos_driver_kuser_interrupt_time_100ns();
    if (!now_100ns) return myos_timer_get_monotonic_us();
    return now_100ns / 10ULL;
}

#define myos_timer_get_monotonic_us myos_driver_monotonic_us

/* ========================================================================
 * WM Protocol definitions (duplicated from wm_proto.h — Wine build uses
 * -nostdinc so we can't include it directly)
 * ======================================================================== */

#define WM_CMD_QUEUE_NAME       "wm_cmd"

/* Command types */
#define WM_CMD_CREATE_WINDOW    1
#define WM_CMD_DESTROY_WINDOW   2
#define WM_CMD_SET_TITLE        3
#define WM_CMD_MOVE_WINDOW      4
#define WM_CMD_RESIZE_WINDOW    5
#define WM_CMD_FOCUS_WINDOW     6
#define WM_CMD_SHOW_WINDOW      7
#define WM_CMD_HIDE_WINDOW      8
#define WM_CMD_INVALIDATE       9
#define WM_CMD_SET_CURSOR       24
#define WM_CMD_GET_CANVAS       25
#define WM_CMD_MINIMIZE_WINDOW  26
#define WM_CMD_SET_TOPMOST      27
#define WM_CMD_BEGIN_CAPTION_DRAG 39
#define WM_CMD_MAX_HOVER        48
#define WM_CMD_OWN_SCREEN       56
#define WM_CMD_FRAME_STATE      57
#define WM_CMD_RIDE             58      /* this window is seen as a part of another program's window (wm_cmd_ride_t) */
#define WM_CMD_HOST_HWND        49      /* tells the window manager whose window it shows (userland/front_order.h) */
#define WM_CMD_SET_NC_TOP       30
#define WM_CMD_SET_ALPHA        33
#define WM_CMD_SET_CORNERS 53               /* userland/gui/wm_proto.h */
#define WM_CMD_SET_FRAMED  54
#define WM_CMD_GET_DROP_FILES   32      /* fetch the files dropped on one of our host windows */
#define WM_REPLY_DROP_FILES    107
#define WM_DROP_FILES_MAX      4000
typedef struct {
    unsigned int reply_type;
    int  x, y;
    int  copy;
    char files[WM_DROP_FILES_MAX];      /* '\n'-separated full paths */
} wm_reply_drop_files_t;

/* Reply types */
#define WM_REPLY_WINDOW_CREATED 102
#define WM_REPLY_CANVAS_INFO    106

/* Window flags */
#define WIN_FLAG_VISIBLE        0x0001
#define WIN_FLAG_DECORATED      0x0002
#define WIN_FLAG_RESIZABLE      0x0004
#define WIN_FLAG_MOVABLE        0x0008
#define WIN_FLAG_CLOSABLE       0x0010
#define WIN_FLAG_POPUP          0x0100
#define WIN_FLAG_MINIMIZABLE    0x0200
#define WIN_FLAG_MAXIMIZABLE    0x0400
#define WIN_FLAG_TASKBAR        0x0800
#define WIN_FLAG_TOPMOST        0x1000
#define WIN_FLAG_FRAMED         0x8000
#define WIN_FLAG_NOACTIVATE     0x10000
#define WIN_FLAG_CLEAR          0x20000
#define WIN_FLAG_DEFAULT_FLAGS  (WIN_FLAG_DECORATED | WIN_FLAG_MOVABLE | \
                                 WIN_FLAG_CLOSABLE | WIN_FLAG_RESIZABLE)

/* Wine style constants used before the regular winuser.h names are always
 * visible in this driver build. */
#define WS_CHILD_             0x40000000L
#define WS_POPUP_             0x80000000L
#define WS_VISIBLE_           0x10000000L
#define WS_CAPTION_           0x00C00000L
#define WS_THICKFRAME_        0x00040000L
#define WS_SYSMENU_           0x00080000L
#define WS_MINIMIZEBOX_       0x00020000L
#define WS_MAXIMIZEBOX_       0x00010000L
#define WS_MAXIMIZE_          0x01000000L
#define WS_EX_TOPMOST_        0x00000008L
#define WS_EX_NOACTIVATE_     0x08000000L
#define WS_EX_TOOLWINDOW_     0x00000080L
#define WS_EX_APPWINDOW_      0x00040000L

/* Cursor types */
#define CURSOR_ARROW            0
#define CURSOR_RESIZE_NS        1
#define CURSOR_RESIZE_EW        2
#define CURSOR_RESIZE_NWSE      3
#define CURSOR_RESIZE_NESW      4
#define CURSOR_NONE             100     /* hidden */
#define CURSOR_IMAGE            101     /* a picture (wm_cmd_cursor_image_t) */
#define WINE_HOST_RESIZE_MARGIN 5

/* Integration mode:
 * Let Wine render the whole window surface, including non-client chrome.
 * The MyOS host window stays undecorated and acts only as a raw surface. */
#define WINE_USE_UNDECORATED_HOST 1
#define MYOS_WM_GEOM_FRAME_INTERVAL_US 33000ULL

/* Event types */
#define EVENT_NONE              0
#define EVENT_KEY_DOWN          1
#define EVENT_KEY_UP            2
#define EVENT_MOUSE_MOVE        3
#define EVENT_MOUSE_DOWN        4
#define EVENT_KEY_ELSEWHERE     0x0FFF  /* gui.h: a press outside this program's windows, for an open menu only */
#define EVENT_KEY_STILL         0x0FFE  /* gui.h: the mouse moved, the pointer could not follow */
#define EVENT_DEACTIVATE        22
#define WM_WINE_MYOS_KEYBOARD   0x80000ff3      /* the window manager gave the window the keyboard or took it (win32u's input.c) */
extern int myos_shim_own_capture( void );       /* server_shim.c: a window of this process has the mouse captured */
#define EVENT_MOUSE_UP          5
#define EVENT_DROP_FILES        19      /* File Manager dropped files on this host window */
#define EVENT_PAINT             6
#define EVENT_CLOSE             7
#define EVENT_RESIZE            8
#define EVENT_FOCUS             9
#define EVENT_BLUR              10
#define EVENT_MOVE              14
#define EVENT_MOUSE_WHEEL       15      /* mouse_dy = notches, positive = down; screen position */
#define EVENT_RESTORE           16
#define EVENT_MINIMIZE          17
#define EVENT_SYSTEM_MENU       18

#ifndef WM_POPUPSYSTEMMENU
#define WM_POPUPSYSTEMMENU      0x0313
#endif

/* Mouse button constants */
#define BUTTON_LEFT             1
#define BUTTON_RIGHT            2
#define BUTTON_MIDDLE           4

/* Command header */
typedef struct {
    uint32_t cmd;
    uint32_t window_id;
    int      reply_qid;
    uint32_t sender_pid;
} wm_cmd_header_t;

/* CREATE_WINDOW command */
typedef struct {
    wm_cmd_header_t hdr;
    char     title[64];
    int      x, y, w, h;
    uint32_t flags;
    uint32_t handler_mask;
    uint32_t owner_window_id;
    uint32_t after;             /* the window (HWND) that lies directly above it, 0 = none */
} wm_cmd_create_t;

/* MOVE / RESIZE command */
typedef struct {
    wm_cmd_header_t hdr;
    int x, y, w, h;
} wm_cmd_geometry_t;

typedef struct {
    wm_cmd_header_t hdr;
    int x, y, w, h;
} wm_cmd_invalidate_t;

typedef struct {
    wm_cmd_header_t hdr;
    int topmost;
} wm_cmd_topmost_t;

/* SET_TITLE command */
typedef struct {
    wm_cmd_header_t hdr;
    char title[64];
} wm_cmd_set_title_t;

typedef struct {
    wm_cmd_header_t hdr;
    int cursor_type;
} wm_cmd_set_cursor_t;

/* a picture of the program's own as the pointer, in pieces (userland/gui/wm_proto.h) */
#define WM_CMD_CURSOR_IMAGE     43
#define WM_CURSOR_MAX           256
#define WM_CURSOR_PART          1900
typedef struct {
    wm_cmd_header_t hdr;
    uint16_t w, h;
    int16_t  hx, hy;
    uint32_t first, count;
    uint32_t px[WM_CURSOR_PART];
} wm_cmd_cursor_image_t;

/* Reply to CREATE_WINDOW */
typedef struct {
    uint32_t reply_type;
    uint32_t window_id;
    int      event_qid;
    uint64_t canvas_addr;
    uint32_t canvas_w, canvas_h;
    int      client_x, client_y, client_w, client_h;
} wm_reply_created_t;

/* Reply: canvas info */
typedef struct {
    uint32_t reply_type;
    uint64_t canvas_addr;
    uint32_t canvas_w, canvas_h;
    int      client_x, client_y, client_w, client_h;
} wm_reply_canvas_info_t;

/* Event structure */
typedef struct {
    uint8_t  type;
    uint8_t  button;
    uint16_t key;
    int16_t  mouse_x, mouse_y;
    int16_t  mouse_dx, mouse_dy;
    uint32_t window_id;
    uint32_t timestamp;
} myos_event_t;

/* ========================================================================
 * Framebuffer types (for legacy fallback)
 * ======================================================================== */

typedef struct {
    uint64_t fb_addr;
    uint64_t bb_addr;
    uint32_t width;
    uint32_t height;
    uint32_t bpp;
    uint32_t pitch;
    uint32_t fb_size;
} fb_info_t;

/* drivers/mouse.h.  The kernel fills all of it: with three fields only the call wrote over the caller's stack */
typedef struct {
    int32_t x;
    int32_t y;
    uint8_t buttons, remote;
    uint16_t placed;
    int32_t dx, dy, wheel;
} mouse_state_t;
C_ASSERT( sizeof(mouse_state_t) == 24 );

/* ========================================================================
 * Static state
 * ======================================================================== */

static fb_info_t  fb_info;
static int        driver_initialized = 0;

typedef struct wine_wm_window wine_wm_window_t;
static int wm_is_available( void );
static wine_wm_window_t *find_wm_window( HWND hwnd );
static void refresh_wm_canvas_info( wine_wm_window_t *ww );
static void invalidate_wm_window( wine_wm_window_t *ww );
static void focus_wm_window( HWND hwnd );
static void send_whole_picture( HWND hwnd );
extern void window_surface_lock( struct window_surface *surface );
extern INT WINAPI NtGdiGetRgnBox( HRGN region, RECT *rect );
extern void window_surface_unlock( struct window_surface *surface );
extern void window_surface_flush( struct window_surface *surface );
static wine_wm_window_t *myos_gl_ensure_wm_window( HWND hwnd );
extern uint32_t win32srv_window_above( uint32_t window );       /* ntdll_myos_win32srv.c */
static BOOL should_create_wm_window( HWND hwnd, const RECT *rect );
static void get_host_rect_for_hwnd( HWND hwnd, const RECT *surface_rect, RECT *host_rect );
static BOOL get_raw_window_rect( HWND hwnd, RECT *rect );
static wine_wm_window_t *create_wm_window_for_hwnd( HWND hwnd, const RECT *rect );
static BOOL is_transient_popup_hwnd( HWND hwnd );
static uint32_t myos_driver_current_tid( void );
static BOOL wm_window_owned_by_current_thread( wine_wm_window_t *ww,
                                               uint32_t current_tid );
extern UINT get_win_monitor_dpi( HWND hwnd, UINT *raw_dpi );
extern RECT map_dpi_rect( RECT rect, UINT dpi_from, UINT dpi_to );
extern UINT get_window_dpi_awareness_context( HWND hwnd );
extern UINT set_thread_dpi_awareness_context( UINT context );
static void sync_wine_window_from_host_geometry( wine_wm_window_t *ww,
                                                 int x, int y, int w, int h,
                                                 UINT flags );
static struct client_surface *myos_gl_client_surface_create( HWND hwnd );
static BOOL myos_gl_present_client_pixels( HWND hwnd, const uint32_t *src,
                                           unsigned int src_width, unsigned int src_height );
extern BOOL get_window_rect( HWND hwnd, RECT *rect, UINT dpi );

/* ========================================================================
 * Minimal OpenGL backend for Wine
 * ======================================================================== */

typedef struct
{
    GLfloat x;
    GLfloat y;
    GLfloat z;
    GLfloat w;
    GLfloat r;
    GLfloat g;
    GLfloat b;
    GLfloat a;
} myos_gl_vertex_t;

typedef struct
{
    unsigned int id;
    int format;
    void *share;
    struct opengl_drawable *draw;
    struct opengl_drawable *read;
    uint32_t clear_color;
    GLenum last_error;
    GLint viewport_x;
    GLint viewport_y;
    GLsizei viewport_width;
    GLsizei viewport_height;
    GLenum matrix_mode;
    GLfloat projection[16];
    GLfloat modelview[16];
    GLfloat current_color[4];
    GLenum begin_mode;
    unsigned int begin_vertex_count;
    myos_gl_vertex_t begin_vertices[4];
} myos_gl_context_t;

typedef struct
{
    struct opengl_drawable base;
    unsigned int width;
    unsigned int height;
    uint32_t *pixels;
    int is_pbuffer;
} myos_gl_drawable_t;

typedef struct
{
    struct client_surface base;
    myos_gl_drawable_t *drawable;
} myos_gl_client_surface_t;

static unsigned int myos_gl_next_context_id = 1;

static const char myos_gl_vendor[] = "MyOS";
static const char myos_gl_renderer[] = "MyOS Wine OpenGL";
static const char myos_gl_version[] = "1.1 MyOS";
static const char myos_gl_extensions[] = "";

static unsigned int myos_gl_clamp_dimension( unsigned int value )
{
    return value ? value : 1;
}

static unsigned int myos_gl_float_to_u8( GLfloat value )
{
    if (value <= 0.0f) return 0;
    if (value >= 1.0f) return 255;
    return (unsigned int)(value * 255.0f + 0.5f);
}

static uint32_t myos_gl_pack_rgba( unsigned int red, unsigned int green, unsigned int blue, unsigned int alpha )
{
    return ((alpha & 0xffu) << 24) | ((red & 0xffu) << 16) | ((green & 0xffu) << 8) | (blue & 0xffu);
}

static int myos_gl_ifloor( GLfloat value )
{
    int base = (int)value;
    return (value < (GLfloat)base) ? (base - 1) : base;
}

static int myos_gl_iceil( GLfloat value )
{
    int base = (int)value;
    return (value > (GLfloat)base) ? (base + 1) : base;
}

static void myos_gl_matrix_identity( GLfloat *matrix )
{
    if (!matrix) return;
    memset( matrix, 0, 16 * sizeof(*matrix) );
    matrix[0] = 1.0f;
    matrix[5] = 1.0f;
    matrix[10] = 1.0f;
    matrix[15] = 1.0f;
}

static void myos_gl_matrix_multiply( GLfloat *out, const GLfloat *left, const GLfloat *right )
{
    GLfloat temp[16];
    unsigned int row, col;

    for (col = 0; col < 4; ++col)
    {
        for (row = 0; row < 4; ++row)
        {
            temp[col * 4 + row] =
                left[0 * 4 + row] * right[col * 4 + 0] +
                left[1 * 4 + row] * right[col * 4 + 1] +
                left[2 * 4 + row] * right[col * 4 + 2] +
                left[3 * 4 + row] * right[col * 4 + 3];
        }
    }

    memcpy( out, temp, sizeof(temp) );
}

static void myos_gl_matrix_transform( const GLfloat *matrix, const GLfloat *in, GLfloat *out )
{
    unsigned int row;

    for (row = 0; row < 4; ++row)
    {
        out[row] =
            matrix[0 * 4 + row] * in[0] +
            matrix[1 * 4 + row] * in[1] +
            matrix[2 * 4 + row] * in[2] +
            matrix[3 * 4 + row] * in[3];
    }
}

static GLfloat *myos_gl_get_selected_matrix( myos_gl_context_t *ctx )
{
    if (!ctx) return NULL;
    return (ctx->matrix_mode == GL_PROJECTION) ? ctx->projection : ctx->modelview;
}

static void myos_gl_init_context_state( myos_gl_context_t *ctx )
{
    if (!ctx) return;
    ctx->viewport_x = 0;
    ctx->viewport_y = 0;
    ctx->viewport_width = 0;
    ctx->viewport_height = 0;
    ctx->matrix_mode = GL_MODELVIEW;
    myos_gl_matrix_identity( ctx->projection );
    myos_gl_matrix_identity( ctx->modelview );
    ctx->current_color[0] = 1.0f;
    ctx->current_color[1] = 1.0f;
    ctx->current_color[2] = 1.0f;
    ctx->current_color[3] = 1.0f;
    ctx->begin_mode = 0;
    ctx->begin_vertex_count = 0;
}

static myos_gl_drawable_t *myos_gl_drawable_from_base( struct opengl_drawable *drawable )
{
    return drawable ? CONTAINING_RECORD( drawable, myos_gl_drawable_t, base ) : NULL;
}

static myos_gl_context_t *myos_gl_get_current_context(void)
{
    struct opengl_context *ctx = NtCurrentTeb()->glContext;
    if (!ctx) return NULL;
    return (myos_gl_context_t *)ctx->driver_private;
}

static void myos_gl_set_error( GLenum error )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    if (ctx && error != GL_NO_ERROR) ctx->last_error = error;
}

static void myos_gl_drawable_set_size( myos_gl_drawable_t *drawable, unsigned int width, unsigned int height )
{
    uint32_t *pixels;

    if (!drawable) return;

    width = myos_gl_clamp_dimension( width );
    height = myos_gl_clamp_dimension( height );
    if (drawable->width == width && drawable->height == height && drawable->pixels) return;

    pixels = calloc( (size_t)width * (size_t)height, sizeof(*pixels) );
    if (!pixels)
    {
        myos_gl_set_error( GL_OUT_OF_MEMORY );
        return;
    }

    free( drawable->pixels );
    drawable->pixels = pixels;
    drawable->width = width;
    drawable->height = height;
}

static void myos_gl_drawable_sync_window_size( myos_gl_drawable_t *drawable )
{
    RECT rect;

    if (!drawable || drawable->is_pbuffer || !drawable->base.client) return;

    NtUserGetClientRect( drawable->base.client->hwnd, &rect, NtUserGetDpiForWindow( drawable->base.client->hwnd ) );
    myos_gl_drawable_set_size( drawable, rect.right > 0 ? (unsigned int)rect.right : 1,
                               rect.bottom > 0 ? (unsigned int)rect.bottom : 1 );
}

static BOOL myos_gl_drawable_ensure_storage( struct opengl_drawable *drawable )
{
    myos_gl_drawable_t *surface = myos_gl_drawable_from_base( drawable );

    if (!surface) return FALSE;
    if (surface->is_pbuffer) myos_gl_drawable_set_size( surface, surface->width, surface->height );
    else myos_gl_drawable_sync_window_size( surface );

    return surface->pixels != NULL;
}

static myos_gl_drawable_t *myos_gl_get_drawable( BOOL read_drawable )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    struct opengl_drawable *base;

    if (!ctx) return NULL;
    base = read_drawable ? ctx->read : ctx->draw;
    if (!base) return NULL;
    if (!myos_gl_drawable_ensure_storage( base )) return NULL;
    return myos_gl_drawable_from_base( base );
}

static void myos_gl_context_sync_viewport( myos_gl_context_t *ctx, myos_gl_drawable_t *drawable )
{
    if (!ctx || !drawable) return;
    if (ctx->viewport_width <= 0) ctx->viewport_width = (GLsizei)drawable->width;
    if (ctx->viewport_height <= 0) ctx->viewport_height = (GLsizei)drawable->height;
}

static BOOL myos_gl_vertex_to_screen( myos_gl_context_t *ctx, myos_gl_drawable_t *drawable,
                                      const myos_gl_vertex_t *vertex, myos_gl_vertex_t *out )
{
    GLfloat input[4], eye[4], clip[4];
    GLfloat viewport_w, viewport_h, inv_w;

    if (!ctx || !drawable || !vertex || !out) return FALSE;

    input[0] = vertex->x;
    input[1] = vertex->y;
    input[2] = vertex->z;
    input[3] = vertex->w;

    myos_gl_matrix_transform( ctx->modelview, input, eye );
    myos_gl_matrix_transform( ctx->projection, eye, clip );
    if (clip[3] == 0.0f) return FALSE;

    myos_gl_context_sync_viewport( ctx, drawable );
    viewport_w = (GLfloat)(ctx->viewport_width > 0 ? ctx->viewport_width : (GLsizei)drawable->width);
    viewport_h = (GLfloat)(ctx->viewport_height > 0 ? ctx->viewport_height : (GLsizei)drawable->height);
    inv_w = 1.0f / clip[3];

    *out = *vertex;
    out->x = (GLfloat)ctx->viewport_x + (clip[0] * inv_w * 0.5f + 0.5f) * viewport_w;
    out->y = (GLfloat)ctx->viewport_y + (1.0f - (clip[1] * inv_w * 0.5f + 0.5f)) * viewport_h;
    out->z = clip[2] * inv_w;
    out->w = 1.0f;
    return TRUE;
}

static GLfloat myos_gl_edge_value( const myos_gl_vertex_t *a, const myos_gl_vertex_t *b, GLfloat px, GLfloat py )
{
    return (px - a->x) * (b->y - a->y) - (py - a->y) * (b->x - a->x);
}

static void myos_gl_rasterize_triangle( myos_gl_drawable_t *drawable,
                                        const myos_gl_vertex_t *v0,
                                        const myos_gl_vertex_t *v1,
                                        const myos_gl_vertex_t *v2 )
{
    GLfloat area;
    GLfloat inv_area;
    GLfloat min_xf, max_xf, min_yf, max_yf;
    int min_x, max_x, min_y, max_y;
    int x, y;

    if (!drawable || !drawable->pixels) return;

    area = myos_gl_edge_value( v0, v1, v2->x, v2->y );
    if (area == 0.0f) return;
    inv_area = 1.0f / area;

    min_xf = v0->x;
    max_xf = v0->x;
    min_yf = v0->y;
    max_yf = v0->y;
    if (v1->x < min_xf) min_xf = v1->x;
    if (v2->x < min_xf) min_xf = v2->x;
    if (v1->x > max_xf) max_xf = v1->x;
    if (v2->x > max_xf) max_xf = v2->x;
    if (v1->y < min_yf) min_yf = v1->y;
    if (v2->y < min_yf) min_yf = v2->y;
    if (v1->y > max_yf) max_yf = v1->y;
    if (v2->y > max_yf) max_yf = v2->y;

    min_x = myos_gl_ifloor( min_xf );
    max_x = myos_gl_iceil( max_xf );
    min_y = myos_gl_ifloor( min_yf );
    max_y = myos_gl_iceil( max_yf );
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= (int)drawable->width) max_x = (int)drawable->width - 1;
    if (max_y >= (int)drawable->height) max_y = (int)drawable->height - 1;
    if (min_x > max_x || min_y > max_y) return;

    for (y = min_y; y <= max_y; ++y)
    {
        for (x = min_x; x <= max_x; ++x)
        {
            GLfloat px = (GLfloat)x + 0.5f;
            GLfloat py = (GLfloat)y + 0.5f;
            GLfloat w0 = myos_gl_edge_value( v1, v2, px, py );
            GLfloat w1 = myos_gl_edge_value( v2, v0, px, py );
            GLfloat w2 = myos_gl_edge_value( v0, v1, px, py );
            GLfloat red, green, blue, alpha;

            if (!((area > 0.0f && w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
                  (area < 0.0f && w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f)))
                continue;

            red = (w0 * v0->r + w1 * v1->r + w2 * v2->r) * inv_area;
            green = (w0 * v0->g + w1 * v1->g + w2 * v2->g) * inv_area;
            blue = (w0 * v0->b + w1 * v1->b + w2 * v2->b) * inv_area;
            alpha = (w0 * v0->a + w1 * v1->a + w2 * v2->a) * inv_area;

            drawable->pixels[(size_t)y * drawable->width + (size_t)x] =
                myos_gl_pack_rgba( myos_gl_float_to_u8( red ),
                                   myos_gl_float_to_u8( green ),
                                   myos_gl_float_to_u8( blue ),
                                   myos_gl_float_to_u8( alpha ) );
        }
    }
}

static void myos_gl_draw_immediate_primitive( myos_gl_context_t *ctx, myos_gl_drawable_t *drawable,
                                              GLenum mode, const myos_gl_vertex_t *vertices,
                                              unsigned int count )
{
    myos_gl_vertex_t screen[4];
    unsigned int i;

    if (!ctx || !drawable || !vertices) return;

    for (i = 0; i < count; ++i)
    {
        if (!myos_gl_vertex_to_screen( ctx, drawable, &vertices[i], &screen[i] )) return;
    }

    if (mode == GL_TRIANGLES && count == 3)
    {
        myos_gl_rasterize_triangle( drawable, &screen[0], &screen[1], &screen[2] );
    }
    else if (mode == GL_QUADS && count == 4)
    {
        myos_gl_rasterize_triangle( drawable, &screen[0], &screen[1], &screen[2] );
        myos_gl_rasterize_triangle( drawable, &screen[0], &screen[2], &screen[3] );
    }
}

static void myos_gl_emit_vertex( myos_gl_context_t *ctx, GLfloat x, GLfloat y, GLfloat z, GLfloat w )
{
    myos_gl_drawable_t *drawable;
    myos_gl_vertex_t *vertex;
    unsigned int needed = 0;

    if (!ctx) return;
    if (!ctx->begin_mode)
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }
    if (!(drawable = myos_gl_get_drawable( FALSE )))
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }
    if (ctx->begin_vertex_count >= ARRAY_SIZE(ctx->begin_vertices))
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }

    vertex = &ctx->begin_vertices[ctx->begin_vertex_count++];
    vertex->x = x;
    vertex->y = y;
    vertex->z = z;
    vertex->w = w;
    vertex->r = ctx->current_color[0];
    vertex->g = ctx->current_color[1];
    vertex->b = ctx->current_color[2];
    vertex->a = ctx->current_color[3];

    if (ctx->begin_mode == GL_TRIANGLES) needed = 3;
    else if (ctx->begin_mode == GL_QUADS) needed = 4;
    else
    {
        ctx->last_error = GL_INVALID_ENUM;
        return;
    }

    if (ctx->begin_vertex_count == needed)
    {
        myos_gl_draw_immediate_primitive( ctx, drawable, ctx->begin_mode,
                                          ctx->begin_vertices, ctx->begin_vertex_count );
        ctx->begin_vertex_count = 0;
    }
}

static void myos_gl_drawable_destroy( struct opengl_drawable *drawable )
{
    myos_gl_drawable_t *surface = myos_gl_drawable_from_base( drawable );

    if (!surface) return;
    free( surface->pixels );
    surface->pixels = NULL;
}

static void myos_gl_drawable_flush( struct opengl_drawable *drawable, UINT flags )
{
    (void)flags;
    myos_gl_drawable_ensure_storage( drawable );
    if (drawable->client) client_surface_update( drawable->client );
}

static BOOL myos_gl_drawable_swap( struct opengl_drawable *drawable )
{
    if (drawable->client) client_surface_present( drawable->client );
    return TRUE;
}

static void myos_gl_drawable_set_context( struct opengl_drawable *drawable, void *private )
{
    (void)drawable;
    (void)private;
}

static const struct opengl_drawable_funcs myos_gl_drawable_funcs =
{
    .destroy = myos_gl_drawable_destroy,
    .flush = myos_gl_drawable_flush,
    .swap = myos_gl_drawable_swap,
    .set_context = myos_gl_drawable_set_context,
};

static UINT myos_opengl_init_pixel_formats( UINT *onscreen_count )
{
    if (onscreen_count) *onscreen_count = 1;
    return 1;
}

static BOOL myos_opengl_describe_pixel_format( int format, struct wgl_pixel_format *descr )
{
    if (format != 1 || !descr) return FALSE;

    memset( descr, 0, sizeof(*descr) );
    descr->pfd.nSize = sizeof(*descr);
    descr->pfd.nVersion = 1;
    descr->pfd.dwFlags = PFD_SUPPORT_GDI | PFD_SUPPORT_OPENGL |
                         PFD_DRAW_TO_WINDOW | PFD_DRAW_TO_BITMAP |
                         PFD_DOUBLEBUFFER | PFD_GENERIC_FORMAT;
    descr->pfd.iPixelType = PFD_TYPE_RGBA;
    descr->pfd.cColorBits = 32;
    descr->pfd.cRedBits = 8;
    descr->pfd.cRedShift = 16;
    descr->pfd.cGreenBits = 8;
    descr->pfd.cGreenShift = 8;
    descr->pfd.cBlueBits = 8;
    descr->pfd.cBlueShift = 0;
    descr->pfd.cAlphaBits = 8;
    descr->pfd.cAlphaShift = 24;
    descr->pfd.cDepthBits = 24;
    descr->pfd.cStencilBits = 8;
    descr->pfd.iLayerType = PFD_MAIN_PLANE;
    descr->swap_method = WGL_SWAP_COPY_ARB;
    descr->pixel_type = WGL_TYPE_RGBA_ARB;
    return TRUE;
}

static const char *myos_opengl_init_wgl_extensions( struct opengl_funcs *funcs )
{
    (void)funcs;
    return "";
}

static BOOL myos_opengl_surface_create( HWND hwnd, int format, struct opengl_drawable **drawable )
{
    struct client_surface *client;
    myos_gl_drawable_t *surface;

    *drawable = NULL;
    if (format != 1) return FALSE;
    if (!(client = myos_gl_client_surface_create( hwnd ))) return FALSE;
    if (!(surface = opengl_drawable_create( sizeof(*surface), &myos_gl_drawable_funcs, format, client )))
    {
        client_surface_release( client );
        return FALSE;
    }
    myos_gl_drawable_sync_window_size( surface );
    ((myos_gl_client_surface_t *)client)->drawable = surface;
    *drawable = &surface->base;
    client_surface_release( client );
    return *drawable != NULL;
}

static BOOL myos_opengl_pbuffer_create( HDC hdc, int format, BOOL largest, GLenum texture_format, GLenum texture_target,
                                        GLint max_level, GLsizei *width, GLsizei *height, struct opengl_drawable **drawable )
{
    myos_gl_drawable_t *surface;

    (void)hdc;
    (void)largest;
    (void)texture_format;
    (void)texture_target;
    (void)max_level;

    *drawable = NULL;
    if (format != 1) return FALSE;
    if (!(surface = opengl_drawable_create( sizeof(*surface), &myos_gl_drawable_funcs, format, NULL ))) return FALSE;
    surface->width = myos_gl_clamp_dimension( width ? (unsigned int)*width : 1 );
    surface->height = myos_gl_clamp_dimension( height ? (unsigned int)*height : 1 );
    surface->is_pbuffer = 1;
    myos_gl_drawable_set_size( surface, surface->width, surface->height );
    *drawable = &surface->base;
    return TRUE;
}

static BOOL myos_opengl_pbuffer_updated( HDC hdc, struct opengl_drawable *drawable, GLenum cube_face, GLint mipmap_level )
{
    (void)hdc;
    (void)drawable;
    (void)cube_face;
    (void)mipmap_level;
    return TRUE;
}

static UINT myos_opengl_pbuffer_bind( HDC hdc, struct opengl_drawable *drawable, GLenum buffer )
{
    (void)hdc;
    (void)drawable;
    (void)buffer;
    return 0;
}

static BOOL myos_opengl_context_create( int format, void *share, const int *attribs, void **context_out )
{
    myos_gl_context_t *ctx;

    (void)attribs;

    *context_out = NULL;
    if (format != 1) return FALSE;
    if (!(ctx = calloc( 1, sizeof(*ctx) ))) return FALSE;

    ctx->id = myos_gl_next_context_id++;
    ctx->format = format;
    ctx->share = share;
    ctx->clear_color = 0xff000000u;
    ctx->last_error = GL_NO_ERROR;
    myos_gl_init_context_state( ctx );
    *context_out = ctx;
    return TRUE;
}

static BOOL myos_opengl_context_destroy( void *private )
{
    free( private );
    return TRUE;
}

static BOOL myos_opengl_make_current( struct opengl_drawable *draw, struct opengl_drawable *read, void *private )
{
    myos_gl_context_t *ctx = private;
    myos_gl_drawable_t *draw_surface;

    if (!private) return TRUE;
    if (!draw || !read) return FALSE;
    if (!myos_gl_drawable_ensure_storage( draw ) || !myos_gl_drawable_ensure_storage( read )) return FALSE;

    ctx->draw = draw;
    ctx->read = read;
    ctx->last_error = GL_NO_ERROR;
    ctx->begin_mode = 0;
    ctx->begin_vertex_count = 0;
    if ((draw_surface = myos_gl_drawable_from_base( draw )))
        myos_gl_context_sync_viewport( ctx, draw_surface );
    return TRUE;
}

static const GLubyte * WINAPI myos_glGetString( GLenum name )
{
    switch (name)
    {
    case GL_VENDOR: return (const GLubyte *)myos_gl_vendor;
    case GL_RENDERER: return (const GLubyte *)myos_gl_renderer;
    case GL_VERSION: return (const GLubyte *)myos_gl_version;
    case GL_EXTENSIONS: return (const GLubyte *)myos_gl_extensions;
    default: return NULL;
    }
}

static const GLubyte * WINAPI myos_glGetStringi( GLenum name, GLuint index )
{
    (void)index;
    if (name == GL_EXTENSIONS) return NULL;
    return myos_glGetString( name );
}

static void WINAPI myos_glGetIntegerv( GLenum pname, GLint *params )
{
    if (!params) return;

    switch (pname)
    {
    case GL_NUM_EXTENSIONS:
        *params = 0;
        break;
    default:
        *params = 0;
        break;
    }
}

static GLenum WINAPI myos_glGetError(void)
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    GLenum error = GL_NO_ERROR;

    if (ctx)
    {
        error = ctx->last_error;
        ctx->last_error = GL_NO_ERROR;
    }
    return error;
}

static void WINAPI myos_glFlush(void)
{
}

static void WINAPI myos_glFinish(void)
{
}

static void WINAPI myos_glClearColor( GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    ctx->clear_color = myos_gl_pack_rgba( myos_gl_float_to_u8( red ), myos_gl_float_to_u8( green ),
                                          myos_gl_float_to_u8( blue ), myos_gl_float_to_u8( alpha ) );
}

static void WINAPI myos_glClear( GLbitfield mask )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    myos_gl_drawable_t *drawable;
    size_t pixel_count;

    if (!ctx) return;
    if (!(mask & GL_COLOR_BUFFER_BIT)) return;
    if (!(drawable = myos_gl_get_drawable( FALSE )))
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }

    pixel_count = (size_t)drawable->width * (size_t)drawable->height;
    for (size_t i = 0; i < pixel_count; ++i) drawable->pixels[i] = ctx->clear_color;
}

static void WINAPI myos_glMatrixMode( GLenum mode )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION)
    {
        ctx->last_error = GL_INVALID_ENUM;
        return;
    }
    ctx->matrix_mode = mode;
}

static void WINAPI myos_glLoadIdentity(void)
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    GLfloat *matrix;

    if (!ctx) return;
    matrix = myos_gl_get_selected_matrix( ctx );
    if (!matrix)
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }
    myos_gl_matrix_identity( matrix );
}

static void WINAPI myos_glOrtho( GLdouble left, GLdouble right, GLdouble bottom,
                                 GLdouble top, GLdouble z_near, GLdouble z_far )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    GLfloat ortho[16];
    GLfloat *matrix;
    GLfloat rl, tb, fn;

    if (!ctx) return;
    rl = (GLfloat)(right - left);
    tb = (GLfloat)(top - bottom);
    fn = (GLfloat)(z_far - z_near);
    if (rl == 0.0f || tb == 0.0f || fn == 0.0f)
    {
        ctx->last_error = GL_INVALID_VALUE;
        return;
    }
    matrix = myos_gl_get_selected_matrix( ctx );
    if (!matrix)
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }

    myos_gl_matrix_identity( ortho );
    ortho[0] = 2.0f / rl;
    ortho[5] = 2.0f / tb;
    ortho[10] = -2.0f / fn;
    ortho[12] = -(GLfloat)(right + left) / rl;
    ortho[13] = -(GLfloat)(top + bottom) / tb;
    ortho[14] = -(GLfloat)(z_far + z_near) / fn;

    myos_gl_matrix_multiply( matrix, matrix, ortho );
}

static void WINAPI myos_glColor3f( GLfloat red, GLfloat green, GLfloat blue )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    ctx->current_color[0] = red;
    ctx->current_color[1] = green;
    ctx->current_color[2] = blue;
    ctx->current_color[3] = 1.0f;
}

static void WINAPI myos_glColor4f( GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    ctx->current_color[0] = red;
    ctx->current_color[1] = green;
    ctx->current_color[2] = blue;
    ctx->current_color[3] = alpha;
}

static void WINAPI myos_glBegin( GLenum mode )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    if (ctx->begin_mode)
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }
    if (mode != GL_TRIANGLES && mode != GL_QUADS)
    {
        ctx->last_error = GL_INVALID_ENUM;
        return;
    }
    ctx->begin_mode = mode;
    ctx->begin_vertex_count = 0;
}

static void WINAPI myos_glEnd(void)
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    if (!ctx->begin_mode)
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }
    ctx->begin_mode = 0;
    ctx->begin_vertex_count = 0;
}

static void WINAPI myos_glVertex2f( GLfloat x, GLfloat y )
{
    myos_gl_emit_vertex( myos_gl_get_current_context(), x, y, 0.0f, 1.0f );
}

static void WINAPI myos_glVertex3f( GLfloat x, GLfloat y, GLfloat z )
{
    myos_gl_emit_vertex( myos_gl_get_current_context(), x, y, z, 1.0f );
}

static void WINAPI myos_glRectf( GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2 )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    myos_gl_drawable_t *drawable;
    myos_gl_vertex_t quad[4];

    if (!ctx) return;
    if (ctx->begin_mode)
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }
    if (!(drawable = myos_gl_get_drawable( FALSE )))
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }

    memset( quad, 0, sizeof(quad) );
    quad[0].x = x1; quad[0].y = y1;
    quad[1].x = x2; quad[1].y = y1;
    quad[2].x = x2; quad[2].y = y2;
    quad[3].x = x1; quad[3].y = y2;
    for (unsigned int i = 0; i < ARRAY_SIZE(quad); ++i)
    {
        quad[i].z = 0.0f;
        quad[i].w = 1.0f;
        quad[i].r = ctx->current_color[0];
        quad[i].g = ctx->current_color[1];
        quad[i].b = ctx->current_color[2];
        quad[i].a = ctx->current_color[3];
    }
    myos_gl_draw_immediate_primitive( ctx, drawable, GL_QUADS, quad, ARRAY_SIZE(quad) );
}

static void WINAPI myos_glBindFramebuffer( GLenum target, GLuint framebuffer )
{
    (void)target;
    (void)framebuffer;
}

static void WINAPI myos_glViewport( GLint x, GLint y, GLsizei width, GLsizei height )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();

    if (!ctx) return;
    if (width < 0 || height < 0)
    {
        ctx->last_error = GL_INVALID_VALUE;
        return;
    }

    ctx->viewport_x = x;
    ctx->viewport_y = y;
    ctx->viewport_width = width;
    ctx->viewport_height = height;
}

static void WINAPI myos_glDrawPixels( GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    myos_gl_drawable_t *drawable;
    const unsigned char *src = pixels;
    unsigned int copy_width;
    unsigned int copy_height;
    int row, col;

    if (!ctx || !pixels || width <= 0 || height <= 0) return;
    if (type != GL_UNSIGNED_BYTE || (format != GL_BGRA && format != GL_RGBA))
    {
        ctx->last_error = GL_INVALID_ENUM;
        return;
    }
    if (!(drawable = myos_gl_get_drawable( FALSE )))
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }

    copy_width = (unsigned int)width;
    copy_height = (unsigned int)height;
    if (copy_width > drawable->width) copy_width = drawable->width;
    if (copy_height > drawable->height) copy_height = drawable->height;

    for (row = 0; row < (int)copy_height; ++row)
    {
        for (col = 0; col < (int)copy_width; ++col)
        {
            const unsigned char *pixel = src + ((size_t)row * (size_t)width + (size_t)col) * 4u;
            unsigned int red = (format == GL_RGBA) ? pixel[0] : pixel[2];
            unsigned int green = pixel[1];
            unsigned int blue = (format == GL_RGBA) ? pixel[2] : pixel[0];
            unsigned int alpha = pixel[3];

            drawable->pixels[(size_t)row * drawable->width + (size_t)col] =
                myos_gl_pack_rgba( red, green, blue, alpha );
        }
    }
}

static void WINAPI myos_glReadPixels( GLint x, GLint y, GLsizei width, GLsizei height,
                                      GLenum format, GLenum type, void *pixels )
{
    myos_gl_context_t *ctx = myos_gl_get_current_context();
    myos_gl_drawable_t *drawable;
    unsigned char *dst = pixels;
    int row, col;

    if (!ctx || !pixels || width <= 0 || height <= 0) return;
    if (type != GL_UNSIGNED_BYTE || (format != GL_BGRA && format != GL_RGBA))
    {
        ctx->last_error = GL_INVALID_ENUM;
        return;
    }
    if (!(drawable = myos_gl_get_drawable( TRUE )))
    {
        ctx->last_error = GL_INVALID_OPERATION;
        return;
    }

    for (row = 0; row < height; ++row)
    {
        for (col = 0; col < width; ++col)
        {
            unsigned int src_x = (unsigned int)(x + col);
            int opengl_y = y + row;
            int storage_y = 0;
            uint32_t packed = 0;
            unsigned char *pixel = dst + ((size_t)row * (size_t)width + (size_t)col) * 4u;

            storage_y = (int)drawable->height - 1 - opengl_y;
            if (src_x < drawable->width && storage_y >= 0 && storage_y < (int)drawable->height)
                packed = drawable->pixels[(size_t)storage_y * drawable->width + (size_t)src_x];

            if (format == GL_RGBA)
            {
                pixel[0] = (unsigned char)((packed >> 16) & 0xffu);
                pixel[1] = (unsigned char)((packed >> 8) & 0xffu);
                pixel[2] = (unsigned char)(packed & 0xffu);
                pixel[3] = (unsigned char)((packed >> 24) & 0xffu);
            }
            else
            {
                pixel[0] = (unsigned char)(packed & 0xffu);
                pixel[1] = (unsigned char)((packed >> 8) & 0xffu);
                pixel[2] = (unsigned char)((packed >> 16) & 0xffu);
                pixel[3] = (unsigned char)((packed >> 24) & 0xffu);
            }
        }
    }
}

static void *myos_opengl_get_proc_address( const char *name )
{
    if (!name) return NULL;
    if (!strcmp( name, "glGetString" )) return myos_glGetString;
    if (!strcmp( name, "glGetStringi" )) return myos_glGetStringi;
    if (!strcmp( name, "glGetIntegerv" )) return myos_glGetIntegerv;
    if (!strcmp( name, "glGetError" )) return myos_glGetError;
    if (!strcmp( name, "glFlush" )) return myos_glFlush;
    if (!strcmp( name, "glFinish" )) return myos_glFinish;
    if (!strcmp( name, "glClearColor" )) return myos_glClearColor;
    if (!strcmp( name, "glClear" )) return myos_glClear;
    if (!strcmp( name, "glMatrixMode" )) return myos_glMatrixMode;
    if (!strcmp( name, "glLoadIdentity" )) return myos_glLoadIdentity;
    if (!strcmp( name, "glOrtho" )) return myos_glOrtho;
    if (!strcmp( name, "glColor3f" )) return myos_glColor3f;
    if (!strcmp( name, "glColor4f" )) return myos_glColor4f;
    if (!strcmp( name, "glBegin" )) return myos_glBegin;
    if (!strcmp( name, "glEnd" )) return myos_glEnd;
    if (!strcmp( name, "glVertex2f" )) return myos_glVertex2f;
    if (!strcmp( name, "glVertex3f" )) return myos_glVertex3f;
    if (!strcmp( name, "glRectf" )) return myos_glRectf;
    if (!strcmp( name, "glBindFramebuffer" )) return myos_glBindFramebuffer;
    if (!strcmp( name, "glViewport" )) return myos_glViewport;
    if (!strcmp( name, "glDrawPixels" )) return myos_glDrawPixels;
    if (!strcmp( name, "glReadPixels" )) return myos_glReadPixels;
    return NULL;
}

static const struct opengl_driver_funcs myos_opengl_driver_funcs =
{
    .p_get_proc_address = myos_opengl_get_proc_address,
    .p_init_pixel_formats = myos_opengl_init_pixel_formats,
    .p_describe_pixel_format = myos_opengl_describe_pixel_format,
    .p_init_wgl_extensions = myos_opengl_init_wgl_extensions,
    .p_surface_create = myos_opengl_surface_create,
    .p_context_create = myos_opengl_context_create,
    .p_context_destroy = myos_opengl_context_destroy,
    .p_make_current = myos_opengl_make_current,
    .p_pbuffer_create = myos_opengl_pbuffer_create,
    .p_pbuffer_updated = myos_opengl_pbuffer_updated,
    .p_pbuffer_bind = myos_opengl_pbuffer_bind,
};

static UINT myos_opengl_init( UINT version, const struct opengl_funcs *opengl_funcs,
                              const struct opengl_driver_funcs **driver_funcs )
{
    struct opengl_funcs *funcs = (struct opengl_funcs *)opengl_funcs;

    (void)opengl_funcs;

    if (!driver_funcs) return STATUS_INVALID_PARAMETER;
    if (version != WINE_OPENGL_DRIVER_VERSION) return STATUS_NOT_SUPPORTED;

    if (funcs)
    {
        funcs->p_glGetString = myos_glGetString;
        funcs->p_glGetStringi = myos_glGetStringi;
        funcs->p_glGetIntegerv = myos_glGetIntegerv;
        funcs->p_glGetError = myos_glGetError;
        funcs->p_glFlush = myos_glFlush;
        funcs->p_glFinish = myos_glFinish;
        funcs->p_glClearColor = myos_glClearColor;
        funcs->p_glClear = myos_glClear;
        funcs->p_glMatrixMode = myos_glMatrixMode;
        funcs->p_glLoadIdentity = myos_glLoadIdentity;
        funcs->p_glOrtho = myos_glOrtho;
        funcs->p_glColor3f = myos_glColor3f;
        funcs->p_glColor4f = myos_glColor4f;
        funcs->p_glBegin = myos_glBegin;
        funcs->p_glEnd = myos_glEnd;
        funcs->p_glVertex2f = myos_glVertex2f;
        funcs->p_glVertex3f = myos_glVertex3f;
        funcs->p_glRectf = myos_glRectf;
        funcs->p_glBindFramebuffer = myos_glBindFramebuffer;
        funcs->p_glViewport = myos_glViewport;
        funcs->p_glDrawPixels = myos_glDrawPixels;
        funcs->p_glReadPixels = myos_glReadPixels;
    }

    *driver_funcs = &myos_opengl_driver_funcs;
    return STATUS_SUCCESS;
}

/* WM client state */
static int wm_cmd_qid = -1;        /* WM command queue */
static int own_screen_w;
static void tell_own_screen( void );
static int wm_reply_qid = -1;      /* Our reply queue */
static int wm_client_pid = 0;
static int wm_init_attempted = 0;
static volatile int wm_init_in_progress = 0;

/* HWND ↔ WM window mapping */
#define INITIAL_WM_WINDOWS 256
#define MYOS_WM_EVENT_DRAIN_LIMIT 64
#define MYOS_WM_INVALIDATE_FRAME_INTERVAL_US 16000ULL
#define MYOS_WM_EMPTY_EVENT_POLL_INTERVAL_US 16000ULL
#define MYOS_WM_HOST_SYNC_GRACE_US 75000ULL
#define WINE_WM_WINDOW_MAGIC 0x574d574eU

typedef struct wine_wm_window {
    HWND     hwnd;
    uint32_t wm_window_id;
    uint32_t wm_window_id_shadow;
    uint32_t magic;
    uint32_t owner_tid;
    int      evq_wait_handle;     /* kernel handle of the event queue, for the owner thread's message wait (0 = none yet, -1 = refused) */
    unsigned int evq_taken[24];   /* events taken from the queue, by type (diagnosis of a queue that keeps a wait awake) */
    int      step_x, step_y, step_still;      /* the steps of the mouse behind the move that is sent next; the pointer could not follow */
    volatile LONG canvas_users;   /* threads that are copying into the canvas right now */
    volatile LONG dying;          /* the window is being destroyed: no new copy starts */
    int      layered_active;      /* the surface is a per-pixel alpha layered one right now */
    int      alpha_reset;         /* it just stopped being one: report "opaque" to the WM */
    int      see_through;         /* layered: one colour of the picture is not there (see_key), all of it shines through (see_alpha), or both; 2 = its pixels say so themselves, too */
    uint32_t see_key, see_alpha;
    const BYTE *shape;            /* during a flush: the window's own shape (SetWindowRgn), one bit for each pixel */
    int      shape_stride, shaped, ghost;     /* ghost: WS_EX_LAYERED | WS_EX_TRANSPARENT, nothing the pointer could meet */
    struct window_surface *layered_surface;   /* the surface that was flushed while layered */
    uint32_t *saved_canvas;       /* the last normal picture, kept while the window is layered */
    uint32_t saved_w, saved_h;
    int      wm_event_qid;
    uint32_t *canvas;
    uint32_t canvas_w, canvas_h;
    int      client_x, client_y, client_w, client_h;
    int      window_x, window_y, window_w, window_h;
    int      host_x, host_y, host_w, host_h;
    int      pending_move_valid;
    int      pending_move_x, pending_move_y, pending_move_w, pending_move_h;
    uint64_t last_move_send_us;
    uint32_t pending_move_count;
    uint32_t host_sync_depth;
    uint64_t host_sync_until_us;
    int      pending_invalidate_valid;
    int      pending_inv_x, pending_inv_y, pending_inv_w, pending_inv_h;
    uint64_t last_invalidate_send_us;
    uint32_t pending_invalidate_count;
    int      force_full_flush;
    int      pending_surface_redraw;
    int      topmost;
    int      host_minimized;
    int      host_restore_pending;
    volatile int keyboard;        /* the window manager's last word: 1 the window has the keyboard, 0 a MyOS program's or none, 2 another Windows program's */
    LONG     style;
    BOOL     log_dialog;
    int      nc_top_sent_plus1;   /* last WM_CMD_SET_NC_TOP value + 1 (0 = never sent) */
    int      own_caption;         /* the client area reaches up to the window's top: the program draws its title bar */
    int      edge_l, edge_r, edge_b;      /* then: the frame beside and below the client area (finish_own_caption) */
    int      glass_top;           /* then: how far the frame was extended into it (DwmExtendFrameIntoClientArea) */
    int      picture_top;         /* rows above the picture of the GPU that fills the rest of the window (note_picture) */
    uint32_t glass_checked, glass_color;
    int      backdrop;            /* it asked for one of Windows 11's backdrops: glass_color is its tone, see glass_pixel */
    int      composed;            /* composed_popup: its picture has its own transparency from the first pixel on */
    int      starts_clear;        /* it was made transparent, before anything of it was painted (starts_clear()) */
    int      corner_sent;         /* the wish for its corners the window manager knows */
    int      framed_sent;         /* what it knows about title bar and border + 1 (0 = nothing yet) */
    enum { LAYERED_BLEND_UNKNOWN, LAYERED_BLEND_OPAQUE, LAYERED_BLEND_PER_PIXEL } layered_blend;
    int      alpha_sent_plus1;    /* last WM_CMD_SET_ALPHA value + 1 (0 = never sent) */
    int      maximized_sent;      /* the window manager knows that the window is maximized (WM_CMD_FRAME_STATE) */
    BOOL     on_part;             /* the window manager has put it on a part of the screen (a half), and it is still there; ... */
    RECT     before_part;         /* ... its place before, in its own coordinates */
    uint32_t layer_pid;           /* the graphics process that may put pictures into this window (myos_layer.h) */
    struct their_pictures *pictures;             /* pictures of another program with transparency (their_pictures.h) */
    unsigned int no_pictures_sight, no_pictures_pid;     /* looked for, none there: at this count of the window server */
} wine_wm_window_t;

static wine_wm_window_t **wm_windows;
static int wm_window_count = 0;
static unsigned int wm_window_capacity = 0;
static volatile long wm_window_lock_value;

/* Desktop HWND (set by SetDesktopWindow callback) */
static HWND desktop_hwnd = NULL;
static unsigned int wm_reply_seq = 0;
static int wine_client_cursor_type = CURSOR_ARROW;
static int wine_sent_cursor_type = -1;
static int wine_edge_cursor_type = -1;
static int wine_edge_cursor_locked = 0;
static HWND wine_edge_cursor_hwnd = NULL;
static HWND wine_edge_cursor_lock_hwnd = NULL;

static void apply_wine_cursor_type( void );
static BOOL is_live_wm_window_ptr( const wine_wm_window_t *ww, const char *source );

static void wm_windows_lock( void )
{
    while (__sync_lock_test_and_set( &wm_window_lock_value, 1 ))
        myos_task_yield();
}

static void wm_windows_unlock( void )
{
    __sync_lock_release( &wm_window_lock_value );
}

/* ========================================================================
 * WM Client initialization
 * ======================================================================== */

/* Simple int-to-string for building queue names (no snprintf in -nostdinc) */
static void int_to_str( int val, char *buf )
{
    char tmp[12];
    int i = 0, neg = 0;
    if (val < 0) { neg = 1; val = -val; }
    do { tmp[i++] = '0' + (val % 10); val /= 10; } while (val);
    if (neg) tmp[i++] = '-';
    int j = 0;
    while (i > 0) buf[j++] = tmp[--i];
    buf[j] = '\0';
}

/* gate 22 (raw-id rule): the WM answers into our reply queues by their numbers - it may only when we
 * grant it access.  The WM's pid = the creator of its command queue. */
static int wm_server_pid_cached = 0;
static void grant_reply_queue_to_wm( int qid )
{
    if (qid < 0 || wm_cmd_qid < 0) return;
    if (wm_server_pid_cached <= 0) wm_server_pid_cached = myos_msgq_creator_pid( wm_cmd_qid );
    if (wm_server_pid_cached > 0) myos_msgq_grant( qid, (unsigned int)wm_server_pid_cached );
}

static int create_temp_reply_queue( char *name_buf, unsigned int name_buf_size )
{
    char pid_buf[12];
    char seq_buf[12];
    unsigned int seq;
    unsigned int pos = 0;

    if (name_buf_size < 24) return -1;

    seq = ++wm_reply_seq;
    int_to_str( myos_get_pid(), pid_buf );
    int_to_str( (int)seq, seq_buf );

    memcpy( name_buf + pos, "wmr_", 4 );
    pos += 4;
    memcpy( name_buf + pos, pid_buf, strlen(pid_buf) );
    pos += strlen(pid_buf);
    name_buf[pos++] = '_';
    memcpy( name_buf + pos, seq_buf, strlen(seq_buf) );
    pos += strlen(seq_buf);
    name_buf[pos] = '\0';

    {
        int qid = myos_msgq_create( name_buf );
        grant_reply_queue_to_wm( qid );
        return qid;
    }
}

static int wm_client_connected( void )
{
    return (wm_cmd_qid >= 0 && wm_reply_qid >= 0);
}

static void wm_client_init( void )
{
    char reply_name[32];
    char pid_str[12];
    char logbuf[160];
    int cmd_qid = -1;
    int reply_qid = -1;
    int spins = 0;

    if (wm_client_connected()) return;

    while (__sync_lock_test_and_set( &wm_init_in_progress, 1 ))
    {
        if (wm_client_connected()) return;
        if (++spins > 100)
        {
            wine_startup_log_event("wm_client_init busy timeout");
            return;
        }
        myos_task_yield();
    }

    if (wm_client_connected()) goto out;
    wm_init_attempted++;

    wm_client_pid = myos_get_pid();
    snprintf(logbuf, sizeof(logbuf), "wm_client_init enter pid=%d", wm_client_pid);
    wine_startup_log_event(logbuf);

    if (myos_is_gui_active() <= 0) {
        DbgPrint("[DRV] GUI desktop is not active, WM unavailable\n");
        wine_startup_log_event("wm_client_init gui inactive");
        goto out;
    }

    /* Open the WM command queue */
    cmd_qid = myos_msgq_open( WM_CMD_QUEUE_NAME );
    if (cmd_qid < 0) {
        DbgPrint("[DRV] WM not running (msgq_open failed)\n");
        wine_startup_log_event("wm_client_init cmd queue open failed");
        goto out;
    }
    snprintf(logbuf, sizeof(logbuf), "wm_client_init cmd_qid=%d", cmd_qid);
    wine_startup_log_event(logbuf);

    /* Create our reply queue: "wm_reply_<pid>" */
    int_to_str( wm_client_pid, pid_str );
    memcpy( reply_name, "wm_reply_", 9 );
    memcpy( reply_name + 9, pid_str, strlen(pid_str) + 1 );

    reply_qid = myos_msgq_create( reply_name );
    if (reply_qid < 0) {
        DbgPrint("[DRV] Failed to create reply queue\n");
        myos_msgq_close( cmd_qid );
        wine_startup_log_event("wm_client_init reply queue create failed");
        goto out;
    }

    wm_cmd_qid = cmd_qid;
    wm_reply_qid = reply_qid;
    grant_reply_queue_to_wm( reply_qid );

    {   /* tell the desktop that a Windows program runs: it starts the notification-area
         * host (TRAYHOST.EXE, the Shell_TrayWnd of Shell_NotifyIcon) on the first one */
        wm_cmd_header_t hello;
        memset( &hello, 0, sizeof(hello) );
        hello.cmd = 35;   /* WM_CMD_WINE_HELLO (userland/gui/wm_proto.h) */
        hello.reply_qid = -1;
        hello.sender_pid = (uint32_t)wm_client_pid;
        myos_msgq_try_send( wm_cmd_qid, 1, &hello, sizeof(hello) );
        if (own_screen_w) tell_own_screen();        /* it has set a size before its first window */
    }

    DbgPrint("[DRV] WM client init OK: cmd_qid=%d reply_qid=%d pid=%d\n",
             wm_cmd_qid, wm_reply_qid, wm_client_pid);
    snprintf(logbuf, sizeof(logbuf), "wm_client_init done reply_qid=%d", wm_reply_qid);
    wine_startup_log_event(logbuf);

out:
    __sync_lock_release( &wm_init_in_progress );
}

static int wm_is_available( void )
{
    wm_client_init();
    return wm_client_connected();
}

/* ========================================================================
 * HWND ↔ WM window mapping helpers
 * ======================================================================== */

static int sane_wm_window_count( void )
{
    int count = wm_window_count;

    if (count < 0) count = 0;
    if ((unsigned int)count > wm_window_capacity) count = (int)wm_window_capacity;
    return count;
}

static int wm_window_snapshot_count( void )
{
    int count;

    wm_windows_lock();
    count = sane_wm_window_count();
    wm_windows_unlock();
    return count;
}

static wine_wm_window_t *wm_window_at( int index )
{
    wine_wm_window_t *ww = NULL;
    int count;

    wm_windows_lock();
    count = sane_wm_window_count();
    if (index >= 0 && index < count)
        ww = wm_windows[index];
    wm_windows_unlock();
    return ww;
}

static BOOL ensure_wm_window_capacity( unsigned int needed )
{
    unsigned int new_capacity;
    wine_wm_window_t **new_windows;

    if (wm_window_capacity >= needed) return TRUE;

    new_capacity = wm_window_capacity ? wm_window_capacity : INITIAL_WM_WINDOWS;
    if (!new_capacity) new_capacity = 1;
    while (new_capacity < needed)
    {
        if (new_capacity > (unsigned int)(~0u / 2)) return FALSE;
        new_capacity *= 2;
    }
    if ((size_t)new_capacity > ((size_t)-1) / sizeof(*new_windows)) return FALSE;

    new_windows = realloc( wm_windows, (size_t)new_capacity * sizeof(*new_windows) );
    if (!new_windows) return FALSE;

    memset( new_windows + wm_window_capacity, 0,
            (size_t)(new_capacity - wm_window_capacity) * sizeof(*new_windows) );
    wm_windows = new_windows;
    wm_window_capacity = new_capacity;
    return TRUE;
}

static uint32_t myos_driver_current_tid( void )
{
    int tid = myos_fast_tid();
    if (tid <= 0) tid = myos_thread_self();

    if (tid > 0) return (uint32_t)tid;
    return (uint32_t)myos_get_pid();
}

static uint32_t hwnd_owner_tid( HWND hwnd )
{
    unsigned int owner_tid = 0;
    DWORD tid;

    if (!myos_win32u_window_owner_tid_fast(
            (unsigned int)(uintptr_t)hwnd, &owner_tid ) && owner_tid)
        return owner_tid;
    tid = get_window_thread( hwnd, NULL );
    if (tid) return (uint32_t)tid;
    return myos_driver_current_tid();
}

static wine_wm_window_t *find_wm_window( HWND hwnd )
{
    int i;
    int count;
    wine_wm_window_t *ret = NULL;

    wm_windows_lock();
    count = sane_wm_window_count();
    for (i = 0; i < count; i++)
        if (wm_windows[i] && wm_windows[i]->magic == WINE_WM_WINDOW_MAGIC &&
            wm_windows[i]->hwnd == hwnd) {
            ret = wm_windows[i];
            break;
        }
    wm_windows_unlock();
    return ret;
}

static wine_wm_window_t *find_owner_wm_window( HWND hwnd, HWND *owner_hwnd_out )
{
    HWND direct_owner;
    HWND candidates[4];
    int candidate_count = 0;
    int i;

    if (owner_hwnd_out) *owner_hwnd_out = NULL;
    if (!hwnd) return NULL;

    direct_owner = NtUserGetWindowRelative( hwnd, GW_OWNER );
    if (direct_owner) candidates[candidate_count++] = direct_owner;

    if (direct_owner)
    {
        HWND owner_root = NtUserGetAncestor( direct_owner, GA_ROOT );
        if (owner_root && owner_root != direct_owner)
            candidates[candidate_count++] = owner_root;

        owner_root = NtUserGetAncestor( direct_owner, GA_ROOTOWNER );
        if (owner_root && owner_root != direct_owner)
            candidates[candidate_count++] = owner_root;
    }

    {
        HWND root_owner = NtUserGetAncestor( hwnd, GA_ROOTOWNER );
        if (root_owner && root_owner != hwnd)
            candidates[candidate_count++] = root_owner;
    }

    for (i = 0; i < candidate_count; i++)
    {
        HWND candidate = candidates[i];
        wine_wm_window_t *ww;
        int j;

        if (!candidate || candidate == hwnd) continue;
        for (j = 0; j < i; j++)
            if (candidates[j] == candidate)
                break;
        if (j < i) continue;

        ww = find_wm_window( candidate );
        if (ww)
        {
            if (owner_hwnd_out) *owner_hwnd_out = candidate;
            return ww;
        }
    }

    return NULL;
}

static BOOL is_live_wm_window_ptr( const wine_wm_window_t *ww, const char *source )
{
    static unsigned int bad_ptr_log_count;
    int i;
    int count;
    BOOL live = FALSE;

    if (!ww) return FALSE;

    wm_windows_lock();
    count = sane_wm_window_count();
    for (i = 0; i < count; i++)
        if (wm_windows[i] == ww) {
            live = (ww->magic == WINE_WM_WINDOW_MAGIC && ww->hwnd != NULL);
            break;
        }
    wm_windows_unlock();
    if (live) return TRUE;

    if (bad_ptr_log_count++ < 16)
        DbgPrint("[DRV] stale wm window ptr ignored source=%s ptr=%p count=%d capacity=%u\n",
                 source ? source : "", ww, wm_window_count, wm_window_capacity);
    return FALSE;
}

static uint32_t wm_window_id_checked( wine_wm_window_t *ww, const char *source )
{
    if (!ww) return 0;
    if (!is_live_wm_window_ptr( ww, source )) return 0;

    if (ww->magic == WINE_WM_WINDOW_MAGIC &&
        ww->wm_window_id_shadow &&
        ww->wm_window_id != ww->wm_window_id_shadow)
    {
        char logbuf[160];
        DbgPrint("[DRV] WM id repair source=%s hwnd=%p bad=%u shadow=%u\n",
                 source ? source : "", ww->hwnd,
                 ww->wm_window_id, ww->wm_window_id_shadow);
        snprintf(logbuf, sizeof(logbuf), "wm_id repair source=%s hwnd=%p bad=%u shadow=%u",
                 source ? source : "", ww->hwnd,
                 ww->wm_window_id, ww->wm_window_id_shadow);
        wine_startup_log_event(logbuf);
        ww->wm_window_id = ww->wm_window_id_shadow;
    }

    return ww->wm_window_id;
}

/* A title as the window manager wants it: UTF-8, cut at a whole character.  (Each character was cut to 7 bits: the dash in Firefox' title was a box,
 * an umlaut another letter.) */
static void title_utf8( const WCHAR *text, int len, char *dst, unsigned int dst_size )
{
    unsigned int n = 0;
    int i;

    for (i = 0; i < len && text[i]; i++)
    {
        unsigned int c = text[i], more;
        if (c >= 0xd800 && c < 0xdc00 && i + 1 < len && text[i + 1] >= 0xdc00 && text[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (text[++i] - 0xdc00);
        else if (c >= 0xd800 && c < 0xe000) c = '?';
        else if (c < 0x20) c = ' ';
        more = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        if (n + more + 1 >= dst_size) break;
        dst[n++] = (char)(more == 0 ? c : more == 1 ? 0xc0 | c >> 6 : more == 2 ? 0xe0 | c >> 12 : 0xf0 | c >> 18);
        while (more--) dst[n++] = (char)(0x80 | ((c >> (6 * more)) & 0x3f));
    }
    dst[n] = 0;
}

static void copy_window_title( HWND hwnd, char *dst, unsigned int dst_size )
{
    WCHAR text[64];
    int len;

    if (!dst || !dst_size) return;

    dst[0] = '\0';
    len = NtUserInternalGetWindowText( hwnd, text, ARRAY_SIZE(text) );
    if (len > 0) title_utf8( text, len, dst, dst_size );
}

static int dialog_probe_log_left = 700;
static int dialog_flush_log_left = 240;

static BOOL dialog_probe_hwnd( HWND hwnd )
{
    LONG style, ex_style;

    if (!hwnd || hwnd == desktop_hwnd) return FALSE;
    if (is_transient_popup_hwnd( hwnd )) return FALSE;

    style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    if (style & WS_CHILD_) return FALSE;
    if (!(style & WS_POPUP_)) return FALSE;
    if (!(style & (WS_CAPTION_ | WS_THICKFRAME_ | WS_SYSMENU_))) return FALSE;

    ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    if (ex_style & WS_EX_APPWINDOW_) return FALSE;
    return TRUE;
}

static void dialog_probe_log_state( HWND hwnd, const char *tag,
                                    const RECT *surface_rect, const RECT *extra_rect,
                                    const char *extra_name )
{
    wine_wm_window_t *ww;
    RECT win_rect, client_rect;
    unsigned int foreground = 0, focus = 0, active = 0, capture = 0;
    LONG style, ex_style;
    HWND owner, root, root_owner;
    char title[64];
    char logbuf[320];
    int have_win, have_client;

    if (!dialog_probe_log_left || !dialog_probe_hwnd( hwnd )) return;
    dialog_probe_log_left--;

    style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    owner = NtUserGetWindowRelative( hwnd, GW_OWNER );
    root = NtUserGetAncestor( hwnd, GA_ROOT );
    root_owner = NtUserGetAncestor( hwnd, GA_ROOTOWNER );
    have_win = get_window_rect( hwnd, &win_rect, 0 );
    have_client = NtUserGetClientRect( hwnd, &client_rect, NtUserGetDpiForWindow( hwnd ) );
    myos_win32u_get_input_state_fast( &foreground, &focus, &active, &capture );
    copy_window_title( hwnd, title, sizeof(title) );

    snprintf(logbuf, sizeof(logbuf),
             "dialog_probe tag=%s hwnd=%p title='%s' style=0x%08lx ex=0x%08lx owner=%p root=%p root_owner=%p fg=%x focus=%x active=%x wr=(%d,%d)-(%d,%d) cr=(%d,%d)-(%d,%d)",
             tag ? tag : "", hwnd, title,
             style, ex_style, owner, root, root_owner,
             foreground, focus, active,
             have_win ? win_rect.left : 0, have_win ? win_rect.top : 0,
             have_win ? win_rect.right : 0, have_win ? win_rect.bottom : 0,
             have_client ? client_rect.left : 0, have_client ? client_rect.top : 0,
             have_client ? client_rect.right : 0, have_client ? client_rect.bottom : 0);
    wine_startup_log_event(logbuf);

    ww = find_wm_window( hwnd );
    snprintf(logbuf, sizeof(logbuf),
             "dialog_probe2 tag=%s hwnd=%p surf=(%d,%d)-(%d,%d) %s=(%d,%d)-(%d,%d) wm_id=%u win=(%d,%d %dx%d) host=(%d,%d %dx%d) canvas=%ux%u client=%d,%d %dx%d pending=%d force=%d",
             tag ? tag : "", hwnd,
             surface_rect ? surface_rect->left : 0, surface_rect ? surface_rect->top : 0,
             surface_rect ? surface_rect->right : 0, surface_rect ? surface_rect->bottom : 0,
             extra_name ? extra_name : "extra",
             extra_rect ? extra_rect->left : 0, extra_rect ? extra_rect->top : 0,
             extra_rect ? extra_rect->right : 0, extra_rect ? extra_rect->bottom : 0,
             ww ? wm_window_id_checked( ww, "dialog_probe" ) : 0,
             ww ? ww->window_x : 0, ww ? ww->window_y : 0,
             ww ? ww->window_w : 0, ww ? ww->window_h : 0,
             ww ? ww->host_x : 0, ww ? ww->host_y : 0,
             ww ? ww->host_w : 0, ww ? ww->host_h : 0,
             ww ? ww->canvas_w : 0, ww ? ww->canvas_h : 0,
             ww ? ww->client_x : 0, ww ? ww->client_y : 0,
             ww ? ww->client_w : 0, ww ? ww->client_h : 0,
             ww ? ww->pending_surface_redraw : 0,
             ww ? ww->force_full_flush : 0);
    wine_startup_log_event(logbuf);
}

/* [DRV-GEOM]: window geometry as the WM reports it vs. what Wine draws; limited
 * to the first 80 lines per process (white strip right of x=1024 on a 1280 desktop) */
static int drv_geom_lines = 0;   /* set to 80 when window geometry is in question (was on for the 1024px strip) */
static void drv_geom_log( const char *what, wine_wm_window_t *ww, int a, int b )
{
    char line[200];
    if (drv_geom_lines <= 0 || !ww) return;
    drv_geom_lines--;
    snprintf( line, sizeof(line), "[DRV-GEOM] %s hwnd=%p wm_id=%u host=(%d,%d %dx%d) client=(%d,%d %dx%d) canvas=%ux%u win=(%d,%d) a=%d b=%d\n",
              what, ww->hwnd, ww->wm_window_id, ww->host_x, ww->host_y, ww->host_w, ww->host_h,
              ww->client_x, ww->client_y, ww->client_w, ww->client_h, ww->canvas_w, ww->canvas_h,
              ww->window_x, ww->window_y, a, b );
    myos_print( line );
}

/* [DRV-CANVAS]: every change of a window's canvas (address, size) as this process sees it, and the
 * first copy into it - the last lines before a fault inside a canvas copy say which canvas the
 * copy believed in.  Canvas changes are rare (create, resize, destroy), so the log stays small. */
static void drv_canvas_log( const char *what, wine_wm_window_t *ww, uint32_t *canvas, unsigned w, unsigned h,
                            int a, int b, int c, int d )
{
    static int left = 400;
    char line[220];
    if (left <= 0) return;
    left--;
    snprintf( line, sizeof(line), "[DRV-CANVAS] pid %d tid %d %s hwnd=%p wm_id=%u canvas=%p %ux%u (%d,%d,%d,%d)\n",
              (int)myos_get_pid(), (int)myos_thread_self(), what, ww ? ww->hwnd : NULL, ww ? ww->wm_window_id : 0,
              canvas, w, h, a, b, c, d );
    myos_print( line );
}

static void refresh_wm_canvas_info( wine_wm_window_t *ww )
{
    wm_cmd_header_t gcmd;
    wm_reply_canvas_info_t reply;
    char reply_name[32];
    unsigned int msg_type, sender;
    int reply_qid;

    if (!is_live_wm_window_ptr( ww, "get_canvas_entry" ) || wm_cmd_qid < 0) return;

    reply_qid = create_temp_reply_queue( reply_name, sizeof(reply_name) );
    if (reply_qid < 0) return;

    memset( &gcmd, 0, sizeof(gcmd) );
    gcmd.cmd = WM_CMD_GET_CANVAS;
    gcmd.window_id = wm_window_id_checked( ww, "get_canvas" );
    if (!gcmd.window_id)
    {
        myos_msgq_close( reply_qid );
        return;
    }
    gcmd.reply_qid = reply_qid;
    gcmd.sender_pid = (uint32_t)wm_client_pid;

    if (myos_msgq_send( wm_cmd_qid, 1, &gcmd, sizeof(gcmd) ) >= 0 &&
        myos_msgq_recv( reply_qid, WM_REPLY_CANVAS_INFO, &reply, sizeof(reply), &msg_type, &sender ) > 0 &&
        reply.reply_type == WM_REPLY_CANVAS_INFO &&
        is_live_wm_window_ptr( ww, "get_canvas_reply" ))
    {
        if (ww->canvas != (uint32_t *)(uintptr_t)reply.canvas_addr || ww->canvas_w != reply.canvas_w ||
            ww->canvas_h != reply.canvas_h)
            drv_canvas_log( "refresh", ww, (uint32_t *)(uintptr_t)reply.canvas_addr, reply.canvas_w, reply.canvas_h,
                            (int)ww->canvas_w, (int)ww->canvas_h, 0, 0 );
        ww->canvas = (uint32_t *)(uintptr_t)reply.canvas_addr;
        ww->canvas_w = reply.canvas_w;
        ww->canvas_h = reply.canvas_h;
        ww->client_x = reply.client_x;
        ww->client_y = reply.client_y;
        ww->client_w = reply.client_w;
        ww->client_h = reply.client_h;
        drv_geom_log( "canvas-refresh", ww, 0, 0 );

        if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
        {
            char logbuf[224];
            dialog_probe_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_canvas_refresh hwnd=%p wm_id=%u canvas=%ux%u client=%d,%d %dx%d host=(%d,%d %dx%d)",
                     ww->hwnd, wm_window_id_checked( ww, "canvas_refresh" ),
                     ww->canvas_w, ww->canvas_h,
                     ww->client_x, ww->client_y, ww->client_w, ww->client_h,
                     ww->host_x, ww->host_y, ww->host_w, ww->host_h);
            wine_startup_log_event(logbuf);
        }
    }

    myos_msgq_close( reply_qid );
}

static void merge_pending_wm_invalidate( wine_wm_window_t *ww, int x, int y, int w, int h );

static void invalidate_wm_window( wine_wm_window_t *ww )
{
    wm_cmd_invalidate_t inv;
    int rc;

    if (!is_live_wm_window_ptr( ww, "invalidate_entry" ) || wm_cmd_qid < 0) return;

    memset( &inv, 0, sizeof(inv) );
    inv.hdr.cmd = WM_CMD_INVALIDATE;
    inv.hdr.window_id = wm_window_id_checked( ww, "invalidate" );
    if (!inv.hdr.window_id) return;
    inv.hdr.reply_qid = -1;
    inv.hdr.sender_pid = (uint32_t)wm_client_pid;
    inv.x = 0;
    inv.y = 0;
    inv.w = (int)ww->canvas_w;
    inv.h = (int)ww->canvas_h;
    ww->pending_invalidate_valid = 0;
    rc = myos_msgq_try_send( wm_cmd_qid, 1, &inv, sizeof(inv) );
    if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[192];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_invalidate_full hwnd=%p wm_id=%u rc=%d canvas=%ux%u host=(%d,%d %dx%d)",
                 ww->hwnd, wm_window_id_checked( ww, "invalidate_full_log" ), rc,
                 ww->canvas_w, ww->canvas_h,
                 ww->host_x, ww->host_y, ww->host_w, ww->host_h);
        wine_startup_log_event(logbuf);
    }
    if (rc >= 0)
        ww->last_invalidate_send_us = myos_timer_get_monotonic_us();
    else if (inv.w > 0 && inv.h > 0)
        merge_pending_wm_invalidate( ww, inv.x, inv.y, inv.w, inv.h );
}

static int send_wm_invalidate_rect_now( wine_wm_window_t *ww, int x, int y, int w, int h )
{
    wm_cmd_invalidate_t inv;
    int rc;

    if (!is_live_wm_window_ptr( ww, "invalidate_rect_entry" ) || wm_cmd_qid < 0) return -1;
    if (w <= 0 || h <= 0) return -1;

    memset( &inv, 0, sizeof(inv) );
    inv.hdr.cmd = WM_CMD_INVALIDATE;
    inv.hdr.window_id = wm_window_id_checked( ww, "invalidate_rect" );
    if (!inv.hdr.window_id) return -1;
    inv.hdr.reply_qid = -1;
    inv.hdr.sender_pid = (uint32_t)wm_client_pid;
    inv.x = x;
    inv.y = y;
    inv.w = w;
    inv.h = h;
    rc = myos_msgq_try_send( wm_cmd_qid, 1, &inv, sizeof(inv) );
    if (ww->log_dialog && dialog_probe_log_left > 0)
    {
        char logbuf[224];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_invalidate_rect hwnd=%p wm_id=%u rc=%d rect=(%d,%d %dx%d) canvas=%ux%u host=(%d,%d %dx%d)",
                 ww->hwnd, wm_window_id_checked( ww, "invalidate_rect_log" ), rc,
                 x, y, w, h, ww->canvas_w, ww->canvas_h,
                 ww->host_x, ww->host_y, ww->host_w, ww->host_h);
        wine_startup_log_event(logbuf);
    }
    if (rc >= 0) ww->last_invalidate_send_us = myos_timer_get_monotonic_us();
    return rc;
}

static void merge_pending_wm_invalidate( wine_wm_window_t *ww, int x, int y, int w, int h )
{
    int left, top, right, bottom;

    if (!is_live_wm_window_ptr( ww, "merge_invalidate" )) return;
    if (!ww->pending_invalidate_valid)
    {
        ww->pending_inv_x = x;
        ww->pending_inv_y = y;
        ww->pending_inv_w = w;
        ww->pending_inv_h = h;
        ww->pending_invalidate_valid = 1;
        ww->pending_invalidate_count = 1;
        return;
    }

    left = ww->pending_inv_x;
    top = ww->pending_inv_y;
    right = left + ww->pending_inv_w;
    bottom = top + ww->pending_inv_h;
    if (x < left) left = x;
    if (y < top) top = y;
    if (x + w > right) right = x + w;
    if (y + h > bottom) bottom = y + h;

    ww->pending_inv_x = left;
    ww->pending_inv_y = top;
    ww->pending_inv_w = right - left;
    ww->pending_inv_h = bottom - top;
    ww->pending_invalidate_count++;
}

static void flush_pending_wm_invalidate( wine_wm_window_t *ww, BOOL force )
{
    uint64_t now_us;

    if (!is_live_wm_window_ptr( ww, "flush_invalidate" ) ||
        !ww->pending_invalidate_valid || wm_cmd_qid < 0) return;

    now_us = myos_timer_get_monotonic_us();
    if (!force && ww->last_invalidate_send_us &&
        now_us - ww->last_invalidate_send_us < MYOS_WM_INVALIDATE_FRAME_INTERVAL_US)
        return;

    if (send_wm_invalidate_rect_now( ww, ww->pending_inv_x, ww->pending_inv_y,
                                     ww->pending_inv_w, ww->pending_inv_h ) >= 0)
    {
        ww->pending_invalidate_valid = 0;
        ww->pending_invalidate_count = 0;
    }
}

static void flush_all_pending_wm_invalidates( BOOL force )
{
    int i;
    int count = wm_window_snapshot_count();

    for (i = 0; i < count; i++)
        flush_pending_wm_invalidate( wm_window_at( i ), force );
}

static void invalidate_wm_window_rect( wine_wm_window_t *ww, int x, int y, int w, int h )
{
    uint64_t now_us;

    if (!is_live_wm_window_ptr( ww, "invalidate_rect_queue" ) || wm_cmd_qid < 0) return;
    if (w <= 0 || h <= 0) return;

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (ww->canvas_w && x + w > (int)ww->canvas_w) w = (int)ww->canvas_w - x;
    if (ww->canvas_h && y + h > (int)ww->canvas_h) h = (int)ww->canvas_h - y;
    if (w <= 0 || h <= 0) return;

    if (ww->pending_invalidate_valid)
    {
        merge_pending_wm_invalidate( ww, x, y, w, h );
        flush_pending_wm_invalidate( ww, FALSE );
        return;
    }

    now_us = myos_timer_get_monotonic_us();
    if (ww->last_invalidate_send_us &&
        now_us - ww->last_invalidate_send_us < MYOS_WM_INVALIDATE_FRAME_INTERVAL_US)
    {
        merge_pending_wm_invalidate( ww, x, y, w, h );
        return;
    }

    if (send_wm_invalidate_rect_now( ww, x, y, w, h ) < 0)
        merge_pending_wm_invalidate( ww, x, y, w, h );
}

static int ascii_equal_ci( const char *a, const char *b )
{
    while (a && b && *a && *b)
    {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return 0;
    }
    return a && b && !*a && !*b;
}

static const char *hwnd_debug_class_name( HWND hwnd, char *buf, unsigned int size )
{
    WCHAR wbuf[64];
    UNICODE_STRING name;
    int len;
    unsigned int i, count;

    if (!buf || !size) return "";
    buf[0] = 0;
    if (!hwnd) return "(null)";

    name.Buffer = wbuf;
    name.Length = 0;
    name.MaximumLength = sizeof(wbuf);
    len = NtUserGetClassName( hwnd, FALSE, &name );
    if (len <= 0) return "(no-class)";

    count = (unsigned int)len;
    if (count >= size) count = size - 1;
    for (i = 0; i < count; i++)
    {
        WCHAR ch = wbuf[i];
        buf[i] = (ch >= 32 && ch < 127) ? (char)ch : '?';
    }
    buf[count] = 0;
    return buf;
}

static BOOL hwnd_class_is_ascii( HWND hwnd, const char *name )
{
    char cls_name[64];
    hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) );
    return ascii_equal_ci( cls_name, name );
}

static BOOL hwnd_is_combo_lbox( HWND hwnd )
{
    return hwnd_class_is_ascii( hwnd, "ComboLBox" );
}

static BOOL hwnd_is_popup_menu( HWND hwnd )
{
    return hwnd_class_is_ascii( hwnd, "#32768" );
}

static BOOL hwnd_is_tooltip( HWND hwnd )
{
    return hwnd_class_is_ascii( hwnd, "tooltips_class32" );
}

static BOOL hwnd_is_combo_related( HWND hwnd )
{
    HWND parent;

    if (!hwnd) return FALSE;
    if (hwnd_is_combo_lbox( hwnd ) ||
        hwnd_class_is_ascii( hwnd, "ComboBox" ) ||
        hwnd_class_is_ascii( hwnd, "ComboBoxEx32" ))
        return TRUE;

    parent = NtUserGetAncestor( hwnd, GA_PARENT );
    return parent && (hwnd_is_combo_lbox( parent ) ||
                      hwnd_class_is_ascii( parent, "ComboBox" ) ||
                      hwnd_class_is_ascii( parent, "ComboBoxEx32" ));
}

/* The list of a "simple" combo box is always visible and a real child inside it - no pop-up.  With a window of its
 * own it stood as a grey bar at the screen position of its place in the combo box (0,48, 2026-12-22).
 * The combo box makes a list that drops down as a tool window, the other one not; the combo box's class name says
 * nothing (Delphi registers it as TComboBox). */
static BOOL hwnd_is_simple_combo_list( HWND hwnd )
{
    return !(NtUserGetWindowLongW( hwnd, GWL_EXSTYLE ) & WS_EX_TOOLWINDOW_);
}

static BOOL hwnd_needs_popup_host( HWND hwnd )
{
    return (hwnd_is_combo_lbox( hwnd ) && !hwnd_is_simple_combo_list( hwnd )) ||
           hwnd_is_popup_menu( hwnd ) ||
           hwnd_is_tooltip( hwnd );
}

/* A dialog that draws its own title: an owned popup without a title bar, but with a system menu and
 * the dialog frame.  Chrome's window-modal dialogs are made that way (WS_POPUP | WS_SYSMENU,
 * WS_EX_DLGMODALFRAME; the owner is disabled meanwhile).  Taken for an embedded rendering window it
 * got no window of its own on the desktop: the browser stood there disabled, white and without the
 * question it was waiting for.  Menus drawn by a program are topmost or tool windows. */
static BOOL is_captionless_dialog( LONG style, LONG ex_style )
{
    return (style & WS_POPUP_) && !(style & WS_CHILD_) && (style & WS_CAPTION_) != WS_CAPTION_ &&
           (style & 0x00080000 /* WS_SYSMENU */) && (ex_style & 0x00000001 /* WS_EX_DLGMODALFRAME */) &&
           !(ex_style & (WS_EX_TOPMOST_ | WS_EX_TOOLWINDOW_));
}

/* A window without any frame that belongs to another one and is neither always on top nor a tool window: a dialog or
 * a panel the program draws from edge to edge (Qt programs with a frame of their own: Audacity's "first steps").  Menus
 * and tool tips have one of these marks. */
static BOOL is_frameless_owned( LONG style, LONG ex_style, HWND hwnd )
{
    return (style & WS_POPUP_) && !(style & (WS_CHILD_ | WS_CAPTION_ | WS_THICKFRAME_)) &&
           !(ex_style & (WS_EX_TOPMOST_ | WS_EX_TOOLWINDOW_ | WS_EX_NOACTIVATE_)) &&
           NtUserGetWindowRelative( hwnd, GW_OWNER ) != NULL;
}

static BOOL is_transient_popup_hwnd( HWND hwnd )
{
    LONG style, ex_style;

    if (!hwnd) return FALSE;
    if (hwnd_needs_popup_host( hwnd )) return TRUE;

    style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    if ((style & WS_CHILD_) || !(style & WS_POPUP_)) return FALSE;
    if (style & WS_THICKFRAME_) return FALSE;
    if ((style & WS_CAPTION_) == WS_CAPTION_) return FALSE;       /* a title bar */

    ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    if (ex_style & WS_EX_APPWINDOW_) return FALSE;
    if (is_captionless_dialog( style, ex_style ) || is_frameless_owned( style, ex_style, hwnd )) return FALSE;
    /* WS_CAPTION is WS_BORDER | WS_DLGFRAME.  A popup with only one of the two has a frame and
     * no title bar: a program's own menus (Open Salamander draws its menus as such windows) and
     * tool tips.  Taken for a captioned window, the window manager treated an open menu as a
     * modal window of its owner and swallowed every press on the owner - the menu could not be
     * closed by clicking beside it.  Such a window is transient when it belongs to another
     * window or stays on top; without either it is the program's own window as before (a
     * splash screen, a launcher). */
    if ((style & WS_CAPTION_) && !(ex_style & WS_EX_TOPMOST_) && !NtUserGetWindowRelative( hwnd, GW_OWNER ))
        return FALSE;
    /* No owner, no tool window, may take the keyboard: on Windows it has a button in the taskbar, with a frame or without, always on top or not - a game that
     * fills the screen.  As a menu it could not be found again after the Windows key or Alt+Tab. */
    if (!(ex_style & (WS_EX_TOOLWINDOW_ | WS_EX_NOACTIVATE_)) && !NtUserGetWindowRelative( hwnd, GW_OWNER ))
        return FALSE;

    return TRUE;
}

static BOOL show_cmd_activates_window( INT cmd )
{
    switch (cmd)
    {
    case SW_SHOWNOACTIVATE:
    case SW_SHOWNA:
    case SW_SHOWMINNOACTIVE:
        return FALSE;
    default:
        return TRUE;
    }
}

static BOOL should_focus_wm_window( HWND hwnd, INT show_cmd )
{
    LONG style, ex_style;

    if (!hwnd) return FALSE;
    if (!show_cmd_activates_window( show_cmd )) return FALSE;

    style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    if (style & WS_CHILD_) return FALSE;

    ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    if (ex_style & WS_EX_NOACTIVATE_) return FALSE;
    if (is_transient_popup_hwnd( hwnd )) return FALSE;

    return TRUE;
}

/* Tell the WM how high the window's own non-client band is (client.top - window.top in
 * host pixels): the host window is undecorated and the WM used to treat the top
 * title-bar-height + 8 px as a draggable caption for every Wine window, which took
 * the presses on Firefox's tab strip (client area from the very top).  Wine's own
 * WM_NCHITTEST answers the hit test inside that band and the WM only drags where the
 * frame really is. */
extern UINT myos_raw_system_dpi( void );        /* sysparams.c */
extern COLORREF myos_caption_background( HWND hwnd );    /* defwnd.c */
static void send_nc_top( wine_wm_window_t *ww, int top )
{
    struct { wm_cmd_header_t hdr; int top; } cmd;

    if (ww->nc_top_sent_plus1 == top + 1) return;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_NC_TOP;
    cmd.hdr.window_id = wm_window_id_checked( ww, "nc_top" );
    if (!cmd.hdr.window_id) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.top = top;
    if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0)
        ww->nc_top_sent_plus1 = top + 1;
}

/* A window with a title bar and a border to drag never covers the taskbar; a browser takes both away for a film.  One with WS_EX_NOACTIVATE - a keyboard on
 * the screen, a bar with buttons - is used while another one has the keyboard. */
static void send_framed( wine_wm_window_t *ww )
{
    struct { wm_cmd_header_t hdr; int top; } cmd;
    int want = (ww->style & WS_CAPTION_) == WS_CAPTION_ && (ww->style & WS_THICKFRAME_);

    if (NtUserGetWindowLongW( ww->hwnd, GWL_EXSTYLE ) & WS_EX_NOACTIVATE_) want |= 2;
    if (NtUserGetWindowLongW( ww->hwnd, GWL_STYLE ) & 0x08000000 /* WS_DISABLED */) want |= 4;
    if (ww->framed_sent == want + 1) return;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_FRAMED;
    if (!(cmd.hdr.window_id = wm_window_id_checked( ww, "framed" ))) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.top = want;
    if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0) ww->framed_sent = want + 1;
}

/* A window that is disabled (its modal dialog is open) or enabled again: a press on it goes to the dialog, or to the window.  Tool windows and
 * "Find and Replace" leave the window they belong to enabled. */
static void myos_set_window_style( HWND hwnd, INT offset, STYLESTRUCT *style )
{
    wine_wm_window_t *ww;

    if (offset != GWL_STYLE || !((style->styleOld ^ style->styleNew) & 0x08000000 /* WS_DISABLED */) || (style->styleNew & WS_CHILD_)) return;
    if ((ww = find_wm_window( hwnd ))) send_framed( ww );
}

/* the corners a program wants (DwmSetWindowAttribute, Wine patch 0191); like read_glass never from a flush */
static void send_corners( wine_wm_window_t *ww )
{
    struct { wm_cmd_header_t hdr; int top; } cmd;
    int want = (int)(UINT_PTR)NtUserGetProp( ww->hwnd, L"MyOSDwmCorner" );

    if (want == ww->corner_sent || want < 0 || want > 4) return;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_CORNERS;
    if (!(cmd.hdr.window_id = wm_window_id_checked( ww, "corners" ))) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.top = want;
    if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0) ww->corner_sent = want;
}

/* A program that draws its own title bar and extended the frame into it (Wine patch 0156 keeps the height in the
 * window property) leaves the place of the three buttons to the system.  Returns what the WM gets: -height or 0.
 * Never from a flush: it takes the USER lock, and the thread that has it may be waiting for the surface which the flush
 * holds (NtUserDrawIconEx draws under the USER lock).  Chrome stood still for good that way (user, 2026-12-23). */
static void layer_allow_send( wine_wm_window_t *ww );
static void layer_painted( const wine_wm_window_t *ww, const RECT *part, const BITMAPINFO *info, const void *bits );
static BOOL composed_popup( HWND hwnd );
static int read_glass( wine_wm_window_t *ww )
{
    UINT_PTR v = (UINT_PTR)NtUserGetProp( ww->hwnd, L"MyOSDwmGlass" ), back = v ? (UINT_PTR)NtUserGetProp( ww->hwnd, L"MyOSBackdrop" ) : 0;
    UINT raw = myos_raw_system_dpi(), dpi = NtUserGetDpiForWindow( ww->hwnd );
    uint32_t tone;
    int h = (int)((v >> 16) & 0x7fff), old_top = ww->glass_top, old_back = ww->backdrop;

    if (back < 2 || back > 4) back = 0;                          /* DWMSBT_AUTO, DWMSBT_NONE */
    if (raw && dpi) h = (h * (int)raw + (int)dpi / 2) / (int)dpi;
    if (h > (int)ww->canvas_h / 2) h = 0;                       /* the whole window is glass: not a title bar */
    ww->glass_top = back && !h ? (int)ww->canvas_h : h;
    ww->backdrop = back != 0;
    ww->glass_checked = (uint32_t)(myos_timer_get_monotonic_us() / 10000);
    if (back)
    {
        /* DWMWA_SYSTEMBACKDROP_TYPE (Wine patch 0191).  Windows 11 shows the wallpaper there, blurred and tinted until a tone is left; here it is the tone. */
        int dark = NtUserGetProp( ww->hwnd, L"MyOSDwmDark" ) != NULL;
        tone = back == 3 ? (dark ? 0x2c2c2c : 0xf9f9f9)         /* menus, flyouts (acrylic) */
             : back == 4 ? (dark ? 0x1c1c1c : 0xe8e8e8)         /* a title bar with tabs (Mica Alt) */
             : dark ? 0x202020 : 0xf3f3f3;                      /* Mica */
    }
    else
    {
        COLORREF c = myos_caption_background( ww->hwnd );
        tone = (uint32_t)(GetRValue( c ) << 16 | GetGValue( c ) << 8 | GetBValue( c ));
    }
    tone |= 0xff000000u;
    if (ww->layer_pid && (back || old_back) && (old_top != ww->glass_top || old_back != ww->backdrop || tone != ww->glass_color))
    {
        ww->glass_color = tone;
        layer_allow_send( ww );
    }
    ww->glass_color = tone;
    if (h >= 16 && raw && dpi)
    {
        /* the strip may hold more than a title bar (Windows 11's Notepad: tabs and tool bar): the buttons keep the title bar's height, a lower strip cuts
         * them (measured: build/apptest/apps/capbtn.c) */
        int bar = NtUserGetSystemMetricsForDpi( 4, dpi ) + NtUserGetSystemMetricsForDpi( (ww->style & WS_THICKFRAME_) ? 33 : 8, dpi ) + NtUserGetSystemMetricsForDpi( 92, dpi );
        bar = (bar * (int)raw + (int)dpi / 2) / (int)dpi;
        if (bar >= 16 && h > bar) h = bar;
    }
    return h >= 16 && (ww->style & (WS_CAPTION_ | WS_SYSMENU_)) == (WS_CAPTION_ | WS_SYSMENU_) ? -h : 0;
}

/* a pixel of the glass, with what lies behind it: a picture with transparency has the colours multiplied already */
static inline uint32_t glass_pixel( uint32_t p, uint32_t tone )
{
    uint32_t a = p >> 24, n = 255 - a;

    if (a == 255) return p;
    if (!p) return tone;
    if (!a) return p | 0xff000000u;                             /* drawn by GDI, which knows no transparency */
    n += n >> 7;
    return 0xff000000u | (((p & 0xff00ff) + (((tone & 0xff00ff) * n >> 8) & 0xff00ff)) & 0xff00ff) | (((p & 0xff00) + (((tone & 0xff00) * n >> 8) & 0xff00)) & 0xff00);
}

/* A program with a title bar of its own leaves the upper line of its window free (WinUI 3: one pixel): Windows draws the edge of the window there.  Some say so with a line of
 * glass, others only begin their picture below it; what they leave in the line is black or white.  Returns how many rows that are. */
static inline int glass_line( const wine_wm_window_t *ww )
{
    if (!ww->own_caption || ww->backdrop) return 0;
    return ww->glass_top > 0 && ww->glass_top <= 4 ? ww->glass_top : ww->picture_top;
}
/* a picture of the GPU came into this part of the window: does it fill the window but for that line? */
extern void window_surface_set_pictures( HWND hwnd, const RECT *part );      /* dce.c */
static inline void note_picture( wine_wm_window_t *ww, const RECT *r )
{
    if (ww->own_caption && r->left <= ww->edge_l && r->right >= (int)ww->canvas_w - ww->edge_r && r->bottom >= (int)ww->canvas_h - ww->edge_b - 1)
        ww->picture_top = r->top > 0 && r->top <= 4 ? r->top : 0;
}

/* nothing of the program's own: black, white, or the tone that finish_own_caption() put there itself */
static inline BOOL free_pixel( const wine_wm_window_t *ww, uint32_t p )
{
    p &= 0xffffff;
    return !p || p == 0xffffff || p == (ww->glass_color & 0xffffff);
}

/* The same for what GDI brought (pictures of the GPU come that way, too, when the window has others inside).  It may be a program's own painting, so more is asked for: one row
 * only, and nothing of the program in it. */
static void note_painting( wine_wm_window_t *ww, const RECT *r )
{
    const uint32_t *c;
    int w = (int)ww->canvas_w, i;

    if (!ww->own_caption || w < 64 || r->left > ww->edge_l || r->right < w - ww->edge_r || r->bottom < (int)ww->canvas_h - ww->edge_b - 1) return;
    if (r->top > 1 || (r->top == 1 && ww->picture_top == 1)) return;
    if (r->top <= 0) { ww->picture_top = 0; return; }
    InterlockedIncrement( &ww->canvas_users );
    if (!ww->dying && (c = ww->canvas))
    {
        for (i = 1; i < 5; i++) if (!free_pixel( ww, c[w * i / 5] )) break;
        if (i == 5) ww->picture_top = 1;
    }
    InterlockedDecrement( &ww->canvas_users );
}

/* What Windows' compositor adds to such a window.  The frame beside and below the client area is invisible there: the
 * pixels next to it are continued (a dark program had white edges).  A pixel the program left untouched in the extended
 * frame shows the caption's colour (it was black).  The rectangle grows by what was added. */
static void finish_own_caption( wine_wm_window_t *ww, RECT *r )
{
    int w, h, x, y, bottom;
    uint32_t *c;

    if (!ww->own_caption || ww->layered_active || ww->see_through || ww->shaped) return;
    if (!ww->edge_l && !ww->edge_r && !ww->edge_b && !ww->glass_top && !ww->picture_top) return;
    InterlockedIncrement( &ww->canvas_users );
    if (ww->dying || !(c = ww->canvas)) goto done;
    w = (int)ww->canvas_w; h = (int)ww->canvas_h;
    if (r->left < 0) r->left = 0;
    if (r->top < 0) r->top = 0;
    if (r->right > w) r->right = w;
    if (r->bottom > h) r->bottom = h;
    if (w < 64 || h < 64 || r->left >= r->right || r->top >= r->bottom) goto done;
    if ((bottom = glass_line( ww )))                            /* the line is continued upwards like the other edges */
    {
        if (r->top <= bottom)
        {
            r->top = 0;
            if (r->bottom < bottom) r->bottom = bottom;
            for (y = 0; y < bottom; y++) memcpy( c + y * w + r->left, c + bottom * w + r->left, (r->right - r->left) * sizeof(*c) );
        }
    }
    else for (y = r->top; y < r->bottom && y < ww->glass_top; y++)
        for (x = r->left; x < r->right; x++) if (!c[y * w + x]) c[y * w + x] = ww->glass_color;
    bottom = h - ww->edge_b;
    if (r->left <= ww->edge_l) r->left = 0;
    if (r->right >= w - ww->edge_r) r->right = w;
    if (r->bottom >= bottom) r->bottom = h;
    for (y = r->top; y < r->bottom && y < bottom; y++)
    {
        uint32_t *row = c + y * w;
        if (!r->left) for (x = 0; x < ww->edge_l; x++) row[x] = row[ww->edge_l];
        if (r->right == w) for (x = w - ww->edge_r; x < w; x++) row[x] = row[w - ww->edge_r - 1];
    }
    for (y = bottom; y < r->bottom; y++) memcpy( c + y * w + r->left, c + (bottom - 1) * w + r->left, (size_t)(r->right - r->left) * 4 );
done:
    InterlockedDecrement( &ww->canvas_users );
}

/* A program that is drawn at 96 dpi and stretched counts in its own coordinates, the window manager in the screen's pixels. */
static RECT raw_to_own( HWND hwnd, RECT rect )
{
    UINT raw = 0, own = NtUserGetDpiForWindow( hwnd );
    get_win_monitor_dpi( hwnd, &raw );
    return raw && own ? map_dpi_rect( rect, raw, own ) : rect;
}
static RECT own_to_raw( HWND hwnd, RECT rect )
{
    UINT raw = 0, own = NtUserGetDpiForWindow( hwnd );
    get_win_monitor_dpi( hwnd, &raw );
    return raw && own ? map_dpi_rect( rect, own, raw ) : rect;
}
/* the place a maximized window goes back to, else the one it has (in its own coordinates) */
static BOOL normal_place( HWND hwnd, RECT *rect )
{
    WINDOWPLACEMENT place = { .length = sizeof(place) };
    UINT context = set_thread_dpi_awareness_context( get_window_dpi_awareness_context( hwnd ) );
    BOOL ok = NtUserGetWindowPlacement( hwnd, &place );
    set_thread_dpi_awareness_context( context );
    *rect = place.rcNormalPosition;
    return ok;
}

/* Is the window maximized, and where does it go back to?  The window manager draws the button at the right, brings the window back when it is pulled off by
 * its title bar and gives it no edges to drag. */
static void send_frame_state( wine_wm_window_t *ww )
{
    int maximized = (ww->style & WS_MAXIMIZE) != 0;
    wm_cmd_geometry_t cmd;

    if (ww->maximized_sent == maximized || wm_cmd_qid < 0 || (ww->style & WS_MINIMIZE)) return;       /* (minimized it keeps what it was) */
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_FRAME_STATE;
    cmd.hdr.window_id = wm_window_id_checked( ww, "frame_state" );
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    if (!cmd.hdr.window_id) return;
    if (maximized)
    {
        RECT back;
        if (!normal_place( ww->hwnd, &back )) return;
        back = own_to_raw( ww->hwnd, back );
        cmd.x = back.left;
        cmd.y = back.top;
        cmd.w = max( 1, back.right - back.left );
        cmd.h = max( 1, back.bottom - back.top );
    }
    if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0) ww->maximized_sent = maximized;
}

/* The window manager puts the window on a part of the screen (a half, a zone of the chooser).  As long as it stays there its normal place is the one it had
 * before: the title bar pulls it off with its old size, and maximized and restored it goes back there (Windows 11, build/apptest/apps/maxwin.c). */
static void note_on_part( wine_wm_window_t *ww, int x, int y )
{
    HWND hwnd = ww->hwnd;
    RECT place, at = { x, y, x, y };

    if (ww->on_part || !normal_place( hwnd, &place )) return;           /* from one part to another: the place before the first one */
    at = raw_to_own( hwnd, at );
    OffsetRect( &place, at.left - place.left, at.top - place.top );
    ww->before_part = place;
    ww->on_part = TRUE;
}
BOOL myos_driver_on_part( HWND hwnd, RECT *before )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    if (!ww || !ww->on_part) return FALSE;
    if (before) *before = ww->before_part;
    return TRUE;
}

static void report_nc_top_to_wm( wine_wm_window_t *ww, const struct window_rects *rects )
{
    int top;

    if (!ww || !rects || wm_cmd_qid < 0) return;
    top = rects->client.top - rects->window.top;
    if (top < 0) top = 0;
    if (top > 4096) top = 4096;
    /* A menu bar lies between the caption and the client area.  It is not caption: with the whole
     * band reported, the WM took every press on the menu bar for a title-bar press (a drag, or the
     * system menu for the leftmost 36 px) and no menu of a Windows program opened by the mouse
     * (2026-12-19).  The band the WM may treat as caption ends where the caption ends. */
    if ((ww->style & WS_CAPTION_) == WS_CAPTION_)
    {
        int border = rects->client.left - rects->window.left;
        int cap = NtUserGetSystemMetrics( (NtUserGetWindowLongW( ww->hwnd, GWL_EXSTYLE ) & 0x00000080L /* WS_EX_TOOLWINDOW */) ? 51 /* SM_CYSMCAPTION */ : 4 /* SM_CYCAPTION */ );
        /* the rectangles are screen pixels, the metric belongs to the window's DPI: a DPI-unaware program at 200 %
         * reported half the caption, and the WM drew its buttons above the ones in the frame (2026-12-22) */
        UINT raw = myos_raw_system_dpi(), dpi = NtUserGetDpiForWindow( ww->hwnd );
        if (raw && dpi)
        {
            cap = NtUserGetSystemMetricsForDpi( (NtUserGetWindowLongW( ww->hwnd, GWL_EXSTYLE ) & 0x00000080L) ? 51 : 4, dpi );
            cap = (cap * (int)raw + (int)dpi / 2) / (int)dpi;
        }
        if (border < 0) border = 0;
        if (cap > 0 && border + cap < top) top = border + cap;
    }
    {
        int l = rects->client.left - rects->window.left, r = rects->window.right - rects->client.right, b = rects->window.bottom - rects->client.bottom;

        int old = ww->edge_l | ww->edge_r << 8 | ww->edge_b << 16;

        ww->own_caption = !top && (ww->style & (WS_CAPTION_ | WS_THICKFRAME_)) && !(ww->style & WS_CHILD_);
        ww->edge_l = ww->own_caption && l > 0 && l <= 24 ? l : 0;
        ww->edge_r = ww->own_caption && r > 0 && r <= 24 ? r : 0;
        ww->edge_b = ww->own_caption && b > 0 && b <= 24 ? b : 0;
        if (ww->layer_pid && old != (ww->edge_l | ww->edge_r << 8 | ww->edge_b << 16)) layer_allow_send( ww );
        if (ww->own_caption) top = read_glass( ww );
        else if (!(ww->style & WS_CHILD_) && NtUserGetProp( ww->hwnd, L"MyOSBackdrop" ))     /* a menu that shines through */
        {
            read_glass( ww );
            if (!ww->backdrop) ww->glass_top = 0;
        }
        else ww->glass_top = ww->backdrop = 0;
        ww->composed = composed_popup( ww->hwnd );
        if (!(ww->style & WS_CHILD_)) { send_corners( ww ); send_framed( ww ); }
    }
    send_nc_top( ww, top );
}

/* UpdateLayeredWindow supplies the alpha format separately from the bitmap. */
void myos_record_layered_blend( HWND hwnd, BOOL per_pixel )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    if (ww) ww->layered_blend = per_pixel ? LAYERED_BLEND_PER_PIXEL : LAYERED_BLEND_OPAQUE;
    else NtUserSetProp( hwnd, L"MyOSLayered", (HANDLE)(ULONG_PTR)(per_pixel ? 2 : 1) );     /* the first picture comes before the window is shown (GTK) */
}

static volatile LONG windows_with_holes;       /* has there ever been one that is not there everywhere? */

/* Is there nothing of the window at this point of the screen (a layered one with holes)?  The pointer goes through there. */
BOOL myos_window_hole_at( HWND hwnd, POINT pt, UINT dpi )
{
    wine_wm_window_t *ww;
    BOOL ret = FALSE;
    UINT raw = myos_raw_system_dpi();
    int x, y;

    if (!windows_with_holes || !(ww = find_wm_window( NtUserGetAncestor( hwnd, GA_ROOT ) ))) return FALSE;
    InterlockedIncrement( &ww->canvas_users );
    x = (dpi && raw ? (int)((LONGLONG)pt.x * raw / dpi) : pt.x) - ww->window_x;
    y = (dpi && raw ? (int)((LONGLONG)pt.y * raw / dpi) : pt.y) - ww->window_y;
    if (!ww->dying && ww->canvas && ww->alpha_sent_plus1 && ((ww->alpha_sent_plus1 - 1) & 2) && x >= 0 && y >= 0 && x < (int)ww->canvas_w && y < (int)ww->canvas_h)
        ret = !ww->canvas[y * (int)ww->canvas_w + x];
    InterlockedDecrement( &ww->canvas_users );
    return ret;
}

static void know_layered_blend( wine_wm_window_t *ww )
{
    if (ww->layered_blend == LAYERED_BLEND_UNKNOWN)
    {
        ULONG_PTR v = (ULONG_PTR)NtUserGetProp( ww->hwnd, L"MyOSLayered" );
        if (v) ww->layered_blend = v == 2 ? LAYERED_BLEND_PER_PIXEL : LAYERED_BLEND_OPAQUE;
    }
}

/* Transparent popups.  Firefox draws its menus and panels into caption-less popup windows
 * whose pixels are premultiplied ARGB: opaque content (alpha 255) with rounded corners and
 * a fully transparent margin (0x00000000), which the Windows compositor shows as glass
 * (DwmExtendFrameIntoClientArea).  The MyOS WM copied the canvas opaquely, so every menu
 * sat in a black rectangle (2026-11-10).  A popup whose four corner pixels are 0 while
 * its centre is opaque-with-alpha is reported to the WM, which then blends its canvas.
 * Plain GDI drawing leaves the alpha byte 0 everywhere and never matches. */
static int blend_mode( wine_wm_window_t *ww, BOOL layered )       /* -1: not yet known */
{
    const uint32_t *c;
    int w, h;

    if (layered) know_layered_blend( ww );
    if (ww->see_through)
        return ww->see_through == 2 ? 3 : 2;
    if (layered && ww->layered_blend == LAYERED_BLEND_PER_PIXEL)
        return 3;                                               /* the pointer goes through what is not there, unlike in glass (1) */
    if (ww->shaped)
        return 2;
    if (layered && ww->layered_blend != LAYERED_BLEND_UNKNOWN)
        return 0;
    if (ww->backdrop)
        return 0;                                               /* the tone behind it is in the picture */
    if (ww->composed)
        return 1;
    if (ww->alpha_reset)
    {
        /* the window just stopped being a per-pixel layered one: it is opaque again now.  The rule
         * below waits for an opaque centre pixel before it decides, and plain GDI content never has
         * one - the window stayed blended, with the desktop showing through it. */
        ww->alpha_reset = 0;
        return 0;
    }
    w = (int)ww->canvas_w; h = (int)ww->canvas_h;
    if (w < 16 || h < 16) return -1;
    c = ww->canvas;
    if ((c[(h / 2) * w + w / 2] >> 24) != 0xff)                 /* wait until the centre has been painted (with GDI only: no transparency at all) */
        return ww->starts_clear && c[(h / 2) * w + w / 2] && !(c[(h / 2) * w + w / 2] >> 24) ? 0 : -1;
    {
        /* only a window that asked for glass (DwmExtendFrameIntoClientArea, Wine patch 0110 leaves
         * the property): Windows shows any other window opaque.  Chrome's installer paints a
         * picture with transparent rounded corners, and its GDI status text (alpha 0) let the
         * previous text show through the new one (2026-12-16). */
        return (ww->style & WS_POPUP_) && (ww->style & WS_CAPTION_) != WS_CAPTION_ &&
               NtUserGetProp( ww->hwnd, L"MyOSDwmGlass" ) &&
               !c[0] && !c[w - 1] && !c[(h - 1) * w] && !c[(h - 1) * w + w - 1];
    }
}

static void report_alpha_to_wm( wine_wm_window_t *ww, BOOL layered )
{
    struct { wm_cmd_header_t hdr; int top; } cmd;
    int mode;

    if (!ww || !ww->canvas || wm_cmd_qid < 0) return;
    if ((mode = blend_mode( ww, layered )) < 0)
    {
        if (!ww->ghost && !ww->alpha_sent_plus1) return;
        mode = ww->alpha_sent_plus1 ? (ww->alpha_sent_plus1 - 1) & 3 : 0;
    }
    if (mode > 1) windows_with_holes = 1;
    if (ww->ghost) mode |= 4;
    if (ww->alpha_sent_plus1 == mode + 1) return;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_ALPHA;
    cmd.hdr.window_id = wm_window_id_checked( ww, "alpha" );
    if (!cmd.hdr.window_id) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.top = mode;
    if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0)
        ww->alpha_sent_plus1 = mode + 1;
}

/* the window takes the keyboard */
static void focus_wm_window_now( HWND hwnd )
{
    wine_wm_window_t *ww;
    wm_cmd_header_t cmd;

    if (!hwnd || wm_cmd_qid < 0) return;
    if (!(ww = find_wm_window( hwnd ))) return;

    memset( &cmd, 0, sizeof(cmd) );
    cmd.cmd = WM_CMD_FOCUS_WINDOW;
    cmd.window_id = wm_window_id_checked( ww, "focus" );
    if (!cmd.window_id) return;
    cmd.reply_qid = -1;
    cmd.sender_pid = (uint32_t)wm_client_pid;
    myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

static void focus_wm_window( HWND hwnd )
{
    if (should_focus_wm_window( hwnd, SW_SHOW )) focus_wm_window_now( hwnd );
}

static void send_wm_visibility_window( HWND hwnd, wine_wm_window_t *ww,
                                       BOOL visible, BOOL activate,
                                       const char *source )
{
    wm_cmd_header_t hdr;
    uint32_t window_id;

    if (!is_live_wm_window_ptr( ww, "visibility_entry" ) || wm_cmd_qid < 0) return;

    ww->host_minimized = 0;
    ww->host_restore_pending = 0;

    memset( &hdr, 0, sizeof(hdr) );
    hdr.cmd = visible ? WM_CMD_SHOW_WINDOW : WM_CMD_HIDE_WINDOW;
    window_id = wm_window_id_checked( ww, "visibility" );
    if (!window_id) return;
    hdr.window_id = window_id;
    hdr.reply_qid = -1;
    hdr.sender_pid = (uint32_t)wm_client_pid;
    myos_msgq_try_send( wm_cmd_qid, 1, &hdr, sizeof(hdr) );

    if (hwnd_is_combo_related( hwnd ))
    {
        char cls_name[64];
        WINE_COMBO_LOGF("wm_visibility hwnd=%p class=%s wm_id=%u visible=%d activate=%d source=%s",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        window_id,
                        visible,
                        activate,
                        source ? source : "");
    }

    if (visible)
    {
        if (activate) focus_wm_window( hwnd );
        ww = find_wm_window( hwnd );
        if (!is_live_wm_window_ptr( ww, "visibility_after_focus" )) return;
        refresh_wm_canvas_info( ww );
        invalidate_wm_window( ww );
        send_whole_picture( hwnd );
    }
}

static void restore_wm_host_if_wine_visible( wine_wm_window_t *ww,
                                             const char *source )
{
    LONG style;

    if (!is_live_wm_window_ptr( ww, "restore_visible_entry" ) || wm_cmd_qid < 0)
        return;
    if (!ww->host_minimized && !ww->host_restore_pending)
        return;

    style = NtUserGetWindowLongW( ww->hwnd, GWL_STYLE );
    if (!(style & WS_VISIBLE) || (style & WS_MINIMIZE))
        return;

    send_wm_visibility_window( ww->hwnd, ww, TRUE, FALSE, source );
}

static void send_wm_topmost_window( wine_wm_window_t *ww, BOOL topmost )
{
    wm_cmd_topmost_t cmd;
    int want_topmost;

    if (!is_live_wm_window_ptr( ww, "topmost_entry" ) || wm_cmd_qid < 0) return;

    want_topmost = topmost ? 1 : 0;
    if (ww->topmost == want_topmost) return;

    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_TOPMOST;
    cmd.hdr.window_id = wm_window_id_checked( ww, "topmost" );
    if (!cmd.hdr.window_id) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.topmost = want_topmost;

    if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0 &&
        is_live_wm_window_ptr( ww, "topmost_after_send" ))
        ww->topmost = want_topmost;
}

static BOOL left_button_is_down( void )
{
    mouse_state_t ms;
    if (myos_get_mouse_state( &ms ) != 0) return FALSE;
    return (ms.buttons & BUTTON_LEFT) != 0;
}

static void clear_pending_wm_move( wine_wm_window_t *ww, const char *source )
{
    if (!is_live_wm_window_ptr( ww, source )) return;
    ww->pending_move_valid = 0;
    ww->pending_move_count = 0;
}

static BOOL host_geometry_echo_suppressed( wine_wm_window_t *ww, const char *source )
{
    uint64_t now_us;

    if (!is_live_wm_window_ptr( ww, source )) return TRUE;
    if (ww->host_sync_depth) return TRUE;
    if (!ww->host_sync_until_us) return FALSE;

    now_us = myos_timer_get_monotonic_us();
    if (now_us <= ww->host_sync_until_us) return TRUE;

    ww->host_sync_until_us = 0;
    return FALSE;
}

static void keep_window_geometry_on_host( wine_wm_window_t *ww, const char *source )
{
    if (!is_live_wm_window_ptr( ww, source )) return;

    ww->window_x = ww->host_x;
    ww->window_y = ww->host_y;
    ww->window_w = ww->host_w;
    ww->window_h = ww->host_h;
    clear_pending_wm_move( ww, source );
}

/* The pointer moved and the window's own hit test said what lies there: the window manager shows its choice of places
 * for windows at the Maximize button of a program that draws its title bar itself, as it does at its own buttons. */
void myos_driver_max_hover( HWND hwnd, BOOL on, const POINT *point )
{
    static HWND over;                    /* the window whose button the pointer is on */
    wine_wm_window_t *ww;
    wm_cmd_geometry_t cmd = {0};
    HWND root;

    if (!on && !over) return;
    root = on ? NtUserGetAncestor( hwnd, GA_ROOT ) : over;
    if (on && root == over) return;
    over = on ? root : 0;
    if (!(ww = find_wm_window( root )) || wm_cmd_qid < 0) return;
    cmd.hdr.cmd = WM_CMD_MAX_HOVER;
    if (!(cmd.hdr.window_id = wm_window_id_checked( ww, "max_hover" ))) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.x = point->x;
    cmd.y = point->y;
    cmd.w = on;
    myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

/* A captionless child can draw the caption of its hosted top-level window.
 * Both windows have hit-tested this physical press as HTCAPTION. */
void myos_begin_client_caption_drag( HWND root, const POINT *point )
{
    wine_wm_window_t *ww = find_wm_window( root );
    wm_cmd_geometry_t cmd = {0};

    if (!ww || wm_cmd_qid < 0) return;
    cmd.hdr.cmd = WM_CMD_BEGIN_CAPTION_DRAG;
    cmd.hdr.window_id = wm_window_id_checked( ww, "client_caption" );
    if (!cmd.hdr.window_id) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.x = point->x;
    cmd.y = point->y;
    myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

static BOOL send_wm_move_window( wine_wm_window_t *ww, int x, int y, int w, int h )
{
    wm_cmd_geometry_t cmd;
    int rc;

    if (!is_live_wm_window_ptr( ww, "move_entry" ) || wm_cmd_qid < 0) return FALSE;
    if (ww->host_x == x && ww->host_y == y) return TRUE;

    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_MOVE_WINDOW;
    cmd.hdr.window_id = wm_window_id_checked( ww, "move" );
    if (!cmd.hdr.window_id) return FALSE;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.x = x;
    cmd.y = y;
    cmd.w = w;
    cmd.h = h;
    rc = myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
    if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[224];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_wm_move hwnd=%p wm_id=%u rc=%d target=(%d,%d %dx%d) host_before=(%d,%d %dx%d)",
                 ww->hwnd, wm_window_id_checked( ww, "move_log" ), rc,
                 x, y, w, h, ww->host_x, ww->host_y, ww->host_w, ww->host_h);
        wine_startup_log_event(logbuf);
    }
    if (rc < 0) return FALSE;
    if (!is_live_wm_window_ptr( ww, "move_after_send" )) return FALSE;

    ww->host_x = x;
    ww->host_y = y;
    return TRUE;
}

static BOOL send_wm_resize_window( wine_wm_window_t *ww, int w, int h,
                                   BOOL force_repaint )
{
    wm_cmd_geometry_t cmd;
    HWND hwnd;
    int rc;

    if (!is_live_wm_window_ptr( ww, "resize_entry" ) || wm_cmd_qid < 0) return FALSE;
    if (ww->host_w == w && ww->host_h == h) return TRUE;
    hwnd = ww->hwnd;

    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_RESIZE_WINDOW;
    cmd.hdr.window_id = wm_window_id_checked( ww, "resize" );
    if (!cmd.hdr.window_id) return FALSE;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.w = w;
    cmd.h = h;
    rc = myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
    if (dialog_probe_hwnd( hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[224];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_wm_resize hwnd=%p wm_id=%u rc=%d target=%dx%d host_before=(%d,%d %dx%d) canvas_before=%ux%u force=%d",
                 hwnd, wm_window_id_checked( ww, "resize_log" ), rc,
                 w, h, ww->host_x, ww->host_y, ww->host_w, ww->host_h,
                 ww->canvas_w, ww->canvas_h, force_repaint);
        wine_startup_log_event(logbuf);
    }
    if (rc < 0) return FALSE;
    if (!is_live_wm_window_ptr( ww, "resize_after_send" )) return FALSE;

    drv_geom_log( "resize-sent", ww, w, h );
    ww->host_w = w;
    ww->host_h = h;
    ww->force_full_flush = 1;

    if (hwnd_is_combo_related( hwnd ))
    {
        char cls_name[64];
        WINE_COMBO_LOGF("wm_resize hwnd=%p class=%s wm_id=%u evq=%d canvas=%ux%u client=(%d,%d,%d,%d) host=(%d,%d %dx%d)",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        ww->wm_window_id,
                        ww->wm_event_qid,
                        ww->canvas_w,
                        ww->canvas_h,
                        ww->client_x,
                        ww->client_y,
                        ww->client_w,
                        ww->client_h,
                        ww->host_x,
                        ww->host_y,
                        ww->host_w,
                        ww->host_h);
    }
    refresh_wm_canvas_info( ww );
    wm_window_id_checked( ww, "resize_after_refresh" );
    if (dialog_probe_hwnd( hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[192];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_wm_resize_after hwnd=%p wm_id=%u host=(%d,%d %dx%d) canvas=%ux%u client=%d,%d %dx%d",
                 hwnd, wm_window_id_checked( ww, "resize_after_log" ),
                 ww->host_x, ww->host_y, ww->host_w, ww->host_h,
                 ww->canvas_w, ww->canvas_h,
                 ww->client_x, ww->client_y, ww->client_w, ww->client_h);
        wine_startup_log_event(logbuf);
    }
    invalidate_wm_window( ww );
    if (force_repaint && is_live_wm_window_ptr( ww, "resize_force_redraw" ))
        send_whole_picture( hwnd );
    return TRUE;
}

static BOOL send_wm_geometry_window( wine_wm_window_t *ww, int x, int y, int w, int h,
                                    BOOL force_repaint )
{
    BOOL need_move, need_resize;
    BOOL sent = FALSE;
    BOOL ok = TRUE;

    if (!is_live_wm_window_ptr( ww, "geometry_entry" ) || wm_cmd_qid < 0) return FALSE;
    restore_wm_host_if_wine_visible( ww, "geometry_restore" );
    if (!is_live_wm_window_ptr( ww, "geometry_after_restore" )) return FALSE;

    need_move = (ww->host_x != x || ww->host_y != y);
    need_resize = (ww->host_w != w || ww->host_h != h);
    if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[224];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_wm_geometry hwnd=%p wm_id=%u target=(%d,%d %dx%d) host=(%d,%d %dx%d) need_move=%d need_resize=%d force=%d",
                 ww->hwnd, wm_window_id_checked( ww, "geometry_log" ),
                 x, y, w, h, ww->host_x, ww->host_y, ww->host_w, ww->host_h,
                 need_move, need_resize, force_repaint);
        wine_startup_log_event(logbuf);
    }
    if (!need_move && !need_resize) return TRUE;

    if (need_move) {
        if (send_wm_move_window( ww, x, y, w, h ))
            sent = TRUE;
        else
            ok = FALSE;
    }
    if (need_resize) {
        if (!is_live_wm_window_ptr( ww, "geometry_before_resize" ))
        {
            ok = FALSE;
            goto done;
        }
        if (send_wm_resize_window( ww, w, h, force_repaint ))
            sent = TRUE;
        else
            ok = FALSE;
    }
done:
    if (sent && is_live_wm_window_ptr( ww, "geometry_after_send" ))
        ww->last_move_send_us = myos_timer_get_monotonic_us();
    return ok;
}

static void flush_pending_wm_move( wine_wm_window_t *ww, BOOL force )
{
    uint64_t now_us;
    BOOL repaint;
    BOOL button_down;

    if (!is_live_wm_window_ptr( ww, "flush_move" ) || !ww->pending_move_valid) return;

    now_us = myos_timer_get_monotonic_us();
    button_down = left_button_is_down();
    if (!force && button_down && ww->last_move_send_us &&
        now_us - ww->last_move_send_us < MYOS_WM_GEOM_FRAME_INTERVAL_US)
        return;

    repaint = force || !left_button_is_down();
    if (send_wm_geometry_window( ww, ww->pending_move_x, ww->pending_move_y,
                                 ww->pending_move_w, ww->pending_move_h, repaint ))
    {
        ww->pending_move_valid = 0;
        ww->pending_move_count = 0;
    }
}

static void flush_all_pending_wm_moves( BOOL force )
{
    int i;
    int count = wm_window_snapshot_count();

    for (i = 0; i < count; i++)
        flush_pending_wm_move( wm_window_at( i ), force );
}

static void queue_or_send_wm_geometry( wine_wm_window_t *ww, int x, int y, int w, int h,
                                       BOOL force )
{
    uint64_t now_us;
    BOOL button_down;

    if (!is_live_wm_window_ptr( ww, "queue_geometry_entry" ) || wm_cmd_qid < 0) return;
    if (host_geometry_echo_suppressed( ww, "queue_geometry_echo" ))
    {
        if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
        {
            char logbuf[224];
            dialog_probe_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_queue_geometry_echo hwnd=%p wm_id=%u target=(%d,%d %dx%d) host=(%d,%d %dx%d) depth=%u grace=%llu",
                     ww->hwnd, wm_window_id_checked( ww, "queue_echo_log" ),
                     x, y, w, h, ww->host_x, ww->host_y, ww->host_w, ww->host_h,
                     ww->host_sync_depth,
                     (unsigned long long)ww->host_sync_until_us);
            wine_startup_log_event(logbuf);
        }
        keep_window_geometry_on_host( ww, "queue_geometry_echo" );
        return;
    }
    if (!force && ww->host_x == x && ww->host_y == y &&
        ww->host_w == w && ww->host_h == h) {
        if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
        {
            char logbuf[192];
            dialog_probe_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_queue_geometry_same hwnd=%p wm_id=%u target=(%d,%d %dx%d) force=%d",
                     ww->hwnd, wm_window_id_checked( ww, "queue_same_log" ),
                     x, y, w, h, force);
            wine_startup_log_event(logbuf);
        }
        clear_pending_wm_move( ww, "queue_geometry_same" );
        return;
    }

    now_us = myos_timer_get_monotonic_us();
    button_down = left_button_is_down();
    if (force || !button_down || !ww->last_move_send_us ||
        now_us - ww->last_move_send_us >= MYOS_WM_GEOM_FRAME_INTERVAL_US)
    {
        if (send_wm_geometry_window( ww, x, y, w, h, force || !button_down ))
        {
            if (!is_live_wm_window_ptr( ww, "queue_geometry_after_send" )) return;
            if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
            {
                char logbuf[192];
                dialog_probe_log_left--;
                snprintf(logbuf, sizeof(logbuf),
                         "dialog_queue_geometry_sent hwnd=%p wm_id=%u target=(%d,%d %dx%d) force=%d button=%d",
                         ww->hwnd, wm_window_id_checked( ww, "queue_sent_log" ),
                         x, y, w, h, force, button_down);
                wine_startup_log_event(logbuf);
            }
            ww->pending_move_valid = 0;
            ww->pending_move_count = 0;
            return;
        }
        if (!is_live_wm_window_ptr( ww, "queue_geometry_pending" )) return;
        ww->pending_move_x = x;
        ww->pending_move_y = y;
        ww->pending_move_w = w;
        ww->pending_move_h = h;
        ww->pending_move_valid = 1;
        ww->pending_move_count++;
        if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
        {
            char logbuf[192];
            dialog_probe_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_queue_geometry_pending hwnd=%p wm_id=%u target=(%d,%d %dx%d) force=%d button=%d count=%u",
                     ww->hwnd, wm_window_id_checked( ww, "queue_pending_log" ),
                     x, y, w, h, force, button_down, ww->pending_move_count);
            wine_startup_log_event(logbuf);
        }
        return;
    }

    if (!is_live_wm_window_ptr( ww, "queue_geometry_throttle" )) return;
    ww->pending_move_x = x;
    ww->pending_move_y = y;
    ww->pending_move_w = w;
    ww->pending_move_h = h;
    ww->pending_move_valid = 1;
    ww->pending_move_count++;
    if (dialog_probe_hwnd( ww->hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[192];
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_queue_geometry_throttle hwnd=%p wm_id=%u target=(%d,%d %dx%d) force=%d button=%d count=%u",
                 ww->hwnd, wm_window_id_checked( ww, "queue_throttle_log" ),
                 x, y, w, h, force, button_down, ww->pending_move_count);
        wine_startup_log_event(logbuf);
    }
}

/* The picture the window manager has of a window is new, or something of it was lost: it gets all of ours again.  (Until 2026-12-25 the program had to draw
 * the whole window for that, with every control in it: after each click, and several times while the window was opening.  What there is to paint is
 * another matter: WIN32SRV knows it, win32srv.c window_expose.) */
static void send_whole_picture( HWND hwnd )
{
    extern struct window_surface *myos_window_surface( HWND hwnd );        /* dce.c; with a reference */
    wine_wm_window_t *ww = find_wm_window( hwnd );
    struct window_surface *surface = myos_window_surface( hwnd );

    if (ww) ww->force_full_flush = 1;
    if (!surface) return;
    window_surface_lock( surface );
    SetRect( &surface->bounds, 0, 0, surface->rect.right - surface->rect.left, surface->rect.bottom - surface->rect.top );
    window_surface_unlock( surface );
    window_surface_flush( surface );
    window_surface_release( surface );
}

static void repaint_wm_window_from_host_event( wine_wm_window_t *ww )
{
    if (!is_live_wm_window_ptr( ww, "host_repaint" )) return;

    refresh_wm_canvas_info( ww );
    invalidate_wm_window( ww );
    send_whole_picture( ww->hwnd );
}

static wine_wm_window_t *alloc_wm_window( HWND hwnd )
{
    wine_wm_window_t *ww;
    int count;
    uint32_t owner_tid = hwnd_owner_tid( hwnd );

    ww = calloc( 1, sizeof(*ww) );
    if (!ww) return NULL;
    ww->hwnd = hwnd;
    ww->magic = WINE_WM_WINDOW_MAGIC;
    ww->wm_event_qid = -1;
    ww->owner_tid = owner_tid;

    wm_windows_lock();
    count = sane_wm_window_count();
    wm_window_count = count;
    if (!ensure_wm_window_capacity( (unsigned int)wm_window_count + 1 )) {
        wm_windows_unlock();
        free( ww );
        return NULL;
    }

    wm_windows[wm_window_count++] = ww;
    wm_windows_unlock();
    return ww;
}

static void free_wm_window( HWND hwnd )
{
    int i;
    int count;
    int evq_handle = 0;

    wm_windows_lock();
    count = sane_wm_window_count();
    wm_window_count = count;

    for (i = 0; i < count; i++) {
        if (wm_windows[i] && wm_windows[i]->hwnd == hwnd) {
            wine_wm_window_t *ww = wm_windows[i];

            drv_canvas_log( "destroy", ww, ww->canvas, ww->canvas_w, ww->canvas_h, 0, 0, 0, 0 );
            ww->magic = 0;
            ww->hwnd = NULL;
            ww->wm_window_id = 0;
            ww->wm_window_id_shadow = 0;
            ww->wm_event_qid = -1;
            evq_handle = ww->evq_wait_handle;
            ww->evq_wait_handle = 0;
            ww->canvas = NULL;
            ww->canvas_w = ww->canvas_h = 0;
            free( ww->saved_canvas );
            ww->saved_canvas = NULL;
            ww->layered_active = 0;
            /* Shift remaining entries down */
            if (i < wm_window_count - 1)
                memmove( &wm_windows[i], &wm_windows[i+1],
                         (wm_window_count - i - 1) * sizeof(wm_windows[0]) );
            wm_window_count--;
            wm_windows[wm_window_count] = NULL;
            wm_windows_unlock();
            if (evq_handle > 0) myos_handle_close( evq_handle );
            return;
        }
    }
    wm_windows_unlock();
}

/* ========================================================================
 * Should this HWND get a WM window?
 * ======================================================================== */

static BOOL should_create_wm_window( HWND hwnd, const RECT *rect )
{
    LONG style;
    LONG ex_style;
    int w, h;
    BOOL combo_related;
    BOOL popup_host;
    char cls_name[64];

    /* Never for desktop */
    if (hwnd == desktop_hwnd) return FALSE;

    /* Never for child windows */
    style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    combo_related = hwnd_is_combo_related( hwnd );
    popup_host = hwnd_needs_popup_host( hwnd );
    if ((style & WS_CHILD_) && !popup_host) {
        if (combo_related)
            WINE_COMBO_LOGF("should_create no_child hwnd=%p class=%s style=0x%08lx ex=0x%08lx rect=(%d,%d)-(%d,%d)",
                            hwnd,
                            hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                            style,
                            ex_style,
                            rect ? rect->left : 0, rect ? rect->top : 0,
                            rect ? rect->right : 0, rect ? rect->bottom : 0);
        MYOS_HOTPATH_DBG("[DRV] should_create_wm_window hwnd=%p: no (child style=%08x)\n", hwnd, style);
        return FALSE;
    }

    /* Neither popup nor caption: a program took the frame of its window away and draws one of its own (GTK 3 and 4:
     * Inkscape and GIMP had no window at all).  Windows shows it like any other window of the desktop; windows below
     * another parent (message-only windows) stay local. */
    if (!(style & (WS_POPUP_ | WS_CAPTION_ | WS_THICKFRAME_)) && !popup_host &&
        NtUserGetAncestor( hwnd, GA_PARENT ) != NtUserGetDesktopWindow()) {
        if (combo_related)
            WINE_COMBO_LOGF("should_create no_plain hwnd=%p class=%s style=0x%08lx ex=0x%08lx rect=(%d,%d)-(%d,%d)",
                            hwnd,
                            hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                            style,
                            ex_style,
                            rect ? rect->left : 0, rect ? rect->top : 0,
                            rect ? rect->right : 0, rect ? rect->bottom : 0);
        MYOS_HOTPATH_DBG("[DRV] should_create_wm_window hwnd=%p: no (plain top-level style=%08x)\n", hwnd, style);
        return FALSE;
    }

    /* A popup without any frame: Windows shows it like every other window of the desktop.  Until 2026-12-25 one that
     * belonged to another window was left out unless it was a menu, a tool tip or a known kind of dialog (a rule of
     * May, made for a rendering window inside the PDF Editor): Audacity's first dialog was not there, its main window
     * stood empty and disabled behind it. */
    if ((style & WS_POPUP_) &&
        !(style & (WS_CAPTION_ | WS_THICKFRAME_)) &&
        !(ex_style & WS_EX_APPWINDOW_) &&
        !popup_host)
    {
        HWND parent = NtUserGetAncestor( hwnd, GA_PARENT );
        HWND owner = NtUserGetWindowRelative( hwnd, GW_OWNER );
        HWND root = NtUserGetAncestor( hwnd, GA_ROOT );
        HWND owner_root = owner ? NtUserGetAncestor( owner, GA_ROOT ) : NULL;

        /* Menus may belong to a frame (Firefox) or to a control inside it
         * (Office). For a child owner use the same mapped frame that will
         * own the native popup. Plain embedded rendering windows stay local. */
        if (root == hwnd && owner_root && (owner_root == owner || find_wm_window( owner_root )))
        {
            static int logged;
            if (logged++ < 8)
            {
                char msg[256];
                snprintf( msg, sizeof(msg), "[DRV] owned popup hosted: hwnd=%p class=%s style=%08lx ex=%08lx owner=%p rect=(%d,%d)-(%d,%d)\n",
                          hwnd, hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ), style, ex_style, owner,
                          rect ? rect->left : 0, rect ? rect->top : 0, rect ? rect->right : 0, rect ? rect->bottom : 0 );
                myos_print( msg );
            }
        }
        else if (root == hwnd && !owner)
        {
            DbgPrint("[DRV] should_create_wm_window hwnd=%p: yes (root popup class=%s style=%08lx ex=%08lx parent=%p rect=(%d,%d)-(%d,%d))\n",
                     hwnd,
                     hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                     style,
                     ex_style,
                     parent,
                     rect ? rect->left : 0,
                     rect ? rect->top : 0,
                     rect ? rect->right : 0,
                     rect ? rect->bottom : 0);
        }
        else
        {
        DbgPrint("[DRV] should_create_wm_window hwnd=%p: no (plain popup class=%s style=%08lx ex=%08lx parent=%p owner=%p root=%p rect=(%d,%d)-(%d,%d))\n",
                 hwnd,
                 hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                 style,
                 ex_style,
                 parent,
                 owner,
                 root,
                 rect ? rect->left : 0,
                 rect ? rect->top : 0,
                 rect ? rect->right : 0,
                 rect ? rect->bottom : 0);
        return FALSE;
        }
    }

    /* Never for tiny windows (Wine internal message windows etc.) */
    if (rect) {
        w = rect->right - rect->left;
        h = rect->bottom - rect->top;
        if (w < 10 || h < 10) {
            if (combo_related)
                WINE_COMBO_LOGF("should_create no_tiny hwnd=%p class=%s style=0x%08lx ex=0x%08lx size=%dx%d rect=(%d,%d)-(%d,%d)",
                                hwnd,
                                hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                                style,
                                ex_style,
                                w,
                                h,
                                rect->left, rect->top,
                                rect->right, rect->bottom);
            MYOS_HOTPATH_DBG("[DRV] should_create_wm_window hwnd=%p: no (tiny %dx%d style=%08x)\n",
                             hwnd, w, h, style);
            return FALSE;
        }
    }

    if (combo_related)
        WINE_COMBO_LOGF("should_create yes hwnd=%p class=%s style=0x%08lx ex=0x%08lx rect=(%d,%d)-(%d,%d)",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        style,
                        ex_style,
                        rect ? rect->left : 0, rect ? rect->top : 0,
                        rect ? rect->right : 0, rect ? rect->bottom : 0);

    MYOS_HOTPATH_DBG("[DRV] should_create_wm_window hwnd=%p: yes rect=(%d,%d)-(%d,%d) style=%08x\n",
                     hwnd, rect ? rect->left : 0, rect ? rect->top : 0,
                     rect ? rect->right : 0, rect ? rect->bottom : 0, style);
    return TRUE;
}

static BOOL should_expose_wm_window( HWND hwnd, UINT swp_flags )
{
    LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );

    if ((style & WS_VISIBLE_) || (swp_flags & SWP_SHOWWINDOW)) return TRUE;

    if (hwnd_is_combo_related( hwnd ))
    {
        char cls_name[64];
        LONG ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
        WINE_COMBO_LOGF("should_expose no hwnd=%p class=%s style=0x%08lx ex=0x%08lx swp=0x%x",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        style,
                        ex_style,
                        swp_flags);
    }

    MYOS_HOTPATH_DBG("[DRV] should_create_wm_window hwnd=%p: no (not visible style=%08x swp=0x%x)\n",
                     hwnd, style, swp_flags);
    return FALSE;
}

static wine_wm_window_t *myos_gl_ensure_wm_window( HWND hwnd )
{
    wine_wm_window_t *ww;
    RECT present_rect, host_rect;
    UINT dpi = NtUserGetDpiForWindow( hwnd );

    if (!(ww = find_wm_window( hwnd )) && wm_is_available())
    {
        if (!NtUserGetPresentRect( hwnd, &present_rect, dpi ) &&
            !get_window_rect( hwnd, &present_rect, dpi )) return NULL;

        if (!should_expose_wm_window( hwnd, 0 )) return NULL;
        if (!should_create_wm_window( hwnd, &present_rect )) return NULL;
        get_host_rect_for_hwnd( hwnd, &present_rect, &host_rect );
        ww = create_wm_window_for_hwnd( hwnd, &host_rect );
    }
    return ww;
}

/* Fast single-copy present for WDDM D3DKMTPresent (dxghost.c): copies linear BGRA32 staging pixels
 * directly into the top-level MyOS WM canvas instead of double-copying through Wine's GDI DIB surface.
 * Returns FALSE for child/layered/unmapped windows so the caller falls back to NtGdiStretchDIBitsInternal. */
/* Where a presented picture goes in the window's canvas.  In two halves (2026-12-23): the program's thread asks for the
 * place while it knows its window, another thread may carry the picture there once the GPU has finished it.
 * w x h: the picture as the program drew it; *pw x *ph: its size on the screen - larger for a program that knows nothing
 * of DPI and draws at 96 (its window is stretched, so is the picture; the GPU does it with the copy). */
BOOL myos_dxg_present_place( HWND hwnd, int w, int h, int *pw, int *ph, struct myos_present_place *pl )
{
    wine_wm_window_t *ww;
    RECT rect;
    UINT dpi, raw;
    int dst_x, dst_y, src_x = 0, src_y = 0, cw, ch, canvas_stride;

    if (!hwnd || w <= 0 || h <= 0 || wm_cmd_qid < 0) return FALSE;
    ww = find_wm_window( hwnd );
    if (!ww || ww->dying || ww->layered_active || ww->saved_canvas) return FALSE;
    if (!ww->canvas || !ww->canvas_w || !ww->canvas_h) refresh_wm_canvas_info( ww );
    if (!ww->canvas || !ww->canvas_w || !ww->canvas_h) return FALSE;

    dpi = NtUserGetDpiForWindow( hwnd );
    raw = myos_raw_system_dpi();
    if (dpi != raw)
    {
        RECT own, scr;
        if (!dpi || !NtUserGetClientRect( hwnd, &own, dpi ) || !NtUserGetClientRect( hwnd, &scr, raw )) return FALSE;
        /* a picture that fills the window fills it on the screen too, whatever the rounding says */
        *pw = w == own.right - own.left ? scr.right - scr.left : (int)(((LONGLONG)w * raw + dpi / 2) / dpi);
        *ph = h == own.bottom - own.top ? scr.bottom - scr.top : (int)(((LONGLONG)h * raw + dpi / 2) / dpi);
        w = *pw; h = *ph;
        if (w <= 0 || h <= 0) return FALSE;
    }
    else { *pw = w; *ph = h; }

    if (NtUserGetPresentRect( hwnd, &rect, raw ))
    {
        dst_x = rect.left - ww->window_x;
        dst_y = rect.top - ww->window_y;
        cw = w;
        ch = h;
        if (cw > rect.right - rect.left) cw = rect.right - rect.left;
        if (ch > rect.bottom - rect.top) ch = rect.bottom - rect.top;
    }
    else
    {
        RECT crect, wrect;
        POINT org = { 0, 0 };
        if (!NtUserGetClientRect( hwnd, &crect, raw ) || !get_window_rect( hwnd, &wrect, dpi ))
            return FALSE;
        cw = w;
        ch = h;
        if (cw > crect.right - crect.left) cw = crect.right - crect.left;
        if (ch > crect.bottom - crect.top) ch = crect.bottom - crect.top;
        if (cw <= 0 || ch <= 0) return FALSE;
        /* the client area's place in the window at the window's own DPI, then on the screen's scale */
        NtUserMapWindowPoints( hwnd, 0, &org, 1, dpi );
        dst_x = ((org.x - wrect.left) * (int)raw + (int)dpi / 2) / (int)dpi;
        dst_y = ((org.y - wrect.top) * (int)raw + (int)dpi / 2) / (int)dpi;
    }
    if (dst_x < 0) { src_x -= dst_x; cw += dst_x; dst_x = 0; }
    if (dst_y < 0) { src_y -= dst_y; ch += dst_y; dst_y = 0; }
    canvas_stride = (int)ww->canvas_w;
    if (dst_x + cw > canvas_stride) cw = canvas_stride - dst_x;
    if (dst_y + ch > (int)ww->canvas_h) ch = (int)ww->canvas_h - dst_y;
    if (cw <= 0 || ch <= 0) return FALSE;

    pl->hwnd = hwnd; pl->canvas = ww->canvas; pl->stride = canvas_stride; pl->height = (int)ww->canvas_h;
    pl->dst_x = dst_x; pl->dst_y = dst_y; pl->src_x = src_x; pl->src_y = src_y; pl->w = cw; pl->h = ch;
    { RECT part = { dst_x, dst_y, dst_x + cw, dst_y + ch }; window_surface_set_pictures( ww->hwnd, &part ); }
    return TRUE;
}

/* The picture into the window (any thread).  FALSE: the window is gone or has another size by now - the next picture
 * finds its new place. */
BOOL myos_dxg_present_copy( const struct myos_present_place *pl, const void *bits, UINT pitch_bytes )
{
    wine_wm_window_t *ww = find_wm_window( pl->hwnd );
    const BYTE *src;
    uint32_t *dst;
    int y;

    if (!ww || !bits) return FALSE;
    InterlockedIncrement( &ww->canvas_users );
    if (ww->dying || ww->canvas != pl->canvas || (int)ww->canvas_w != pl->stride || (int)ww->canvas_h != pl->height ||
        ww->layered_active || ww->saved_canvas)
    {
        InterlockedDecrement( &ww->canvas_users );
        return FALSE;
    }

    src = (const BYTE *)bits + (size_t)pl->src_y * (size_t)pitch_bytes + (size_t)pl->src_x * 4u;
    dst = pl->canvas + (size_t)pl->dst_y * (size_t)pl->stride + (size_t)pl->dst_x;
    if (pl->dst_x == 0 && pl->src_x == 0 && pl->w == pl->stride && pitch_bytes == (UINT)pl->stride * 4u)
    {
        memcpy( dst, src, (size_t)pl->h * (size_t)pitch_bytes );
    }
    else
    {
        for (y = 0; y < pl->h; y++)
        {
            memcpy( dst, src, (size_t)pl->w * 4u );
            src += pitch_bytes;
            dst += pl->stride;
        }
    }
    InterlockedDecrement( &ww->canvas_users );
    {
        RECT part = { pl->dst_x, pl->dst_y, pl->dst_x + pl->w, pl->dst_y + pl->h };
        note_picture( ww, &part );
        finish_own_caption( ww, &part );                        /* its outer pixels go on into the frame, as those of GDI's pictures do */
        invalidate_wm_window_rect( ww, part.left, part.top, part.right - part.left, part.bottom - part.top );
    }
    return TRUE;
}

static BOOL myos_gl_present_client_pixels( HWND hwnd, const uint32_t *src,
                                           unsigned int src_width, unsigned int src_height )
{
    wine_wm_window_t *ww;
    RECT rect;
    int src_x = 0, src_y = 0;
    int copy_width, copy_height;
    int y;

    if (!hwnd || !src || !src_width || !src_height) return FALSE;

    if ((ww = myos_gl_ensure_wm_window( hwnd )))
    {
        if (!ww->canvas || !ww->canvas_w || !ww->canvas_h) refresh_wm_canvas_info( ww );
        if (ww->canvas && ww->canvas_w > 0 && ww->canvas_h > 0)
        {
            UINT dpi = NtUserGetDpiForWindow( hwnd );
            int dst_x = ww->client_x;
            int dst_y = ww->client_y;
            int canvas_stride = (int)ww->canvas_w;
            uint32_t *dst = ww->canvas;

            copy_width = (int)src_width;
            copy_height = (int)src_height;
            if (NtUserGetPresentRect( hwnd, &rect, dpi ))
            {
                dst_x = rect.left - ww->window_x;
                dst_y = rect.top - ww->window_y;
                if (copy_width > rect.right - rect.left) copy_width = rect.right - rect.left;
                if (copy_height > rect.bottom - rect.top) copy_height = rect.bottom - rect.top;
            }
            else
            {
                if (ww->client_w > 0 && copy_width > ww->client_w) copy_width = ww->client_w;
                if (ww->client_h > 0 && copy_height > ww->client_h) copy_height = ww->client_h;
            }

            if (dst_x < 0) { src_x -= dst_x; copy_width += dst_x; dst_x = 0; }
            if (dst_y < 0) { src_y -= dst_y; copy_height += dst_y; dst_y = 0; }
            if (dst_x + copy_width > (int)ww->canvas_w) copy_width = (int)ww->canvas_w - dst_x;
            if (dst_y + copy_height > (int)ww->canvas_h) copy_height = (int)ww->canvas_h - dst_y;

            if (copy_width > 0 && copy_height > 0)
            {
                const uint32_t *row = src + (size_t)src_y * src_width + (size_t)src_x;
                uint32_t *out = dst + (size_t)dst_y * canvas_stride + (size_t)dst_x;
                for (y = 0; y < copy_height; ++y)
                {
                    memcpy( out, row, (size_t)copy_width * sizeof(*row) );
                    row += src_width;
                    out += canvas_stride;
                }
                {
                    RECT part = { dst_x, dst_y, dst_x + copy_width, dst_y + copy_height };
                    window_surface_set_pictures( ww->hwnd, &part );
                    note_picture( ww, &part );
                    finish_own_caption( ww, &part );
                    invalidate_wm_window_rect( ww, part.left, part.top, part.right - part.left, part.bottom - part.top );
                }
                return TRUE;
            }
        }
    }

    return wm_is_available();
}

static void myos_gl_client_surface_destroy( struct client_surface *client )
{
    (void)client;
}

static void myos_gl_client_surface_detach( struct client_surface *client )
{
    (void)client;
}

static void myos_gl_client_surface_update( struct client_surface *client )
{
    myos_gl_client_surface_t *surface = CONTAINING_RECORD( client, myos_gl_client_surface_t, base );
    wine_wm_window_t *ww;

    if (!surface->drawable || !client->hwnd) return;
    myos_gl_drawable_sync_window_size( surface->drawable );
    if ((ww = myos_gl_ensure_wm_window( client->hwnd ))) refresh_wm_canvas_info( ww );
}

static void myos_gl_client_surface_present( struct client_surface *client, HDC hdc )
{
    myos_gl_client_surface_t *surface = CONTAINING_RECORD( client, myos_gl_client_surface_t, base );

    (void)hdc;
    if (!surface->drawable || !surface->drawable->pixels || !client->hwnd) return;
    myos_gl_drawable_sync_window_size( surface->drawable );
    myos_gl_present_client_pixels( client->hwnd, surface->drawable->pixels,
                                   surface->drawable->width, surface->drawable->height );
}

static const struct client_surface_funcs myos_gl_client_surface_funcs =
{
    .destroy = myos_gl_client_surface_destroy,
    .detach = myos_gl_client_surface_detach,
    .update = myos_gl_client_surface_update,
    .present = myos_gl_client_surface_present,
};

static struct client_surface *myos_gl_client_surface_create( HWND hwnd )
{
    return client_surface_create( sizeof(myos_gl_client_surface_t), &myos_gl_client_surface_funcs, hwnd );
}

/* ========================================================================
 * Display device enumeration
 * ======================================================================== */

/* The adapter this machine reports: the Intel GPU when its driver (drivers/intelgpu.c) runs, the
 * virgl device when 3D runs through virtio-gpu, else the Bochs display of the framebuffer.  The
 * programs' GPU blocklists (Firefox's gfxInfo, Chrome's) refused the Bochs ID as an unknown vendor;
 * for vendor 0x8086 Wine writes "Intel Corporation" and a current Intel driver version (35.0.101.x).
 * win32u's display cache (sysparams.c lock_display_devices) compares the registry with this once per
 * process and asks the driver again when they differ. */
/* the desktop's interface scale in percent, as it is now (it follows the settings and the size of a virtual machine's window); 0 = there is no desktop */
static int desktop_scale(void)
{
    const char *v = myos_getenv( "MYOS_UI_SCALE" );
    int n = myos_display_ctl( 18, 0 );

    if (n >= 50 && n <= 500) return n;
    for (n = 0; v && *v >= '0' && *v <= '9' && n < 10000; v++) n = n * 10 + (*v - '0');
    return n >= 50 && n <= 500 ? n : 0;
}

/* The system DPI of Windows programs: the desktop's interface scale at the moment they start; as on Windows
 * it stays the same as long as they run (programs started without a desktop have none: 96).  MYOS_WINE_DPI=off
 * keeps 96, MYOS_WINE_DPI=<number> forces a value (72..480). */
int myos_ui_dpi(void)
{
    static int first = -1;
    const char *v = myos_getenv( "MYOS_WINE_DPI" );
    int n = 0;

    if (v && (v[0] == 'o' || v[0] == 'O')) return 0;
    if (v && v[0] >= '0' && v[0] <= '9')
    {
        while (*v >= '0' && *v <= '9' && n < 10000) n = n * 10 + (*v++ - '0');
        return (n >= 72 && n <= 480) ? n : 0;
    }
    if (first < 0) first = desktop_scale();
    n = first;
    if (n < 100 || n > 400) n = 0;
    if (myos_getenv( "MYOS_DPI_TRACE" ))
    {
        char line[96];
        snprintf( line, sizeof(line), "[WINE-DPI] interface scale %d %%, system DPI %d\n", n, n ? (96 * n + 50) / 100 : 96 );
        myos_print( line );
    }
    return n ? (96 * n + 50) / 100 : 0;
}

void myos_display_adapter_pci( struct pci_id *out, const char **name )
{
    static const struct pci_id bochs_pci = { 0x1234, 0x1111, 0, 0 };
    static const struct pci_id virgl_pci = { 0x1af4, 0x1050, 0, 0 };
    myos_gpu3d_info_t gpu3d;
    gpu_info_t info;

    extern int myos_dxg_adapter_pci( unsigned int *vendor, unsigned int *device, unsigned int *subsys, unsigned int *revision );
    unsigned int dxg_v = 0, dxg_d = 0, dxg_ss = 0, dxg_rev = 0;

    *out = bochs_pci;
    *name = "MyOS Display";
    memset( &gpu3d, 0, sizeof(gpu3d) );
    if (myos_gpu3d_query( &gpu3d ) == 0 &&
        (gpu3d.flags & MYOS_GPU3D_INFO_DEVICE_PRESENT) &&
        (gpu3d.flags & MYOS_GPU3D_INFO_VIRGL_ENABLED) &&
        !(gpu3d.flags & MYOS_GPU3D_INFO_DEVICE_FAILED))
    {
        *out = virgl_pci;
        *name = "Wine Adapter";
    }
    memset( &info, 0, sizeof(info) );
    if (myos_gpu_ctl( GPU_OP_INFO, (uint64_t)(uintptr_t)&info ) == 0 && info.device_id)
    {
        out->vendor = 0x8086;
        out->device = (UINT16)info.device_id;
        out->subsystem = (UINT16)(info.subsys & 0xffff);
        out->revision = (UINT16)info.revision;
        *name = "Intel(R) UHD Graphics";
    }
    if (myos_dxg_adapter_pci( &dxg_v, &dxg_d, &dxg_ss, &dxg_rev ))
    {
        out->vendor = (UINT16)dxg_v;
        out->device = (UINT16)dxg_d;
        out->subsystem = (UINT16)(dxg_ss & 0xffff);
        out->revision = (UINT16)dxg_rev;
        if (dxg_v == 0x10de) *name = "NVIDIA Display Adapter";
        else if (dxg_v == 0x1002) *name = "AMD Radeon Graphics";
        else if (dxg_v == 0x8086) *name = "Intel(R) UHD Graphics";
        else *name = "WDDM Display Adapter";
    }
    else if (!info.device_id && out->vendor == bochs_pci.vendor)
    {   /* A sandboxed program (Adobe Acrobat's, a browser's) may ask neither the display driver's host nor the GPU driver.  The kernel's list of
         * devices says which card a Windows driver runs, to everybody: without it such a program took the card in the registry for another machine's,
         * wrote the screens anew - or was refused that and had no screen at all, its windows were 119 x 34 pixels (2026-12-24, probe sbxwin.c rj). */
        extern __declspec(dllimport) int myos_device_enum( unsigned int index, void *info );       /* myos_device_info_t (myos.h) */
        struct { unsigned int bus, vendor, device, subsys, class_code, location, irq, flags; char driver[24]; } d;
        unsigned int i;
        for (i = 0; i < 512 && myos_device_enum( i, &d ) == 0; i++)
        {
            if (d.bus != 1 /* PCI */ || (d.class_code >> 16) != 0x03 || !strstr( d.driver, "WDDM" )) continue;
            out->vendor = (UINT16)d.vendor;
            out->device = (UINT16)d.device;
            out->subsystem = (UINT16)d.subsys;
            out->revision = (UINT16)((d.flags >> 16) & 0xff);
            *name = d.vendor == 0x10de ? "NVIDIA Display Adapter" : d.vendor == 0x1002 ? "AMD Radeon Graphics" :
                    d.vendor == 0x8086 ? "Intel(R) UHD Graphics" : "WDDM Display Adapter";
            break;
        }
    }
}

/* the screen and what the desktop's taskbar leaves of it (also dlls/win32u/sysparams.c) */
void myos_screen_geometry( RECT *screen, RECT *work )
{
    const char *tb = myos_getenv( "MYOS_TASKBAR_H" );
    int h = 0, pct = myos_display_ctl( 18, 0 );

    myos_get_fb_info( &fb_info );
    if (fb_info.width == 0) fb_info.width = 1024;
    if (fb_info.height == 0) fb_info.height = 768;
    screen->left = screen->top = 0;
    screen->right = fb_info.width;
    screen->bottom = fb_info.height;
    *work = *screen;
    if (pct >= 50 && pct <= 500) h = (48 * pct + 50) / 100;        /* gui.dll's gui_taskbar_height() */
    else while (tb && *tb >= '0' && *tb <= '9') h = h * 10 + (*tb++ - '0');
    if (h > 0 && h < (int)fb_info.height / 2) work->bottom -= h;
}

static UINT myos_update_display_devices( const struct gdi_device_manager *manager, void *param )
{
    static struct gdi_monitor monitor;
    static DEVMODEW mode;
    struct pci_id adapter;
    const struct pci_id *pci = &adapter;
    const char *gpu_name;

    DbgPrint("[DRV] update_display_devices enter\n");

    memset( &monitor, 0, sizeof(monitor) );
    myos_screen_geometry( &monitor.rc_monitor, &monitor.rc_work );
    if (fb_info.bpp == 0) fb_info.bpp = 32;
    DbgPrint("[DRV] fb: %ux%u %ubpp\n", fb_info.width, fb_info.height, fb_info.bpp);

    myos_display_adapter_pci( &adapter, &gpu_name );

    manager->add_gpu( gpu_name, pci, NULL, param );
    manager->add_source( "MyOS Display", 0x00000001 | 0x00000004, 96, param );

    manager->add_monitor( &monitor, param );

    memset( &mode, 0, sizeof(mode) );
    mode.dmSize = sizeof(mode);
    mode.dmPelsWidth = fb_info.width;
    mode.dmPelsHeight = fb_info.height;
    mode.dmBitsPerPel = fb_info.bpp;
    mode.dmDisplayFrequency = 60;
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    manager->add_modes( &mode, 1, &mode, param );

    return 0;
}

/* Wine internal: get window rect in screen coordinates */
extern BOOL get_window_rect( HWND hwnd, RECT *rect, UINT dpi );

/* ========================================================================
 * Window surface — blits Wine's DIB to WM canvas (or legacy FB)
 * ======================================================================== */

struct myos_window_surface
{
    struct window_surface header;
    RECT window_rect;
    BOOL expects_host;
    RECT *clip_rects;
    UINT clip_count;
    UINT clip_capacity;
    BOOL clip_empty;
};

static BOOL myos_intersect_rect( RECT *dst, const RECT *a, const RECT *b )
{
    dst->left   = (a->left   > b->left)   ? a->left   : b->left;
    dst->top    = (a->top    > b->top)    ? a->top    : b->top;
    dst->right  = (a->right  < b->right)  ? a->right  : b->right;
    dst->bottom = (a->bottom < b->bottom) ? a->bottom : b->bottom;
    if (dst->left >= dst->right || dst->top >= dst->bottom)
    {
        dst->left = dst->right = dst->top = dst->bottom = 0;
        return FALSE;
    }
    return TRUE;
}

static int myos_rect_area( const RECT *rect )
{
    if (!rect || rect->right <= rect->left || rect->bottom <= rect->top) return 0;
    return (rect->right - rect->left) * (rect->bottom - rect->top);
}

static BOOL myos_surface_local_bounds( struct window_surface *surface, RECT *bounds )
{
    if (!surface || !bounds) return FALSE;

    bounds->left = 0;
    bounds->top = 0;
    bounds->right = surface->rect.right - surface->rect.left;
    bounds->bottom = surface->rect.bottom - surface->rect.top;
    if (bounds->right <= 0 || bounds->bottom <= 0)
    {
        bounds->left = bounds->right = bounds->top = bounds->bottom = 0;
        return FALSE;
    }
    return TRUE;
}

static BOOL myos_rect_to_surface_local( struct window_surface *surface, const RECT *rect, RECT *out )
{
    RECT local_bounds, host_rect, direct, translated;
    int direct_area = 0, translated_area = 0;
    wine_wm_window_t *ww;

    if (!rect || !out || !myos_surface_local_bounds( surface, &local_bounds )) return FALSE;

    if (myos_intersect_rect( &direct, rect, &local_bounds ))
        direct_area = myos_rect_area( &direct );

    ww = find_wm_window( surface->hwnd );
    if (ww && ww->window_w > 0 && ww->window_h > 0)
    {
        host_rect.left = ww->window_x;
        host_rect.top = ww->window_y;
        host_rect.right = ww->window_x + ww->window_w;
        host_rect.bottom = ww->window_y + ww->window_h;
    }
    else host_rect = ((struct myos_window_surface *)surface)->window_rect;

    if (host_rect.right > host_rect.left && host_rect.bottom > host_rect.top)
    {
        translated = *rect;
        translated.left -= host_rect.left;
        translated.right -= host_rect.left;
        translated.top -= host_rect.top;
        translated.bottom -= host_rect.top;
        if (myos_intersect_rect( &translated, &translated, &local_bounds ))
            translated_area = myos_rect_area( &translated );
    }

    if (translated_area > direct_area)
    {
        *out = translated;
        return TRUE;
    }
    if (direct_area > 0)
    {
        *out = direct;
        return TRUE;
    }
    return FALSE;
}

static void myos_surface_set_clip( struct window_surface *surface, const RECT *rects, UINT count )
{
    struct myos_window_surface *myos_surface = (struct myos_window_surface *)surface;
    wine_wm_window_t *ww = find_wm_window( surface->hwnd );
    UINT i, valid_count = 0;

    if (!rects || !count)
    {
        myos_surface->clip_count = 0;
        myos_surface->clip_empty = !!rects;
        if (ww && ww->log_dialog && dialog_flush_log_left > 0)
        {
            char logbuf[192];
            dialog_flush_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_surface_clip hwnd=%p count=0 empty=%d surface=(%d,%d)-(%d,%d)",
                     surface->hwnd, !!rects,
                     surface->rect.left, surface->rect.top,
                     surface->rect.right, surface->rect.bottom);
            wine_startup_log_event(logbuf);
        }
        DbgPrint("[DRV] surface_set_clip hwnd=%p count=0 %s\n",
                 surface->hwnd, rects ? "empty" : "full");
        return;
    }

    if (count > myos_surface->clip_capacity)
    {
        RECT *new_rects = realloc( myos_surface->clip_rects, count * sizeof(*new_rects) );
        if (!new_rects)
        {
            myos_surface->clip_count = 0;
            myos_surface->clip_empty = FALSE;
            DbgPrint("[DRV] surface_set_clip hwnd=%p count=%u alloc failed, full\n",
                     surface->hwnd, count);
            return;
        }
        myos_surface->clip_rects = new_rects;
        myos_surface->clip_capacity = count;
    }

    for (i = 0; i < count; i++)
    {
        RECT clipped;

        if (!myos_rect_to_surface_local( surface, &rects[i], &clipped )) continue;
        myos_surface->clip_rects[valid_count++] = clipped;
    }
    myos_surface->clip_count = valid_count;
    myos_surface->clip_empty = !valid_count;

    if (ww && ww->log_dialog && dialog_flush_log_left > 0)
    {
        char logbuf[224];
        dialog_flush_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_surface_clip hwnd=%p in_count=%u valid=%u empty=%d first=(%d,%d)-(%d,%d) surface=(%d,%d)-(%d,%d)",
                 surface->hwnd, count, valid_count, myos_surface->clip_empty,
                 valid_count ? myos_surface->clip_rects[0].left : 0,
                 valid_count ? myos_surface->clip_rects[0].top : 0,
                 valid_count ? myos_surface->clip_rects[0].right : 0,
                 valid_count ? myos_surface->clip_rects[0].bottom : 0,
                 surface->rect.left, surface->rect.top,
                 surface->rect.right, surface->rect.bottom);
        wine_startup_log_event(logbuf);
    }

    if (valid_count)
        DbgPrint("[DRV] surface_set_clip hwnd=%p count=%u first=(%d,%d)-(%d,%d)\n",
                 surface->hwnd, valid_count,
                 myos_surface->clip_rects[0].left, myos_surface->clip_rects[0].top,
                 myos_surface->clip_rects[0].right, myos_surface->clip_rects[0].bottom);
    else
        DbgPrint("[DRV] surface_set_clip hwnd=%p count=0 empty\n", surface->hwnd);
}

static int myos_pixel_is_dark( uint32_t pixel )
{
    return ((pixel & 0xff) <= 0x20 &&
            ((pixel >> 8) & 0xff) <= 0x20 &&
            ((pixel >> 16) & 0xff) <= 0x20);
}

#define NOT_SAID 0x100
/* The window manager blends such a window: its colours are multiplied with their share.  Where 0 stands there is nothing of the window and
 * the pointer goes through it.  Through the colour that is not there it goes only when that has as much red as blue: Windows 11
 * compares the two in different orders (measured with keywin.c).  Else 1 stands there: nothing to see, but the pointer hits it. */
static void copy_see_through( uint32_t *dst, const uint32_t *src, int n, uint32_t key, uint32_t alpha, int per_pixel )
{
    uint32_t m = alpha + (alpha >> 7), hole = (key & 0xff) != (key >> 16 & 0xff);
    uint32_t nothing = alpha == NOT_SAID;       /* and as long as the program has not said how much of the window is there */

    if (nothing) alpha = 0;
    if (per_pixel)
    {
        for (int i = 0; i < n; i++) dst[i] = ((src[i] & 0xff00ff) * m >> 8 & 0xff00ff) | ((src[i] >> 8 & 0xff00ff) * m & 0xff00ff00);
        return;
    }

    for (int i = 0; i < n; i++)
    {
        uint32_t p = src[i] & 0xffffff;
        dst[i] = !alpha ? nothing : p == key ? hole : alpha << 24 | ((p & 0xff00ff) * m >> 8 & 0xff00ff) | ((p & 0xff00) * m >> 8 & 0xff00);
    }
}

static void myos_surface_copy_rect( wine_wm_window_t *ww, const BITMAPINFO *color_info,
                                    const void *color_bits, const RECT *copy_rect,
                                    BOOL full_copy )
{
    static unsigned int dark_copy_log_count;
    /* The window manager shows the canvas at any moment, so only finished pixels may get there.  In a window with a title bar
     * of its own the frame beside and below the client area (white in the program's picture) stays out: finish_own_caption
     * continues the pixels next to it, and untouched pixels of the extended frame get their colour in the copy.  When both
     * were painted over afterwards, the edges of a dark Chrome flashed white with every frame (user, 2026-12-23). */
    int plain = !ww->layered_active && !ww->see_through && !ww->shaped, own = ww->own_caption && plain, glass = own || (ww->backdrop && plain) ? ww->glass_top : 0;
    int top = own ? max( copy_rect->top, glass_line( ww ) ) : copy_rect->top;
    int left = own ? max( copy_rect->left, ww->edge_l ) : copy_rect->left, right = own ? min( copy_rect->right, (int)ww->canvas_w - ww->edge_r ) : copy_rect->right;
    int bottom = own ? min( copy_rect->bottom, (int)ww->canvas_h - ww->edge_b ) : copy_rect->bottom;
    int src_stride = color_info->bmiHeader.biWidth;
    int src_height = color_info->bmiHeader.biHeight;
    int src_x = left;
    int src_y = top;
    int dst_x = left;
    int dst_y = top;
    int cw = right - left;
    int ch = bottom - top;
    int canvas_stride = (int)ww->canvas_w;
    uint32_t *canvas = ww->canvas;
    const uint32_t *src;
    uint32_t *dst;
    int y, zx, zy, run_start;

    if (src_height < 0) src_height = -src_height;
    if (cw <= 0 || ch <= 0) return;
    {
        static int last_w, last_h;
        if (full_copy && (src_stride != last_w || src_height != last_h))
        {
            last_w = src_stride; last_h = src_height;
            drv_geom_log( "surface-copy(dib w,h)", ww, src_stride, src_height );
        }
    }

    if (dst_x < 0) { src_x -= dst_x; cw += dst_x; dst_x = 0; }
    if (dst_y < 0) { src_y -= dst_y; ch += dst_y; dst_y = 0; }
    if (dst_x + cw > (int)ww->canvas_w) cw = (int)ww->canvas_w - dst_x;
    if (dst_y + ch > (int)ww->canvas_h) ch = (int)ww->canvas_h - dst_y;
    if (src_x < 0) { dst_x -= src_x; cw += src_x; src_x = 0; }
    if (src_y < 0) { dst_y -= src_y; ch += src_y; src_y = 0; }
    if (src_x + cw > color_info->bmiHeader.biWidth) cw = color_info->bmiHeader.biWidth - src_x;
    if (src_y + ch > src_height) ch = src_height - src_y;
    if (cw <= 0 || ch <= 0) return;

    /* The canvas belongs to the WM, which frees it when this window's destroy command arrives.
     * Any thread of the process may be in here meanwhile (a render thread's present, the flush of
     * another thread's message loop): myos_destroy_window() sets `dying` and waits until
     * canvas_users is 0 before it sends the command.  Without that a copy ran into the pages the WM
     * was unmapping - an access violation in memcpy at a page boundary inside the canvas, seen when
     * Word replaced its window while its render thread presented. */
    InterlockedIncrement( &ww->canvas_users );
    if (ww->dying || ww->canvas != canvas || !canvas)
    {
        InterlockedDecrement( &ww->canvas_users );
        return;
    }

    src = (const uint32_t *)color_bits + src_y * src_stride + src_x;
    dst = canvas + dst_y * canvas_stride + dst_x;
    {
        static void *seen_ww; static uint32_t *seen_canvas; static unsigned seen_w, seen_h;
        if (seen_ww != (void *)ww || seen_canvas != canvas || seen_w != ww->canvas_w || seen_h != ww->canvas_h)
        {
            seen_ww = ww; seen_canvas = canvas; seen_w = ww->canvas_w; seen_h = ww->canvas_h;
            drv_canvas_log( "copy", ww, canvas, ww->canvas_w, ww->canvas_h, dst_x, dst_y, cw, ch );
        }
    }

#ifndef MYOS_DRV_DARK_SCAN
#define MYOS_DRV_DARK_SCAN 0   /* diagnostic: scan every copied rect for dark runs (cost 13% CPU in Firefox profiles) */
#endif
    if (MYOS_DRV_DARK_SCAN && dark_copy_log_count < 160)
    {
        for (zy = 0; zy < ch; zy++)
        {
            const uint32_t *row = (const uint32_t *)color_bits + (src_y + zy) * src_stride + src_x;
            run_start = -1;
            for (zx = 0; zx < cw; zx++)
            {
                if (myos_pixel_is_dark( row[zx] ))
                {
                    if (run_start < 0) run_start = zx;
                }
                else if (run_start >= 0)
                {
                    if (zx - run_start >= 32)
                    {
                        DbgPrint("[DRV-DARK] wm_id=%u hwnd=%p full=%d src=(%d,%d) dst=(%d,%d) size=%dx%d bi=%dx%d canvas=%ux%u run=(%d,%d)+%d first=%08x before=%08x after=%08x\n",
                                 ww->wm_window_id, ww->hwnd, full_copy, src_x, src_y, dst_x, dst_y,
                                 cw, ch, color_info->bmiHeader.biWidth, src_height,
                                 ww->canvas_w, ww->canvas_h,
                                 dst_x + run_start, dst_y + zy, zx - run_start,
                                 row[run_start],
                                 run_start > 0 ? row[run_start - 1] : 0,
                                 zx < cw ? row[zx] : 0);
                        dark_copy_log_count++;
                        goto done_zero_scan;
                    }
                    run_start = -1;
                }
            }
            if (run_start >= 0 && cw - run_start >= 32)
            {
                DbgPrint("[DRV-DARK] wm_id=%u hwnd=%p full=%d src=(%d,%d) dst=(%d,%d) size=%dx%d bi=%dx%d canvas=%ux%u run=(%d,%d)+%d first=%08x before=%08x after=end\n",
                         ww->wm_window_id, ww->hwnd, full_copy, src_x, src_y, dst_x, dst_y,
                         cw, ch, color_info->bmiHeader.biWidth, src_height,
                         ww->canvas_w, ww->canvas_h,
                         dst_x + run_start, dst_y + zy, cw - run_start,
                         row[run_start],
                         run_start > 0 ? row[run_start - 1] : 0);
                dark_copy_log_count++;
                goto done_zero_scan;
            }
        }
    }
done_zero_scan:

    for (y = 0; y < ch; y++)
    {
        if (ww->see_through) copy_see_through( dst, src, cw, ww->see_key, ww->see_alpha, ww->see_through == 2 );
        else if (dst_y + y < glass) for (zx = 0; zx < cw; zx++) dst[zx] = glass_pixel( src[zx], ww->glass_color );
        else memcpy( dst, src, cw * sizeof(uint32_t) );
        if (ww->shape)
        {
            const BYTE *row = ww->shape + (src_y + y) * ww->shape_stride;
            uint32_t opaque = ww->see_through || ww->layered_active ? 0 : 0xff000000;
            for (zx = 0; zx < cw; zx++)
                if (row[(src_x + zx) >> 3] & (0x80 >> ((src_x + zx) & 7))) dst[zx] |= opaque; else dst[zx] = 0;
        }
        src += src_stride;
        dst += canvas_stride;
    }
    InterlockedDecrement( &ww->canvas_users );
}

#include "their_pictures.h"

/* `part` of a surface without the place where the program puts its pictures, but with what GDI has painted there: at most five pieces.  *over: that one, if there is any */
static int around_pictures( const struct window_surface *surface, const RECT *part, RECT *piece, const RECT **over )
{
    const RECT *pic = &surface->pictures;
    RECT in;
    int n = 0;

    *over = NULL;
    if (pic->left >= pic->right || pic->top >= pic->bottom || !myos_intersect_rect( &in, part, pic )) { piece[0] = *part; return 1; }
    if (part->top < in.top)       { piece[n] = *part; piece[n++].bottom = in.top; }
    if (in.bottom < part->bottom) { piece[n] = *part; piece[n++].top = in.bottom; }
    if (part->left < in.left)     { piece[n].left = part->left; piece[n].top = in.top; piece[n].right = in.left; piece[n++].bottom = in.bottom; }
    if (in.right < part->right)   { piece[n].left = in.right; piece[n].top = in.top; piece[n].right = part->right; piece[n++].bottom = in.bottom; }
    if (surface->over.left < surface->over.right && surface->over.top < surface->over.bottom && myos_intersect_rect( &piece[n], &in, &surface->over )) *over = &piece[n++];
    return n;
}

static BOOL myos_surface_flush( struct window_surface *surface, const RECT *rect, const RECT *dirty,
                                 const BITMAPINFO *color_info, const void *color_bits,
                                 BOOL shape_changed, const BITMAPINFO *shape_info, const void *shape_bits )
{
    struct myos_window_surface *myos_surface = (struct myos_window_surface *)surface;
    wine_wm_window_t *ww;
    int src_stride, copy_width, copy_height;
    int src_x, src_y;
    BOOL full_copy = FALSE;
    RECT copy_rect, dirty_local, piece[5];
    const RECT *over = NULL;
    int pieces = 1;

    /* The caller holds the surface mutex. The UI thread can hold the USER
     * lock while drawing, so use metadata captured during window updates. */
    if (!color_bits) return FALSE;
    ww = find_wm_window( surface->hwnd );
    if (!myos_rect_to_surface_local( surface, dirty, &dirty_local ))
    {
        if (ww && ww->log_dialog && dialog_flush_log_left > 0)
        {
            char logbuf[224];

            dialog_flush_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_flush_no_local hwnd=%p dirty=(%d,%d)-(%d,%d) surface=(%d,%d)-(%d,%d) wr=(%d,%d)-(%d,%d)",
                     surface->hwnd,
                     dirty ? dirty->left : 0, dirty ? dirty->top : 0,
                     dirty ? dirty->right : 0, dirty ? dirty->bottom : 0,
                     surface->rect.left, surface->rect.top,
                     surface->rect.right, surface->rect.bottom,
                     ww->window_x, ww->window_y,
                     ww->window_x + ww->window_w, ww->window_y + ww->window_h);
            wine_startup_log_event(logbuf);
        }
        return TRUE;
    }

    src_stride = color_info->bmiHeader.biWidth;
    src_x = dirty_local.left;
    src_y = dirty_local.top;
    copy_width  = dirty_local.right  - dirty_local.left;
    copy_height = dirty_local.bottom - dirty_local.top;

    if (copy_width <= 0 || copy_height <= 0) return TRUE;

    {   /* MYOS_FLUSH_TRACE=N (N * 60 lines): what is flushed into the big windows - the dirty rectangle and five
         * pixels of it (corners inset by 8, centre).  Tells "nothing is drawn" from "drawn but empty". */
        static int trace_state;
        static volatile LONG trace_count;
        if (!trace_state)
        {
            const char *v = myos_getenv( "MYOS_FLUSH_TRACE" );
            trace_state = (v && v[0] >= '1' && v[0] <= '9') ? v[0] - '0' : -1;   /* N: N * 60 lines */
        }
        if (trace_state > 0 && color_info->bmiHeader.biWidth >= 400 && copy_width >= 64 && copy_height >= 32 &&
            InterlockedIncrement( &trace_count ) <= 60 * trace_state)
        {
            char line[360];
            int bw = color_info->bmiHeader.biWidth;
            const unsigned int *px = (const unsigned int *)color_bits;
            int x0 = src_x + 8, y0 = src_y + 8, x1 = src_x + copy_width - 9, y1 = src_y + copy_height - 9;
            snprintf( line, sizeof(line), "[DRV-FLUSH] pid %d tid %d hwnd=%p dirty=(%d,%d)-(%d,%d) pictures (%d,%d)-(%d,%d) over (%d,%d)-(%d,%d)%s px %08x %08x %08x %08x mid %08x\n",
                      (int)myos_get_pid(), (int)myos_thread_self(), surface->hwnd,
                      dirty_local.left, dirty_local.top, dirty_local.right, dirty_local.bottom,
                      surface->pictures.left, surface->pictures.top, surface->pictures.right, surface->pictures.bottom,
                      surface->over.left, surface->over.top, surface->over.right, surface->over.bottom, ww && ww->force_full_flush ? " ALL" : "",
                      px[y0 * bw + x0], px[y0 * bw + x1], px[y1 * bw + x0], px[y1 * bw + x1],
                      px[((y0 + y1) / 2) * bw + (x0 + x1) / 2] );
            myos_print( line );
        }
    }

    /* Try WM path first */
    {
        LONG style_dbg = ww ? ww->style : 0;
        MYOS_HOTPATH_DBG("[DRV-FLUSH] hwnd=%p style=%08x ws_visible=%d ww=%p dirty=(%d,%d)-(%d,%d)\n",
                         surface->hwnd, (unsigned)style_dbg,
                         !!(style_dbg & 0x10000000), ww,
                         dirty->left, dirty->top, dirty->right, dirty->bottom);
    }
    if (ww && ww->canvas && ww->canvas_w > 0 && ww->canvas_h > 0) {
        static unsigned int flush_log_count;
        int log_flush = 0;
        int bitmap_height = color_info->bmiHeader.biHeight;

        if (bitmap_height < 0) bitmap_height = -bitmap_height;
        if (flush_log_count < 160 &&
            (ww->force_full_flush ||
             color_info->bmiHeader.biWidth <= 512 || bitmap_height <= 256 ||
             ww->canvas_w <= 512 || ww->canvas_h <= 256))
            log_flush = 1;

        /* A window that is layered with per-pixel alpha for a while (a program lays a picture over
         * it with UpdateLayeredWindow during a transition and takes the layered style away again -
         * Office does).  On Windows the window's own content lives on behind the layered picture
         * and is simply shown again afterwards; nothing is repainted (probe layerprobe.c: no paint
         * message when WS_EX_LAYERED is cleared).  Here the window has one surface and one canvas:
         * the last normal picture is kept while the window is layered and put back when it stops -
         * otherwise the window stayed see-through (the desktop behind Word) or black until the
         * program happened to redraw everything, e.g. after a mouse move. */
        {
            int per_pixel = surface->alpha_mask != 0;
            if (per_pixel && !ww->layered_active)
            {
                size_t bytes = (size_t)ww->canvas_w * ww->canvas_h * 4;
                ww->layered_active = 1;
                ww->layered_surface = surface;
                free( ww->saved_canvas );
                ww->saved_canvas = NULL;
                if (ww->canvas && bytes && (ww->saved_canvas = malloc( bytes )))
                {
                    InterlockedIncrement( &ww->canvas_users );
                    if (!ww->dying && ww->canvas) memcpy( ww->saved_canvas, ww->canvas, bytes );
                    else memset( ww->saved_canvas, 0, bytes );
                    InterlockedDecrement( &ww->canvas_users );
                    ww->saved_w = ww->canvas_w;
                    ww->saved_h = ww->canvas_h;
                }
            }
            else if (!per_pixel && ww->layered_active)
            {
                ww->layered_active = 0;
                if (ww->saved_canvas && ww->saved_w == ww->canvas_w && ww->saved_h == ww->canvas_h &&
                    color_info->bmiHeader.biWidth == (int)ww->canvas_w && bitmap_height == (int)ww->canvas_h)
                {
                    uint32_t *px = (uint32_t *)color_bits;
                    const uint32_t *old = ww->saved_canvas;
                    size_t n = (size_t)ww->canvas_w * ww->canvas_h, i;
                    /* the same surface still holds the layered picture: all of it goes; a new
                     * surface starts empty, and what the program drew into it since stays */
                    if (ww->layered_surface == surface) memcpy( px, old, n * 4 );
                    else for (i = 0; i < n; i++) if (!px[i]) px[i] = old[i];
                }
                free( ww->saved_canvas );
                ww->saved_canvas = NULL;
                ww->layered_surface = NULL;
                ww->alpha_reset = 1;          /* report_alpha_to_wm: an opaque window again, at once */
                ww->force_full_flush = 1;
            }
        }

        {
            uint32_t key = surface->color_key, alpha = surface->alpha_bits == ~0u ? 255 : surface->alpha_bits == 1 ? NOT_SAID : surface->alpha_bits >> 24;
            int see_through = key != CLR_INVALID || alpha != 255;

            if (see_through && surface->alpha_mask)             /* UpdateLayeredWindow */
            {
                know_layered_blend( ww );
                if (ww->layered_blend == LAYERED_BLEND_PER_PIXEL) see_through = alpha != 255 ? 2 : 0;
            }

            /* a plain rectangle is no shape: browsers cut off with one what of a maximized window lies beside the screen */
            int shaped = shape_bits && surface->shape_region && NtGdiGetRgnBox( surface->shape_region, &(RECT){0} ) == COMPLEXREGION;

            if (shaped != ww->shaped || (shaped && shape_changed))
            {
                if (ww->shaped && !shaped && !see_through) ww->alpha_reset = 1;
                ww->shaped = shaped;
                ww->force_full_flush = 1;
            }
            ww->shape = shaped ? shape_bits : NULL;
            ww->shape_stride = shaped ? shape_info->bmiHeader.biSizeImage / abs( shape_info->bmiHeader.biHeight ) : 0;
            if (see_through != ww->see_through || (see_through && (key != ww->see_key || alpha != ww->see_alpha)))
            {
                if (ww->see_through && !see_through) ww->alpha_reset = 1;
                ww->see_key = key;
                ww->see_alpha = alpha;
                ww->see_through = see_through;
                ww->force_full_flush = 1;
            }
        }

        if (ww->force_full_flush)
        {
            src_x = 0;
            src_y = 0;
            copy_width = color_info->bmiHeader.biWidth;
            copy_height = bitmap_height;
            ww->force_full_flush = 0;
            full_copy = TRUE;
        }
        /* Copy dirty region from Wine surface into full WM canvas.
         * Wine's surface includes its own NC decorations (border, title bar),
         * so we blit directly to canvas origin, overriding WM decorations. */
        copy_rect.left = src_x;
        copy_rect.top = src_y;
        copy_rect.right = src_x + copy_width;
        copy_rect.bottom = src_y + copy_height;

        if (log_flush)
        {
            DbgPrint("[DRV-FLUSH] hwnd=%p wm_id=%u full=%d dirty=(%d,%d)-(%d,%d) local=(%d,%d)-(%d,%d) copy=(%d,%d)-(%d,%d) bmp=%dx%d canvas=%ux%u clip_empty=%d clip_count=%u\n",
                     surface->hwnd, ww->wm_window_id, full_copy,
                     dirty->left, dirty->top, dirty->right, dirty->bottom,
                     dirty_local.left, dirty_local.top, dirty_local.right, dirty_local.bottom,
                     copy_rect.left, copy_rect.top, copy_rect.right, copy_rect.bottom,
                     color_info->bmiHeader.biWidth, bitmap_height,
                     ww->canvas_w, ww->canvas_h,
                     myos_surface->clip_empty, myos_surface->clip_count);
            flush_log_count++;
        }
        if (ww && ww->log_dialog && dialog_flush_log_left > 0)
        {
            const uint32_t *pixels = (const uint32_t *)color_bits;
            uint32_t sample0 = 0, sample_center = 0;
            int sx0 = copy_rect.left;
            int sy0 = copy_rect.top;
            int scx = copy_rect.left + (copy_rect.right - copy_rect.left) / 2;
            int scy = copy_rect.top + (copy_rect.bottom - copy_rect.top) / 2;
            char logbuf[320];

            if (sx0 >= 0 && sy0 >= 0 && sx0 < color_info->bmiHeader.biWidth && sy0 < bitmap_height)
                sample0 = pixels[sy0 * color_info->bmiHeader.biWidth + sx0];
            if (scx >= 0 && scy >= 0 && scx < color_info->bmiHeader.biWidth && scy < bitmap_height)
                sample_center = pixels[scy * color_info->bmiHeader.biWidth + scx];

            dialog_flush_log_left--;
            snprintf(logbuf, sizeof(logbuf),
                     "dialog_flush hwnd=%p wm_id=%u full=%d dirty=(%d,%d)-(%d,%d) local=(%d,%d)-(%d,%d) copy=(%d,%d)-(%d,%d) bmp=%dx%d canvas=%ux%u clip_empty=%d clip_count=%u px0=%08x pxc=%08x",
                     surface->hwnd, ww->wm_window_id, full_copy,
                     dirty->left, dirty->top, dirty->right, dirty->bottom,
                     dirty_local.left, dirty_local.top, dirty_local.right, dirty_local.bottom,
                     copy_rect.left, copy_rect.top, copy_rect.right, copy_rect.bottom,
                     color_info->bmiHeader.biWidth, bitmap_height,
                     ww->canvas_w, ww->canvas_h,
                     myos_surface->clip_empty, myos_surface->clip_count,
                     sample0, sample_center);
            wine_startup_log_event(logbuf);
        }

        if (full_copy || surface->alpha_mask) { piece[0] = copy_rect; pieces = 1; over = NULL; }
        else pieces = around_pictures( surface, &copy_rect, piece, &over );
        if (ww->layer_pid && !myos_surface->clip_empty && (over || (pieces == 1 && EqualRect( &piece[0], &copy_rect ))))
            layer_painted( ww, over ? over : &copy_rect, color_info, color_bits );
        if (myos_surface->clip_empty)
        {
            DbgPrint("[DRV] surface_flush hwnd=%p empty clip skip dirty=(%d,%d)-(%d,%d)\n",
                     surface->hwnd, dirty->left, dirty->top, dirty->right, dirty->bottom);
        }
        else if (myos_surface->clip_count && !ww->shape)
        {
            UINT i;
            for (i = 0; i < myos_surface->clip_count; i++)
            {
                RECT clipped;
                int p;
                for (p = 0; p < pieces; p++)
                    if (myos_intersect_rect( &clipped, &piece[p], &myos_surface->clip_rects[i] ))
                        surface_to_canvas( ww, color_info, color_bits, &clipped, FALSE );
            }
        }
        else for (int p = 0; p < pieces; p++) surface_to_canvas( ww, color_info, color_bits, &piece[p], full_copy );

        ww->shape = NULL;
        note_painting( ww, &copy_rect );
        finish_own_caption( ww, &copy_rect );
        report_alpha_to_wm( ww, !!surface->alpha_mask );

        /* Notify WM (fire-and-forget). Keep the dirty rectangle in canvas
         * coordinates so small Wine surface updates don't redraw the whole
         * host window. */
        invalidate_wm_window_rect( ww, copy_rect.left, copy_rect.top,
                                   copy_rect.right - copy_rect.left,
                                   copy_rect.bottom - copy_rect.top );

        return TRUE;
    }

    if (wm_is_available() && myos_surface->expects_host)
    {
        static unsigned int no_host_flush_log_count;
        if (no_host_flush_log_count < 40)
        {
            DbgPrint("[DRV] surface_flush hwnd=%p has no WM host yet, keeping dirty=(%d,%d)-(%d,%d)\n",
                     surface->hwnd, dirty->left, dirty->top, dirty->right, dirty->bottom);
            no_host_flush_log_count++;
        }
        return FALSE;
    }

    return wm_is_available();
}

static void myos_surface_destroy( struct window_surface *surface )
{
    struct myos_window_surface *myos_surface = (struct myos_window_surface *)surface;
    free( myos_surface->clip_rects );
    myos_surface->clip_rects = NULL;
    myos_surface->clip_count = 0;
    myos_surface->clip_capacity = 0;
    myos_surface->clip_empty = FALSE;
}

static const struct window_surface_funcs myos_surface_funcs =
{
    myos_surface_set_clip,
    myos_surface_flush,
    myos_surface_destroy,
};

static void mark_myos_surface_full_dirty( struct window_surface *surface, const char *source )
{
    RECT bounds;

    if (!surface || surface->funcs != &myos_surface_funcs) return;

    bounds.left = 0;
    bounds.top = 0;
    bounds.right = surface->rect.right - surface->rect.left;
    bounds.bottom = surface->rect.bottom - surface->rect.top;
    if (bounds.right <= 0 || bounds.bottom <= 0) return;

    window_surface_lock( surface );
    surface->bounds = bounds;
    if (surface->pictures.left < surface->pictures.right) surface->over = surface->pictures;
    window_surface_unlock( surface );

    DbgPrint("[DRV] mark_full_surface_dirty hwnd=%p source=%s size=%dx%d\n",
             surface->hwnd, source ? source : "", bounds.right, bounds.bottom);
}

/* ========================================================================
 * Painting into a window of ANOTHER process
 *
 * GetDC(hwnd) + BitBlt on a window that belongs to a different process must
 * reach the screen: Chromium's GPU process draws every frame of the browser
 * window this way (viz::SoftwareOutputDeviceWinDirect).  A window surface
 * lives in the process that owns the window, so the painting process gets a
 * surface of its own whose pixels sit in named shared memory; each flush
 * posts WM_MYOS_FOREIGN_PAINT (a driver message) with the dirty rectangle to
 * the window, and the owner copies the rectangle into its real surface
 * through an ordinary window DC.  GetPixel in the painting process reads its
 * own surface.  Upstream win32u gives such a DC no surface at all (the
 * drawing is dropped); winex11 gets away with it because the X server owns
 * the pixels.
 * ======================================================================== */
__declspec(dllimport) int      myos_shm_create(const char *name, uint32_t size);
__declspec(dllimport) int      myos_shm_open(const char *name);
__declspec(dllimport) void    *myos_shm_map(int shm_id);
__declspec(dllimport) int      myos_shm_unmap(int shm_id);
__declspec(dllimport) uint32_t myos_shm_get_size(int shm_id);
extern INT WINAPI NtGdiStretchDIBitsInternal( HDC hdc, INT x_dst, INT y_dst, INT width_dst, INT height_dst,
                                              INT x_src, INT y_src, INT width_src, INT height_src, const void *bits,
                                              const BITMAPINFO *bmi, UINT coloruse, DWORD rop,
                                              UINT max_info, UINT max_bits, HANDLE xform );

#define WM_MYOS_FOREIGN_PAINT (WM_WINE_FIRST_DRIVER_MSG + 0x40)
#define WM_MYOS_FRAME_STATE   (WM_WINE_FIRST_DRIVER_MSG + 0x41)

static UINT myos_show_window( HWND hwnd, INT cmd, RECT *rect, UINT swp );
extern BOOL myos_win32u_frame_rect( HWND hwnd, RECT *rect );
struct myos_foreign_surface
{
    struct window_surface header;
    int shm_id;
    struct foreign_paint_header *shm;
    unsigned int serial;                         /* part of the shared memory name */
};

#define FOREIGN_SURFACES 8
static struct { HWND hwnd; struct window_surface *surface; } foreign_surfaces[FOREIGN_SURFACES];
static pthread_mutex_t foreign_surfaces_mutex = PTHREAD_MUTEX_INITIALIZER;
static LONG foreign_surface_serial;

/* What foreign_surface_flush has copied and the window's owner has not been told yet.  A flush runs with the surface locked, and a
 * message needs the USER lock, which other threads hold while they lock surfaces: the message goes out behind the flush
 * (myos_foreign_surfaces_tell, called by window_surface_flush in dce.c when nothing of it is locked any more). */
static struct { HWND hwnd; unsigned int serial; RECT r; } foreign_news[FOREIGN_SURFACES];
static pthread_mutex_t foreign_news_mutex = PTHREAD_MUTEX_INITIALIZER;
static volatile LONG foreign_news_count;

static void layer_far_painted( HWND root, const RECT *part );
extern int myos_win32u_shows_pictures;          /* server_shim.c: a swap chain of this process shows flipped pictures */
#define FOREIGN_PICTURES 0x80000000u
#define DCX_THEIR_PICTURES 0x08000000           /* the place of other programs' pictures is not left out (dce.c, userland/win32srv.c) */
static void foreign_paint_post( HWND hwnd, unsigned int serial, const RECT *r )
{
    if (myos_win32u_shows_pictures) serial |= FOREIGN_PICTURES;
    NtUserPostMessage( hwnd, WM_MYOS_FOREIGN_PAINT, (WPARAM)myos_get_pid() | ((WPARAM)serial << 32),
                       (LPARAM)((ULONGLONG)(r->left & 0xffff) | ((ULONGLONG)(r->top & 0xffff) << 16) |
                                ((ULONGLONG)((r->right - r->left) & 0xffff) << 32) | ((ULONGLONG)((r->bottom - r->top) & 0xffff) << 48)) );
}

static void foreign_news_add( HWND hwnd, unsigned int serial, const RECT *r )
{
    int slot = -1;

    pthread_mutex_lock( &foreign_news_mutex );
    for (int i = 0; i < FOREIGN_SURFACES; i++)
    {
        if (foreign_news[i].hwnd == hwnd && foreign_news[i].serial == serial) { slot = i; break; }
        if (slot < 0 && !foreign_news[i].hwnd) slot = i;
    }
    if (slot >= 0)
    {
        if (foreign_news[slot].hwnd)
        {
            RECT *o = &foreign_news[slot].r;
            if (r->left < o->left) o->left = r->left;
            if (r->top < o->top) o->top = r->top;
            if (r->right > o->right) o->right = r->right;
            if (r->bottom > o->bottom) o->bottom = r->bottom;
        }
        else
        {
            foreign_news[slot].hwnd = hwnd;
            foreign_news[slot].serial = serial;
            foreign_news[slot].r = *r;
            foreign_news_count++;
        }
    }
    pthread_mutex_unlock( &foreign_news_mutex );
    if (slot < 0) foreign_paint_post( hwnd, serial, r );       /* eight others wait to be told */
}

void myos_foreign_surfaces_tell(void)
{
    while (foreign_news_count > 0)
    {
        HWND hwnd = 0;
        unsigned int serial = 0;
        RECT r;

        pthread_mutex_lock( &foreign_news_mutex );
        for (int i = 0; i < FOREIGN_SURFACES; i++)
        {
            if (!foreign_news[i].hwnd) continue;
            hwnd = foreign_news[i].hwnd; serial = foreign_news[i].serial; r = foreign_news[i].r;
            foreign_news[i].hwnd = 0;
            foreign_news_count--;
            break;
        }
        pthread_mutex_unlock( &foreign_news_mutex );
        if (!hwnd) break;
        foreign_paint_post( hwnd, serial, &r );
        layer_far_painted( hwnd, &r );
    }
}

static void foreign_shm_name( char *name, size_t size, unsigned int pid, HWND hwnd, unsigned int serial )
{
    snprintf( name, size, "wfp_%u_%x_%u", pid, (unsigned int)(UINT_PTR)hwnd, serial );
}

static void foreign_surface_set_clip( struct window_surface *surface, const RECT *rects, UINT count )
{
}

static BOOL foreign_surface_flush( struct window_surface *surface, const RECT *rect, const RECT *dirty,
                                   const BITMAPINFO *color_info, const void *color_bits,
                                   BOOL shape_changed, const BITMAPINFO *shape_info, const void *shape_bits )
{
    struct myos_foreign_surface *fs = (struct myos_foreign_surface *)surface;
    int x0, y0, x1, y1, stride;
    const unsigned int *src = color_bits;
    unsigned int *dst;

    if (!fs->shm || !color_bits || !dirty) return TRUE;
    x0 = dirty->left - surface->rect.left;  y0 = dirty->top - surface->rect.top;
    x1 = dirty->right - surface->rect.left; y1 = dirty->bottom - surface->rect.top;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)fs->shm->width) x1 = (int)fs->shm->width;
    if (y1 > (int)fs->shm->height) y1 = (int)fs->shm->height;
    if (x1 <= x0 || y1 <= y0) return TRUE;
    stride = color_info->bmiHeader.biWidth;
    dst = (unsigned int *)(fs->shm + 1);
    for (int y = y0; y < y1; y++)
        memcpy( dst + (size_t)y * fs->shm->width + x0, src + (size_t)y * stride + x0, (size_t)(x1 - x0) * 4 );
    {   /* MYOS_FLUSH_TRACE=1: what another process (Chromium's viz) presents into the window */
        static int trace_state;
        static volatile LONG trace_count;
        if (!trace_state)
        {
            const char *v = myos_getenv( "MYOS_FLUSH_TRACE" );
            trace_state = (v && v[0] == '1') ? 1 : -1;
        }
        if (trace_state == 1 && __sync_add_and_fetch( &trace_count, 1 ) <= 300)
        {
            char line[200];
            int xm = (x0 + x1) / 2;
            snprintf( line, sizeof(line), "[DRV-FFLUSH] pid %d hwnd=%p #%d (%d,%d)-(%d,%d) px 1/4 %08x 1/2 %08x 3/4 %08x\n",
                      (int)myos_get_pid(), surface->hwnd, (int)trace_count, x0, y0, x1, y1,
                      src[(size_t)(y0 + (y1 - y0) / 4) * stride + xm], src[(size_t)((y0 + y1) / 2) * stride + xm],
                      src[(size_t)(y0 + (y1 - y0) * 3 / 4) * stride + xm] );
            myos_print( line );
        }
    }
    {
        RECT r = { x0, y0, x1, y1 };
        foreign_news_add( surface->hwnd, fs->serial, &r );
    }
    return TRUE;
}

static void foreign_surface_destroy( struct window_surface *surface )
{
    struct myos_foreign_surface *fs = (struct myos_foreign_surface *)surface;
    if (fs->shm_id >= 0) myos_shm_unmap( fs->shm_id );
    fs->shm = NULL;
    fs->shm_id = -1;
}

static const struct window_surface_funcs foreign_surface_funcs =
{
    foreign_surface_set_clip,
    foreign_surface_flush,
    foreign_surface_destroy
};

/* called by win32u (dce.c) for a DC on a top-level window of another process */
struct window_surface *myos_foreign_window_surface( HWND top, const RECT *top_rect )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    struct window_surface *ws = NULL;
    struct myos_foreign_surface *fs;
    int width = top_rect->right - top_rect->left, height = top_rect->bottom - top_rect->top;
    int slot = -1, shm_id;
    unsigned int serial;
    char name[64];
    RECT rect;

    if (width <= 0 || height <= 0 || width > 16384 || height > 16384) return NULL;

    pthread_mutex_lock( &foreign_surfaces_mutex );
    for (int i = 0; i < FOREIGN_SURFACES; i++)
    {
        if (foreign_surfaces[i].hwnd == top && foreign_surfaces[i].surface)
        {
            struct window_surface *old = foreign_surfaces[i].surface;
            if (old->rect.right - old->rect.left == width && old->rect.bottom - old->rect.top == height)
            {
                window_surface_add_ref( old );
                pthread_mutex_unlock( &foreign_surfaces_mutex );
                return old;
            }
            window_surface_release( old );           /* the window changed its size */
            foreign_surfaces[i].surface = NULL;
            foreign_surfaces[i].hwnd = 0;
        }
        if (slot < 0 && !foreign_surfaces[i].surface) slot = i;
    }
    if (slot < 0)
    {
        /* all slots in use: drop the first (its window may be gone) */
        slot = 0;
        window_surface_release( foreign_surfaces[0].surface );
        foreign_surfaces[0].surface = NULL;
    }

    serial = (unsigned int)InterlockedIncrement( &foreign_surface_serial );
    foreign_shm_name( name, sizeof(name), (unsigned int)myos_get_pid(), top, serial );
    shm_id = myos_shm_create( name, (uint32_t)(sizeof(struct foreign_paint_header) + (size_t)width * height * 4) );
    if (shm_id >= 0)
    {
        struct foreign_paint_header *shm = myos_shm_map( shm_id );
        if (shm)
        {
            memset( info, 0, sizeof(*info) );
            info->bmiHeader.biSize        = sizeof(info->bmiHeader);
            info->bmiHeader.biWidth       = width;
            info->bmiHeader.biHeight      = -height;
            info->bmiHeader.biPlanes      = 1;
            info->bmiHeader.biBitCount    = 32;
            info->bmiHeader.biSizeImage   = width * height * 4;
            info->bmiHeader.biCompression = BI_RGB;
            SetRect( &rect, 0, 0, width, height );
            ws = window_surface_create( sizeof(struct myos_foreign_surface), &foreign_surface_funcs, top, &rect, info, 0 );
            if (ws)
            {
                fs = (struct myos_foreign_surface *)ws;
                shm->magic = FOREIGN_PAINT_MAGIC;
                shm->width = (unsigned int)width;
                shm->height = (unsigned int)height;
                fs->shm_id = shm_id;
                fs->shm = shm;
                fs->serial = serial;
                foreign_surfaces[slot].hwnd = top;
                foreign_surfaces[slot].surface = ws;
                window_surface_add_ref( ws );      /* one reference for the table, one for the caller */
            }
        }
        if (!ws) myos_shm_unmap( shm_id );
    }
    pthread_mutex_unlock( &foreign_surfaces_mutex );
    return ws;
}

#include "myos_layer.h"

/* ---- a window that is seen as a part of another program's window (userland/gui/wm.c, WM_CMD_RIDE) ----
 * The program that shows it - a web view in a tree of pictures, patch 0238, tree.c place_apply - says where with a few messages: 0 = the window it lies in
 * (HWND, 0 = none any more), 1 = its place there, 2 + 2 * n and 3 + 2 * n = place and size of a part it must leave free, 0x100 = that was all (how many
 * parts).  The window manager takes orders about a window from its own program only, and that is this one. */
#define WM_MYOS_RIDE (WM_WINE_FIRST_DRIVER_MSG + 0x43)
typedef struct { wm_cmd_header_t hdr; uint32_t hwnd; int32_t x, y; uint32_t holes; struct { int32_t x, y, w, h; } hole[4]; } wm_cmd_ride_t;
static struct { HWND hwnd; int complete; wm_cmd_ride_t cmd; } ride_table[16];
static pthread_mutex_t ride_mutex = PTHREAD_MUTEX_INITIALIZER;

static void ride_send( HWND hwnd, uint32_t window_id )
{
    wm_cmd_ride_t cmd;
    int found = 0;

    if (!window_id || wm_cmd_qid < 0) return;
    pthread_mutex_lock( &ride_mutex );
    for (int i = 0; i < ARRAY_SIZE(ride_table); i++)
        if (ride_table[i].hwnd == hwnd && ride_table[i].complete) { cmd = ride_table[i].cmd; found = 1; }
    pthread_mutex_unlock( &ride_mutex );
    if (!found) return;
    cmd.hdr.cmd = WM_CMD_RIDE;
    cmd.hdr.window_id = window_id;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    myos_msgq_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

static LRESULT ride_message( HWND hwnd, WPARAM wparam, LPARAM lparam )
{
    int slot = -1, complete = 0, a = (short)LOWORD( lparam ), b = (short)HIWORD( lparam );
    wine_wm_window_t *ww;

    pthread_mutex_lock( &ride_mutex );
    for (int i = 0; i < ARRAY_SIZE(ride_table); i++)
    {
        if (ride_table[i].hwnd == hwnd) { slot = i; break; }
        if (slot < 0 && !ride_table[i].hwnd) slot = i;
    }
    if (slot >= 0)
    {
        wm_cmd_ride_t *cmd = &ride_table[slot].cmd;

        if (!wparam)
        {
            memset( &ride_table[slot], 0, sizeof(ride_table[slot]) );
            ride_table[slot].hwnd = hwnd;
            cmd->hwnd = (uint32_t)lparam;
        }
        else if (wparam == 1) { cmd->x = a; cmd->y = b; }
        else if (wparam < 2 + 2 * ARRAY_SIZE(cmd->hole))
        {
            if (wparam & 1) { cmd->hole[(wparam - 2) / 2].w = a; cmd->hole[(wparam - 2) / 2].h = b; }
            else { cmd->hole[(wparam - 2) / 2].x = a; cmd->hole[(wparam - 2) / 2].y = b; }
        }
        else if (wparam == 0x100)
        {
            cmd->holes = min( (uint32_t)lparam, (uint32_t)ARRAY_SIZE(cmd->hole) );
            complete = ride_table[slot].complete = 1;
        }
    }
    pthread_mutex_unlock( &ride_mutex );
    if (complete && (ww = find_wm_window( hwnd ))) ride_send( hwnd, wm_window_id_checked( ww, "ride" ) );
    return 0;
}

static void ride_forget( HWND hwnd )
{
    pthread_mutex_lock( &ride_mutex );
    for (int i = 0; i < ARRAY_SIZE(ride_table); i++)
        if (ride_table[i].hwnd == hwnd) memset( &ride_table[i], 0, sizeof(ride_table[i]) );
    pthread_mutex_unlock( &ride_mutex );
}

/* owner side: copy the rectangle another process painted into our window */
static LRESULT myos_window_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    static struct { unsigned int pid, serial; HWND hwnd; int shm_id; struct foreign_paint_header *shm; } cache;
    static pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    unsigned int pid = (unsigned int)wparam, serial = (unsigned int)((ULONGLONG)wparam >> 32);
    int x = (int)(lparam & 0xffff), y = (int)((lparam >> 16) & 0xffff);
    int w = (int)((lparam >> 32) & 0xffff), h = (int)((lparam >> 48) & 0xffff);
    int pictures = msg == WM_MYOS_FOREIGN_PAINT && (serial & FOREIGN_PICTURES);
    HDC dc;

    if (msg == WM_MYOS_FRAME_STATE)
    {
        wine_wm_window_t *ww = find_wm_window( hwnd );
        RECT rect, client = {0};
        UINT size_type = SIZE_RESTORED;

        if (!ww || !wm_window_owned_by_current_thread( ww, myos_driver_current_tid() )) return 0;
        /* Recalculate the local frame and client surface using the rectangle
         * already committed by win32srv. GetWindowRect on this thread can
         * still describe the surface from before the transition. */
        if ((NtUserGetWindowLongW( hwnd, GWL_STYLE ) & (WS_MINIMIZE | WS_MAXIMIZE)) == wparam &&
            myos_win32u_frame_rect( hwnd, &rect ))
            NtUserSetWindowPos( hwnd, 0, rect.left, rect.top, rect.right - rect.left,
                                rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE |
                                SWP_NOSENDCHANGING | SWP_STATECHANGED | SWP_FRAMECHANGED );
        ww = find_wm_window( hwnd );
        if (!ww) return 0;
        if (wparam & WS_MINIMIZE)
        {
            myos_show_window( hwnd, SW_MINIMIZE, NULL, 0 );
            size_type = SIZE_MINIMIZED;
        }
        else
        {
            if (wparam & WS_MAXIMIZE) size_type = SIZE_MAXIMIZED;
            send_wm_visibility_window( hwnd, ww, TRUE, FALSE, "frame_state" );
            ww = find_wm_window( hwnd );
            if (ww && get_raw_window_rect( hwnd, &rect ))
                send_wm_geometry_window( ww, rect.left, rect.top, rect.right - rect.left,
                                         rect.bottom - rect.top, TRUE );
            NtUserGetClientRect( hwnd, &client, NtUserGetDpiForWindow( hwnd ) );
        }
        NtUserMessageCall( hwnd, WM_SIZE, size_type, MAKELPARAM( client.right, client.bottom ),
                           0, NtUserSendMessage, FALSE );
        if (size_type != SIZE_MINIMIZED) send_whole_picture( hwnd );
        return 0;
    }
    if (msg == WM_MYOS_LAYER_ATTACH) return layer_attach( hwnd, wparam, lparam );
    if (msg == WM_MYOS_RIDE) return ride_message( hwnd, wparam, lparam );
    if (msg != WM_MYOS_FOREIGN_PAINT) return 0;

    serial &= ~FOREIGN_PICTURES;
    if (pictures && their_picture( hwnd, pid, serial, x, y, w, h )) return 0;
    pthread_mutex_lock( &cache_mutex );
    if (!cache.shm || cache.pid != pid || cache.serial != serial || cache.hwnd != hwnd)
    {
        char name[64];
        if (cache.shm) myos_shm_unmap( cache.shm_id );
        memset( &cache, 0, sizeof(cache) );
        foreign_shm_name( name, sizeof(name), pid, hwnd, serial );
        cache.shm_id = myos_shm_open( name );
        if (cache.shm_id >= 0) cache.shm = myos_shm_map( cache.shm_id );
        cache.pid = pid; cache.serial = serial; cache.hwnd = hwnd;
    }
    if (cache.shm && cache.shm->magic == FOREIGN_PAINT_MAGIC &&
        (size_t)myos_shm_get_size( cache.shm_id ) >= sizeof(*cache.shm) + (size_t)cache.shm->width * cache.shm->height * 4 &&
        w > 0 && h > 0 && x + w <= (int)cache.shm->width && y + h <= (int)cache.shm->height &&
        (dc = NtUserGetDCEx( hwnd, 0, DCX_CACHE | DCX_WINDOW | (pictures ? DCX_THEIR_PICTURES : 0) )))
    {
        /* a DIB that starts at row y of the shared pixels: the whole height is copied,
         * which keeps clear of StretchDIBits' rules for partial top-down sources */
        memset( info, 0, sizeof(*info) );
        info->bmiHeader.biSize        = sizeof(info->bmiHeader);
        info->bmiHeader.biWidth       = (int)cache.shm->width;
        info->bmiHeader.biHeight      = -h;
        info->bmiHeader.biPlanes      = 1;
        info->bmiHeader.biBitCount    = 32;
        info->bmiHeader.biCompression = BI_RGB;
        info->bmiHeader.biSizeImage   = cache.shm->width * (unsigned int)h * 4;
        NtGdiStretchDIBitsInternal( dc, x, y, w, h, x, 0, w, h,
                                    (unsigned int *)(cache.shm + 1) + (size_t)y * cache.shm->width,
                                    info, DIB_RGB_COLORS, SRCCOPY, sizeof(buffer), info->bmiHeader.biSizeImage, NULL );
        NtUserReleaseDC( hwnd, dc );
    }
    pthread_mutex_unlock( &cache_mutex );
    return 0;
}

/* A popup - or a dialog that draws its frame itself: no WS_POPUP, no title bar - without a picture of its own in the system
 * (WS_EX_NOREDIRECTIONBITMAP) that is glass all over: Chromium's bubbles, menus and dialogs.
 * Windows shows what the program presents together with what lies behind, and where it presents nothing, there is nothing.  The room for
 * the shadow around the bubble was light grey here, its corners black (Brave on the Latitude: only the part that is painted is presented). */
static BOOL composed_popup( HWND hwnd )
{
    LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );

    if (!(NtUserGetWindowLongW( hwnd, GWL_EXSTYLE ) & 0x00200000L /* WS_EX_NOREDIRECTIONBITMAP */)) return FALSE;
    if ((style & (WS_CHILD_ | WS_THICKFRAME_)) || (style & WS_CAPTION_) == WS_CAPTION_) return FALSE;
    return ((UINT_PTR)NtUserGetProp( hwnd, L"MyOSDwmGlass" ) >> 16 & 0x7fff) == 0x7fff;
}

/* A popup that is glass all over is empty until its program has painted it, and one sees what lies behind.  Firefox' menus were a black box for a moment. */
static BOOL starts_clear( HWND hwnd )
{
    LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );

    if (composed_popup( hwnd )) return TRUE;
    if (!(style & WS_POPUP_) || (style & (WS_CHILD_ | WS_THICKFRAME_)) || (style & WS_CAPTION_) == WS_CAPTION_) return FALSE;
    return ((UINT_PTR)NtUserGetProp( hwnd, L"MyOSDwmGlass" ) >> 16 & 0x7fff) == 0x7fff;
}

extern void *window_surface_get_color( struct window_surface *surface, BITMAPINFO *info );      /* dce.c */

static struct window_surface *create_myos_surface( HWND hwnd, const RECT *rect )
{
    int width  = rect->right  - rect->left;
    int height = rect->bottom - rect->top;
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    struct window_surface *ws;
    HBITMAP bitmap;

    if (width <= 0 || height <= 0) return NULL;

    memset( info, 0, sizeof(*info) );
    info->bmiHeader.biSize        = sizeof(info->bmiHeader);
    info->bmiHeader.biWidth       = width;
    info->bmiHeader.biHeight      = -height; /* top-down */
    info->bmiHeader.biPlanes      = 1;
    info->bmiHeader.biBitCount    = 32;
    info->bmiHeader.biSizeImage   = width * height * 4;
    info->bmiHeader.biCompression = BI_RGB;

    ws = window_surface_create( sizeof(struct myos_window_surface),
                                &myos_surface_funcs, hwnd, rect, info, 0 );
    if (!ws)
    {
        bitmap = NtGdiCreateBitmap( width, height, 1, 32, NULL );
        if (bitmap)
        {
            ws = window_surface_create( sizeof(struct myos_window_surface),
                                        &myos_surface_funcs, hwnd, rect, info, bitmap );
            DbgPrint("[DRV] create_myos_surface fallback hwnd=%p %dx%d bitmap=%p surface=%p\n",
                     hwnd, width, height, bitmap, ws);
        }
    }
    DbgPrint("[DRV] create_myos_surface hwnd=%p %dx%d → surface=%p\n", hwnd, width, height, ws);
    if (ws)
    {
        struct myos_window_surface *myos_surface = (struct myos_window_surface *)ws;
        get_raw_window_rect( hwnd, &myos_surface->window_rect );
        myos_surface->expects_host = should_create_wm_window( hwnd, rect );
        if (composed_popup( hwnd ))
        {
            void *bits = window_surface_get_color( ws, info );
            if (bits) memset( bits, 0, (size_t)width * height * 4 );
        }
    }
    return ws;
}

/* ========================================================================
 * Window management — WM-integrated
 * ======================================================================== */

static BOOL myos_create_window( HWND hwnd )
{
    BOOL wm_avail;
    BOOL expose;
    BOOL create;
    LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    LONG ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    char probe[192];

    /* WM window creation is deferred to CreateWindowSurface where we know the
     * actual rect. Still reject visible top-level windows early if there is no
     * active desktop/WM; otherwise Wine may create a valid HWND with no host. */
    wm_avail = wm_is_available();
    expose = should_expose_wm_window( hwnd, 0 );
    create = expose ? should_create_wm_window( hwnd, NULL ) : FALSE;
    snprintf( probe, sizeof(probe),
              "[WINPROBE] create hwnd=%p wm=%d expose=%d create=%d style=%08lx ex=%08lx\n",
              hwnd, wm_avail, expose, create, style, ex_style );
    myos_window_probe( probe );

    if (!wm_avail && expose && create)
    {
        DbgPrint("[DRV] refusing visible top-level window hwnd=%p: GUI/WM inactive\n", hwnd);
        wine_startup_log_event("myos_create_window refused gui inactive");
        return FALSE;
    }
    return TRUE;
}

/* MyOS (2026-12-21): the window manager works in physical pixels.  A window of a DPI-unaware program
 * (MYOS_DPI_SCALE_UNAWARE) keeps its rectangles at 96 DPI inside Wine; the host window takes them mapped to
 * the monitor's DPI (dce.c stretches the picture into a surface of that size). */
extern UINT set_thread_dpi_awareness_context( UINT context );
static BOOL get_raw_window_rect( HWND hwnd, RECT *rect )
{
    UINT raw = 0;
    get_win_monitor_dpi( hwnd, &raw );
    return get_window_rect( hwnd, rect, raw ? raw : NtUserGetDpiForWindow( hwnd ) );
}

static void get_host_rect_for_hwnd( HWND hwnd, const RECT *surface_rect, RECT *host_rect )
{
    *host_rect = *surface_rect;

#if WINE_USE_UNDECORATED_HOST
    if (!get_raw_window_rect( hwnd, host_rect ) ||
        host_rect->right <= host_rect->left || host_rect->bottom <= host_rect->top)
    {
        *host_rect = *surface_rect;
    }
#endif
}

/* Create a MyOS WM window for the given HWND with the specified rect */
static wine_wm_window_t *create_wm_window_for_hwnd( HWND hwnd, const RECT *rect )
{
    wm_cmd_create_t cmd;
    wm_reply_created_t reply;
    unsigned int msg_type;
    unsigned int sender;
    wine_wm_window_t *ww;
    char reply_name[32];
    int reply_qid;
    int rc;
    int w = rect->right - rect->left;
    int h = rect->bottom - rect->top;
    LONG ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    HWND owner_hwnd = NtUserGetWindowRelative( hwnd, GW_OWNER );
    HWND host_owner_hwnd = NULL;
    wine_wm_window_t *owner_ww = find_owner_wm_window( hwnd, &host_owner_hwnd );
    BOOL transient_popup = is_transient_popup_hwnd( hwnd );
    char logbuf[224];

    snprintf(logbuf, sizeof(logbuf),
             "create_wm_window enter hwnd=%p rect=(%d,%d)-(%d,%d)",
             hwnd, rect->left, rect->top, rect->right, rect->bottom);
    wine_startup_log_event(logbuf);

    reply_qid = create_temp_reply_queue( reply_name, sizeof(reply_name) );
    if (reply_qid < 0) {
        DbgPrint("[DRV] WM create: temp reply queue failed\n");
        wine_startup_log_event("create_wm_window temp reply queue failed");
        return NULL;
    }
    snprintf(logbuf, sizeof(logbuf), "create_wm_window temp reply_qid=%d", reply_qid);
    wine_startup_log_event(logbuf);

    /* Prepare CREATE_WINDOW command */
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_CREATE_WINDOW;
    cmd.hdr.window_id = 0;
    cmd.hdr.reply_qid = reply_qid;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    copy_window_title( hwnd, cmd.title, sizeof(cmd.title) );
    if (!cmd.title[0]) memcpy( cmd.title, "Wine Window", 12 );
    cmd.x = rect->left;
    cmd.y = rect->top;
    cmd.w = w;
    cmd.h = h;
    cmd.flags = WIN_FLAG_VISIBLE;
    cmd.owner_window_id = owner_ww ? wm_window_id_checked( owner_ww, "create_owner" ) : 0;
    cmd.after = win32srv_window_above( HandleToULong( hwnd ));
    if (transient_popup)
        cmd.flags |= WIN_FLAG_POPUP;
    else if (!owner_ww)
        cmd.flags |= WIN_FLAG_TASKBAR;
    if (ex_style & WS_EX_TOPMOST_)
        cmd.flags |= WIN_FLAG_TOPMOST;
    if (ex_style & WS_EX_NOACTIVATE_)
        cmd.flags |= WIN_FLAG_NOACTIVATE;
    if (starts_clear( hwnd ))
        cmd.flags |= WIN_FLAG_CLEAR;
#if !WINE_USE_UNDECORATED_HOST
    cmd.flags |= WIN_FLAG_DEFAULT_FLAGS;
#else
    {
        LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );

        /* Wine draws the non-client frame into the undecorated host surface.
         * Give the MyOS WM matching hit zones as a fallback for real mouse
         * input, then synchronize those host actions back into the Wine HWND. */
        if (!(style & WS_CHILD_) && !transient_popup)
        {
            if (style & WS_CAPTION_) cmd.flags |= WIN_FLAG_MOVABLE;
            if (style & WS_THICKFRAME_) cmd.flags |= WIN_FLAG_RESIZABLE;
            if ((style & WS_CAPTION_) == WS_CAPTION_ && (style & WS_THICKFRAME_)) cmd.flags |= WIN_FLAG_FRAMED;
            if (style & WS_SYSMENU_) cmd.flags |= WIN_FLAG_CLOSABLE;
            if (style & WS_MINIMIZEBOX_) cmd.flags |= WIN_FLAG_MINIMIZABLE;
            if (style & WS_MAXIMIZEBOX_) cmd.flags |= WIN_FLAG_MAXIMIZABLE;
        }
    }
#endif
    cmd.handler_mask = 0xFFFF;

    if (hwnd_is_combo_related( hwnd ))
    {
        char cls_name[64];
        LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
        WINE_COMBO_LOGF("wm_create send hwnd=%p class=%s style=0x%08lx ex=0x%08lx transient=%d owner=%p owner_wm=%u host=(%d,%d)-(%d,%d) size=%dx%d flags=0x%x",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        style,
                        ex_style,
                        transient_popup,
                        owner_hwnd,
                        cmd.owner_window_id,
                        rect->left, rect->top, rect->right, rect->bottom,
                        w, h,
                        cmd.flags);
    }

    snprintf(logbuf, sizeof(logbuf),
             "create_wm_window owner hwnd=%p direct=%p host=%p owner_wm=%u flags=0x%x",
             hwnd, owner_hwnd, host_owner_hwnd, cmd.owner_window_id, cmd.flags);
    wine_startup_log_event(logbuf);

    rc = myos_msgq_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
    if (rc < 0) {
        DbgPrint("[DRV] WM create: send failed rc=%d\n", rc);
        myos_msgq_close( reply_qid );
        snprintf(logbuf, sizeof(logbuf), "create_wm_window send failed rc=%d", rc);
        wine_startup_log_event(logbuf);
        return NULL;
    }
    snprintf(logbuf, sizeof(logbuf), "create_wm_window send done rc=%d reply_qid=%d", rc, reply_qid);
    wine_startup_log_event(logbuf);

    DbgPrint("[DRV] WM create send hwnd=%p owner=%p host_owner=%p owner_wm=%u host_rect=(%d,%d)-(%d,%d) flags=0x%x reply_qid=%d\n",
             hwnd, owner_hwnd, host_owner_hwnd, cmd.owner_window_id,
             rect->left, rect->top, rect->right, rect->bottom,
             cmd.flags, reply_qid);

    memset( &reply, 0, sizeof(reply) );
    wine_startup_log_event("create_wm_window waiting for WM_REPLY_WINDOW_CREATED");
    rc = myos_msgq_recv( reply_qid, WM_REPLY_WINDOW_CREATED, &reply, sizeof(reply), &msg_type, &sender );
    myos_msgq_close( reply_qid );
    if (rc < 0 || reply.reply_type != WM_REPLY_WINDOW_CREATED || reply.window_id == 0) {
        DbgPrint("[DRV] WM create: reply failed rc=%d type=%u wid=%u\n", rc, reply.reply_type, reply.window_id);
        snprintf(logbuf, sizeof(logbuf), "create_wm_window reply failed rc=%d type=%u wid=%u",
                 rc, reply.reply_type, reply.window_id);
        wine_startup_log_event(logbuf);
        return NULL;
    }
    if (!reply.canvas_addr || !reply.canvas_w || !reply.canvas_h || reply.event_qid < 0) {
        DbgPrint("[DRV] WM create: incomplete reply wid=%u canvas=%p %ux%u evq=%d\n",
                 reply.window_id, (void *)(uintptr_t)reply.canvas_addr,
                 reply.canvas_w, reply.canvas_h, reply.event_qid);
        return NULL;
    }
    snprintf(logbuf, sizeof(logbuf), "create_wm_window reply ok wid=%u canvas=%ux%u",
             reply.window_id, reply.canvas_w, reply.canvas_h);
    wine_startup_log_event(logbuf);

    myos_register_window( reply.window_id );

    ww = alloc_wm_window( hwnd );
    if (!ww) {
        wine_startup_log_event("create_wm_window alloc_wm_window failed");
        return NULL;
    }

    ww->wm_window_id = reply.window_id;
    ww->wm_window_id_shadow = reply.window_id;
    ww->magic = WINE_WM_WINDOW_MAGIC;
    ww->wm_event_qid = reply.event_qid;
    ww->canvas = (uint32_t *)(uintptr_t)reply.canvas_addr;
    ww->canvas_w = reply.canvas_w;
    ww->canvas_h = reply.canvas_h;
    ww->client_x = reply.client_x;
    ww->client_y = reply.client_y;
    ww->client_w = reply.client_w;
    ww->client_h = reply.client_h;
    ww->window_x = rect->left;
    ww->window_y = rect->top;
    ww->window_w = rect->right - rect->left;
    ww->window_h = rect->bottom - rect->top;
    ww->host_x = ww->window_x;
    ww->host_y = ww->window_y;
    ww->host_w = ww->window_w;
    ww->host_h = ww->window_h;
    ww->force_full_flush = 1;
    ww->topmost = (cmd.flags & WIN_FLAG_TOPMOST) != 0;
    if (cmd.flags & WIN_FLAG_CLEAR)
    {
        ww->starts_clear = 1;
        ww->alpha_sent_plus1 = 1 + 1;       /* the window manager knows */
    }
    ww->style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    ww->log_dialog = dialog_probe_hwnd( hwnd );
    ww->host_minimized = (ww->style & WS_MINIMIZE) != 0;
    ww->host_restore_pending = ww->host_minimized;
    {
        wm_cmd_geometry_t host = {0};

        host.hdr.cmd = WM_CMD_HOST_HWND;
        host.hdr.window_id = reply.window_id;
        host.hdr.reply_qid = -1;
        host.hdr.sender_pid = (uint32_t)wm_client_pid;
        host.x = (int)(UINT_PTR)hwnd;
        myos_msgq_send( wm_cmd_qid, 1, &host, sizeof(host) );
    }
    ride_send( hwnd, reply.window_id );

    DbgPrint("[DRV] WM window hwnd=%p → wm_id=%u canvas=%p %ux%u client=(%d,%d,%d,%d) evq=%d\n",
             hwnd, ww->wm_window_id, ww->canvas, ww->canvas_w, ww->canvas_h,
             ww->client_x, ww->client_y, ww->client_w, ww->client_h,
             ww->wm_event_qid);

    if (hwnd == NtUserGetForegroundWindow()) focus_wm_window_now( hwnd );   /* (activated already; one that is only shown does not take the keyboard) */
    snprintf(logbuf, sizeof(logbuf), "create_wm_window done hwnd=%p wm_id=%u", hwnd, ww->wm_window_id);
    wine_startup_log_event(logbuf);
    return ww;
}

static void myos_destroy_window( HWND hwnd )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    layer_child_changed( hwnd, TRUE, TRUE );
    ride_forget( hwnd );
    if (!ww) return;

    if (hwnd_is_combo_related( hwnd ))
    {
        char cls_name[64];
        WINE_COMBO_LOGF("destroy hwnd=%p class=%s wm_id=%u",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        ww->wm_window_id);
    }

    if (wine_edge_cursor_hwnd == hwnd || wine_edge_cursor_lock_hwnd == hwnd)
    {
        wine_edge_cursor_type = -1;
        wine_edge_cursor_locked = 0;
        wine_edge_cursor_hwnd = NULL;
        wine_edge_cursor_lock_hwnd = NULL;
        apply_wine_cursor_type();
    }

    /* no copy into the canvas may be running when the WM frees it (see myos_surface_copy_rect):
     * new copies are turned away from here on, running ones get up to 200 ms to finish */
    ww->dying = 1;
    {
        int spins;
        for (spins = 0; ww->canvas_users > 0 && spins < 200; spins++) NtDelayExecution( FALSE, &(LARGE_INTEGER){ .QuadPart = -10000 } );
    }

    their_end( ww );

    if (wm_cmd_qid >= 0) {
        wm_cmd_header_t cmd;
        cmd.cmd = WM_CMD_DESTROY_WINDOW;
        cmd.window_id = wm_window_id_checked( ww, "destroy" );
        cmd.reply_qid = -1;
        cmd.sender_pid = (uint32_t)wm_client_pid;
        myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
    }

    myos_unregister_window( wm_window_id_checked( ww, "unregister" ) );
    free_wm_window( hwnd );

    DbgPrint("[DRV] DestroyWindow hwnd=%p\n", hwnd);
}

static HWND keyboard_told;       /* it is being activated because the window manager said so: it need not be asked for the keyboard */

/* 1 the window has the keyboard, 0 it lost it to a MyOS program (or nobody has it), 2 to another Windows program, -1 not a window of ours */
int myos_driver_keyboard_state( HWND hwnd )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );

    return ww ? ww->keyboard : -1;
}

void myos_driver_keyboard_told( HWND hwnd )
{
    keyboard_told = hwnd;
}

BOOL myos_driver_is_normal_window( HWND hwnd )
{
    return should_focus_wm_window( hwnd, SW_SHOW );
}

static void myos_activate_window( HWND hwnd, HWND prev )
{
    (void)prev;
    if (hwnd && hwnd == keyboard_told) return;
    /* Whatever kind of window it is: the program brought it to the front.  Until 2026-12-26 a frameless one did not get the keyboard here, and Dropbox'
     * window, which shall go away when something else is clicked, never heard that it had lost it. */
    if (hwnd && !(NtUserGetWindowLongW( hwnd, GWL_STYLE ) & WS_CHILD_)) focus_wm_window_now( hwnd );
}

static void myos_set_desktop_window( HWND hwnd )
{
    desktop_hwnd = hwnd;
    /* The WM connection is opened lazily by the first real window path.  Some
     * Wine setup paths call SetDesktopWindow before the thread is ready to
     * service messages; connecting there can hold wm_init_in_progress and
     * block later surface creation. */
}

static BOOL myos_create_window_surface( HWND hwnd, BOOL create_layered,
                                         const RECT *surface_rect,
                                         struct window_surface **surface )
{
    struct window_surface *previous;
    RECT host_rect;
    wine_wm_window_t *ww;
    char logbuf[224];
    char probe[224];
    BOOL combo_related = hwnd_is_combo_related( hwnd );
    BOOL created_host = FALSE;
    BOOL wm_avail;
    BOOL expose = FALSE;
    BOOL should_create = FALSE;
    BOOL defer_host_geometry = FALSE;
    int deferred_x = 0, deferred_y = 0, deferred_w = 0, deferred_h = 0;

    previous = surface ? *surface : NULL;

    DbgPrint("[DRV] CreateWindowSurface hwnd=%p rect=(%d,%d)-(%d,%d)\n",
             hwnd, surface_rect->left, surface_rect->top,
             surface_rect->right, surface_rect->bottom);
    snprintf( probe, sizeof(probe),
              "[WINPROBE] surface hwnd=%p rect=(%d,%d)-(%d,%d) surf=%p wm_try=%d\n",
              hwnd, surface_rect->left, surface_rect->top,
              surface_rect->right, surface_rect->bottom,
              surface ? *surface : NULL, wm_init_attempted );
    myos_window_probe( probe );
    snprintf(logbuf, sizeof(logbuf), "CreateWindowSurface enter hwnd=%p rect=(%d,%d)-(%d,%d)",
             hwnd, surface_rect->left, surface_rect->top,
             surface_rect->right, surface_rect->bottom);
    wine_startup_log_event(logbuf);
    dialog_probe_log_state( hwnd, "CreateWindowSurface_enter", surface_rect, NULL, NULL );

    if (combo_related)
    {
        char cls_name[64];
        LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
        LONG ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
        WINE_COMBO_LOGF("surface enter hwnd=%p class=%s style=0x%08lx ex=0x%08lx surface=(%d,%d)-(%d,%d) create_layered=%d prev_surface=%p",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        style,
                        ex_style,
                        surface_rect->left, surface_rect->top,
                        surface_rect->right, surface_rect->bottom,
                        create_layered,
                        surface ? *surface : NULL);
    }

    /* Create WM window on first surface creation (deferred from pCreateWindow) */
    ww = find_wm_window( hwnd );
    wm_avail = wm_is_available();
    if (wm_avail && !ww)
    {
        expose = should_expose_wm_window( hwnd, 0 );
        should_create = expose ? should_create_wm_window( hwnd, surface_rect ) : FALSE;
    }
    if (wm_avail && !ww && expose && should_create)
    {
        get_host_rect_for_hwnd( hwnd, surface_rect, &host_rect );
        DbgPrint("[DRV] CreateWindowSurface creating host hwnd=%p surface_rect=(%d,%d)-(%d,%d) host_rect=(%d,%d)-(%d,%d)\n",
                 hwnd,
                 surface_rect->left, surface_rect->top, surface_rect->right, surface_rect->bottom,
                 host_rect.left, host_rect.top, host_rect.right, host_rect.bottom);
        snprintf(logbuf, sizeof(logbuf), "CreateWindowSurface creating host hwnd=%p host=(%d,%d)-(%d,%d)",
                 hwnd, host_rect.left, host_rect.top, host_rect.right, host_rect.bottom);
        wine_startup_log_event(logbuf);
        create_wm_window_for_hwnd( hwnd, &host_rect );
        ww = find_wm_window( hwnd );
        created_host = !!ww;
        if (combo_related)
        {
            char cls_name[64];
            WINE_COMBO_LOGF("surface host_created hwnd=%p class=%s ww=%p host=(%d,%d)-(%d,%d)",
                            hwnd,
                            hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                            ww,
                            host_rect.left, host_rect.top,
                            host_rect.right, host_rect.bottom);
        }
        DbgPrint("[DRV] CreateWindowSurface post-create hwnd=%p ww=%p\n", hwnd, ww);
        snprintf(logbuf, sizeof(logbuf), "CreateWindowSurface host create done hwnd=%p ww=%p", hwnd, ww);
        wine_startup_log_event(logbuf);
        dialog_probe_log_state( hwnd, "CreateWindowSurface_host_created",
                                surface_rect, &host_rect, "host" );
    }
    else if (ww) {
        /* Wine calls CreateWindowSurface before WindowPosChanged while sizing.
         * Keep the latest geometry here, but pace host resize while the mouse is
         * held so we don't reallocate the WM canvas for every intermediate pixel. */
        RECT cur_host;
        get_host_rect_for_hwnd( hwnd, surface_rect, &cur_host );
        int new_x = cur_host.left;
        int new_y = cur_host.top;
        int new_w = cur_host.right - cur_host.left;
        int new_h = cur_host.bottom - cur_host.top;
        if (new_x != ww->window_x || new_y != ww->window_y ||
            new_w != ww->window_w || new_h != ww->window_h) {
            BOOL same_surface = previous && previous->funcs == &myos_surface_funcs &&
                                EqualRect( &previous->rect, surface_rect );

            if (!same_surface)
            {
                defer_host_geometry = TRUE;
                deferred_x = new_x;
                deferred_y = new_y;
                deferred_w = new_w;
                deferred_h = new_h;
                DbgPrint("[DRV] CreateWindowSurface deferred host geometry hwnd=%p %dx%d until surface allocation succeeds\n",
                         hwnd, new_w, new_h);
                snprintf(logbuf, sizeof(logbuf),
                         "CreateWindowSurface deferred host hwnd=%p %dx%d",
                         hwnd, new_w, new_h);
                wine_startup_log_event(logbuf);
                dialog_probe_log_state( hwnd, "CreateWindowSurface_defer_host",
                                        surface_rect, &cur_host, "host" );
            }
            else
            {
                uint32_t checked_id;
                ww->window_x = new_x;
                ww->window_y = new_y;
                ww->window_w = new_w;
                ww->window_h = new_h;
                queue_or_send_wm_geometry( ww, new_x, new_y, new_w, new_h, FALSE );
                ww = find_wm_window( hwnd );
                checked_id = wm_window_id_checked( ww, "surface_geometry" );
                if (combo_related)
                {
                    char cls_name[64];
                    WINE_COMBO_LOGF("surface geometry hwnd=%p class=%s wm_id=%u host=(%d,%d %dx%d) old=(%d,%d %dx%d)",
                                    hwnd,
                                    hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                                    checked_id,
                                    new_x, new_y, new_w, new_h,
                                    ww ? ww->host_x : 0,
                                    ww ? ww->host_y : 0,
                                    ww ? ww->host_w : 0,
                                    ww ? ww->host_h : 0);
                }
                DbgPrint("[DRV] CreateWindowSurface QUEUED host hwnd=%p wm_id=%u %dx%d canvas=%p %ux%u\n",
                          hwnd, checked_id, new_w, new_h,
                          ww ? ww->canvas : NULL,
                          ww ? ww->canvas_w : 0,
                          ww ? ww->canvas_h : 0);
                snprintf(logbuf, sizeof(logbuf), "CreateWindowSurface queued host hwnd=%p wm_id=%u %dx%d",
                          hwnd, checked_id, new_w, new_h);
                wine_startup_log_event(logbuf);
                dialog_probe_log_state( hwnd, "CreateWindowSurface_queue_host",
                                        surface_rect, &cur_host, "host" );
            }
        } else {
            uint32_t checked_id = wm_window_id_checked( ww, "surface_reuse" );
            DbgPrint("[DRV] CreateWindowSurface reusing host hwnd=%p wm_id=%u canvas=%p %ux%u client=(%d,%d,%d,%d)\n",
                     hwnd, checked_id, ww->canvas, ww->canvas_w, ww->canvas_h,
                     ww->client_x, ww->client_y, ww->client_w, ww->client_h);
            snprintf(logbuf, sizeof(logbuf), "CreateWindowSurface reusing host hwnd=%p wm_id=%u",
                     hwnd, checked_id);
            wine_startup_log_event(logbuf);
            dialog_probe_log_state( hwnd, "CreateWindowSurface_reuse_host",
                                    surface_rect, &cur_host, "host" );
        }
    }
    else if (!wm_avail) {
        DbgPrint("[DRV] CreateWindowSurface hwnd=%p: WM unavailable, no surface\n", hwnd);
        wine_startup_log_event("CreateWindowSurface WM unavailable no surface");
        if (combo_related)
        {
            char cls_name[64];
            WINE_COMBO_LOGF("surface no_wm hwnd=%p class=%s",
                            hwnd,
                            hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ));
        }
        if (*surface) window_surface_release( *surface );
        *surface = NULL;
        return TRUE;
    }

    if (previous && previous->funcs == &myos_surface_funcs &&
        EqualRect( &previous->rect, surface_rect )) {
        if (created_host)
        {
            if (ww) ww->force_full_flush = 1;
            mark_myos_surface_full_dirty( previous, "CreateWindowSurface host created with previous surface" );
            window_surface_flush( previous );
        }
        wine_startup_log_event("CreateWindowSurface previous surface reused");
        return TRUE;
    }

    {
        struct window_surface *new_surface = create_myos_surface( hwnd, surface_rect );
        if (ww) ww->composed = composed_popup( hwnd );
        if (!new_surface)
        {
            DbgPrint("[DRV] CreateWindowSurface allocation failed hwnd=%p rect=(%d,%d)-(%d,%d), keeping previous=%p\n",
                     hwnd, surface_rect->left, surface_rect->top,
                     surface_rect->right, surface_rect->bottom, previous);
            snprintf(logbuf, sizeof(logbuf),
                     "CreateWindowSurface alloc failed keeping previous=%p", previous);
            wine_startup_log_event(logbuf);
            if (!previous && created_host)
            {
                wine_startup_log_event("CreateWindowSurface alloc failed destroying new host");
                myos_destroy_window( hwnd );
            }
            return TRUE;
        }

        if (previous) window_surface_release( previous );
        *surface = new_surface;

        if (ww && (created_host || defer_host_geometry || previous))
        {
            ww->force_full_flush = 1;
            ww->pending_surface_redraw = 1;
            mark_myos_surface_full_dirty( new_surface,
                                          defer_host_geometry ?
                                          "CreateWindowSurface deferred replacement surface" :
                                          "CreateWindowSurface replacement surface" );
        }

        if (defer_host_geometry && ww)
        {
            uint32_t checked_id;
            ww = find_wm_window( hwnd );
            if (!ww) return TRUE;
            ww->window_x = deferred_x;
            ww->window_y = deferred_y;
            ww->window_w = deferred_w;
            ww->window_h = deferred_h;
            queue_or_send_wm_geometry( ww, deferred_x, deferred_y,
                                       deferred_w, deferred_h, TRUE );
            ww = find_wm_window( hwnd );
            checked_id = wm_window_id_checked( ww, "surface_geometry_deferred" );
            DbgPrint("[DRV] CreateWindowSurface applied deferred host hwnd=%p wm_id=%u %dx%d canvas=%p %ux%u\n",
                      hwnd, checked_id, deferred_w, deferred_h,
                      ww ? ww->canvas : NULL,
                      ww ? ww->canvas_w : 0,
                      ww ? ww->canvas_h : 0);
            snprintf(logbuf, sizeof(logbuf),
                      "CreateWindowSurface applied host hwnd=%p wm_id=%u %dx%d",
                     hwnd, checked_id, deferred_w, deferred_h);
            wine_startup_log_event(logbuf);
            {
                RECT applied_rect;
                applied_rect.left = deferred_x;
                applied_rect.top = deferred_y;
                applied_rect.right = deferred_x + deferred_w;
                applied_rect.bottom = deferred_y + deferred_h;
                dialog_probe_log_state( hwnd, "CreateWindowSurface_applied_host",
                                        surface_rect, &applied_rect, "host" );
            }
        }

    }
    if (combo_related)
    {
        char cls_name[64];
        WINE_COMBO_LOGF("surface leave hwnd=%p class=%s surface=%p ww=%p",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        *surface,
                        find_wm_window( hwnd ));
    }
    snprintf(logbuf, sizeof(logbuf), "CreateWindowSurface leave surface=%p", *surface);
    wine_startup_log_event(logbuf);
    return TRUE;
}

static void myos_window_pos_changed( HWND hwnd, HWND insert_after, HWND owner_hwnd,
                                      UINT swp_flags, const struct window_rects *rects,
                                      struct window_surface *surface )
{
    wine_wm_window_t *ww;
    DWORD style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
    LONG ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
    BOOL combo_related = hwnd_is_combo_related( hwnd );
    BOOL created_host = FALSE;
    char probe[256];

    layer_child_changed( hwnd, !!(swp_flags & SWP_HIDEWINDOW), FALSE );
    MYOS_HOTPATH_DBG("[DRV] WindowPosChanged hwnd=%p swp=0x%x win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) surface=%p\n",
                     hwnd, swp_flags,
                     rects->window.left, rects->window.top, rects->window.right, rects->window.bottom,
                     rects->client.left, rects->client.top, rects->client.right, rects->client.bottom,
                     surface);
    if (dialog_probe_hwnd( hwnd ) && dialog_probe_log_left > 0)
    {
        char logbuf[320];
        const RECT *surface_rect = surface ? &surface->rect : NULL;
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_pos_changed_enter hwnd=%p swp=0x%x show=%d hide=%d noact=%d nomove=%d nosize=%d req_win=(%d,%d)-(%d,%d) req_client=(%d,%d)-(%d,%d) visible=(%d,%d)-(%d,%d) surf=(%d,%d)-(%d,%d)",
                 hwnd, swp_flags,
                 !!(swp_flags & SWP_SHOWWINDOW),
                 !!(swp_flags & SWP_HIDEWINDOW),
                 !!(swp_flags & SWP_NOACTIVATE),
                 !!(swp_flags & SWP_NOMOVE),
                 !!(swp_flags & SWP_NOSIZE),
                 rects->window.left, rects->window.top,
                 rects->window.right, rects->window.bottom,
                 rects->client.left, rects->client.top,
                 rects->client.right, rects->client.bottom,
                 rects->visible.left, rects->visible.top,
                 rects->visible.right, rects->visible.bottom,
                 surface_rect ? surface_rect->left : 0,
                 surface_rect ? surface_rect->top : 0,
                 surface_rect ? surface_rect->right : 0,
                 surface_rect ? surface_rect->bottom : 0);
        wine_startup_log_event(logbuf);
        dialog_probe_log_state( hwnd, "WindowPosChanged_enter", surface_rect,
                                &rects->window, "req_win" );
    }

    if (combo_related)
    {
        char cls_name[64];
        WINE_COMBO_LOGF("pos_changed enter hwnd=%p class=%s style=0x%08lx ex=0x%08lx swp=0x%x show=%d hide=%d noactivate=%d nomove=%d nosize=%d win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) visible=(%d,%d)-(%d,%d) surface=%p",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        (LONG)style,
                        ex_style,
                        swp_flags,
                        !!(swp_flags & SWP_SHOWWINDOW),
                        !!(swp_flags & SWP_HIDEWINDOW),
                        !!(swp_flags & SWP_NOACTIVATE),
                        !!(swp_flags & SWP_NOMOVE),
                        !!(swp_flags & SWP_NOSIZE),
                        rects->window.left, rects->window.top,
                        rects->window.right, rects->window.bottom,
                        rects->client.left, rects->client.top,
                        rects->client.right, rects->client.bottom,
                        rects->visible.left, rects->visible.top,
                        rects->visible.right, rects->visible.bottom,
                        surface);
    }

    ww = find_wm_window( hwnd );
    if (!ww)
    {
        BOOL wm_avail = wm_is_available();
        BOOL expose = should_expose_wm_window( hwnd, swp_flags );
        BOOL create = expose ? should_create_wm_window( hwnd, &rects->window ) : FALSE;
        snprintf( probe, sizeof(probe),
                  "[WINPROBE] pos hwnd=%p wm=%d expose=%d create=%d swp=%08x style=%08lx ex=%08lx rect=(%d,%d)-(%d,%d) surface=%p\n",
                  hwnd, wm_avail, expose, create, swp_flags,
                  (LONG)style, ex_style,
                  rects->window.left, rects->window.top,
                  rects->window.right, rects->window.bottom,
                  surface );
        myos_window_probe( probe );

        if (wm_avail && expose && create)
        {
            RECT host_rect;
            get_host_rect_for_hwnd( hwnd, &rects->window, &host_rect );
            ww = create_wm_window_for_hwnd( hwnd, &host_rect );
            created_host = !!ww;
            dialog_probe_log_state( hwnd, "WindowPosChanged_host_created",
                                    surface ? &surface->rect : NULL,
                                    &host_rect, "host" );
        }
    }

    if (!ww || wm_cmd_qid < 0) {
        if (combo_related)
        {
            char cls_name[64];
            WINE_COMBO_LOGF("pos_changed no_host hwnd=%p class=%s ww=%p wm_cmd_qid=%d",
                            hwnd,
                            hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                            ww,
                            wm_cmd_qid);
        }
        MYOS_HOTPATH_DBG("[DRV] WindowPosChanged hwnd=%p: no host mapping ww=%p wm_cmd_qid=%d\n",
                         hwnd, ww, wm_cmd_qid);
        return;
    }

    ww->style = style;
    {
        int ghost = (ex_style & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) == (WS_EX_LAYERED | WS_EX_TRANSPARENT);
        if (ghost != ww->ghost) { ww->ghost = ghost; report_alpha_to_wm( ww, ww->layered_active ); }
    }
    ww->log_dialog = dialog_probe_hwnd( hwnd );
    report_nc_top_to_wm( ww, rects );
    send_frame_state( ww );

    if (created_host)
    {
        ww->force_full_flush = 1;
        ww->pending_surface_redraw = 0;
        mark_myos_surface_full_dirty( surface, "WindowPosChanged host created" );
        if (surface && surface->funcs == &myos_surface_funcs)
        {
            char logbuf[160];

            refresh_wm_canvas_info( ww );
            ww->force_full_flush = 1;
            mark_myos_surface_full_dirty( surface, "WindowPosChanged host created flush" );
            snprintf(logbuf, sizeof(logbuf),
                     "WindowPosChanged flush created host hwnd=%p wm_id=%u",
                     hwnd, wm_window_id_checked( ww, "pos_changed_created_flush" ));
            wine_startup_log_event(logbuf);
            window_surface_flush( surface );
        }
    }
    else if (ww->pending_surface_redraw && surface && surface->funcs == &myos_surface_funcs)
    {
        char logbuf[160];

        ww->pending_surface_redraw = 0;
        flush_pending_wm_move( ww, TRUE );
        refresh_wm_canvas_info( ww );
        ww->force_full_flush = 1;
        snprintf(logbuf, sizeof(logbuf),
                 "WindowPosChanged redraw replacement surface hwnd=%p wm_id=%u",
                 hwnd, wm_window_id_checked( ww, "pos_changed_redraw_surface" ));
        wine_startup_log_event(logbuf);

        /* CreateWindowSurface can run before Wine registers the replacement
         * surface on the HWND. Flush once here, after registration, so the WM
         * canvas does not keep the old/empty dialog contents. */
        ww->force_full_flush = 1;
        mark_myos_surface_full_dirty( surface, "WindowPosChanged replacement surface" );
        window_surface_flush( surface );
    }

    send_wm_topmost_window( ww, (ex_style & WS_EX_TOPMOST_) != 0 );
    /* (its place among the others: WIN32SRV tells the window manager, win32srv.c window_zorder_tell) */

    if (swp_flags & SWP_HIDEWINDOW)
    {
        send_wm_visibility_window( hwnd, ww, FALSE, FALSE, "pos_changed" );
        return;
    }

    if (swp_flags & SWP_SHOWWINDOW)
        send_wm_visibility_window( hwnd, ww, TRUE, !(swp_flags & SWP_NOACTIVATE),
                                   "pos_changed" );

    if (style & WS_MINIMIZE) {
        wm_cmd_header_t hdr;
        ww->host_minimized = 1;
        ww->host_restore_pending = 1;
        memset( &hdr, 0, sizeof(hdr) );
        hdr.cmd = WM_CMD_MINIMIZE_WINDOW;
        hdr.window_id = wm_window_id_checked( ww, "minimize_pos" );
        hdr.reply_qid = -1;
        hdr.sender_pid = (uint32_t)wm_client_pid;
        myos_msgq_try_send( wm_cmd_qid, 1, &hdr, sizeof(hdr) );
        return;
    }

    if ((ww->host_minimized || ww->host_restore_pending) && (style & WS_VISIBLE))
    {
        send_wm_visibility_window( hwnd, ww, TRUE, FALSE, "pos_changed_restore" );
        ww = find_wm_window( hwnd );
        if (!is_live_wm_window_ptr( ww, "pos_changed_restore" )) return;
    }

    {
        int new_x = rects->window.left;
        int new_y = rects->window.top;
        int new_w = rects->window.right - rects->window.left;
        int new_h = rects->window.bottom - rects->window.top;
        int pos_changed = (new_x != ww->window_x || new_y != ww->window_y);
        int size_changed = (new_w != ww->window_w || new_h != ww->window_h);

        ww->window_x = new_x;
        ww->window_y = new_y;
        ww->window_w = new_w;
        ww->window_h = new_h;

        if ((!(swp_flags & SWP_NOMOVE) && pos_changed) ||
            (!(swp_flags & SWP_NOSIZE) && size_changed))
        {
            if (!ww->host_sync_depth) ww->on_part = FALSE;              /* the program itself has moved it */
            if (combo_related)
            {
                char cls_name[64];
                WINE_COMBO_LOGF("pos_changed queue_geom hwnd=%p class=%s wm_id=%u pos_changed=%d size_changed=%d send=(%d,%d %dx%d) host_before=(%d,%d %dx%d)",
                                hwnd,
                                hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                                ww->wm_window_id,
                                pos_changed,
                                size_changed,
                                (!(swp_flags & SWP_NOMOVE) && pos_changed) ? new_x : ww->host_x,
                                (!(swp_flags & SWP_NOMOVE) && pos_changed) ? new_y : ww->host_y,
                                (!(swp_flags & SWP_NOSIZE) && size_changed) ? new_w : ww->host_w,
                                (!(swp_flags & SWP_NOSIZE) && size_changed) ? new_h : ww->host_h,
                                ww->host_x, ww->host_y, ww->host_w, ww->host_h);
            }
            queue_or_send_wm_geometry(
                ww,
                (!(swp_flags & SWP_NOMOVE) && pos_changed) ? new_x : ww->host_x,
                (!(swp_flags & SWP_NOMOVE) && pos_changed) ? new_y : ww->host_y,
                (!(swp_flags & SWP_NOSIZE) && size_changed) ? new_w : ww->host_w,
                (!(swp_flags & SWP_NOSIZE) && size_changed) ? new_h : ww->host_h,
                FALSE );
        }
    }
}

static UINT myos_show_window( HWND hwnd, INT cmd, RECT *rect, UINT swp )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    if (hwnd_is_combo_related( hwnd ))
    {
        char cls_name[64];
        LONG style = NtUserGetWindowLongW( hwnd, GWL_STYLE );
        LONG ex_style = NtUserGetWindowLongW( hwnd, GWL_EXSTYLE );
        WINE_COMBO_LOGF("show_window hwnd=%p class=%s cmd=%d swp=0x%x style=0x%08lx ex=0x%08lx rect=(%d,%d)-(%d,%d) ww=%p",
                        hwnd,
                        hwnd_debug_class_name( hwnd, cls_name, sizeof(cls_name) ),
                        cmd,
                        swp,
                        style,
                        ex_style,
                        rect ? rect->left : 0, rect ? rect->top : 0,
                        rect ? rect->right : 0, rect ? rect->bottom : 0,
                        ww);
    }
    if (ww && wm_cmd_qid >= 0) {
        wm_cmd_header_t hdr;
        int minimize = (cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED ||
                        cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE);
        int hide = (cmd == SW_HIDE);
        int show = (swp & SWP_SHOWWINDOW) != 0;
        if (minimize) {
            ww->host_minimized = 1;
            ww->host_restore_pending = 1;
            memset( &hdr, 0, sizeof(hdr) );
            hdr.cmd = WM_CMD_MINIMIZE_WINDOW;
            hdr.window_id = wm_window_id_checked( ww, "minimize_show" );
            hdr.reply_qid = -1;
            hdr.sender_pid = (uint32_t)wm_client_pid;
            myos_msgq_try_send( wm_cmd_qid, 1, &hdr, sizeof(hdr) );
        }
        else if (hide || show)
            send_wm_visibility_window( hwnd, ww, !hide,
                                       show && show_cmd_activates_window( cmd ),
                                       "show_window" );
    }
    return swp;
}

static BOOL myos_window_pos_changing( HWND hwnd, UINT swp_flags, BOOL shaped,
                                       const struct window_rects *rects )
{
    return TRUE;
}

static void myos_set_window_text( HWND hwnd, LPCWSTR text )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    if (!ww || wm_cmd_qid < 0) return;

    wm_cmd_set_title_t cmd;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_TITLE;
    cmd.hdr.window_id = wm_window_id_checked( ww, "set_title" );
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;

    if (text) title_utf8( text, 64, cmd.title, sizeof(cmd.title) );

    myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

/* ========================================================================
 * Cursor / Input
 * ======================================================================== */

static BOOL myos_set_cursor_pos( INT x, INT y );
static BOOL myos_clip_cursor( const RECT *clip, BOOL reset );
int myos_driver_pointer_moved_on( int *x, int *y );

static BOOL myos_get_cursor_pos( LPPOINT pt )
{
    int x, y;

    if (myos_driver_pointer_moved_on( &x, &y ) || myos_win32u_get_cursor_pos_fast( &x, &y )) {
        pt->x = x;
        pt->y = y;
        return TRUE;
    }
    pt->x = 0;
    pt->y = 0;
    return TRUE;
}

/* ---- the pointer over this program's windows ----
 * Windows' own cursors are shapes of the window manager (sharp at every interface scale); any other cursor goes to it as a
 * picture.  It keeps both per program and shows them over the program's windows only. */
extern int myos_win32u_cursor_type_from_handle( HCURSOR cursor );
extern BOOL myos_win32u_cursor_picture( HCURSOR cursor, UINT *px, int max, int *w, int *h, int *hx, int *hy );
static HCURSOR cursor_now, cursor_sent;         /* the program's cursor; the one whose picture the window manager has */
static LONG cursor_count;                       /* ShowCursor: below zero it is hidden */

static BOOL send_cursor_picture( HCURSOR cursor )
{
    wm_cmd_cursor_image_t *cmd = malloc( sizeof(*cmd) );
    UINT *px = malloc( WM_CURSOR_MAX * WM_CURSOR_MAX * sizeof(*px) );
    int w, h, hx, hy, W, H, x, y, at, n, dpi = NtUserGetSystemDpiForProcess( 0 ), ui = myos_ui_dpi();
    BOOL ret = FALSE;

    if (!cmd || !px || !myos_win32u_cursor_picture( cursor, px, WM_CURSOR_MAX, &w, &h, &hx, &hy )) goto done;
    /* the picture of a program that knows nothing of the interface scale grows like its windows */
    if (dpi < 96) dpi = 96;
    if (ui < dpi) ui = dpi;
    W = w * ui / dpi; H = h * ui / dpi;
    if (W > WM_CURSOR_MAX || H > WM_CURSOR_MAX) { W = w; H = h; }
    n = W * H;
    memset( &cmd->hdr, 0, sizeof(cmd->hdr) );
    cmd->hdr.cmd = WM_CMD_CURSOR_IMAGE;
    cmd->hdr.reply_qid = -1;
    cmd->hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd->w = W; cmd->h = H;
    cmd->hx = hx * W / w; cmd->hy = hy * H / h;
    for (at = 0; at < n; at += WM_CURSOR_PART)
    {
        int k = n - at > WM_CURSOR_PART ? WM_CURSOR_PART : n - at, i, tries = 0;
        cmd->first = at; cmd->count = k;
        for (i = 0; i < k; i++)
        {
            UINT v, a;
            x = (at + i) % W; y = (at + i) / W;
            v = px[(y * h / H) * w + x * w / W];
            a = v >> 24;
            cmd->px[i] = a == 255 ? v : a << 24 | ((v >> 16 & 255) * a / 255) << 16 | ((v >> 8 & 255) * a / 255) << 8 | (v & 255) * a / 255;
        }
        while (myos_msgq_try_send( wm_cmd_qid, WM_CMD_CURSOR_IMAGE, cmd, (unsigned int)(sizeof(*cmd) - sizeof(cmd->px) + k * 4) ) < 0)
            if (++tries > 20) goto done;        /* the window manager is busy: the old pointer stays */
            else myos_task_sleep( 1 );
    }
    ret = TRUE;
done:
    free( cmd );
    free( px );
    return ret;
}

static void send_wm_cursor_type( int cursor_type )
{
    wm_cmd_set_cursor_t cmd;

    if (wm_cmd_qid < 0) return;
    if (cursor_type == CURSOR_IMAGE && cursor_sent != cursor_now)
    {
        cursor_sent = cursor_now;
        if (send_cursor_picture( cursor_now )) { wine_sent_cursor_type = CURSOR_IMAGE; return; }
        cursor_type = CURSOR_ARROW;
    }
    if (wine_sent_cursor_type == cursor_type) return;

    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_SET_CURSOR;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.cursor_type = cursor_type;
    if (myos_msgq_try_send( wm_cmd_qid, WM_CMD_SET_CURSOR, &cmd, sizeof(cmd) ) >= 0) wine_sent_cursor_type = cursor_type;
}

static int effective_wine_cursor_type( void )
{
    if (wine_edge_cursor_type >= 0) return wine_edge_cursor_type;
    return cursor_count < 0 ? CURSOR_NONE : wine_client_cursor_type;
}

static void apply_wine_cursor_type( void )
{
    send_wm_cursor_type( effective_wine_cursor_type() );
}

static void myos_set_cursor( HWND hwnd, HCURSOR cursor )
{
    int type = myos_win32u_cursor_type_from_handle( cursor );

    (void)hwnd;
    cursor_now = cursor;
    wine_client_cursor_type = type >= 0 ? type : CURSOR_IMAGE;
    apply_wine_cursor_type();
}

static void myos_destroy_cursor_icon( HCURSOR cursor )
{
    if (cursor == cursor_sent) cursor_sent = 0;         /* another one may get the same handle */
}

void myos_driver_show_cursor( int step )
{
    LONG was = InterlockedExchangeAdd( &cursor_count, step );
    if ((was < 0) != (was + step < 0)) apply_wine_cursor_type();
}

/* ========================================================================
 * Event processing — WM events → Wine messages
 * ======================================================================== */

static BOOL wine_window_can_host_resize( wine_wm_window_t *ww )
{
    LONG style;

    if (!ww || !ww->hwnd || ww->host_w <= 0 || ww->host_h <= 0) return FALSE;
    if (is_transient_popup_hwnd( ww->hwnd )) return FALSE;

    style = NtUserGetWindowLongW( ww->hwnd, GWL_STYLE );
    if (style & WS_CHILD_) return FALSE;
    if (style & WS_MAXIMIZE_) return FALSE;
    return (style & WS_THICKFRAME_) != 0;
}

static int wine_edge_cursor_for_point( wine_wm_window_t *ww, int screen_x, int screen_y )
{
    int lx, ly;
    int margin;
    int on_left, on_right, on_top, on_bottom;

    if (!wine_window_can_host_resize( ww )) return -1;

    lx = screen_x - ww->host_x;
    ly = screen_y - ww->host_y;
    if (lx < 0 || ly < 0 || lx >= ww->host_w || ly >= ww->host_h) return -1;

    margin = WINE_HOST_RESIZE_MARGIN;
    if (ww->host_w < margin * 2) margin = ww->host_w / 2;
    if (ww->host_h < margin * 2 && ww->host_h / 2 < margin) margin = ww->host_h / 2;
    if (margin < 1) margin = 1;

    on_left   = lx < margin;
    on_right  = lx >= ww->host_w - margin;
    on_top    = ly < margin;
    on_bottom = ly >= ww->host_h - margin;

    if (on_top && on_left)     return CURSOR_RESIZE_NWSE;
    if (on_top && on_right)    return CURSOR_RESIZE_NESW;
    if (on_bottom && on_left)  return CURSOR_RESIZE_NESW;
    if (on_bottom && on_right) return CURSOR_RESIZE_NWSE;
    if (on_top || on_bottom)   return CURSOR_RESIZE_NS;
    if (on_left || on_right)   return CURSOR_RESIZE_EW;

    return -1;
}

static void update_wine_edge_cursor( wine_wm_window_t *ww, int screen_x, int screen_y )
{
    int edge_cursor;

    if (wine_edge_cursor_locked) {
        apply_wine_cursor_type();
        return;
    }

    edge_cursor = wine_edge_cursor_for_point( ww, screen_x, screen_y );
    if (wine_edge_cursor_type == edge_cursor) {
        wine_edge_cursor_hwnd = edge_cursor >= 0 && ww ? ww->hwnd : NULL;
        apply_wine_cursor_type();
        return;
    }

    wine_edge_cursor_type = edge_cursor;
    wine_edge_cursor_hwnd = edge_cursor >= 0 && ww ? ww->hwnd : NULL;
    apply_wine_cursor_type();
}

static void lock_wine_edge_cursor_on_mouse_down( wine_wm_window_t *ww, int screen_x, int screen_y )
{
    wine_edge_cursor_type = wine_edge_cursor_for_point( ww, screen_x, screen_y );
    wine_edge_cursor_locked = wine_edge_cursor_type >= 0;
    wine_edge_cursor_hwnd = wine_edge_cursor_locked ? ww->hwnd : NULL;
    wine_edge_cursor_lock_hwnd = wine_edge_cursor_locked ? ww->hwnd : NULL;
    apply_wine_cursor_type();
}

static void unlock_wine_edge_cursor_on_mouse_up( wine_wm_window_t *ww, int screen_x, int screen_y )
{
    if (wine_edge_cursor_lock_hwnd && ww && wine_edge_cursor_lock_hwnd != ww->hwnd)
        return;

    wine_edge_cursor_locked = 0;
    wine_edge_cursor_lock_hwnd = NULL;
    update_wine_edge_cursor( ww, screen_x, screen_y );
}

extern void server_shim_post_message( unsigned int win, unsigned int msg,
                                       uint64_t wparam, uint64_t lparam );

static LPARAM make_screen_lparam( int x, int y )
{
    return (LPARAM)((unsigned int)(unsigned short)x |
                    ((unsigned int)(unsigned short)y << 16));
}

/* EVENT_DROP_FILES from the WM: fetch the file list, find the Wine window under the point
 * that accepts files (WS_EX_ACCEPTFILES, walking up the parents like winex11's xdnd) and
 * post WM_DROPFILES with a DROPFILES block from the process heap (DragFinish -> GlobalFree). */
static void deliver_wm_drop_files( wine_wm_window_t *ww, int sx, int sy )
{
    struct { unsigned int cmd, window_id; int reply_qid; unsigned int sender_pid; } hdr;
    wm_reply_drop_files_t reply;
    unsigned int msg_type = 0, sender = 0;
    HWND target;
    POINT pt;
    int n, i, wlen = 0;
    struct dropfiles { DWORD pFiles; POINT pt; BOOL fNC; BOOL fWide; } *drop;
    WCHAR *w;

    if (!ww || wm_cmd_qid < 0 || wm_reply_qid < 0) return;
    memset( &hdr, 0, sizeof(hdr) );
    hdr.cmd = WM_CMD_GET_DROP_FILES;
    hdr.window_id = ww->wm_window_id;
    hdr.reply_qid = wm_reply_qid;
    hdr.sender_pid = (unsigned int)wm_client_pid;
    if (myos_msgq_send( wm_cmd_qid, WM_CMD_GET_DROP_FILES, &hdr, sizeof(hdr) ) < 0) return;
    memset( &reply, 0, sizeof(reply) );
    if (myos_msgq_recv( wm_reply_qid, WM_REPLY_DROP_FILES, &reply, sizeof(reply), &msg_type, &sender ) <= 0 ||
        reply.reply_type != WM_REPLY_DROP_FILES || !reply.files[0])
        return;
    reply.files[WM_DROP_FILES_MAX - 1] = 0;

    pt.x = sx; pt.y = sy;
    target = NtUserWindowFromPoint( sx, sy );
    if (!target) target = ww->hwnd;
    while (target && !(NtUserGetWindowLongW( target, GWL_EXSTYLE ) & WS_EX_ACCEPTFILES))
        target = NtUserGetAncestor( target, GA_PARENT );
    if (!target || target == NtUserGetDesktopWindow())
    {
        myos_print( "[DRV] drop: no window with WS_EX_ACCEPTFILES under the cursor\n" );
        return;
    }

    n = (int)strlen( reply.files );
    drop = RtlAllocateHeap( NtCurrentTeb()->Peb->ProcessHeap, HEAP_ZERO_MEMORY,
                            sizeof(*drop) + (n + 2) * sizeof(WCHAR) );
    if (!drop) return;
    drop->pFiles = sizeof(*drop);
    NtUserMapWindowPoints( 0, target, &pt, 1, 0 );
    drop->pt = pt;
    drop->fNC = FALSE;
    drop->fWide = TRUE;
    w = (WCHAR *)(drop + 1);
    for (i = 0; i < n; i++) w[wlen++] = reply.files[i] == '\n' ? 0 : (WCHAR)(unsigned char)reply.files[i];
    w[wlen++] = 0;
    w[wlen] = 0;                                      /* double NUL ends the list */
    if (!NtUserPostMessage( target, WM_DROPFILES, (WPARAM)drop, 0 ))
        RtlFreeHeap( NtCurrentTeb()->Peb->ProcessHeap, 0, drop );
}

/* From the moment a thread has taken an input event from the window manager until it lies in the message queue the thread
 * takes no other one.  win32u looks for driver events in many places on that way (NtUserGetAsyncKeyState, a wait for a low
 * level hook); the next key then went in before the one at hand, and keys that came quickly came out backwards ("notepad"
 * typed into Open Salamander's command line, 2026-12-20). */
#define MAX_SENDING 16
static volatile LONG sending_tid[MAX_SENDING];
static int input_hold( uint32_t tid )
{
    int i;
    for (i = 0; i < MAX_SENDING; i++) if (!InterlockedCompareExchange( &sending_tid[i], (LONG)tid, 0 )) return i;
    return -1;
}
static int input_release( int hold )
{
    if (hold >= 0) InterlockedExchange( &sending_tid[hold], 0 );
    return -1;
}
static void send_input_in_order( HWND hwnd, const INPUT *input )
{
    int hold = input_hold( myos_driver_current_tid() );
    send_hardware_message( hwnd, 0, input, 0 );
    input_release( hold );
}
static BOOL input_on_its_way( uint32_t tid )
{
    int i;
    for (i = 0; i < MAX_SENDING; i++) if (sending_tid[i] == (LONG)tid) return TRUE;
    return FALSE;
}

/* ---- where the pointer is ----
 * The kernel has the truth.  The events of the window manager tell where it was when they were made, and nobody tells this program while the
 * pointer is over windows of other ones.  known_x / known_y: the place this program heard of last, so that a different one is newer.  Until
 * 2026-12-24 SetCursorPos moved nothing: a game that puts the pointer back into the middle after every move could not be looked around in. */
static LONG known_x = -1, known_y = -1;
static ULONGLONG steered_us;                    /* this program has put the pointer somewhere itself */
static LONG injected_x = -1, injected_y = -1;   /* a move whose message went out already */
static int clip_mine, clip_rect[4];             /* ClipCursor is in force, there */

void myos_driver_keep_inside( int *x, int *y )
{
    if (!clip_mine) return;
    if (*x >= clip_rect[2]) *x = clip_rect[2] - 1;
    if (*y >= clip_rect[3]) *y = clip_rect[3] - 1;
    if (*x < clip_rect[0]) *x = clip_rect[0];
    if (*y < clip_rect[1]) *y = clip_rect[1];
}

int myos_driver_pointer_moved_on( int *x, int *y )
{
    mouse_state_t ms;
    if (myos_get_mouse_state( &ms ) != 0 || (ms.x == known_x && ms.y == known_y)) return 0;
    *x = ms.x;
    *y = ms.y;
    return 1;
}

static BOOL myos_set_cursor_pos( INT x, INT y )
{
    mouse_state_t ms;
    if (myos_input_ctl( 12, (unsigned int)x | (unsigned long long)(unsigned int)y << 32 ) != 0) return TRUE;      /* a sandboxed program */
    if (myos_get_mouse_state( &ms ) == 0) { known_x = ms.x; known_y = ms.y; }
    steered_us = myos_timer_get_monotonic_us();
    return TRUE;
}

/* SendInput moved it: the window has its message, the event the window manager makes of it is not a second one */
void myos_driver_pointer_injected( int x, int y )
{
    mouse_state_t ms;
    if (myos_get_mouse_state( &ms ) == 0 && ms.x == x && ms.y == y) return;     /* it could not follow: no news for anybody */
    injected_x = x;
    injected_y = y;
    myos_set_cursor_pos( x, y );
}

/* keep the pointer inside this rectangle, NULL = anywhere.  The window manager ends it when another program gets the keyboard. */
static BOOL myos_clip_cursor( const RECT *clip, BOOL reset )
{
    int *r = clip_rect;

    (void)reset;
    if (!fb_info.width) myos_get_fb_info( &fb_info );
    if (!clip || (clip->left <= 0 && clip->top <= 0 && clip->right >= (int)fb_info.width && clip->bottom >= (int)fb_info.height))
    {
        if (clip_mine) myos_input_ctl( 13, 0 );
        clip_mine = 0;
        return TRUE;
    }
    r[0] = clip->left; r[1] = clip->top; r[2] = clip->right; r[3] = clip->bottom;
    clip_mine = myos_input_ctl( 13, (unsigned long long)(ULONG_PTR)r ) == 0;
    return TRUE;
}

/* the place that goes with an event: a program that steers the pointer must not hear of the places from before (it would turn back) */
static void event_place( myos_event_t *ev )
{
    mouse_state_t ms;
    if (steered_us && myos_timer_get_monotonic_us() - steered_us < 1000000 && myos_get_mouse_state( &ms ) == 0)
    {
        ev->mouse_x = (short)ms.x;
        ev->mouse_y = (short)ms.y;
    }
    known_x = ev->mouse_x;
    known_y = ev->mouse_y;
}

extern int myos_shim_raw_mouse( void );

static void send_window_mouse_hardware( wine_wm_window_t *ww, unsigned int flags,
                                        unsigned int data, int screen_x, int screen_y )
{
    INPUT input;
    static int hw_log_count = 0;
    BOOL combo_related;

    if (!is_live_wm_window_ptr( ww, "send_mouse" )) return;
    /* Host WM event queues are process-visible.  The hardware-message path
     * below routes to the real Wine window owner, so a helper/polling thread
     * may safely drain mouse events without directly entering the WndProc. */
    combo_related = hwnd_is_combo_related( ww->hwnd );

    memset( &input, 0, sizeof(input) );
    input.type = INPUT_MOUSE;
    input.mi.dx = screen_x;
    input.mi.dy = screen_y;
    input.mi.mouseData = data;
    /* WM events already carry desktop screen coordinates. Mark them absolute so
     * server_shim does not add the previous Wine cursor position again. */
    input.mi.dwFlags = flags | MOUSEEVENTF_ABSOLUTE;
    input.mi.time = (DWORD)(myos_timer_get_monotonic_us() / 1000);
    input.mi.dwExtraInfo = 0;
    if ((flags & MOUSEEVENTF_MOVE) && (ww->step_x || ww->step_y))           /* for raw input (WSR_MOUSE_STEPS, WSR_MOUSE_STILL) */
        input.mi.dwExtraInfo = (ww->step_still ? 0x300000000ull : 0x100000000ull) | (unsigned short)ww->step_x | (unsigned int)(unsigned short)ww->step_y << 16;
    ww->step_x = ww->step_y = ww->step_still = 0;
    if (hw_log_count < 80) {
        hw_log_count++;
        MYOS_HOTPATH_DBG("[DRV] send_window_mouse_hardware ww=%p hwnd=%p flags=0x%x screen=(%d,%d) win=(%d,%d %dx%d)\n",
                         ww, ww ? ww->hwnd : 0, flags, input.mi.dx, input.mi.dy,
                         ww ? ww->window_x : 0, ww ? ww->window_y : 0,
                         ww ? ww->window_w : 0, ww ? ww->window_h : 0);
    }
    if (combo_related)
    {
        static int combo_hw_log_count = 0;
        if (flags != MOUSEEVENTF_MOVE || combo_hw_log_count++ < 120)
        {
            char cls_name[64];
            WINE_COMBO_LOGF("send_mouse hwnd=%p class=%s wm_id=%u flags=0x%x data=%u screen=(%d,%d) host=(%d,%d %dx%d) win=(%d,%d %dx%d) client=(%d,%d %dx%d)",
                            ww->hwnd,
                            hwnd_debug_class_name( ww->hwnd, cls_name, sizeof(cls_name) ),
                            ww->wm_window_id,
                            flags,
                            data,
                            screen_x,
                            screen_y,
                            ww->host_x,
                            ww->host_y,
                            ww->host_w,
                            ww->host_h,
                            ww->window_x,
                            ww->window_y,
                            ww->window_w,
                            ww->window_h,
                            ww->client_x,
                            ww->client_y,
                            ww->client_w,
                            ww->client_h);
        }
    }
    send_input_in_order( ww->hwnd, &input );
}

static void flush_pending_wm_mouse_move( wine_wm_window_t *ww,
                                         myos_event_t *pending_move,
                                         BOOL *pending_valid )
{
    if (!is_live_wm_window_ptr( ww, "flush_mouse_move" ) ||
        !pending_valid || !*pending_valid) return;
    *pending_valid = FALSE;
    ww->step_still = pending_move->key == EVENT_KEY_STILL;
    if (ww->step_still && !myos_shim_raw_mouse()) { ww->step_still = 0; return; }
    if (!pending_move->mouse_dx && !pending_move->mouse_dy && pending_move->mouse_x == injected_x && pending_move->mouse_y == injected_y)
    {
        injected_x = -1;
        return;
    }
    event_place( pending_move );
    ww->step_x = pending_move->mouse_dx;
    ww->step_y = pending_move->mouse_dy;
    send_window_mouse_hardware( ww, MOUSEEVENTF_MOVE, 0, pending_move->mouse_x, pending_move->mouse_y );
}

/* MyOS WM key events carry the *character* produced by the key (US layout,
 * shift already applied, modifiers swallowed by gui.dll), or an 0x80+ code
 * for navigation/function keys.  Wine wants hardware-style input: a virtual
 * key plus scancode, with the shift state visible through the key state.
 * Passing the ASCII value as VK was wrong for everything but letters, digits
 * and space: '.' (0x2E) became VK_DELETE, ',' VK_SNAPSHOT, '-' VK_INSERT,
 * '/' VK_HELP and so on, so those keys did nothing in Wine apps. */
typedef struct {
    UINT vk;
    UINT scan;
    BOOL shift;
} myos_key_info_t;

#ifndef VK_OEM_1
#define VK_OEM_1      0xBA
#define VK_OEM_PLUS   0xBB
#define VK_OEM_COMMA  0xBC
#define VK_OEM_MINUS  0xBD
#define VK_OEM_PERIOD 0xBE
#define VK_OEM_2      0xBF
#define VK_OEM_3      0xC0
#define VK_OEM_4      0xDB
#define VK_OEM_5      0xDC
#define VK_OEM_6      0xDD
#define VK_OEM_7      0xDE
#endif

static BOOL translate_myos_key( unsigned int key, myos_key_info_t *info )
{
    static const UINT digit_scan[10] = { 0x0b, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a };
    static const UINT letter_scan[26] = {
        0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
        0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c
    };
    static const struct { char ch; UINT vk; UINT scan; BOOL shift; } punct[] = {
        { '-',  VK_OEM_MINUS,  0x0c, FALSE }, { '_',  VK_OEM_MINUS,  0x0c, TRUE },
        { '=',  VK_OEM_PLUS,   0x0d, FALSE }, { '+',  VK_OEM_PLUS,   0x0d, TRUE },
        { '[',  VK_OEM_4,      0x1a, FALSE }, { '{',  VK_OEM_4,      0x1a, TRUE },
        { ']',  VK_OEM_6,      0x1b, FALSE }, { '}',  VK_OEM_6,      0x1b, TRUE },
        { '\\', VK_OEM_5,      0x2b, FALSE }, { '|',  VK_OEM_5,      0x2b, TRUE },
        { ';',  VK_OEM_1,      0x27, FALSE }, { ':',  VK_OEM_1,      0x27, TRUE },
        { '\'', VK_OEM_7,      0x28, FALSE }, { '"',  VK_OEM_7,      0x28, TRUE },
        { '`',  VK_OEM_3,      0x29, FALSE }, { '~',  VK_OEM_3,      0x29, TRUE },
        { ',',  VK_OEM_COMMA,  0x33, FALSE }, { '<',  VK_OEM_COMMA,  0x33, TRUE },
        { '.',  VK_OEM_PERIOD, 0x34, FALSE }, { '>',  VK_OEM_PERIOD, 0x34, TRUE },
        { '/',  VK_OEM_2,      0x35, FALSE }, { '?',  VK_OEM_2,      0x35, TRUE },
        { ' ',  VK_SPACE,      0x39, FALSE },
        { '!',  '1', 0x02, TRUE }, { '@', '2', 0x03, TRUE }, { '#', '3', 0x04, TRUE },
        { '$',  '4', 0x05, TRUE }, { '%', '5', 0x06, TRUE }, { '^', '6', 0x07, TRUE },
        { '&',  '7', 0x08, TRUE }, { '*', '8', 0x09, TRUE }, { '(', '9', 0x0a, TRUE },
        { ')',  '0', 0x0b, TRUE },
    };
    unsigned int c = key & 0xff;
    unsigned int i;

    info->vk = 0;
    info->scan = 0;
    info->shift = FALSE;

    switch (c)
    {
    case 0x08: info->vk = VK_BACK;   info->scan = 0x0e; return TRUE;
    case 0x09: info->vk = VK_TAB;    info->scan = 0x0f; return TRUE;
    case 0x0A:                                   /* MyOS kbd driver sends LF for Enter */
    case 0x0D: info->vk = VK_RETURN; info->scan = 0x1c; return TRUE;
    case 0x1B: info->vk = VK_ESCAPE; info->scan = 0x01; return TRUE;
    case 0x80: info->vk = VK_UP;     info->scan = 0x48; return TRUE;
    case 0x81: info->vk = VK_DOWN;   info->scan = 0x50; return TRUE;
    case 0x82: info->vk = VK_LEFT;   info->scan = 0x4b; return TRUE;
    case 0x83: info->vk = VK_RIGHT;  info->scan = 0x4d; return TRUE;
    case 0x84: info->vk = VK_HOME;   info->scan = 0x47; return TRUE;
    case 0x85: info->vk = VK_END;    info->scan = 0x4f; return TRUE;
    case 0x86: info->vk = VK_DELETE; info->scan = 0x53; return TRUE;
    case 0x87: info->vk = VK_PRIOR;  info->scan = 0x49; return TRUE;  /* PgUp */
    case 0x88: info->vk = VK_NEXT;   info->scan = 0x51; return TRUE;  /* PgDn */
    case 0x89: info->vk = VK_INSERT; info->scan = 0x52; return TRUE;
    /* Modifier transitions forwarded by gui.dll (GUI_KEY_*) */
    case 0x96: info->vk = VK_LSHIFT;   info->scan = 0x2a; return TRUE;
    case 0x97: info->vk = VK_RSHIFT;   info->scan = 0x36; return TRUE;
    case 0x98: info->vk = VK_LCONTROL; info->scan = 0x1d; return TRUE;
    case 0x99: info->vk = VK_RCONTROL; info->scan = 0x1d; return TRUE;
    case 0x9A: info->vk = VK_LMENU;    info->scan = 0x38; return TRUE;
    case 0x9B: info->vk = VK_RMENU;    info->scan = 0x38; return TRUE;
    default: break;
    }

    if (c >= 0x8A && c <= 0x95)                   /* F1..F12 */
    {
        static const UINT fn_scan[12] = { 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40,
                                          0x41, 0x42, 0x43, 0x44, 0x57, 0x58 };
        info->vk = VK_F1 + (c - 0x8A);
        info->scan = fn_scan[c - 0x8A];
        return TRUE;
    }
    if (c >= '0' && c <= '9')
    {
        info->vk = c;
        info->scan = digit_scan[c - '0'];
        return TRUE;
    }
    if (c >= 'a' && c <= 'z')
    {
        info->vk = c - 32;
        info->scan = letter_scan[c - 'a'];
        return TRUE;
    }
    if (c >= 'A' && c <= 'Z')
    {
        info->vk = c;
        info->scan = letter_scan[c - 'A'];
        info->shift = TRUE;
        return TRUE;
    }
    for (i = 0; i < sizeof(punct) / sizeof(punct[0]); i++)
    {
        if ((unsigned char)punct[i].ch == c)
        {
            info->vk = punct[i].vk;
            info->scan = punct[i].scan;
            info->shift = punct[i].shift;
            return TRUE;
        }
    }
    return FALSE;                                 /* control chars etc.: drop */
}

static BOOL is_extended_vk( UINT vk )
{
    switch (vk)
    {
    case VK_UP:
    case VK_DOWN:
    case VK_LEFT:
    case VK_RIGHT:
    case VK_HOME:
    case VK_END:
    case VK_DELETE:
    case VK_INSERT:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_RMENU:
    case VK_RCONTROL:
        return TRUE;
    default:
        return FALSE;
    }
}

/* RegisterHotKey: a key that goes down is looked up among the hotkeys of all processes (WIN32SRV keeps
 * them); a hit is posted as WM_HOTKEY and the key itself goes nowhere, like on Windows.  Asked only for
 * the media / browser / launch keys and while Ctrl, Alt or a Windows key is held - no request per
 * typed character. */
static UINT hotkey_swallowed_vk;

static BOOL try_hotkey( UINT vk, DWORD flags )
{
    typedef struct { unsigned int window, id, flags, vkey, replaced; } hk_info_t;
    extern int win32srv_hotkey_find( unsigned int mods, unsigned int vkey, void *out_info, unsigned int *out_status );
    hk_info_t info;
    unsigned int status = 1, mods = 0;

    if (flags & KEYEVENTF_UNICODE) return FALSE;
    if (flags & KEYEVENTF_KEYUP)
    {
        if (vk && vk == hotkey_swallowed_vk) { hotkey_swallowed_vk = 0; return TRUE; }
        return FALSE;
    }
    if (!vk || vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_LWIN || vk == VK_RWIN) return FALSE;
    if (NtUserGetAsyncKeyState( VK_MENU ) & 0x8000) mods |= 1;
    if (NtUserGetAsyncKeyState( VK_CONTROL ) & 0x8000) mods |= 2;
    if (NtUserGetAsyncKeyState( VK_SHIFT ) & 0x8000) mods |= 4;
    if ((NtUserGetAsyncKeyState( VK_LWIN ) | NtUserGetAsyncKeyState( VK_RWIN )) & 0x8000) mods |= 8;
    if (!(mods & ~4u) && !(vk >= 0xA6 && vk <= 0xB7)) return FALSE;
    memset( &info, 0, sizeof(info) );
    if (win32srv_hotkey_find( mods, vk, &info, &status ) != 0 || status != 0) return FALSE;
    if (info.window) NtUserPostMessage( UlongToHandle( info.window ), WM_HOTKEY, info.id, MAKELPARAM( mods, vk ) );
    else NtUserPostThreadMessage( info.replaced, WM_HOTKEY, info.id, MAKELPARAM( mods, vk ) );
    hotkey_swallowed_vk = vk;
    return TRUE;
}

static void send_keyboard_input( wine_wm_window_t *ww, UINT vk, UINT scan, DWORD flags )
{
    INPUT input;

    if (try_hotkey( vk, flags )) return;

    memset( &input, 0, sizeof(input) );
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = (WORD)vk;
    input.ki.wScan = (WORD)scan;
    input.ki.dwFlags = flags;
    input.ki.time = (DWORD)(myos_timer_get_monotonic_us() / 1000);
    input.ki.dwExtraInfo = 0;
    send_input_in_order( ww->hwnd, &input );
}

/* Shift handling.  gui.dll now forwards the physical Shift transitions, but
 * the character it reports already has Shift applied (and e.g. a VNC client
 * may deliver an uppercase letter without any Shift transition at all).  So
 * we keep one notion of "Shift as Wine sees it":
 *   - a physical Shift transition drives it directly;
 *   - a character that needs Shift while Wine's Shift is up gets a synthetic
 *     Shift press, which is released again after that key's key-up or
 *     before the next unshifted character.
 * A synthetic Shift never overrides a physically held one, so Shift+arrow
 * selection keeps working. */
static BOOL wine_shift_down = FALSE;
static BOOL wine_shift_synthetic = FALSE;

static void set_wine_shift( wine_wm_window_t *ww, BOOL down, BOOL synthetic )
{
    if (down != wine_shift_down)
    {
        send_keyboard_input( ww, VK_SHIFT, 0x2a, down ? 0 : KEYEVENTF_KEYUP );
        wine_shift_down = down;
        wine_shift_synthetic = down && synthetic;
    }
    else if (!synthetic)
        wine_shift_synthetic = FALSE;   /* physical Shift takes ownership */
}

/* Keyboard layouts other than US (KEYBOARD.CFG): gui.dll reports the
 * character the MyOS layout produced.  Turning it back into a US virtual key
 * and letting Wine's (US) layout translate it again with the physical Shift
 * state gave wrong characters (German Shift+7 '/' became '?') and dropped
 * umlauts and AltGr characters.  Those characters are sent as Unicode input
 * (KEYEVENTF_UNICODE -> VK_PACKET -> WM_CHAR, as SendInput does on Windows);
 * letters, digits and control keys keep the virtual-key path so shortcuts
 * still work.  Right Alt is AltGr on such layouts and is not forwarded as Alt. */
__declspec(dllimport) int myos_input_ctl( int op, unsigned long long arg );

static BOOL wine_altgr_down = FALSE;
static BOOL wine_ctrl_down = FALSE;
static unsigned char unicode_sent[256];      /* key-up of these characters is swallowed */

static void send_unicode_char( wine_wm_window_t *ww, unsigned int ch )
{
    send_keyboard_input( ww, 0, ch, KEYEVENTF_UNICODE );
    send_keyboard_input( ww, 0, ch, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP );
}

#include "myos_kbd.h"

/* the keyboard that is set (Settings, Windows key + Space): its place in kbd_layouts, looked up at every key and else once a second */
static int kbd_active( BOOL look )
{
    static unsigned int when;
    static int layout = -1;
    unsigned int now = NtGetTickCount();

    if (look || layout < 0 || now - when >= 1000)
    {
        int info = myos_input_ctl( 9, 0 );
        layout = info > 0 && (info & 0xff) < KBD_LAYOUTS ? info & 0xff : 1;
        when = now;
    }
    return layout;
}
HKL myos_driver_keyboard_layout( void )
{
    return kbd_hkl( kbd_active( FALSE ) );
}

/* A key of the real keyboard: its scan code says which key of the layout it is, and win32u finds the character, all as on
 * Windows.  Events without a scan code are made up by somebody (the window manager's "paste"): the old way below */
static BOOL send_key_by_scan( wine_wm_window_t *ww, const myos_event_t *ev, BOOL key_up )
{
    extern USHORT map_scan_to_kbd_vkey( USHORT scan, HKL layout );
    extern unsigned int myos_shim_locks( void );
    static const struct { BYTE vk, scan; } lock_key[3] = { { VK_SCROLL, 0x46 }, { VK_NUMLOCK, 0x45 }, { VK_CAPITAL, 0x3a } };
    static BYTE sent[0x200];                     /* the key that went down: Num Lock or the layout may change before its release */
    unsigned int scan = (unsigned short)ev->mouse_dy & 0x1ff, locks = (unsigned short)ev->mouse_dy >> 9 & 7, diff, i;
    static int last = -1;
    int layout = kbd_active( TRUE );
    DWORD flags = key_up ? KEYEVENTF_KEYUP : 0;
    USHORT vk;

    if (!scan) return FALSE;
    if (last >= 0 && last != layout) NtUserPostMessage( ww->hwnd, WM_INPUTLANGCHANGE, 0, (LPARAM)kbd_hkl( layout ) );
    last = layout;

    /* the lamps of the lock keys: a press and a release of the key, as other drivers do it */
    for (diff = locks ^ myos_shim_locks(), i = 0; i < 3; i++)
    {
        DWORD ext = lock_key[i].vk == VK_NUMLOCK ? KEYEVENTF_EXTENDEDKEY : 0;
        if (!(diff >> i & 1)) continue;
        send_keyboard_input( ww, lock_key[i].vk, lock_key[i].scan, ext );
        send_keyboard_input( ww, lock_key[i].vk, lock_key[i].scan, ext | KEYEVENTF_KEYUP );
    }
    if (scan == 0x45 || scan == 0x46 || scan == 0x3a) return TRUE;
    if (scan == 0x145)                                          /* Pause */
    {
        send_keyboard_input( ww, VK_PAUSE, 0x45, flags );
        return TRUE;
    }
    if (scan & 0x100) flags |= KEYEVENTF_EXTENDEDKEY;
    vk = map_scan_to_kbd_vkey( scan & 0x100 ? 0xe000 | (scan & 0xff) : scan, kbd_hkl( layout ) );
    if (!(vk & 0xff) || (vk & 0xff) == 0xff) return TRUE;       /* no key of this layout */
    if (scan == 0x138 && kbd_layouts[layout].altgr)                                /* AltGr is Ctrl and Alt */
        send_keyboard_input( ww, VK_LCONTROL, 0x1d, flags & KEYEVENTF_KEYUP );
    if (vk & KBDNUMPAD)                                         /* the digits, when gui.dll found one (Num Lock on, no Shift) */
    {
        static const BYTE pad[] = { VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, 0, VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6, 0, VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD0, VK_DECIMAL };
        if (ev->key < 0x80) vk = pad[scan - 0x47];
    }
    if (key_up) { if (sent[scan]) vk = sent[scan]; sent[scan] = 0; }
    else sent[scan] = (BYTE)vk;
    send_keyboard_input( ww, vk & 0xff, scan & 0xff, flags );
    return TRUE;
}

static void send_window_keyboard_hardware( wine_wm_window_t *ww, const myos_event_t *ev, BOOL key_up )
{
    unsigned int key = ev->key;
    myos_key_info_t info;
    DWORD flags = 0;
    unsigned int raw = key & 0xff;
    BOOL known;

    if (!is_live_wm_window_ptr( ww, "send_keyboard" )) return;
    if (send_key_by_scan( ww, ev, key_up )) return;
    if (key >= 0x200) return;                    /* keys that only have a scan code */

    if (key >= 0x100)                            /* GUI_KEY_PLAY / NEXT / PREV of the keyboard's transport keys */
    {
        UINT vk = key == 0x103 ? 0xB3 /* VK_MEDIA_PLAY_PAUSE */ : key == 0x104 ? 0xB0 /* VK_MEDIA_NEXT_TRACK */ :
                  key == 0x105 ? 0xB1 /* VK_MEDIA_PREV_TRACK */ : 0;
        UINT sc = key == 0x103 ? 0x22 : key == 0x104 ? 0x19 : 0x10;
        if (vk) send_keyboard_input( ww, vk, sc, KEYEVENTF_EXTENDEDKEY | (key_up ? KEYEVENTF_KEYUP : 0) );
        return;
    }

    if (raw == 0x9B && kbd_layouts[kbd_active( FALSE )].altgr)       /* AltGr: a character modifier only */
    {
        wine_altgr_down = !key_up;
        return;
    }
    if (raw == 0x98 || raw == 0x99) wine_ctrl_down = !key_up;

    if (key_up && unicode_sent[raw])
    {
        unicode_sent[raw] = 0;
        return;
    }

    known = translate_myos_key( key, &info );
    if (!key_up && ((raw >= 0x21 && raw < 0x7F) || raw >= 0xA0) && !(wine_ctrl_down && !wine_altgr_down) &&
        !(raw >= 'a' && raw <= 'z') && !(raw >= 'A' && raw <= 'Z') && !(raw >= '0' && raw <= '9') &&
        (!known || wine_altgr_down || (!info.shift && wine_shift_down && !wine_shift_synthetic)))
    {
        if (wine_shift_down && wine_shift_synthetic) set_wine_shift( ww, FALSE, FALSE );
        send_unicode_char( ww, raw );            /* Latin-1 == the first 256 Unicode code points */
        unicode_sent[raw] = 1;
        return;
    }

    if (!known)
    {
        MYOS_HOTPATH_DBG("[DRV] send_window_keyboard_hardware hwnd=%p dropped raw=0x%x key_up=%d\n",
                         ww->hwnd, key, key_up);
        return;
    }

    /* Physical Shift: route through the shared shift state so a synthetic
     * press and a real press never double up or leave Shift stuck. */
    if (raw == 0x96 || raw == 0x97)
    {
        MYOS_HOTPATH_DBG("[DRV] send_window_keyboard_hardware hwnd=%p physical shift key_up=%d\n",
                         ww->hwnd, key_up);
        set_wine_shift( ww, !key_up, FALSE );
        return;
    }

    if (is_extended_vk( info.vk )) flags |= KEYEVENTF_EXTENDEDKEY;

    if (!key_up)
    {
        if (info.shift) set_wine_shift( ww, TRUE, TRUE );
        else if (wine_shift_down && wine_shift_synthetic) set_wine_shift( ww, FALSE, FALSE );
    }

    MYOS_HOTPATH_DBG("[DRV] send_window_keyboard_hardware hwnd=%p vk=0x%x scan=0x%x shift=%d key_up=%d raw=0x%x\n",
                     ww->hwnd, info.vk, info.scan, info.shift, key_up, key);
    send_keyboard_input( ww, info.vk, info.scan, flags | (key_up ? KEYEVENTF_KEYUP : 0) );

    if (key_up && wine_shift_down && wine_shift_synthetic)
        set_wine_shift( ww, FALSE, FALSE );
}

#define LEAVES_MAXIMIZED 0x80000000u    /* in the flags: pulled off by its title bar, or put on a half of the screen - it is not maximized any more */
static void sync_wine_window_from_host_geometry( wine_wm_window_t *ww,
                                                 int x, int y, int w, int h,
                                                 UINT flags )
{
    HWND hwnd;
    BOOL probe;
    UINT setpos_flags;
    int setpos_status;

    if (!is_live_wm_window_ptr( ww, "host_geometry" )) return;
    if (!wm_window_owned_by_current_thread( ww, myos_driver_current_tid() )) return;
    hwnd = ww->hwnd;
    if (w < 1) w = ww->host_w > 0 ? ww->host_w : 1;
    if (h < 1) h = ww->host_h > 0 ? ww->host_h : 1;
    probe = dialog_probe_hwnd( hwnd );

    if (probe)
    {
        RECT target;
        target.left = x;
        target.top = y;
        target.right = x + w;
        target.bottom = y + h;
        dialog_probe_log_state( hwnd, "host_sync_before_setpos", NULL, &target, "target" );
    }

    ww->host_x = x;
    ww->host_y = y;
    ww->host_w = w;
    ww->host_h = h;
    keep_window_geometry_on_host( ww, "host_geometry_before_setpos" );

    ww->host_sync_depth++;
    ww->host_sync_until_us = myos_timer_get_monotonic_us() + MYOS_WM_HOST_SYNC_GRACE_US;

    /* This mirrors geometry that the host window manager has already applied.
     * Host events are drained only by the owning thread, so this keeps Wine's
     * local WND state in sync without the old cross-thread SetWindowPos wait. */
    setpos_flags = (flags & ~LEAVES_MAXIMIZED) | SWP_NOZORDER | SWP_NOACTIVATE |
                   SWP_NOSENDCHANGING | SWP_ASYNCWINDOWPOS;
    {   /* the host's geometry is in physical pixels = per-monitor-aware coordinates */
        UINT old_ctx = set_thread_dpi_awareness_context( NTUSER_DPI_PER_MONITOR_AWARE );
        if ((flags & LEAVES_MAXIMIZED) && (NtUserGetWindowLongW( hwnd, GWL_STYLE ) & WS_MAXIMIZE))
        {
            extern BOOL myos_window_restore_to( HWND hwnd, const RECT *rect );
            RECT rect = { x, y, x + w, y + h };
            rect = raw_to_own( hwnd, rect );
            ww->maximized_sent = 0;                     /* the window manager knows already */
            set_thread_dpi_awareness_context( get_window_dpi_awareness_context( hwnd ) );
            myos_window_restore_to( hwnd, &rect );
            set_thread_dpi_awareness_context( NTUSER_DPI_PER_MONITOR_AWARE );
        }
        setpos_status = NtUserSetWindowPos( hwnd, 0, x, y, w, h, setpos_flags ) ?
                        0 : (int)STATUS_UNSUCCESSFUL;
        set_thread_dpi_awareness_context( old_ctx );
    }
    if (probe && dialog_probe_log_left > 0)
    {
        RECT after_win;
        RECT after_client;
        char logbuf[256];
        int have_win = get_window_rect( hwnd, &after_win, 0 );
        int have_client = NtUserGetClientRect( hwnd, &after_client, NtUserGetDpiForWindow( hwnd ) );
        dialog_probe_log_left--;
        snprintf(logbuf, sizeof(logbuf),
                 "dialog_host_sync_setpos_ret hwnd=%p ret=%d status=0x%x flags=0x%x target=(%d,%d %dx%d) after_wr=(%d,%d)-(%d,%d) after_cr=(%d,%d)-(%d,%d) depth=%u",
                 hwnd, !setpos_status, (unsigned int)setpos_status, setpos_flags,
                 x, y, w, h,
                 have_win ? after_win.left : 0, have_win ? after_win.top : 0,
                 have_win ? after_win.right : 0, have_win ? after_win.bottom : 0,
                 have_client ? after_client.left : 0, have_client ? after_client.top : 0,
                 have_client ? after_client.right : 0, have_client ? after_client.bottom : 0,
                 ww->host_sync_depth);
        wine_startup_log_event(logbuf);
    }

    ww = find_wm_window( hwnd );
    if (!is_live_wm_window_ptr( ww, "host_geometry_after_setpos" )) return;
    if (ww->host_sync_depth) ww->host_sync_depth--;
    ww->host_sync_until_us = myos_timer_get_monotonic_us() + MYOS_WM_HOST_SYNC_GRACE_US;
    keep_window_geometry_on_host( ww, "host_geometry_after_setpos" );

    refresh_wm_canvas_info( ww );
    invalidate_wm_window( ww );
    send_whole_picture( hwnd );
    if (probe)
        dialog_probe_log_state( hwnd, "host_sync_after_redraw", NULL, NULL, NULL );
}

static BOOL wm_window_owned_by_current_thread( wine_wm_window_t *ww,
                                               uint32_t current_tid )
{
    uint32_t owner_tid;

    if (!ww || !current_tid) return TRUE;
    if (!is_live_wm_window_ptr( ww, "owner_thread" )) return FALSE;
    owner_tid = hwnd_owner_tid( ww->hwnd );
    if (owner_tid) ww->owner_tid = owner_tid;
    else owner_tid = ww->owner_tid;
    return !owner_tid || owner_tid == current_tid;
}

static BOOL process_wm_events( void )
{
    int i;
    int count = wm_window_snapshot_count();
    int event_budget = MYOS_WM_EVENT_DRAIN_LIMIT;
    BOOL had_events = FALSE;
    uint32_t current_tid = myos_driver_current_tid();

    if (input_on_its_way( current_tid )) return FALSE;
    for (i = 0; i < count; i++) {
        wine_wm_window_t *ww = wm_window_at( i );
        myos_event_t ev;
        myos_event_t pending_mouse_move;
        BOOL pending_mouse_move_valid = FALSE;
        unsigned int msg_type, sender, hwnd_val;

        if (!is_live_wm_window_ptr( ww, "process_events" )) continue;
        hwnd_val = (unsigned int)(uintptr_t)ww->hwnd;
        if (ww->wm_event_qid < 0) continue;
        /* A helper with a message loop must not consume the GUI thread's
         * move, resize or paint notification. Window ownership is immutable. */
        if (!ww->owner_tid) ww->owner_tid = hwnd_owner_tid( ww->hwnd );
        if (ww->owner_tid != current_tid) continue;
        /* a program may extend its frame at any time, and its colours change with the active window */
        if ((ww->own_caption || ww->backdrop) && (uint32_t)(myos_timer_get_monotonic_us() / 10000) - ww->glass_checked >= 30)
        {
            int top = read_glass( ww );
            if (ww->own_caption) send_nc_top( ww, top );
        }

        /* Drain all pending events for this window */
        while (event_budget > 0 &&
               myos_msgq_try_recv( ww->wm_event_qid, 0, &ev, sizeof(ev),
                                    &msg_type, &sender ) > 0)
        {
            static int event_log_count = 0;
            volatile HWND event_hwnd = ww->hwnd;
            int hold = (ev.type >= EVENT_KEY_DOWN && ev.type <= EVENT_MOUSE_UP) || ev.type == EVENT_MOUSE_WHEEL ? input_hold( current_tid ) : -1;
            event_budget--;
            had_events = TRUE;
            ww->evq_taken[ev.type < 23 ? ev.type : 23]++;
            if (event_log_count < 120) {
                event_log_count++;
                MYOS_HOTPATH_DBG("[DRV] WM event hwnd=%p wm_id=%u evq=%d type=%u btn=%u key=%u mouse=(%d,%d) d=(%d,%d) sender=%u\n",
                                 ww->hwnd, ww->wm_window_id, ww->wm_event_qid, ev.type, ev.button,
                                 ev.key, ev.mouse_x, ev.mouse_y, ev.mouse_dx, ev.mouse_dy, sender);
            }
            if (hwnd_is_combo_related( ww->hwnd ))
            {
                static int combo_event_log_count = 0;
                if (ev.type != EVENT_MOUSE_MOVE || combo_event_log_count++ < 120)
                {
                    char cls_name[64];
                    WINE_COMBO_LOGF("wm_event hwnd=%p class=%s wm_id=%u evq=%d type=%u btn=%u key=%u mouse=(%d,%d) d=(%d,%d) sender=%u pending_move=%d",
                                    ww->hwnd,
                                    hwnd_debug_class_name( ww->hwnd, cls_name, sizeof(cls_name) ),
                                    ww->wm_window_id,
                                    ww->wm_event_qid,
                                    ev.type,
                                    ev.button,
                                    ev.key,
                                    ev.mouse_x,
                                    ev.mouse_y,
                                    ev.mouse_dx,
                                    ev.mouse_dy,
                                    sender,
                                    pending_mouse_move_valid);
                }
            }
            switch (ev.type) {
            case EVENT_CLOSE:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                {   /* who closes a window from outside (title bar X, taskbar, "close the task's
                     * windows"): rare, and a dialog that ends by itself is hard to explain without it */
                    static int close_log_count;
                    if (close_log_count < 16)
                    {
                        char line[160];
                        close_log_count++;
                        snprintf( line, sizeof(line), "[DRV-CLOSE] pid %u tid %u: close request from the desktop for hwnd %p (wm window %u, sender %u)\n",
                                  (unsigned)GetCurrentProcessId(), (unsigned)GetCurrentThreadId(), ww->hwnd, ww->wm_window_id, sender );
                        myos_print( line );
                    }
                }
                /* Match Windows and upstream Wine (winex11/winemac): host X / sysicon double-click
                 * posts WM_SYSCOMMAND(SC_CLOSE) rather than raw WM_CLOSE. DefWindowProc turns
                 * SC_CLOSE into WM_CLOSE, while dialogs/apps that intercept SC_CLOSE (e.g. Bitvise)
                 * see the real close command instead of ignoring bare WM_CLOSE. */
                server_shim_post_message( hwnd_val, 0x0112 /* WM_SYSCOMMAND */, 0xF060 /* SC_CLOSE */, 0 );
                break;

            case EVENT_KEY_DOWN:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                send_window_keyboard_hardware( ww, &ev, FALSE );
                break;

            case EVENT_KEY_UP:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                send_window_keyboard_hardware( ww, &ev, TRUE );
                break;

            case EVENT_MOUSE_MOVE:
                update_wine_edge_cursor( ww, ev.mouse_x, ev.mouse_y );
                if (pending_mouse_move_valid)               /* the place of the later one, the steps of both */
                {
                    int sx = ev.mouse_dx + pending_mouse_move.mouse_dx, sy = ev.mouse_dy + pending_mouse_move.mouse_dy;
                    ev.mouse_dx = (short)(sx > 32000 ? 32000 : sx < -32000 ? -32000 : sx);
                    ev.mouse_dy = (short)(sy > 32000 ? 32000 : sy < -32000 ? -32000 : sy);
                    if (pending_mouse_move.key != EVENT_KEY_STILL && ev.key == EVENT_KEY_STILL) ev.key = pending_mouse_move.key;
                }
                pending_mouse_move = ev;
                pending_mouse_move_valid = TRUE;
                break;

            case EVENT_DEACTIVATE:                          /* another window has the keyboard */
                if (clip_mine && ev.timestamp != GetCurrentProcessId()) NtUserClipCursor( NULL );
                ww->keyboard = ev.button ? 2 : 0;
                if (!ev.button) server_shim_post_message( hwnd_val, WM_WINE_MYOS_KEYBOARD, 0, 0 );
                break;

            case EVENT_MOUSE_DOWN:
                if (ev.key == EVENT_KEY_ELSEWHERE && !myos_shim_own_capture()) break;    /* no menu of ours is open: not our press */
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                event_place( &ev );
                if (ev.button == BUTTON_LEFT) {
                    lock_wine_edge_cursor_on_mouse_down( ww, ev.mouse_x, ev.mouse_y );
                    send_window_mouse_hardware( ww, MOUSEEVENTF_LEFTDOWN, 0, ev.mouse_x, ev.mouse_y );
                } else if (ev.button == BUTTON_RIGHT) {
                    send_window_mouse_hardware( ww, MOUSEEVENTF_RIGHTDOWN, 0, ev.mouse_x, ev.mouse_y );
                } else if (ev.button == BUTTON_MIDDLE) {
                    send_window_mouse_hardware( ww, MOUSEEVENTF_MIDDLEDOWN, 0, ev.mouse_x, ev.mouse_y );
                } else {                                    /* the side buttons: back and forward */
                    send_window_mouse_hardware( ww, MOUSEEVENTF_XDOWN, ev.button == 8 ? XBUTTON1 : XBUTTON2, ev.mouse_x, ev.mouse_y );
                }
                break;

            case EVENT_DROP_FILES:
                deliver_wm_drop_files( ww, ev.mouse_x, ev.mouse_y );
                break;

            case EVENT_MOUSE_UP:
            {
                BOOL had_pending_wm_move = ww->pending_move_valid != 0;

                if (ev.key == EVENT_KEY_ELSEWHERE && !myos_shim_own_capture()) break;
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                event_place( &ev );
                if (ev.button == BUTTON_LEFT) {
                    send_window_mouse_hardware( ww, MOUSEEVENTF_LEFTUP, 0, ev.mouse_x, ev.mouse_y );
                    unlock_wine_edge_cursor_on_mouse_up( ww, ev.mouse_x, ev.mouse_y );
                } else if (ev.button == BUTTON_RIGHT) {
                    send_window_mouse_hardware( ww, MOUSEEVENTF_RIGHTUP, 0, ev.mouse_x, ev.mouse_y );
                } else {
                    if (ev.button == BUTTON_MIDDLE) send_window_mouse_hardware( ww, MOUSEEVENTF_MIDDLEUP, 0, ev.mouse_x, ev.mouse_y );
                    else send_window_mouse_hardware( ww, MOUSEEVENTF_XUP, ev.button == 8 ? XBUTTON1 : XBUTTON2, ev.mouse_x, ev.mouse_y );
                    break;                                  /* these buttons move and resize nothing: no new picture */
                }
                hold = input_release( hold );               /* the program may paint and look for messages below */
                clear_pending_wm_move( ww, "mouse_up_pending_move" );
                if (had_pending_wm_move && is_live_wm_window_ptr( ww, "mouse_up_host_sync_grace" ))
                    ww->host_sync_until_us = myos_timer_get_monotonic_us() + MYOS_WM_HOST_SYNC_GRACE_US;
                /* The window was moved or resized while the button was down: its final picture. */
                if (had_pending_wm_move)
                {
                    invalidate_wm_window( ww );
                    send_whole_picture( ww->hwnd );
                }
                break;
            }

            case EVENT_MOUSE_WHEEL:
                /* the wheel / a two-finger scroll: Windows programs never got it (the event was
                 * dropped here), so nothing scrolled in Firefox, Chrome or Office.  Hardware input
                 * like the buttons: WM_MOUSEWHEEL with 120 per notch, positive = away from the user. */
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                if (ev.mouse_dy)
                    send_window_mouse_hardware( ww, 0x0800 /* MOUSEEVENTF_WHEEL */,
                                                (unsigned int)(-(int)ev.mouse_dy * 120), ev.mouse_x, ev.mouse_y );
                break;

            case EVENT_RESIZE:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                if (wm_window_owned_by_current_thread( ww, current_tid ))
                {
                    if (ev.button) note_on_part( ww, (short)LOWORD( ev.timestamp ), (short)HIWORD( ev.timestamp ) );
                    else ww->on_part = FALSE;
                    sync_wine_window_from_host_geometry(
                        ww, ev.mouse_dx, ev.mouse_dy,
                        ev.mouse_x, ev.mouse_y, ev.key ? 0 : LEAVES_MAXIMIZED );
                }
                break;

            case EVENT_PAINT:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                if (wm_window_owned_by_current_thread( ww, current_tid ))
                    repaint_wm_window_from_host_event( ww );
                else {
                    ww->force_full_flush = 1;
                    invalidate_wm_window( ww );
                }
                break;

            case EVENT_MOVE:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                if (wm_window_owned_by_current_thread( ww, current_tid ))
                {
                    if (ev.mouse_x != ww->host_x || ev.mouse_y != ww->host_y) ww->on_part = FALSE;
                    sync_wine_window_from_host_geometry(
                        ww, ev.mouse_x, ev.mouse_y,
                        ww->host_w, ww->host_h, SWP_NOSIZE );
                }
                break;

            case 24: /* EVENT_SYSCOMMAND: the button in the title bar, a double click there, a drop at the upper edge ...: the program does it itself */
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                if (!ev.button) server_shim_post_message( hwnd_val, WM_SYSCOMMAND, ev.key, MAKELPARAM( ev.mouse_x, ev.mouse_y ) );
                else if (wm_window_owned_by_current_thread( ww, current_tid ))
                {
                    extern void myos_window_drop_maximized( HWND hwnd, POINT back );
                    HWND dropped = ww->hwnd;
                    wine_wm_window_t *now;
                    RECT at = { ev.mouse_dx, ev.mouse_dy, ev.mouse_dx, ev.mouse_dy };
                    POINT back;
                    UINT old_ctx = set_thread_dpi_awareness_context( get_window_dpi_awareness_context( dropped ) );
                    at = raw_to_own( dropped, at );
                    back.x = at.left; back.y = at.top;
                    myos_window_drop_maximized( dropped, back );
                    set_thread_dpi_awareness_context( old_ctx );
                    if ((now = find_wm_window( dropped )) && (now->style & WS_MAXIMIZE))
                    {
                        now->maximized_sent = 0;                /* the place it goes back to is another one now */
                        send_frame_state( now );
                    }
                }
                break;

            case 23: /* EVENT_DISPLAY: the screen has another size (WM_DISPLAYCHANGE comes from the window server) */
            {
                extern void myos_shim_screen_changed( int tell );
                extern MINMAXINFO get_min_max_info( HWND hwnd );
                DWORD style = NtUserGetWindowLongW( ww->hwnd, GWL_STYLE );
                myos_get_fb_info( &fb_info );
                myos_shim_screen_changed( 1 );
                if ((style & (WS_MAXIMIZE | WS_MINIMIZE)) == WS_MAXIMIZE)                       /* it fills the screen as it is now */
                {
                    MINMAXINFO room = get_min_max_info( ww->hwnd );
                    NtUserSetWindowPos( ww->hwnd, 0, room.ptMaxPosition.x, room.ptMaxPosition.y, room.ptMaxSize.x, room.ptMaxSize.y, SWP_NOZORDER | SWP_NOACTIVATE );
                }
                break;
            }

            case 21: /* EVENT_ACTIVATE: the window has the keyboard now; Shift, Ctrl and Alt as they are held */
            {
                extern void myos_shim_sync_modifiers( unsigned int held, unsigned int locks );
                int now = myos_input_ctl( 3, 0 ), held = now >> 4;
                if (held >= 0 && (held & 0x20) && kbd_layouts[kbd_active( TRUE )].altgr) held |= 4;       /* AltGr is Ctrl and Alt */
                if (now >= 0) myos_shim_sync_modifiers( held, now & 7 );
                ww->keyboard = 1;
                if (!ev.button) server_shim_post_message( hwnd_val, WM_WINE_MYOS_KEYBOARD, 0, 0 );        /* (after a press the program activates it itself) */
                break;
            }

            case EVENT_FOCUS:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                server_shim_post_message( hwnd_val, 0x0007 /* WM_SETFOCUS */, 0, 0 );
                break;

            case EVENT_BLUR:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                server_shim_post_message( hwnd_val, 0x0008 /* WM_KILLFOCUS */, 0, 0 );
                break;

            case EVENT_RESTORE:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                /* The program minimized itself (its own caption button, ShowWindow): the
                 * window really is iconic for Wine (WS_MINIMIZE, icon-sized rect).  The
                 * host-side "fast show" only undoes a host-side hide - picked from the
                 * taskbar, Firefox came back as a full-size frame with the 160-pixel icon
                 * window painted in its corner (2026-11-10).  Ask the window to restore
                 * itself like the Windows taskbar does. */
                if (NtUserGetWindowLongW( ww->hwnd, GWL_STYLE ) & WS_MINIMIZE)
                {
                    ww->host_minimized = 0;
                    ww->host_restore_pending = 0;
                    /* A window that a dialog has disabled ignores system commands: Chrome with its
                     * sign-in dialog open stayed the 160-pixel icon window for good when it had been
                     * minimized from the taskbar (2026-12-22). */
                    if ((NtUserGetWindowLongW( ww->hwnd, GWL_STYLE ) & 0x08000000 /* WS_DISABLED */) &&
                        wm_window_owned_by_current_thread( ww, current_tid ))
                        NtUserShowWindow( ww->hwnd, SW_RESTORE );
                    else
                        server_shim_post_message( hwnd_val, 0x0112 /* WM_SYSCOMMAND */, 0xF120 /* SC_RESTORE */, 0 );
                }
                else if (wm_window_owned_by_current_thread( ww, current_tid ))
                    send_wm_visibility_window( ww->hwnd, ww, TRUE, FALSE, "taskbar_restore" );
                break;

            case EVENT_MINIMIZE:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                /* This event is drained on the creating thread. Let Wine
                 * update its local window and surface along with the server. */
                if (wm_window_owned_by_current_thread( ww, current_tid ))
                    NtUserShowWindow( ww->hwnd, SW_MINIMIZE );
                break;

            case EVENT_SYSTEM_MENU:
                flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                             &pending_mouse_move_valid );
                DbgPrint("[DRV] WM system menu hwnd=%p at=(%d,%d)\n",
                         ww->hwnd, ev.mouse_x, ev.mouse_y);
                /* Host WM has already identified the Wine-drawn system icon.
                 * Use Wine's explicit popup-system-menu path so a native host
                 * click opens the menu even without a queued NC button-up. */
                server_shim_post_message( hwnd_val, WM_POPUPSYSTEMMENU, 0,
                                          make_screen_lparam( ev.mouse_x,
                                                              ev.mouse_y ));
                break;
            }
            input_release( hold );

            /* Some Wine paths invoked while delivering hardware input can re-enter
             * window management. Keep the loop anchored by HWND instead of trusting
             * a register-held ww pointer across those calls. */
            if (event_hwnd)
            {
                wine_wm_window_t *live_ww = find_wm_window( (HWND)event_hwnd );
                if (live_ww) ww = live_ww;
                else
                {
                    ww = NULL;
                    pending_mouse_move_valid = FALSE;
                    break;
                }
            }
        }
        flush_pending_wm_mouse_move( ww, &pending_mouse_move,
                                     &pending_mouse_move_valid );
        if (!event_budget) return TRUE;
    }
    return had_events;
}

/* Input wake-up for a thread's message wait.
 *
 * The window manager puts mouse and keyboard events into a message queue per window; nothing
 * signalled the thread that owns the window, so a waiting thread only saw them at its next poll
 * (100 ms in a process's first minutes, 500 ms later) - and a MsgWaitForMultipleObjects with a
 * handle of the program's own and no time limit has no poll at all: Open Salamander's menu loop
 * waits that way, and a press beside its menu was noticed seconds later or never.  A message
 * queue is waitable through a kernel handle, so the wait takes the queues of the thread's own
 * windows along (wine_src/dlls/win32u/message.c wait_message). */
unsigned int myos_driver_input_wait_handles( HANDLE *out, unsigned int max )
{
    unsigned int n = 0;
    int i, count = wm_window_snapshot_count();
    uint32_t current_tid;

    if (!out || !max || count <= 0) return 0;
    current_tid = myos_driver_current_tid();
    for (i = 0; i < count && n < max; i++)
    {
        wine_wm_window_t *ww = wm_window_at( i );

        if (!is_live_wm_window_ptr( ww, "input_wait_handles" )) continue;
        if (ww->wm_event_qid < 0) continue;
        if (!ww->owner_tid) ww->owner_tid = hwnd_owner_tid( ww->hwnd );
        if (ww->owner_tid != current_tid) continue;        /* the same windows process_wm_events() drains */
        if (!ww->evq_wait_handle)
        {
            int h = myos_handle_wrap( 9 /* HANDLE_TYPE_MSGQ */, ww->wm_event_qid );
            ww->evq_wait_handle = h > 0 ? h : -1;
        }
        if (ww->evq_wait_handle > 0) out[n++] = (HANDLE)(intptr_t)ww->evq_wait_handle;
    }
    return n;
}

/* which window a wake-up handle belongs to and what its queue delivered so far (first 8 lines per
 * process): a queue that keeps a message wait awake is named with it */
static void input_wake_report( HANDLE handle, const char *what )
{
    static int logged;
    int i, count = wm_window_snapshot_count();

    if (logged >= 8) return;
    for (i = 0; i < count; i++)
    {
        wine_wm_window_t *ww = wm_window_at( i );
        char line[400], cls_name[64];
        int n, t;

        if (!is_live_wm_window_ptr( ww, "input_wake_report" )) continue;
        if (ww->evq_wait_handle <= 0 || (HANDLE)(intptr_t)ww->evq_wait_handle != handle) continue;
        logged++;
        n = snprintf( line, sizeof(line), "[DRV-INPUT-WAKE] pid %u tid %u: %s from the event queue %d of hwnd %p (%s, wm window %u, owner tid %u); events taken by type:",
                      (unsigned)GetCurrentProcessId(), (unsigned)GetCurrentThreadId(), what, ww->wm_event_qid, ww->hwnd,
                      hwnd_debug_class_name( ww->hwnd, cls_name, sizeof(cls_name) ), ww->wm_window_id, ww->owner_tid );
        for (t = 0; t < 24 && n < (int)sizeof(line) - 16; t++)
            if (ww->evq_taken[t]) n += snprintf( line + n, sizeof(line) - n, " %d:%u", t, ww->evq_taken[t] );
        if (n < (int)sizeof(line) - 2) { line[n++] = 10; line[n] = 0; }
        myos_print( line );
        return;
    }
}

/* the wait returned for one of those queues: the next poll must not be held back as "just
 * looked, was empty" */
void myos_driver_input_woken( HANDLE handle )
{
    static volatile LONG wakes;
    static uint64_t window_start_us;
    struct ntuser_thread_info *thread = NtUserGetThreadInfo();
    uint64_t now_us = myos_timer_get_monotonic_us();

    if (thread) thread->driver_data = 0;
    /* 300 wake-ups in 5 s is more than a pointer in motion makes: say which queue */
    if (now_us - window_start_us >= 5000000ULL) { window_start_us = now_us; wakes = 0; }
    if (InterlockedIncrement( &wakes ) == 300) input_wake_report( handle, "300 wake-ups in under 5 s" );
}

/* a message wait was woken 64 times in a row by this queue without anything for the wait coming
 * of it */
void myos_driver_input_stuck( HANDLE handle )
{
    input_wake_report( handle, "64 wake-ups in a row with nothing for the wait" );
}

static BOOL myos_process_events( DWORD mask )
{
    BOOL had_events = FALSE;
    int count = wm_window_snapshot_count();

    /* QS_DRIVER is permanently set so Wine regularly asks us to poll.  When
     * all per-window queues are empty, back off briefly instead of issuing an
     * empty try_recv syscall on every message-pump check. */
    if (count > 0) {
        uint64_t now_us = myos_timer_get_monotonic_us();
        /* Each thread drains its own windows. An idle worker must not extend
         * the interval for a different thread with pending input. */
        struct ntuser_thread_info *thread = NtUserGetThreadInfo();
        if (now_us >= thread->driver_data) {
            had_events = process_wm_events();
            thread->driver_data = had_events ? 0 : now_us + MYOS_WM_EMPTY_EVENT_POLL_INTERVAL_US;
        }
    }

    /* A process without a window gets nothing here - and leaves the console's keys alone: they were thrown away, so a
     * console program lost what was typed while one of its threads looked for messages (PowerShell's Start-Sleep, every
     * wait of a thread in a single-threaded apartment; user, 2026-12-24). */

    flush_all_pending_wm_invalidates( FALSE );
    flush_all_pending_wm_moves( FALSE );
    return had_events;
}

/* ========================================================================
 * Misc
 * ======================================================================== */

static void myos_beep( void )
{
}

/* The size of the screen this program has set for itself (sysparams.c own_mode; 0 = none): the window manager shows a window that fills it on the whole screen.
 * It is told when there is a connection to it. */
static int own_screen_w, own_screen_h;
static void tell_own_screen( void )
{
    wm_cmd_geometry_t cmd = {0};

    if (wm_cmd_qid < 0) return;
    cmd.hdr.cmd = WM_CMD_OWN_SCREEN;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.w = own_screen_w;
    cmd.h = own_screen_h;
    myos_msgq_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

static LONG myos_change_display_settings( LPDEVMODEW displays, LPCWSTR primary,
                                           HWND hwnd, DWORD flags, LPVOID param )
{
    int w = 0, h = 0;

    if (displays && displays->dmSize)           /* one monitor: the first one */
    {
        myos_get_fb_info( &fb_info );
        w = displays->dmPelsWidth;
        h = displays->dmPelsHeight;
        if (w == (int)fb_info.width && h == (int)fb_info.height) w = h = 0;
    }
    if (w != own_screen_w || h != own_screen_h)
    {
        own_screen_w = w;
        own_screen_h = h;
        tell_own_screen();
    }
    return 0; /* DISP_CHANGE_SUCCESSFUL */
}

static BOOL myos_create_desktop( const WCHAR *name, UINT width, UINT height )
{
    return TRUE;
}

static void myos_thread_detach( void )
{
}

/* ========================================================================
 * Keyboard driver stubs — return sentinel values so Wine uses built-in
 * US keyboard tables (kbdus_tables) as fallback.
 * ======================================================================== */

static BOOL myos_activate_keyboard_layout( HKL layout, UINT flags )
{
    return TRUE;
}

static INT myos_get_key_name_text( LONG lparam, LPWSTR buffer, INT size )
{
    return -1; /* win32u's tables have the names (0 meant: this key has none, and shortcuts had no text) */
}

static UINT myos_get_keyboard_layout_list( INT size, HKL *layouts )
{
    if (layouts && size > 0)
        layouts[0] = myos_driver_keyboard_layout();
    return 1;
}

static UINT myos_map_virtual_key( UINT code, UINT type, HKL layout )
{
    int active = kbd_active( FALSE ), c, i;
    static const BYTE none[256];
    if (type != MAPVK_VK_TO_CHAR || (code >= 'A' && code <= 'Z')) return -1; /* sentinel: use Wine fallback */
    c = kbd_vk_char( kbd_of_hkl( layout, active ), code, 0, none );
    if (!c || (i = c & 0xffff) < 32) return -1;
    return i | (c & KBD_ACCENT ? 0x80000000 : 0);
}

static INT myos_to_unicode_ex( UINT virt, UINT scan, const BYTE *state,
                                LPWSTR str, int size, UINT flags, HKL layout )
{
    if (!state || !str) return -2; /* sentinel: use Wine fallback */
    return kbd_to_unicode( kbd_of_hkl( layout, kbd_active( FALSE ) ), virt, scan, state, str, size, flags );
}

static SHORT myos_vk_key_scan( WCHAR ch, HKL layout )
{
    return -256; /* sentinel: use Wine fallback */
}

static const void *myos_kbd_layer_descriptor( HKL layout )
{
    int i = kbd_of_hkl( layout, kbd_active( FALSE ) );
    return i == 1 ? NULL : kbd_tables_of( i ); /* NULL: win32u's American tables */
}

static void myos_release_kbd_tables( const void *tables )
{
}

/* ========================================================================
 * Driver initialization
 * ======================================================================== */

static struct user_driver_funcs myos_user_driver;

void myos_driver_init( void )
{
    if (driver_initialized) {
        wine_startup_log_event("myos_driver_init skipped already initialized");
        return;
    }

    wine_startup_log_event("myos_driver_init enter");

    memset( &myos_user_driver, 0, sizeof(myos_user_driver) );

    /* Display */
    myos_user_driver.pUpdateDisplayDevices = myos_update_display_devices;
    myos_user_driver.pChangeDisplaySettings = myos_change_display_settings;

    /* Windowing */
    myos_user_driver.pCreateDesktop = myos_create_desktop;
    myos_user_driver.pCreateWindow = myos_create_window;
    myos_user_driver.pDestroyWindow = myos_destroy_window;
    myos_user_driver.pSetDesktopWindow = myos_set_desktop_window;
    myos_user_driver.pActivateWindow = myos_activate_window;
    myos_user_driver.pCreateWindowSurface = myos_create_window_surface;
    myos_user_driver.pWindowPosChanged = myos_window_pos_changed;
    myos_user_driver.pWindowPosChanging = myos_window_pos_changing;
    myos_user_driver.pShowWindow = myos_show_window;
    myos_user_driver.pSetWindowText = myos_set_window_text;
    myos_user_driver.pSetWindowStyle = myos_set_window_style;

    /* Cursor */
    myos_user_driver.pSetCursor = myos_set_cursor;
    myos_user_driver.pDestroyCursorIcon = myos_destroy_cursor_icon;
    myos_user_driver.pGetCursorPos = myos_get_cursor_pos;
    myos_user_driver.pSetCursorPos = myos_set_cursor_pos;
    myos_user_driver.pClipCursor = myos_clip_cursor;

    /* Keyboard */
    myos_user_driver.pActivateKeyboardLayout = myos_activate_keyboard_layout;
    myos_user_driver.pGetKeyNameText = myos_get_key_name_text;
    myos_user_driver.pGetKeyboardLayoutList = myos_get_keyboard_layout_list;
    myos_user_driver.pMapVirtualKeyEx = myos_map_virtual_key;
    myos_user_driver.pToUnicodeEx = myos_to_unicode_ex;
    myos_user_driver.pVkKeyScanEx = myos_vk_key_scan;
    myos_user_driver.pKbdLayerDescriptor = (void *)myos_kbd_layer_descriptor;
    myos_user_driver.pReleaseKbdTables = (void *)myos_release_kbd_tables;

    /* Input */
    myos_user_driver.pProcessEvents = myos_process_events;
    myos_user_driver.pWindowMessage = myos_window_message;

    /* OpenGL */
    myos_user_driver.pOpenGLInit = myos_opengl_init;

    /* Misc */
    myos_user_driver.pBeep = myos_beep;
    myos_user_driver.pThreadDetach = myos_thread_detach;

    __wine_set_user_driver( &myos_user_driver, 108 /* WINE_GDI_DRIVER_VERSION */ );
    wine_startup_log_event("myos_driver_init __wine_set_user_driver done");

    driver_initialized = 1;
    wine_startup_log_event("myos_driver_init leave");
}

/* GetConsoleWindow() names the window of the program's console by a number ntdll makes of the console's own, (console + 1) << 16 | 0x12
 * (ntdll_myos_console.c).  The window is TERMINAL.EXE's; showing, hiding and raising it (0x80) are wishes it carries out. */
__declspec(dllimport) int myos_console_get_info( void *info );
__declspec(dllimport) long long myos_console_ctl( unsigned long long op, unsigned long long a, unsigned long long b, unsigned long long c );
BOOL myos_console_window_show( HWND hwnd, INT cmd, int *was_visible )
{
    static int visible = 1;
    struct { int cols, rows, cursor_x, cursor_y, flags; } ci;                       /* myos_console_info_t */
    ULONG_PTR h = (ULONG_PTR)hwnd;

    if ((h & 0xffff) != 0x12 || !(h >> 16 & 0xffff)) return FALSE;
    if (myos_console_get_info( &ci ) != 0 || (ci.flags & 0x24) || ((unsigned int)ci.flags >> 8 & 0xffff) != (h >> 16 & 0xffff)) return FALSE;
    *was_visible = visible;
    if (cmd != 0x80) visible = cmd != SW_HIDE;
    myos_console_ctl( 7 /* MYOS_CONSOLE_SHOW */, cmd & 0xff, 0, 0 );
    return TRUE;
}
