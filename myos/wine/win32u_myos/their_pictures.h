/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* their_pictures.h - pictures another program shows in a window of ours that one can see through (included by myos_driver.c, 2026-12-30).
 *
 * The graphics process of a web view presents into a window inside our window.  Is its picture opaque, it goes into our window's surface like something
 * painted.  One with transparency (DXGI_ALPHA_MODE_PREMULTIPLIED) must not: what our program paints below it has to be there still when the next one comes
 * (Teams' title bar: the page is empty there, and the program's own colour shows).  Windows' compositor keeps the two apart; here the picture stays in the
 * memory it was given in and is laid over the surface on the way to the canvas.  The window server does not take the place of such pictures out of what
 * our windows may paint (win32srv.c, window_pictures_subtract).  Who shows pictures where: the property MyOSPictures, set by dxgi.dll; its lowest bit says
 * that they have transparency.  Everything here is changed with the surface locked, by the thread the window belongs to. */
#define FOREIGN_PAINT_MAGIC 0x50465957u          /* "WYFP" */
struct foreign_paint_header { unsigned int magic, width, height, reserved; };   /* pixels follow (32 bpp, top-down) */
struct layer_rect { int left, top, right, bottom; };
extern int myos_win32u_get_visible_region_fast( unsigned int window, unsigned int flags, struct layer_rect *rects, unsigned int max_reply,
                                                unsigned int *top_win, struct layer_rect *win_rect, struct layer_rect *top_rect,
                                                unsigned int *paint_flags, unsigned int *total_size, unsigned int *reply_size );
extern unsigned int myos_win32u_sight_number(void);
extern void window_surface_release( struct window_surface *surface );
extern struct window_surface *myos_window_surface( HWND hwnd );        /* dce.c; with a reference */
__declspec(dllimport) int      myos_shm_open(const char *name);
__declspec(dllimport) void    *myos_shm_map(int shm_id);
__declspec(dllimport) int      myos_shm_unmap(int shm_id);
__declspec(dllimport) uint32_t myos_shm_get_size(int shm_id);
static void foreign_shm_name( char *name, size_t size, unsigned int pid, HWND hwnd, unsigned int serial );

struct their_window { HWND hwnd; unsigned int flags; int clear; };
struct their_pictures
{
    struct foreign_paint_header *shm;
    int          shm_id;
    unsigned int pid, serial;
    unsigned int sight;                          /* the places are those of this count of the window server */
    int          windows, clips;
    struct their_window window[4];
    struct { RECT r; int clear; } clip[64];      /* what is seen of them, in the window's pixels */
};

/* the windows of a process below ours that show pictures; -1 = more than we can keep, or another scale */
static int their_windows( HWND parent, DWORD pid, struct their_window *out, int count, int depth )
{
    for (HWND h = NtUserGetWindowRelative( parent, GW_CHILD ); h && count >= 0; h = NtUserGetWindowRelative( h, GW_HWNDNEXT ))
    {
        ULONG_PTR shows = (ULONG_PTR)NtUserGetProp( h, L"MyOSPictures" );
        DWORD owner = 0;

        if (shows && NtUserGetWindowThread( h, &owner ) && owner == pid)
        {
            if (count >= 4 || NtUserGetDpiForWindow( h ) != myos_raw_system_dpi()) return -1;
            out[count].hwnd = h;
            out[count].clear = shows & 1;
            out[count++].flags = DCX_CACHE | (NtUserGetWindowLongW( h, GWL_STYLE ) & WS_CLIPCHILDREN ? DCX_CLIPCHILDREN : 0);
        }
        if (depth < 16) count = their_windows( h, pid, out, count, depth + 1 );
    }
    return count;
}

/* What is seen of them now.  (Asks the window server; no lock of win32u is needed for that.) */
static int their_places( struct their_pictures *t )
{
    unsigned int sight = myos_win32u_sight_number();
    int n = 0;

    for (int i = 0; i < t->windows; i++)
    {
        struct layer_rect vis[64], win, top;
        unsigned int top_win = 0, paint, total, got = 0;

        if (myos_win32u_get_visible_region_fast( (unsigned int)(ULONG_PTR)t->window[i].hwnd, t->window[i].flags, vis, sizeof(vis), &top_win, &win, &top, &paint, &total, &got ))
            continue;                            /* it is gone, or in more than 64 pieces */
        for (unsigned int k = 0; k < got / sizeof(vis[0]) && n < (int)ARRAY_SIZE(t->clip); k++, n++)
        {
            SetRect( &t->clip[n].r, vis[k].left - top.left, vis[k].top - top.top, vis[k].right - top.left, vis[k].bottom - top.top );
            t->clip[n].clear = t->window[i].clear;
        }
    }
    t->clips = n;
    t->sight = sight;
    return n;
}

static void their_draw( wine_wm_window_t *ww, const struct their_pictures *t, const BITMAPINFO *info, const uint32_t *bits, RECT r, int clear )
{
    const int stride = info->bmiHeader.biWidth, height = abs( info->bmiHeader.biHeight ), pw = (int)t->shm->width, ph = (int)t->shm->height;
    const uint32_t *picture = (const uint32_t *)(t->shm + 1);

    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    r.right = min( r.right, min( stride, min( pw, (int)ww->canvas_w ) ));
    r.bottom = min( r.bottom, min( height, min( ph, (int)ww->canvas_h ) ));
    for (int y = r.top; y < r.bottom; y++)
    {
        const uint32_t *below = bits + (size_t)y * stride, *p = picture + (size_t)y * pw;
        uint32_t *dst = ww->canvas + (size_t)y * ww->canvas_w;
        const int glass = (ww->own_caption || ww->backdrop) && y < ww->glass_top;

        if (!clear) { memcpy( dst + r.left, p + r.left, (size_t)(r.right - r.left) * 4 ); continue; }
        for (int x = r.left; x < r.right; x++)
        {
            const uint32_t c = p[x], a = c >> 24;
            if (a == 255) { dst[x] = c; continue; }
            dst[x] = glass_pixel( c, glass ? glass_pixel( below[x], ww->glass_color ) : below[x] | 0xff000000u );
            if (!a && c) dst[x] = 0xff000000u | c;
        }
    }
}

/* a part of the surface into the canvas, their pictures over it: every pixel once, the window manager may look at any time */
static void their_copy( wine_wm_window_t *ww, const struct their_pictures *t, const BITMAPINFO *info, const void *bits, const RECT *r, int i )
{
    for (; i < t->clips; i++)
    {
        RECT in, rest;

        if (!myos_intersect_rect( &in, r, &t->clip[i].r )) continue;
        their_draw( ww, t, info, bits, in, t->clip[i].clear );
        SetRect( &rest, r->left, r->top, r->right, in.top );        if (rest.top < rest.bottom) their_copy( ww, t, info, bits, &rest, i + 1 );
        SetRect( &rest, r->left, in.bottom, r->right, r->bottom );  if (rest.top < rest.bottom) their_copy( ww, t, info, bits, &rest, i + 1 );
        SetRect( &rest, r->left, in.top, in.left, in.bottom );      if (rest.left < rest.right) their_copy( ww, t, info, bits, &rest, i + 1 );
        SetRect( &rest, in.right, in.top, r->right, in.bottom );    if (rest.left < rest.right) their_copy( ww, t, info, bits, &rest, i + 1 );
        return;
    }
    myos_surface_copy_rect( ww, info, bits, r, FALSE );
}

/* the whole way of a flush (the surface is locked) */
static void surface_to_canvas( wine_wm_window_t *ww, const BITMAPINFO *info, const void *bits, const RECT *r, BOOL full )
{
    struct their_pictures *t;

    InterlockedIncrement( &ww->canvas_users );
    t = ww->dying || !ww->canvas || ww->layered_active || ww->see_through || ww->shape ? NULL : ww->pictures;
    if (t && t->sight != myos_win32u_sight_number()) their_places( t );
    if (t && t->clips) their_copy( ww, t, info, bits, r, 0 );
    else myos_surface_copy_rect( ww, info, bits, r, full );
    InterlockedDecrement( &ww->canvas_users );
}

static void their_end( wine_wm_window_t *ww )
{
    struct their_pictures *t = ww->pictures;

    ww->pictures = NULL;
    if (!t) return;
    if (t->shm) myos_shm_unmap( t->shm_id );
    free( t );
}

/* The thread of the window hears: process pid has presented something in this rectangle.  FALSE = nothing with transparency is there, the ordinary way. */
static BOOL their_picture( HWND hwnd, unsigned int pid, unsigned int serial, int x, int y, int w, int h )
{
    wine_wm_window_t *ww = find_wm_window( hwnd );
    const unsigned int sight = myos_win32u_sight_number();
    struct window_surface *surface;
    struct their_pictures *t;
    int clear = 0;

    if (!ww || ww->dying || ww->layered_active || ww->see_through) return FALSE;
    if (!ww->pictures && ww->no_pictures_sight == sight && ww->no_pictures_pid == pid) return FALSE;
    if (!(surface = myos_window_surface( hwnd ))) return FALSE;
    if (!(t = ww->pictures) || t->pid != pid || t->sight != sight || t->serial != serial)
    {
        struct their_window found[4];
        struct foreign_paint_header *shm = t ? t->shm : NULL;
        int n = their_windows( hwnd, pid, found, 0, 0 ), shm_id = t ? t->shm_id : -1;

        for (int i = 0; i < n; i++) clear |= found[i].clear;
        if (clear && (!t || t->pid != pid || t->serial != serial))
        {
            char name[64];
            foreign_shm_name( name, sizeof(name), pid, hwnd, serial );
            shm = (shm_id = myos_shm_open( name )) >= 0 ? myos_shm_map( shm_id ) : NULL;
            if (shm && (shm->magic != FOREIGN_PAINT_MAGIC || (size_t)myos_shm_get_size( shm_id ) < sizeof(*shm) + (size_t)shm->width * shm->height * 4)) { myos_shm_unmap( shm_id ); shm = NULL; }
        }
        window_surface_lock( surface );
        if (!clear || !shm) their_end( ww );
        else if (t || (t = calloc( 1, sizeof(*t) )))
        {
            if (t->shm && t->shm != shm) myos_shm_unmap( t->shm_id );
            t->shm = shm; t->shm_id = shm_id; t->pid = pid; t->serial = serial;
            t->windows = n;
            memcpy( t->window, found, sizeof(found) );
            their_places( t );
            ww->pictures = t;
        }
        window_surface_unlock( surface );
        if (!ww->pictures) { ww->no_pictures_sight = sight; ww->no_pictures_pid = pid; window_surface_release( surface ); return FALSE; }
    }
    window_surface_lock( surface );
    if (surface->bounds.left >= surface->bounds.right || surface->bounds.top >= surface->bounds.bottom) SetRect( &surface->bounds, x, y, x + w, y + h );
    else
        SetRect( &surface->bounds, min( surface->bounds.left, x ), min( surface->bounds.top, y ), max( surface->bounds.right, x + w ), max( surface->bounds.bottom, y + h ) );
    window_surface_unlock( surface );
    window_surface_flush( surface );
    window_surface_release( surface );
    return TRUE;
}
