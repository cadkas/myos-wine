/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* myos_layer.h - pictures of a graphics process straight to the window manager (included by myos_driver.c, 2026-12-24).
 *
 * Chrome, Edge, WebView2, Electron: a process of its own draws what a window shows and presents it into the browser's window (or into
 * a child window it has made there).  The finished picture lies in shared memory the graphics card has written, and the window manager
 * takes it from there (userland/gui/layers.c).  Before, it went into a surface of the graphics process, into shared memory, into
 * the browser's window surface and into the window's canvas: four times 32 MB for each picture of a 4K window.
 *
 * How the two find each other: the graphics process posts WM_MYOS_LAYER_ATTACH to the top-level window (its process id, the window it
 * draws into, a number).  The driver there checks that this window is in here and that its program has started the process (or that
 * the window is the process's own), tells the window manager that the process may put pictures there, and leaves the window's number
 * in the property MyOSLayer.  From then on the
 * graphics process sends its pictures itself; each comes back by its name (token) when the next one is on the screen.
 *
 * A program's own window can have such a picture, too (2026-12-27 where a picture is a surface of a virtual machine's display
 * adapter: __myos_picture; since 2026-12-31 the pictures of Windows' display drivers as well: a copy of 32 MB less for each one in 4K).  As its own drawing would not be seen under it, that is done while pictures follow each other quickly and
 * nothing else is painted there; the window manager makes the last one the window's own when no other has come for a second. */
#include "present_place.h"
#include "../../userland/svga_uapi.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#define WM_MYOS_LAYER_ATTACH (WM_WINE_FIRST_DRIVER_MSG + 0x42)
#define WM_CMD_LAYER_ALLOW   46                  /* userland/gui/wm_proto.h */
#define WM_CMD_LAYER_PICTURE 47
#define WM_REPLY_LAYER       110
#define LAYER_ADAPTER        0x80000000u
#define LAYER_UNLESS_NEW     2
#define LAYER_SOON           3                   /* the same, sooner */
typedef struct { wm_cmd_header_t hdr; uint32_t pid; int edge_l, edge_r, edge_b; int glass_top; uint32_t glass_color; } layer_allow_cmd_t;
typedef struct { wm_cmd_header_t hdr; uint32_t section, pitch; int x, y, w, h, sx, sy; uint32_t token; } layer_picture_cmd_t;
typedef struct { uint32_t reply_type, token, status; } layer_reply_t;

/* why a picture goes the old way: the first lines of each process */
static void layer_note( const char *what, HWND hwnd, unsigned int a, unsigned int b )
{
    static LONG lines;
    char line[160];
    if (InterlockedIncrement( &lines ) > 24) return;
    snprintf( line, sizeof(line), "[LAYER] pid %d window %x: %s (%x, %x)\n", (int)myos_get_pid(), (unsigned int)(UINT_PTR)hwnd, what, a, b );
    myos_print( line );
}

/* ---- the window's program ---- */

static void layer_allow_send( wine_wm_window_t *ww )
{
    layer_allow_cmd_t cmd;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_LAYER_ALLOW;
    cmd.hdr.window_id = wm_window_id_checked( ww, "layer" );
    if (!cmd.hdr.window_id || wm_cmd_qid < 0) return;
    cmd.hdr.reply_qid = -1;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.pid = ww->layer_pid;
    cmd.edge_l = ww->edge_l; cmd.edge_r = ww->edge_r; cmd.edge_b = ww->edge_b;
    if (ww->backdrop) { cmd.glass_top = ww->glass_top; cmd.glass_color = ww->glass_color; }
    myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) );
}

/* the process that started this one, 0 = not known */
static DWORD layer_parent_of( DWORD pid )
{
    PROCESS_BASIC_INFORMATION info;
    OBJECT_ATTRIBUTES attr;
    CLIENT_ID id;
    HANDLE process;
    DWORD ret = 0;

    InitializeObjectAttributes( &attr, NULL, 0, 0, NULL );
    id.UniqueProcess = ULongToHandle( pid ); id.UniqueThread = 0;
    if (NtOpenProcess( &process, PROCESS_QUERY_LIMITED_INFORMATION, &attr, &id )) return 0;
    if (!NtQueryInformationProcess( process, ProcessBasicInformation, &info, sizeof(info), NULL )) ret = (DWORD)info.InheritedFromUniqueProcessId;
    NtClose( process );
    return ret;
}

static LRESULT layer_attach( HWND hwnd, WPARAM wparam, LPARAM lparam )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    HWND child = (HWND)(ULONG_PTR)(uint32_t)lparam;
    DWORD pid = (DWORD)wparam, real = 0;

    if (!ww || ww->dying || !pid || ww->layered_active || ww->alpha_sent_plus1 >= 2)
    {
        layer_note( "asked, but the window is no opaque one of ours", hwnd, pid, ww ? ww->alpha_sent_plus1 | ww->layered_active << 4 : ~0u );
        return 0;
    }
    if (!NtUserGetWindowThread( child, &real ) || NtUserGetAncestor( child, GA_ROOT ) != hwnd || (real != pid && layer_parent_of( pid ) != real))
    {
        layer_note( "asked by a process its program has not started, or for a window that is not in here", hwnd, pid, real );
        return 0;
    }
    /* a window that shines through (menus with round corners): the window manager has to blend it, from its canvas */
    if (NtUserGetWindowLongW( hwnd, GWL_EXSTYLE ) & 0x00080000L /* WS_EX_LAYERED */) return 0;
    if ((ww->style & WS_POPUP_) && (ww->style & WS_CAPTION_) != WS_CAPTION_ && !ww->backdrop && NtUserGetProp( hwnd, L"MyOSDwmGlass" )) return 0;
    if (ww->layer_pid && ww->layer_pid != pid && myos_task_alive( ww->layer_pid )) return 0;        /* one process per window */
    ww->layer_pid = pid;
    layer_allow_send( ww );
    layer_note( "its graphics process may put pictures in", hwnd, pid, ww->wm_window_id );
    NtUserSetProp( hwnd, L"MyOSLayer", (HANDLE)(((ULONG_PTR)lparam >> 32 << 32) | ww->wm_window_id) );
    return 0;
}

/* ---- the graphics process ---- */

struct layer_root
{
    HWND     root, child;                        /* the top-level window; the one we draw into (often the same) */
    uint32_t window_id;                          /* 0 = not allowed (yet) */
    uint32_t number;                             /* of our last question */
    int      asked;                              /* questions without an answer */
    uint64_t next_ask_us, placed_us, used_us;
    int      pw, ph;                             /* the picture's size the place was worked out for */
    int      ok, x, y, w, h, sx, sy;
    int      shown;                              /* a picture of ours is on it */
    /* a window of this process: */
    int      own, follow;                        /* so many pictures have followed each other quickly */
    uint64_t follow_us, off_us;                  /* since then; the old way until then */
    int      drops;                              /* how often something was painted over it */
    int      told_clear;                         /* the log says that its pictures have transparency */
    volatile LONG painted;
};
static struct layer_root layer_roots[8];
static struct { uint32_t token; HWND child; } layer_out[24];       /* pictures the window manager has */
static uint32_t layer_back[24];                                    /* names of the ones that came back */
static volatile LONG layer_users;                                  /* roots in use: most programs have none */
static pthread_mutex_t layer_mutex = PTHREAD_MUTEX_INITIALIZER;
static int layer_qid = -1, layer_wait_handle;

static void layer_command( const struct layer_root *r, uint32_t section, uint32_t pitch, uint32_t token, int *sent )
{
    layer_picture_cmd_t cmd;
    int k;
    memset( &cmd, 0, sizeof(cmd) );
    cmd.hdr.cmd = WM_CMD_LAYER_PICTURE;
    cmd.hdr.window_id = r->window_id;
    cmd.hdr.reply_qid = layer_qid;
    cmd.hdr.sender_pid = (uint32_t)wm_client_pid;
    cmd.section = section; cmd.pitch = pitch; cmd.token = token;
    cmd.x = r->x; cmd.y = r->y; cmd.w = r->w; cmd.h = r->h; cmd.sx = r->sx; cmd.sy = r->sy;
    for (k = 0; k < 20; k++)
    {
        if (myos_msgq_try_send( wm_cmd_qid, 1, &cmd, sizeof(cmd) ) >= 0) { *sent = 1; return; }
        NtDelayExecution( FALSE, &(LARGE_INTEGER){ .QuadPart = -10000 } );
    }
    *sent = 0;
}

static void layer_name_back( uint32_t token )
{
    int i;
    for (i = 0; i < (int)ARRAY_SIZE(layer_back); i++) if (!layer_back[i]) { layer_back[i] = token; return; }
}

/* what the window manager gave back (with the mutex) */
static void layer_collect(void)
{
    layer_reply_t rep;
    unsigned int type, from;
    int i, j;

    if (layer_qid < 0) return;
    while (myos_msgq_try_recv( layer_qid, 0, &rep, sizeof(rep), &type, &from ) >= (int)sizeof(rep))
    {
        if (rep.reply_type != WM_REPLY_LAYER) continue;
        for (i = 0; i < (int)ARRAY_SIZE(layer_out); i++)
        {
            if (!layer_out[i].child || layer_out[i].token != rep.token) continue;
            if (rep.status)                      /* no such window any more, or not allowed: ask again, the old way until then */
                for (j = 0; j < (int)ARRAY_SIZE(layer_roots); j++)
                    if (layer_roots[j].child == layer_out[i].child && layer_roots[j].own)
                    {                            /* (or, in a window of ours: it has become the window's own) */
                        layer_roots[j].shown = 0; layer_roots[j].follow = 0;
                        if (rep.status == 1) layer_roots[j].window_id = 0;
                    }
                    else if (layer_roots[j].child == layer_out[i].child)
                    {
                        layer_roots[j].window_id = 0; layer_roots[j].shown = 0;
                        layer_roots[j].next_ask_us = myos_timer_get_monotonic_us() + 500000;
                    }
            layer_name_back( layer_out[i].token );
            layer_out[i].child = 0; layer_out[i].token = 0;
            break;
        }
    }
}

/* the window manager has at most `keep` pictures of this window after this; one that does not answer for 100 ms has lost them */
void myos_layer_wait( HWND child, int keep )
{
    uint64_t end = myos_timer_get_monotonic_us() + 100000;
    for (;;)
    {
        int i, n = 0, late = myos_timer_get_monotonic_us() >= end;
        pthread_mutex_lock( &layer_mutex );
        layer_collect();
        for (i = 0; i < (int)ARRAY_SIZE(layer_out); i++) if (layer_out[i].child == child) n++;
        if (n > keep && late)
            for (i = 0; i < (int)ARRAY_SIZE(layer_out); i++)
                if (layer_out[i].child == child) { layer_name_back( layer_out[i].token ); layer_out[i].child = 0; layer_out[i].token = 0; }
        pthread_mutex_unlock( &layer_mutex );
        if (n <= keep || late) return;
        if (layer_wait_handle > 0) NtWaitForSingleObject( (HANDLE)(ULONG_PTR)layer_wait_handle, FALSE, &(LARGE_INTEGER){ .QuadPart = -200000 } );
        else NtDelayExecution( FALSE, &(LARGE_INTEGER){ .QuadPart = -10000 } );
    }
}

/* names of pictures that are not needed any more; returns how many */
int myos_layer_returned( UINT *tokens, int max )
{
    int i, n = 0;
    if (!layer_users && layer_qid < 0) return 0;
    pthread_mutex_lock( &layer_mutex );
    layer_collect();
    for (i = 0; i < (int)ARRAY_SIZE(layer_back) && n < max; i++) if (layer_back[i]) { tokens[n++] = layer_back[i]; layer_back[i] = 0; }
    pthread_mutex_unlock( &layer_mutex );
    return n;
}

static void layer_take_away( struct layer_root *r )
{
    int sent;
    if (r->shown && r->window_id) layer_command( r, 0, 0, 0, &sent );
    r->shown = 0;
}

/* a window of ours is hidden, moved or gone (gone: it is forgotten) */
static void layer_child_changed( HWND hwnd, BOOL hidden, BOOL gone )
{
    int i;
    if (!layer_users) return;
    pthread_mutex_lock( &layer_mutex );
    for (i = 0; i < (int)ARRAY_SIZE(layer_roots); i++)
    {
        struct layer_root *r = &layer_roots[i];
        if (r->child != hwnd) continue;
        r->placed_us = 0;
        if (hidden || gone) layer_take_away( r );
        if (gone) { memset( r, 0, sizeof(*r) ); InterlockedDecrement( &layer_users ); }
    }
    pthread_mutex_unlock( &layer_mutex );
}

/* a length at the window's scale on the screen */
static int layer_scale( int v, unsigned int raw, unsigned int dpi ) { return raw == dpi ? v : (int)(((LONGLONG)v * raw + (v < 0 ? -(int)(dpi / 2) : (int)(dpi / 2))) / (int)dpi); }

/* the part of the window that is seen, if that is one rectangle */
static BOOL layer_work_out( struct layer_root *r, int w, int h )
{
    struct layer_rect vis[2], win, top;
    unsigned int top_win = 0, paint, total, got = 0, dpi = NtUserGetDpiForWindow( r->child ), raw = myos_raw_system_dpi();

    r->placed_us = myos_timer_get_monotonic_us(); r->pw = w; r->ph = h; r->ok = 0;
    if (dpi != raw && (!r->own || !dpi)) return FALSE;
    memset( &win, 0, sizeof(win) ); memset( &top, 0, sizeof(top) );
    if (myos_win32u_get_visible_region_fast( (unsigned int)(ULONG_PTR)r->child, DCX_CACHE | DCX_CLIPSIBLINGS |
                                             (NtUserGetWindowLongW( r->child, GWL_STYLE ) & WS_CLIPCHILDREN ? DCX_CLIPCHILDREN : 0), vis, sizeof(vis),
                                             &top_win, &win, &top, &paint, &total, &got ) || got != sizeof(vis[0])) return FALSE;
    if (top_win != (unsigned int)(ULONG_PTR)r->root) return FALSE;
    r->x = layer_scale( vis[0].left - top.left, raw, dpi ); r->y = layer_scale( vis[0].top - top.top, raw, dpi );
    r->sx = layer_scale( vis[0].left - win.left, raw, dpi ); r->sy = layer_scale( vis[0].top - win.top, raw, dpi );
    r->w = layer_scale( vis[0].right - win.left, raw, dpi ) - r->sx; r->h = layer_scale( vis[0].bottom - win.top, raw, dpi ) - r->sy;
    if (r->w > w - r->sx) r->w = w - r->sx;
    if (r->h > h - r->sy) r->h = h - r->sy;
    return r->ok = r->sx >= 0 && r->sy >= 0 && r->w > 0 && r->h > 0;
}

/* A window of this process: may a picture lie on it now?  (with the mutex) */
static BOOL layer_own_ready( struct layer_root *r, uint64_t now )
{
    wine_wm_window_t *ww = find_wm_window( r->root );
    DWORD me = (DWORD)myos_get_pid();

    if (InterlockedExchange( &r->painted, 0 ))   /* the program has painted there: its pictures go the old way for a while */
    {
        layer_take_away( r );
        r->off_us = now + (r->drops < 4 ? 3000000ull << r->drops : ~0ull >> 2); r->drops++; r->follow = 0;
        layer_note( "painted over by its program, the old way for a while", r->child, r->drops, 0 );
    }
    if (now - r->used_us > 250000) { r->follow = 0; r->follow_us = now; }
    r->follow++;
    if (!ww || ww->dying || ww->layered_active || ww->saved_canvas || ww->alpha_sent_plus1 >= 2 || now < r->off_us ||
        (NtUserGetWindowLongW( r->root, GWL_EXSTYLE ) & 0x00080000L /* WS_EX_LAYERED */) || (ww->layer_pid && ww->layer_pid != me && myos_task_alive( ww->layer_pid )))
    {
        layer_take_away( r );
        return FALSE;
    }
    if (!r->shown && (r->follow < 5 || now - r->follow_us < 250000)) return FALSE;
    if (!r->window_id || ww->layer_pid != me || r->window_id != ww->wm_window_id)
    {
        ww->layer_pid = me;
        layer_allow_send( ww );
        r->window_id = ww->wm_window_id;
        if (!r->shown) layer_note( "its program puts pictures in", r->child, me, r->window_id );
    }
    return r->window_id != 0;
}

/* The window's program has painted a part of its window, with GDI (called while its surface goes into the canvas, before that is done): is a picture of ours there?  The
 * rectangle often holds more than what was painted.  No NtUser* call in here, and no waiting for a lock: the caller may have the USER lock, and layer_mutex is held around such calls. */
static void layer_painted( const wine_wm_window_t *ww, const RECT *part, const BITMAPINFO *info, const void *bits )
{
    int i, y;
    if (!layer_users || ww->layer_pid != (DWORD)myos_get_pid()) return;
    for (i = 0; i < (int)ARRAY_SIZE(layer_roots); i++)
    {
        struct layer_root *r = &layer_roots[i];
        int x0 = r->x, y0 = r->y, x1 = x0 + r->w, y1 = y0 + r->h, all, plain = 1, stride = info->bmiHeader.biWidth, sent, bh = abs( info->bmiHeader.biHeight );
        struct layer_root c = *r;
        if (!c.own || !c.shown || c.root != ww->hwnd || !c.window_id) continue;
        all = part->left <= x0 && part->top <= y0 && part->right >= x1 && part->bottom >= y1;
        if (x0 < part->left) x0 = part->left;
        if (y0 < part->top) y0 = part->top;
        if (x1 > part->right) x1 = part->right;
        if (y1 > part->bottom) y1 = part->bottom;
        if (x1 > stride) x1 = stride;
        if (y1 > bh) y1 = bh;
        if (x1 > (int)ww->canvas_w) x1 = (int)ww->canvas_w;
        if (y1 > (int)ww->canvas_h) y1 = (int)ww->canvas_h;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 <= x0 || y1 <= y0) continue;
        for (y = y0; y < y1; y++)                /* the same as last time: something beside it was painted */
            if (memcmp( (const uint32_t *)bits + (size_t)y * stride + x0, ww->canvas + (size_t)y * ww->canvas_w + x0, (size_t)(x1 - x0) * 4 )) break;
        if (y == y1) continue;
        if (all)                                 /* one colour: only cleared before the next picture */
        {
            const uint32_t *px = (const uint32_t *)bits;
            uint32_t first = px[(size_t)y0 * stride + x0] & 0xffffff;
            for (y = y0; y < y1 && plain; y += (y1 - y0) / 8 + 1)
                for (int x = x0; x < x1 && plain; x += (x1 - x0) / 32 + 1) plain = (px[(size_t)y * stride + x] & 0xffffff) == first;
        }
        if (all && plain) layer_command( &c, 0, LAYER_UNLESS_NEW, 0, &sent );
        else
        {
            InterlockedExchange( &r->painted, 1 );
            layer_command( &c, 0, 0, 0, &sent );
        }
    }
}

/* This process has painted into the other program's window with GDI: Intel's driver shows the first picture of each new size that way.  A picture of ours that lies over
 * the place goes, unless the next one comes at once.  No waiting for a lock, as above. */
static void layer_far_painted( HWND root, const RECT *part )
{
    int i, sent;
    if (!layer_users) return;
    for (i = 0; i < (int)ARRAY_SIZE(layer_roots); i++)
    {
        struct layer_root c = layer_roots[i];
        if (c.own || !c.shown || !c.window_id || c.root != root) continue;
        if (part->left >= c.x + c.w || part->right <= c.x || part->top >= c.y + c.h || part->bottom <= c.y) continue;
        layer_command( &c, 0, LAYER_SOON, 0, &sent );
    }
}

/* Does a picture of this size, presented into hwnd, go straight to the window manager?  own: also when the window belongs to this process (the size the picture has to have on
 * the screen: pw, ph) */
static BOOL layer_place( HWND hwnd, int w, int h, BOOL own, int *pw, int *ph )
{
    static int off = -1;
    struct layer_root *r = NULL;
    uint64_t now = myos_timer_get_monotonic_us();
    BOOL ret = FALSE;
    HWND mine_at = 0;
    RECT at = { 0 };
    int i;

    if (off < 0) { const char *v = myos_getenv( "MYOS_LAYERS" ); off = v && v[0] == '0'; }
    if (off || !hwnd || w <= 0 || h <= 0) return FALSE;
    pthread_mutex_lock( &layer_mutex );
    for (i = 0; i < (int)ARRAY_SIZE(layer_roots); i++) if (layer_roots[i].child == hwnd) r = &layer_roots[i];
    if (!r)
    {
        DWORD pid = 0;
        HWND root = NtUserGetAncestor( hwnd, GA_ROOT );
        if (!root || !NtUserGetWindowThread( root, &pid ) || !pid || (pid == (DWORD)myos_get_pid() && !own))
        {
            layer_note( "not inside another process's window", hwnd, (unsigned int)(UINT_PTR)root, pid );
            goto done;
        }
        for (i = 0; i < (int)ARRAY_SIZE(layer_roots); i++)
        {
            struct layer_root *o = &layer_roots[i];
            if (o->root == root && now - o->used_us < 2000000) goto done;            /* two of ours in one window: only the first */
            if (o->root == root || !r || (r->child && (!o->child || o->used_us < r->used_us))) r = o;
            if (o->root == root) break;
        }
        if (r->child) layer_take_away( r ); else InterlockedIncrement( &layer_users );
        memset( r, 0, sizeof(*r) );
        r->root = root; r->child = hwnd; r->own = pid == (DWORD)myos_get_pid();
        if (wm_cmd_qid < 0) wm_client_init();
        if (layer_qid < 0 && wm_cmd_qid >= 0)
        {
            char name[40];
            snprintf( name, sizeof(name), "wm_layer_%u", (unsigned int)myos_get_pid() );
            layer_qid = myos_msgq_create( name );
            grant_reply_queue_to_wm( layer_qid );
            if (layer_qid >= 0) layer_wait_handle = myos_handle_wrap( 9 /* HANDLE_TYPE_MSGQ */, layer_qid );
        }
    }
    if (r->own && (!own || layer_qid < 0 || wm_cmd_qid < 0 || !layer_own_ready( r, now ))) { r->used_us = now; goto done; }
    r->used_us = now;
    if (layer_qid < 0 || wm_cmd_qid < 0) { layer_note( "no way to the window manager", hwnd, layer_qid, wm_cmd_qid ); goto done; }
    if (pw)
    {
        unsigned int dpi = r->own ? NtUserGetDpiForWindow( hwnd ) : 0, raw = r->own ? myos_raw_system_dpi() : 0;
        RECT mine, scr;
        *pw = w; *ph = h;
        if (dpi != raw)
        {                                        /* a picture that fills the window fills it on the screen too, whatever the rounding says */
            if (!dpi || !NtUserGetClientRect( hwnd, &mine, dpi ) || !NtUserGetClientRect( hwnd, &scr, raw )) goto done;
            *pw = w == mine.right - mine.left ? scr.right - scr.left : layer_scale( w, raw, dpi );
            *ph = h == mine.bottom - mine.top ? scr.bottom - scr.top : layer_scale( h, raw, dpi );
        }
        w = *pw; h = *ph;
        if (w <= 0 || h <= 0) goto done;
    }
    if (!r->window_id && r->number)              /* has the browser answered? */
    {
        ULONG_PTR v = (ULONG_PTR)NtUserGetProp( r->root, L"MyOSLayer" );
        if ((uint32_t)(v >> 32) == r->number) { r->window_id = (uint32_t)v; r->asked = 0; r->placed_us = 0; }
    }
    if (!r->window_id)
    {
        if (now >= r->next_ask_us)
        {
            static LONG serial;
            r->number = ((uint32_t)myos_get_pid() << 16) | ((uint32_t)InterlockedIncrement( &serial ) & 0xffff);
            r->next_ask_us = now + (++r->asked < 5 ? 500000 : 5000000);
            layer_note( "asks", hwnd, (unsigned int)(UINT_PTR)r->root, r->number );
            NtUserPostMessage( r->root, WM_MYOS_LAYER_ATTACH, (WPARAM)myos_get_pid(),
                               (LPARAM)(((ULONG_PTR)r->number << 32) | (uint32_t)(ULONG_PTR)hwnd) );
        }
        goto done;
    }
    if (now - r->placed_us >= 100000 || r->pw != w || r->ph != h)
    {
        layer_work_out( r, w, h );
        /* one can see through it, and that is not glass: what lies below it is in the program's surface only (their_pictures.h) */
        if (r->ok && !r->own && ((ULONG_PTR)NtUserGetProp( hwnd, L"MyOSPictures" ) & 1) && !NtUserGetProp( r->root, L"MyOSDwmGlass" ))
        {
            if (!r->told_clear++) layer_note( "with transparency, over the window's own picture", hwnd, w, h );
            r->ok = 0;
        }
    }
    if (!r->ok)                                  /* something lies over a part of it: the old way */
    {
        if (r->shown) layer_note( "covered in part, or another scale", hwnd, w, h );
        layer_take_away( r );
        goto done;
    }
    ret = TRUE;
    if (r->own) { mine_at = r->root; at.left = r->x; at.top = r->y; at.right = r->x + r->w; at.bottom = r->y + r->h; }
done:
    pthread_mutex_unlock( &layer_mutex );
    if (mine_at) window_surface_set_pictures( mine_at, &at );
    return ret;
}
BOOL myos_layer_place( HWND hwnd, int w, int h ) { return layer_place( hwnd, w, h, FALSE, NULL, NULL ); }
/* the same for a window of this program (2026-12-31; before only in virtual machines): *pw x *ph = the size on the screen */
BOOL myos_layer_own_place( HWND hwnd, int w, int h, int *pw, int *ph ) { return layer_place( hwnd, w, h, TRUE, pw, ph ); }

/* The finished picture in the section MyosDxgA_<section> to the window manager.  FALSE: it did not take it. */
BOOL myos_layer_send( HWND hwnd, UINT section, UINT pitch, UINT token )
{
    int i, sent = 0;
    pthread_mutex_lock( &layer_mutex );
    for (i = 0; i < (int)ARRAY_SIZE(layer_roots); i++)
    {
        struct layer_root *r = &layer_roots[i];
        int k, free_at = -1;
        if (r->child != hwnd || !r->window_id || !r->ok) continue;
        for (k = 0; k < (int)ARRAY_SIZE(layer_out); k++) if (!layer_out[k].child) free_at = k;
        if (free_at < 0) break;
        layer_out[free_at].child = hwnd; layer_out[free_at].token = token;            /* before the answer can come */
        layer_command( r, section, pitch, token, &sent );
        if (sent) r->shown = 1;
        else { layer_out[free_at].child = 0; layer_out[free_at].token = 0; }
        break;
    }
    pthread_mutex_unlock( &layer_mutex );
    return sent;
}

/* Pictures of the OpenGL library in a virtual machine (build/mesa_iris/myos_present.h; svga_window_t in userland/svga_uapi.h) */
int CDECL __myos_picture( svga_window_t *a )
{
    HWND hwnd = (HWND)(ULONG_PTR)a->hwnd;
    switch (a->op)
    {
    case SVGA_WINDOW_PLACE: return layer_place( hwnd, a->w, a->h, TRUE, &a->pw, &a->ph );
    case SVGA_WINDOW_SEND:  return myos_layer_send( hwnd, a->surface | LAYER_ADAPTER, 0, a->token );
    case SVGA_WINDOW_WAIT:
        if (a->keep < 8) myos_layer_wait( hwnd, (int)a->keep );
        a->n = (uint32_t)myos_layer_returned( (UINT *)a->back, (int)ARRAY_SIZE(a->back) );
        return 1;
    }
    return 0;
}
