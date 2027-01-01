/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * server_shim.c — MyOS in-process server shim for Wine win32u
 *
 * Replaces wineserver with in-process state management.
 * Wine's win32u code uses SERVER_START_REQ/SERVER_END_REQ macros
 * which call wine_server_call(). This file implements that function
 * by dispatching to request-specific handlers.
 *
 * Includes shared session memory: Wine's win32u reads class/window/desktop
 * data from shared_object_t structures via seqlocks. We allocate these
 * in a contiguous memory block that NtOpenSection/NtMapViewOfSection expose
 * as the __wine_session section.
 */

#include <stdint.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winternl.h"
#include "wine/server_protocol.h"
#include "wine/server.h"
#include "ntuser.h"
#include "../ntdll_myos/ntdll_myos_win32srv.h"
#include "d3dkmt_myos.h"
#include "../ntdll_myos/lockwait.h"
#include "../../kernel/job_policy.h"
#include "../../userland/front_order.h"
__declspec(dllimport) int myos_job_atom(unsigned op, myos_job_atom_req_t *req);

/* TEMPORARY: per-call-site counters for the hottest win32srv requests.
 * Dumped every 20000 counted calls as [SHIM-SITES] line/op=count. */
#ifndef SHIM_SITE_STATS
#define SHIM_SITE_STATS 0
#endif
#if SHIM_SITE_STATS
static struct { unsigned line, op, n; } shim_site[160];
static unsigned shim_site_total;
extern unsigned int myos_hook_cache_hits, myos_hook_cache_fills;
extern unsigned int myos_parents_local_hits, myos_parents_local_misses;
#define MYOS_PARENT_OWNER_VERIFY 0
extern unsigned int myos_meta_local_hits, myos_meta_server_calls, myos_parent_owner_local_hits, myos_offset_local_hits;
extern unsigned int myos_tree_cache_hits, myos_tree_cache_misses, myos_parent_sync_skipped, myos_rects_sync_skipped;
static void shim_site_count( unsigned line, unsigned op )
{
    unsigned i;
    for (i = 0; i < 160; i++)
    {
        if (!shim_site[i].n) { shim_site[i].line = line; shim_site[i].op = op; }
        if (shim_site[i].line == line && shim_site[i].op == op) { shim_site[i].n++; break; }
    }
    if (++shim_site_total % 20000) return;
    {
        char buf[600];
        int p = snprintf( buf, sizeof(buf), "[SHIM-SITES] total=%u hookhit=%u hookfill=%u parloc=%u parsrv=%u metaloc=%u metasrv=%u po=%u off=%u treehit=%u treemiss=%u pskip=%u rskip=%u",
                          shim_site_total, myos_hook_cache_hits, myos_hook_cache_fills,
                          myos_parents_local_hits, myos_parents_local_misses,
                          myos_meta_local_hits, myos_meta_server_calls, myos_parent_owner_local_hits, myos_offset_local_hits,
                          myos_tree_cache_hits, myos_tree_cache_misses, myos_parent_sync_skipped, myos_rects_sync_skipped );
        for (unsigned r = 0; r < 14 && p < (int)sizeof(buf) - 40; r++)
        {
            unsigned best = 0, bi = 0;
            for (i = 0; i < 160; i++) if (shim_site[i].n > best) { best = shim_site[i].n; bi = i; }
            if (!best) break;
            p += snprintf( buf + p, sizeof(buf) - p, " L%u/op%u=%u", shim_site[bi].line, shim_site[bi].op, best );
            shim_site[bi].n = 0;
        }
        buf[p++] = '\n'; buf[p] = 0;
        myos_print( buf );
        for (i = 0; i < 160; i++) shim_site[i].n = 0;
    }
}
#define win32srv_window_meta_get(...)       (shim_site_count(__LINE__, 89),  win32srv_window_meta_get(__VA_ARGS__))
#define win32srv_window_tree_get(...)       (shim_site_count(__LINE__, 146), win32srv_window_tree_get(__VA_ARGS__))
#define win32srv_hook_start_chain(...)      (shim_site_count(__LINE__, 47),  win32srv_hook_start_chain(__VA_ARGS__))
#define win32srv_window_update_region(...)  (shim_site_count(__LINE__, 109), win32srv_window_update_region(__VA_ARGS__))
#define win32srv_window_paint_query_tid(...) (shim_site_count(__LINE__, 101), win32srv_window_paint_query_tid(__VA_ARGS__))
#define win32srv_window_rects_set(...)      (shim_site_count(__LINE__, 93),  win32srv_window_rects_set(__VA_ARGS__))
#define win32srv_window_paint_set(...)      (shim_site_count(__LINE__, 98),  win32srv_window_paint_set(__VA_ARGS__))
#define win32srv_window_paint_get(...)      (shim_site_count(__LINE__, 99),  win32srv_window_paint_get(__VA_ARGS__))
#define win32srv_window_visible_region(...) (shim_site_count(__LINE__, 110), win32srv_window_visible_region(__VA_ARGS__))
#define win32srv_window_meta_set(...)       (shim_site_count(__LINE__, 88),  win32srv_window_meta_set(__VA_ARGS__))
#define win32srv_window_prop_get(...)       (shim_site_count(__LINE__, 75),  win32srv_window_prop_get(__VA_ARGS__))
#define win32srv_window_info_set(...)       (shim_site_count(__LINE__, 91),  win32srv_window_info_set(__VA_ARGS__))
#define win32srv_window_offset_get(...)     (shim_site_count(__LINE__, 148), win32srv_window_offset_get(__VA_ARGS__))
#define win32srv_window_rects_get(...)      (shim_site_count(__LINE__, 94),  win32srv_window_rects_get(__VA_ARGS__))
#define win32srv_window_region_get(...)     (shim_site_count(__LINE__, 86),  win32srv_window_region_get(__VA_ARGS__))
#define win32srv_window_info_get(...)       (shim_site_count(__LINE__, 92),  win32srv_window_info_get(__VA_ARGS__))
#define win32srv_window_rects_set_noreply(...) (shim_site_count(__LINE__, 93), win32srv_window_rects_set_noreply(__VA_ARGS__))
#define win32srv_window_info_set_noreply(...) (shim_site_count(__LINE__, 91), win32srv_window_info_set_noreply(__VA_ARGS__))
#define win32srv_window_meta_set_noreply(...) (shim_site_count(__LINE__, 88), win32srv_window_meta_set_noreply(__VA_ARGS__))
#define win32srv_window_property_get(...)   (shim_site_count(__LINE__, 75),  win32srv_window_property_get(__VA_ARGS__))
#define win32srv_window_pos_set(...)        (shim_site_count(__LINE__, 126), win32srv_window_pos_set(__VA_ARGS__))
#endif

/* Use myos_print for debug output */
__declspec(dllimport) int myos_print(const char *str);

/* ========================================================================
 * DPI-unaware windows (2026-12-21)
 *
 * WIN32SRV and the window manager keep every rectangle in physical pixels (the monitor's DPI).  A
 * window of a DPI-unaware program (or one that asked for another fixed DPI) keeps its rectangles at
 * its own DPI inside this process - the way wineserver keeps rects in the window's DPI and maps
 * where windows meet.  The wrappers below map at the one place where this process talks to
 * WIN32SRV about its own windows: rectangles and regions of such a window go out ×raw/dpi and come
 * back ×dpi/raw.  Windows of other processes are taken as they are (win32u maps them from their
 * DPI itself).  dce.c stretches the window's picture into a surface of the physical size.
 *
 * Nothing changes for a process until it creates a window whose DPI is not the monitor's.
 * ======================================================================== */
extern UINT get_window_dpi_awareness_context( HWND hwnd );
extern UINT myos_raw_system_dpi( void );
static int window_belongs_to_current_process( user_handle_t handle );

static UINT dpiw_raw;
static volatile int dpiw_on;

static void dpiw_note_context( unsigned int dpi_context )
{
    UINT d = NTUSER_DPI_CONTEXT_GET_DPI( dpi_context ), raw = myos_raw_system_dpi();
    if (d && raw && d != raw && !dpiw_on)
    {
        char b[120];
        dpiw_raw = raw;
        dpiw_on = 1;
        snprintf( b, sizeof(b), "[DPI-SCALE] pid %u: windows at %u DPI are shown at %u DPI\n",
                  (unsigned)HandleToULong( NtCurrentTeb()->ClientId.UniqueProcess ), d, raw );
        myos_print( b );
    }
}

/* 1 + the window's DPI (log) and the physical one (raw) when the window needs mapping */
static int dpiw_scale( uint32_t window, UINT *log, UINT *raw )
{
    UINT d, ctx;
    if (!dpiw_on || !window) return 0;
    if (!window_belongs_to_current_process( (user_handle_t)window )) return 0;
    /* only the window's own DPI context (shared memory).  get_dpi_for_window() asks for the monitor of a
     * monitor-aware window, and that for its rectangle - through this function again: without end for a window
     * whose client side was gone already (a thread's exit).  The thread ran out of stack and took the USER lock
     * along; Chrome's browser process stood still from then on (2026-12-23). */
    ctx = get_window_dpi_awareness_context( (HWND)(ULONG_PTR)window );
    if (!ctx || NTUSER_DPI_CONTEXT_IS_MONITOR_AWARE( ctx )) return 0;       /* physical pixels already */
    d = NTUSER_DPI_CONTEXT_GET_DPI( ctx );
    if (!d || d == dpiw_raw) return 0;
    *log = d;
    *raw = dpiw_raw;
    return 1;
}

static int dpiw_mul( int v, UINT num, UINT den )
{
    long long p = (long long)v * num;
    return (int)(p >= 0 ? (p + den / 2) / den : -((-p + den / 2) / den));
}

static void dpiw_rect( wsr_rect_t *r, UINT num, UINT den )
{
    r->left = dpiw_mul( r->left, num, den );
    r->top = dpiw_mul( r->top, num, den );
    r->right = dpiw_mul( r->right, num, den );
    r->bottom = dpiw_mul( r->bottom, num, den );
}

static void dpiw_rects( wsr_rect_t *r, uint32_t n, UINT num, UINT den )
{
    for (uint32_t i = 0; i < n; i++) dpiw_rect( &r[i], num, den );
}

static void dpiw_info( wsr_window_rects_info_t *i, UINT num, UINT den )
{
    dpiw_rect( &i->window_rect, num, den );
    dpiw_rect( &i->client_rect, num, den );
    dpiw_rect( &i->visible_rect, num, den );
    dpiw_rect( &i->surface_rect, num, den );
}

static int dpiw_rects_get( uint32_t window, wsr_window_rects_info_t *out, uint32_t *st )
{
    UINT log, raw;
    int rc = (win32srv_window_rects_get)( window, out, st );
    if (rc >= 0 && out && out->present && dpiw_scale( window, &log, &raw )) dpiw_info( out, log, raw );
    return rc;
}

static int dpiw_rects_set( const wsr_window_rects_info_t *info, wsr_window_rects_info_t *out, uint32_t *st )
{
    UINT log, raw;
    int rc;
    if (info && dpiw_scale( info->window, &log, &raw ))
    {
        wsr_window_rects_info_t c = *info;
        dpiw_info( &c, raw, log );
        rc = (win32srv_window_rects_set)( &c, out, st );
        if (rc >= 0 && out && out->present) dpiw_info( out, log, raw );
        return rc;
    }
    return (win32srv_window_rects_set)( info, out, st );
}

static int dpiw_rects_set_noreply( const wsr_window_rects_info_t *info )
{
    UINT log, raw;
    if (info && dpiw_scale( info->window, &log, &raw ))
    {
        wsr_window_rects_info_t c = *info;
        dpiw_info( &c, raw, log );
        return (win32srv_window_rects_set_noreply)( &c );
    }
    return (win32srv_window_rects_set_noreply)( info );
}

static int dpiw_pos_set( uint32_t window, uint32_t previous, uint32_t swp_flags, uint32_t paint_flags,
                         uint32_t desktop, const wsr_window_rects_info_t *rects, wsr_window_info_t *out_info,
                         wsr_window_rects_info_t *out_rects, wsr_window_zorder_info_t *out_zorder,
                         wsr_window_zorder_entry_t *entries, uint32_t entry_capacity,
                         wsr_window_paint_info_t *out_paint, uint32_t *st )
{
    UINT log, raw;
    int rc;
    if (dpiw_scale( window, &log, &raw ))
    {
        wsr_window_rects_info_t c;
        if (rects) { c = *rects; dpiw_info( &c, raw, log ); }
        rc = (win32srv_window_pos_set)( window, previous, swp_flags, paint_flags, desktop, rects ? &c : NULL,
                                        out_info, out_rects, out_zorder, entries, entry_capacity, out_paint, st );
        if (rc >= 0 && out_rects && out_rects->present) dpiw_info( out_rects, log, raw );
        return rc;
    }
    return (win32srv_window_pos_set)( window, previous, swp_flags, paint_flags, desktop, rects, out_info,
                                      out_rects, out_zorder, entries, entry_capacity, out_paint, st );
}

static int dpiw_offset_descendants( uint32_t parent, int32_t dx, int32_t dy, uint32_t *st )
{
    UINT log, raw;
    if (dpiw_scale( parent, &log, &raw )) { dx = dpiw_mul( dx, raw, log ); dy = dpiw_mul( dy, raw, log ); }
    return (win32srv_window_rects_offset_descendants)( parent, dx, dy, st );
}

static int dpiw_offset_descendants_noreply( uint32_t parent, int32_t dx, int32_t dy )
{
    UINT log, raw;
    if (dpiw_scale( parent, &log, &raw )) { dx = dpiw_mul( dx, raw, log ); dy = dpiw_mul( dy, raw, log ); }
    return (win32srv_window_rects_offset_descendants_noreply)( parent, dx, dy );
}

static int dpiw_visible_region( uint32_t window, uint32_t flags, uint32_t rect_start, wsr_rect_t *rects,
                                uint32_t cap, wsr_window_visible_region_info_t *out, uint32_t *st )
{
    UINT log, raw;
    int rc = (win32srv_window_visible_region)( window, flags, rect_start, rects, cap, out, st );
    if (rc >= 0 && out && dpiw_scale( window, &log, &raw ))
    {
        if (rects) dpiw_rects( rects, out->rect_copied < cap ? out->rect_copied : cap, log, raw );
        dpiw_rect( &out->win_rect, log, raw );
        dpiw_rect( &out->top_rect, log, raw );
    }
    return rc;
}

static int dpiw_update_region( uint32_t window, uint32_t from_child, uint32_t flags, wsr_rect_t *rects,
                               uint32_t cap, wsr_window_update_region_info_t *out, uint32_t *st )
{
    UINT log, raw;
    int rc = (win32srv_window_update_region)( window, from_child, flags, rects, cap, out, st );
    if (rc >= 0 && out && rects && dpiw_scale( out->child ? out->child : window, &log, &raw ))
        dpiw_rects( rects, out->rect_copied < cap ? out->rect_copied : cap, log, raw );
    return rc;
}

static int dpiw_region_get( uint32_t window, wsr_rect_t *rects, uint32_t cap, wsr_window_region_info_t *out,
                            uint32_t *st )
{
    UINT log, raw;
    int rc = (win32srv_window_region_get)( window, rects, cap, out, st );
    if (rc >= 0 && out && rects && dpiw_scale( window, &log, &raw ))
        dpiw_rects( rects, out->copied < cap ? out->copied : cap, log, raw );
    return rc;
}

static int dpiw_region_set( uint32_t window, int redraw, const wsr_rect_t *rects, uint32_t count,
                            wsr_window_region_info_t *out, uint32_t *st )
{
    UINT log, raw;
    if (rects && count && dpiw_scale( window, &log, &raw ))
    {
        wsr_rect_t *c = malloc( count * sizeof(*c) );
        int rc;
        if (c)
        {
            memcpy( c, rects, count * sizeof(*c) );
            dpiw_rects( c, count, raw, log );
            rc = (win32srv_window_region_set)( window, redraw, c, count, out, st );
            free( c );
            return rc;
        }
    }
    return (win32srv_window_region_set)( window, redraw, rects, count, out, st );
}

static int dpiw_zorder_update( uint32_t window, const wsr_rect_t *rect, wsr_window_zorder_info_t *out,
                               wsr_window_zorder_entry_t *entries, uint32_t cap, uint32_t *st )
{
    UINT log, raw;
    if (rect && dpiw_scale( window, &log, &raw ))
    {
        wsr_rect_t c = *rect;
        dpiw_rect( &c, raw, log );
        return (win32srv_window_zorder_update)( window, &c, out, entries, cap, st );
    }
    return (win32srv_window_zorder_update)( window, rect, out, entries, cap, st );
}

static int dpiw_paint_set_rects( const wsr_window_paint_info_t *info, const wsr_rect_t *rects, uint32_t count,
                                 wsr_window_paint_info_t *out, uint32_t *st )
{
    UINT log, raw;
    if (info && rects && count && dpiw_scale( info->window, &log, &raw ))
    {
        wsr_rect_t *c = malloc( count * sizeof(*c) );
        int rc;
        if (c)
        {
            memcpy( c, rects, count * sizeof(*c) );
            dpiw_rects( c, count, raw, log );
            rc = (win32srv_window_paint_set_rects)( info, c, count, out, st );
            free( c );
            return rc;
        }
    }
    return (win32srv_window_paint_set_rects)( info, rects, count, out, st );
}

static int dpiw_paint_tell( uint32_t op, const wsr_window_paint_info_t *info, const wsr_rect_t *rects, uint32_t count )
{
    UINT log, raw;
    if (info && rects && count && dpiw_scale( info->window, &log, &raw ))
    {
        wsr_rect_t *c = malloc( count * sizeof(*c) );
        int rc;
        if (c)
        {
            memcpy( c, rects, count * sizeof(*c) );
            dpiw_rects( c, count, raw, log );
            rc = (win32srv_window_paint_tell)( op, info, c, count );
            free( c );
            return rc;
        }
    }
    return (win32srv_window_paint_tell)( op, info, rects, count );
}

static int dpiw_paint_get_rects( uint32_t window, wsr_rect_t *rects, uint32_t cap, wsr_window_paint_info_t *out,
                                 uint32_t *st )
{
    UINT log, raw;
    int rc = (win32srv_window_paint_get_rects)( window, rects, cap, out, st );
    if (rc >= 0 && out && rects && dpiw_scale( window, &log, &raw ))
        dpiw_rects( rects, out->update_rect_copied < cap ? out->update_rect_copied : cap, log, raw );
    return rc;
}

static int dpiw_offset_get( uint32_t from, uint32_t to, wsr_window_offset_info_t *out, uint32_t *st )
{
    UINT log, raw;
    int rc = (win32srv_window_offset_get)( from, to, out, st );
    if (rc < 0 || !out) return rc;
    if (out->from_rects.present && dpiw_scale( from, &log, &raw )) dpiw_info( &out->from_rects, log, raw );
    if (out->to_rects.present && dpiw_scale( to, &log, &raw )) dpiw_info( &out->to_rects, log, raw );
    if (dpiw_scale( from, &log, &raw ) || dpiw_scale( to, &log, &raw ))
    {
        out->x = dpiw_mul( out->x, log, raw );
        out->y = dpiw_mul( out->y, log, raw );
    }
    return rc;
}

static int dpiw_window_create( const wsr_window_meta_info_t *meta, const wsr_window_info_t *info,
                               uint32_t info_mask, const wsr_window_rects_info_t *rects,
                               const wsr_window_paint_info_t *paint, uint32_t previous,
                               const wsr_session_info_t *session_entry, uint32_t session_type,
                               uint32_t session_tid, uint32_t session_pid, uint32_t create_flags,
                               uint32_t dpi_context, uint64_t class_offset, uint64_t class_id,
                               wsr_window_meta_info_t *out_meta, wsr_window_info_t *out_info,
                               wsr_window_rects_info_t *out_rects, wsr_window_zorder_info_t *out_zorder,
                               wsr_window_zorder_entry_t *entries, uint32_t entry_capacity,
                               wsr_window_paint_info_t *out_paint, wsr_session_info_t *out_session,
                               uint32_t *st )
{
    UINT log = NTUSER_DPI_CONTEXT_GET_DPI( dpi_context ), raw = dpiw_raw;
    wsr_window_rects_info_t c;
    int map, rc;

    dpiw_note_context( dpi_context );
    raw = dpiw_raw;
    map = dpiw_on && log && raw && log != raw;
    if (map && rects) { c = *rects; dpiw_info( &c, raw, log ); }
    rc = (win32srv_window_create)( meta, info, info_mask, (map && rects) ? &c : rects, paint, previous,
                                   session_entry, session_type, session_tid, session_pid, create_flags,
                                   dpi_context, class_offset, class_id, out_meta, out_info, out_rects,
                                   out_zorder, entries, entry_capacity, out_paint, out_session, st );
    if (map && rc >= 0 && out_rects && out_rects->present) dpiw_info( out_rects, log, raw );
    return rc;
}

#define win32srv_window_rects_get(...)              dpiw_rects_get(__VA_ARGS__)
#define win32srv_window_rects_set(...)              dpiw_rects_set(__VA_ARGS__)
#define win32srv_window_rects_set_noreply(...)      dpiw_rects_set_noreply(__VA_ARGS__)
#define win32srv_window_pos_set(...)                dpiw_pos_set(__VA_ARGS__)
#define win32srv_window_rects_offset_descendants(...) dpiw_offset_descendants(__VA_ARGS__)
#define win32srv_window_rects_offset_descendants_noreply(...) dpiw_offset_descendants_noreply(__VA_ARGS__)
#define win32srv_window_visible_region(...)         dpiw_visible_region(__VA_ARGS__)
#define win32srv_window_update_region(...)          dpiw_update_region(__VA_ARGS__)
#define win32srv_window_region_get(...)             dpiw_region_get(__VA_ARGS__)
#define win32srv_window_region_set(...)             dpiw_region_set(__VA_ARGS__)
#define win32srv_window_zorder_update(...)          dpiw_zorder_update(__VA_ARGS__)
#define win32srv_window_paint_set_rects(...)        dpiw_paint_set_rects(__VA_ARGS__)
#define win32srv_window_paint_tell(...)             dpiw_paint_tell(__VA_ARGS__)
#define win32srv_window_paint_get_rects(...)        dpiw_paint_get_rects(__VA_ARGS__)
#define win32srv_window_offset_get(...)             dpiw_offset_get(__VA_ARGS__)
#define win32srv_window_create(...)                 dpiw_window_create(__VA_ARGS__)
#if SHIM_SITE_STATS                 /* the wrappers above have taken the place of the counting ones */
#undef win32srv_window_rects_get
#define win32srv_window_rects_get(...) (shim_site_count(__LINE__, 94), dpiw_rects_get(__VA_ARGS__))
#undef win32srv_window_rects_set
#define win32srv_window_rects_set(...) (shim_site_count(__LINE__, 93), dpiw_rects_set(__VA_ARGS__))
#undef win32srv_window_rects_set_noreply
#define win32srv_window_rects_set_noreply(...) (shim_site_count(__LINE__, 93), dpiw_rects_set_noreply(__VA_ARGS__))
#undef win32srv_window_pos_set
#define win32srv_window_pos_set(...) (shim_site_count(__LINE__, 126), dpiw_pos_set(__VA_ARGS__))
#undef win32srv_window_visible_region
#define win32srv_window_visible_region(...) (shim_site_count(__LINE__, 110), dpiw_visible_region(__VA_ARGS__))
#undef win32srv_window_update_region
#define win32srv_window_update_region(...) (shim_site_count(__LINE__, 109), dpiw_update_region(__VA_ARGS__))
#undef win32srv_window_region_get
#define win32srv_window_region_get(...) (shim_site_count(__LINE__, 86), dpiw_region_get(__VA_ARGS__))
#undef win32srv_window_zorder_update
#define win32srv_window_zorder_update(...) (shim_site_count(__LINE__, 100), dpiw_zorder_update(__VA_ARGS__))
#undef win32srv_window_paint_set_rects
#define win32srv_window_paint_set_rects(...) (shim_site_count(__LINE__, 98), dpiw_paint_set_rects(__VA_ARGS__))
#undef win32srv_window_paint_tell
#define win32srv_window_paint_tell(...) (shim_site_count(__LINE__, 98), dpiw_paint_tell(__VA_ARGS__))
#undef win32srv_window_paint_get_rects
#define win32srv_window_paint_get_rects(...) (shim_site_count(__LINE__, 99), dpiw_paint_get_rects(__VA_ARGS__))
#undef win32srv_window_rects_offset_descendants
#define win32srv_window_rects_offset_descendants(...) (shim_site_count(__LINE__, 95), dpiw_offset_descendants(__VA_ARGS__))
#undef win32srv_window_create
#define win32srv_window_create(...) (shim_site_count(__LINE__, 87), dpiw_window_create(__VA_ARGS__))
#endif

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif

#ifndef MYOS_WINE_DEBUG_OUTPUT
#define MYOS_WINE_DEBUG_OUTPUT MYOS_WINE_DEBUG
#endif

#ifndef MYOS_WINE_HOTPATH_DEBUG
#define MYOS_WINE_HOTPATH_DEBUG 0
#endif

#ifndef MYOS_WINE_SERVER_PROFILE
#define MYOS_WINE_SERVER_PROFILE 0
#endif

#ifndef MYOS_WINE_INPUT_HANG_DEBUG
#define MYOS_WINE_INPUT_HANG_DEBUG 1
#endif

#ifndef WIN_RESTORE_MAX
#define WIN_RESTORE_MAX 0x0001u
#endif

#ifndef WPF_RESTORETOMAXIMIZED
#define WPF_RESTORETOMAXIMIZED 0x0002u
#endif

#ifndef WIN_NCACTIVATED
#define WIN_NCACTIVATED 0x0004u
#endif

#if MYOS_WINE_HOTPATH_DEBUG
#define MYOS_HOTPATH_DBG(...) DbgPrint(__VA_ARGS__)
#else
#define MYOS_HOTPATH_DBG(...) do { } while (0)
#endif

#define MYOS_WINE_HOTPATH_LOG_ENABLED \
    (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && MYOS_WINE_HOTPATH_DEBUG)

static void myos_wine_print_always(const char *str)
{
    if (MYOS_WINE_DEBUG_OUTPUT && str) myos_print(str);
}

static void myos_wine_debug_print(const char *str)
{
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && MYOS_WINE_HOTPATH_DEBUG && str) myos_print(str);
}

/* ungated: for the local-cache verification logs, which must be visible
 * even with MYOS_WINE_HOTPATH_DEBUG off */
static void __attribute__((unused)) shim_raw_print(const char *str) { if (str) myos_print(str); }
/* Failures a program only sees as an error code: the first 24 per process go to the kernel log. */
static void __attribute__((format(printf, 1, 2))) shim_fail_log(const char *fmt, ...)
{
    static LONG logged;
    char line[240];
    va_list ap;

    if (InterlockedIncrement( &logged ) > 24) return;
    va_start( ap, fmt );
    vsnprintf( line, sizeof(line), fmt, ap );
    va_end( ap );
    shim_raw_print( line );
}
void myos_win32u_trace_print(const char *str) { if (str) myos_print(str); }

#define myos_print myos_wine_debug_print

static int wine_combo_log_enabled(void)
{
    return MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && MYOS_WINE_HOTPATH_DEBUG;
}

#define WINE_COMBO_LOGF(fmt, ...) do {                                      \
    if (wine_combo_log_enabled()) {                                         \
        char _combo_msg[640];                                               \
        unsigned int _combo_tick = NtGetTickCount();                        \
        snprintf(_combo_msg, sizeof(_combo_msg),                            \
                 "[WINE-COMBO:SRV t=%u.%03u] " fmt "\n",                  \
                 _combo_tick / 1000, _combo_tick % 1000, ##__VA_ARGS__);    \
        myos_wine_print_always(_combo_msg);                                 \
    }                                                                       \
} while (0)

#define WINE_TEXT_LOGF(fmt, ...) do {                                       \
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && MYOS_WINE_HOTPATH_DEBUG) { \
        char _text_msg[640];                                                \
        unsigned int _text_tick = NtGetTickCount();                         \
        snprintf(_text_msg, sizeof(_text_msg),                              \
                 "[WINE-TEXT:SRV t=%u.%03u] " fmt "\n",                  \
                 _text_tick / 1000, _text_tick % 1000, ##__VA_ARGS__);      \
        myos_wine_print_always(_text_msg);                                  \
    }                                                                       \
} while (0)

static int wine_dialog_log_left = 0;  /* [WINE-DIALOG:SRV] trace disabled (set >0 to debug) */

#define WINE_DIALOG_LOGF(fmt, ...) do {                                     \
    if (MYOS_WINE_DEBUG && MYOS_WINE_DEBUG_OUTPUT && wine_dialog_log_left > 0) { \
        char _dialog_msg[640];                                              \
        unsigned int _dialog_tick = NtGetTickCount();                       \
        wine_dialog_log_left--;                                             \
        snprintf(_dialog_msg, sizeof(_dialog_msg),                          \
                 "[WINE-DIALOG:SRV t=%u.%03u] " fmt "\n",                 \
                 _dialog_tick / 1000, _dialog_tick % 1000, ##__VA_ARGS__);  \
        myos_wine_print_always(_dialog_msg);                                \
    }                                                                       \
} while (0)

#if MYOS_WINE_SERVER_PROFILE
static const char *server_profile_req_name( unsigned int req )
{
    switch (req)
    {
    case REQ_create_window: return "create_window";
    case REQ_destroy_window: return "destroy_window";
    case REQ_get_desktop_window: return "get_desktop";
    case REQ_get_window_info: return "get_win_info";
    case REQ_set_window_info: return "set_win_info";
    case REQ_get_window_rectangles: return "get_rects";
    case REQ_set_window_pos: return "set_pos";
    case REQ_get_window_parents: return "get_parents";
    case REQ_get_window_list: return "get_win_list";
    case REQ_get_class_windows: return "get_cls_wins";
    case REQ_get_window_children_from_point: return "child_from_pt";
    case REQ_get_window_tree: return "get_tree";
    case REQ_get_visible_region: return "get_visible";
    case REQ_get_window_region: return "get_region";
    case REQ_get_update_region: return "get_update";
    case REQ_redraw_window: return "redraw";
    case REQ_set_window_property: return "set_prop";
    case REQ_remove_window_property: return "rm_prop";
    case REQ_get_window_property: return "get_prop";
    case REQ_get_window_properties: return "get_props";
    case REQ_alloc_user_handle: return "alloc_handle";
    case REQ_free_user_handle: return "free_handle";
    case REQ_get_message: return "get_msg";
    case REQ_get_message_reply: return "get_msg_reply";
    case REQ_reply_message: return "reply_msg";
    case REQ_send_message: return "send_msg";
    case REQ_set_win_timer: return "set_timer";
    case REQ_kill_win_timer: return "kill_timer";
    case REQ_is_window_hung: return "is_hung";
    case REQ_get_queue_status: return "get_qstatus";
    case REQ_set_queue_mask: return "set_qmask";
    case REQ_get_key_state: return "get_key";
    case REQ_set_foreground_window: return "set_fg";
    case REQ_set_focus_window: return "set_focus";
    case REQ_set_active_window: return "set_active";
    case REQ_set_caret_info: return "set_caret";
    case REQ_start_hook_chain: return "start_hook";
    case REQ_finish_hook_chain: return "finish_hook";
    case REQ_get_hook_info: return "get_hook";
    case REQ_create_class: return "create_class";
    case REQ_destroy_class: return "destroy_class";
    case REQ_get_class_info: return "get_class";
    case REQ_set_class_info: return "set_class";
    case REQ_get_msg_queue: return "get_queue";
    case REQ_get_msg_queue_handle: return "get_qhandle";
    case REQ_get_thread_input: return "get_tinput";
    case REQ_add_user_atom: return "add_atom";
    case REQ_get_user_atom_name: return "get_atom_name";
    default: return "?";
    }
}

static void server_profile_note( unsigned int req )
{
    static unsigned int counts[REQ_NB_REQUESTS];
    static unsigned int last_counts[REQ_NB_REQUESTS];
    static unsigned int total;
    unsigned int best_req[8] = {0};
    unsigned int best_delta[8] = {0};
    char line[512];
    int pos;

    if (!MYOS_WINE_DEBUG_OUTPUT || req >= REQ_NB_REQUESTS) return;

    counts[req]++;
    total++;
    if (total < 500 || (total % 500)) return;

    for (unsigned int i = 0; i < REQ_NB_REQUESTS; i++)
    {
        unsigned int delta = counts[i] - last_counts[i];
        if (!delta) continue;
        for (unsigned int j = 0; j < 8; j++)
        {
            if (delta <= best_delta[j]) continue;
            for (unsigned int k = 7; k > j; k--)
            {
                best_delta[k] = best_delta[k - 1];
                best_req[k] = best_req[k - 1];
            }
            best_delta[j] = delta;
            best_req[j] = i;
            break;
        }
    }

    pos = snprintf(line, sizeof(line), "[SRV-PROF total=%u]", total);
    for (unsigned int j = 0; j < 8 && best_delta[j]; j++)
    {
        pos += snprintf(line + pos, sizeof(line) - (size_t)pos, " %s/%u=%u",
                        server_profile_req_name(best_req[j]), best_req[j],
                        best_delta[j]);
        if (pos >= (int)sizeof(line) - 32) break;
    }
    snprintf(line + pos, sizeof(line) - (size_t)pos, "\n");
    myos_wine_print_always(line);
    memcpy(last_counts, counts, sizeof(counts));
}
#else
static void server_profile_note( unsigned int req )
{
    (void)req;
}
#endif

/* MyOS syscalls for creating waitable kernel objects */
__declspec(dllimport) int myos_event_create(int manual_reset, int initial_state);
__declspec(dllimport) int myos_event_close(int event_id);
__declspec(dllimport) int myos_event_set(int handle);
__declspec(dllimport) int myos_clipboard_get(void *buf, uint32_t max_size);        /* (NULL, 1) = the number of its last change */
__declspec(dllimport) int myos_event_reset(int handle);
__declspec(dllimport) int myos_handle_wrap(int type, int subsystem_id);
__declspec(dllimport) int myos_handle_get_type(int handle);
__declspec(dllimport) int myos_handle_get_id(int handle);
__declspec(dllimport) int myos_get_pid(void);
__declspec(dllimport) int myos_thread_self(void);
__declspec(dllimport) int myos_task_alive(uint32_t pid);
__declspec(dllimport) uint32_t myos_tasks_ended(void);
__declspec(dllimport) int myos_shm_open(const char *name);
__declspec(dllimport) void *myos_shm_map(int shm_id);
__declspec(dllimport) uint32_t myos_shm_get_size(int shm_id);
#define MYOS_HANDLE_TYPE_EVENT 1
#define MYOS_HANDLE_TYPE_TASK 7

/* Notify ntdll of our session memory base (defined in ntdll_myos_virtual.c) */
extern void __cdecl myos_ntdll_set_session_mem(void *base, size_t size);
extern int get_system_metrics( int index );
void server_shim_post_message( user_handle_t win, unsigned int msg,
                               lparam_t wparam, lparam_t lparam );

#ifndef WM_CLIPBOARDUPDATE
#define WM_CLIPBOARDUPDATE 0x031d
#endif
#ifndef STATUS_ACCESS_DENIED
#define STATUS_ACCESS_DENIED ((NTSTATUS)0xC0000022)
#endif
#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000)
#endif
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#endif
#ifndef STATUS_OBJECT_NAME_NOT_FOUND
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034)
#endif
#ifndef STATUS_BUFFER_OVERFLOW
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005)
#endif
#ifndef STATUS_INVALID_HANDLE
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008)
#endif
#ifndef STATUS_OBJECT_NAME_EXISTS
#define STATUS_OBJECT_NAME_EXISTS ((NTSTATUS)0x40000000)
#endif
#ifndef STATUS_BUFFER_TOO_SMALL
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#endif
#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002)
#endif

/* ========================================================================
 * Internal state
 * ======================================================================== */

#define INITIAL_USER_HANDLES  4096
/* real screen size for the desktop window / cursor clip (was hard-coded 1024x768:
 * the x86 Bochs default; ARM's virtio-gpu desktop is 1280x800 and Wine clipped every
 * window's visible region to the desktop rect -> white strip right of x=1024, 2026-10-26) */
typedef struct { uint64_t fb_addr, bb_addr; uint32_t width, height, bpp, pitch, fb_size; } shim_fb_info_t;  /* = myos_fb_info_t */
__declspec(dllimport) int myos_get_fb_info( void *info );
static int shim_screen_w, shim_screen_h;
static void shim_screen_query( void )
{
    shim_fb_info_t fb;
    if (shim_screen_w) return;
    memset( &fb, 0, sizeof(fb) );
    if (myos_get_fb_info( &fb ) == 0 && fb.width && fb.height) { shim_screen_w = (int)fb.width; shim_screen_h = (int)fb.height; }
    else { shim_screen_w = 1024; shim_screen_h = 768; }
}
extern BOOL myos_own_screen( int *width, int *height );         /* sysparams.c: the size this program has set for itself */
static int shim_screen_width( void )  { int w, h; if (myos_own_screen( &w, &h )) return w; shim_screen_query(); return shim_screen_w; }
static int shim_screen_height( void ) { int w, h; if (myos_own_screen( &w, &h )) return h; shim_screen_query(); return shim_screen_h; }
void myos_shim_screen_changed( int tell );

#define INITIAL_WINDOWS       1024
#define INITIAL_CLASSES        256
#define INITIAL_MSG_QUEUE      256

#ifndef WS_EX_TOPMOST
#define WS_EX_TOPMOST 0x00000008
#endif
#ifndef WS_EX_DLGMODALFRAME
#define WS_EX_DLGMODALFRAME 0x00000001
#endif

#define SERVER_HWND_BOTTOM       ((user_handle_t)0x00000001u)
#define SERVER_HWND_TOPMOST      ((user_handle_t)0xffffffffu)
#define SERVER_HWND_NOTOPMOST    ((user_handle_t)0xfffffffeu)
#define SERVER_HWND_TOPMOST_16   ((user_handle_t)0x0000ffffu)
#define SERVER_HWND_NOTOPMOST_16 ((user_handle_t)0x0000fffeu)

#define DCX_WINDOW_       0x00000001
#define DCX_CLIPCHILDREN_ 0x00000008
#define DCX_CLIPSIBLINGS_ 0x00000010

#ifndef RIM_TYPEHID
#define RIM_TYPEHID 2
#endif
#ifndef RIM_INPUT
#define RIM_INPUT 0
#endif

#define MYOS_WINE_RAWINPUT_HANDLE_BASE 0x60000000u
#define MYOS_HID_USAGE_MOUSE           0x00010002u
#define MYOS_HID_USAGE_KEYBOARD        0x00010006u

/* Shared session memory — holds shared_object_t for classes, windows, etc. */
/* session_shm_t is ~1MB (32744 user_entries * 32 bytes), shared objects add more.
 * The section cannot be moved after Wine has mapped it, so the shared-object
 * area is sized below to the protocol handle space. */
#define INITIAL_SHARED_OBJECTS 512

/* Handle types (matching Wine's user_handle type field) */
#define USER_HANDLE_FREE   0
#define USER_HANDLE_WINDOW 1
#define USER_HANDLE_MENU   2
#define USER_HANDLE_ICON   3
#define USER_HANDLE_DWP    4
#define USER_HANDLE_ACCEL  8
#define USER_HANDLE_HOOK   15
#define USER_HANDLE_IMC    17

static int valid_user_handle_type( unsigned short type )
{
    switch (type)
    {
    case USER_HANDLE_WINDOW:
    case USER_HANDLE_MENU:
    case USER_HANDLE_ICON:
    case USER_HANDLE_DWP:
    case USER_HANDLE_ACCEL:
    case USER_HANDLE_HOOK:
    case USER_HANDLE_IMC:
        return 1;
    default:
        return 0;
    }
}

/* User handle entry */
typedef struct {
    unsigned short type;          /* USER_HANDLE_xxx */
    unsigned short generation;    /* Generation counter for uniqueness */
    void          *object;        /* Pointer to associated object */
} user_handle_entry_t;

/* Window data */
typedef struct {
    int              active;
    user_handle_t    handle;
    user_handle_t    parent;
    user_handle_t    owner;
    user_handle_t    last_active;
    unsigned int     style;
    unsigned int     ex_style;
    unsigned int     id;          /* child ID */
    atom_t           atom;        /* window class atom */
    mod_handle_t     instance;
    client_ptr_t     class_ptr;
    int              extra_bytes;
    struct rectangle window_rect;
    struct rectangle client_rect;
    struct rectangle visible_rect;
    struct rectangle surface_rect;
    unsigned int     dpi_context;
    int              is_unicode;
    client_ptr_t     userdata;
    unsigned int     paint_flags;
    int              needs_update;   /* non-zero if needs WM_PAINT */
    int              needs_erase;    /* non-zero if needs WM_ERASEBKGND */
    int              needs_ncpaint;  /* non-zero if needs WM_NCPAINT */
    struct rectangle *update_rects;  /* screen-coordinate invalid region; empty means whole window */
    unsigned int      update_count;
    unsigned int      update_capacity;
    thread_id_t       owner_tid;
    int              shared_obj_idx; /* index into shared objects array */
    int              others_topmost; /* the last place it was given has changed WS_EX_TOPMOST of others, too */
    /* What the server knows about it ("What the server knows", below) */
    unsigned int     srv_known;      /* SRV_* */
    unsigned int     srv_place_news, srv_paint_news, srv_shape_news;        /* the server's counts at that time */
    struct rectangle srv_rects[4];   /* window, client, visible, surface */
    unsigned int     srv_style, srv_ex_style;
    user_handle_t    srv_parent;
    thread_id_t      srv_tid;
    unsigned int     srv_paint, srv_paint_flags;
    int              has_children;   /* a window of ours is below it, or has been */
} window_data_t;

/* Window class */
typedef struct {
    int              active;
    atom_t           atom;
    unsigned int     style;
    mod_handle_t     instance;
    short int        win_extra;
    short int        cls_extra;
    client_ptr_t     client_ptr;
    lparam_t         hbr_background;
    lparam_t         hcursor;
    lparam_t         hicon;
    lparam_t         hicon_sm;
    int              shared_obj_idx; /* index into shared objects array */
    WCHAR            name[64];       /* class name for string-based lookup */
    data_size_t      name_len;       /* name length in bytes */
    data_size_t      name_offset;    /* characters of the version in front of it ("6.0.2600.2982!Button") */
} class_data_t;

/* Message queue entry */
typedef struct {
    user_handle_t    win;
    unsigned int     msg;
    lparam_t         wparam;
    lparam_t         lparam;
    int              type;        /* MSG_xxx */
    int              x, y;
    unsigned int     time;
    unsigned int     hw_id;
    thread_id_t      owner_tid;
    thread_id_t      sender_tid;
    unsigned int     server_msg_id;
    struct hardware_msg_data hw_data;
} queued_msg_t;

typedef struct {
    int              active;
    thread_id_t      tid;
    HANDLE           event_handle;
    int              queue_obj_idx;
    /* what its last wait was for (nothing yet: ~0) */
    unsigned int     wake_mask;
    unsigned int     changed_mask;
    /* how WIN32SRV said the queue looks (see look_is_true) */
    wsr_queue_look_t look;
    unsigned int     look_tick;         /* ... and when it was asked */
    unsigned int     look_asked;        /* ... and how many requests of the thread had been sent by then that may change the queue */
    const uint32_t  *asked;             /* ... their number now (win32srv_queue_asked) */
    unsigned int     input_shown;       /* the server shows the thread's input state in its queue's object */
    unsigned int     sent_waits;        /* waits that ended with a sent message there, since the thread has looked for messages (myos_win32u_sent_message_left) */
} thread_queue_event_t;

/* Message types */
/* Must match Wine's enum message_type in server_protocol.h */
#define MSG_ASCII          0
#define MSG_UNICODE        1
#define MSG_NOTIFY         2
#define MSG_CALLBACK       3
#define MSG_CALLBACK_RESULT 4
#define MSG_OTHER_PROCESS  5
#define MSG_POSTED         6
#define MSG_HARDWARE       7

#ifndef WM_WINE_SETPARENT
#define WM_WINE_SETWINDOWPOS   0x80000001u
#define WM_WINE_SHOWWINDOW     0x80000002u
#define WM_WINE_SETPARENT      0x80000003u
#define WM_WINE_SETWINDOWLONG  0x80000004u
#define WM_WINE_SETSTYLE       0x80000005u
#endif
#define WM_WINE_MYOS_PLACEMENT 0x80000ff2u     /* window.c: SetWindowPlacement of another program's window */

#ifndef MOUSEEVENTF_MIDDLEDOWN
#define MOUSEEVENTF_MIDDLEDOWN 0x0020
#endif
#ifndef MOUSEEVENTF_MIDDLEUP
#define MOUSEEVENTF_MIDDLEUP   0x0040
#endif
#ifndef MOUSEEVENTF_XDOWN
#define MOUSEEVENTF_XDOWN      0x0080
#endif
#ifndef MOUSEEVENTF_XUP
#define MOUSEEVENTF_XUP        0x0100
#endif
#ifndef MOUSEEVENTF_WHEEL
#define MOUSEEVENTF_WHEEL      0x0800
#endif
#ifndef MOUSEEVENTF_HWHEEL
#define MOUSEEVENTF_HWHEEL     0x1000
#endif
#ifndef MOUSEEVENTF_ABSOLUTE
#define MOUSEEVENTF_ABSOLUTE   0x8000
#endif

typedef struct {
    uint32_t hwnd;
    uint32_t __pad1;
    user_handle_t hwndInsertAfter;
    uint32_t __pad2;
    int x;
    int y;
    int cx;
    int cy;
    uint32_t flags;
    uint32_t __pad3;
} packed_windowpos_msg_t;

#define INITIAL_HOOKS          128
#define INITIAL_USER_ATOMS     256
#define CURSOR_HISTORY_SIZE 64

/* Global state */
static user_handle_entry_t *user_handles;
static unsigned int         user_handles_capacity;
static window_data_t       *windows;
static unsigned int         windows_capacity;
static unsigned int         windows_free_hint;
static unsigned int         windows_high_water;
static class_data_t        *classes;
static unsigned int         classes_capacity;
static unsigned int         classes_free_hint;
static thread_queue_event_t *thread_queue_events = NULL;
static unsigned int        thread_queue_event_capacity = 0;
static unsigned int        last_user_input_time = 0;
static user_handle_t       desktop_window = 0;
static user_handle_t       message_window = 0;

/* Who has the keyboard, the mouse and the caret: the server keeps it (win32srv.c, "Input state"), a state for each thread and one of them in front.
 * Requests take a picture of it when they start - out of shared memory, nothing is asked. */
typedef struct
{
    user_handle_t    active, focus, capture, menu_owner, move_size, caret;
    struct rectangle caret_rect;
    int              caret_hide;        /* hide count: 0 = visible, >0 = hidden (not told for the thread in front) */
    int              caret_state;       /* 0 = off/erased, 1 = on/drawn (not told for the thread in front) */
} input_part_t;
typedef struct
{
    user_handle_t    foreground;        /* the window in front, of whatever program; 0 = none of a Windows program */
    input_part_t     front;             /* of the thread it belongs to */
    input_part_t     own;               /* of the thread that asks */
} input_view_t;

/* Keyboard state — 256-byte array */
static unsigned char        desktop_key_state[256];
static unsigned long long   key_state_serial = 1;

/* Thread desktop handle */
static obj_handle_t         process_winstation = 0;
static obj_handle_t         process_desktop = 0;
static obj_handle_t         input_desktop = 0;
static obj_handle_t         thread_desktop = 0;
static int                  user_objects_server_backed = 0;

/* DPI context */
/* DPI context format: awareness | (version << 4) | (dpi << 8) | flags
 * For DPI-unaware at 96 DPI: 0 | (1 << 4) | (96 << 8) | 0 = 0x6010 */
static unsigned int         default_dpi_context = 0x00006010;

/* Queue event handle — waitable kernel event for message queue signaling.
 *
 * Message ownership now lives in win32srv. The shim keeps per-thread queue
 * bits as a cache for Wine hotpaths and mirrors event updates to win32srv; it
 * no longer has an authoritative local message queue. */
/* queue_event_handle is the NT event that NtWaitForMultipleObjects waits
 * on inside Wine's wait_message loop. We obtain it from win32srv so it has
 * real cross-task wake semantics. */

#define MYOS_QS_KEY            QS_KEY
#define MYOS_QS_MOUSEMOVE      QS_MOUSEMOVE
#define MYOS_QS_MOUSEBUTTON    QS_MOUSEBUTTON
#define MYOS_QS_POSTMESSAGE    QS_POSTMESSAGE
#define MYOS_QS_TIMER          QS_TIMER
#define MYOS_QS_PAINT          QS_PAINT
#define MYOS_QS_SENDMESSAGE    QS_SENDMESSAGE
#define MYOS_QS_ALLPOSTMESSAGE QS_ALLPOSTMESSAGE
#define MYOS_QS_RAWINPUT       QS_RAWINPUT
#define MYOS_QS_TOUCH          QS_TOUCH
#define MYOS_QS_POINTER        QS_POINTER
#define MYOS_QS_INPUT          QS_INPUT
#define MYOS_QS_SMRESULT       QS_SMRESULT
#define MYOS_QS_HARDWARE       0x40000000u
#define MYOS_QS_DRIVER         0x80000000u
#define MYOS_QS_SERVER_POSTED  (MYOS_QS_POSTMESSAGE | MYOS_QS_ALLPOSTMESSAGE)
#define MYOS_QS_SERVER_INPUT   MYOS_QS_INPUT
#define MYOS_QS_SERVER_MESSAGES (MYOS_QS_SERVER_POSTED | MYOS_QS_SERVER_INPUT | MYOS_QS_SENDMESSAGE)
#define MYOS_WAIT_INFINITE     0xffffffffu
/* Step 3 of the speedup plan (2026-10-13): queue waits used to be cut to a
 * 20 ms / 100 ms poll because wakeups were not trusted.  Posted messages,
 * input and send results all signal the thread's queue event through
 * win32srv, so the poll is only a safety net now; a long interval keeps the
 * RPC traffic of idle GUI threads (Firefox has dozens) near zero. */
/* Queue-wait polling (step 3 of the Firefox speed-up, 2026-10-14):
 *  - SMRESULT: a thread waiting for the result of a cross-thread SendMessage
 *    must poll fast -- thread exit (destroy_thread_windows) and
 *    SendMessageCallback chains are made of many such round trips; with a
 *    250 ms poll the WWTEST P19 thread-exit cases exceeded their 2 s budget.
 *  - normal/idle: how often an otherwise idle message loop re-checks the
 *    server when nothing signalled its queue event.  Larger = fewer RPC
 *    wakeups (more CPU for the app under TCG), bounded so that state the
 *    server does not signal (timers, late posts) is still noticed. */
#define MYOS_DRIVER_SMRESULT_POLL_TIMEOUT_MS 20
#define MYOS_DRIVER_POLL_TIMEOUT_MS 100
#define MYOS_DRIVER_IDLE_POLL_TIMEOUT_MS 500
#define MYOS_DRIVER_STARTUP_POLL_GRACE_MS 300000   /* 0 measured 2026-10-15: Firefox startup 2x slower, no render in 300 s; RPC rate unchanged (the polls are per-wait status queries, not timeouts) */
#define MYOS_WIN32SRV_POSTED_MESSAGE_OWNERSHIP 1
static unsigned int queue_bits_for_message(const queued_msg_t *msg);
static void tell_thread_news( thread_id_t tid );
static thread_queue_event_t *look_at_queue( int anew );
static const char *window_class_debug_name( const window_data_t *wnd, char *buf, size_t size );
static void clear_window_update_rects( window_data_t *wnd );
static int set_window_update_rects_copy( window_data_t *wnd,
                                         const struct rectangle *rects,
                                         unsigned int count );
static thread_queue_event_t *get_thread_queue_event(thread_id_t tid, int create);
static window_data_t *find_window( user_handle_t handle );
static int session_window_entry( user_handle_t handle, struct user_entry *out );
static int window_belongs_to_current_process( user_handle_t handle );
static unsigned int handle_get_window_parents_server( struct __server_request_info *info );
static int server_window_meta_present( user_handle_t handle,
                                       wsr_window_meta_info_t *out );
static thread_id_t window_owner_tid( user_handle_t handle );
static user_handle_t ensure_desktop_window_handle(void);
static int server_window_visible_child_for_parent_paint( user_handle_t handle );
static void mark_server_window_update_for_paint( user_handle_t handle );
static int mark_server_parent_chain_for_paint( user_handle_t handle );
static int mark_server_parent_chain_update_for_paint( user_handle_t handle );
static void clear_user_handle_slot( user_handle_t handle );
static void free_window_slot( window_data_t *wnd, user_handle_t handle );
static unsigned int attach_server_window_session( window_data_t *wnd,
                                                  const wsr_session_info_t *session );
static int get_input_view( input_view_t *v );
static unsigned int post_server_owned_message(queued_msg_t *msg);
static void purge_server_posted_messages_for_window(user_handle_t win);
static unsigned int redraw_server_descendants( user_handle_t window,
                                               unsigned int flags,
                                               unsigned int *redrawn_count );

static unsigned int alloc_server_msg_id(void)
{
    uint32_t msg_id = 0;

    if (win32srv_queue_alloc_message_id( &msg_id ) < 0 || !msg_id)
        return 0;
    return msg_id;
}

static unsigned int alloc_server_hw_id(void)
{
    uint32_t hw_id = 0;

    if (win32srv_queue_alloc_hardware_id( &hw_id ) < 0 || !hw_id)
        return 0;
    return hw_id;
}

static void fill_server_queue_message_info( wsr_queue_message_info_t *out, const queued_msg_t *msg );
int myos_win32u_get_cursor_pos_fast( int *x, int *y );

static thread_id_t current_thread_id(void);

/* *status: what the server said about a message for another thread (none has no queue: PostThreadMessage fails, as on Windows) */
static int queue_post_message_server( queued_msg_t *msg, uint32_t *status )
{
    wsr_queue_message_info_t info;
    int thread = !msg || msg->win || msg->owner_tid == current_thread_id() ? 0 : 1;

    if (!msg || !msg->owner_tid || msg->type != MSG_POSTED)
        return 0;

    fill_server_queue_message_info( &info, msg );
    info.msg_id = 0;                    /* (the server numbers it) */
    info.sender_tid = 0;
    /* where the pointer is now: GetMessagePos of the receiver, and the start of a drag when the message is a title bar press */
    if (!info.x && !info.y) myos_win32u_get_cursor_pos_fast( &info.x, &info.y );
    tell_thread_news( msg->owner_tid );
    *status = 0;
    return win32srv_queue_post_message_info_async( (uint32_t)msg->owner_tid, &info, thread ? status : NULL ) == 0;
}

static void fill_server_queue_message_info( wsr_queue_message_info_t *out,
                                            const queued_msg_t *msg )
{
    memset( out, 0, sizeof(*out) );
    if (!msg) return;
    out->msg_id = msg->server_msg_id;
    out->win = (uint32_t)msg->win;
    out->msg = msg->msg;
    out->type = (uint32_t)msg->type;
    out->bits = queue_bits_for_message( msg );
    out->time = msg->time;
    out->sender_tid = (uint32_t)msg->sender_tid;
    out->wparam = (uint64_t)msg->wparam;
    out->lparam = (uint64_t)msg->lparam;
    out->x = msg->x;
    out->y = msg->y;
    out->hw_id = msg->hw_id;
    out->hw_size = msg->hw_data.size;
    out->hw_info = (uint64_t)msg->hw_data.info;
    out->hw_flags = msg->hw_data.flags;
    out->hw_source_device = msg->hw_data.source.device;
    out->hw_source_origin = msg->hw_data.source.origin;
    out->rawinput_type = (uint32_t)msg->hw_data.rawinput.type;
    out->rawinput_device = msg->hw_data.rawinput.device;
    out->rawinput_wparam = msg->hw_data.rawinput.wparam;
    out->rawinput_usage = msg->hw_data.rawinput.usage;
}

static unsigned int queue_post_hardware_message_server( queued_msg_t *msg )
{
    wsr_queue_message_info_t info;

    if (!msg || !msg->owner_tid || msg->type != MSG_HARDWARE || !msg->hw_id)
        return 0;
    fill_server_queue_message_info( &info, msg );
    tell_thread_news( msg->owner_tid );
    if (win32srv_queue_post_message_info_async( (uint32_t)msg->owner_tid, &info, NULL ) == 0)
        return msg->hw_id;
    return 0;
}

static unsigned int queue_post_hardware_message_payload_server( queued_msg_t *msg,
                                                                const void *payload,
                                                                uint32_t payload_size )
{
    wsr_queue_message_info_t info;

    if (!payload_size) return queue_post_hardware_message_server( msg );
    if (!msg || !payload || !msg->owner_tid || msg->type != MSG_HARDWARE ||
        !msg->hw_id)
        return 0;

    msg->server_msg_id = alloc_server_msg_id();
    if (!msg->server_msg_id) return 0;
    fill_server_queue_message_info( &info, msg );
    tell_thread_news( msg->owner_tid );
    if (win32srv_queue_post_message_payload_bulk_async( (uint32_t)msg->owner_tid,
                                                        &info, payload,
                                                        payload_size ) == 0)
        return msg->hw_id;
    msg->server_msg_id = 0;
    return 0;
}

static int queue_message_type_can_use_server_simple_sent( int type )
{
    return type == MSG_ASCII || type == MSG_UNICODE ||
           type == MSG_NOTIFY || type == MSG_OTHER_PROCESS;
}

static int queue_post_simple_sent_message_server( queued_msg_t *msg )
{
    wsr_queue_message_info_t info;

    if (!msg || !msg->owner_tid || !msg->sender_tid ||
        !queue_message_type_can_use_server_simple_sent( msg->type ))
        return 0;

    msg->server_msg_id = 0;             /* (the server numbers it) */
    fill_server_queue_message_info( &info, msg );
    tell_thread_news( msg->owner_tid );
    return win32srv_queue_post_message_info_async( (uint32_t)msg->owner_tid, &info, NULL ) == 0 ? 1 : -1;
}

static int queue_post_sent_message_payload_server( queued_msg_t *msg,
                                                   const struct __server_request_info *info )
{
    wsr_queue_message_info_t queue_info;
    size_t total = 0;
    unsigned char *payload = NULL;
    int ret = 0;

    if (!msg || !info || !msg->owner_tid)
        return 0;
    if (msg->type != MSG_NOTIFY && msg->type != MSG_CALLBACK &&
        msg->type != MSG_OTHER_PROCESS && msg->type != MSG_WINEVENT)
        return 0;

    for (unsigned int i = 0; i < info->data_count; i++)
    {
        if (!info->data[i].ptr && info->data[i].size) return -3;
        if (total + info->data[i].size < total) return -3;
        total += info->data[i].size;
    }
    if (!total)
    {
        if (msg->type == MSG_NOTIFY || msg->type == MSG_OTHER_PROCESS)
            return queue_post_simple_sent_message_server( msg );
        return 0;
    }
    if (total > WSR_BULK_MAX_PAYLOAD)
        return -3;
    if (msg->type == MSG_CALLBACK && total != sizeof(struct callback_msg_data))
        return 0;

    if (total)
    {
        size_t offset = 0;

        payload = malloc( total );
        if (!payload) return -2;
        for (unsigned int i = 0; i < info->data_count; i++)
        {
            if (!info->data[i].size) continue;
            memcpy( payload + offset, info->data[i].ptr, info->data[i].size );
            offset += info->data[i].size;
        }
    }

    /* only one that travels in pieces needs its number now */
    msg->server_msg_id = total > WSR_QUEUE_MESSAGE_MAX_PAYLOAD ? alloc_server_msg_id() : 0;
    fill_server_queue_message_info( &queue_info, msg );
    tell_thread_news( msg->owner_tid );
    if (win32srv_queue_post_message_payload_bulk_async( (uint32_t)msg->owner_tid,
                                                        &queue_info, payload,
                                                        (uint32_t)total ) == 0)
        ret = 1;
    else
    {
        msg->server_msg_id = 0;
        ret = -1;
    }

    free( payload );
    return ret;
}

static unsigned int collect_server_request_data( const struct __server_request_info *info,
                                                 unsigned char **alloc_out,
                                                 const void **payload_out,
                                                 unsigned int *size_out )
{
    size_t total = 0;

    if (alloc_out) *alloc_out = NULL;
    if (payload_out) *payload_out = NULL;
    if (size_out) *size_out = 0;
    if (!info || !info->data_count) return STATUS_SUCCESS;

    for (unsigned int i = 0; i < info->data_count; i++)
    {
        if (!info->data[i].ptr && info->data[i].size)
            return STATUS_INVALID_PARAMETER;
        if (total + info->data[i].size < total)
            return STATUS_BUFFER_OVERFLOW;
        total += info->data[i].size;
    }
    if (!total || total > WSR_BULK_MAX_PAYLOAD)
        return total ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;

    if (info->data_count == 1)
    {
        if (payload_out) *payload_out = info->data[0].ptr;
        if (size_out) *size_out = (unsigned int)total;
        return STATUS_SUCCESS;
    }

    if (alloc_out)
    {
        size_t offset = 0;
        unsigned char *buf = malloc( total );
        if (!buf) return STATUS_NO_MEMORY;
        for (unsigned int i = 0; i < info->data_count; i++)
        {
            if (!info->data[i].size) continue;
            memcpy( buf + offset, info->data[i].ptr, info->data[i].size );
            offset += info->data[i].size;
        }
        *alloc_out = buf;
        if (payload_out) *payload_out = buf;
        if (size_out) *size_out = (unsigned int)total;
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

static unsigned int wine_rawinput_handle_for_usage( unsigned int usage )
{
    if (usage == MYOS_HID_USAGE_MOUSE) return 1;
    if (usage == MYOS_HID_USAGE_KEYBOARD) return 2;
    return MYOS_WINE_RAWINPUT_HANDLE_BASE | (usage & 0x1fffffffu);
}

static unsigned int build_rawhid_payload( const struct hid_input *hid,
                                          const void *data,
                                          unsigned int data_size,
                                          unsigned char **payload_out,
                                          unsigned int *payload_size_out )
{
    unsigned int expected_size;
    unsigned int payload_size;
    unsigned char *payload;

    if (payload_out) *payload_out = NULL;
    if (payload_size_out) *payload_size_out = 0;
    if (!hid || !payload_out || !payload_size_out)
        return STATUS_INVALID_PARAMETER;
    if (hid->count && hid->length > UINT_MAX / hid->count)
        return STATUS_BUFFER_OVERFLOW;
    expected_size = hid->count * hid->length;
    if (expected_size != data_size || (data_size && !data))
        return STATUS_INVALID_PARAMETER;
    if (data_size > WSR_BULK_MAX_PAYLOAD - 2 * sizeof(uint32_t))
        return STATUS_BUFFER_OVERFLOW;

    payload_size = 2 * sizeof(uint32_t) + data_size;
    payload = malloc( payload_size ? payload_size : 1 );
    if (!payload) return STATUS_NO_MEMORY;
    *(uint32_t *)(payload + 0) = hid->length;
    *(uint32_t *)(payload + sizeof(uint32_t)) = hid->count;
    if (data_size) memcpy( payload + 2 * sizeof(uint32_t), data, data_size );

    *payload_out = payload;
    *payload_size_out = payload_size;
    return STATUS_SUCCESS;
}

static int fetch_server_queue_message_payload( thread_id_t tid, unsigned int msg_id,
                                               void *payload, unsigned int total,
                                               unsigned int copied )
{
    unsigned int offset = copied;

    if (!payload && total) return 0;
    if (offset > total) offset = 0;

    while (offset < total)
    {
        uint32_t payload_size = 0;
        uint32_t payload_copied = 0;
        uint32_t chunk = total - offset;
        int rc;

        if (chunk > WSR_REPLY_DATA_SIZE) chunk = WSR_REPLY_DATA_SIZE;
        rc = win32srv_queue_message_get_payload( (uint32_t)tid, msg_id,
                                                 offset,
                                                 (char *)payload + offset,
                                                 chunk, &payload_size,
                                                 &payload_copied );
        if (rc <= 0 || payload_size != total || !payload_copied ||
            payload_copied > chunk || offset + payload_copied > total)
            return 0;
        offset += payload_copied;
    }

    return 1;
}

static int fetch_server_send_result_payload( thread_id_t tid, void *payload,
                                             unsigned int total,
                                             unsigned int copied )
{
    unsigned int offset = copied;

    if (!payload && total) return 0;
    if (offset > total) offset = 0;

    while (offset < total)
    {
        uint32_t bits = 0;
        uint64_t result = 0;
        uint32_t payload_size = 0;
        uint32_t payload_copied = 0;
        uint32_t chunk = total - offset;
        int rc;

        if (chunk > WSR_REPLY_DATA_SIZE) chunk = WSR_REPLY_DATA_SIZE;
        rc = win32srv_send_result_get_payload_chunk( (uint32_t)tid, 0,
                                                     offset, &bits, &result,
                                                     (char *)payload + offset,
                                                     chunk, &payload_size,
                                                     &payload_copied );
        if (rc <= 0 || payload_size != total || !payload_copied ||
            payload_copied > chunk || offset + payload_copied > total)
            return 0;
        offset += payload_copied;
    }

    return 1;
}

static thread_id_t current_thread_id(void)
{
    /* TEB first: ntdll fills ClientId.UniqueThread at thread start, and this
     * runs on every shim request (myos_thread_self was 538k syscalls per
     * Firefox page load). */
    TEB *teb = NtCurrentTeb();
    int tid;

    if (teb && (ULONG_PTR)teb->ClientId.UniqueThread)
        return (thread_id_t)(ULONG_PTR)teb->ClientId.UniqueThread;
    tid = myos_thread_self();
    if (tid > 0) {
        if (teb) teb->ClientId.UniqueThread = (HANDLE)(ULONG_PTR)tid;   /* cache for the initial thread */
        return (thread_id_t)tid;
    }
    return (thread_id_t)myos_get_pid();
}

static unsigned int current_process_id(void)
{
    TEB *teb = NtCurrentTeb();
    unsigned int pid = teb ? (unsigned int)(ULONG_PTR)teb->ClientId.UniqueProcess : 0;
    return pid ? pid : (unsigned int)myos_get_pid();
}

static int thread_matches(thread_id_t owner, thread_id_t tid)
{
    return !owner || !tid || owner == tid;
}

static int server_queue_message_targets_dead_window(const wsr_queue_message_info_t *msg)
{
    if (!msg || !msg->win) return 0;
    return !session_window_entry( (user_handle_t)msg->win, NULL ) &&
           !find_window( (user_handle_t)msg->win ) &&
           !server_window_meta_present( (user_handle_t)msg->win, NULL );
}

static unsigned int queue_bits_for_hardware_message(unsigned int msg)
{
    switch (msg)
    {
    case WM_MOUSEMOVE:
    case WM_NCMOUSEMOVE:
        return MYOS_QS_MOUSEMOVE;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONUP:
    case WM_NCLBUTTONDBLCLK:
    case WM_NCRBUTTONDOWN:
    case WM_NCRBUTTONUP:
    case WM_NCRBUTTONDBLCLK:
    case WM_NCMBUTTONDOWN:
    case WM_NCMBUTTONUP:
    case WM_NCMBUTTONDBLCLK:
    case WM_NCXBUTTONDOWN:
    case WM_NCXBUTTONUP:
    case WM_NCXBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        return MYOS_QS_MOUSEBUTTON;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
    case WM_DEADCHAR:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_SYSCHAR:
    case WM_SYSDEADCHAR:
        return MYOS_QS_KEY;
    case WM_INPUT:
    case WM_INPUT_DEVICE_CHANGE:
        return MYOS_QS_RAWINPUT;
    default:
        if (msg >= WM_POINTERUPDATE && msg <= WM_POINTERLEAVE)
            return MYOS_QS_POINTER;
        return MYOS_QS_INPUT;
    }
}

static unsigned int queue_bits_for_message(const queued_msg_t *msg)
{
    if (!msg) return 0;

    if (msg->type == MSG_UNICODE || msg->type == MSG_ASCII || msg->type == MSG_NOTIFY ||
        msg->type == MSG_CALLBACK || msg->type == MSG_CALLBACK_RESULT ||
        msg->type == MSG_OTHER_PROCESS || msg->type == MSG_WINEVENT)
        return MYOS_QS_SENDMESSAGE;
    if (msg->type == MSG_HARDWARE)
        return queue_bits_for_hardware_message(msg->msg);
    return MYOS_QS_POSTMESSAGE | MYOS_QS_ALLPOSTMESSAGE;
}

static unsigned int get_internal_queue_bits_for_tid(thread_id_t tid)
{
    unsigned int bits = MYOS_QS_DRIVER;
    thread_queue_event_t *queue = get_thread_queue_event( tid ? tid : current_thread_id(), 0 );

    if (queue && (queue->look.bits & MYOS_QS_SERVER_INPUT))
        bits |= MYOS_QS_HARDWARE;
    return bits;
}

/* wineserver's get_message clears the changed bits of the kinds it looked at, found or not:
 * posted kinds (and QS_ALLPOSTMESSAGE for the whole message range), input, paint - whatever the
 * window filter */
static unsigned int get_message_clears_changed(unsigned int filter, unsigned int first, unsigned int last)
{
    unsigned int clear = 0;

    if (filter & MYOS_QS_POSTMESSAGE)
    {
        clear |= MYOS_QS_POSTMESSAGE | QS_HOTKEY | MYOS_QS_TIMER;
        if (!first && (!last || last == ~0u)) clear |= MYOS_QS_ALLPOSTMESSAGE;
    }
    if (filter & MYOS_QS_INPUT) clear |= MYOS_QS_INPUT;
    if (filter & MYOS_QS_PAINT) clear |= MYOS_QS_PAINT;
    return clear;
}

static int queue_message_type_is_sent(int type)
{
    return type == MSG_UNICODE || type == MSG_ASCII ||
           type == MSG_NOTIFY || type == MSG_CALLBACK ||
           type == MSG_CALLBACK_RESULT || type == MSG_OTHER_PROCESS ||
           type == MSG_WINEVENT;
}

/* the queue in a line of the log */
static const char *queue_text( const thread_queue_event_t *q, char *buf, size_t size )
{
    if (!q) return "no queue";
    snprintf( buf, size, "there 0x%x new 0x%x timer in %u paint %u | wanted 0x%x/0x%x | valid %u news %u asked %u/%u", q->look.bits, q->look.fresh,
              q->look.timer_next_ms, q->look.paint, q->wake_mask, q->changed_mask, q->look.valid, q->look.news, q->look_asked,
              q->asked ? *q->asked : 0 );
    return buf;
}

/* After a [GETMSG-SPIN] line the next steps of that thread are told one by one: which bits it saw, what each request answered. */
static unsigned int spin_trace_left, spin_trace_tid;
static void spin_trace( const char *what, unsigned int a, unsigned int b )
{
    char line[360], text[200];

    if (!spin_trace_left || spin_trace_tid != (unsigned)current_thread_id()) return;
    spin_trace_left--;
    snprintf( line, sizeof(line), "[SPIN-TRACE] %s -> 0x%x (0x%x) | %s\n", what, a, b,
              queue_text( get_thread_queue_event( current_thread_id(), 0 ), text, sizeof(text) ) );
    shim_raw_print( line );
}

/* last get_message filters per thread (diagnostics for [QWAIT-SPIN]) */
static struct { unsigned int tid, flags, win, first, last, n; } gm_last[16];
static unsigned int dq_fail_n, dq_fail_status, dq_dead_n, dq_dead_type, dq_misr_n, dq_misr_owner, dq_misr_win, dq_none_n, dq_ok_n;
static void gm_note(unsigned int tid, unsigned int flags, unsigned int win, unsigned int first, unsigned int last)
{
    unsigned int i, slot = tid % 16;
    for (i = 0; i < 16; i++) if (gm_last[i].tid == tid) { slot = i; break; }
    if (gm_last[slot].tid != tid) gm_last[slot].n = 0;
    gm_last[slot].tid = tid; gm_last[slot].flags = flags; gm_last[slot].win = win;
    gm_last[slot].first = first; gm_last[slot].last = last; gm_last[slot].n++;
}

/* Init flag */
static int                  shim_initialized = 0;
/* Threads that are destroying all windows of a thread right now (their parents are painted once, at the end).  By thread: a
 * plain counter lost a step when two threads ended at the same moment, and from then on no parent was painted after a
 * child window had gone. */
static volatile unsigned int destroy_cleanup_tids[16];
static void destroy_cleanup_enter(void)
{
    unsigned int self = (unsigned int)myos_thread_self(), i;
    for (i = 0; i < 16; i++) if (__sync_bool_compare_and_swap( &destroy_cleanup_tids[i], 0, self )) return;
}
static void destroy_cleanup_leave(void)
{
    unsigned int self = (unsigned int)myos_thread_self(), i;
    for (i = 0; i < 16; i++) if (destroy_cleanup_tids[i] == self) { __sync_lock_release( &destroy_cleanup_tids[i] ); return; }
}
static int destroy_cleanup_running(void)
{
    unsigned int self = (unsigned int)myos_thread_self(), i;
    for (i = 0; i < 16; i++) if (destroy_cleanup_tids[i] == self) return 1;
    return 0;
}
void myos_server_shim_init( void );

/* This process's tables of windows, classes, handles and thread queues.  wineserver does all of this in one
 * thread; here every thread of the program does it for itself.  The search for a free place was a look and then a
 * write: two threads that made a window at the same moment got the same place, and the window of the one belonged to
 * the other (Excel waited for ever in CreateWindow for its own WM_GETMINMAXINFO, because the thread it was sent to
 * waited for a lock this one held; 36 of 6400 windows were not made - 2026-12-23, build/apptest/apps/winthread.c).
 * So a place is taken, given back and a table grown under this lock.  It is a leaf: nothing under it asks
 * WIN32SRV or takes another lock.  A growing table stays where it is, other threads hold pointers into it. */
static pthread_mutex_t table_mutex = PTHREAD_MUTEX_INITIALIZER;
static void table_lock( void ) { pthread_mutex_lock( &table_mutex ); }
static void table_unlock( void ) { pthread_mutex_unlock( &table_mutex ); }
/* the lock until the end of the block; also for a window's list of update rectangles, which any thread may add to
 * (InvalidateRect) while the window's own thread paints */
static inline void table_guard_end( int *unused ) { (void)unused; table_unlock(); }
#define TABLE_GUARD() int table_guard __attribute__((cleanup(table_guard_end), unused)) = (table_lock(), 0)

static int grow_zeroed_array( void **array, unsigned int *capacity, unsigned int needed,
                              unsigned int initial_capacity, unsigned int max_capacity, size_t elem_size )
{
    unsigned int new_capacity;
    size_t old_end, new_end;
    int ok = 1;

    if (*capacity >= needed) return 1;
    if (needed > max_capacity) return 0;
    table_lock();
    if (*capacity < needed)
    {
        new_capacity = *capacity ? *capacity : initial_capacity;
        if (!new_capacity) new_capacity = 1;
        while (new_capacity < needed) new_capacity *= 2;
        if (new_capacity > max_capacity) new_capacity = max_capacity;
        if (!*array)            /* room for the biggest table; memory follows as it grows */
        {
            void *base = NULL;
            SIZE_T size = (SIZE_T)max_capacity * elem_size;
            if (NtAllocateVirtualMemory( GetCurrentProcess(), &base, 0, &size, MEM_RESERVE, PAGE_READWRITE )) ok = 0;
            else *array = base;
        }
        if (ok)
        {
            old_end = ((size_t)*capacity * elem_size + 0xfff) & ~(size_t)0xfff;
            new_end = ((size_t)new_capacity * elem_size + 0xfff) & ~(size_t)0xfff;
            if (new_end > old_end)
            {
                void *addr = (char *)*array + old_end;
                SIZE_T size = new_end - old_end;
                if (NtAllocateVirtualMemory( GetCurrentProcess(), &addr, 0, &size, MEM_COMMIT, PAGE_READWRITE )) ok = 0;
            }
        }
        if (ok)
        {
            __sync_synchronize();
            *capacity = new_capacity;
        }
    }
    table_unlock();
    return ok;
}

static thread_queue_event_t *get_thread_queue_event(thread_id_t tid, int create)
{
    if (!tid) tid = current_thread_id();

    for (unsigned int i = 0; i < thread_queue_event_capacity; i++)
    {
        thread_queue_event_t *event = &thread_queue_events[i];
        if (event->active && event->tid == tid) return event;
    }

    if (!create) return NULL;
    table_lock();
    for (unsigned int i = 0; i < thread_queue_event_capacity; i++)      /* another thread may have made it meanwhile */
    {
        thread_queue_event_t *event = &thread_queue_events[i];
        if (event->active && event->tid == tid) { table_unlock(); return event; }
    }
    /* Grow only when every entry is taken.  This used to ask for capacity + 1 on every new thread,
     * and grow_zeroed_array doubles: the table doubled per thread (24 threads with a queue = 1.2 GB
     * of zeros - Mesa installs a window hook in each of its threads, Firefox ran out of memory). */
    {
        unsigned int used = 0;
        for (unsigned int i = 0; i < thread_queue_event_capacity; i++)
            if (thread_queue_events[i].active) used++;
        if (used >= thread_queue_event_capacity &&
            !grow_zeroed_array( (void **)&thread_queue_events, &thread_queue_event_capacity,
                                thread_queue_event_capacity + 1,
                                64, 16384, sizeof(*thread_queue_events) ))
        {
            table_unlock();
            return NULL;
        }
    }

    for (unsigned int i = 0; i < thread_queue_event_capacity; i++)
    {
        thread_queue_event_t *event = &thread_queue_events[i];
        if (event->active) continue;
        event->tid = tid;
        event->event_handle = NULL;
        event->queue_obj_idx = -1;
        event->wake_mask = 0;
        event->changed_mask = ~0u;
        memset( &event->look, 0, sizeof(event->look) );
        event->asked = NULL;
        event->input_shown = 0;
        __sync_synchronize();       /* readers look without the lock: complete before it counts */
        event->active = 1;
        table_unlock();
        return event;
    }
    table_unlock();
    return NULL;
}

static int ensure_user_handles_capacity( unsigned int needed )
{
    if (needed > MAX_USER_HANDLES) return 0;
    return grow_zeroed_array( (void **)&user_handles, &user_handles_capacity,
                              needed, INITIAL_USER_HANDLES, MAX_USER_HANDLES, sizeof(*user_handles) );
}

static int ensure_windows_capacity( unsigned int needed )
{
    return grow_zeroed_array( (void **)&windows, &windows_capacity,
                              needed, INITIAL_WINDOWS, MAX_USER_HANDLES, sizeof(*windows) );
}

static int ensure_classes_capacity( unsigned int needed )
{
    return grow_zeroed_array( (void **)&classes, &classes_capacity,
                              needed, INITIAL_CLASSES, 16384, sizeof(*classes) );
}

static unsigned int post_server_owned_message(queued_msg_t *msg)
{
    if (!msg) return STATUS_INVALID_PARAMETER;

    if (msg->type == MSG_POSTED)
    {
        uint32_t status;

        if (queue_post_message_server( msg, &status )) return status;

        DbgPrint("[SHIM] posted message server-unavailable tid=%u win=%x msg=0x%x\n",
                 (unsigned)msg->owner_tid, (unsigned)msg->win, msg->msg);
        return STATUS_NOT_IMPLEMENTED;
    }

    return STATUS_INVALID_PARAMETER;
}

int __cdecl myos_wine_server_fd_to_handle( int fd, unsigned int access, unsigned int attr, HANDLE *handle )
{
    (void)fd;
    (void)access;
    (void)attr;
    if (handle) *handle = 0;
    return STATUS_NOT_IMPLEMENTED;
}

int __cdecl myos_wine_server_handle_to_fd( HANDLE handle, unsigned int access, int *fd, unsigned int *options )
{
    return myos_d3dkmt_handle_to_fd( handle, access, fd, options );
}

/* ========================================================================
 * Shared session memory management
 *
 * Wine's win32u reads class/window/desktop/queue/input data from
 * shared_object_t structures in a memory-mapped section. win32srv owns
 * the named shared-memory region, object allocation, and user_entries[]
 * that map handle indices to shared object offsets.
 *
 * The memory layout:
 *   [0 .. sizeof(session_shm_t)-1]  : session_shm_t (user_entries[])
 *   [session_shm_t .. end]          : shared_object_t pool
 * ======================================================================== */

/* Aligned shared object size */
#define SHARED_OBJ_SIZE  WSR_SESSION_SHARED_OBJECT_SIZE
#define SESSION_SHARED_OBJECT_LIMIT WSR_SESSION_SHARED_OBJECT_LIMIT
#define SESSION_MEM_SIZE WSR_SESSION_MEM_SIZE
#define SESSION_HEADER_SIZE WSR_SESSION_HEADER_SIZE

/* Session memory block mapped from win32srv-owned named shared memory. */
static unsigned char *session_mem = NULL;
static unsigned int   session_obj_capacity = 0;
static int            session_shm_id = -1;

static unsigned int shared_object_limit(void)
{
    return SESSION_SHARED_OBJECT_LIMIT;
}

static int ensure_shared_object_capacity( unsigned int needed )
{
    unsigned int limit = shared_object_limit();
    unsigned int new_capacity;

    if (session_obj_capacity >= needed) return 1;
    if (needed > limit) return 0;
    new_capacity = session_obj_capacity ? session_obj_capacity : INITIAL_SHARED_OBJECTS;
    if (!new_capacity) new_capacity = 1;
    while (new_capacity < needed)
    {
        if (new_capacity > (unsigned int)(~0u / 2)) return 0;
        new_capacity *= 2;
    }
    if (new_capacity > limit) new_capacity = limit;
    session_obj_capacity = new_capacity;
    return session_obj_capacity >= needed;
}

/* Desktop/input shared objects are process-wide; message queues are per thread. */
static int            desktop_obj_idx = -1;
static int            input_obj_idx = -1;

/* The base address where Wine maps the session — for NtOpenSection/NtMapViewOfSection
 * We pre-allocate at a fixed address (or let the system choose).
 * The session section handle is 0x80000001 (sentinel) */
#define SESSION_SECTION_HANDLE ((HANDLE)(LONG_PTR)0x80000001)

static session_shm_t *get_session_shm(void)
{
    return (session_shm_t *)session_mem;
}

static shared_object_t *get_shared_object(int idx)
{
    if (!session_mem || idx < 0 || (unsigned int)idx >= session_obj_capacity) return NULL;
    size_t offset = SESSION_HEADER_SIZE + (size_t)idx * SHARED_OBJ_SIZE;
    return (shared_object_t *)(session_mem + offset);
}

static size_t shared_object_offset(int idx)
{
    return SESSION_HEADER_SIZE + (size_t)idx * SHARED_OBJ_SIZE;
}

/* The numbers WIN32SRV counts for every window (win32srv_proto.h, WSR_SESSION_WINDOW_NEWS_OBJ_INDEX); NULL with a server that does not count yet (an
 * update: until the next start). */
static const volatile wsr_session_counts_t *server_counts(void)
{
    const volatile wsr_session_counts_t *counts;

    if (!session_mem) return NULL;
    counts = (const volatile void *)((const char *)session_mem + shared_object_offset( WSR_SESSION_WINDOW_NEWS_OBJ_INDEX ));
    return counts->magic == WSR_SESSION_COUNTS_MAGIC ? counts : NULL;
}

/* Does the server keep what there is to paint all by itself?  (WSR_OP_WINDOW_EXPOSE / _REDRAW in win32srv_proto.h; false between an update and the
 * restart: then the old ways are taken, each window's whole state is told.) */
static int server_paints(void)
{
    const volatile wsr_session_counts_t *counts = server_counts();
    return counts && counts->paints;
}

static int window_news( user_handle_t window, unsigned int kind, unsigned int *count )
{
    const volatile wsr_session_counts_t *counts = server_counts();

    *count = 0;
    if (!counts || !window) return 0;
    *count = ((const volatile unsigned int *)counts)[WSR_WINDOW_NEWS_SLOT( window, kind )];
    return 1;
}

static uint32_t server_tree_generation(void)
{
    const volatile wsr_session_counts_t *counts = server_counts();
    return counts ? counts->tree : win32srv_tree_generation();
}

static uint32_t server_hook_generation(void)
{
    const volatile wsr_session_counts_t *counts = server_counts();
    return counts ? counts->hooks : win32srv_hook_generation();
}

/* ---- The calling thread's message queue: what this program knows about it ----
 *
 * WIN32SRV keeps the queue.  With the answer to every look for a message (and to QUEUE_STATUS) it tells how the queue looks after it
 * (wsr_queue_look_t): which kinds of messages are there, which of them are new, when the next timer becomes due.  That stays true until
 *  - something comes: the server counts that in the shared memory, and so does another thread right before it sends something, because its message
 *    may still be on the way when it tells the receiver by other means;
 *  - a timer becomes due;
 *  - the thread itself asks for something that may change its queue (win32srv_queue_asked);
 *  - three seconds have passed - a thread that is not heard of for five counts as hung.
 * Until then nothing has to be asked: a message costs its receiver one request, and to wait, or to look into an empty queue, costs none.  (Until
 * 2026-12-26 every program kept a second account of its queue beside the server's, both were compared before and after each message, and a posted
 * message took 14 requests from PostMessage to the next wait.) */
static volatile unsigned int *thread_news( thread_id_t tid )
{
    if (!session_mem) return NULL;
    return (volatile unsigned int *)((char *)session_mem + shared_object_offset( WSR_SESSION_NEWS_OBJ_INDEX )) +
           WSR_SESSION_NEWS_SLOT( (uint32_t)tid );
}

/* something for another thread is about to be sent */
static void tell_thread_news( thread_id_t tid )
{
    volatile unsigned int *news = tid != current_thread_id() ? thread_news( tid ) : NULL;
    if (news) __sync_fetch_and_add( news, 1 );
}

static int look_is_true( const thread_queue_event_t *queue )
{
    const volatile unsigned int *news = thread_news( queue->tid );
    unsigned int age = NtGetTickCount() - queue->look_tick;

    return queue->look.valid && queue->asked && *queue->asked == queue->look_asked && news && *news == queue->look.news &&
           age < 3000 && age < queue->look.timer_next_ms;
}

/* May something have come for the calling thread, or gone, that it has not been told?  No request. */
int myos_win32u_queue_news(void)
{
    thread_queue_event_t *queue = get_thread_queue_event( current_thread_id(), 0 );
    return !queue || !look_is_true( queue );
}

static int shared_object_index_from_offset(uint64_t offset,
                                           unsigned int *out_idx)
{
    uint64_t rel;
    uint64_t idx;

    if (offset < SESSION_HEADER_SIZE) return 0;
    rel = offset - SESSION_HEADER_SIZE;
    if (rel % SHARED_OBJ_SIZE) return 0;
    idx = rel / SHARED_OBJ_SIZE;
    if (idx >= SESSION_SHARED_OBJECT_LIMIT) return 0;
    if (out_idx) *out_idx = (unsigned int)idx;
    return 1;
}

/* Allocate a new shared object, return its index. Sets id and seq=0 (even = unlocked). */
static int alloc_shared_object(void)
{
    wsr_session_info_t info;
    int idx;
    shared_object_t *obj;

    if (win32srv_session_alloc_object_range( 1, &info ) < 0)
        return -1;
    if (info.index >= SESSION_SHARED_OBJECT_LIMIT ||
        info.object_count <= info.index ||
        info.id == 0)
        return -1;

    idx = (int)info.index;
    if (idx < 0 || (unsigned int)idx >= SESSION_SHARED_OBJECT_LIMIT)
        return -1;
    if (!ensure_shared_object_capacity((unsigned int)idx + 1))
        return -1;

    obj = get_shared_object(idx);
    if (!obj || obj->id != info.id)
        return -1;

    return idx;
}

/* Seqlock writers.  Shared session objects are written by WIN32SRV and by the client's own
 * in-process shim; the plain `seq++ ... seq++` of both was no lock at all: two writers on two
 * CPUs lose an increment and the counter stays odd for ever - every reader then spins (Surface
 * Laptop with 4 CPUs: a white window and a thread at 240000 yields per second in
 * shared_object_acquire_seqlock).  The odd state is the writer lock now: begin waits for an even
 * value and takes it with a compare-and-swap, end adds one atomically.  A writer that died with
 * the lock (its process was killed) is taken over after a bounded wait. */
extern void myos_task_yield(void);
static inline void shim_seq_write_begin(volatile uint64_t *seq)
{
    unsigned int spins = 0;
    for (;;)
    {
        uint64_t v = *seq;
        if (!(v & 1)) { if (__sync_bool_compare_and_swap(seq, v, v + 1)) return; continue; }
        if (++spins < 64) { YieldProcessor(); continue; }
        if (spins < 4096) { myos_task_yield(); continue; }
        if (__sync_bool_compare_and_swap(seq, v, v + 2)) return;      /* stale writer: the lock is ours, still odd */
    }
}
static inline void shim_seq_write_end(volatile uint64_t *seq)
{
    __sync_fetch_and_add(seq, 1);
}

/* Write-lock a shared object (seq odd = a writer has it), write data, then unlock (even) */
static void shared_obj_begin_write(shared_object_t *obj)
{
    shim_seq_write_begin((volatile uint64_t *)&obj->seq);
}

static void shared_obj_end_write(shared_object_t *obj)
{
    shim_seq_write_end((volatile uint64_t *)&obj->seq);
}

static int ensure_thread_queue_object(thread_queue_event_t *queue)
{
    shared_object_t *qobj;
    int idx;

    if (!queue) return 0;
    if (queue->queue_obj_idx >= 0) return 1;

    idx = alloc_shared_object();
    if (idx < 0) return 0;
    /* a hook another thread sets for this one can come at the same moment (the object nobody takes goes back with the process) */
    if (!__sync_bool_compare_and_swap( &queue->queue_obj_idx, -1, idx )) return 1;

    qobj = get_shared_object( queue->queue_obj_idx );
    if (!qobj) return 0;

    shared_obj_begin_write( qobj );
    qobj->shm.queue.access_time = (uint64_t)NtGetTickCount() * 10000ULL;
    qobj->shm.queue.wake_mask = queue->wake_mask;
    qobj->shm.queue.wake_bits = queue->look.bits;
    qobj->shm.queue.changed_mask = queue->changed_mask;
    qobj->shm.queue.changed_bits = queue->look.fresh;
    qobj->shm.queue.internal_bits = get_internal_queue_bits_for_tid( queue->tid );
    shared_obj_end_write( qobj );
    return 1;
}

static void write_thread_queue_state(thread_queue_event_t *queue)
{
    shared_object_t *qobj;

    if (!queue || !ensure_thread_queue_object( queue )) return;
    qobj = get_shared_object( queue->queue_obj_idx );
    if (!qobj) return;

    shared_obj_begin_write( qobj );
    qobj->shm.queue.access_time = (uint64_t)NtGetTickCount() * 10000ULL;
    qobj->shm.queue.wake_mask = queue->wake_mask;
    qobj->shm.queue.wake_bits = queue->look.bits;
    qobj->shm.queue.changed_mask = queue->changed_mask;
    qobj->shm.queue.changed_bits = queue->look.fresh;
    qobj->shm.queue.internal_bits = get_internal_queue_bits_for_tid( queue->tid );
    shared_obj_end_write( qobj );
}

/* WIN32SRV has told how the calling thread's queue looks. */
static void look_taken( thread_queue_event_t *queue, const wsr_queue_look_t *look, uint32_t asked, unsigned int tick )
{
    if (!queue->asked) queue->asked = win32srv_queue_asked();
    queue->look = *look;
    queue->look_asked = asked;
    queue->look_tick = tick;
    write_thread_queue_state( queue );
}

/* ... with the answer to the request just made: 0 = it has not */
static int look_from_answer( thread_queue_event_t *queue, unsigned int tick )
{
    wsr_queue_look_t look;
    uint32_t asked;

    if (!queue || !win32srv_queue_look( &look, &asked )) return 0;
    look_taken( queue, &look, asked, tick );
    return 1;
}

/* The calling thread's queue as it looks now; anew: ask in any case. */
static thread_queue_event_t *look_at_queue( int anew )
{
    thread_queue_event_t *queue = get_thread_queue_event( current_thread_id(), 1 );
    unsigned int tick = NtGetTickCount();
    wsr_queue_look_t look;

    if (!queue || (!anew && look_is_true( queue ))) return queue;
    if (win32srv_queue_status( (uint32_t)queue->tid, 0, &look ) || !look_from_answer( queue, tick ))
    {
        memset( &queue->look, 0, sizeof(queue->look) );         /* no answer: nothing is known */
        write_thread_queue_state( queue );
    }
    return queue;
}

/* What a wait is for: the server sets the queue's event when something of that comes.  (0/0 would mean "anything" to it.) */
static void queue_want( thread_queue_event_t *queue, unsigned int wake_mask, unsigned int changed_mask )
{
    if (queue->wake_mask == wake_mask && queue->changed_mask == changed_mask) return;
    queue->wake_mask = wake_mask;
    queue->changed_mask = changed_mask;
    write_thread_queue_state( queue );
    win32srv_queue_update( (uint32_t)queue->tid, 0, 0, wake_mask, changed_mask ? changed_mask : MYOS_QS_DRIVER, WSR_QUEUE_EVENT_UNCHANGED, 0 );
}

/* The queue's event has ended a wait.  The server is asked what for, and takes the event back when it is nothing this wait wants. */
void myos_win32u_queue_woken(void)
{
    look_at_queue( 1 );
}

/* before the queue's state is read (GetQueueStatus, GetInputState) */
void myos_win32u_queue_refresh(void)
{
    look_at_queue( 0 );
}

/* A wait ends and a message from another thread stands there: has one before it ended the same way, without a look for messages since? */
int myos_win32u_sent_message_left(void)
{
    thread_queue_event_t *queue = get_thread_queue_event( current_thread_id(), 0 );
    return queue && queue->sent_waits++;
}

#if MYOS_WINE_INPUT_HANG_DEBUG
static void input_diag_log_state( const char *tag, thread_id_t tid,
                                  unsigned int wake_mask, unsigned int changed_mask,
                                  unsigned int requested_timeout_ms,
                                  unsigned int bits, unsigned int extra_a,
                                  unsigned int extra_b )
{
    unsigned int now = NtGetTickCount();
    unsigned int first_win = 0, first_msg = 0, first_owner = 0, first_hw = 0;
    int first_type = -1;
    unsigned int matched = 0, dead = 0, hw = 0, sent = 0, posted = 0;
    thread_queue_event_t *queue;
    input_view_t v;
    char line[640];

    if (!MYOS_WINE_DEBUG_OUTPUT) return;
    get_input_view( &v );
    if (!tid) tid = current_thread_id();

    queue = get_thread_queue_event( tid, 0 );
    snprintf( line, sizeof(line),
              "[WINE-HANG:%s t=%u.%03u] pid=%u tid=%u wake=0x%x changed=0x%x "
              "req_ms=%u bits=0x%x qcnt=%d match=%u dead=%u hw=%u sent=%u posted=%u "
              "first_win=%x first_msg=0x%x first_type=%d first_owner=%u first_hw=%u "
              "fg=%x focus=%x active=%x capture=%x evt=%p ewake=0x%x echg=0x%x extra=%u/%u\n",
              tag ? tag : "?",
              now / 1000, now % 1000, current_process_id(), (unsigned int)tid,
              wake_mask, changed_mask, requested_timeout_ms, bits,
              0, matched, dead, hw, sent, posted,
              first_win, first_msg, first_type, first_owner, first_hw,
              (unsigned int)v.foreground, (unsigned int)v.own.focus,
              (unsigned int)v.own.active, (unsigned int)v.own.capture,
              queue ? queue->event_handle : NULL,
              queue ? queue->look.bits : 0, queue ? queue->look.fresh : 0,
              extra_a, extra_b );
    myos_wine_print_always( line );
}

static int input_diag_should_log_interval( unsigned int *last_tick, unsigned int interval_ms )
{
    unsigned int now = NtGetTickCount();

    if (!last_tick) return 0;
    if (!*last_tick || now - *last_tick >= interval_ms)
    {
        *last_tick = now;
        return 1;
    }
    return 0;
}

static void input_diag_log_window_owner( const char *tag, const window_data_t *wnd )
{
    char cls_name[64];
    char line[384];
    unsigned int now = NtGetTickCount();
    TEB *teb = NtCurrentTeb();

    if (!MYOS_WINE_DEBUG_OUTPUT || !wnd) return;
    snprintf( line, sizeof(line),
              "[WINE-HANG:%s t=%u.%03u] pid=%u mytid=%u tebtid=%u hwnd=%x "
              "owner=%u parent=%x class=%s style=0x%x ex=0x%x rect=(%d,%d)-(%d,%d)\n",
              tag ? tag : "wnd", now / 1000, now % 1000,
              current_process_id(), (unsigned int)myos_thread_self(),
              teb ? (unsigned int)(ULONG_PTR)teb->ClientId.UniqueThread : 0,
              (unsigned int)wnd->handle, (unsigned int)wnd->owner_tid,
              (unsigned int)wnd->parent,
              window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
              wnd->style, wnd->ex_style, wnd->window_rect.left,
              wnd->window_rect.top, wnd->window_rect.right,
              wnd->window_rect.bottom );
    myos_wine_print_always( line );
}
#endif

unsigned int myos_win32u_queue_wait_timeout_ms(unsigned int wake_mask,
                                                unsigned int changed_mask,
                                                unsigned int requested_timeout_ms,
                                                unsigned int has_external_handles)
{
    thread_queue_event_t *queue = look_at_queue( 0 );
    unsigned int mask = wake_mask | changed_mask;
    unsigned int signaled;
    unsigned int now = NtGetTickCount();
    unsigned int bits = queue ? queue->look.bits : 0;
    unsigned int next_timer_timeout = MYOS_WAIT_INFINITE;
    unsigned int timeout = requested_timeout_ms;
    static unsigned int first_queue_wait_tick;

    if (!first_queue_wait_tick)
        first_queue_wait_tick = now;

    if (queue && queue->look.valid && queue->look.timer_next_ms != MYOS_WAIT_INFINITE)
    {
        unsigned int age = now - queue->look_tick;
        next_timer_timeout = age < queue->look.timer_next_ms ? queue->look.timer_next_ms - age : 0;
    }

    spin_trace( "wait", requested_timeout_ms, next_timer_timeout );
    {   /* call-rate detector: the message wait itself may return at once on an external
         * handle, so count every entry here as well (same 5 s window as below) */
        static unsigned int call_count, call_window_start, call_logged;
        if (now - call_window_start >= 5000) { call_window_start = now; call_count = 0; }
        if (++call_count == 4000 && call_logged < 60)
        {
            char line[400], text[200];
            call_logged++;
            snprintf( line, sizeof(line),
                      "[QWAIT-RATE] tid=%u 4000 queue waits in <5 s: wake=0x%x changed=0x%x ext=%u timeout=%u | %s\n",
                      (unsigned)current_thread_id(), wake_mask, changed_mask, has_external_handles, requested_timeout_ms,
                      queue_text( queue, text, sizeof(text) ) );
            shim_raw_print( line );
        }
    }

    /* wineserver's is_signaled(): (wake_bits & wake_mask) || (changed_bits & changed_mask).  The test
     * was "contents & (wake_mask | changed_mask)", so a kind that stayed in the queue (a sent message
     * or a due timer the program does not take) ended every MsgWaitForMultipleObjects(QS_ALLINPUT)
     * at once - Word / Excel / Acrobat kept a core busy after their window had closed (2026-12-03). */
    signaled = queue ? (bits & wake_mask) | (queue->look.fresh & changed_mask) : 0;
    if (signaled)
    {
        /* Spin detector (2026-11-09, Firefox main thread at 4000 queue-status RPCs/s): the
         * wait keeps returning at once because the server reports a pending message that
         * the following peek never takes.  One line per 5 s names the thread and the bits. */
        static unsigned int spin_count, spin_window_start, spin_logged;
        if (now - spin_window_start >= 5000) { spin_window_start = now; spin_count = 0; }
        if (++spin_count == 400 && spin_logged < 60)
        {
            char line[400], text[200];
            spin_logged++;
            snprintf( line, sizeof(line),
                      "[QWAIT-SPIN] tid=%u 400 immediate wait returns in <5 s: wake=0x%x changed=0x%x timeout=%u | %s\n",
                      (unsigned)current_thread_id(), wake_mask, changed_mask, requested_timeout_ms, queue_text( queue, text, sizeof(text) ) );
            shim_raw_print( line );           /* myos_print is #defined to the gated debug print here */
            {
                unsigned int gi;
                for (gi = 0; gi < 16; gi++)
                    if (gm_last[gi].tid == (unsigned)current_thread_id())
                    {
                        snprintf( line, sizeof(line), "[QWAIT-SPIN] tid=%u last get_message: flags 0x%x win 0x%x range 0x%x..0x%x (%u calls)\n",
                                  gm_last[gi].tid, gm_last[gi].flags, gm_last[gi].win, gm_last[gi].first, gm_last[gi].last, gm_last[gi].n );
                        shim_raw_print( line );
                        snprintf( line, sizeof(line), "[QWAIT-SPIN] process peeks: ok %u none %u fail %u (0x%x) dead %u (type %u) misrouted %u (win 0x%x owner %u)\n",
                                  dq_ok_n, dq_none_n, dq_fail_n, dq_fail_status, dq_dead_n, dq_dead_type, dq_misr_n, dq_misr_win, dq_misr_owner );
                        shim_raw_print( line );
                    }
            }
        }
        return 0;
    }
#if MYOS_WINE_INPUT_HANG_DEBUG
    if (!has_external_handles &&
        (requested_timeout_ms == MYOS_WAIT_INFINITE || requested_timeout_ms > 1000))
    {
        static unsigned int last_queue_wait_log;
        unsigned int log_interval = (mask & MYOS_QS_SMRESULT) ? 5000 : 30000;

        if (input_diag_should_log_interval( &last_queue_wait_log, log_interval ))
            input_diag_log_state( "queue-wait", current_thread_id(), wake_mask,
                                  changed_mask, requested_timeout_ms, bits,
                                  next_timer_timeout, 0 );
    }
#endif
    if ((mask & MYOS_QS_TIMER) && next_timer_timeout < timeout)
        timeout = next_timer_timeout;
    if (has_external_handles) return timeout;
    {
        unsigned int in_startup_grace = now - first_queue_wait_tick <
                                        MYOS_DRIVER_STARTUP_POLL_GRACE_MS;
        unsigned int poll_timeout = (mask & MYOS_QS_SMRESULT) ? MYOS_DRIVER_SMRESULT_POLL_TIMEOUT_MS :
                                    in_startup_grace ? MYOS_DRIVER_POLL_TIMEOUT_MS :
                                    MYOS_DRIVER_IDLE_POLL_TIMEOUT_MS;
        if (timeout == MYOS_WAIT_INFINITE || timeout > poll_timeout)
            timeout = poll_timeout;
    }
    return timeout;
}

int myos_win32u_is_current_queue_handle(HANDLE handle)
{
    thread_queue_event_t *queue = get_thread_queue_event( current_thread_id(), 0 );
    return queue && queue->event_handle && queue->event_handle == handle;
}

int myos_win32u_get_cursor_pos_fast( int *x, int *y )
{
    shared_object_t *dobj;

    if (!x || !y || desktop_obj_idx < 0) return 0;
    dobj = get_shared_object( desktop_obj_idx );
    if (!dobj) return 0;

    for (unsigned int guard = 0; guard < 1000; guard++)
    {
        LONG64 seq = dobj->seq;
        int cursor_x;
        int cursor_y;

        if (seq & 1) continue;
        cursor_x = dobj->shm.desktop.cursor.x;
        cursor_y = dobj->shm.desktop.cursor.y;
        if (seq != dobj->seq) continue;
        *x = cursor_x;
        *y = cursor_y;
        return 1;
    }
    return 0;
}

/* the server's answer for one thread */
static void input_part_from_state( input_part_t *p, const wsr_input_state_t *st )
{
    p->active = (user_handle_t)st->active;
    p->focus = (user_handle_t)st->focus;
    p->capture = (user_handle_t)st->capture;
    p->menu_owner = (user_handle_t)st->menu_owner;
    p->move_size = (user_handle_t)st->move_size;
    p->caret = (user_handle_t)st->caret;
    p->caret_rect.left = st->caret_left;
    p->caret_rect.top = st->caret_top;
    p->caret_rect.right = st->caret_right;
    p->caret_rect.bottom = st->caret_bottom;
    p->caret_hide = st->caret_hide;
    p->caret_state = st->caret_state;
}

/* The calling thread's: the server writes it into the object of the thread's message queue, behind Wine's queue_shm_t.  The first time it is told
 * which object that is. */
static int get_own_input( input_part_t *p )
{
    thread_queue_event_t *queue = session_mem ? get_thread_queue_event( 0, 1 ) : NULL;
    uint32_t tid = (uint32_t)current_thread_id();
    wsr_input_state_t st;

    if (queue && ensure_thread_queue_object( queue ))
    {
        const volatile unsigned char *obj = (const volatile unsigned char *)session_mem + shared_object_offset( queue->queue_obj_idx );
        const volatile uint64_t *seq = (const volatile uint64_t *)obj;
        const volatile uint32_t *in = (const volatile uint32_t *)(obj + WSR_THREAD_INPUT_OFFSET);
        union { wsr_thread_input_view_t v; uint32_t w[sizeof(wsr_thread_input_view_t) / 4]; } now;
        int tries, i;

        if (!queue->input_shown) queue->input_shown = win32srv_input_show_in( tid, (uint32_t)queue->queue_obj_idx ) >= 0;
        for (tries = 0; tries < 10000; tries++)
        {
            uint64_t s = *seq;

            if (s & 1u) { if (tries > 200) myos_task_yield(); continue; }       /* it is being written */
            for (i = 0; i < (int)(sizeof(now.w) / 4); i++) now.w[i] = in[i];
            if (*seq != s) continue;
            if (now.v.magic != WSR_THREAD_INPUT_MAGIC + tid) break;
            p->active = now.v.active;
            p->focus = now.v.focus;
            p->capture = now.v.capture;
            p->menu_owner = now.v.menu_owner;
            p->move_size = now.v.move_size;
            p->caret = now.v.caret;
            p->caret_rect.left = now.v.caret_left;
            p->caret_rect.top = now.v.caret_top;
            p->caret_rect.right = now.v.caret_right;
            p->caret_rect.bottom = now.v.caret_bottom;
            p->caret_hide = now.v.caret_hide;
            p->caret_state = now.v.caret_state;
            return 1;
        }
    }
    if (win32srv_input_get_state( 0, &st ) < 0) return 0;
    input_part_from_state( p, &st );
    return 1;
}

/* The session's input object holds what counts for the window in front (laid out like Wine's input_shm_t). */
static int get_input_view( input_view_t *v )
{
    const volatile unsigned char *obj, *in;
    const volatile uint64_t *seqp;
    int tries;

    memset( v, 0, sizeof(*v) );
    v->own.caret_hide = v->front.caret_hide = 1;
    if (!get_own_input( &v->own )) return 0;
    if (!session_mem)
    {
        wsr_input_state_t st;

        if (win32srv_input_get_state( 0, &st ) < 0) return 0;
        v->foreground = v->front.active = v->front.focus = (user_handle_t)st.foreground;
        return 1;
    }
    obj  = (const volatile unsigned char *)session_mem + shared_object_offset( WSR_SESSION_INPUT_OBJ_INDEX );
    seqp = (const volatile uint64_t *)obj;
    in   = obj + 16;
    for (tries = 0; tries < 10000; tries++)
    {
        uint64_t s = *seqp;

        if (s & 1u) { if (tries > 200) myos_task_yield(); continue; }           /* it is being written */
        v->foreground       = *(const volatile uint32_t *)(in + 0);
        v->front.active     = *(const volatile uint32_t *)(in + 4);
        v->front.focus      = *(const volatile uint32_t *)(in + 8);
        v->front.capture    = *(const volatile uint32_t *)(in + 12);
        v->front.menu_owner = *(const volatile uint32_t *)(in + 16);
        v->front.move_size  = *(const volatile uint32_t *)(in + 20);
        v->front.caret      = *(const volatile uint32_t *)(in + 24);
        v->front.caret_rect.left   = *(const volatile int32_t *)(in + 28);
        v->front.caret_rect.top    = *(const volatile int32_t *)(in + 32);
        v->front.caret_rect.right  = *(const volatile int32_t *)(in + 36);
        v->front.caret_rect.bottom = *(const volatile int32_t *)(in + 40);
        if (*seqp == s) break;
    }
    return 1;
}

/* The state that counts for what the mouse and the keyboard bring to this program: the front one when that is a window of it, else the thread's own.
 * Input a program makes up (SendInput) goes to the one in front, whoever that is. */
static const input_part_t *input_that_counts( const input_view_t *v, int made_up )
{
    return v->foreground && (made_up || window_belongs_to_current_process( v->foreground )) ? &v->front : &v->own;
}

/* The window that holds the mouse, for a message about a window of this program (0 = none).  A button is for the program under the pointer also while a
 * menu of another one is open: the window manager tells that one of the press, and its menu closes. */
static user_handle_t input_capture( const input_view_t *v, unsigned int msg, int made_up )
{
    if (v->front.capture && (made_up || msg == WM_MOUSEMOVE || window_belongs_to_current_process( v->front.capture ))) return v->front.capture;
    return v->own.capture;
}

/* tell the server; *previous = what was (and the answer about another foreground window) */
static unsigned int set_input_state( uint32_t mask, const wsr_input_state_t *state, wsr_input_state_t *previous )
{
    uint32_t status = STATUS_SUCCESS;

    if (win32srv_input_set_state( mask, state, previous, &status ) < 0) return STATUS_NOT_IMPLEMENTED;
    return status;
}

static void publish_input_desktop( void )
{
    wsr_input_state_t state = {0}, previous;

    state.input_desktop = (uint32_t)input_desktop;
    set_input_state( WSR_INPUT_DESKTOP, &state, &previous );
}

static int commit_last_input_time( unsigned int time )
{
    wsr_input_state_t state, previous;

    memset( &state, 0, sizeof(state) );
    state.last_input_time = time ? time : NtGetTickCount();
    if (set_input_state( WSR_INPUT_LAST_TIME, &state, &previous )) return 0;
    last_user_input_time = state.last_input_time;
    return 1;
}

/* Wine keeps the *thread input* key state frozen ("locked") while key or
 * mouse-button hardware messages are queued and applies each message to it
 * only when that message is dequeued (release_hardware_message).  Without
 * this, a quickly typed Shift+8 sees Shift already released by the time the
 * '8' key-down is translated, because the shared input state had been
 * advanced to the end of the burst at enqueue time.  The counter mirrors
 * queue->keystate_lock / lock_input_keystate in server/queue.c. */
static int input_keystate_pending = 0;

static int queue_needs_input_keystate_lock( void )
{
    return input_keystate_pending > 0;
}

static int hw_msg_locks_keystate( unsigned int msg )
{
    switch (msg)
    {
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        return 1;
    default:
        return 0;
    }
}

static void sync_desktop_key_state( void )
{
    if (desktop_obj_idx >= 0)
    {
        shared_object_t *dobj = get_shared_object( desktop_obj_idx );
        if (dobj)
        {
            shared_obj_begin_write( dobj );
            memcpy( (void *)dobj->shm.desktop.keystate, desktop_key_state, 256 );
            dobj->shm.desktop.keystate_serial = key_state_serial;
            shared_obj_end_write( dobj );
        }
    }
}

static data_size_t trim_wchar_name_len( const void *src, data_size_t size )
{
    const WCHAR *name = src;

    if (!name) return 0;
    while (size >= sizeof(WCHAR) && name[size / sizeof(WCHAR) - 1] == 0)
        size -= sizeof(WCHAR);
    return size;
}

static int fixed_name_matches( const WCHAR *name, data_size_t name_len,
                               const void *candidate, data_size_t candidate_len )
{
    name_len = trim_wchar_name_len( name, name_len );
    candidate_len = trim_wchar_name_len( candidate, candidate_len );
    if (name_len != candidate_len) return 0;
    if (!name_len) return 1;
    return !_wcsnicmp( name, candidate, name_len / sizeof(WCHAR) );
}

static int ensure_server_user_objects_initialized(void)
{
    static const WCHAR default_winstation[] = {'W','i','n','S','t','a','0',0};
    static const WCHAR default_desktop[] = {'D','e','f','a','u','l','t',0};
    wsr_winobj_info_t winobj;
    uint32_t status = WSR_STATUS_FAILED;

    if (user_objects_server_backed &&
        process_winstation && process_desktop &&
        input_desktop && thread_desktop)
        return 1;

    if (win32srv_winstation_open( default_winstation,
                                  sizeof(default_winstation), 0,
                                  &winobj, &status ) < 0)
        return 0;
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        if (win32srv_winstation_create( default_winstation,
                                        sizeof(default_winstation),
                                        0, 0, &winobj, &status ) < 0)
            return 0;
    }
    if (status != STATUS_SUCCESS || !winobj.handle)
        return 0;
    process_winstation = (obj_handle_t)winobj.handle;

    status = WSR_STATUS_FAILED;
    if (win32srv_desktop_open( (uint32_t)process_winstation,
                               default_desktop, sizeof(default_desktop), 0, 0,
                               &winobj, &status ) < 0)
        return 0;
    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
    {
        if (win32srv_desktop_create( (uint32_t)process_winstation,
                                     default_desktop, sizeof(default_desktop),
                                     0, 0, &winobj, &status ) < 0)
            return 0;
    }
    if (status != STATUS_SUCCESS || !winobj.handle)
        return 0;

    process_desktop = (obj_handle_t)winobj.handle;
    input_desktop = (obj_handle_t)winobj.handle;
    thread_desktop = (obj_handle_t)winobj.handle;
    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION, 0,
                                     (uint32_t)process_winstation,
                                     &winobj, &status ) < 0 ||
        status != WSR_STATUS_SUCCESS)
        return 0;
    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_PROCESS_DESKTOP, 0,
                                     (uint32_t)process_desktop,
                                     &winobj, &status ) < 0 ||
        status != WSR_STATUS_SUCCESS)
        return 0;
    /* The input desktop: a process in a job with JOB_OBJECT_UILIMIT_DESKTOP may not switch
     * desktops, and the server refuses this request.  That must not fail the whole setup - the
     * input desktop simply stays what it is.  It did: every USER call of such a process started
     * the setup again, two new handles each time, until the server had no number left (Adobe
     * Reader's sandboxed process: no desktop, a 0 x 0 screen). */
    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_INPUT_DESKTOP, 0,
                                     (uint32_t)input_desktop,
                                     &winobj, &status ) < 0 ||
        (status != WSR_STATUS_SUCCESS && status != STATUS_ACCESS_DENIED))
        return 0;
    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_THREAD_DESKTOP,
                                     (uint32_t)current_thread_id(),
                                     (uint32_t)thread_desktop,
                                     &winobj, &status ) < 0 ||
        status != WSR_STATUS_SUCCESS)
        return 0;
    user_objects_server_backed = 1;
    publish_input_desktop();
    return 1;
}

static int ensure_user_objects_initialized(void)
{
    if (ensure_server_user_objects_initialized())
        return 1;

    return 0;
}

static void record_cursor_history( int x, int y, unsigned int time, lparam_t info )
{
    wsr_cursor_info_t server_cursor;
    uint32_t status;

    if (win32srv_cursor_record( x, y, time, (uint64_t)info,
                                &server_cursor, &status ) == 0 &&
        status == STATUS_SUCCESS)
        return;

    DbgPrint("[SHIM] cursor_history server-unavailable x=%d y=%d\n", x, y);
}

static void cache_last_input_time( unsigned int time )
{
    last_user_input_time = time ? time : NtGetTickCount();
}

static void shim_wstr_snippet( char *out, size_t out_size, const WCHAR *str, data_size_t size )
{
    size_t i, chars;

    if (!out_size) return;
    out[0] = 0;
    if (!str || !size) return;

    chars = size / sizeof(WCHAR);
    for (i = 0; i + 1 < out_size && i < chars && i < 120 && str[i]; i++)
    {
        WCHAR ch = str[i];
        if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        out[i] = (ch >= 0x20 && ch <= 0x7e) ? (char)ch : '?';
    }
    out[i] = 0;
}

static void fill_server_window_info( wsr_window_info_t *info, const window_data_t *wnd )
{
    memset( info, 0, sizeof(*info) );
    if (!wnd) return;
    info->window = wnd->handle;
    info->style = wnd->style;
    info->ex_style = wnd->ex_style;
    info->id = wnd->id;
    info->is_unicode = wnd->is_unicode;
    info->class_atom = wnd->atom;
    info->instance = (uint64_t)wnd->instance;
    info->userdata = (uint64_t)wnd->userdata;
    info->last_active = wnd->last_active ? wnd->last_active : wnd->handle;
}

/* what a window knows about the server's side of it: srv_known ("What the server knows", below) */
#define SRV_PLACE      1u       /* srv_rects, as of srv_place_news */
#define SRV_PAINT      2u       /* srv_paint, srv_paint_flags, srv_tid, as of srv_paint_news */
#define SRV_STYLE      4u       /* srv_style, srv_ex_style */
#define SRV_PARENT     8u       /* srv_parent, srv_tid */
#define SRV_NO_REGION 16u       /* it never got a shape of its own (SetWindowRgn) */

static void apply_server_window_info( window_data_t *wnd,
                                      const wsr_window_info_t *info )
{
    if (!wnd || !info || !info->present) return;
    /* What the server answers is what it has: handle_set_window_pos sends the style only when it is another one.  (Until 2026-12-25 what was said on
     * this way was forgotten there: a window hidden while its parents were, and shown by SetWindowPos afterwards, stayed hidden for the server - the
     * headings of lists in Delphi programs.  build/apptest/apps/lvheader.c) */
    wnd->style = wnd->srv_style = info->style;
    wnd->ex_style = wnd->srv_ex_style = info->ex_style;
    wnd->srv_known |= SRV_STYLE;
    wnd->id = info->id;
    wnd->is_unicode = info->is_unicode;
    if (info->class_atom) wnd->atom = (atom_t)info->class_atom;
    wnd->instance = (mod_handle_t)info->instance;
    wnd->userdata = (client_ptr_t)info->userdata;
    wnd->last_active = (user_handle_t)info->last_active;
}

static void refresh_server_window_info_cache( window_data_t *wnd )
{
    wsr_window_info_t info;
    uint32_t status;

    if (!wnd || !wnd->handle) return;
    if (win32srv_window_info_get( wnd->handle, &info, &status ) == 0 &&
        status == STATUS_SUCCESS)
        apply_server_window_info( wnd, &info );
}

#define MYOS_GWLP_FNID_INTERNAL (-1000)
#define MYOS_GWLP_CONTEXT_HELP (-1100)
#define MYOS_GWLP_PIXEL_FORMAT (-1101)
#define MYOS_GWLP_DISPLAY_AFFINITY (-1102)
#define MYOS_GWLP_ICON_BIG (-1103)
#define MYOS_GWLP_ICON_SMALL (-1104)
#define MYOS_GWLP_ICON_SMALL2 (-1105)
#define MYOS_GWLP_SYS_MENU (-1106)
#define MYOS_GWLP_LAST_ACTIVE (-1107)

static uint32_t window_info_mask_from_offset( int offset )
{
    switch (offset)
    {
    case GWL_STYLE: return WSR_WINDOW_INFO_STYLE;
    case GWL_EXSTYLE: return WSR_WINDOW_INFO_EX_STYLE;
    case GWLP_ID: return WSR_WINDOW_INFO_ID;
    case GWLP_HINSTANCE: return WSR_WINDOW_INFO_INSTANCE;
    case GWLP_USERDATA: return WSR_WINDOW_INFO_USERDATA;
    case MYOS_GWLP_CONTEXT_HELP: return WSR_WINDOW_INFO_HELP_CONTEXT;
    case MYOS_GWLP_PIXEL_FORMAT: return WSR_WINDOW_INFO_PIXEL_FORMAT;
    case MYOS_GWLP_DISPLAY_AFFINITY: return WSR_WINDOW_INFO_DISPLAY_AFFINITY;
    case MYOS_GWLP_ICON_BIG: return WSR_WINDOW_INFO_ICON_BIG;
    case MYOS_GWLP_ICON_SMALL: return WSR_WINDOW_INFO_ICON_SMALL;
    case MYOS_GWLP_ICON_SMALL2: return WSR_WINDOW_INFO_ICON_SMALL2;
    case MYOS_GWLP_SYS_MENU: return WSR_WINDOW_INFO_SYS_MENU;
    case MYOS_GWLP_LAST_ACTIVE: return WSR_WINDOW_INFO_LAST_ACTIVE;
    default: return 0;
    }
}

static lparam_t window_info_value_for_offset( const wsr_window_info_t *info,
                                              int offset )
{
    if (!info || !info->present) return 0;
    switch (offset)
    {
    case GWL_STYLE: return (lparam_t)info->style;
    case GWL_EXSTYLE: return (lparam_t)info->ex_style;
    case GWLP_ID: return (lparam_t)info->id;
    case GWLP_HINSTANCE: return (lparam_t)info->instance;
    case GWLP_USERDATA: return (lparam_t)info->userdata;
    case MYOS_GWLP_CONTEXT_HELP: return (lparam_t)info->help_context;
    case MYOS_GWLP_PIXEL_FORMAT: return (lparam_t)info->pixel_format;
    case MYOS_GWLP_DISPLAY_AFFINITY: return (lparam_t)info->display_affinity;
    case MYOS_GWLP_ICON_BIG: return (lparam_t)info->icon_big;
    case MYOS_GWLP_ICON_SMALL: return (lparam_t)info->icon_small;
    case MYOS_GWLP_ICON_SMALL2:
        return (lparam_t)(info->icon_small ? info->icon_small :
                          info->icon_small2);
    case MYOS_GWLP_SYS_MENU: return (lparam_t)info->sys_menu;
    case MYOS_GWLP_LAST_ACTIVE: return (lparam_t)info->last_active;
    default: return 0;
    }
}

static int window_info_offset_is_direct_setwindowlong( int offset )
{
    switch (offset)
    {
    case GWL_STYLE:
    case GWL_EXSTYLE:
    case GWLP_ID:
    case GWLP_HINSTANCE:
    case GWLP_USERDATA:
        return 1;
    default:
        return 0;
    }
}

static void rect_to_server( wsr_rect_t *dst, const struct rectangle *src )
{
    dst->left = src->left;
    dst->top = src->top;
    dst->right = src->right;
    dst->bottom = src->bottom;
}

static void rect_from_server( struct rectangle *dst, const wsr_rect_t *src )
{
    dst->left = src->left;
    dst->top = src->top;
    dst->right = src->right;
    dst->bottom = src->bottom;
}

static void fill_server_window_rects( wsr_window_rects_info_t *info,
                                      const window_data_t *wnd )
{
    memset( info, 0, sizeof(*info) );
    if (!wnd) return;
    info->window = wnd->handle;
    rect_to_server( &info->window_rect, &wnd->window_rect );
    rect_to_server( &info->client_rect, &wnd->client_rect );
    rect_to_server( &info->visible_rect, &wnd->visible_rect );
    rect_to_server( &info->surface_rect, &wnd->surface_rect );
}

static void apply_server_window_rects( window_data_t *wnd,
                                       const wsr_window_rects_info_t *info )
{
    if (!wnd || !info || !info->present) return;
    rect_from_server( &wnd->window_rect, &info->window_rect );
    rect_from_server( &wnd->client_rect, &info->client_rect );
    rect_from_server( &wnd->visible_rect, &info->visible_rect );
    rect_from_server( &wnd->surface_rect, &info->surface_rect );
    wnd->srv_known &= ~SRV_PLACE;      /* who knows the count from before the question notes it (window_place_note) */
}

static void window_set_parent( window_data_t *wnd, user_handle_t parent )
{
    window_data_t *above = parent ? find_window( parent ) : NULL;

    wnd->parent = parent;
    if (above) above->has_children = 1;
}

/* ------------------------------------------------------------------------
 * What the server knows (2026-12-25)
 *
 * This process and WIN32SRV both keep the place, the style, the parent and the parts to paint of its windows.  Every change used to be told in full and
 * asked back, also when nothing had changed: a program with 900 controls sent 160000 requests while it started.  Now a window notes what the
 * server was told or said last (srv_*).  It is told only what is different, and asked only when its own count of what others changed (window_news)
 * has moved since.
 * ------------------------------------------------------------------------ */

#define PAINT_ALL      1u       /* the whole window */
#define PAINT_PART     2u       /* parts of it */
#define PAINT_ERASE    4u
#define PAINT_FRAME    8u

static void window_place_note( window_data_t *wnd, unsigned int news )
{
    wnd->srv_rects[0] = wnd->window_rect;
    wnd->srv_rects[1] = wnd->client_rect;
    wnd->srv_rects[2] = wnd->visible_rect;
    wnd->srv_rects[3] = wnd->surface_rect;
    wnd->srv_place_news = news;
    wnd->srv_known |= SRV_PLACE;
}

/* Is what we have about its place what the server has? */
static int window_place_known( const window_data_t *wnd )
{
    unsigned int news;

    return (wnd->srv_known & SRV_PLACE) && window_news( wnd->handle, WSR_WINDOW_NEWS_PLACE, &news ) && news == wnd->srv_place_news &&
           !memcmp( &wnd->srv_rects[0], &wnd->window_rect, sizeof(wnd->window_rect) ) &&
           !memcmp( &wnd->srv_rects[1], &wnd->client_rect, sizeof(wnd->client_rect) ) &&
           !memcmp( &wnd->srv_rects[2], &wnd->visible_rect, sizeof(wnd->visible_rect) ) &&
           !memcmp( &wnd->srv_rects[3], &wnd->surface_rect, sizeof(wnd->surface_rect) );
}

static unsigned int sync_server_window_rects( const char *tag, window_data_t *wnd )
{
    wsr_window_rects_info_t rects;
    unsigned int news;
    int counted;

    if (!wnd || !wnd->handle || window_place_known( wnd )) return STATUS_SUCCESS;
    counted = window_news( wnd->handle, WSR_WINDOW_NEWS_PLACE, &news );
    fill_server_window_rects( &rects, wnd );
    if (win32srv_window_rects_set_noreply( &rects ) < 0)
    {
        DbgPrint("[SHIM] %s rects server-unavailable hwnd=%x\n",
                 tag ? tag : "window", (unsigned)rects.window);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (counted) window_place_note( wnd, news );
    return STATUS_SUCCESS;
}

static unsigned int window_paint_bits( const window_data_t *wnd )
{
    return (wnd->needs_update ? (wnd->update_count ? PAINT_PART : PAINT_ALL) : 0) |
           (wnd->needs_erase ? PAINT_ERASE : 0) | (wnd->needs_ncpaint ? PAINT_FRAME : 0);
}

static void window_paint_note( window_data_t *wnd, unsigned int news )
{
    wnd->srv_paint = window_paint_bits( wnd );
    wnd->srv_paint_flags = wnd->paint_flags;
    wnd->srv_tid = wnd->owner_tid;
    wnd->srv_paint_news = news;
    wnd->srv_known |= SRV_PAINT;
}

/* Nobody else has changed what there is to paint in it since it was told or asked. */
static int window_paint_known( const window_data_t *wnd )
{
    unsigned int news;

    return (wnd->srv_known & SRV_PAINT) && window_news( wnd->handle, WSR_WINDOW_NEWS_PAINT, &news ) && news == wnd->srv_paint_news;
}

/* 1: the window cannot be on the screen because it or one of the windows around it is hidden.  0: it may be, also when one of them belongs to another
 * program (the server knows). */
static int window_hidden( user_handle_t window )
{
    for (int depth = 0; window && window != desktop_window && depth < 256; depth++)
    {
        const window_data_t *wnd = find_window( window );

        if (!wnd) return 0;
        if (!(wnd->style & WS_VISIBLE)) return 1;
        window = wnd->parent;
    }
    return 0;
}

static unsigned int sync_server_window_zorder( window_data_t *wnd,
                                               user_handle_t previous )
{
    wsr_window_zorder_info_t place;
    uint32_t status;
    int rc;

    if (!wnd) return STATUS_INVALID_HANDLE;
    memset( &place, 0, sizeof(place) );
    rc = win32srv_window_zorder_set( wnd->handle, wnd->parent, previous,
                                     &place, NULL, 0, &status );
    if (rc == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        if (place.topmost & WSR_ZORDER_TOPMOST) wnd->ex_style |= WS_EX_TOPMOST;     /* the server knows: it depends on owners and neighbours */
        else wnd->ex_style &= ~WS_EX_TOPMOST;
        wnd->others_topmost = (place.topmost & WSR_ZORDER_OTHERS_TOO) != 0;
        return STATUS_SUCCESS;
    }

    DbgPrint("[SHIM] zorder server-unavailable hwnd=%x parent=%x previous=%x\n",
             (unsigned)wnd->handle, (unsigned)wnd->parent, (unsigned)previous);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int sync_server_window_parent_zorder( user_handle_t handle,
                                                      user_handle_t parent )
{
    window_data_t *wnd = find_window( handle );
    uint32_t status;

    if (wnd)
    {
        unsigned int status;

        window_set_parent( wnd, parent );
        status = sync_server_window_zorder( wnd, 0 );
        if (status == STATUS_SUCCESS)
            refresh_server_window_info_cache( wnd );
        return status;
    }

    if (win32srv_window_zorder_set( (uint32_t)handle, (uint32_t)parent, 0,
                                    NULL, NULL, 0, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    return status;
}

static void fill_server_window_paint( wsr_window_paint_info_t *info,
                                      const window_data_t *wnd )
{
    memset( info, 0, sizeof(*info) );
    if (!wnd) return;
    info->window = wnd->handle;
    info->owner_tid = (uint32_t)wnd->owner_tid;
    info->needs_update = wnd->needs_update ? 1u : 0u;
    info->needs_erase = wnd->needs_erase ? 1u : 0u;
    info->needs_ncpaint = wnd->needs_ncpaint ? 1u : 0u;
    info->paint_flags = wnd->paint_flags;
}

static void apply_server_window_paint( window_data_t *wnd,
                                       const wsr_window_paint_info_t *info )
{
    if (!wnd || !info || !info->present) return;
    if (info->owner_tid) wnd->owner_tid = (thread_id_t)info->owner_tid;
    wnd->needs_update = info->needs_update ? 1 : 0;
    wnd->needs_erase = info->needs_erase ? 1 : 0;
    wnd->needs_ncpaint = info->needs_ncpaint ? 1 : 0;
    wnd->paint_flags = info->paint_flags;
    wnd->srv_known &= ~SRV_PAINT;       /* (see apply_server_window_rects) */
    if (!wnd->needs_update) clear_window_update_rects( wnd );
}

/* Tells the server what there is to paint in the window - when it does not know, and without waiting for its answer. */
static unsigned int sync_server_window_paint( const char *tag, window_data_t *wnd )
{
    wsr_window_paint_info_t paint;
    struct rectangle *rects = NULL;
    unsigned int count = 0, bits, news;
    int rc, counted;

    if (!wnd || !wnd->handle) return STATUS_SUCCESS;
    bits = window_paint_bits( wnd );
    if (!(bits & PAINT_PART) && window_paint_known( wnd ) && bits == wnd->srv_paint && wnd->paint_flags == wnd->srv_paint_flags &&
        wnd->owner_tid == wnd->srv_tid) return STATUS_SUCCESS;
    counted = window_news( wnd->handle, WSR_WINDOW_NEWS_PAINT, &news );
    fill_server_window_paint( &paint, wnd );
    {
        TABLE_GUARD();
        if (wnd->update_count && wnd->update_count <= WSR_WINDOW_PAINT_MAX_RECTS &&
            (rects = malloc( (size_t)wnd->update_count * sizeof(*rects) )))
        {
            count = wnd->update_count;
            memcpy( rects, wnd->update_rects, (size_t)count * sizeof(*rects) );
        }
    }
    if (server_counts()) rc = win32srv_window_paint_tell( WSR_OP_WINDOW_PAINT_SET, &paint, (const wsr_rect_t *)rects, count );
    else        /* a server from before an update answers all the same */
    {
        uint32_t status = STATUS_SUCCESS;
        rc = win32srv_window_paint_set_rects( &paint, (const wsr_rect_t *)rects, count, NULL, &status );
    }
    free( rects );
    if (counted && rc >= 0) window_paint_note( wnd, news );
#if MYOS_WINE_HOTPATH_DEBUG
    {
        static int paint_sync_log;
        if (paint_sync_log++ < 40)
        {
            char line[224];
            snprintf(line, sizeof(line),
                     "[SHIM-PAINT] sync tag=%s hwnd=%x tid=%u upd=%u erase=%u nc=%u rects=%u rc=%d\n",
                     tag ? tag : "?", (unsigned)paint.window,
                     (unsigned)paint.owner_tid, paint.needs_update,
                     paint.needs_erase, paint.needs_ncpaint,
                     wnd->update_count, rc);
            myos_print(line);
        }
    }
#endif
    if (rc < 0)
    {
        DbgPrint("[SHIM] %s paint server-unavailable hwnd=%x\n",
                 tag ? tag : "window", (unsigned)paint.window);
        return STATUS_NOT_IMPLEMENTED;
    }
    return STATUS_SUCCESS;
}

static unsigned int session_index_from_user_handle_value( user_handle_t handle )
{
    unsigned int low = (unsigned int)handle & 0xffffu;

    if (low < WSR_SESSION_FIRST_USER_HANDLE) return ~0u;
    low -= WSR_SESSION_FIRST_USER_HANDLE;
    if (low & 1u) return ~0u;
    return low >> 1;
}

static int user_handle_seen_test_and_set( unsigned char *seen,
                                          user_handle_t handle )
{
    unsigned int idx = session_index_from_user_handle_value( handle );
    unsigned char mask;

    if (idx >= MAX_USER_HANDLES) return 0;
    mask = (unsigned char)(1u << (idx & 7u));
    if (seen[idx >> 3] & mask) return 1;
    seen[idx >> 3] |= mask;
    return 0;
}

static int user_handle_seen_is_set( const unsigned char *seen,
                                    user_handle_t handle )
{
    unsigned int idx = session_index_from_user_handle_value( handle );
    unsigned char mask;

    if (idx >= MAX_USER_HANDLES) return 0;
    mask = (unsigned char)(1u << (idx & 7u));
    return !!(seen[idx >> 3] & mask);
}

static __attribute__((noinline)) class_data_t *find_class_by_atom( atom_t atom );

static unsigned int sync_server_window_create( const char *tag, window_data_t *wnd,
                                               user_handle_t previous,
                                               unsigned int session_pid,
                                               int server_alloc,
                                               int *entry_published )
{
    wsr_window_meta_info_t meta, made;
    wsr_window_info_t info;
    wsr_window_rects_info_t rects;
    wsr_window_paint_info_t paint;
    wsr_session_info_t session_entry;
    wsr_session_info_t server_session;
    wsr_session_info_t *session_ptr = NULL;
    uint32_t create_flags = 0;
    uint32_t dpi_context = 0;
    uint32_t session_type = 0;
    uint64_t class_offset = 0;
    uint64_t class_id = 0;
    uint32_t status;

    if (!wnd || (!server_alloc && !wnd->handle)) return STATUS_INVALID_HANDLE;
    if (entry_published) *entry_published = 0;
    memset( &meta, 0, sizeof(meta) );
    memset( &session_entry, 0, sizeof(session_entry) );
    memset( &server_session, 0, sizeof(server_session) );
    meta.window = server_alloc ? 0 : wnd->handle;
    meta.parent = wnd->parent;
    meta.owner = wnd->owner;
    meta.owner_tid = (uint32_t)wnd->owner_tid;
    fill_server_window_info( &info, wnd );
    fill_server_window_rects( &rects, wnd );
    fill_server_window_paint( &paint, wnd );

    if (server_alloc)
    {
        create_flags = WSR_WINDOW_CREATE_SHARED_OBJECT |
                       WSR_WINDOW_CREATE_ALLOC_SESSION_OBJECT;
        if (!session_pid)
            create_flags |= WSR_WINDOW_CREATE_EXPLICIT_SESSION_PID;
        session_type = USER_HANDLE_WINDOW;
        dpi_context = wnd->dpi_context;
    }
    else if (wnd->shared_obj_idx >= 0)
    {
        shared_object_t *sobj = get_shared_object( wnd->shared_obj_idx );
        unsigned int hidx = session_index_from_user_handle_value( wnd->handle );

        if (sobj && hidx < user_handles_capacity &&
            user_handles[hidx].type == USER_HANDLE_WINDOW &&
            user_handles[hidx].generation)
        {
            session_entry.index = hidx;
            session_entry.handle = wnd->handle;
            session_entry.generation = user_handles[hidx].generation;
            session_entry.offset = shared_object_offset( wnd->shared_obj_idx );
            session_entry.id = sobj->id;
            session_ptr = &session_entry;
            create_flags = WSR_WINDOW_CREATE_SHARED_OBJECT;
            session_type = USER_HANDLE_WINDOW;
            dpi_context = wnd->dpi_context;
        }
    }
    {
        class_data_t *cls = find_class_by_atom( wnd->atom );
        if (cls && cls->shared_obj_idx >= 0)
        {
            shared_object_t *cobj = get_shared_object( cls->shared_obj_idx );
            if (cobj)
            {
                class_offset = shared_object_offset( cls->shared_obj_idx );
                class_id = cobj->id;
            }
        }
    }
    if (!server_alloc && wnd->shared_obj_idx < 0)
        return STATUS_NO_MEMORY;
    if (!server_alloc && !session_ptr)
        return STATUS_INVALID_HANDLE;

    if (win32srv_window_create( &meta, &info, WSR_WINDOW_INFO_ALL,
                                &rects, &paint, previous,
                                session_ptr, session_type,
                                (uint32_t)wnd->owner_tid, session_pid,
                                create_flags, dpi_context,
                                 class_offset, class_id,
                                 &made, NULL, NULL, NULL, NULL, 0, NULL,
                                 &server_session,
                                 &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        wnd->owner = made.owner;        /* not always the one that was asked for: a control's window, nobody instead of the desktop */
        if (server_alloc)
        {
            unsigned int attach_status =
                attach_server_window_session( wnd, &server_session );
            if (attach_status != STATUS_SUCCESS)
            {
                uint32_t destroy_status;
                if (server_session.handle)
                    (void)win32srv_window_destroy( (user_handle_t)server_session.handle,
                                                   WSR_WINDOW_DESTROY_SESSION_ENTRY,
                                                   NULL, &destroy_status );
                clear_user_handle_slot( (user_handle_t)server_session.handle );
                return attach_status;
            }
        }
        if (entry_published && (session_ptr || server_alloc)) *entry_published = 1;
        if (wnd->handle)
        {
            unsigned int news;

            wnd->srv_parent = wnd->parent;
            wnd->srv_tid = wnd->owner_tid;
            wnd->srv_style = wnd->style;
            wnd->srv_ex_style = wnd->ex_style;
            wnd->srv_known = SRV_PARENT | SRV_STYLE | SRV_NO_REGION;
            window_news( wnd->handle, WSR_WINDOW_NEWS_SHAPE, &wnd->srv_shape_news );
            if (window_news( wnd->handle, WSR_WINDOW_NEWS_PLACE, &news )) window_place_note( wnd, news );
            if (window_news( wnd->handle, WSR_WINDOW_NEWS_PAINT, &news )) window_paint_note( wnd, news );
        }
        return STATUS_SUCCESS;
    }

    DbgPrint("[SHIM] %s create server-unavailable hwnd=%x\n",
             tag ? tag : "window", (unsigned)wnd->handle);
    return STATUS_NOT_IMPLEMENTED;
}

static int refresh_server_window_paint( window_data_t *wnd )
{
    wsr_window_paint_info_t paint;
    uint32_t status;
    enum { max_server_update_rects = WSR_REPLY_DATA_SIZE / sizeof(wsr_rect_t) };
    wsr_rect_t update_rects[max_server_update_rects];
    unsigned int news;
    int counted;

    if (!wnd || !wnd->handle) return 0;
    counted = window_news( wnd->handle, WSR_WINDOW_NEWS_PAINT, &news );
    if (win32srv_window_paint_get_rects( wnd->handle, update_rects,
                                         max_server_update_rects,
                                         &paint, &status ) == 0 &&
        status == STATUS_SUCCESS && paint.present)
    {
        apply_server_window_paint( wnd, &paint );
        if (paint.needs_update && paint.update_rect_total)
        {
            if (paint.update_rect_copied == paint.update_rect_total)
            {
                if (!set_window_update_rects_copy( wnd,
                                                   (const struct rectangle *)update_rects,
                                                   paint.update_rect_copied ))
                    clear_window_update_rects( wnd );
            }
            else
            {
                /* Incomplete rect replies must not under-invalidate. Falling
                 * back to whole-window update is conservative and matches the
                 * empty local update-rect representation. */
                clear_window_update_rects( wnd );
            }
        }
        else
        {
            clear_window_update_rects( wnd );
        }
        if (counted) window_paint_note( wnd, news );
        return 1;
    }
    return 0;
}


/* How many hooks of a kind a thread has to ask for stands in the message queue of the thread they are FOR, whoever sets them
 * (wineserver's add_queue_hook_count).  It was counted for the thread that sets them: Intel's OpenGL driver sets its hooks for
 * the program's window thread from a thread of its own, none was ever called, and a window that had grown was drawn at its
 * first size ("Pick the Corn", 2026-12-24; build/apptest/apps/hookthr.c). */
typedef struct { unsigned int pid, owner_pid, parent_pid, flags; } shim_task_identity_t;   /* myos_task_identity_t; flags 1 = a thread */
extern int myos_task_query_identity( unsigned int pid, shim_task_identity_t *id );
static int thread_is_ours( thread_id_t tid )
{
    shim_task_identity_t id;

    if (tid == current_thread_id()) return 1;
    memset( &id, 0, sizeof(id) );
    if (myos_task_query_identity( (unsigned int)tid, &id ) < 0) return 0;
    return ((id.flags & 1) && id.owner_pid ? id.owner_pid : (unsigned int)tid) == current_process_id();
}

static void update_hook_count( thread_id_t tid, int id, int delta )
{
    thread_queue_event_t *queue;
    shared_object_t *qobj;

    if (id < WH_MINHOOK || id > WH_WINEVENT) return;
    if (!tid) tid = current_thread_id();            /* a hook for all threads: called in the one that has set it only */
    if (!thread_is_ours( tid )) return;
    queue = get_thread_queue_event( tid, delta > 0 );
    if (!queue || !ensure_thread_queue_object( queue )) return;
    qobj = get_shared_object( queue->queue_obj_idx );
    if (!qobj) return;

    shared_obj_begin_write( qobj );
    if (delta > 0) qobj->shm.queue.hooks_count[id - WH_MINHOOK] += delta;
    else if (qobj->shm.queue.hooks_count[id - WH_MINHOOK] >= (unsigned)-delta)
        qobj->shm.queue.hooks_count[id - WH_MINHOOK] += delta;
    else qobj->shm.queue.hooks_count[id - WH_MINHOOK] = 0;
    shared_obj_end_write( qobj );
}

/* ---- the clipboard (userland/win32srv_clipboard.h has the rules) ---- */

#define CLIP_NO_SERVER STATUS_NOT_IMPLEMENTED

static unsigned int handle_open_clipboard( struct __server_request_info *info )
{
    const user_handle_t window = info->u.req.open_clipboard_request.window;
    struct open_clipboard_reply *reply = &info->u.reply.open_clipboard_reply;
    wsr_clipboard_info_t clip;
    uint32_t status;
    LCID lcid = 0;

    NtQueryDefaultLocale( TRUE, &lcid );
    if (win32srv_clipboard_open( window, lcid, &clip, &status )) return CLIP_NO_SERVER;
    reply->owner = clip.owner;
    return status;
}

/* The listeners have their messages from the server; the first viewer is told by the caller. */
static unsigned int handle_close_clipboard( struct __server_request_info *info )
{
    struct close_clipboard_reply *reply = &info->u.reply.close_clipboard_reply;
    wsr_clipboard_info_t clip;
    uint32_t status;

    if (win32srv_clipboard_close( &clip, &status )) return CLIP_NO_SERVER;
    reply->viewer = clip.viewer;
    reply->owner = clip.owner;
    return status;
}

static unsigned int handle_empty_clipboard( struct __server_request_info *info )
{
    wsr_clipboard_info_t clip;
    uint32_t status;

    (void)info;
    return win32srv_clipboard_empty( 0, &clip, &status ) ? CLIP_NO_SERVER : status;
}

/* May the calling thread empty it, and who has to be told before that? */
unsigned int myos_win32u_may_empty_clipboard( user_handle_t *owner )
{
    wsr_clipboard_info_t clip;
    uint32_t status;

    *owner = 0;
    if (!shim_initialized) myos_server_shim_init();
    if (win32srv_clipboard_empty( 1, &clip, &status )) return CLIP_NO_SERVER;
    *owner = clip.owner;
    return status;
}

static unsigned int handle_set_clipboard_data( struct __server_request_info *info )
{
    struct set_clipboard_data_request *req = &info->u.req.set_clipboard_data_request;
    struct set_clipboard_data_reply *reply = &info->u.reply.set_clipboard_data_reply;
    const unsigned int format = req->format, lcid = req->lcid;
    wsr_clipboard_info_t clip;
    uint32_t status;

    if (win32srv_clipboard_set_data( format, lcid, info->data_count ? info->data[0].ptr : NULL, info->data_count ? info->data[0].size : 0, &clip, &status ))
        return CLIP_NO_SERVER;
    reply->seqno = clip.seqno;
    return status;
}

static unsigned int handle_get_clipboard_data( struct __server_request_info *info )
{
    struct get_clipboard_data_request *req = &info->u.req.get_clipboard_data_request;
    struct get_clipboard_data_reply *reply = &info->u.reply.get_clipboard_data_reply;
    const unsigned int format = req->format, known = req->seqno, flags = (req->render ? WSR_CLIPBOARD_GET_RENDER : 0) | (req->cached ? WSR_CLIPBOARD_GET_KNOWN : 0);
    const data_size_t room = info->u.req.request_header.reply_size;
    wsr_clipboard_info_t clip;
    uint32_t status;

    if (win32srv_clipboard_get_data( format, flags, known, info->reply_data, room, &clip, &status )) return CLIP_NO_SERVER;
    reply->from = clip.from;
    reply->owner = clip.owner;
    reply->seqno = clip.seqno;
    reply->total = clip.total;
    info->u.reply.reply_header.reply_size = status == WSR_STATUS_SUCCESS ? clip.data_size : 0;
    return status;
}

/* Programs ask again and again whether there is something to paste (each time a menu or a toolbar is brought up to date).  The list only changes together
 * with the clipboard's number, and that one stands in the shared memory: the last list is kept. */
static struct { volatile LONG busy; unsigned int seqno, count, known; uint32_t formats[WSR_CLIPBOARD_REPLY_DATA_SIZE / sizeof(uint32_t)]; } clip_list;

static const volatile wsr_session_counts_t *clip_published(void)
{
    const volatile wsr_session_counts_t *counts = server_counts();

    /* a MyOS program has put something in: the server has to look first */
    return counts && counts->clip && counts->clip_native == (uint32_t)myos_clipboard_get( NULL, 1 ) ? counts : NULL;
}

static unsigned int clip_get_list( const uint32_t **list, unsigned int *count )
{
    const volatile wsr_session_counts_t *counts = clip_published();
    wsr_clipboard_info_t clip;
    uint32_t status;

    if (!clip_list.known || !counts || counts->clip_seqno != clip_list.seqno)
    {
        clip_list.known = 0;
        if (win32srv_clipboard_get_formats( 0, clip_list.formats, ARRAY_SIZE(clip_list.formats), &clip, &status )) return CLIP_NO_SERVER;
        if (status) return status;
        clip_list.count = clip.copied;
        clip_list.seqno = clip.seqno;
        clip_list.known = clip.copied == clip.count;
    }
    *list = clip_list.formats;
    *count = clip_list.count;
    return STATUS_SUCCESS;
}

static unsigned int handle_get_clipboard_formats( struct __server_request_info *info )
{
    const unsigned int format = info->u.req.get_clipboard_formats_request.format;
    struct get_clipboard_formats_reply *reply = &info->u.reply.get_clipboard_formats_reply;
    const data_size_t room = info->u.req.request_header.reply_size;
    unsigned int status, count = 0, i;
    const uint32_t *list = NULL;

    reply->count = 0;
    info->u.reply.reply_header.reply_size = 0;
    while (InterlockedExchange( &clip_list.busy, 1 )) NtYieldExecution();
    if (!(status = clip_get_list( &list, &count )))
    {
        if (format)
        {
            for (i = 0; i < count; i++) if (list[i] == format) { reply->count = 1; break; }
        }
        else
        {
            reply->count = count;
            if (count * sizeof(*list) > room) status = STATUS_BUFFER_TOO_SMALL;
            else if (count)
            {
                memcpy( info->reply_data, list, count * sizeof(*list) );
                info->u.reply.reply_header.reply_size = count * sizeof(*list);
            }
        }
    }
    InterlockedExchange( &clip_list.busy, 0 );
    return status;
}

static unsigned int handle_enum_clipboard_formats( struct __server_request_info *info )
{
    const unsigned int previous = info->u.req.enum_clipboard_formats_request.previous;
    struct enum_clipboard_formats_reply *reply = &info->u.reply.enum_clipboard_formats_reply;
    wsr_clipboard_info_t clip;
    uint32_t status;

    reply->format = 0;
    if (win32srv_clipboard_enum_formats( previous, &clip, &status )) return CLIP_NO_SERVER;
    reply->format = clip.format;
    return status;
}

static unsigned int handle_release_clipboard( struct __server_request_info *info )
{
    const user_handle_t owner = info->u.req.release_clipboard_request.owner;
    struct release_clipboard_reply *reply = &info->u.reply.release_clipboard_reply;
    wsr_clipboard_info_t clip;
    uint32_t status;

    if (win32srv_clipboard_release( owner, &clip, &status )) return CLIP_NO_SERVER;
    reply->viewer = clip.viewer;
    reply->owner = clip.owner;
    return status;
}

int myos_win32u_get_clipboard_info_fast( user_handle_t *window, user_handle_t *owner,
                                         user_handle_t *viewer, unsigned int *seqno )
{
    const volatile wsr_session_counts_t *counts;
    wsr_clipboard_info_t clip = {0};
    uint32_t status = STATUS_SUCCESS;

    if (!shim_initialized) myos_server_shim_init();
    if ((counts = clip_published()))
    {
        clip.window = counts->clip_window;
        clip.owner = counts->clip_owner;
        clip.viewer = counts->clip_viewer;
        clip.seqno = counts->clip_seqno;
    }
    else if (win32srv_clipboard_get_info( &clip, &status ) || status)
    {
        memset( &clip, 0, sizeof(clip) );
        if (!status) status = CLIP_NO_SERVER;
    }
    if (window) *window = clip.window;
    if (owner) *owner = clip.owner;
    if (viewer) *viewer = clip.viewer;
    if (seqno) *seqno = clip.seqno;
    return status;
}

static unsigned int handle_get_clipboard_info( struct __server_request_info *info )
{
    struct get_clipboard_info_reply *reply = &info->u.reply.get_clipboard_info_reply;

    return myos_win32u_get_clipboard_info_fast( &reply->window, &reply->owner, &reply->viewer, &reply->seqno );
}

static unsigned int handle_set_clipboard_viewer( struct __server_request_info *info )
{
    const user_handle_t viewer = info->u.req.set_clipboard_viewer_request.viewer, previous = info->u.req.set_clipboard_viewer_request.previous;
    struct set_clipboard_viewer_reply *reply = &info->u.reply.set_clipboard_viewer_reply;
    wsr_clipboard_info_t clip;
    uint32_t status;

    if (win32srv_clipboard_set_viewer( viewer, previous, &clip, &status )) return CLIP_NO_SERVER;
    reply->old_viewer = clip.viewer;
    reply->owner = clip.owner;
    return status;
}

static unsigned int handle_add_clipboard_listener( struct __server_request_info *info )
{
    const user_handle_t window = info->u.req.add_clipboard_listener_request.window;
    wsr_clipboard_info_t clip;
    uint32_t status;

    return win32srv_clipboard_add_listener( window, &clip, &status ) ? CLIP_NO_SERVER : status;
}

static unsigned int handle_remove_clipboard_listener( struct __server_request_info *info )
{
    const user_handle_t window = info->u.req.remove_clipboard_listener_request.window;
    wsr_clipboard_info_t clip;
    uint32_t status;

    return win32srv_clipboard_remove_listener( window, &clip, &status ) ? CLIP_NO_SERVER : status;
}

static void refresh_input_key_state( void )
{
    int input_lock = queue_needs_input_keystate_lock();

    if (input_obj_idx >= 0)
    {
        shared_object_t *iobj = get_shared_object( input_obj_idx );
        if (iobj)
        {
            shared_obj_begin_write( iobj );
            iobj->shm.input.keystate_lock = input_lock;
            if (!input_lock)
            {
                memcpy( (void *)iobj->shm.input.keystate, desktop_key_state, 256 );
                iobj->shm.input.keystate_serial = key_state_serial;
            }
            shared_obj_end_write( iobj );
        }
    }
}

static void publish_input_key_state_bytes( const unsigned char *keys,
                                           unsigned long long serial,
                                           int input_lock )
{
    if (!keys || input_obj_idx < 0) return;

    shared_object_t *iobj = get_shared_object( input_obj_idx );
    if (!iobj) return;

    shared_obj_begin_write( iobj );
    iobj->shm.input.keystate_lock = input_lock;
    memcpy( (void *)iobj->shm.input.keystate, keys, 256 );
    iobj->shm.input.keystate_serial = serial;
    shared_obj_end_write( iobj );
}

static void apply_server_desktop_key_state( const unsigned char *keys,
                                            unsigned long long serial )
{
    if (!keys) return;

    memcpy( desktop_key_state, keys, 256 );
    key_state_serial = serial ? serial : key_state_serial;
    sync_desktop_key_state();
}

/* Ring of hardware messages handed to this process, so that a later
 * accept_hardware_message(hw_id) can release the keystate lock exactly once
 * even when the message was first peeked without PM_REMOVE. */
typedef struct {
    unsigned int hw_id;
    unsigned int released;
} delivered_hw_msg_t;
#define DELIVERED_HW_RING 32
static delivered_hw_msg_t delivered_hw_ring[DELIVERED_HW_RING];
static unsigned int delivered_hw_ring_pos = 0;

static void input_keystate_release_one( void )
{
    if (input_keystate_pending > 0) input_keystate_pending--;
}

/* Called when a key/button hardware message is dequeued: apply it to the
 * server's input key state (Wine: update_thread_input_key_state) and publish
 * the result in this process's input shared object so GetKeyState /
 * GetKeyboardState / ToUnicode see the state *at that message*. */
static void apply_dequeued_hw_msg_key_state( unsigned int hw_id, unsigned int msg,
                                             unsigned long long wparam, int remove )
{
    delivered_hw_msg_t *slot;
    unsigned int i;

    if (!hw_msg_locks_keystate( msg )) return;

    for (i = 0; i < DELIVERED_HW_RING; i++)
        if (delivered_hw_ring[i].hw_id == hw_id) break;
    if (i == DELIVERED_HW_RING)
    {
        unsigned char server_keys[256];
        wsr_key_state_info_t server_key_state;
        uint32_t status;

        /* first time we see this message: apply it to the input state */
        if (win32srv_key_state_apply_message( WSR_KEY_STATE_INPUT, 1u, msg,
                                              (uint64_t)wparam,
                                              server_keys, sizeof(server_keys),
                                              &server_key_state, &status ) == 0 &&
            status == STATUS_SUCCESS)
            publish_input_key_state_bytes( server_keys, server_key_state.serial, 1 );

        slot = &delivered_hw_ring[delivered_hw_ring_pos++ % DELIVERED_HW_RING];
        slot->hw_id = hw_id;
        slot->released = 0;
    }
    else slot = &delivered_hw_ring[i];

    if (remove && !slot->released)
    {
        slot->released = 1;
        input_keystate_release_one();
    }
}

static void release_accepted_hw_msg_key_state( unsigned int hw_id )
{
    unsigned int i;

    for (i = 0; i < DELIVERED_HW_RING; i++)
    {
        if (delivered_hw_ring[i].hw_id != hw_id) continue;
        if (!delivered_hw_ring[i].released)
        {
            delivered_hw_ring[i].released = 1;
            input_keystate_release_one();
        }
        return;
    }
}

/* Wine: clear_queue_bits unlocks the input keystate and re-syncs it from the
 * desktop once no key/button message is pending.  Called when a get_message
 * that asked for key/button input found nothing. */
static void input_keystate_unlock_if_idle( void )
{
    unsigned char server_keys[256];
    wsr_key_state_info_t server_key_state;
    uint32_t status;

    if (input_keystate_pending <= 0) return;
    input_keystate_pending = 0;
    memset( delivered_hw_ring, 0, sizeof(delivered_hw_ring) );
    if (win32srv_key_state_get( 0u, -1, 0u, server_keys, sizeof(server_keys),
                                &server_key_state, &status ) == 0 &&
        status == STATUS_SUCCESS)
        publish_input_key_state_bytes( server_keys, server_key_state.serial, 0 );
}

static void purge_window_messages( user_handle_t win )
{
    if (!win) return;
    purge_server_posted_messages_for_window( win );
}

/* Initialize the shared session memory block from win32srv-owned named shm. */

static void shim_init_mark(const char *what);
static void init_session_memory(void)
{
    wsr_session_info_t info;
    void *base;

    if (session_mem) return;
    shim_init_mark("session: enter");

    if (win32srv_session_open(&info) < 0 || info.size != SESSION_MEM_SIZE) {
        myos_wine_print_always("[server_shim] FATAL: cannot open win32srv session memory\n");
        return;
    }

    shim_init_mark("session: win32srv_session_open");
    session_shm_id = myos_shm_open(WSR_SESSION_SHM_NAME);
    if (session_shm_id < 0 ||
        myos_shm_get_size(session_shm_id) != SESSION_MEM_SIZE) {
        myos_wine_print_always("[server_shim] FATAL: cannot map session shm handle\n");
        return;
    }

    shim_init_mark("session: shm_open");
    base = myos_shm_map(session_shm_id);
    shim_init_mark("session: shm_map");
    if (!base || base == (void *)(intptr_t)-1) {
        myos_wine_print_always("[server_shim] FATAL: session shm map failed\n");
        return;
    }

    session_mem = (unsigned char *)base;
    session_obj_capacity = SESSION_SHARED_OBJECT_LIMIT;

    /* Tell ntdll where our session memory is */
    myos_ntdll_set_session_mem(session_mem, SESSION_MEM_SIZE);
    shim_init_mark("session: set_session_mem");

    desktop_obj_idx = (int)info.desktop_index;

    input_obj_idx = (int)info.input_index;
    /* NOTE: do not write into the shared input object here. The server owns
     * it and mirrors input_state.foreground (an HWND on MyOS) into the first
     * field; writing 1 from each client start clobbered the foreground window
     * for every process until the next server sync (see win32srv.c
     * session_input_alloc: "Was 1 (an invalid hwnd) which leaked ..."). No
     * win32u code reads input_shm_t.foreground as a flag. */

    record_cursor_history( 512, 384, NtGetTickCount(), 0 );
    last_user_input_time = 0;
    sync_desktop_key_state();
    refresh_input_key_state();
    myos_print("[server_shim] session memory initialized\n");
}

/* Build an obj_locator for a shared object index */
static struct obj_locator make_locator(int idx)
{
    struct obj_locator loc;
    if (idx < 0 || !session_mem) {
        loc.id = 0;
        loc.offset = 0;
    } else {
        shared_object_t *obj = get_shared_object(idx);
        loc.id = obj ? obj->id : 0;
        loc.offset = (mem_size_t)shared_object_offset(idx);
    }
    return loc;
}

/* ========================================================================
 * Exported: session memory base address (for NtOpenSection/NtMapViewOfSection)
 * ======================================================================== */

void *myos_get_session_mem_base(void)
{
    return session_mem;
}

size_t myos_get_session_mem_size(void)
{
    return SESSION_MEM_SIZE;
}

/* ========================================================================
 * Session memory is now used directly by Wine's winstation.c via
 * myos_get_session_mem_base() / myos_get_session_mem_size() —
 * no need to override shared_session_init or find_shared_session_object.
 * ======================================================================== */

/* ========================================================================
 * Handle management
 * ======================================================================== */

/* Convert Wine user handle to internal array index. Wine format: LOWORD = (idx<<1) + 0x20 */
#define HANDLE_TO_IDX(h) (((unsigned int)((h) & 0xFFFF) - 0x0020) >> 1)

static volatile struct user_entry *session_user_entry_at(unsigned int idx)
{
    if (idx >= MAX_USER_HANDLES || !session_mem) return NULL;
    return (volatile struct user_entry *)(session_mem +
            (uint64_t)idx * (uint64_t)WSR_SESSION_USER_ENTRY_SIZE);
}

static int session_user_entry( user_handle_t handle, unsigned short type,
                               struct user_entry *out )
{
    unsigned int idx = session_index_from_user_handle_value( handle );
    unsigned short gen = (unsigned short)((handle >> 16) & 0xffff);
    volatile struct user_entry *entry;
    uint64_t uniq;

    if (!handle || idx >= MAX_USER_HANDLES || !session_mem) return 0;
    entry = session_user_entry_at( idx );
    if (!entry) return 0;

    uniq = entry->uniq;
    if ((unsigned short)uniq != type) return 0;
    if (gen && (unsigned short)(uniq >> 16) != gen) return 0;

    if (out)
    {
        out->offset = entry->offset;
        out->tid = entry->tid;
        out->pid = entry->pid;
        out->id = entry->id;
        out->uniq = uniq;
        if (entry->uniq != uniq) return 0;
    }
    return 1;
}

static int session_window_entry( user_handle_t handle, struct user_entry *out )
{
    return session_user_entry( handle, USER_HANDLE_WINDOW, out );
}

static int window_belongs_to_current_process( user_handle_t handle )
{
    struct user_entry entry;

    if (!handle) return 1;
    if (session_window_entry( handle, &entry ))
        return !entry.pid || entry.pid == current_process_id();
    return find_window( handle ) != NULL;
}

/* A foreign parent/owner may die without this process noticing (the server
 * clears the reference); only answer locally while both are the desktop,
 * unset, or windows of this process. */
static int window_relations_local( const window_data_t *wnd )
{
    if (wnd->owner && !window_belongs_to_current_process( wnd->owner )) return 0;
    if (wnd->parent && wnd->parent != desktop_window &&
        !window_belongs_to_current_process( wnd->parent )) return 0;
    return 1;
}
unsigned int myos_meta_local_hits, myos_meta_server_calls;
static unsigned int query_server_window_meta( user_handle_t handle,
                                              wsr_window_meta_info_t *out )
{
    wsr_window_meta_info_t meta;
    uint32_t status;
    window_data_t *wnd;

    if (!handle) return STATUS_INVALID_HANDLE;
    /* parent/owner/owner thread of a window this process created are
     * mirrored in window_data_t by every path that changes them (create,
     * set_parent, GWLP_HWNDPARENT, set_window_pos, tree/meta replies), so
     * they can be answered without a server round trip. */
    wnd = find_window( handle );
    if (wnd && wnd->owner_tid && window_belongs_to_current_process( handle ) &&
        window_relations_local( wnd ))
    {
        myos_meta_local_hits++;
        if (out)
        {
            memset( out, 0, sizeof(*out) );
            out->window = handle;
            out->parent = wnd->parent;
            out->owner = wnd->owner;
            out->owner_tid = (uint32_t)wnd->owner_tid;
            out->present = 1;
        }
        return STATUS_SUCCESS;
    }
    myos_meta_server_calls++;
    if (win32srv_window_meta_get( handle, &meta, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS || !meta.present)
        return status != STATUS_SUCCESS ? status : STATUS_INVALID_HANDLE;
    if (out) *out = meta;
    return STATUS_SUCCESS;
}

static int server_window_meta_present( user_handle_t handle,
                                       wsr_window_meta_info_t *out )
{
    return query_server_window_meta( handle, out ) == STATUS_SUCCESS;
}

static unsigned int validate_server_window_write_target( user_handle_t handle )
{
    if (!handle) return STATUS_INVALID_HANDLE;
    if (session_window_entry( handle, NULL )) return STATUS_SUCCESS;
    return query_server_window_meta( handle, NULL );
}

static int session_invalidate_user_entry(unsigned int idx,
                                         unsigned short generation,
                                         unsigned short type)
{
    uint32_t status = STATUS_NOT_IMPLEMENTED;

    if (idx >= MAX_USER_HANDLES) return STATUS_INVALID_HANDLE;
    if (!session_mem) return STATUS_NOT_IMPLEMENTED;

    if (win32srv_session_invalidate_typed_status(idx, generation, type,
                                                 &status) == 0)
        return (int)status;

    DbgPrint("[SHIM] session entry invalidate server-unavailable idx=%u\n", idx);
    return STATUS_NOT_IMPLEMENTED;
}

static user_handle_t alloc_user_handle( unsigned short type, void *object )
{
    wsr_session_info_t info;
    unsigned int i;
    unsigned int tid = (unsigned int)current_thread_id();
    unsigned int pid = current_process_id();

    if (!valid_user_handle_type( type ))
        return 0;

    if (win32srv_session_alloc_handle(type, tid, pid, &info) < 0 ||
        !info.handle || !info.index || info.index >= MAX_USER_HANDLES)
        return 0;

    i = info.index;
    if (!ensure_user_handles_capacity(i + 1))
        return 0;

    table_lock();
    user_handles[i].type = type;
    user_handles[i].generation = (unsigned short)info.generation;
    user_handles[i].object = object;
    table_unlock();
    return (user_handle_t)info.handle;
}

static int free_user_handle_fn( user_handle_t handle, unsigned short type )
{
    unsigned int idx = session_index_from_user_handle_value(handle);
    unsigned short handle_generation = (unsigned short)((handle >> 16) & 0xffff);
    unsigned short generation = 0;
    int status;
    struct user_entry entry;

    if (!handle || idx == 0 || idx >= MAX_USER_HANDLES)
        return STATUS_INVALID_HANDLE;
    if (!valid_user_handle_type( type ))
        return STATUS_INVALID_PARAMETER;

    if (idx < user_handles_capacity && user_handles[idx].type != USER_HANDLE_FREE) {
        if (user_handles[idx].type != type) return STATUS_INVALID_HANDLE;
        generation = user_handles[idx].generation;
        if (handle_generation && generation != handle_generation)
            return STATUS_INVALID_HANDLE;
    }
    else if (session_user_entry( handle, type, &entry )) {
        generation = (unsigned short)(entry.uniq >> 16);
    }
    else {
        return STATUS_INVALID_HANDLE;
    }

    status = session_invalidate_user_entry(idx, generation, type);
    if (status == STATUS_SUCCESS && idx < user_handles_capacity) {
        /* WIN32SRV may have given the number to another thread's object already, with the next generation */
        table_lock();
        if (user_handles[idx].generation == generation) {
            user_handles[idx].type = USER_HANDLE_FREE;
            user_handles[idx].generation = 0;
            user_handles[idx].object = NULL;
        }
        table_unlock();
    }
    return status;
}

static void clear_user_handle_slot( user_handle_t handle )
{
    unsigned int idx = session_index_from_user_handle_value(handle);

    if (idx > 0 && idx < user_handles_capacity) {
        unsigned short generation = (unsigned short)((handle >> 16) & 0xffff);

        table_lock();
        if (!generation || user_handles[idx].generation == generation) {    /* not the number's next owner */
            user_handles[idx].type = USER_HANDLE_FREE;
            user_handles[idx].generation = 0;
            user_handles[idx].object = NULL;
        }
        table_unlock();
    }
}

static int local_user_handle_slot_matches( user_handle_t handle,
                                           unsigned short type )
{
    unsigned int idx = session_index_from_user_handle_value(handle);
    unsigned short generation = (unsigned short)((handle >> 16) & 0xffff);

    if (!handle || idx == 0 || idx >= user_handles_capacity)
        return 0;
    if (user_handles[idx].type != type)
        return 0;
    return !generation || user_handles[idx].generation == generation;
}

static unsigned int attach_server_user_handle( user_handle_t handle,
                                               unsigned short type,
                                               unsigned short generation,
                                               void *object )
{
    unsigned int idx = session_index_from_user_handle_value(handle);
    unsigned short handle_generation = (unsigned short)((handle >> 16) & 0xffff);

    if (!handle || idx == 0 || idx >= MAX_USER_HANDLES || !handle_generation)
        return STATUS_INVALID_HANDLE;
    if (generation && generation != handle_generation)
        return STATUS_INVALID_HANDLE;
    if (!ensure_user_handles_capacity(idx + 1))
        return STATUS_NO_MEMORY;
    table_lock();
    if (user_handles[idx].type != USER_HANDLE_FREE &&
        user_handles[idx].type != type && user_handles[idx].generation == handle_generation)
    {
        table_unlock();
        return STATUS_INVALID_HANDLE;
    }
    /* another generation: the number's last owner is gone at WIN32SRV, the thread that ended it has only not
     * cleared this entry yet (CreateWindow failed here) */
    user_handles[idx].type = type;
    user_handles[idx].generation = handle_generation;
    user_handles[idx].object = object;
    table_unlock();
    return STATUS_SUCCESS;
}

static unsigned int attach_server_window_session( window_data_t *wnd,
                                                  const wsr_session_info_t *session )
{
    unsigned int shared_idx;
    shared_object_t *obj;
    unsigned int status;

    if (!wnd || !session || !session->handle || !session->offset ||
        !session->id || !session->index || !session->generation)
        return STATUS_INVALID_HANDLE;
    if (!shared_object_index_from_offset(session->offset, &shared_idx))
        return STATUS_INVALID_HANDLE;
    if (!ensure_shared_object_capacity(shared_idx + 1))
        return STATUS_NO_MEMORY;

    obj = get_shared_object((int)shared_idx);
    if (!obj || obj->id != session->id)
        return STATUS_INVALID_HANDLE;

    status = attach_server_user_handle((user_handle_t)session->handle,
                                       USER_HANDLE_WINDOW,
                                       (unsigned short)session->generation,
                                       wnd);
    if (status != STATUS_SUCCESS)
        return status;

    wnd->handle = (user_handle_t)session->handle;
    wnd->shared_obj_idx = (int)shared_idx;
    return STATUS_SUCCESS;
}

static void *get_user_handle_ptr( user_handle_t handle, unsigned short type )
{
    unsigned int idx = session_index_from_user_handle_value(handle);
    if (idx == 0 || idx >= user_handles_capacity) return NULL;
    if (user_handles[idx].type != type) return NULL;
    /* Check generation (allow 0 as wildcard) */
    unsigned short gen = (handle >> 16) & 0xFFFF;
    if (gen && gen != user_handles[idx].generation) return NULL;
    return user_handles[idx].object;
}

/* ========================================================================
 * Window management
 * ======================================================================== */

static window_data_t *find_window( user_handle_t handle )
{
    window_data_t *wnd = (window_data_t *)get_user_handle_ptr( handle, USER_HANDLE_WINDOW );

    if (wnd && session_mem && !session_window_entry( handle, NULL ))
    {
        thread_id_t owner_tid = wnd->owner_tid;

        clear_user_handle_slot( handle );
        purge_server_posted_messages_for_window( handle );
        free_window_slot( wnd, handle );
        return NULL;
    }

    return wnd;
}

static thread_id_t window_owner_tid( user_handle_t handle )
{
    window_data_t *wnd = find_window( handle );
    struct user_entry entry;
    wsr_window_meta_info_t meta;

    /* A window this process created is owned by the thread that created it;
     * that never changes, so do not ask the server (this was ~12% of all
     * server requests: SendMessage/PostMessage resolve the target thread
     * through here). */
    if (wnd && wnd->owner_tid && window_belongs_to_current_process( handle ))
        return wnd->owner_tid;

    if (session_window_entry( handle, &entry ))
    {
        unsigned int status = query_server_window_meta( handle, &meta );
        if (status == STATUS_SUCCESS && meta.owner_tid)
            return (thread_id_t)meta.owner_tid;
        if (entry.tid) return (thread_id_t)entry.tid;
        /* Session has no owner thread recorded (or the meta query failed) — fall
         * through to the local window's creating thread instead of returning 0.
         * Returning 0 made hardware input routing treat the window as ownerless
         * and DROP every keystroke ([SHIM] drop_hardware_key), so an active
         * dialog (e.g. Salamander's) never received keyboard input. */
    }
    if (wnd && wnd->owner_tid) return wnd->owner_tid;
    if (server_window_meta_present( handle, &meta ) && meta.owner_tid)
        return (thread_id_t)meta.owner_tid;
    return 0;
}

/* A window's place goes back: everything else is cleared first, another thread may take it the moment it counts
 * as free.  Twice for one window (its thread, and a look-up that found it gone) is once. */
static void free_window_slot( window_data_t *wnd, user_handle_t handle )
{
    if (!wnd || wnd < windows || wnd >= windows + windows_capacity) return;
    table_lock();
    if (wnd->active && (!handle || !wnd->handle || wnd->handle == handle))
    {
        unsigned int idx = (unsigned int)(wnd - windows);

        clear_window_update_rects( wnd );
        wnd->needs_update = 0;
        wnd->needs_erase = 0;
        wnd->needs_ncpaint = 0;
        wnd->handle = 0;        /* no WM_PAINT is made up for it any more */
        wnd->shared_obj_idx = -1;
        __sync_synchronize();
        wnd->active = 0;
        if (idx < windows_free_hint) windows_free_hint = idx;
        while (windows_high_water && !windows[windows_high_water - 1].active)
            windows_high_water--;
    }
    table_unlock();
}

static window_data_t *alloc_window( void )
{
    unsigned int i;
    unsigned int start;
    unsigned int pass;

    if (!ensure_windows_capacity( windows_capacity ? windows_capacity : 1 ))
        return NULL;
retry:
    table_lock();
    start = windows_free_hint < windows_capacity ? windows_free_hint : 0;
    for (pass = 0; pass < 2; pass++) {
        unsigned int begin = pass ? 0 : start;
        unsigned int end = pass ? start : windows_capacity;
        for (i = begin; i < end; i++) {
        if (!windows[i].active) {
            memset( &windows[i], 0, sizeof(windows[i]) );
            windows[i].active = 1;
            windows[i].shared_obj_idx = -1;
            windows_free_hint = i + 1;
            if (i >= windows_high_water) windows_high_water = i + 1;
            table_unlock();
            return &windows[i];
        }
    }
    }
    table_unlock();
    if (ensure_windows_capacity( windows_capacity + 1 )) goto retry;
    return NULL;
}

static void discard_local_window_after_create_failure( window_data_t *wnd,
                                                       user_handle_t handle )
{
    if (handle) free_user_handle_fn( handle, USER_HANDLE_WINDOW );
    free_window_slot( wnd, 0 );
}

static unsigned int set_window_z_order( window_data_t *wnd, user_handle_t previous )
{
    if (!wnd) return STATUS_INVALID_HANDLE;
    return sync_server_window_zorder( wnd, previous );
}

static window_data_t *find_surface_window( window_data_t *wnd )
{
    unsigned char seen[(MAX_USER_HANDLES + 7) / 8];

    memset( seen, 0, sizeof(seen) );
    while (wnd && wnd->parent && wnd->parent != desktop_window)
    {
        window_data_t *parent = find_window( wnd->parent );
        if (wnd->handle && user_handle_seen_test_and_set( seen, wnd->handle ))
            break;
        if (!parent) break;
        if (parent->handle && user_handle_seen_is_set( seen, parent->handle ))
            break;
        wnd = parent;
    }
    return wnd;
}

static void clear_window_update_rects( window_data_t *wnd )
{
    TABLE_GUARD();
    if (!wnd) return;
    free( wnd->update_rects );
    wnd->update_rects = NULL;
    wnd->update_count = 0;
    wnd->update_capacity = 0;
}

static int set_window_update_rects_copy( window_data_t *wnd,
                                         const struct rectangle *rects,
                                         unsigned int count )
{
    struct rectangle *copy = NULL;
    TABLE_GUARD();

    if (!wnd) return 0;
    if (!rects || !count)
    {
        clear_window_update_rects( wnd );
        return 1;
    }

    if ((size_t)count > ((size_t)-1) / sizeof(*copy))
        return 0;
    copy = malloc( (size_t)count * sizeof(*copy) );
    if (!copy) return 0;
    memcpy( copy, rects, (size_t)count * sizeof(*copy) );

    clear_window_update_rects( wnd );
    wnd->update_rects = copy;
    wnd->update_count = count;
    wnd->update_capacity = count;
    return 1;
}

static void offset_window_update_rects( window_data_t *wnd, int dx, int dy )
{
    TABLE_GUARD();
    if (!wnd || !wnd->update_count || (!dx && !dy)) return;
    for (unsigned int i = 0; i < wnd->update_count; i++)
    {
        wnd->update_rects[i].left += dx;
        wnd->update_rects[i].right += dx;
        wnd->update_rects[i].top += dy;
        wnd->update_rects[i].bottom += dy;
    }
}

static int append_window_update_rect( window_data_t *wnd, const struct rectangle *rect )
{
    struct rectangle *new_rects;
    unsigned int new_capacity;
    TABLE_GUARD();

    if (!wnd || !rect) return 0;
    if (rect->left >= rect->right || rect->top >= rect->bottom) return 0;
    if (wnd->update_count >= wnd->update_capacity)
    {
        new_capacity = wnd->update_capacity ? wnd->update_capacity * 2 : 4;
        if (new_capacity < wnd->update_capacity ||
            (size_t)new_capacity > ((size_t)-1) / sizeof(*new_rects))
            return -1;
        new_rects = realloc( wnd->update_rects, (size_t)new_capacity * sizeof(*new_rects) );
        if (!new_rects) return -1;
        wnd->update_rects = new_rects;
        wnd->update_capacity = new_capacity;
    }
    wnd->update_rects[wnd->update_count++] = *rect;
    return 1;
}

static int add_window_update_rects( window_data_t *wnd, const struct rectangle *rects,
                                    unsigned int count )
{
    int appended = 0;
    TABLE_GUARD();

    if (!wnd || !rects || !count) return 0;
    if (wnd->needs_update && !wnd->update_count) return 1; /* already whole-window */

    for (unsigned int i = 0; i < count; i++)
    {
        struct rectangle rect = rects[i];
        int tmp;
        int ret;

        if (rect.left > rect.right) { tmp = rect.left; rect.left = rect.right; rect.right = tmp; }
        if (rect.top > rect.bottom) { tmp = rect.top; rect.top = rect.bottom; rect.bottom = tmp; }

        rect.left += wnd->client_rect.left;
        rect.right += wnd->client_rect.left;
        rect.top += wnd->client_rect.top;
        rect.bottom += wnd->client_rect.top;

        ret = append_window_update_rect( wnd, &rect );
        if (ret < 0) return -1;
        appended |= ret;
    }
    return appended;
}

static void mark_window_update_whole( window_data_t *wnd )
{
    if (!wnd) return;
    clear_window_update_rects( wnd );
    wnd->needs_update = 1;
}

/* Takes client-relative rectangles out of a window's update region.  A whole-window update
 * (no rectangle list) becomes the client area minus the rectangles; a region that ends up empty
 * clears needs_update.  The non-client part and a pending erase are left alone. */
static void subtract_window_update_rects( window_data_t *wnd, const struct rectangle *rects,
                                          unsigned int count )
{
    struct rectangle *cur, *next;
    unsigned int ncur, nnext;
    TABLE_GUARD();

    if (!wnd || !rects || !count || !wnd->needs_update) return;

    if (wnd->update_count)
    {
        ncur = wnd->update_count;
        if (!(cur = malloc( (size_t)ncur * sizeof(*cur) ))) return;
        memcpy( cur, wnd->update_rects, (size_t)ncur * sizeof(*cur) );
    }
    else
    {
        if (wnd->client_rect.left >= wnd->client_rect.right ||
            wnd->client_rect.top >= wnd->client_rect.bottom) return;   /* no client area known */
        ncur = 1;
        if (!(cur = malloc( sizeof(*cur) ))) return;
        cur[0] = wnd->client_rect;
    }

    for (unsigned int i = 0; i < count && ncur; i++)
    {
        struct rectangle v = rects[i];
        int tmp;

        if (v.left > v.right) { tmp = v.left; v.left = v.right; v.right = tmp; }
        if (v.top > v.bottom) { tmp = v.top; v.top = v.bottom; v.bottom = tmp; }
        if (v.left == v.right || v.top == v.bottom) continue;
        v.left += wnd->client_rect.left;  v.right += wnd->client_rect.left;
        v.top += wnd->client_rect.top;    v.bottom += wnd->client_rect.top;

        if ((size_t)ncur > ((size_t)-1) / (4 * sizeof(*next))) break;
        if (!(next = malloc( (size_t)ncur * 4 * sizeof(*next) ))) break;   /* keep what we have: paints too much, never too little */
        nnext = 0;
        for (unsigned int k = 0; k < ncur; k++)
        {
            struct rectangle r = cur[k];

            if (v.left >= r.right || v.right <= r.left || v.top >= r.bottom || v.bottom <= r.top)
            {
                next[nnext++] = r;                       /* untouched */
                continue;
            }
            if (v.top > r.top)                           /* the part above */
            {
                next[nnext] = r; next[nnext].bottom = v.top; nnext++;
            }
            if (v.bottom < r.bottom)                     /* the part below */
            {
                next[nnext] = r; next[nnext].top = v.bottom; nnext++;
            }
            {
                int top = v.top > r.top ? v.top : r.top;
                int bottom = v.bottom < r.bottom ? v.bottom : r.bottom;

                if (v.left > r.left)                     /* left of it */
                {
                    next[nnext].left = r.left; next[nnext].right = v.left;
                    next[nnext].top = top; next[nnext].bottom = bottom; nnext++;
                }
                if (v.right < r.right)                   /* right of it */
                {
                    next[nnext].left = v.right; next[nnext].right = r.right;
                    next[nnext].top = top; next[nnext].bottom = bottom; nnext++;
                }
            }
        }
        free( cur );
        cur = next;
        ncur = nnext;
    }

    if (!ncur)
    {
        free( cur );
        wnd->needs_update = 0;
        clear_window_update_rects( wnd );
        return;
    }
    clear_window_update_rects( wnd );
    wnd->update_rects = cur;
    wnd->update_count = ncur;
    wnd->update_capacity = ncur;
}

static unsigned int apply_redraw_flags( window_data_t *wnd, unsigned int flags,
                                        const struct rectangle *rects,
                                        unsigned int rect_count )
{
    unsigned int paint_status;

    if (!wnd) return STATUS_SUCCESS;

    /* the server or somebody else has marked something in it meanwhile: that stays marked */
    if (server_counts() && !window_paint_known( wnd )) refresh_server_window_paint( wnd );

    if (flags & 0x0001 /* RDW_INVALIDATE */)
    {
        if (rects && rect_count)
        {
            int ret = add_window_update_rects( wnd, rects, rect_count );
            if (ret < 0)
                mark_window_update_whole( wnd );
            else if (ret > 0)
                wnd->needs_update = 1;
        }
        else mark_window_update_whole( wnd );
    }
    if (flags & 0x0400 /* RDW_FRAME */) wnd->needs_ncpaint = 1;
    if (flags & 0x0004 /* RDW_ERASE */) wnd->needs_erase = 1;
    if (flags & 0x0008 /* RDW_VALIDATE */)
    {
        if (rects && rect_count)
        {
            /* ValidateRect( hwnd, &rect ): only that part leaves the update region.  It used to
             * validate the whole window - a list control in report view validates the strip
             * under its header right before BeginPaint (comctl32 LISTVIEW_Paint), found nothing
             * left to paint and stayed empty (the file list of the item dialog: Firefox's
             * "Save as"). */
            if (!window_paint_known( wnd )) refresh_server_window_paint( wnd );   /* WIN32SRV may have marked it since (an ancestor was painted) */
            if (wnd->needs_update) subtract_window_update_rects( wnd, rects, rect_count );
        }
        else
        {
            wnd->needs_update = 0;
            wnd->needs_ncpaint = 0;
            clear_window_update_rects( wnd );
        }
    }
    if (flags & 0x0020 /* RDW_NOERASE */) wnd->needs_erase = 0;
    if (flags & 0x0002 /* RDW_INTERNALPAINT */) mark_window_update_whole( wnd );
    if (flags & (0x0001 /* RDW_INVALIDATE */ |
                 0x0008 /* RDW_VALIDATE */ |
                 0x0400 /* RDW_FRAME */ |
                 0x0002 /* RDW_INTERNALPAINT */))
    {
        unsigned int rect_status = sync_server_window_rects( "redraw_flags", wnd );
        if (rect_status != STATUS_SUCCESS)
            return rect_status;
    }
    paint_status = sync_server_window_paint( "redraw_flags", wnd );
    return paint_status;
}

static int invalidate_window_for_repaint( window_data_t *wnd )
{
    unsigned int redrawn_count = 0;
    unsigned int status;
    int changed = 0;

    if (!wnd || !wnd->active || !wnd->handle) return 0;
    if (!wnd->needs_update || !wnd->needs_erase) changed = 1;
    mark_window_update_whole( wnd );
    wnd->needs_erase = 1;
    sync_server_window_paint( "invalidate", wnd );

    status = redraw_server_descendants( wnd->handle,
                                        0x0001 /* RDW_INVALIDATE */ |
                                        0x0004 /* RDW_ERASE */ |
                                        0x0400 /* RDW_FRAME */,
                                        &redrawn_count );
    if (status == STATUS_SUCCESS && redrawn_count)
        changed = 1;
    else if (status != STATUS_SUCCESS && status != STATUS_INVALID_HANDLE)
        DbgPrint("[SHIM] invalidate descendants failed hwnd=%x status=0x%x\n",
                 (unsigned)wnd->handle, status);

    return changed;
}

static int invalidate_parent_chain_for_repaint( window_data_t *wnd )
{
    if (!wnd || !wnd->handle) return 0;
    return mark_server_parent_chain_update_for_paint( wnd->handle );
}

static void offset_rect( struct rectangle *rect, int dx, int dy )
{
    rect->left += dx;
    rect->right += dx;
    rect->top += dy;
    rect->bottom += dy;
}

static int server_rect_equal( const struct rectangle *a,
                              const struct rectangle *b )
{
    return a && b &&
           a->left == b->left &&
           a->top == b->top &&
           a->right == b->right &&
           a->bottom == b->bottom;
}

static int server_wsr_rect_nonempty( const wsr_rect_t *rect )
{
    return rect && rect->right > rect->left && rect->bottom > rect->top;
}

/* A window list of any length, page by page (win32srv_proto.h, WSR_WINDOW_LIST_PAGE): as many as fit into `out`, info->count tells how
 * many there are.  Returns like win32srv_window_list. */
static int window_list_pages( uint32_t parent, uint32_t window, uint32_t flags, uint32_t tid, uint32_t *out, uint32_t max,
                              wsr_window_children_info_t *info, uint32_t *status )
{
    uint32_t got = 0;

    for (uint32_t page = 0; page < 0x10000; page++)
    {
        uint32_t room = max - got < WSR_WINDOW_LIST_PAGE ? max - got : WSR_WINDOW_LIST_PAGE;

        if (win32srv_window_list( parent, window, flags | (page << WSR_WINDOW_LIST_PAGE_SHIFT), tid,
                                  room ? out + got : NULL, room, info, status ) < 0) return -1;
        if (*status != WSR_STATUS_SUCCESS && *status != WSR_STATUS_BUFFER_TOO_SMALL) return 0;
        got += info->copied < room ? info->copied : room;
        if (*status == WSR_STATUS_SUCCESS || got >= max || !info->copied) break;
    }
    info->copied = got;
    return 0;
}

/* The windows below `parent`, all of them (free()); NULL with *count 0 when there are none. */
static uint32_t *window_descendants( user_handle_t parent, uint32_t *count, unsigned int *result )
{
    uint32_t *list = NULL, size = 128, status = WSR_STATUS_FAILED;
    wsr_window_children_info_t info;

    *count = 0;
    *result = STATUS_SUCCESS;
    for (int tries = 0; tries < 8; tries++)
    {
        if (!(list = malloc( size * sizeof(*list) ))) { *result = STATUS_NO_MEMORY; return NULL; }
        memset( &info, 0, sizeof(info) );
        if (window_list_pages( (uint32_t)parent, 0, WSR_WINDOW_LIST_RECURSIVE, 0, list, size, &info, &status ) < 0)
        {
            free( list );
            *result = STATUS_NOT_IMPLEMENTED;
            return NULL;
        }
        if (status != STATUS_BUFFER_TOO_SMALL || info.count <= size) break;
        free( list );
        list = NULL;
        size = info.count + 32;
    }
    if (list && (status == STATUS_SUCCESS || status == STATUS_BUFFER_TOO_SMALL)) *count = info.copied;
    else *result = status;
    return list;
}

static unsigned int refresh_server_descendant_window_caches( user_handle_t parent )
{
    uint32_t *children, child_count;
    unsigned int result;

    if (!parent) return STATUS_SUCCESS;
    children = window_descendants( parent, &child_count, &result );
    for (uint32_t i = 0; i < child_count && result == STATUS_SUCCESS; i++)
    {
        user_handle_t handle = (user_handle_t)children[i];
        window_data_t *child = find_window( handle );
        wsr_window_rects_info_t rects;
        uint32_t status;

        if (!child) continue;
        if (win32srv_window_rects_get( handle, &rects, &status ) < 0) { result = STATUS_NOT_IMPLEMENTED; break; }
        if (status == STATUS_INVALID_HANDLE) continue;
        if (status != STATUS_SUCCESS) { result = status; break; }

        apply_server_window_rects( child, &rects );
        refresh_server_window_paint( child );
    }
    free( children );
    return result;
}

static int window_is_below( const window_data_t *wnd, user_handle_t parent )
{
    for (int depth = 0; wnd && wnd->parent && depth < 256; depth++)
    {
        if (wnd->parent == parent) return 1;
        wnd = find_window( wnd->parent );
    }
    return 0;
}

/* A window has moved, everything below it goes along: here and at the server (windows of other programs only there; they hear of it by their count). */
static unsigned int offset_descendant_window_rects( user_handle_t parent, int dx, int dy )
{
    const window_data_t *top = find_window( parent );
    uint32_t status = STATUS_SUCCESS;
    UINT log = 1, raw = 1;
    int exact;

    if (!parent || (!dx && !dy)) return STATUS_SUCCESS;
    if (!server_counts())
    {
        if (win32srv_window_rects_offset_descendants( (uint32_t)parent, dx, dy, &status ) < 0) return STATUS_NOT_IMPLEMENTED;
        return status != STATUS_SUCCESS ? status : refresh_server_descendant_window_caches( parent );
    }
    if (win32srv_window_rects_offset_descendants_noreply( (uint32_t)parent, dx, dy ) < 0) return STATUS_NOT_IMPLEMENTED;
    if (!top || !top->has_children) return STATUS_SUCCESS;

    /* of a window that is shown enlarged the server moves whole pixels of the screen: the windows below are told where they are when that is not
     * the same (every step would add to the difference) */
    exact = !dpiw_scale( parent, &log, &raw ) || (!((long long)dx * raw % log) && !((long long)dy * raw % log));
    for (unsigned int i = 0; i < windows_high_water; i++)
    {
        window_data_t *child = &windows[i];
        int known;

        if (!child->active || !child->handle || !window_is_below( child, parent )) continue;
        if (!(known = window_place_known( child )) && (child->srv_known & SRV_PLACE))
        {
            /* somebody else has moved it, too */
            wsr_window_rects_info_t rects;
            unsigned int news;
            int counted = window_news( child->handle, WSR_WINDOW_NEWS_PLACE, &news );

            if (win32srv_window_rects_get( child->handle, &rects, &status ) < 0) return STATUS_NOT_IMPLEMENTED;
            if (status != STATUS_SUCCESS || !rects.present) continue;
            apply_server_window_rects( child, &rects );
            if (counted) window_place_note( child, news );
        }
        else
        {
            offset_rect( &child->window_rect, dx, dy );
            offset_rect( &child->client_rect, dx, dy );
            offset_rect( &child->visible_rect, dx, dy );
            offset_rect( &child->surface_rect, dx, dy );
            if (known && exact) window_place_note( child, child->srv_place_news );
            else sync_server_window_rects( "offset", child );
        }
        offset_window_update_rects( child, dx, dy );
    }
    return STATUS_SUCCESS;
}

/* The program paints the window now: what the server has taken off its list goes off ours.  marked: painting it paints over other windows, they are to
 * be painted again. */
static unsigned int validate_update_target_after_reply( window_data_t *target,
                                                        unsigned int reply_flags, int marked )
{
    int painted = !!(reply_flags & (UPDATE_PAINT | UPDATE_INTERNALPAINT));

    if (target && window_paint_known( target ))
    {
        unsigned int bits = painted ? 0 : target->srv_paint;

        if (reply_flags & UPDATE_NONCLIENT) bits &= ~PAINT_FRAME;
        if (reply_flags & UPDATE_ERASE) bits &= ~PAINT_ERASE;
        target->needs_update  = !!(bits & (PAINT_ALL | PAINT_PART));
        target->needs_ncpaint = !!(bits & PAINT_FRAME);
        target->needs_erase   = !!(bits & PAINT_ERASE);
        if (!(bits & PAINT_PART)) clear_window_update_rects( target );
        window_paint_note( target, target->srv_paint_news );
    }
    else if (target && !refresh_server_window_paint( target ))
    {
        if (painted) {
            target->needs_update  = 0;
            target->needs_ncpaint = 0;
            target->needs_erase   = 0;
            clear_window_update_rects( target );
        } else {
            if (reply_flags & UPDATE_NONCLIENT) target->needs_ncpaint = 0;
            if (reply_flags & UPDATE_ERASE)     target->needs_erase   = 0;
        }
    }
    return STATUS_SUCCESS;
}

static int try_server_update_region( struct __server_request_info *info,
                                     user_handle_t window,
                                     user_handle_t from_child,
                                     unsigned int flags,
                                     data_size_t max_reply,
                                     unsigned int *out_status )
{
    enum { max_server_rects = WSR_REPLY_DATA_SIZE / sizeof(wsr_rect_t) };
    wsr_window_update_region_info_t server_update;
    wsr_rect_t server_rects[max_server_rects];
    uint32_t status = WSR_STATUS_FAILED;
    uint32_t rect_capacity = max_reply / sizeof(struct rectangle);
    uint32_t copy_count;
    data_size_t copy_size;
    struct get_update_region_reply reply_data;
    window_data_t *target;

    if (out_status) *out_status = WSR_STATUS_FAILED;
    if (rect_capacity > max_server_rects)
        rect_capacity = max_server_rects;
    memset( server_rects, 0, sizeof(server_rects) );
    if (win32srv_window_update_region( (uint32_t)window, (uint32_t)from_child,
                                       flags, server_rects, rect_capacity,
                                       &server_update, &status ) < 0)
    {
        DbgPrint("[SHIM] get_update_region server-unavailable hwnd=%x from=%x flags=0x%x\n",
                 (unsigned)window, (unsigned)from_child, flags);
        if (out_status) *out_status = STATUS_NOT_IMPLEMENTED;
        return -1;
    }
    memset( &reply_data, 0, sizeof(reply_data) );
    reply_data.child = (user_handle_t)server_update.child;
    reply_data.flags = server_update.flags;
    reply_data.total_size = server_update.total_size;
    memcpy( &info->u.reply.get_update_region_reply, &reply_data, sizeof(reply_data) );

    copy_count = server_update.rect_copied;
    if (copy_count > rect_capacity) copy_count = rect_capacity;
    if (copy_count > max_server_rects) copy_count = max_server_rects;
    copy_size = copy_count * sizeof(struct rectangle);
    if (copy_size > max_reply) copy_size = max_reply - (max_reply % sizeof(struct rectangle));
    if (copy_size && info->reply_data)
        memcpy( info->reply_data, server_rects, copy_size );
    else
        copy_size = 0;
    info->u.reply.reply_header.reply_size = copy_size;

    if (status == WSR_STATUS_SUCCESS && !(flags & UPDATE_NOREGION))
    {
        target = find_window( (user_handle_t)server_update.child );
        {
            unsigned int validate_status =
                validate_update_target_after_reply( target, server_update.flags, server_update.marked_others );
            if (validate_status != STATUS_SUCCESS)
            {
                if (out_status) *out_status = validate_status;
                return 1;
            }
        }
    }

    if (out_status) *out_status = status;
    return 1;
}

static int try_server_visible_region( struct __server_request_info *info,
                                      user_handle_t window,
                                      unsigned int flags,
                                      data_size_t max_reply,
                                      unsigned int *out_status )
{
    enum { max_server_rects = WSR_REPLY_DATA_SIZE / sizeof(wsr_rect_t) };
    wsr_window_visible_region_info_t server_visible;
    wsr_rect_t server_rects[max_server_rects];
    uint32_t status = WSR_STATUS_FAILED;
    uint32_t rect_capacity = max_reply / sizeof(struct rectangle);
    uint32_t copy_count;
    data_size_t copy_size;
    struct get_visible_region_reply reply_data;

    if (out_status) *out_status = WSR_STATUS_FAILED;
    /* The caller's buffer may hold more rectangles than one WIN32SRV reply: fetch them in pieces
     * (rect_start).  Capping the request at one reply made win32u's retry loop endless - the server
     * answered BUFFER_OVERFLOW with a total that never fitted, and the program hung inside BeginPaint
     * (a 4K form with ~200 child controls, 2026-12-20). */
    {
        uint32_t got = 0, piece_status = WSR_STATUS_FAILED, total_rects;
        for (;;) {
            uint32_t want = rect_capacity - got, copied;
            if (want > max_server_rects) want = max_server_rects;
            memset( server_rects, 0, sizeof(server_rects) );
            if (win32srv_window_visible_region( (uint32_t)window, flags, got,
                                                server_rects, want,
                                                &server_visible, &piece_status ) < 0)
            {
                DbgPrint("[SHIM] get_visible_region server-unavailable hwnd=%x flags=0x%x\n",
                         (unsigned)window, flags);
                if (out_status) *out_status = STATUS_NOT_IMPLEMENTED;
                return -1;
            }
            copied = server_visible.rect_copied;
            if (copied > want) copied = want;
            if (copied && info->reply_data)
                memcpy( (char *)info->reply_data + got * sizeof(struct rectangle), server_rects,
                        copied * sizeof(struct rectangle) );
            got += copied;
            total_rects = server_visible.total_size / (uint32_t)sizeof(struct rectangle);
            if (piece_status != WSR_STATUS_BUFFER_OVERFLOW || !copied || got >= rect_capacity ||
                got >= total_rects)
                break;
        }
        status = (got < total_rects) ? WSR_STATUS_BUFFER_OVERFLOW : piece_status;
        if (status == WSR_STATUS_BUFFER_OVERFLOW && got >= total_rects) status = WSR_STATUS_SUCCESS;
        server_visible.rect_copied = got;
        rect_capacity = got;           /* what was copied, for the code below */
    }

    memset( &reply_data, 0, sizeof(reply_data) );
    reply_data.top_win = (user_handle_t)server_visible.top_win;
    reply_data.top_rect.left = server_visible.top_rect.left;
    reply_data.top_rect.top = server_visible.top_rect.top;
    reply_data.top_rect.right = server_visible.top_rect.right;
    reply_data.top_rect.bottom = server_visible.top_rect.bottom;
    reply_data.win_rect.left = server_visible.win_rect.left;
    reply_data.win_rect.top = server_visible.win_rect.top;
    reply_data.win_rect.right = server_visible.win_rect.right;
    reply_data.win_rect.bottom = server_visible.win_rect.bottom;
    reply_data.paint_flags = server_visible.paint_flags;
    reply_data.total_size = server_visible.total_size;
    memcpy( &info->u.reply.get_visible_region_reply, &reply_data,
            sizeof(reply_data) );

    /* the pieces are in info->reply_data already */
    copy_count = server_visible.rect_copied;
    copy_size = copy_count * sizeof(struct rectangle);
    if (copy_size > max_reply)
        copy_size = max_reply - (max_reply % sizeof(struct rectangle));
    if (!info->reply_data)
        copy_size = 0;
    info->u.reply.reply_header.reply_size = copy_size;

    if (out_status) *out_status = status;
    return 1;
}

/* ========================================================================
 * Class management
 * ======================================================================== */

static __attribute__((noinline)) class_data_t *find_class_by_atom( atom_t atom )
{
    for (int i = 0; i < classes_capacity; i++) {
        if (classes[i].active && classes[i].atom == atom)
            return &classes[i];
    }
    return NULL;
}

static class_data_t *find_class_by_name( const WCHAR *name, data_size_t name_len )
{
    data_size_t wlen = name_len / sizeof(WCHAR);
    for (int i = 0; i < classes_capacity; i++) {
        if (!classes[i].active) continue;
        data_size_t clen = classes[i].name_len / sizeof(WCHAR);
        if (clen != wlen) continue;
        int match = 1;
        for (data_size_t j = 0; j < wlen; j++) {
            WCHAR a = classes[i].name[j];
            WCHAR b = name[j];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) { match = 0; break; }
        }
        if (match) return &classes[i];
    }
    return NULL;
}

/* one of ours by the name programs know it by, whatever version it is */
static class_data_t *find_class_by_base_name( const WCHAR *name, data_size_t name_len )
{
    data_size_t wlen = trim_wchar_name_len( name, name_len ) / sizeof(WCHAR);

    for (int i = 0; i < classes_capacity; i++)
    {
        data_size_t clen, skip, j;

        if (!classes[i].active) continue;
        clen = trim_wchar_name_len( classes[i].name, classes[i].name_len ) / sizeof(WCHAR);
        skip = classes[i].name_offset < clen ? classes[i].name_offset : 0;
        if (clen - skip != wlen) continue;
        for (j = 0; j < wlen; j++)
        {
            WCHAR a = classes[i].name[skip + j], b = name[j];
            if (a >= 'A' && a <= 'Z') a += 32;
            if (b >= 'A' && b <= 'Z') b += 32;
            if (a != b) break;
        }
        if (j == wlen) return &classes[i];
    }
    return NULL;
}

static int class_name_is_ascii( const class_data_t *cls, const char *name )
{
    data_size_t name_len;
    data_size_t wlen;
    data_size_t alen = 0;

    if (!cls || !name) return 0;

    name_len = trim_wchar_name_len( cls->name, cls->name_len );
    wlen = name_len / sizeof(WCHAR);
    while (name[alen]) alen++;
    if (wlen != alen) return 0;

    for (data_size_t i = 0; i < wlen; i++)
    {
        WCHAR a = cls->name[i];
        char b = name[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != (WCHAR)b) return 0;
    }

    return 1;
}

static const char *window_class_debug_name( const window_data_t *wnd, char *buf, size_t size )
{
    class_data_t *cls;
    data_size_t name_len, chars, i;

    if (!buf || !size) return "";
    buf[0] = 0;
    if (!wnd) return "(null)";

    cls = find_class_by_atom( wnd->atom );
    if (!cls) return "(no-class)";

    name_len = trim_wchar_name_len( cls->name, cls->name_len );
    chars = name_len / sizeof(WCHAR);
    if (chars >= size) chars = size - 1;

    for (i = 0; i < chars; i++)
    {
        WCHAR ch = cls->name[i];
        buf[i] = (ch >= 32 && ch < 127) ? (char)ch : '?';
    }
    buf[chars] = 0;
    return buf;
}

static int window_class_is_ascii( const window_data_t *wnd, const char *name )
{
    if (!wnd) return 0;
    return class_name_is_ascii( find_class_by_atom( wnd->atom ), name );
}

static int window_is_combo_lbox( const window_data_t *wnd )
{
    return window_class_is_ascii( wnd, "ComboLBox" );
}

/* the list of a drop-down combo box is placed in screen coordinates; the one of a "simple" combo box (CBS_SIMPLE,
 * always visible) is an ordinary child inside it */
static int window_is_dropdown_list( const window_data_t *wnd, const window_data_t *parent )
{
    (void)parent;
    return window_is_combo_lbox( wnd ) && (wnd->ex_style & WS_EX_TOOLWINDOW);
}

static int window_is_combo_box( const window_data_t *wnd )
{
    return window_class_is_ascii( wnd, "ComboBox" ) ||
           window_class_is_ascii( wnd, "ComboBoxEx32" );
}

static int window_is_combo_related( const window_data_t *wnd )
{
    window_data_t *parent;

    if (!wnd) return 0;
    if (window_is_combo_lbox( wnd ) || window_is_combo_box( wnd )) return 1;

    parent = find_window( wnd->parent );
    return parent && (window_is_combo_lbox( parent ) || window_is_combo_box( parent ));
}

static int handle_is_combo_related( user_handle_t handle )
{
    return window_is_combo_related( find_window( handle ) );
}

static int window_is_dialog_probe( const window_data_t *wnd )
{
    if (!wnd) return 0;
    if (wnd->style & WS_CHILD) return 0;
    if (!(wnd->style & WS_POPUP)) return 0;
    if (!(wnd->style & (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU))) return 0;
    if (wnd->ex_style & WS_EX_APPWINDOW) return 0;
    return 1;
}

static void dialog_log_rects( const char *tag, const window_data_t *wnd,
                              const struct rectangle *req_window,
                              const struct rectangle *req_client,
                              unsigned int swp )
{
    char cls_name[64];

    if (!window_is_dialog_probe( wnd )) return;
    WINE_DIALOG_LOGF("%s hwnd=%x class=%s parent=%x owner=%x style=0x%x ex=0x%x swp=0x%x old_win=(%d,%d)-(%d,%d) old_client=(%d,%d)-(%d,%d) req_win=(%d,%d)-(%d,%d) req_client=(%d,%d)-(%d,%d)",
                     tag ? tag : "rects",
                     (unsigned)wnd->handle,
                     window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                     (unsigned)wnd->parent,
                     (unsigned)wnd->owner,
                     wnd->style, wnd->ex_style, swp,
                     wnd->window_rect.left, wnd->window_rect.top,
                     wnd->window_rect.right, wnd->window_rect.bottom,
                     wnd->client_rect.left, wnd->client_rect.top,
                     wnd->client_rect.right, wnd->client_rect.bottom,
                     req_window ? req_window->left : 0,
                     req_window ? req_window->top : 0,
                     req_window ? req_window->right : 0,
                     req_window ? req_window->bottom : 0,
                     req_client ? req_client->left : 0,
                     req_client ? req_client->top : 0,
                     req_client ? req_client->right : 0,
                     req_client ? req_client->bottom : 0);
}

static unsigned int query_server_class_cache( atom_t atom, mod_handle_t instance,
                                              const void *name, data_size_t name_len,
                                              class_data_t **out_cls,
                                              wsr_class_info_t *out_info );

/* ========================================================================
 * Request handlers
 * ======================================================================== */

static unsigned int handle_create_window( struct __server_request_info *info )
{
    struct create_window_request *req = &info->u.req.create_window_request;
    struct create_window_reply *reply = &info->u.reply.create_window_reply;

    /* CRITICAL: Read ALL request fields into locals BEFORE writing reply fields.
     * req and reply share the same union memory with different header sizes
     * (request_header=12B, reply_header=8B), so reply->extra overlaps req->atom.
     * Writing reply fields destroys request data! */
    user_handle_t req_parent = req->parent;
    user_handle_t req_owner = req->owner;
    atom_t req_atom = req->atom;
    client_ptr_t req_class_instance = req->class_instance;
    client_ptr_t req_instance = req->instance;
    unsigned int req_dpi_context = req->dpi_context;
    unsigned int req_style = req->style;
    unsigned int req_ex_style = req->ex_style;
    class_data_t *cls_v = NULL;
    class_data_t *cls = NULL;
    unsigned int create_status;
    window_data_t *wnd = alloc_window();
    user_handle_t handle = 0;
    if (!wnd) return 0xC000009A; /* STATUS_INSUFFICIENT_RESOURCES */

    window_set_parent( wnd, req_parent );
    wnd->owner = req_owner;
    wnd->atom = req_atom;
    wnd->owner_tid = current_thread_id();
    if ((req_style & WS_VISIBLE) && !server_paints())
    {
        wnd->needs_update = 1;  /* entire window needs painting initially */
        wnd->needs_erase = 1;
        wnd->needs_ncpaint = 1;
    }
    if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        char buf[128];
        snprintf(buf, sizeof(buf), "[SRV-WND] create handle=%x parent=%x atom=%x style=%x\n",
                 (unsigned)handle, (unsigned)req_parent, (unsigned)req_atom, req_style);
        myos_print(buf);
    }
    wnd->instance = req_class_instance;
    wnd->style = req_style;
    wnd->ex_style = req_ex_style;
    wnd->dpi_context = req_dpi_context ? req_dpi_context : default_dpi_context;
    wnd->is_unicode = 1;
#if MYOS_WINE_INPUT_HANG_DEBUG
    input_diag_log_window_owner( "create-window", wnd );
#endif
    /* If no parent specified and desktop exists, parent to desktop */
    if (!wnd->parent && desktop_window)
        wnd->parent = desktop_window;

    /* Resolve the class before WINDOW_CREATE so the server receives the final
     * ClassAtom and optional shared-class locator as part of the initial state. */
    if (req_atom) {
        cls_v = find_class_by_atom( req_atom );
        if (!cls_v)
            query_server_class_cache( req_atom, req_class_instance, NULL, 0,
                                      &cls_v, NULL );
    } else if (info->data_count > 0 && info->data[0].size > 0) {
        cls_v = find_class_by_name( (const WCHAR *)info->data[0].ptr, info->data[0].size );
        if (!cls_v)
            query_server_class_cache( 0, req_class_instance,
                                      info->data[0].ptr, info->data[0].size,
                                      &cls_v, NULL );
    }
    cls = cls_v;
    /* Classes are per module: two modules of one process may register the same
     * name (a program and its DLL both built with the Lazarus LCL register
     * "Window" - PeaZip + dragdropfilesdll.dll).  wineserver's find_class()
     * takes the class of the creating module; the first class of that name
     * gave the program's windows the DLL's window procedure, and the two
     * procedures called each other until the stack was used up. */
    if (cls && req_class_instance && cls->instance != req_class_instance) {
        for (int ci = 0; ci < classes_capacity; ci++) {
            if (!classes[ci].active || classes[ci].instance != req_class_instance) continue;
            if (classes[ci].atom == cls->atom ||
                (cls->name_len && find_class_by_name( classes[ci].name, classes[ci].name_len ) == cls &&
                 classes[ci].name_len == cls->name_len)) {
                cls = &classes[ci];
                break;
            }
        }
    }
    if (cls) {
        wnd->extra_bytes = cls->win_extra;
        wnd->class_ptr = cls->client_ptr;
        wnd->atom = cls->atom;
    }

    if (wnd->parent && wnd->parent != desktop_window &&
        ((req_style & (WS_CHILD | WS_POPUP)) != WS_CHILD) &&
        !find_window( wnd->parent ))
    {
        user_handle_t native_desktop = ensure_desktop_window_handle();

        if (native_desktop)
            wnd->parent = native_desktop;
    }

    int entry_published = 0;

    create_status = sync_server_window_create( "create_window", wnd, 0,
                                               current_process_id(),
                                               1,
                                               &entry_published );
    handle = wnd->handle;
    if (create_status != STATUS_SUCCESS)
    {
        shim_fail_log("[SHIM] create_window server-create-failed hwnd=%x status=0x%x\n",
                 (unsigned)handle, create_status);
        discard_local_window_after_create_failure( wnd, handle );
        return create_status;
    }
    if (!entry_published)
    {
        uint32_t destroy_status;

        shim_fail_log("[SHIM] create_window session-publish-missing hwnd=%x\n",
                 (unsigned)handle);
        if (handle)
            (void)win32srv_window_destroy( handle,
                                           WSR_WINDOW_DESTROY_SESSION_ENTRY,
                                           NULL, &destroy_status );
        discard_local_window_after_create_failure( wnd, handle );
        return STATUS_INVALID_HANDLE;
    }

    reply->handle = handle;
    reply->parent = wnd->parent;
    reply->owner = wnd->owner;
    reply->extra = cls ? cls->win_extra : 0;
    reply->class_ptr = cls ? cls->client_ptr : 0;
    if (cls) {
        if (wnd->shared_obj_idx >= 0 && cls->shared_obj_idx >= 0)
        {
            shared_object_t *sobj = get_shared_object( wnd->shared_obj_idx );
            if (sobj)
            {
                shared_obj_begin_write( sobj );
                sobj->shm.window.class = make_locator( cls->shared_obj_idx );
                shared_obj_end_write( sobj );
            }
        }
        if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
            char buf[128];
            snprintf(buf, sizeof(buf), "[SRV-WND] resolved class atom=%x ptr=0x%llx extra=%d\n",
                     (unsigned)cls->atom, (unsigned long long)cls->client_ptr, cls->win_extra);
            myos_print(buf);
        }
    }

    if (window_is_combo_related( wnd ))
    {
        char cls_name[64];
        char parent_cls_name[64];
        window_data_t *parent_wnd = find_window( wnd->parent );
        WINE_COMBO_LOGF("create hwnd=%x class=%s parent=%x parent_class=%s owner=%x style=0x%x ex=0x%x atom=%x class_ptr=0x%llx extra=%d",
                        (unsigned)handle,
                        window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                        (unsigned)wnd->parent,
                        window_class_debug_name( parent_wnd, parent_cls_name, sizeof(parent_cls_name) ),
                        (unsigned)wnd->owner,
                        wnd->style,
                        wnd->ex_style,
                        (unsigned)wnd->atom,
                        (unsigned long long)wnd->class_ptr,
                        wnd->extra_bytes);
    }
    if (window_is_dialog_probe( wnd ))
    {
        char cls_name[64];
        char parent_cls_name[64];
        window_data_t *parent_wnd = find_window( wnd->parent );
        WINE_DIALOG_LOGF("create hwnd=%x class=%s parent=%x parent_class=%s owner=%x style=0x%x ex=0x%x atom=%x extra=%d tid=%u pid=%u",
                         (unsigned)handle,
                         window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                         (unsigned)wnd->parent,
                         window_class_debug_name( parent_wnd, parent_cls_name, sizeof(parent_cls_name) ),
                         (unsigned)wnd->owner,
                         wnd->style, wnd->ex_style,
                         (unsigned)wnd->atom,
                         wnd->extra_bytes,
                         (unsigned)wnd->owner_tid,
                         (unsigned)current_process_id());
    }

    if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        char buf[192];
        snprintf(buf, sizeof(buf),
                 "[SRV-WND] reply atom=%x handle=%x extra=%d class_ptr=0x%llx wnd_class_ptr=0x%llx\n",
                 (unsigned)req_atom, (unsigned)handle, reply->extra,
                 (unsigned long long)reply->class_ptr,
                 (unsigned long long)wnd->class_ptr);
        myos_print(buf);
    }

    return 0; /* STATUS_SUCCESS */
}

static void sync_local_window_tree_caches_for_thread_destroy(void)
{
    for (unsigned int i = 0; i < windows_high_water; i++)
    {
        window_data_t *wnd = &windows[i];
        wsr_window_meta_info_t meta;
        uint32_t status;

        if (!wnd->active || !wnd->handle)
            continue;
        if (wnd->handle == desktop_window || wnd->handle == message_window)
            continue;

        if (!(wnd->srv_known & SRV_PARENT) || wnd->srv_parent != wnd->parent || wnd->srv_tid != wnd->owner_tid)
        {
            if (win32srv_window_meta_set( wnd->handle, wnd->parent, 0,
                                          (uint32_t)wnd->owner_tid,
                                          WSR_WINDOW_META_PARENT |
                                          WSR_WINDOW_META_OWNER_TID,
                                          &meta, &status ) < 0)
                status = STATUS_NOT_IMPLEMENTED;
        }
        (void)sync_server_window_rects( "thread_destroy_cache", wnd );
        if (wnd->owner && !server_counts())
            (void)win32srv_window_meta_set( wnd->handle, 0, wnd->owner, 0,
                                            WSR_WINDOW_META_OWNER,
                                            &meta, &status );
    }
}

static unsigned int handle_destroy_window( struct __server_request_info *info )
{
    struct destroy_window_request *req = &info->u.req.destroy_window_request;
    window_data_t *wnd = find_window( req->handle );
    thread_id_t current_tid = current_thread_id();
    uint32_t server_destroy_flags = WSR_WINDOW_DESTROY_SESSION_ENTRY;
    uint32_t destroy_status = WSR_STATUS_FAILED;

    if (destroy_cleanup_running())
        server_destroy_flags |= WSR_WINDOW_DESTROY_DEFER_PARENT_PAINT;

    if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        char buf[64];
        snprintf(buf, sizeof(buf), "[SRV-WND] destroy handle=%x\n", (unsigned)req->handle);
        myos_print(buf);
    }

    if (!req->handle)
    {
        unsigned int first_error = 0;
        unsigned int destroyed = 0;
        uint32_t server_removed = 0;

        sync_local_window_tree_caches_for_thread_destroy();

        destroy_cleanup_enter();
        for (unsigned int i = windows_high_water; i > 0; i--)
        {
            struct __server_request_info child_info;
            window_data_t *thread_wnd = &windows[i - 1];
            unsigned int status;

            if (!thread_wnd->active || !thread_wnd->handle)
                continue;
            if (thread_wnd->handle == desktop_window ||
                thread_wnd->handle == message_window)
                continue;
            if (thread_wnd->owner_tid && thread_wnd->owner_tid != current_tid)
                continue;

            memset( &child_info, 0, sizeof(child_info) );
            child_info.u.req.destroy_window_request.handle = thread_wnd->handle;
            status = handle_destroy_window( &child_info );
            if (status)
            {
                if (!first_error) first_error = status;
            }
            else destroyed++;
        }
        destroy_cleanup_leave();

        if (win32srv_window_destroy_thread( (uint32_t)current_tid,
                                            WSR_WINDOW_DESTROY_SESSION_ENTRY |
                                            WSR_WINDOW_DESTROY_DEFER_PARENT_PAINT,
                                            (uint32_t)desktop_window,
                                            (uint32_t)message_window,
                                            &server_removed,
                                            &destroy_status ) < 0)
        {
            if (!first_error) first_error = STATUS_NOT_IMPLEMENTED;
        }
        else if (destroy_status != STATUS_SUCCESS &&
                 destroy_status != STATUS_INVALID_HANDLE)
        {
            if (!first_error) first_error = destroy_status;
        }
        else destroyed += server_removed;

        if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
            char buf[96];
            snprintf(buf, sizeof(buf),
                     "[SRV-WND] destroy thread tid=%u destroyed=%u status=%x\n",
                     (unsigned)current_tid, destroyed, first_error);
            myos_print(buf);
        }
        return first_error;
    }

    if ((desktop_window && req->handle == desktop_window) ||
        (message_window && req->handle == message_window))
        return STATUS_ACCESS_DENIED;

    if (!wnd)
    {
        struct user_entry entry;
        wsr_window_meta_info_t meta;
        int has_entry = session_window_entry( req->handle, &entry );
        int has_meta = server_window_meta_present( req->handle, &meta );

        if (!has_entry && !has_meta)
        {
            if (local_user_handle_slot_matches( req->handle,
                                                USER_HANDLE_WINDOW ))
                clear_user_handle_slot( req->handle );
            return 0xC0000008; /* STATUS_INVALID_HANDLE */
        }
        if ((has_entry && entry.pid && entry.pid != current_process_id()) ||
            (has_entry && entry.tid && entry.tid != current_tid) ||
            (has_meta && meta.owner_tid && meta.owner_tid != current_tid))
            return 0xC0000008; /* STATUS_INVALID_HANDLE */

        if (win32srv_window_destroy( req->handle,
                                     server_destroy_flags,
                                     NULL, &destroy_status ) < 0 ||
            destroy_status != STATUS_SUCCESS)
        {
            DbgPrint("[SHIM] destroy_window server-only-destroy-failed hwnd=%x status=0x%x\n",
                     (unsigned)req->handle, (unsigned)destroy_status);
            return destroy_status ? destroy_status : STATUS_NOT_IMPLEMENTED;
        }

        purge_window_messages( req->handle );
        clear_user_handle_slot( req->handle );
        return 0;
    }

    if (win32srv_window_destroy( req->handle,
                                 server_destroy_flags,
                                 NULL, &destroy_status ) < 0 ||
        (destroy_status != STATUS_SUCCESS &&
         destroy_status != STATUS_INVALID_HANDLE))
    {
        DbgPrint("[SHIM] destroy_window server-destroy-failed hwnd=%x status=0x%x\n",
                 (unsigned)req->handle, (unsigned)destroy_status);
        return destroy_status ? destroy_status : STATUS_NOT_IMPLEMENTED;
    }
    /* Server has removed authoritative per-HWND state and invalidated the
     * session user entry; the remaining work below only clears local caches. */

    purge_window_messages( req->handle );
    clear_user_handle_slot( req->handle );
    free_window_slot( wnd, req->handle );

    return 0;
}


/* ---- temporary diagnostics for the WWTEST P19 cross-thread send stall ---- */
#ifndef MYOS_SENDTRACE
#define MYOS_SENDTRACE 0
#endif
#if MYOS_SENDTRACE
static int sendtrace_enabled(void)
{
    static int state;   /* 0 unknown, 1 on, -1 off */
    if (!state)
    {
        const UNICODE_STRING *img = NtCurrentTeb()->Peb && NtCurrentTeb()->Peb->ProcessParameters ?
                                    &NtCurrentTeb()->Peb->ProcessParameters->ImagePathName : NULL;
        if (!img || !img->Buffer) return 0;   /* too early: decide later */
        state = -1;
        if (img && img->Buffer)
        {
            unsigned int n = img->Length / sizeof(WCHAR), i;
            for (i = 0; i + 6 <= n; i++)
                if ((img->Buffer[i] | 0x20) == 'w' && (img->Buffer[i + 1] | 0x20) == 'w' &&
                    (img->Buffer[i + 2] | 0x20) == 't' && (img->Buffer[i + 3] | 0x20) == 'e' &&
                    (img->Buffer[i + 4] | 0x20) == 's' && (img->Buffer[i + 5] | 0x20) == 't') { state = 1; break; }
        }
    }
    return state == 1;
}
#endif
static void cleanup_dead_thread_windows(void)
{
    static volatile thread_id_t in_cleanup;         /* the thread that is at it; one that ended in the middle keeps nobody away */
    static volatile unsigned int ended_seen;
    thread_id_t current_tid = current_thread_id(), was = in_cleanup;
    unsigned int ended = myos_tasks_ended();

    if (ended == ended_seen && ended) return;       /* nobody has ended since the last time (this is asked with every message) */
    if (was && (was == current_tid || myos_task_alive( (uint32_t)was ))) return;
    if (!__sync_bool_compare_and_swap( &in_cleanup, was, current_tid )) return;
    destroy_cleanup_enter();
    for (unsigned int i = windows_high_water; i > 0; i--)
    {
        struct __server_request_info destroy_info;
        window_data_t *wnd = &windows[i - 1];

        if (!wnd->active || !wnd->handle) continue;
        if (wnd->handle == desktop_window || wnd->handle == message_window)
            continue;
        if (!wnd->owner_tid || wnd->owner_tid == current_tid)
            continue;
        if (myos_task_alive((uint32_t)wnd->owner_tid))
            continue;

        memset( &destroy_info, 0, sizeof(destroy_info) );
        destroy_info.u.req.destroy_window_request.handle = wnd->handle;
        (void)handle_destroy_window( &destroy_info );
    }
    destroy_cleanup_leave();
    ended_seen = ended;
    in_cleanup = 0;
}

static unsigned int create_pseudo_desktop_window( const char *tag, int visible,
                                                  user_handle_t *handle )
{
    window_data_t *dw = alloc_window();
    int entry_published = 0;
    unsigned int create_status;
    user_handle_t h;

    if (!handle) return STATUS_INVALID_PARAMETER;
    *handle = 0;
    if (!dw) return STATUS_NO_MEMORY;

    dw->parent = 0;
    dw->owner = 0;
    dw->owner_tid = current_thread_id();
    dw->style = visible ? 0x96000000u : 0x86000000u;
    dw->window_rect.left = 0;
    dw->window_rect.top = 0;
    dw->window_rect.right = visible ? shim_screen_width() : 0;
    dw->window_rect.bottom = visible ? shim_screen_height() : 0;
    dw->client_rect = dw->window_rect;
    dw->visible_rect = dw->window_rect;
    dw->surface_rect = dw->window_rect;
    dw->dpi_context = default_dpi_context;

    create_status = sync_server_window_create( tag, dw, 0, 0, 1,
                                               &entry_published );
    h = dw->handle;
    if (create_status != STATUS_SUCCESS)
    {
        DbgPrint("[SHIM] %s server-create-failed hwnd=%x status=0x%x\n",
                 tag, (unsigned)h, create_status);
        discard_local_window_after_create_failure( dw, h );
        return create_status;
    }

    *handle = h;
    if (!entry_published)
    {
        uint32_t destroy_status;

        DbgPrint("[SHIM] %s session-publish-missing hwnd=%x\n",
                  tag, (unsigned)h);
        if (h)
            (void)win32srv_window_destroy( h,
                                           WSR_WINDOW_DESTROY_SESSION_ENTRY,
                                           NULL, &destroy_status );
        discard_local_window_after_create_failure( dw, h );
        *handle = 0;
        return STATUS_INVALID_HANDLE;
    }

    return STATUS_SUCCESS;
}

static unsigned int handle_get_desktop_window( struct __server_request_info *info )
{
    struct get_desktop_window_reply *reply = &info->u.reply.get_desktop_window_reply;
    unsigned int status = STATUS_SUCCESS;
    static volatile LONG root_lock;

    /* Create desktop window on first access.  A forced lookup must not replace
     * an already-published desktop root; callers can retry with force after an
     * explorer fallback, but existing top-level windows still belong to the
     * current desktop HWND.
     *
     * One thread at a time: several threads that need their first window at the same moment each
     * saw "no root yet" and each made a pair - windows ended up under roots that were thrown away
     * again (CreateWindow failed in some of 50 threads started together). */
    if (!desktop_window || !message_window)
    {
        while (InterlockedCompareExchange( &root_lock, 1, 0 )) NtYieldExecution();
        if (!desktop_window)
            status = create_pseudo_desktop_window( "desktop_window", 1, &desktop_window );
        if (status == STATUS_SUCCESS && !message_window)
            status = create_pseudo_desktop_window( "message_window", 0, &message_window );
        InterlockedExchange( &root_lock, 0 );
        if (status != STATUS_SUCCESS) return status;
    }

    reply->top_window = desktop_window;
    reply->msg_window = message_window;
    return 0;
}

static unsigned int resolve_null_parent_for_server_window( user_handle_t handle,
                                                           user_handle_t *parent )
{
    user_handle_t fallback;
    wsr_window_meta_info_t meta;
    unsigned int status;

    if (parent) *parent = 0;

    status = query_server_window_meta( handle, &meta );
    if (status != STATUS_SUCCESS && status != STATUS_ACCESS_DENIED)
        return status;

    fallback = ensure_desktop_window_handle();
    if (!fallback) return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_ACCESS_DENIED)
    {
        if (parent) *parent = fallback;
        return STATUS_SUCCESS;
    }

    if (meta.owner)
    {
        wsr_window_meta_info_t owner_meta;

        status = query_server_window_meta( (user_handle_t)meta.owner,
                                           &owner_meta );
        if (status == STATUS_SUCCESS && owner_meta.parent)
        {
            if (parent) *parent = (user_handle_t)owner_meta.parent;
            return STATUS_SUCCESS;
        }
        if (status == STATUS_NOT_IMPLEMENTED)
            return status;
        if (status == STATUS_ACCESS_DENIED)
            goto fallback_parent;
    }

    if (meta.parent)
    {
        uint32_t parents[WSR_REPLY_DATA_SIZE / sizeof(uint32_t)];
        wsr_window_parents_info_t parent_chain;
        unsigned int capacity = WSR_REPLY_DATA_SIZE / sizeof(uint32_t);

        memset( parents, 0, sizeof(parents) );
        memset( &parent_chain, 0, sizeof(parent_chain) );
        if (win32srv_window_parents_get( handle, parents, capacity,
                                         &parent_chain, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status == STATUS_NOT_IMPLEMENTED)
            return status;
        if (status == STATUS_SUCCESS && parent_chain.present &&
            parent_chain.copied)
        {
            if (parent)
                *parent = (user_handle_t)parents[parent_chain.copied - 1];
            return STATUS_SUCCESS;
        }
    }

fallback_parent:
    if (parent) *parent = fallback;
    return STATUS_SUCCESS;
}

static int server_window_is_visible_root( user_handle_t handle )
{
    wsr_window_meta_info_t meta;
    wsr_window_info_t info;
    uint32_t status;

    if (!handle) return 0;
    if (handle == desktop_window) return 1;
    if (query_server_window_meta( handle, &meta ) != STATUS_SUCCESS)
        return 0;
    if (meta.parent || meta.owner)
        return 0;
    if (win32srv_window_info_get( handle, &info, &status ) < 0 ||
        status != STATUS_SUCCESS || !info.present)
        return 0;
    return (info.style & WS_VISIBLE) != 0;
}

static user_handle_t canonical_client_parent( user_handle_t parent )
{
    if (parent && parent != desktop_window &&
        server_window_is_visible_root( parent ))
        return ensure_desktop_window_handle();
    return parent;
}

static unsigned int server_parent_chain_contains( user_handle_t start,
                                                  user_handle_t target,
                                                  int *contains )
{
    uint32_t parents[WSR_REPLY_DATA_SIZE / sizeof(uint32_t)];
    wsr_window_parents_info_t parent_chain;
    unsigned int capacity = WSR_REPLY_DATA_SIZE / sizeof(uint32_t);
    uint32_t status;

    if (contains) *contains = 0;
    if (!start) return STATUS_SUCCESS;
    if (start == target)
    {
        if (contains) *contains = 1;
        return STATUS_SUCCESS;
    }
    if (start == desktop_window) return STATUS_SUCCESS;

    memset( parents, 0, sizeof(parents) );
    memset( &parent_chain, 0, sizeof(parent_chain) );
    if (win32srv_window_parents_get( start, parents, capacity,
                                     &parent_chain, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!parent_chain.present) return STATUS_INVALID_HANDLE;

    for (unsigned int i = 0; i < parent_chain.copied; i++)
    {
        if ((user_handle_t)parents[i] == target)
        {
            if (contains) *contains = 1;
            return STATUS_SUCCESS;
        }
    }
    if (parent_chain.count > parent_chain.copied && contains)
        *contains = 1;
    return STATUS_SUCCESS;
}

static unsigned int handle_set_parent( struct __server_request_info *info )
{
    struct set_parent_request *req = &info->u.req.set_parent_request;
    struct set_parent_reply *reply = &info->u.reply.set_parent_reply;
    user_handle_t req_handle = req->handle;
    user_handle_t req_parent = req->parent;
    wsr_window_meta_info_t server_meta;
    uint32_t status;
    user_handle_t full_parent = req_parent;
    int paint_parents = server_window_visible_child_for_parent_paint( req_handle );
    int parent_chain_contains = 0;

    if (!full_parent)
    {
        status = resolve_null_parent_for_server_window( req_handle,
                                                        &full_parent );
        if (status != STATUS_SUCCESS) return status;
    }

    status = server_parent_chain_contains( full_parent, req_handle,
                                           &parent_chain_contains );
    if (status != STATUS_SUCCESS) return status;
    if (parent_chain_contains) return STATUS_INVALID_PARAMETER;

    if (paint_parents)
        mark_server_parent_chain_for_paint( req_handle );
    if (win32srv_window_meta_set( req_handle, full_parent, 0, 0,
                                  WSR_WINDOW_META_PARENT,
                                  &server_meta, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        reply->old_parent = (user_handle_t)server_meta.old_parent;
        reply->full_parent = (user_handle_t)server_meta.parent;
        if (!req_parent)
        {
            /* The window is about to go (destroy_window of win32u takes it out of its place first; SetParent always names one): nothing comes to the front.
             * Until December 2026 it was put on top of the desktop's windows, and what owned it came along: the window whose menu had just been closed
             * lay over the one the menu had opened (Chrome's incognito window). */
            window_data_t *wnd = find_window( req_handle );

            if (wnd) window_set_parent( wnd, reply->full_parent );
            return STATUS_SUCCESS;
        }
        status = sync_server_window_parent_zorder( req_handle,
                                                   reply->full_parent );
        if (status != STATUS_SUCCESS) return status;
        if (paint_parents)
            mark_server_parent_chain_for_paint( req_handle );
        return STATUS_SUCCESS;
    }

    DbgPrint("[SHIM] set_parent server-unavailable hwnd=%x\n",
             (unsigned)req_handle);
    reply->old_parent = 0;
    reply->full_parent = 0;

    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_window_owner( struct __server_request_info *info )
{
    struct set_window_owner_request *req = &info->u.req.set_window_owner_request;
    struct set_window_owner_reply *reply = &info->u.reply.set_window_owner_reply;
    window_data_t *wnd = find_window( req->handle );
    wsr_window_meta_info_t server_meta;
    uint32_t status;

    if (win32srv_window_meta_set( req->handle, 0, req->owner, 0,
                                  WSR_WINDOW_META_OWNER,
                                  &server_meta, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        reply->prev_owner = (user_handle_t)server_meta.old_owner;
        reply->full_owner = (user_handle_t)server_meta.owner;
        if (wnd)
        {
            wnd->owner = reply->full_owner;
            refresh_server_window_info_cache( wnd );
        }
        return STATUS_SUCCESS;
    }

    DbgPrint("[SHIM] set_window_owner server-unavailable hwnd=%x\n",
             (unsigned)req->handle);
    reply->prev_owner = 0;
    reply->full_owner = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static user_handle_t ensure_desktop_window_handle(void)
{
    struct __server_request_info info;

    if (desktop_window) return desktop_window;

    memset( &info, 0, sizeof(info) );
    if (handle_get_desktop_window( &info ) == STATUS_SUCCESS)
        return info.u.reply.get_desktop_window_reply.top_window;
    return desktop_window;
}

static unsigned int complete_direct_sent_reply( thread_id_t tid,
                                                uint64_t result )
{
    if (win32srv_send_result_set( (uint32_t)tid, MYOS_QS_SMRESULT,
                                  result ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    return STATUS_SUCCESS;
}

static unsigned int complete_optional_direct_sent_reply( thread_id_t tid,
                                                         uint64_t result,
                                                         int send_reply )
{
    if (!send_reply) return STATUS_SUCCESS;
    return complete_direct_sent_reply( tid, result );
}

static unsigned int handle_set_window_pos_server_only( struct __server_request_info *info );

static void sync_owned_popups_visibility_server( user_handle_t handle,
                                                 unsigned int swp )
{
    uint32_t matched;
    uint32_t paint_owner_tid;
    uint32_t status;

    if (!handle) return;
    if (swp & SWP_HIDEWINDOW)
        win32srv_window_show_owned_popups( (uint32_t)handle, 0,
                                           &matched, NULL, &status );
    else if (swp & SWP_SHOWWINDOW)
    {
        paint_owner_tid = 0;
        win32srv_window_show_owned_popups( (uint32_t)handle, 1,
                                           &matched, &paint_owner_tid,
                                           &status );
    }
}

static void clamp_client_rect_to_window( struct rectangle *client,
                                         const struct rectangle *window )
{
    if (client->left < window->left) client->left = window->left;
    if (client->top < window->top) client->top = window->top;
    if (client->right > window->right) client->right = window->right;
    if (client->bottom > window->bottom) client->bottom = window->bottom;
    if (client->right < client->left) client->right = client->left;
    if (client->bottom < client->top) client->bottom = client->top;
}

static unsigned int prepare_direct_set_window_pos_request(
    const packed_windowpos_msg_t *wp, user_handle_t req_win,
    struct __server_request_info *setpos_info )
{
    user_handle_t handle = req_win ? req_win : (user_handle_t)wp->hwnd;
    user_handle_t desktop = ensure_desktop_window_handle();
    wsr_window_meta_info_t meta;
    wsr_window_rects_info_t rects;
    wsr_window_rects_info_t parent_rects;
    struct rectangle window_rect;
    struct rectangle client_rect;
    int left_margin;
    int top_margin;
    int right_margin;
    int bottom_margin;
    int old_left;
    int old_top;
    int width;
    int height;
    uint32_t status;

    if (!wp || !setpos_info) return STATUS_INVALID_PARAMETER;
    if (!handle) return STATUS_INVALID_HANDLE;

    if (win32srv_window_meta_get( handle, &meta, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!meta.present) return STATUS_INVALID_HANDLE;

    memset( &rects, 0, sizeof(rects) );
    if (win32srv_window_rects_get( handle, &rects, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!rects.present) return STATUS_INVALID_HANDLE;

    rect_from_server( &window_rect, &rects.window_rect );
    rect_from_server( &client_rect, &rects.client_rect );

    if (meta.parent && meta.parent != desktop)
    {
        if (win32srv_window_rects_get( meta.parent, &parent_rects, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS) return status;
        if (!parent_rects.present) return STATUS_INVALID_HANDLE;

        offset_rect( &window_rect, -parent_rects.client_rect.left,
                     -parent_rects.client_rect.top );
        offset_rect( &client_rect, -parent_rects.client_rect.left,
                     -parent_rects.client_rect.top );
    }

    left_margin = client_rect.left - window_rect.left;
    top_margin = client_rect.top - window_rect.top;
    right_margin = window_rect.right - client_rect.right;
    bottom_margin = window_rect.bottom - client_rect.bottom;

    if (!(wp->flags & SWP_NOMOVE))
    {
        old_left = window_rect.left;
        old_top = window_rect.top;
        offset_rect( &window_rect, wp->x - old_left, wp->y - old_top );
        offset_rect( &client_rect, wp->x - old_left, wp->y - old_top );
    }

    if (!(wp->flags & SWP_NOSIZE))
    {
        width = wp->cx < 0 ? 0 : wp->cx;
        height = wp->cy < 0 ? 0 : wp->cy;
        window_rect.right = window_rect.left + width;
        window_rect.bottom = window_rect.top + height;
        client_rect.left = window_rect.left + left_margin;
        client_rect.top = window_rect.top + top_margin;
        client_rect.right = window_rect.right - right_margin;
        client_rect.bottom = window_rect.bottom - bottom_margin;
        clamp_client_rect_to_window( &client_rect, &window_rect );
    }

    memset( setpos_info, 0, sizeof(*setpos_info) );
    setpos_info->data_count = 0;
    setpos_info->reply_data = NULL;
    setpos_info->u.req.request_header.reply_size = 0;
    setpos_info->u.req.request_header.request_size = 0;
    setpos_info->u.req.set_window_pos_request.handle = handle;
    setpos_info->u.req.set_window_pos_request.previous =
        (user_handle_t)wp->hwndInsertAfter;
    setpos_info->u.req.set_window_pos_request.swp_flags =
        (unsigned short)wp->flags;
    setpos_info->u.req.set_window_pos_request.paint_flags = 0;
    setpos_info->u.req.set_window_pos_request.monitor_dpi = 0;
    setpos_info->u.req.set_window_pos_request.window = window_rect;
    setpos_info->u.req.set_window_pos_request.client = client_rect;
    return STATUS_SUCCESS;
}

static void mark_server_window_for_paint( user_handle_t handle )
{
    struct user_entry entry;
    wsr_window_meta_info_t meta;
    wsr_window_paint_info_t paint;
    wsr_window_paint_info_t paint_reply;
    uint32_t status;
    int has_session;

    has_session = session_window_entry( handle, &entry );
    memset( &meta, 0, sizeof(meta) );
    if (has_session)
    {
        meta.window = (uint32_t)handle;
        meta.owner_tid = entry.tid;
        meta.present = 1;
    }
    else if (query_server_window_meta( handle, &meta ) != STATUS_SUCCESS)
    {
        return;
    }

    if (win32srv_window_paint_get( handle, &paint, &status ) != 0 ||
        (status != STATUS_SUCCESS && !(has_session && status == STATUS_ACCESS_DENIED)))
        return;

    if (status == STATUS_ACCESS_DENIED || !paint.present)
    {
        memset( &paint, 0, sizeof(paint) );
        paint.window = (uint32_t)handle;
    }
    if (!paint.owner_tid && meta.owner_tid)
        paint.owner_tid = meta.owner_tid;
    paint.needs_update = 1;
    paint.needs_erase = 1;
    paint.needs_ncpaint = 1;
    win32srv_window_paint_set_rects( &paint, NULL, 0, &paint_reply, &status );
}

static void mark_server_window_update_for_paint( user_handle_t handle )
{
    struct user_entry entry;
    wsr_window_meta_info_t meta;
    wsr_window_paint_info_t paint;
    wsr_window_paint_info_t paint_reply;
    uint32_t status;
    int has_session;

    has_session = session_window_entry( handle, &entry );
    memset( &meta, 0, sizeof(meta) );
    if (has_session)
    {
        meta.window = (uint32_t)handle;
        meta.owner_tid = entry.tid;
        meta.present = 1;
    }
    else if (query_server_window_meta( handle, &meta ) != STATUS_SUCCESS)
    {
        return;
    }

    if (win32srv_window_paint_get( handle, &paint, &status ) != 0 ||
        (status != STATUS_SUCCESS && !(has_session && status == STATUS_ACCESS_DENIED)))
        return;

    if (status == STATUS_ACCESS_DENIED || !paint.present)
    {
        memset( &paint, 0, sizeof(paint) );
        paint.window = (uint32_t)handle;
    }
    if (!paint.owner_tid && meta.owner_tid)
        paint.owner_tid = meta.owner_tid;
    paint.needs_update = 1;
    paint.needs_erase = 1;
    win32srv_window_paint_set_rects( &paint, NULL, 0, &paint_reply, &status );
}

static int mark_server_parent_chain_for_paint( user_handle_t handle )
{
    enum { max_owner_tids = 128 };
    uint32_t owner_tids[max_owner_tids];
    wsr_window_paint_info_t paint;
    uint32_t status;

    memset( owner_tids, 0, sizeof(owner_tids) );
    if (win32srv_window_parent_paint_set( handle, 1, owner_tids, max_owner_tids,
                                          &paint, &status ) < 0 ||
        status != STATUS_SUCCESS)
        return 0;
    return paint.total != 0;
}

static unsigned int handle_direct_nc_activate( user_handle_t handle,
                                               lparam_t wparam,
                                               lparam_t lparam,
                                               thread_id_t sender_tid )
{
    wsr_window_info_t info;
    wsr_window_info_t reply;
    uint32_t status;

    memset( &info, 0, sizeof(info) );
    info.window = handle;
    if (wparam) info.style = WIN_NCACTIVATED;
    else info.ex_style = WIN_NCACTIVATED;

    if (win32srv_window_info_set( &info, WSR_WINDOW_INFO_INTERNAL_FLAGS_BITS,
                                  &reply, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS)
        return status;

    if (lparam != (lparam_t)-1)
        mark_server_window_for_paint( handle );

    return complete_direct_sent_reply( sender_tid, 1 );
}

static int mark_server_parent_chain_update_for_paint( user_handle_t handle )
{
    enum { max_owner_tids = 128 };
    uint32_t owner_tids[max_owner_tids];
    wsr_window_paint_info_t paint;
    uint32_t status;

    memset( owner_tids, 0, sizeof(owner_tids) );
    if (win32srv_window_parent_paint_set( handle, 0, owner_tids, max_owner_tids,
                                          &paint, &status ) < 0 ||
        status != STATUS_SUCCESS)
        return 0;
    return paint.total != 0;
}

static int server_window_visible_child_for_parent_paint( user_handle_t handle )
{
    wsr_window_info_t info;
    wsr_window_rects_info_t rects;
    uint32_t status;

    if (!handle || server_paints()) return 0;       /* (the server does it when the parent changes) */
    if (win32srv_window_info_get( handle, &info, &status ) < 0 ||
        status != STATUS_SUCCESS || !info.present)
        return 0;
    if (!(info.style & WS_VISIBLE) || !(info.style & WS_CHILD))
        return 0;
    if (win32srv_window_rects_get( handle, &rects, &status ) < 0 ||
        status != STATUS_SUCCESS || !rects.present)
        return 0;
    return server_wsr_rect_nonempty( &rects.window_rect );
}

static unsigned int handle_direct_set_style( user_handle_t handle,
                                             unsigned int set_bits,
                                             unsigned int clear_bits,
                                             thread_id_t sender_tid )
{
    wsr_window_info_t server_reply;
    window_data_t *wnd;
    uint32_t status;
    unsigned int old_style;
    unsigned int new_style;

    if (!handle) return STATUS_INVALID_HANDLE;

    if (win32srv_window_style_bits_set( handle, set_bits, clear_bits,
                                        &server_reply, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!server_reply.present) return STATUS_INVALID_HANDLE;

    old_style = (unsigned int)server_reply.old_value;
    new_style = server_reply.style;
    wnd = find_window( handle );
    if (wnd) apply_server_window_info( wnd, &server_reply );
    if ((old_style ^ new_style) & WS_VISIBLE)
    {
        if (new_style & WS_VISIBLE)
            mark_server_window_for_paint( handle );
        mark_server_parent_chain_for_paint( handle );
    }

    return complete_direct_sent_reply( sender_tid, old_style );
}

static unsigned int direct_show_set_internal_flags( user_handle_t handle,
                                                    unsigned int set_bits,
                                                    unsigned int clear_bits,
                                                    unsigned int *old_flags,
                                                    unsigned int *new_flags )
{
    wsr_window_info_t info;
    wsr_window_info_t server_reply;
    uint32_t status;

    if (old_flags) *old_flags = 0;
    if (new_flags) *new_flags = 0;

    memset( &info, 0, sizeof(info) );
    info.window = handle;
    info.style = set_bits;
    info.ex_style = clear_bits;
    if (win32srv_window_info_set( &info, WSR_WINDOW_INFO_INTERNAL_FLAGS_BITS,
                                  &server_reply, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!server_reply.present) return STATUS_INVALID_HANDLE;

    if (old_flags) *old_flags = (unsigned int)server_reply.old_value;
    if (new_flags) *new_flags = server_reply.internal_flags;
    return STATUS_SUCCESS;
}

static void sync_direct_show_window_placement( user_handle_t handle,
                                                unsigned int old_style,
                                                unsigned int style,
                                                unsigned int internal_flags )
{
    wsr_window_placement_info_t placement;
    wsr_window_rects_info_t rects;
    uint32_t status;

    if (win32srv_window_placement_get( handle, &placement, &status ) < 0)
        return;
    if (status != STATUS_SUCCESS || !placement.present)
        return;

    if (!(old_style & (WS_MINIMIZE | WS_MAXIMIZE)) &&
        (style & (WS_MINIMIZE | WS_MAXIMIZE)) &&
        win32srv_window_rects_get( handle, &rects, &status ) == 0 &&
        status == STATUS_SUCCESS && rects.present &&
        rects.window_rect.right > rects.window_rect.left &&
        rects.window_rect.bottom > rects.window_rect.top)
        placement.normal_rect = rects.window_rect;

    if (style & WS_MINIMIZE)
        placement.show_cmd = SW_SHOWMINIMIZED;
    else if (style & WS_MAXIMIZE)
        placement.show_cmd = SW_SHOWMAXIMIZED;
    else
        placement.show_cmd = SW_SHOWNORMAL;
    if (internal_flags & WIN_RESTORE_MAX)
        placement.flags |= WPF_RESTORETOMAXIMIZED;
    else
        placement.flags &= ~WPF_RESTORETOMAXIMIZED;
    (void)win32srv_window_placement_set( &placement, NULL, &status );
}

static int direct_show_rect_nonempty( const struct rectangle *rect )
{
    return rect && rect->right > rect->left && rect->bottom > rect->top;
}

static int direct_show_point_present( int x, int y )
{
    return x != -1 || y != -1;
}

static int direct_show_desktop_bounds( struct rectangle *bounds )
{
    wsr_window_rects_info_t rects;
    user_handle_t desktop = ensure_desktop_window_handle();
    uint32_t status;

    if (desktop &&
        win32srv_window_rects_get( desktop, &rects, &status ) == 0 &&
        status == STATUS_SUCCESS && rects.present)
    {
        rect_from_server( bounds, &rects.client_rect );
        if (direct_show_rect_nonempty( bounds )) return 1;
        rect_from_server( bounds, &rects.window_rect );
        if (direct_show_rect_nonempty( bounds )) return 1;
    }

    bounds->left = 0;
    bounds->top = 0;
    bounds->right = get_system_metrics( SM_CXSCREEN );
    bounds->bottom = get_system_metrics( SM_CYSCREEN );
    return direct_show_rect_nonempty( bounds );
}

static int direct_show_parent_bounds( user_handle_t handle,
                                      const wsr_window_meta_info_t *meta,
                                      struct rectangle *bounds )
{
    user_handle_t desktop = ensure_desktop_window_handle();
    wsr_window_rects_info_t parent_rects;
    uint32_t status;

    if (meta && meta->parent && meta->parent != desktop &&
        win32srv_window_rects_get( meta->parent, &parent_rects, &status ) == 0 &&
        status == STATUS_SUCCESS && parent_rects.present)
    {
        bounds->left = 0;
        bounds->top = 0;
        bounds->right = parent_rects.client_rect.right -
                        parent_rects.client_rect.left;
        bounds->bottom = parent_rects.client_rect.bottom -
                         parent_rects.client_rect.top;
        if (direct_show_rect_nonempty( bounds )) return 1;
    }

    (void)handle;
    return direct_show_desktop_bounds( bounds );
}

static int direct_show_maximized_rect( user_handle_t handle,
                                       const wsr_window_meta_info_t *meta,
                                       const wsr_window_placement_info_t *placement,
                                       struct rectangle *target )
{
    int width;
    int height;

    if (!direct_show_parent_bounds( handle, meta, target ))
        return 0;
    if (placement &&
        direct_show_point_present( placement->max_x, placement->max_y ))
    {
        width = target->right - target->left;
        height = target->bottom - target->top;
        target->left = placement->max_x;
        target->top = placement->max_y;
        target->right = target->left + width;
        target->bottom = target->top + height;
    }
    return 1;
}

static unsigned int apply_direct_show_window_rect( user_handle_t handle,
                                                   int cmd,
                                                   unsigned int old_style,
                                                   unsigned int new_style )
{
    wsr_window_meta_info_t meta;
    wsr_window_placement_info_t placement;
    struct rectangle target;
    packed_windowpos_msg_t wp;
    struct __server_request_info setpos_info;
    uint32_t status;
    unsigned int swp = SWP_SHOWWINDOW | SWP_FRAMECHANGED;
    int apply_rect = 0;
    int width;
    int height;

    if (win32srv_window_meta_get( handle, &meta, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_ACCESS_DENIED) return STATUS_SUCCESS;
    if (status != STATUS_SUCCESS) return status;
    if (!meta.present) return STATUS_SUCCESS;

    memset( &placement, 0, sizeof(placement) );
    if (win32srv_window_placement_get( handle, &placement, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS || !placement.present)
        memset( &placement, 0, sizeof(placement) );

    memset( &target, 0, sizeof(target) );
    switch (cmd)
    {
    case SW_HIDE:
        if (!(old_style & WS_VISIBLE))
            break;
        swp = SWP_HIDEWINDOW | SWP_NOSIZE | SWP_NOMOVE;
        if (new_style & WS_CHILD)
            swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        apply_rect = 1;
        break;

    case SW_SHOWNA:
        swp = SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE;
        if (new_style & WS_CHILD)
            swp |= SWP_NOZORDER;
        apply_rect = 1;
        break;

    case SW_SHOW:
        if (old_style & WS_VISIBLE)
            break;
        swp = SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE;
        if (new_style & WS_CHILD)
            swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        apply_rect = 1;
        break;

    case SW_SHOWMINNOACTIVE:
    case SW_MINIMIZE:
    case SW_FORCEMINIMIZE:
        swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        /* fall through */
    case SW_SHOWMINIMIZED:
        target.left = direct_show_point_present( placement.min_x,
                                                 placement.min_y ) ?
                      placement.min_x : -32000;
        target.top = direct_show_point_present( placement.min_x,
                                                placement.min_y ) ?
                     placement.min_y : -32000;
        width = get_system_metrics( SM_CXMINIMIZED );
        height = get_system_metrics( SM_CYMINIMIZED );
        if (width <= 0) width = 160;
        if (height <= 0) height = 31;
        target.right = target.left + width;
        target.bottom = target.top + height;
        swp |= SWP_NOCOPYBITS;
        apply_rect = 1;
        break;

    case SW_SHOWMAXIMIZED:
        if (!direct_show_maximized_rect( handle, &meta, &placement, &target ))
            return STATUS_INVALID_PARAMETER;
        apply_rect = 1;
        break;

    case SW_SHOWNOACTIVATE:
        swp |= SWP_NOACTIVATE | SWP_NOZORDER;
        /* fall through */
    case SW_SHOWNORMAL:
    case SW_SHOWDEFAULT:
    case SW_RESTORE:
        if (!(old_style & (WS_MINIMIZE | WS_MAXIMIZE)))
        {
            if (old_style & WS_VISIBLE)
                break;
            swp = SWP_SHOWWINDOW | SWP_NOSIZE | SWP_NOMOVE;
            if (cmd == SW_SHOWNOACTIVATE)
                swp |= SWP_NOACTIVATE | SWP_NOZORDER;
            if (new_style & WS_CHILD)
                swp |= SWP_NOACTIVATE | SWP_NOZORDER;
            apply_rect = 1;
            break;
        }
        if (new_style & WS_MAXIMIZE)
        {
            if (!direct_show_maximized_rect( handle, &meta, &placement,
                                             &target ))
                return STATUS_INVALID_PARAMETER;
            apply_rect = 1;
            break;
        }
        rect_from_server( &target, &placement.normal_rect );
        if (!direct_show_rect_nonempty( &target ))
            break;
        apply_rect = 1;
        break;
    }

    if (!apply_rect) return STATUS_SUCCESS;

    memset( &wp, 0, sizeof(wp) );
    wp.hwnd = handle;
    wp.hwndInsertAfter = 0;
    wp.x = target.left;
    wp.y = target.top;
    wp.cx = target.right - target.left;
    wp.cy = target.bottom - target.top;
    wp.flags = swp;

    status = prepare_direct_set_window_pos_request( &wp, handle, &setpos_info );
    if (status == STATUS_ACCESS_DENIED) return STATUS_SUCCESS;
    if (status != STATUS_SUCCESS) return status;
    return handle_set_window_pos_server_only( &setpos_info );
}

static unsigned int handle_direct_show_window( user_handle_t handle, int cmd,
                                               thread_id_t sender_tid, thread_id_t notify_tid,
                                               int send_reply,
                                               int *was_visible_out )
{
    wsr_window_info_t server_reply;
    uint32_t status;
    unsigned int set_bits = 0;
    unsigned int clear_bits = 0;
    unsigned int old_style;
    unsigned int new_style;
    unsigned int old_internal_flags;
    unsigned int new_internal_flags;
    int was_visible;

    if (was_visible_out) *was_visible_out = 0;
    if (!handle) return STATUS_INVALID_HANDLE;

    switch (cmd)
    {
    case SW_HIDE:
        clear_bits = WS_VISIBLE;
        break;
    case SW_SHOW:
    case SW_SHOWNA:
        set_bits = WS_VISIBLE;
        break;
    case SW_SHOWNOACTIVATE:
    case SW_SHOWNORMAL:
    case SW_SHOWDEFAULT:
    case SW_RESTORE:
        set_bits = WS_VISIBLE;
        clear_bits = WS_MINIMIZE | WS_MAXIMIZE;
        break;
    case SW_SHOWMINNOACTIVE:
    case SW_SHOWMINIMIZED:
    case SW_FORCEMINIMIZE:
    case SW_MINIMIZE:
        set_bits = WS_VISIBLE | WS_MINIMIZE;
        clear_bits = WS_MAXIMIZE;
        break;
    case SW_SHOWMAXIMIZED: /* same value as SW_MAXIMIZE */
        set_bits = WS_VISIBLE | WS_MAXIMIZE;
        clear_bits = WS_MINIMIZE;
        break;
    default:
        {
            wsr_window_info_t server_info;
            if (win32srv_window_info_get( handle, &server_info, &status ) < 0)
                return STATUS_NOT_IMPLEMENTED;
            if (status != STATUS_SUCCESS) return status;
            if (!server_info.present) return STATUS_INVALID_HANDLE;
            was_visible = !!(server_info.style & WS_VISIBLE);
            if (was_visible_out) *was_visible_out = was_visible;
        }
        return complete_optional_direct_sent_reply( sender_tid,
                                                    was_visible ? 1 : 0,
                                                    send_reply );
    }

    if (win32srv_window_style_bits_set( handle, set_bits, clear_bits,
                                        &server_reply, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!server_reply.present) return STATUS_INVALID_HANDLE;

    old_style = (unsigned int)server_reply.old_value;
    new_style = server_reply.style;
    old_internal_flags = server_reply.internal_flags;
    new_internal_flags = old_internal_flags;
    was_visible = !!(old_style & WS_VISIBLE);
    if (was_visible_out) *was_visible_out = was_visible;

    {
        window_data_t *wnd = find_window( handle );
        if (wnd) apply_server_window_info( wnd, &server_reply );
    }

    switch (cmd)
    {
    case SW_SHOWMINNOACTIVE:
    case SW_SHOWMINIMIZED:
    case SW_FORCEMINIMIZE:
    case SW_MINIMIZE:
        if (old_style & WS_MINIMIZE)
            break;
        status = direct_show_set_internal_flags( handle,
                                                 (old_style & WS_MAXIMIZE) ?
                                                 WIN_RESTORE_MAX : 0,
                                                 (old_style & WS_MAXIMIZE) ?
                                                 0 : WIN_RESTORE_MAX,
                                                 NULL, &new_internal_flags );
        if (status != STATUS_SUCCESS) return status;
        break;
    case SW_SHOWMAXIMIZED:
        if (old_style & WS_MINIMIZE)
        {
            status = direct_show_set_internal_flags( handle, 0,
                                                     WIN_RESTORE_MAX, NULL,
                                                     &new_internal_flags );
            if (status != STATUS_SUCCESS) return status;
        }
        break;
    case SW_SHOWNOACTIVATE:
        status = direct_show_set_internal_flags( handle, 0, WIN_RESTORE_MAX,
                                                 NULL, &new_internal_flags );
        if (status != STATUS_SUCCESS) return status;
        break;
    case SW_SHOWNORMAL:
    case SW_SHOWDEFAULT:
    case SW_RESTORE:
        if ((old_style & WS_MINIMIZE) &&
            (old_internal_flags & WIN_RESTORE_MAX))
        {
            if (win32srv_window_style_bits_set( handle, WS_MAXIMIZE, 0,
                                                &server_reply, &status ) < 0)
                return STATUS_NOT_IMPLEMENTED;
            if (status != STATUS_SUCCESS) return status;
            if (!server_reply.present) return STATUS_INVALID_HANDLE;
            new_style = server_reply.style;
            {
                window_data_t *wnd = find_window( handle );
                if (wnd) apply_server_window_info( wnd, &server_reply );
            }
        }
        break;
    }

    sync_direct_show_window_placement( handle, old_style, new_style,
                                       new_internal_flags );
    status = apply_direct_show_window_rect( handle, cmd, old_style, new_style );
    if (status != STATUS_SUCCESS &&
        status != STATUS_ACCESS_DENIED &&
        status != STATUS_INVALID_HANDLE &&
        status != STATUS_NOT_IMPLEMENTED)
        return status;
    if (((old_style ^ new_style) & (WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE)) &&
        (new_style & WS_VISIBLE))
        mark_server_window_for_paint( handle );
    if (((old_style ^ new_style) & WS_VISIBLE))
    {
        mark_server_parent_chain_for_paint( handle );
        sync_owned_popups_visibility_server( handle,
                                             (new_style & WS_VISIBLE) ?
                                             SWP_SHOWWINDOW : SWP_HIDEWINDOW );
    }

    /* The server has committed placement and owned-popup visibility. Have
     * the frame's UI thread apply the corresponding native display change. */
    if (notify_tid && server_reply.class_atom && !(new_style & WS_CHILD) &&
        (new_style & WS_CAPTION) == WS_CAPTION &&
        ((old_style ^ new_style) & (WS_MINIMIZE | WS_MAXIMIZE)))
    {
        queued_msg_t msg = {0};
        msg.owner_tid = notify_tid;
        msg.sender_tid = sender_tid;
        msg.type = MSG_NOTIFY;
        msg.win = handle;
        msg.msg = WM_WINE_FIRST_DRIVER_MSG + 0x41; /* WM_MYOS_FRAME_STATE */
        msg.wparam = new_style & (WS_MINIMIZE | WS_MAXIMIZE);
        msg.time = NtGetTickCount();
        if (queue_post_simple_sent_message_server( &msg ) <= 0)
            return STATUS_NOT_IMPLEMENTED;
    }
    return complete_optional_direct_sent_reply( sender_tid,
                                                was_visible ? 1 : 0,
                                                send_reply );
}

BOOL myos_win32u_frame_rect( HWND hwnd, RECT *rect )
{
    wsr_window_rects_info_t info;
    uint32_t status;
    if (win32srv_window_rects_get( (user_handle_t)(ULONG_PTR)hwnd, &info, &status ) < 0 ||
        status != STATUS_SUCCESS || !info.present) return FALSE;
    *rect = (RECT){ info.window_rect.left, info.window_rect.top,
                    info.window_rect.right, info.window_rect.bottom };
    return TRUE;
}

int myos_win32u_show_window_fast( user_handle_t handle, int cmd,
                                  int *was_visible )
{
    if (!shim_initialized) myos_server_shim_init();
    if (was_visible) *was_visible = 0;
    if (!handle) return STATUS_INVALID_HANDLE;

    return handle_direct_show_window( handle, cmd, current_thread_id(), 0, 0,
                                      was_visible );
}

int myos_win32u_window_owner_tid_fast( user_handle_t handle,
                                       unsigned int *owner_tid )
{
    thread_id_t tid;

    if (!shim_initialized) myos_server_shim_init();
    if (owner_tid) *owner_tid = 0;
    if (!handle || !owner_tid) return STATUS_INVALID_PARAMETER;

    tid = window_owner_tid( handle );
    if (!tid) return STATUS_INVALID_HANDLE;

    *owner_tid = (unsigned int)tid;
    return STATUS_SUCCESS;
}

int myos_win32u_set_window_pos_msg_fast( user_handle_t handle,
                                         user_handle_t previous,
                                         int x, int y, int cx, int cy,
                                         unsigned int flags )
{
    struct __server_request_info info;
    packed_windowpos_msg_t wp;
    unsigned int status;

    if (!shim_initialized) myos_server_shim_init();
    if (!handle) return STATUS_INVALID_HANDLE;

    memset( &wp, 0, sizeof(wp) );
    wp.hwnd = handle;
    wp.hwndInsertAfter = previous;
    wp.x = x;
    wp.y = y;
    wp.cx = cx;
    wp.cy = cy;
    wp.flags = flags;

    status = prepare_direct_set_window_pos_request( &wp, handle, &info );
    if (status != STATUS_SUCCESS) return status;
    return handle_set_window_pos_server_only( &info );
}

unsigned int myos_parent_sync_skipped, myos_rects_sync_skipped;
int myos_win32u_sync_window_parent_fast( user_handle_t handle,
                                         user_handle_t parent )
{
    wsr_window_meta_info_t meta;
    uint32_t status;

    window_data_t *wnd;

    if (!shim_initialized) myos_server_shim_init();
    if (!handle) return STATUS_INVALID_HANDLE;

    /* apply_window_pos/create_window_handle resync the whole parent chain
     * every time; for our own windows the mirror tells whether the server
     * already has this parent. */
    wnd = find_window( handle );
    if (wnd && wnd->owner_tid && wnd->parent == parent &&
        window_belongs_to_current_process( handle ))
    {
        myos_parent_sync_skipped++;
        return STATUS_SUCCESS;
    }
    if (win32srv_window_meta_set( handle, parent, 0, 0,
                                  WSR_WINDOW_META_PARENT,
                                  &meta, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_SUCCESS && wnd && meta.present)
        window_set_parent( wnd, (user_handle_t)meta.parent );
    return status;
}

int myos_win32u_sync_window_rects_fast( user_handle_t handle,
                                        const struct rectangle *window_rect,
                                        const struct rectangle *client_rect,
                                        const struct rectangle *visible_rect )
{
    wsr_window_rects_info_t rects;
    uint32_t status;

    if (!shim_initialized) myos_server_shim_init();
    if (!handle || !window_rect || !client_rect) return STATUS_INVALID_PARAMETER;

    memset( &rects, 0, sizeof(rects) );
    rects.window = handle;
    rect_to_server( &rects.window_rect, window_rect );
    rect_to_server( &rects.client_rect, client_rect );
    if (visible_rect)
        rect_to_server( &rects.visible_rect, visible_rect );
    else
        rects.visible_rect = rects.window_rect;
    rects.surface_rect = rects.visible_rect;

    {
        window_data_t *wnd = find_window( handle );
        if (wnd && wnd->owner_tid && window_belongs_to_current_process( handle ))
        {
            struct rectangle vis;
            rect_from_server( &vis, &rects.visible_rect );
            if (!memcmp( &wnd->window_rect, window_rect, sizeof(vis) ) &&
                !memcmp( &wnd->client_rect, client_rect, sizeof(vis) ) &&
                !memcmp( &wnd->visible_rect, &vis, sizeof(vis) ) &&
                !memcmp( &wnd->surface_rect, &vis, sizeof(vis) ))
            {
                myos_rects_sync_skipped++;
                return STATUS_SUCCESS;
            }
            /* (a window that SetParent has given to the desktop: the ones in it go along, or their client areas stay behind for good - setpar.c) */
            offset_descendant_window_rects( handle, client_rect->left - wnd->client_rect.left, client_rect->top - wnd->client_rect.top );
            wnd->window_rect = *window_rect;
            wnd->client_rect = *client_rect;
            wnd->visible_rect = vis;
            wnd->surface_rect = vis;
            if (win32srv_window_rects_set_noreply( &rects ) < 0)
                return STATUS_NOT_IMPLEMENTED;
            return STATUS_SUCCESS;
        }
    }
    if (win32srv_window_rects_set( &rects, NULL, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    return status;
}

/* Is there a thread in another process that can carry out a change of this window itself?  (A window without a class exists at the server only:
 * WWTEST makes some.) */
static int window_owner_answers( user_handle_t handle )
{
    thread_id_t tid = window_owner_tid( handle );
    wsr_window_info_t window;
    uint32_t status = STATUS_SUCCESS;

    if (!tid || tid == current_thread_id() || !myos_task_alive( (uint32_t)tid )) return 0;
    memset( &window, 0, sizeof(window) );
    return win32srv_window_info_get( handle, &window, &status ) == 0 && !status && window.present && window.class_atom;
}

static unsigned int try_handle_server_side_internal_send(
    const struct __server_request_info *info,
    const struct send_message_request *req, int *handled )
{
    thread_id_t sender_tid = current_thread_id();
    wsr_window_meta_info_t server_meta;
    window_data_t *wnd;
    uint32_t status;

    if (handled) *handled = 0;
    if (!req || (req->type != MSG_OTHER_PROCESS &&
                 !(req->type == MSG_NOTIFY &&
                   (req->msg == WM_WINE_SHOWWINDOW ||
                    req->msg == WM_WINE_SETWINDOWPOS))))
        return STATUS_SUCCESS;

    /* The window's own thread does it, as on Windows: only there the program hears of it (WM_WINDOWPOSCHANGED, WM_SIZE, WM_SHOWWINDOW ...) and the
     * picture on the screen follows.  Until 2026-12-24 the server's record was changed and the owner never learned it: the second start of a
     * program that lives in the notification area showed its window to nobody (build/apptest/apps/xwinop.c).  The server does it alone when
     * nobody is there. */
    if ((req->msg == WM_WINE_SETSTYLE || req->msg == WM_WINE_SHOWWINDOW || req->msg == WM_WINE_SETWINDOWPOS ||
         req->msg == WM_WINE_SETWINDOWLONG || req->msg == WM_WINE_SETPARENT) && window_owner_answers( req->win ))
        return STATUS_SUCCESS;

    if (req->msg == WM_WINE_MYOS_PLACEMENT)
    {
        if (window_owner_answers( req->win )) return STATUS_SUCCESS;
        if (handled) *handled = 1;
        return complete_direct_sent_reply( sender_tid, 0 );         /* the caller changes what the server knows */
    }

    if (req->msg == WM_WINE_SETSTYLE)
    {
        if (handled) *handled = 1;
        return handle_direct_set_style( req->win, (unsigned int)req->wparam,
                                        (unsigned int)req->lparam,
                                        sender_tid );
    }

    if (req->msg == WM_WINE_SHOWWINDOW)
    {
        if (handled) *handled = 1;
        return handle_direct_show_window( req->win, (int)req->wparam, sender_tid,
                                          req->type == MSG_NOTIFY ? req->id : 0,
                                          req->type == MSG_OTHER_PROCESS,
                                          NULL );
    }

    if (req->msg == WM_WINE_SETWINDOWPOS)
    {
        const packed_windowpos_msg_t *wp;
        struct __server_request_info setpos_info;
        unsigned int status;

        if (handled) *handled = 1;
        if (!info || info->data_count == 0 ||
            !info->data[0].ptr ||
            info->data[0].size < sizeof(*wp))
            return STATUS_INVALID_PARAMETER;

        wp = (const packed_windowpos_msg_t *)info->data[0].ptr;
        status = prepare_direct_set_window_pos_request(
            wp, req->win, &setpos_info );
        if (status != STATUS_SUCCESS) return status;

        status = handle_set_window_pos_server_only( &setpos_info );
        if (status != STATUS_SUCCESS) return status;

        return complete_optional_direct_sent_reply(
            sender_tid, 1, req->type == MSG_OTHER_PROCESS );
    }

    if (req->msg == WM_NCACTIVATE)
    {
        wsr_window_info_t server_info;

        memset( &server_info, 0, sizeof(server_info) );
        if (win32srv_window_info_get( req->win, &server_info, &status ) == 0 &&
            status == STATUS_SUCCESS && server_info.present &&
            !server_info.class_atom)
        {
            if (handled) *handled = 1;
            return handle_direct_nc_activate( req->win, req->wparam,
                                              req->lparam, sender_tid );
        }
    }

    if (req->msg == WM_WINE_SETWINDOWLONG)
    {
        int offset = (int)(int16_t)LOWORD(req->wparam);
        uint32_t size = (uint32_t)((req->wparam >> 16) & 0xffff);
        uint32_t mask;
        wsr_window_info_t server_info;
        wsr_window_info_t server_reply;

        if (offset != GWLP_HWNDPARENT &&
            !window_info_offset_is_direct_setwindowlong( offset ) &&
            !(offset >= 0 && size))
            return STATUS_SUCCESS;
        if (handled) *handled = 1;
        if (offset == GWLP_HWNDPARENT)
        {
            status = validate_server_window_write_target( req->win );
            if (status != STATUS_SUCCESS)
                return status;

            if (win32srv_window_meta_set( req->win, 0,
                                          (uint32_t)(user_handle_t)req->lparam,
                                          0, WSR_WINDOW_META_OWNER,
                                          &server_meta, &status ) < 0)
                return STATUS_NOT_IMPLEMENTED;
            if (status != STATUS_SUCCESS)
                return status;

            wnd = find_window( req->win );
            if (wnd) wnd->owner = (user_handle_t)server_meta.owner;

            return complete_direct_sent_reply(
                sender_tid, (uint64_t)(user_handle_t)server_meta.old_owner );
        }

        if (offset >= 0 && size)
        {
            uint64_t old_value = 0;

            if (win32srv_window_extra_set( req->win, offset, size,
                                           (uint64_t)req->lparam,
                                           &old_value, &status ) < 0)
                return STATUS_NOT_IMPLEMENTED;
            if (status != STATUS_SUCCESS)
                return status;

            return complete_direct_sent_reply( sender_tid, old_value );
        }

        mask = window_info_mask_from_offset( offset );
        memset( &server_info, 0, sizeof(server_info) );
        memset( &server_reply, 0, sizeof(server_reply) );
        if (win32srv_window_info_get( req->win, &server_info, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS)
            return status;
        if (!server_info.present)
            return STATUS_INVALID_HANDLE;

        switch (offset)
        {
        case GWL_STYLE:
            server_info.style = (unsigned int)req->lparam;
            break;
        case GWL_EXSTYLE:
            server_info.ex_style = (unsigned int)req->lparam;
            break;
        case GWLP_ID:
            server_info.id = (unsigned int)req->lparam;
            break;
        case GWLP_HINSTANCE:
            server_info.instance = (uint64_t)req->lparam;
            break;
        case GWLP_USERDATA:
            server_info.userdata = (uint64_t)req->lparam;
            break;
        default:
            break;
        }

        if (win32srv_window_info_set( &server_info, mask,
                                      &server_reply, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS)
            return status;

        wnd = find_window( req->win );
        if (wnd) apply_server_window_info( wnd, &server_reply );
        if (offset == GWL_STYLE &&
            (((unsigned int)server_reply.old_value ^ server_reply.style) & WS_VISIBLE))
        {
            if (server_reply.style & WS_VISIBLE)
                mark_server_window_for_paint( req->win );
            mark_server_parent_chain_for_paint( req->win );
        }

        return complete_direct_sent_reply( sender_tid, server_reply.old_value );
    }

    if (req->msg == WM_WINE_SETPARENT)
    {
        user_handle_t full_parent = (user_handle_t)req->wparam;
        int paint_parents;

        if (handled) *handled = 1;
        status = validate_server_window_write_target( req->win );
        if (status != STATUS_SUCCESS)
            return status;
        if (!full_parent)
        {
            status = resolve_null_parent_for_server_window( req->win,
                                                            &full_parent );
            if (status != STATUS_SUCCESS)
                return status;
        }

        paint_parents = server_window_visible_child_for_parent_paint( req->win );
        if (paint_parents)
            mark_server_parent_chain_for_paint( req->win );
        if (win32srv_window_meta_set( req->win, (uint32_t)full_parent, 0, 0,
                                      WSR_WINDOW_META_PARENT,
                                      &server_meta, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS)
            return status;

        status = sync_server_window_parent_zorder(
            req->win, (user_handle_t)server_meta.parent );
        if (status != STATUS_SUCCESS)
            return status;
        if (paint_parents)
            mark_server_parent_chain_for_paint( req->win );

        return complete_direct_sent_reply(
            sender_tid, (uint64_t)canonical_client_parent( (user_handle_t)server_meta.old_parent ) );
    }

    return STATUS_SUCCESS;
}

static unsigned int handle_get_window_info( struct __server_request_info *info )
{
    struct get_window_info_request *req = &info->u.req.get_window_info_request;
    struct get_window_info_reply *reply = &info->u.reply.get_window_info_reply;
    /* Save req fields before any reply writes (req/reply union overlap) */
    user_handle_t req_handle = req->handle;
    int req_offset = req->offset;
    data_size_t req_size = req->size;
    uint32_t mask = window_info_mask_from_offset( req_offset );

    window_data_t *wnd = find_window( req_handle );

    reply->last_active = 0;
    reply->is_unicode = 0;
    reply->info = 0;

    if (req_offset >= 0 && req_size)
    {
        uint64_t value = 0;
        uint32_t status;

        if (win32srv_window_extra_get( req_handle, req_offset, req_size,
                                       &value, &status ) < 0)
        {
            DbgPrint("[SHIM] get_window_extra server-unavailable hwnd=%x off=%d\n",
                     (unsigned)req_handle, req_offset);
            return STATUS_NOT_IMPLEMENTED;
        }
        if (status) return status;
        reply->last_active = req_handle;
        reply->is_unicode = wnd ? wnd->is_unicode : 0;
        reply->info = (lparam_t)value;
        return STATUS_SUCCESS;
    }

    if (req_offset < 0 && !mask) return STATUS_INVALID_PARAMETER;

    {
        wsr_window_info_t server_info;
        uint32_t status;

        if (win32srv_window_info_get( req_handle, &server_info, &status ) == 0)
        {
            if (status != STATUS_SUCCESS) return status;
            if (!server_info.present) return STATUS_INVALID_HANDLE;
            if (wnd) apply_server_window_info( wnd, &server_info );
            reply->last_active = server_info.last_active ?
                (user_handle_t)server_info.last_active : req_handle;
            reply->is_unicode = server_info.is_unicode;
            reply->info = window_info_value_for_offset( &server_info, req_offset );
            return 0;
        }
    }

    DbgPrint("[SHIM] get_window_info server-unavailable hwnd=%x off=%d\n",
             (unsigned)req_handle, req_offset);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_window_info( struct __server_request_info *info )
{
    struct set_window_info_request *req = &info->u.req.set_window_info_request;
    struct set_window_info_reply *reply = &info->u.reply.set_window_info_reply;
    /* Save req fields before any reply writes (req/reply union overlap) */
    user_handle_t req_handle = req->handle;
    int req_offset = req->offset;
    lparam_t req_new_info = req->new_info;

    window_data_t *wnd = NULL;
    uint32_t mask = window_info_mask_from_offset( req_offset );
    int repaint_changed = 0;

    reply->old_info = 0;
    if (req_offset == MYOS_GWLP_FNID_INTERNAL && !req->size)
    {
        return find_window( req_handle ) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    }

    if (req_offset >= 0 && req->size)
    {
        uint64_t old_value = 0;
        uint32_t status;

        if (win32srv_window_extra_set( req_handle, req_offset, req->size,
                                       (uint64_t)req_new_info, &old_value,
                                       &status ) < 0)
        {
            DbgPrint("[SHIM] set_window_extra server-unavailable hwnd=%x off=%d\n",
                     (unsigned)req_handle, req_offset);
            return STATUS_NOT_IMPLEMENTED;
        }
        reply->old_info = (lparam_t)old_value;
        return status;
    }

    /* GWLP_WNDPROC: win32u keeps the procedure itself and only reports here that the window
     * changed between an ANSI and a Unicode procedure (new_info = is Unicode now; wineserver's
     * SET_WIN_UNICODE).  Answering STATUS_INVALID_PARAMETER made SetWindowLongPtr return 0 with
     * the procedure already replaced: a program that subclasses a window across that boundary got
     * no old procedure back, could not restore it, and its subclass procedure still received
     * WM_DESTROY / WM_NCDESTROY after it had dropped its own record of the window (Excel:
     * access violation in its window procedure at start). */
    if (req_offset == GWLP_WNDPROC)
    {
        wnd = find_window( req_handle );
        if (!wnd && !session_window_entry( req_handle, NULL )) return STATUS_INVALID_HANDLE;
        if (wnd)
        {
            reply->old_info = wnd->is_unicode;
            wnd->is_unicode = req_new_info ? 1 : 0;
        }
        return STATUS_SUCCESS;
    }

    if (!mask) return STATUS_INVALID_PARAMETER;

    wnd = find_window( req_handle );
    if (!wnd)
    {
        wsr_window_meta_info_t server_meta;

        if (!session_window_entry( req_handle, NULL ) &&
            !server_window_meta_present( req_handle, &server_meta ))
            return STATUS_INVALID_HANDLE;
    }

    {
        if (mask)
        {
            wsr_window_info_t server_info;
            wsr_window_info_t server_reply;
            uint32_t status;

            if (wnd) fill_server_window_info( &server_info, wnd );
            else
            {
                memset( &server_info, 0, sizeof(server_info) );
                server_info.window = req_handle;
            }
            switch (req_offset)
            {
            case GWL_STYLE:
                server_info.style = (unsigned int)req_new_info;
                break;
            case GWL_EXSTYLE:
                server_info.ex_style = (unsigned int)req_new_info;
                break;
            case GWLP_ID:
                server_info.id = (unsigned int)req_new_info;
                break;
            case GWLP_HINSTANCE:
                server_info.instance = (uint64_t)req_new_info;
                break;
            case GWLP_USERDATA:
                server_info.userdata = (uint64_t)req_new_info;
                break;
            case MYOS_GWLP_CONTEXT_HELP:
                server_info.help_context = (uint32_t)req_new_info;
                break;
            case MYOS_GWLP_PIXEL_FORMAT:
                server_info.pixel_format = (int32_t)req_new_info;
                break;
            case MYOS_GWLP_DISPLAY_AFFINITY:
                server_info.display_affinity = (uint32_t)req_new_info;
                break;
            case MYOS_GWLP_ICON_BIG:
                server_info.icon_big = (uint64_t)req_new_info;
                break;
            case MYOS_GWLP_ICON_SMALL:
                server_info.icon_small = (uint64_t)req_new_info;
                break;
            case MYOS_GWLP_ICON_SMALL2:
                server_info.icon_small2 = (uint64_t)req_new_info;
                break;
            case MYOS_GWLP_SYS_MENU:
                server_info.sys_menu = (uint64_t)req_new_info;
                break;
            case MYOS_GWLP_LAST_ACTIVE:
                server_info.last_active = (uint64_t)req_new_info;
                break;
            default:
                break;
            }

            if (win32srv_window_info_set( &server_info, mask,
                                          &server_reply, &status ) == 0)
            {
                if (status != STATUS_SUCCESS) return status;
                reply->old_info = (lparam_t)server_reply.old_value;
                if (wnd) apply_server_window_info( wnd, &server_reply );
                if (req_offset == GWL_STYLE && !server_paints() &&      /* (WS_VISIBLE as a style shows and paints nothing: measured) */
                    (((unsigned int)reply->old_info ^ server_reply.style) & WS_VISIBLE))
                {
                    if (server_reply.style & WS_VISIBLE)
                    {
                        if (wnd)
                        {
                            repaint_changed |= invalidate_window_for_repaint( wnd );
                            repaint_changed |= invalidate_parent_chain_for_repaint( wnd );
                        }
                        else
                        {
                            mark_server_window_for_paint( req_handle );
                            mark_server_parent_chain_for_paint( req_handle );
                        }
                    }
                    else if (wnd)
                        repaint_changed |= invalidate_parent_chain_for_repaint( wnd );
                    else
                        mark_server_parent_chain_for_paint( req_handle );
                }
            }
            else
            {
                DbgPrint("[SHIM] set_window_info server-unavailable hwnd=%x off=%d\n",
                         (unsigned)req_handle, req_offset);
                reply->old_info = 0;
                return STATUS_NOT_IMPLEMENTED;
            }
        }
    }

    if (req_offset == GWL_STYLE || req_offset == GWL_EXSTYLE)
    {
        if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        char buf[160];
        snprintf( buf, sizeof(buf),
                  "[SHIM] set_window_info hwnd=%x off=%d old=0x%llx new=0x%llx\n",
                  (unsigned)req_handle, req_offset,
                  (unsigned long long)reply->old_info,
                  (unsigned long long)req_new_info );
        myos_print( buf );
        }

        if (window_is_combo_related( wnd ))
        {
            char cls_name[64];
            WINE_COMBO_LOGF("set_window_info hwnd=%x class=%s off=%d old=0x%llx new=0x%llx style=0x%x ex=0x%x visible=%d",
                            (unsigned)req_handle,
                            window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                            req_offset,
                            (unsigned long long)reply->old_info,
                            (unsigned long long)req_new_info,
                            wnd->style,
                            wnd->ex_style,
                            !!(wnd->style & WS_VISIBLE));
        }
    }

    return 0;
}

static unsigned int handle_get_window_rectangles( struct __server_request_info *info )
{
    struct get_window_rectangles_request *req = &info->u.req.get_window_rectangles_request;
    struct get_window_rectangles_reply *reply = &info->u.reply.get_window_rectangles_reply;
    user_handle_t req_handle = req->handle;
    int req_relative = req->relative;
    struct rectangle window_rect, client_rect;
    window_data_t *wnd = find_window( req_handle );
    wsr_window_rects_info_t server_rects;
    uint32_t status;

    if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        char dbg[160];
        unsigned int h = req_handle;
        unsigned int idx = ((h & 0xFFFF) - 0x0020) >> 1;
        session_shm_t *shm = get_session_shm();
        unsigned int stored_pid = 0;
        unsigned int cur_pid = current_process_id();
        if (shm && idx < MAX_USER_HANDLES) {
            stored_pid = shm->user_entries[idx].pid;
        }
        {
            static int wr_log = 0;
            if (wr_log < 3) {
                wr_log++;
                snprintf(dbg, sizeof(dbg), "[SRV] get_win_rects h=0x%x rel=%d idx=%u stored_pid=%u cur_pid=%u\n",
                         h, (int)req->relative, idx, stored_pid, cur_pid);
                myos_print(dbg);
            }
        }
    }

    if (win32srv_window_rects_get( req_handle, &server_rects, &status ) < 0)
    {
        DbgPrint("[SHIM] get_window_rectangles server-unavailable hwnd=%x\n",
                 (unsigned)req_handle);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (status != STATUS_SUCCESS) return status;
    if (!server_rects.present) return STATUS_INVALID_HANDLE;

    if (wnd) apply_server_window_rects( wnd, &server_rects );

    window_rect.left = server_rects.window_rect.left;
    window_rect.top = server_rects.window_rect.top;
    window_rect.right = server_rects.window_rect.right;
    window_rect.bottom = server_rects.window_rect.bottom;
    client_rect.left = server_rects.client_rect.left;
    client_rect.top = server_rects.client_rect.top;
    client_rect.right = server_rects.client_rect.right;
    client_rect.bottom = server_rects.client_rect.bottom;

    switch (req_relative)
    {
    case COORDS_CLIENT:
        window_rect.left   -= server_rects.client_rect.left;
        window_rect.top    -= server_rects.client_rect.top;
        window_rect.right  -= server_rects.client_rect.left;
        window_rect.bottom -= server_rects.client_rect.top;
        client_rect.left   -= server_rects.client_rect.left;
        client_rect.top    -= server_rects.client_rect.top;
        client_rect.right  -= server_rects.client_rect.left;
        client_rect.bottom -= server_rects.client_rect.top;
        break;

    case COORDS_WINDOW:
        window_rect.left   -= server_rects.window_rect.left;
        window_rect.top    -= server_rects.window_rect.top;
        window_rect.right  -= server_rects.window_rect.left;
        window_rect.bottom -= server_rects.window_rect.top;
        client_rect.left   -= server_rects.window_rect.left;
        client_rect.top    -= server_rects.window_rect.top;
        client_rect.right  -= server_rects.window_rect.left;
        client_rect.bottom -= server_rects.window_rect.top;
        break;

    case COORDS_PARENT:
        {
            user_handle_t parent = wnd ? wnd->parent : 0;
            wsr_window_meta_info_t meta;
            uint32_t meta_status;

            if (!parent &&
                win32srv_window_meta_get( req_handle, &meta, &meta_status ) == 0 &&
                meta_status == STATUS_SUCCESS && meta.present)
                parent = (user_handle_t)meta.parent;

            if (parent && parent != desktop_window)
            {
                wsr_window_rects_info_t parent_rects;
                uint32_t parent_status;

                if (win32srv_window_rects_get( parent, &parent_rects,
                                               &parent_status ) == 0 &&
                    parent_status == STATUS_SUCCESS && parent_rects.present)
                {
                    window_rect.left   -= parent_rects.client_rect.left;
                    window_rect.top    -= parent_rects.client_rect.top;
                    window_rect.right  -= parent_rects.client_rect.left;
                    window_rect.bottom -= parent_rects.client_rect.top;
                    client_rect.left   -= parent_rects.client_rect.left;
                    client_rect.top    -= parent_rects.client_rect.top;
                    client_rect.right  -= parent_rects.client_rect.left;
                    client_rect.bottom -= parent_rects.client_rect.top;
                }
            }
        }
        break;

    case COORDS_SCREEN:
    default:
        break;
    }

    if (window_is_combo_related( wnd ))
    {
        char cls_name[64];
        WINE_COMBO_LOGF("rects hwnd=%x class=%s relative=%d win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) stored_win=(%d,%d)-(%d,%d) stored_client=(%d,%d)-(%d,%d)",
                        (unsigned)req_handle,
                        window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                        (int)req_relative,
                        window_rect.left, window_rect.top,
                        window_rect.right, window_rect.bottom,
                        client_rect.left, client_rect.top,
                        client_rect.right, client_rect.bottom,
                        wnd->window_rect.left, wnd->window_rect.top,
                        wnd->window_rect.right, wnd->window_rect.bottom,
                        wnd->client_rect.left, wnd->client_rect.top,
                        wnd->client_rect.right, wnd->client_rect.bottom);
    }
    if (window_is_dialog_probe( wnd ))
    {
        char cls_name[64];
        WINE_DIALOG_LOGF("get_rects hwnd=%x class=%s rel=%d reply_win=(%d,%d)-(%d,%d) reply_client=(%d,%d)-(%d,%d) stored_win=(%d,%d)-(%d,%d) stored_client=(%d,%d)-(%d,%d) server_visible=(%d,%d)-(%d,%d) server_surface=(%d,%d)-(%d,%d)",
                         (unsigned)req_handle,
                         window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                         (int)req_relative,
                         window_rect.left, window_rect.top,
                         window_rect.right, window_rect.bottom,
                         client_rect.left, client_rect.top,
                         client_rect.right, client_rect.bottom,
                         wnd->window_rect.left, wnd->window_rect.top,
                         wnd->window_rect.right, wnd->window_rect.bottom,
                         wnd->client_rect.left, wnd->client_rect.top,
                         wnd->client_rect.right, wnd->client_rect.bottom,
                         server_rects.visible_rect.left, server_rects.visible_rect.top,
                         server_rects.visible_rect.right, server_rects.visible_rect.bottom,
                         server_rects.surface_rect.left, server_rects.surface_rect.top,
                         server_rects.surface_rect.right, server_rects.surface_rect.bottom);
    }

    reply->window = window_rect;
    reply->client = client_rect;
    if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        static int wr2_log = 0;
        if (wr2_log < 3) {
            wr2_log++;
            char buf[200];
            snprintf(buf, sizeof(buf), "[SRV] get_win_rects result: win=(%d,%d)-(%d,%d) cli=(%d,%d)-(%d,%d)\n",
                     window_rect.left, window_rect.top, window_rect.right, window_rect.bottom,
                     client_rect.left, client_rect.top, client_rect.right, client_rect.bottom);
            myos_print(buf);
        }
    }

    return 0;
}

static unsigned int handle_set_window_pos_server_only( struct __server_request_info *info )
{
    struct set_window_pos_request *req = &info->u.req.set_window_pos_request;
    struct set_window_pos_reply *reply = &info->u.reply.set_window_pos_reply;
    unsigned int swp = req->swp_flags;
    user_handle_t handle = req->handle;
    user_handle_t previous = req->previous;
    struct rectangle new_window = req->window;
    struct rectangle new_client = req->client;
    struct rectangle new_visible = new_window;
    struct rectangle new_surface = new_window;
    wsr_window_info_t server_info;
    wsr_window_rects_info_t server_rects;
    wsr_window_paint_info_t paint;
    uint32_t status;

    status = validate_server_window_write_target( handle );
    if (status != STATUS_SUCCESS) return status;

    if (info->data_count > 0 && info->data[0].size >= sizeof(struct rectangle))
    {
        const struct rectangle *extra_rects = info->data[0].ptr;
        unsigned int extra_count = info->data[0].size / sizeof(struct rectangle);

        new_visible = extra_rects[0];
        new_surface = (extra_count >= 2) ? extra_rects[1] : new_visible;
    }

    if (!(new_visible.left < new_visible.right &&
          new_visible.top < new_visible.bottom) &&
        new_window.left < new_window.right &&
        new_window.top < new_window.bottom)
        new_visible = new_window;
    if (!(new_surface.left < new_surface.right &&
          new_surface.top < new_surface.bottom) &&
        new_visible.left < new_visible.right &&
        new_visible.top < new_visible.bottom)
        new_surface = new_visible;

    {
        int width = new_window.right - new_window.left;
        int height = new_window.bottom - new_window.top;
        if ((width >= 600 && height >= 400) || (width <= 200 && height <= 80))
            WINE_DIALOG_LOGF("setpos_server_only hwnd=%x prev=%x swp=0x%x win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) visible=(%d,%d)-(%d,%d) surface=(%d,%d)-(%d,%d)",
                             (unsigned)handle, (unsigned)previous, swp,
                             new_window.left, new_window.top,
                             new_window.right, new_window.bottom,
                             new_client.left, new_client.top,
                             new_client.right, new_client.bottom,
                             new_visible.left, new_visible.top,
                             new_visible.right, new_visible.bottom,
                             new_surface.left, new_surface.top,
                             new_surface.right, new_surface.bottom);
    }

    memset( &server_rects, 0, sizeof(server_rects) );
    server_rects.window = (uint32_t)handle;
    rect_to_server( &server_rects.window_rect, &new_window );
    rect_to_server( &server_rects.client_rect, &new_client );
    rect_to_server( &server_rects.visible_rect, &new_visible );
    rect_to_server( &server_rects.surface_rect, &new_surface );
    memset( &server_info, 0, sizeof(server_info) );
    memset( &paint, 0, sizeof(paint) );

    if (win32srv_window_pos_set( handle, previous, swp, req->paint_flags,
                                 desktop_window, &server_rects,
                                 &server_info, NULL, NULL, NULL, 0, &paint,
                                 &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;

    sync_owned_popups_visibility_server( handle, swp );

    reply->new_style = server_info.style;
    reply->new_ex_style = server_info.ex_style;
    reply->surface_win = handle;
    return STATUS_SUCCESS;
}

static int rect_is_empty( const struct rectangle *r ) { return r->left >= r->right || r->top >= r->bottom; }

/* SetWindowPos has changed something about a window: where it was and is to be seen, and which part of its picture went along (WSR_OP_WINDOW_EXPOSE).
 * valid: the part of the client area that was copied - win32u moves the picture itself (window.c move_window_bits). */
static void tell_exposed( const window_data_t *wnd, unsigned int swp, unsigned int old_style, const struct rectangle *old_window,
                          const struct rectangle *old_client, const struct rectangle *valid, unsigned int paint_flags )
{
    const struct rectangle *now = &wnd->window_rect;
    const window_data_t *parent = find_window( wnd->parent );
    int top = wnd->parent == desktop_window, dx = now->left - old_window->left, dy = now->top - old_window->top;
    struct rectangle r[3];                  /* was, is, kept */
    wsr_window_paint_info_t info;

    memset( r, 0, sizeof(r) );
    memset( &info, 0, sizeof(info) );
    if ((old_style & WS_VISIBLE) && !(top && (old_style & WS_MINIMIZE))) r[0] = *old_window;
    if ((wnd->style & WS_VISIBLE) && !(top && (wnd->style & WS_MINIMIZE))) r[1] = *now;
    if (rect_is_empty( &r[0] ) && rect_is_empty( &r[1] )) return;
    if (!rect_is_empty( &r[0] ) && !rect_is_empty( &r[1] ) && !(swp & (SWP_NOCOPYBITS | SWP_SHOWWINDOW | SWP_HIDEWINDOW)))
    {
        if (now->right - now->left != old_window->right - old_window->left || now->bottom - now->top != old_window->bottom - old_window->top ||
            wnd->client_rect.left - old_client->left != dx || wnd->client_rect.right - old_client->right != dx ||
            wnd->client_rect.top - old_client->top != dy || wnd->client_rect.bottom - old_client->bottom != dy) r[2] = *valid;
        else if (!(swp & SWP_FRAMECHANGED))
        {
            const window_data_t *desktop = top ? find_window( desktop_window ) : NULL;

            if (!dx && !dy) return;
            if (desktop && old_window->left >= desktop->client_rect.left && old_window->top >= desktop->client_rect.top &&
                old_window->right <= desktop->client_rect.right && old_window->bottom <= desktop->client_rect.bottom) return;    /* it takes its whole picture along */
            r[2] = *now;
        }
        else r[2] = *valid;                 /* a new frame: only what is inside stays (updbox.c) */
    }
    info.window = (uint32_t)wnd->handle;
    info.paint_flags = paint_flags;
    win32srv_window_paint_tell( WSR_OP_WINDOW_EXPOSE, &info, (const wsr_rect_t *)r, 3 );
}

static unsigned int handle_set_window_pos( struct __server_request_info *info )
{
    struct set_window_pos_request *req = &info->u.req.set_window_pos_request;
    struct set_window_pos_reply *reply = &info->u.reply.set_window_pos_reply;

    window_data_t *wnd = find_window( req->handle );
    if (!wnd) return handle_set_window_pos_server_only( info );

    unsigned int swp = req->swp_flags;

    /* Read ALL req fields before reply overwrites the union */
    struct rectangle new_window = req->window;
    struct rectangle new_client = req->client;
    struct rectangle new_visible = new_window;
    struct rectangle new_surface = new_window;
    struct rectangle old_window = wnd->window_rect;
    struct rectangle old_client = wnd->client_rect;
    struct rectangle valid = { 0, 0, 0, 0 };
    unsigned short paint_flags = req->paint_flags;
    user_handle_t handle = req->handle;
    user_handle_t previous = req->previous;
    unsigned int old_style = wnd->style;
    int server_knows = server_paints();
    window_data_t *parent_wnd = find_window( wnd->parent );
    int combo_related = window_is_combo_related( wnd );
    int repaint_changed = 0;
    int around_hidden = server_counts() && window_hidden( wnd->parent );     /* nothing of it is on the screen, before and after */

    if (combo_related)
    {
        char cls_name[64];
        char parent_cls_name[64];
        WINE_COMBO_LOGF("setpos begin hwnd=%x class=%s parent=%x parent_class=%s swp=0x%x show=%d hide=%d noactivate=%d nomove=%d nosize=%d parent_is_desktop=%d old_win=(%d,%d)-(%d,%d) req_win=(%d,%d)-(%d,%d) req_client=(%d,%d)-(%d,%d)",
                        (unsigned)handle,
                        window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                        (unsigned)wnd->parent,
                        window_class_debug_name( parent_wnd, parent_cls_name, sizeof(parent_cls_name) ),
                        swp,
                        !!(swp & SWP_SHOWWINDOW),
                        !!(swp & SWP_HIDEWINDOW),
                        !!(swp & SWP_NOACTIVATE),
                        !!(swp & SWP_NOMOVE),
                        !!(swp & SWP_NOSIZE),
                        wnd->parent == desktop_window,
                        wnd->window_rect.left, wnd->window_rect.top,
                        wnd->window_rect.right, wnd->window_rect.bottom,
                        new_window.left, new_window.top,
                        new_window.right, new_window.bottom,
                        new_client.left, new_client.top,
                        new_client.right, new_client.bottom);
    }
    dialog_log_rects( "setpos_begin", wnd, &new_window, &new_client, swp );

    if (info->data_count > 0 && info->data[0].size >= sizeof(struct rectangle))
    {
        const struct rectangle *extra_rects = info->data[0].ptr;
        unsigned int extra_count = info->data[0].size / sizeof(struct rectangle);

        new_visible = extra_rects[0];
        new_surface = (extra_count >= 2) ? extra_rects[1] : new_visible;
        if (extra_count >= 3) valid = extra_rects[2];
    }

    /* Wine sends child rectangles relative to the parent client area.
     * The shim keeps absolute rectangles so painting and hit-testing can
     * share a single coordinate space. */
    if (parent_wnd && wnd->parent != desktop_window && !window_is_dropdown_list( wnd, parent_wnd ))
    {
        int dx = parent_wnd->client_rect.left;
        int dy = parent_wnd->client_rect.top;

        offset_rect( &new_window, dx, dy );
        offset_rect( &new_client, dx, dy );
        offset_rect( &new_visible, dx, dy );
        offset_rect( &new_surface, dx, dy );
        if (!rect_is_empty( &valid )) offset_rect( &valid, dx, dy );
    }
    else if (!parent_wnd && wnd->parent && wnd->parent != desktop_window && wnd->parent != message_window)
    {
        /* The parent belongs to another process (a browser's window inside its host's window:
         * WebView2, plug-in hosts).  It is not in this process's window list; the server knows its
         * client area.  Without the offset the child kept its parent-relative numbers as screen
         * coordinates: outside its parent, so it had no visible region and was never painted. */
        wsr_window_rects_info_t parent_rects;
        uint32_t rects_status = 0;

        memset( &parent_rects, 0, sizeof(parent_rects) );
        if (win32srv_window_rects_get( wnd->parent, &parent_rects, &rects_status ) == 0 &&
            rects_status == STATUS_SUCCESS && parent_rects.present)
        {
            struct rectangle parent_client;
            rect_from_server( &parent_client, &parent_rects.client_rect );
            offset_rect( &new_window, parent_client.left, parent_client.top );
            offset_rect( &new_client, parent_client.left, parent_client.top );
            offset_rect( &new_visible, parent_client.left, parent_client.top );
            offset_rect( &new_surface, parent_client.left, parent_client.top );
            if (!rect_is_empty( &valid )) offset_rect( &valid, parent_client.left, parent_client.top );
        }
    }
    dialog_log_rects( "setpos_after_parent_offset", wnd, &new_window, &new_client, swp );

    if (swp & SWP_SHOWWINDOW)
    {
        wnd->style |= WS_VISIBLE;
        if (!around_hidden && !server_knows)
        {
            repaint_changed |= invalidate_window_for_repaint( wnd );
            repaint_changed |= invalidate_parent_chain_for_repaint( wnd );
        }
    }
    if (swp & SWP_HIDEWINDOW)
    {
        wnd->style &= ~WS_VISIBLE;
        /* Hiding a child leaves stale pixels in the parent's surface bitmap.
         * Invalidate the parent so its next paint covers the freed area —
         * invisible children no longer clip the parent's visible region. */
        if (wnd->parent && wnd->parent != desktop_window && !around_hidden && !server_knows) {
            if (parent_wnd) {
                mark_window_update_whole( parent_wnd );
                parent_wnd->needs_erase = 1;
            }
            repaint_changed |= invalidate_parent_chain_for_repaint( wnd );
        }
    }
    if (!(swp & SWP_NOZORDER))
    {
        if (previous == SERVER_HWND_TOPMOST || previous == SERVER_HWND_TOPMOST_16)
            wnd->ex_style |= WS_EX_TOPMOST;
        else if (previous == SERVER_HWND_NOTOPMOST ||
                 previous == SERVER_HWND_NOTOPMOST_16 ||
                 previous == SERVER_HWND_BOTTOM)
            wnd->ex_style &= ~WS_EX_TOPMOST;

        {
            unsigned int zorder_status = set_window_z_order( wnd, previous );
            if (zorder_status != STATUS_SUCCESS)
            {
                return zorder_status;
            }
        }

    }

    /* Always store the rects — by the time the request reaches the server,
     * Wine has already computed the final window/client rectangles.
     * The SWP_NOMOVE/SWP_NOSIZE flags are for the client-side API, not the server. */
    {
        wsr_window_info_t server_info;
        wsr_window_info_t server_reply;
        wsr_window_meta_info_t server_meta;
        uint32_t status;

        /* Both replies only echoed what we sent (parent/owner_tid and
         * style/ex_style are stored verbatim by the server), so these are
         * fire-and-forget; the server queue is FIFO per process, later
         * requests see the new state. */
        (void)server_meta; (void)server_reply; (void)status;
        if (!(wnd->srv_known & SRV_PARENT) || wnd->srv_parent != wnd->parent || wnd->srv_tid != wnd->owner_tid)
        {
            win32srv_window_meta_set_noreply( handle, wnd->parent, 0,
                                              (uint32_t)wnd->owner_tid,
                                              WSR_WINDOW_META_PARENT |
                                              WSR_WINDOW_META_OWNER_TID );
            wnd->srv_parent = wnd->parent;
            wnd->srv_tid = wnd->owner_tid;
            wnd->srv_known |= SRV_PARENT;
        }
        if (!(wnd->srv_known & SRV_STYLE) || wnd->srv_style != wnd->style || wnd->srv_ex_style != wnd->ex_style)
        {
            fill_server_window_info( &server_info, wnd );
            if (win32srv_window_info_set_noreply( &server_info,
                                                  WSR_WINDOW_INFO_STYLE | WSR_WINDOW_INFO_EX_STYLE ) < 0)
            {
                DbgPrint("[SHIM] set_window_pos info server-unavailable hwnd=%x\n",
                         (unsigned)handle);
                return STATUS_NOT_IMPLEMENTED;
            }
            wnd->srv_style = wnd->style;
            wnd->srv_ex_style = wnd->ex_style;
            wnd->srv_known |= SRV_STYLE;
        }
    }

    wnd->window_rect = new_window;
    wnd->client_rect = new_client;
    wnd->visible_rect = new_visible;
    wnd->surface_rect = new_surface;
    if (window_is_dialog_probe( wnd ))
    {
        char cls_name[64];
        WINE_DIALOG_LOGF("setpos_store_pre_sync hwnd=%x class=%s swp=0x%x win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) visible=(%d,%d)-(%d,%d) surface=(%d,%d)-(%d,%d) old_client=(%d,%d)-(%d,%d)",
                         (unsigned)handle,
                         window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                         swp,
                         wnd->window_rect.left, wnd->window_rect.top,
                         wnd->window_rect.right, wnd->window_rect.bottom,
                         wnd->client_rect.left, wnd->client_rect.top,
                         wnd->client_rect.right, wnd->client_rect.bottom,
                         wnd->visible_rect.left, wnd->visible_rect.top,
                         wnd->visible_rect.right, wnd->visible_rect.bottom,
                         wnd->surface_rect.left, wnd->surface_rect.top,
                         wnd->surface_rect.right, wnd->surface_rect.bottom,
                         old_client.left, old_client.top,
                         old_client.right, old_client.bottom);
    }
    if (!server_knows)
        offset_window_update_rects( wnd, new_client.left - old_client.left,
                                    new_client.top - old_client.top );
    {
        unsigned int rect_status;

        rect_status = offset_descendant_window_rects( handle,
                                                      new_client.left - old_client.left,
                                                      new_client.top - old_client.top );
        if (rect_status != STATUS_SUCCESS)
        {
            return rect_status;
        }
        rect_status = sync_server_window_rects( "set_window_pos", wnd );
        if (rect_status != STATUS_SUCCESS)
        {
            return rect_status;
        }
        if (window_is_dialog_probe( wnd ))
        {
            char cls_name[64];
            WINE_DIALOG_LOGF("setpos_synced hwnd=%x class=%s status=0x%x win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d)",
                             (unsigned)handle,
                             window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                             rect_status,
                             wnd->window_rect.left, wnd->window_rect.top,
                             wnd->window_rect.right, wnd->window_rect.bottom,
                             wnd->client_rect.left, wnd->client_rect.top,
                             wnd->client_rect.right, wnd->client_rect.bottom);
        }
    }

    if (combo_related)
    {
        char cls_name[64];
        WINE_COMBO_LOGF("setpos store hwnd=%x class=%s visible=%d style=0x%x ex=0x%x win=(%d,%d)-(%d,%d) client=(%d,%d)-(%d,%d) surface_parent=%x",
                        (unsigned)handle,
                        window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                        !!(wnd->style & WS_VISIBLE),
                        wnd->style,
                        wnd->ex_style,
                        wnd->window_rect.left, wnd->window_rect.top,
                        wnd->window_rect.right, wnd->window_rect.bottom,
                        wnd->client_rect.left, wnd->client_rect.top,
                        wnd->client_rect.right, wnd->client_rect.bottom,
                        (unsigned)(find_surface_window( wnd ) ? find_surface_window( wnd )->handle : 0));
    }

    /* The window needs painting - but not a minimized one, and not a top-level window that only went elsewhere on the screen or in front of others: it has a picture of its
     * own, which the window manager puts together with the others.  (Until 2026-12-24 every click on a window that brought it to the front made its
     * program draw all of it again.) */
    if (server_knows)
    {
        if (!(swp & SWP_NOREDRAW) && !around_hidden)
            tell_exposed( wnd, swp, old_style, &old_window, &old_client, &valid, paint_flags );
    }
    else if (!(swp & 0x0008) &&     /* not SWP_NOREDRAW */
        !(server_counts() && (around_hidden || !(wnd->style & WS_VISIBLE))) &&       /* it is marked when it is shown */
        !(wnd->parent == desktop_window && (wnd->style & WS_MINIMIZE)) &&
        !(wnd->parent == desktop_window && (old_style & wnd->style & WS_VISIBLE) &&
          !(swp & (SWP_SHOWWINDOW | SWP_HIDEWINDOW | SWP_FRAMECHANGED | 0x8000 /* SWP_STATECHANGED */)) &&
          old_window.right - old_window.left == wnd->window_rect.right - wnd->window_rect.left &&
          old_window.bottom - old_window.top == wnd->window_rect.bottom - wnd->window_rect.top &&
          old_client.left - old_window.left == wnd->client_rect.left - wnd->window_rect.left &&
          old_client.top - old_window.top == wnd->client_rect.top - wnd->window_rect.top &&
          old_client.right - old_window.left == wnd->client_rect.right - wnd->window_rect.left &&
          old_client.bottom - old_window.top == wnd->client_rect.bottom - wnd->window_rect.top)) {
        unsigned int paint_status;

        mark_window_update_whole( wnd );
        wnd->needs_erase = 1;
        wnd->needs_ncpaint = 1;
        paint_status = sync_server_window_paint( "set_window_pos", wnd );
        if (paint_status != STATUS_SUCCESS)
        {
            return paint_status;
        }
        repaint_changed = 1;
    }
    if (!server_knows && !(swp & 0x0008) && /* not SWP_NOREDRAW */
        (old_style & WS_VISIBLE) &&
        (wnd->style & WS_CHILD) && !around_hidden &&
        !server_rect_equal( &old_window, &wnd->window_rect ))
        repaint_changed |= invalidate_parent_chain_for_repaint( wnd );

    reply->new_style = wnd->style;
    reply->new_ex_style = wnd->ex_style;
    /* surface_win tells Wine which window owns the rendering surface. Child
     * HWNDs render into their top-level parent surface, not a separate host. */
    {
        window_data_t *surface_wnd = find_surface_window( wnd );
        reply->surface_win = surface_wnd ? surface_wnd->handle : handle;
    }
    return 0;
}

static unsigned int handle_get_window_text( struct __server_request_info *info )
{
    struct get_window_text_request *req = &info->u.req.get_window_text_request;
    struct get_window_text_reply *reply = &info->u.reply.get_window_text_reply;
    user_handle_t req_handle = req->handle;
    data_size_t max_reply = info->u.req.request_header.reply_size;
    wsr_window_text_info_t server_text;
    uint32_t status;

    if (win32srv_window_text_get( req_handle, info->reply_data,
                                  (uint32_t)max_reply,
                                  &server_text, &status ) == 0)
    {
        reply->length = server_text.length;
        info->u.reply.reply_header.reply_size =
            (status == STATUS_SUCCESS) ? server_text.copied : 0;
        return status;
    }

    DbgPrint("[SHIM] get_window_text server-unavailable hwnd=%x\n",
             (unsigned)req_handle);
    reply->length = 0;
    info->u.reply.reply_header.reply_size = 0;
    return STATUS_NOT_IMPLEMENTED;
}

unsigned int myos_offset_local_hits;
int myos_win32u_get_windows_offset_fast( user_handle_t from, user_handle_t to,
                                         int *x, int *y, int *mirror )
{
    wsr_window_offset_info_t offset;
    uint32_t status;

    if (x) *x = 0;
    if (y) *y = 0;
    if (mirror) *mirror = 0;

    /* The server answers with client_rect.left/top(from) - client_rect.left/top(to)
     * (window_offset_client_origin); for windows of this process those rects
     * are exactly what we last sent it, so compute locally. */
    {
        window_data_t *fw = from ? find_window( from ) : NULL;
        window_data_t *tw = to ? find_window( to ) : NULL;
        if ((!from || (fw && fw->owner_tid && window_belongs_to_current_process( from ))) &&
            (!to || (tw && tw->owner_tid && window_belongs_to_current_process( to ))))
        {
            int lx = (fw ? fw->client_rect.left : 0) - (tw ? tw->client_rect.left : 0);
            int ly = (fw ? fw->client_rect.top : 0) - (tw ? tw->client_rect.top : 0);
#if MYOS_PARENT_OWNER_VERIFY
            static unsigned verify_n, mismatch_n;
            if (verify_n < 3000)
            {
                verify_n++;
                if (win32srv_window_offset_get( from, to, &offset, &status ) == 0 &&
                    status == STATUS_SUCCESS && (offset.x != lx || offset.y != ly) && mismatch_n < 30)
                {
                    char buf[160];
                    mismatch_n++;
                    snprintf( buf, sizeof(buf), "[SHIM-OFFSET-MISMATCH] from=%x to=%x local=(%d,%d) server=(%d,%d)\n",
                              (unsigned)from, (unsigned)to, lx, ly, offset.x, offset.y );
                    shim_raw_print( buf );
                }
            }
#endif
            myos_offset_local_hits++;
            if (x) *x = lx;
            if (y) *y = ly;
            return STATUS_SUCCESS;
        }
    }

    if (win32srv_window_offset_get( from, to, &offset, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;

    if (offset.from_rects.present)
    {
        window_data_t *from_wnd = find_window( from );
        if (from_wnd) apply_server_window_rects( from_wnd, &offset.from_rects );
    }
    if (offset.to_rects.present)
    {
        window_data_t *to_wnd = find_window( to );
        if (to_wnd) apply_server_window_rects( to_wnd, &offset.to_rects );
    }

    if (x) *x = offset.x;
    if (y) *y = offset.y;
    return STATUS_SUCCESS;
}

static unsigned int handle_get_windows_offset( struct __server_request_info *info )
{
    struct get_windows_offset_request *req = &info->u.req.get_windows_offset_request;
    struct get_windows_offset_reply *reply = &info->u.reply.get_windows_offset_reply;
    int x = 0, y = 0, mirror = 0;
    unsigned int status;

    memset( reply, 0, sizeof(*reply) );
    status = myos_win32u_get_windows_offset_fast( req->from, req->to,
                                                  &x, &y, &mirror );
    if (status != STATUS_SUCCESS)
    {
        if (status == STATUS_NOT_IMPLEMENTED)
            DbgPrint("[SHIM] get_windows_offset server-unavailable from=%x to=%x\n",
                     (unsigned)req->from, (unsigned)req->to);
        return status;
    }

    reply->x = x;
    reply->y = y;
    reply->mirror = mirror;
    return 0;
}

/* Resolve the parent chain from the local window table.  Every window in the
 * chain must belong to this process (the shim mirrors parent changes it makes
 * itself into window_data_t and to the server), the chain ends at the desktop
 * window.  Anything else (foreign windows, unknown parent) goes to the server.
 * list_window_parents() in this Wine version always asks the server, and it
 * sits under is_window_visible/map_window_points/..., which made
 * WINDOW_PARENTS_GET 40% of all server requests during a Delphi app start. */
#define MYOS_PARENTS_VERIFY 0
unsigned int myos_parents_local_hits, myos_parents_local_misses;
static int local_window_parents( user_handle_t hwnd, user_handle_t *out,
                                 unsigned max, unsigned *count )
{
    window_data_t *wnd = find_window( hwnd );
    user_handle_t current;
    unsigned n = 0, guard = 0;

    if (!wnd || !desktop_window || hwnd == desktop_window) return 0;
    if (!window_belongs_to_current_process( hwnd )) return 0;
    current = wnd->parent;
    if (!current) return 0;
    while (current)
    {
        if (++guard > 64) return 0;
        if (n < max) out[n] = current;
        n++;
        if (current == desktop_window) break;
        wnd = find_window( current );
        if (!wnd || !window_belongs_to_current_process( current )) return 0;
        current = wnd->parent;
    }
    *count = n;
    return 1;
}

static unsigned int handle_get_window_parents( struct __server_request_info *info )
{
    struct get_window_parents_request *req = &info->u.req.get_window_parents_request;
    struct get_window_parents_reply *reply = &info->u.reply.get_window_parents_reply;
    user_handle_t *out = (user_handle_t *)info->reply_data;
    data_size_t max_reply = 0;
    unsigned count = 0;

    if (info->reply_data && info->u.req.request_header.reply_size >= sizeof(user_handle_t))
        max_reply = info->u.req.request_header.reply_size / sizeof(user_handle_t);

    if (req->handle != desktop_window && max_reply &&
        local_window_parents( req->handle, out, (unsigned)max_reply, &count ))
    {
#if MYOS_PARENTS_VERIFY
        static unsigned verify_n, mismatch_n;
        if (verify_n < 4000)
        {
            uint32_t srv[64];
            wsr_window_parents_info_t sp;
            uint32_t status;
            unsigned cmp = count < max_reply ? count : (unsigned)max_reply;
            int bad = 0;
            verify_n++;
            if (win32srv_window_parents_get( req->handle, srv, 64, &sp, &status ) == 0 &&
                status == STATUS_SUCCESS && sp.present)
            {
                if (sp.count != count) bad = 1;
                if (cmp > 64) cmp = 64;
                for (unsigned i = 0; i < cmp && i < sp.copied && !bad; i++)
                    if (srv[i] != out[i]) bad = 1;
            }
            else bad = 2;
            if (bad && mismatch_n < 30)
            {
                char buf[200];
                mismatch_n++;
                snprintf( buf, sizeof(buf),
                          "[SHIM-PARENTS-MISMATCH] hwnd=%x local n=%u [%x %x %x] server n=%u copied=%u [%x %x %x] st=%x bad=%d\n",
                          (unsigned)req->handle, count, count > 0 ? (unsigned)out[0] : 0,
                          count > 1 ? (unsigned)out[1] : 0, count > 2 ? (unsigned)out[2] : 0,
                          sp.count, sp.copied, sp.copied > 0 ? srv[0] : 0,
                          sp.copied > 1 ? srv[1] : 0, sp.copied > 2 ? srv[2] : 0,
                          (unsigned)status, bad );
                shim_raw_print( buf );
            }
        }
#endif
        myos_parents_local_hits++;
        reply->count = count;
        info->u.reply.reply_header.reply_size =
            (count < max_reply ? count : (unsigned)max_reply) * sizeof(user_handle_t);
        return 0;
    }
    myos_parents_local_misses++;
    return handle_get_window_parents_server( info );
}

static unsigned int handle_get_window_parents_server( struct __server_request_info *info )
{
    struct get_window_parents_request *req = &info->u.req.get_window_parents_request;
    struct get_window_parents_reply *reply = &info->u.reply.get_window_parents_reply;
    user_handle_t req_handle = req->handle;
    user_handle_t *out = (user_handle_t *)info->reply_data;
    data_size_t max_reply = 0;
    wsr_window_parents_info_t server_parents;
    uint32_t status;

    if (info->reply_data && info->u.req.request_header.reply_size >= sizeof(user_handle_t))
        max_reply = info->u.req.request_header.reply_size / sizeof(user_handle_t);

    if (req_handle == desktop_window)
    {
        reply->count = 0;
        info->u.reply.reply_header.reply_size = 0;
        return 0;
    }

    if (win32srv_window_parents_get( req_handle, (uint32_t *)out,
                                     (uint32_t)max_reply,
                                     &server_parents, &status ) < 0)
    {
        DbgPrint("[SHIM] get_window_parents server-unavailable hwnd=%x\n",
                 (unsigned)req_handle);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (status != STATUS_SUCCESS) return status;
    if (!server_parents.present) return STATUS_INVALID_HANDLE;

    reply->count = server_parents.count;
    info->u.reply.reply_header.reply_size =
        server_parents.copied * sizeof(user_handle_t);

    if (MYOS_WINE_HOTPATH_LOG_ENABLED) {
        static int gwp_log = 0;
        if (gwp_log < 40)
        {
            char buf[128];
            gwp_log++;
            snprintf( buf, sizeof(buf),
                      "[SHIM] get_window_parents hwnd=%x count=%u first=%x\n",
                      (unsigned)req->handle, server_parents.count,
                      server_parents.copied ? (unsigned)out[0] : 0 );
            myos_print( buf );
        }
    }

    return 0;
}

static unsigned int handle_get_class_windows( struct __server_request_info *info )
{
    struct get_class_windows_request *req = &info->u.req.get_class_windows_request;
    struct get_class_windows_reply *reply = &info->u.reply.get_class_windows_reply;
    user_handle_t *out = info->reply_data;
    data_size_t max_reply = info->u.req.request_header.reply_size / sizeof(user_handle_t);
    class_data_t *cls = NULL;
    user_handle_t expected_parent = req->parent ? req->parent : desktop_window;
    unsigned int copied = 0;
    wsr_window_children_info_t server_info;
    uint32_t status = 0;
    uint32_t atom;
    int failed = 0;

    if (info->data_count > 0 && info->data[0].size > 0)
    {
        /* the server goes by the name of the class behind the number: any class with that name will do */
        cls = info->data[0].size <= sizeof(classes[0].name) ? find_class_by_base_name( info->data[0].ptr, info->data[0].size ) : NULL;
    }

    atom = cls ? (uint32_t)cls->atom : (uint32_t)req->atom;
    if (info->data_count && info->data[0].size > 0 && !atom)
    {
        /* a class this process never registered: FindWindow looks for another program's
         * window (a second instance handing its command line to the first).  Only the
         * atom is taken, the foreign class is not mirrored into this process. */
        uint8_t srv_name[WSR_CLASS_NAME_BYTES];
        wsr_class_info_t srv_info;
        uint32_t qstatus = 0;

        memset( &srv_info, 0, sizeof(srv_info) );
        if (win32srv_class_query( 0, WSR_CLASS_QUERY_ANY_PROCESS, info->data[0].ptr,
                                  (uint32_t)info->data[0].size, srv_name, sizeof(srv_name),
                                  &srv_info, &qstatus ) >= 0 && qstatus == STATUS_SUCCESS)
            atom = srv_info.atom;
    }
    if (info->data_count && !atom)
    {
        reply->count = 0;
        info->u.reply.reply_header.reply_size = 0;
        return STATUS_SUCCESS;
    }

    for (uint32_t page = 0; page < 0x10000; page++)             /* page by page, like window_list_pages */
    {
        uint32_t room = (uint32_t)max_reply - copied < WSR_WINDOW_LIST_PAGE ? (uint32_t)max_reply - copied : WSR_WINDOW_LIST_PAGE;

        if (win32srv_window_class_windows( req->parent || req->child ? (uint32_t)expected_parent : 0,      /* 0, 0 = FindWindow: also the windows without a picture */
                                           (uint32_t)req->child, atom | (page << WSR_WINDOW_LIST_PAGE_SHIFT),
                                           room ? (uint32_t *)out + copied : NULL, room,
                                           &server_info, &status ) != 0)
        {
            failed = 1;
            break;
        }
        if (status != WSR_STATUS_SUCCESS && status != WSR_STATUS_BUFFER_TOO_SMALL) break;
        copied += server_info.copied < room ? server_info.copied : room;
        if (status == WSR_STATUS_SUCCESS || copied >= max_reply || !server_info.copied) break;
    }
    if (!failed)
    {
        server_info.copied = copied;
        if (status == WSR_STATUS_SUCCESS ||
            status == WSR_STATUS_BUFFER_TOO_SMALL)
        {
            copied = server_info.copied;
            if (copied > max_reply) copied = (unsigned int)max_reply;
            reply->count = server_info.count;
            info->u.reply.reply_header.reply_size =
                copied * sizeof(user_handle_t);
        }
        else
        {
            reply->count = 0;
            info->u.reply.reply_header.reply_size = 0;
        }
        return status;
    }

    DbgPrint("[SHIM] get_class_windows server-unavailable parent=%x child=%x atom=0x%x status=%u\n",
             (unsigned)expected_parent, (unsigned)req->child, atom, status);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_window_list( struct __server_request_info *info )
{
    struct get_window_list_request *req = &info->u.req.get_window_list_request;
    struct get_window_list_reply *reply = &info->u.reply.get_window_list_reply;
    user_handle_t *out = info->reply_data;
    data_size_t max_reply = info->u.req.request_header.reply_size / sizeof(user_handle_t);
    obj_handle_t req_desktop = req->desktop;
    user_handle_t req_handle = req->handle;
    thread_id_t req_tid = req->tid;
    int req_children = req->children & 1;                        /* everything below */
    int everybody = req->children & 2;                           /* the windows of all programs (window.c build_hwnd_list) */
    wsr_window_children_info_t server_info;
    uint32_t status = WSR_STATUS_FAILED;
    uint32_t flags = 0;
    uint32_t parent = 0;
    uint32_t window = 0;

    if (req_desktop)
    {
        if (req_children)
        {
            reply->count = 0;
            info->u.reply.reply_header.reply_size = 0;
            return STATUS_SUCCESS;
        }
        parent = desktop_window;
    }
    else if (!req_handle)
    {
        parent = desktop_window;
    }
    else if (req_children)
    {
        parent = req_handle;
        flags = WSR_WINDOW_LIST_RECURSIVE;
    }
    else
    {
        window = req_handle;
        flags = WSR_WINDOW_LIST_SIBLINGS;
    }
    if (everybody) flags |= WSR_WINDOW_LIST_EVERYBODY;

    if (window_list_pages( (uint32_t)parent, (uint32_t)window, flags,
                           (uint32_t)req_tid,
                           (uint32_t *)out, (uint32_t)max_reply,
                           &server_info, &status ) < 0)
    {
        DbgPrint("[SHIM] get_window_list server-unavailable desktop=%x hwnd=%x children=%d\n",
                 (unsigned)req_desktop, (unsigned)req_handle, req_children);
        return STATUS_NOT_IMPLEMENTED;
    }

    reply->count = server_info.count;
    info->u.reply.reply_header.reply_size =
        server_info.copied * sizeof(user_handle_t);
    return status;
}

static unsigned int handle_get_window_children_from_point( struct __server_request_info *info )
{
    struct get_window_children_from_point_request *req = &info->u.req.get_window_children_from_point_request;
    struct get_window_children_from_point_reply *reply = &info->u.reply.get_window_children_from_point_reply;
    user_handle_t parent = req->parent ? req->parent : desktop_window;
    int max_reply = 0;

    if (!parent) parent = desktop_window;

    int px = req->x, py = req->y;

    if (info->reply_data && info->u.req.request_header.reply_size >= sizeof(user_handle_t))
        max_reply = info->u.req.request_header.reply_size / sizeof(user_handle_t);

    {   /* WIN32SRV works in physical pixels: a point given at another DPI is mapped (DPI-unaware callers) */
        UINT rd = myos_raw_system_dpi(), qd = req->dpi;
        if (qd && rd && qd != rd) { px = dpiw_mul( px, rd, qd ); py = dpiw_mul( py, rd, qd ); }
    }

    {
        wsr_window_children_info_t server_children;
        uint32_t server_status = WSR_STATUS_FAILED;

        if (win32srv_window_children_from_point( (uint32_t)parent,
                                                 (uint32_t)desktop_window,
                                                 px, py,
                                                 (uint32_t *)info->reply_data,
                                                 (uint32_t)max_reply,
                                                 &server_children,
                                                 &server_status ) == 0)
        {
            if (server_status == WSR_STATUS_SUCCESS)
            {
                reply->count = server_children.count;
                info->u.reply.reply_header.reply_size =
                    server_children.copied * sizeof(user_handle_t);
                MYOS_HOTPATH_DBG("[SHIM][win32srv] children_from_point parent=%x pt=(%d,%d) count=%u copied=%u\n",
                                 (unsigned)parent, req->x, req->y,
                                 server_children.count, server_children.copied);
            }
            else
            {
                reply->count = 0;
                info->u.reply.reply_header.reply_size = 0;
            }
            return server_status;
        }

        DbgPrint("[SHIM] children_from_point server-unavailable parent=%x pt=(%d,%d) status=%u\n",
                 (unsigned)parent, req->x, req->y, server_status);
        return STATUS_NOT_IMPLEMENTED;
    }
}

/* the pointer of the screen, when it has moved since this program heard of it (myos_driver.c) */
extern int myos_driver_pointer_moved_on( int *x, int *y );

static int get_server_cursor_point( int *x, int *y )
{
    wsr_cursor_info_t cursor;
    uint32_t status;

    if (x && y && myos_driver_pointer_moved_on( x, y )) return 1;
    if (x) *x = 0;
    if (y) *y = 0;
    if (win32srv_cursor_get_history( NULL, 0, &cursor, &status ) < 0 ||
        status != STATUS_SUCCESS || !cursor.count)
        return 0;
    if (x) *x = cursor.x;
    if (y) *y = cursor.y;
    return 1;
}

static user_handle_t get_window_from_server_point( int x, int y )
{
    uint32_t handles[16];
    wsr_window_children_info_t children;
    uint32_t status;
    user_handle_t parent = ensure_desktop_window_handle();

    if (!parent) parent = desktop_window;
    if (!parent) return 0;

    memset( handles, 0, sizeof(handles) );
    if (win32srv_window_children_from_point( (uint32_t)parent,
                                             (uint32_t)desktop_window,
                                             x, y, handles,
                                             sizeof(handles) / sizeof(handles[0]),
                                             &children, &status ) < 0 ||
        status != STATUS_SUCCESS || !children.copied)
        return 0;
    return (user_handle_t)handles[0];
}

static user_handle_t input_route_parent_for_window( user_handle_t handle )
{
    window_data_t *wnd;
    wsr_window_meta_info_t meta;

    if (!handle) return 0;
    wnd = find_window( handle );
    if (wnd) return wnd->parent;
    if (query_server_window_meta( handle, &meta ) == STATUS_SUCCESS)
        return (user_handle_t)meta.parent;
    return 0;
}

static int input_route_is_descendant_or_self( user_handle_t handle,
                                              user_handle_t ancestor )
{
    unsigned int guard = 0;

    if (!handle || !ancestor) return 0;
    while (handle && guard++ < 64)
    {
        if (handle == ancestor) return 1;
        handle = input_route_parent_for_window( handle );
    }
    return 0;
}

static user_handle_t get_enabled_popup_for_owner( user_handle_t owner )
{
    uint32_t handles[1];
    wsr_window_children_info_t children;
    uint32_t status;

    if (!owner) return 0;
    memset( handles, 0, sizeof(handles) );
    memset( &children, 0, sizeof(children) );
    if (win32srv_window_list( 0, (uint32_t)owner,
                              WSR_WINDOW_LIST_OWNED |
                              WSR_WINDOW_LIST_ENABLED_POPUP,
                              0, handles, 1,
                              &children, &status ) < 0)
        return 0;
    if (status != STATUS_SUCCESS && status != STATUS_BUFFER_TOO_SMALL)
        return 0;
    return children.copied ? (user_handle_t)handles[0] : 0;
}

static user_handle_t get_modal_mouse_target( user_handle_t req_win, const input_view_t *v )
{
    const input_part_t *in = input_that_counts( v, 0 );
    user_handle_t active = in->active ? in->active : v->foreground;
    user_handle_t popup;
    window_data_t *active_wnd;

    if (!req_win || !active || active == req_win)
        return 0;

    /* A caption-less popup (menu, panel, tooltip: WS_POPUP without WS_CAPTION and not a
     * dialog frame) is never modal, even while it is the active window: a press on its
     * owner belongs to the owner.  Routed to the popup, the press on Firefox's toolbar
     * was lost while one of its menus was open - the menu stayed and no other could be
     * opened (2026-11-10). */
    active_wnd = find_window( active );
    if (active_wnd && (active_wnd->style & WS_POPUP) &&
        (active_wnd->style & WS_CAPTION) != WS_CAPTION &&
        !(active_wnd->ex_style & WS_EX_DLGMODALFRAME))
        return 0;

    popup = get_enabled_popup_for_owner( req_win );
    if (popup && (popup == active || popup == v->foreground))
        return popup;

    if (!active_wnd || (active_wnd->style & WS_CHILD))
        return 0;
    if (!window_belongs_to_current_process( active ))
        return 0;
    if (active_wnd->owner != req_win &&
        !(active_wnd->ex_style & WS_EX_DLGMODALFRAME))
        return 0;
    if (v->foreground != active &&
        !input_route_is_descendant_or_self( in->focus, active ))
        return 0;

    return active;
}

static unsigned int handle_init_window_info( struct __server_request_info *info )
{
    struct init_window_info_request *req = &info->u.req.init_window_info_request;
    wsr_window_info_t server_info;
    wsr_window_info_t server_reply;
    uint32_t status;

    /* Find the window and store style info */
    window_data_t *wnd = (window_data_t *)get_user_handle_ptr(req->handle, USER_HANDLE_WINDOW);
    if (wnd) {
        fill_server_window_info( &server_info, wnd );
    }
    else
    {
        wsr_window_meta_info_t server_meta;

        if (!req->handle) return STATUS_INVALID_HANDLE;
        if (!session_window_entry( req->handle, NULL ) &&
            !server_window_meta_present( req->handle, &server_meta ))
            return STATUS_INVALID_HANDLE;
        memset( &server_info, 0, sizeof(server_info) );
        server_info.window = req->handle;
    }

    server_info.style = req->style;
    server_info.ex_style = req->ex_style;
    server_info.is_unicode = req->is_unicode;
    if (win32srv_window_info_set( &server_info,
                                  WSR_WINDOW_INFO_STYLE |
                                  WSR_WINDOW_INFO_EX_STYLE |
                                  WSR_WINDOW_INFO_UNICODE,
                                  &server_reply, &status ) < 0)
    {
        DbgPrint("[SHIM] init_window_info server-unavailable hwnd=%x\n",
                 (unsigned)req->handle);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (status != STATUS_SUCCESS) return status;
    if (wnd) apply_server_window_info( wnd, &server_reply );
    return STATUS_SUCCESS;
}

/* It never got a shape, not from here and not from another program (farshape.c: a WinUI program cuts room for its buttons
 * out of its web view's window). */
static int window_has_no_shape( const window_data_t *wnd )
{
    unsigned int news;

    if (!wnd || !(wnd->srv_known & SRV_NO_REGION)) return 0;
    return !window_news( wnd->handle, WSR_WINDOW_NEWS_SHAPE, &news ) || news == wnd->srv_shape_news;
}

static unsigned int handle_get_window_region( struct __server_request_info *info )
{
    struct get_window_region_request *req = &info->u.req.get_window_region_request;
    struct get_window_region_reply *reply = &info->u.reply.get_window_region_reply;
    window_data_t *wnd = find_window( req->window );
    data_size_t max_reply = info->u.req.request_header.reply_size;
    wsr_window_rects_info_t server_rects;
    wsr_window_region_info_t server_region;
    uint32_t rect_status;
    unsigned int server_status = 0;
    unsigned int max_rects;

    memset( &reply->visible_rect, 0, sizeof(reply->visible_rect) );
    reply->total_size = 0;
    info->u.reply.reply_header.reply_size = 0;

    if (wnd && window_place_known( wnd )) reply->visible_rect = wnd->visible_rect;
    else
    {
        unsigned int news;
        int counted = window_news( req->window, WSR_WINDOW_NEWS_PLACE, &news );

        if (win32srv_window_rects_get( req->window, &server_rects,
                                       &rect_status ) < 0)
        {
            DbgPrint("[SHIM] get_window_region rects server-unavailable hwnd=%x\n",
                     (unsigned)req->window);
            return STATUS_NOT_IMPLEMENTED;
        }
        if (rect_status != STATUS_SUCCESS) return rect_status;
        if (!server_rects.present) return STATUS_INVALID_HANDLE;

        if (wnd)
        {
            apply_server_window_rects( wnd, &server_rects );
            if (counted) window_place_note( wnd, news );
        }
        rect_from_server( &reply->visible_rect, &server_rects.visible_rect );
    }

    if (window_has_no_shape( wnd )) return STATUS_SUCCESS;
    if (req->surface)
    {
        /* MyOS hosts Wine's top-level DIB in a WM canvas. Returning a
         * server-side surface clip here makes the driver clip canvas flushes
         * with server/window coordinates and can leave large parts of the
         * DIB surface stale. Keep the surface clip full; DC/update regions
         * are still clipped centrally before drawing into the DIB. */
        reply->total_size = 0;
        return 0;
    }

    max_rects = info->reply_data ? max_reply / sizeof(struct rectangle) : 0;
    if (win32srv_window_region_get( req->window,
                                    (wsr_rect_t *)info->reply_data,
                                    max_rects, &server_region,
                                    &server_status ) == 0)
    {
        reply->total_size = server_region.total * sizeof(struct rectangle);
        info->u.reply.reply_header.reply_size =
            server_region.copied * sizeof(struct rectangle);
        return server_status;
    }

    DbgPrint("[SHIM] get_window_region server-unavailable hwnd=%x\n",
             (unsigned)req->window);
    return STATUS_NOT_IMPLEMENTED;
}

int myos_win32u_get_window_region_fast( user_handle_t window, int surface,
                                        struct rectangle *visible_rect,
                                        struct rectangle *rects,
                                        data_size_t max_reply,
                                        data_size_t *total_size,
                                        data_size_t *reply_size )
{
    window_data_t *wnd = find_window( window );
    wsr_window_rects_info_t server_rects;
    wsr_window_region_info_t server_region;
    data_size_t total = 0;
    data_size_t copied = 0;
    uint32_t status;
    uint32_t max_rects;

    if (visible_rect) memset( visible_rect, 0, sizeof(*visible_rect) );
    if (total_size) *total_size = 0;
    if (reply_size) *reply_size = 0;
    if (!window) return STATUS_INVALID_HANDLE;

    if (wnd && wnd->owner_tid && window_belongs_to_current_process( window ))
    {
        /* own window: the server's rects are the ones this process sent */
        if (visible_rect) *visible_rect = wnd->visible_rect;
    }
    else
    {
        if (win32srv_window_rects_get( window, &server_rects, &status ) < 0)
        {
            DbgPrint("[SHIM] get_window_region_fast rects server-unavailable hwnd=%x\n",
                     (unsigned)window);
            return STATUS_NOT_IMPLEMENTED;
        }
        if (status != STATUS_SUCCESS) return status;
        if (!server_rects.present) return STATUS_INVALID_HANDLE;

        if (wnd) apply_server_window_rects( wnd, &server_rects );
        if (visible_rect) rect_from_server( visible_rect, &server_rects.visible_rect );
    }

    if (surface) return 0;
    if (window_has_no_shape( wnd )) return STATUS_SUCCESS;

    max_rects = rects ? max_reply / sizeof(struct rectangle) : 0;
    if (win32srv_window_region_get( window, (wsr_rect_t *)rects,
                                    max_rects, &server_region,
                                    &status ) < 0)
    {
        DbgPrint("[SHIM] get_window_region_fast server-unavailable hwnd=%x\n",
                 (unsigned)window);
        return STATUS_NOT_IMPLEMENTED;
    }

    total = server_region.total * sizeof(struct rectangle);
    copied = server_region.copied * sizeof(struct rectangle);
    if (total_size) *total_size = total;
    if (reply_size) *reply_size = copied;
    if (status == STATUS_BUFFER_OVERFLOW && (!rects || !max_rects))
        return STATUS_SUCCESS;
    return status;
}

static unsigned int redraw_server_window_no_cache( user_handle_t window,
                                                   unsigned int flags,
                                                   const struct rectangle *rects,
                                                   unsigned int rect_count );

static unsigned int set_window_region_server( user_handle_t window,
                                              const struct rectangle *rects,
                                              unsigned int count, int redraw )
{
    window_data_t *wnd = find_window( window );
    unsigned int status = 0;

    status = validate_server_window_write_target( window );
    if (status != STATUS_SUCCESS) return status;
    if (wnd) wnd->srv_known &= ~SRV_NO_REGION;

    if (win32srv_window_region_set( window, redraw, (const wsr_rect_t *)rects,
                                    count, NULL, &status ) < 0)
    {
        DbgPrint("[SHIM] set_window_region server-unavailable hwnd=%x rects=%u\n",
                 (unsigned)window, count);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (status != WSR_STATUS_SUCCESS) return status;

    if (server_paints())        /* it knows what is to be painted now (win32srv.c window_region_expose) */
        return STATUS_SUCCESS;
    if (redraw && wnd)
    {
        unsigned int paint_status;

        mark_window_update_whole( wnd );
        wnd->needs_erase = 1;
        paint_status = sync_server_window_paint( "set_window_region", wnd );
        if (paint_status != STATUS_SUCCESS) return paint_status;
    }
    else if (redraw)
    {
        return redraw_server_window_no_cache( window,
                                              0x0001 /* RDW_INVALIDATE */ |
                                              0x0004 /* RDW_ERASE */ |
                                              0x0400 /* RDW_FRAME */,
                                              NULL, 0 );
    }
    return 0;
}

static unsigned int handle_set_window_region( struct __server_request_info *info )
{
    struct set_window_region_request *req = &info->u.req.set_window_region_request;
    unsigned int count = 0;
    const struct rectangle *rects = NULL;

    if (info->data_count > 0 && info->data[0].size >= sizeof(struct rectangle))
    {
        count = info->data[0].size / sizeof(struct rectangle);
        rects = info->data[0].ptr;
    }

    return set_window_region_server( req->window, rects, count, req->redraw );
}

int myos_win32u_set_window_region_fast( user_handle_t window,
                                        const struct rectangle *rects,
                                        unsigned int count, int redraw )
{
    if (!shim_initialized) myos_server_shim_init();
    return set_window_region_server( window, rects, count, redraw );
}

/* ========================================================================
 * Painting: get_visible_region, get_update_region, redraw_window
 * ======================================================================== */

static unsigned int redraw_server_window_no_cache( user_handle_t window,
                                                   unsigned int flags,
                                                   const struct rectangle *rects,
                                                   unsigned int rect_count )
{
    struct user_entry entry;
    wsr_window_meta_info_t meta;
    wsr_window_paint_info_t paint;
    wsr_window_paint_info_t reply;
    uint32_t server_status = STATUS_SUCCESS;
    unsigned int send_rect_count = 0;
    struct rectangle *mapped_rects = NULL;
    int has_session;

    has_session = session_window_entry( window, &entry );
    memset( &meta, 0, sizeof(meta) );
    if (has_session)
    {
        meta.window = (uint32_t)window;
        meta.owner_tid = entry.tid;
        meta.present = 1;
    }
    else if (query_server_window_meta( window, &meta ) != STATUS_SUCCESS)
    {
        return STATUS_SUCCESS;
    }
    if (win32srv_window_paint_get( window, &paint, &server_status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (server_status != STATUS_SUCCESS &&
        !(has_session && server_status == STATUS_ACCESS_DENIED))
        return server_status;

    if (server_status == STATUS_ACCESS_DENIED || !paint.present)
    {
        memset( &paint, 0, sizeof(paint) );
        paint.window = (uint32_t)window;
    }
    if (!paint.owner_tid && meta.owner_tid)
        paint.owner_tid = meta.owner_tid;

    if (flags & 0x0001 /* RDW_INVALIDATE */)
    {
        paint.needs_update = 1;
        if (rects && rect_count && rect_count <= WSR_WINDOW_PAINT_MAX_RECTS)
            send_rect_count = rect_count;
    }
    if (flags & 0x0400 /* RDW_FRAME */) paint.needs_ncpaint = 1;
    if (flags & 0x0004 /* RDW_ERASE */) paint.needs_erase = 1;
    if (flags & 0x0008 /* RDW_VALIDATE */)
    {
        paint.needs_update = 0;
        paint.needs_ncpaint = 0;
        send_rect_count = 0;
    }
    if (flags & 0x0020 /* RDW_NOERASE */) paint.needs_erase = 0;
    if (flags & 0x0002 /* RDW_INTERNALPAINT */)
    {
        paint.needs_update = 1;
        send_rect_count = 0;
    }

    if (send_rect_count)
    {
        wsr_window_rects_info_t rects_info;
        uint32_t rect_status;

        if (win32srv_window_rects_get( window, &rects_info, &rect_status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (rect_status == STATUS_ACCESS_DENIED)
            send_rect_count = 0;
        else if (rect_status != STATUS_SUCCESS)
            return rect_status;
        if (send_rect_count && !rects_info.present)
            return STATUS_INVALID_HANDLE;

        if (send_rect_count)
        {
            mapped_rects = malloc( send_rect_count * sizeof(*mapped_rects) );
            if (!mapped_rects)
                return STATUS_NO_MEMORY;

            for (unsigned int i = 0; i < send_rect_count; i++)
            {
                int tmp;

                mapped_rects[i] = rects[i];
                if (mapped_rects[i].left > mapped_rects[i].right)
                {
                    tmp = mapped_rects[i].left;
                    mapped_rects[i].left = mapped_rects[i].right;
                    mapped_rects[i].right = tmp;
                }
                if (mapped_rects[i].top > mapped_rects[i].bottom)
                {
                    tmp = mapped_rects[i].top;
                    mapped_rects[i].top = mapped_rects[i].bottom;
                    mapped_rects[i].bottom = tmp;
                }
                mapped_rects[i].left += rects_info.client_rect.left;
                mapped_rects[i].right += rects_info.client_rect.left;
                mapped_rects[i].top += rects_info.client_rect.top;
                mapped_rects[i].bottom += rects_info.client_rect.top;
            }
        }
    }

    if (win32srv_window_paint_set_rects( &paint,
                                         send_rect_count ? (const wsr_rect_t *)mapped_rects : NULL,
                                         send_rect_count, &reply,
                                         &server_status ) < 0)
    {
        free( mapped_rects );
        return STATUS_NOT_IMPLEMENTED;
    }
    free( mapped_rects );
    if (server_status != STATUS_SUCCESS)
        return server_status;

    return STATUS_SUCCESS;
}

static unsigned int redraw_server_descendants( user_handle_t window,
                                               unsigned int flags,
                                               unsigned int *redrawn_count )
{
    uint32_t *children, child_count;
    unsigned int result;

    if (redrawn_count) *redrawn_count = 0;
    if (server_counts())
    {
        uint32_t owner_tids[128], status = STATUS_SUCCESS;
        wsr_window_paint_info_t paint;

        memset( &paint, 0, sizeof(paint) );
        if (win32srv_window_redraw_below( (uint32_t)window, flags, owner_tids, ARRAY_SIZE(owner_tids), &paint, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS) return status;
        if (redrawn_count) *redrawn_count = paint.total;
        return STATUS_SUCCESS;
    }
    children = window_descendants( window, &child_count, &result );
    for (uint32_t i = 0; i < child_count && result == STATUS_SUCCESS; i++)
    {
        result = redraw_server_window_no_cache( (user_handle_t)children[i], flags, NULL, 0 );
        if (result == STATUS_SUCCESS && redrawn_count) (*redrawn_count)++;
    }
    free( children );
    return result;
}

/* What is to be seen of a window is asked for with every DC, and the answer stays right until some window is moved, shown, covered ...: as long as the
 * number the server counts for that (wsr_session_counts_t.sight) stands still, the last answers are kept. */
enum { SIGHTS = 512 };
static struct { user_handle_t window; unsigned int flags, sight, room; struct get_visible_region_reply reply; struct rectangle one, *more; } sights[SIGHTS];
static volatile LONG sights_lock;

static unsigned int sight_number(void)
{
    const volatile wsr_session_counts_t *counts = server_counts();
    return counts ? counts->sight : 0;
}
unsigned int myos_win32u_sight_number(void) { return sight_number(); }       /* dce.c: device contexts that are kept */
static unsigned int sight_slot( user_handle_t window, unsigned int flags )
{
    return ((window >> 1) ^ (flags << 3) ^ (flags >> 4)) % SIGHTS;
}
static void sights_enter(void) { unsigned int rounds = 0; while (InterlockedExchange( &sights_lock, 1 )) myos_lock_round( &rounds ); }
static void sights_leave(void) { InterlockedExchange( &sights_lock, 0 ); }

static int sight_known( struct __server_request_info *info, unsigned int sight, data_size_t max_reply )
{
    const user_handle_t window = info->u.req.get_visible_region_request.window;
    const unsigned int flags = info->u.req.get_visible_region_request.flags, i = sight_slot( window, flags );
    int found = 0;

    if (!sight || !info->reply_data) return 0;
    sights_enter();
    if (sights[i].window == window && sights[i].flags == flags && sights[i].sight == sight && sights[i].reply.total_size <= max_reply)
    {
        const struct get_visible_region_reply reply = sights[i].reply;

        memcpy( info->reply_data, reply.total_size > sizeof(struct rectangle) ? sights[i].more : &sights[i].one, reply.total_size );
        memcpy( &info->u.reply.get_visible_region_reply, &reply, sizeof(reply) );
        info->u.reply.reply_header.reply_size = reply.total_size;
        found = 1;
    }
    sights_leave();
    return found;
}
static void sight_note( const struct __server_request_info *info, user_handle_t window, unsigned int flags, unsigned int sight )
{
    const struct get_visible_region_reply *reply = &info->u.reply.get_visible_region_reply;
    const unsigned int i = sight_slot( window, flags ), size = reply->total_size;
    struct rectangle *old = NULL, *more = NULL;

    if (!sight || !info->reply_data || size != info->u.reply.reply_header.reply_size) return;
    if (size > sizeof(struct rectangle) && size > sights[i].room && !(more = malloc( size ))) return;
    sights_enter();
    if (more && size > sights[i].room) { old = sights[i].more; sights[i].more = more; sights[i].room = size; }
    else old = more;
    if (size <= sizeof(struct rectangle) || size <= sights[i].room)
    {
        memcpy( size > sizeof(struct rectangle) ? sights[i].more : &sights[i].one, info->reply_data, size );
        sights[i].window = window;
        sights[i].flags = flags;
        sights[i].reply = *reply;
        sights[i].sight = sight;
    }
    sights_leave();
    free( old );
}

static unsigned int handle_get_visible_region( struct __server_request_info *info )
{
    struct get_visible_region_request *req = &info->u.req.get_visible_region_request;
    data_size_t max_reply = info->u.req.request_header.reply_size;
    unsigned int server_status, sight = sight_number(), flags = req->flags;
    int server_handled;
    user_handle_t window = req->window;
    window_data_t *wnd = find_window( req->window );

    if (wnd && window_hidden( wnd->handle ))
    {
        /* nothing of a hidden window is visible (a program that builds its windows asks for a DC of each to measure texts) */
        struct get_visible_region_reply reply;
        const window_data_t *surface = find_surface_window( wnd );

        memset( &reply, 0, sizeof(reply) );
        if (!surface) surface = wnd;
        reply.top_win = surface->handle;
        reply.top_rect = surface->surface_rect.right > surface->surface_rect.left && surface->surface_rect.bottom > surface->surface_rect.top ?
                         surface->surface_rect : surface->window_rect;
        reply.win_rect = (req->flags & DCX_WINDOW) ? wnd->window_rect : wnd->client_rect;
        reply.paint_flags = wnd->paint_flags | SET_WINPOS_PAINT_SURFACE;
        memcpy( &info->u.reply.get_visible_region_reply, &reply, sizeof(reply) );
        info->u.reply.reply_header.reply_size = 0;
        return STATUS_SUCCESS;
    }

    if (sight_known( info, sight, max_reply )) return STATUS_SUCCESS;       /* (asked for with the number of before: what changes meanwhile counts it up) */
    server_handled = try_server_visible_region( info, window, flags,
                                                max_reply, &server_status );
    if (server_handled == 1 && !server_status) sight_note( info, window, flags, sight );
    if (server_handled)
        return server_status;

    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_update_region( struct __server_request_info *info )
{
    struct get_update_region_request *req = &info->u.req.get_update_region_request;
    data_size_t max_reply = info->u.req.request_header.reply_size;
    unsigned int flags = req->flags;
    unsigned int server_status;
    int server_handled;

    if (find_window( req->window ) && window_hidden( req->window ))
    {
        /* there is nothing to paint in it nor in a window below it */
        struct get_update_region_reply reply;

        memset( &reply, 0, sizeof(reply) );
        memcpy( &info->u.reply.get_update_region_reply, &reply, sizeof(reply) );
        info->u.reply.reply_header.reply_size = 0;
        return STATUS_SUCCESS;
    }

    server_handled = try_server_update_region( info, req->window,
                                               req->from_child, flags,
                                               max_reply, &server_status );
    if (server_handled)
        return server_status;

    return STATUS_NOT_IMPLEMENTED;
}

int myos_win32u_get_visible_region_fast( user_handle_t window, unsigned int flags,
                                         struct rectangle *rects, data_size_t max_reply,
                                         user_handle_t *top_win,
                                         struct rectangle *win_rect,
                                         struct rectangle *top_rect,
                                         unsigned int *paint_flags,
                                         data_size_t *total_size,
                                         data_size_t *reply_size )
{
    struct __server_request_info info;
    unsigned int status;
    struct get_visible_region_reply *reply;

    memset( &info, 0, sizeof(info) );
    info.u.req.request_header.reply_size = max_reply;
    info.u.req.get_visible_region_request.window = window;
    info.u.req.get_visible_region_request.flags = flags;
    info.reply_data = rects;

    status = handle_get_visible_region( &info );
    reply = &info.u.reply.get_visible_region_reply;
    if (top_win) *top_win = reply->top_win;
    if (win_rect) *win_rect = reply->win_rect;
    if (top_rect) *top_rect = reply->top_rect;
    if (paint_flags) *paint_flags = reply->paint_flags;
    if (total_size) *total_size = reply->total_size;
    if (reply_size) *reply_size = info.u.reply.reply_header.reply_size;
    return status;
}

int myos_win32u_get_update_region_fast( user_handle_t window, user_handle_t from_child,
                                        unsigned int flags,
                                        struct rectangle *rects, data_size_t max_reply,
                                        user_handle_t *child,
                                        unsigned int *reply_flags,
                                        data_size_t *total_size,
                                        data_size_t *reply_size )
{
    struct __server_request_info info;
    unsigned int status;
    struct get_update_region_reply *reply;

    memset( &info, 0, sizeof(info) );
    info.u.req.request_header.reply_size = max_reply;
    info.u.req.get_update_region_request.window = window;
    info.u.req.get_update_region_request.from_child = from_child;
    info.u.req.get_update_region_request.flags = flags;
    info.reply_data = rects;

    status = handle_get_update_region( &info );
    reply = &info.u.reply.get_update_region_reply;
    if (child) *child = reply->child;
    if (reply_flags) *reply_flags = reply->flags;
    if (total_size) *total_size = reply->total_size;
    if (reply_size) *reply_size = info.u.reply.reply_header.reply_size;
    return status;
}

/* RedrawWindow, told to a server that keeps what there is to paint: these parts (of the client area; none = everything) */
static unsigned int tell_redraw( user_handle_t window, window_data_t *wnd, unsigned int flags, const struct rectangle *rects, unsigned int count )
{
    wsr_window_paint_info_t info;
    struct rectangle few[16], *parts = few;
    unsigned int n = 0;
    int rc;

    memset( &info, 0, sizeof(info) );
    info.window = (uint32_t)window;
    info.paint_flags = flags;
    info.needs_update = !wnd;               /* another program's: the server knows where its client area is */
    if (count > ARRAY_SIZE(few) && !(parts = malloc( count * sizeof(*parts) ))) { parts = few; rects = NULL; count = 0; }
    for (unsigned int i = 0; i < count; i++)
    {
        struct rectangle r = rects[i];
        int tmp;

        if (r.left > r.right) { tmp = r.left; r.left = r.right; r.right = tmp; }
        if (r.top > r.bottom) { tmp = r.top; r.top = r.bottom; r.bottom = tmp; }
        if (r.left == r.right || r.top == r.bottom) continue;
        if (wnd) offset_rect( &r, wnd->client_rect.left, wnd->client_rect.top );
        parts[n++] = r;
    }
    if (count && !n && !(flags & 0x0002 /* RDW_INTERNALPAINT */)) { if (parts != few) free( parts ); return STATUS_SUCCESS; }     /* an empty part */
    if (n > WSR_WINDOW_PAINT_MAX_RECTS)
    {
        for (unsigned int i = 1; i < n; i++)
        {
            if (parts[i].left < parts[0].left) parts[0].left = parts[i].left;
            if (parts[i].top < parts[0].top) parts[0].top = parts[i].top;
            if (parts[i].right > parts[0].right) parts[0].right = parts[i].right;
            if (parts[i].bottom > parts[0].bottom) parts[0].bottom = parts[i].bottom;
        }
        n = 1;
    }
    rc = win32srv_window_paint_tell( WSR_OP_WINDOW_REDRAW, &info, (const wsr_rect_t *)parts, n );
    if (parts != few) free( parts );
    return rc < 0 ? STATUS_NOT_IMPLEMENTED : STATUS_SUCCESS;
}

static unsigned int redraw_window_apply( user_handle_t window, unsigned int flags,
                                         const struct rectangle *rects,
                                         data_size_t rect_bytes )
{
    window_data_t *wnd = find_window( window );
    int include_children;
    unsigned int rect_count = rects ? rect_bytes / sizeof(struct rectangle) : 0;
    unsigned int status;

    if (server_paints())
    {
        if (wnd && window_hidden( window )) return STATUS_SUCCESS;      /* all of it is painted when it is shown */
        return tell_redraw( window, wnd, flags, rects, rect_count );
    }

    if (!wnd)
    {
        include_children = !!(flags & 0x0080 /* RDW_ALLCHILDREN */) &&
                           !(flags & 0x0040 /* RDW_NOCHILDREN */);

        status = redraw_server_window_no_cache( window, flags, rects,
                                                rect_count );
        if (status != STATUS_SUCCESS)
            return status;

        if (include_children)
            return redraw_server_descendants( window, (flags & 0x0001 /* RDW_INVALIDATE */)
                                                      ? flags | 0x0400 /* RDW_FRAME */ | 0x0004 /* RDW_ERASE */
                                                      : flags, NULL );
        return 0;
    }

    /* A hidden window has nothing to paint, as on Windows; all of it is marked, and everything below it, when it is shown. */
    if (window_hidden( window ) && server_counts()) return STATUS_SUCCESS;

    include_children = !!(flags & 0x0080 /* RDW_ALLCHILDREN */) &&
                       !(flags & 0x0040 /* RDW_NOCHILDREN */);

    status = apply_redraw_flags( wnd, flags, rects, rect_count );
    if (status != STATUS_SUCCESS) return status;
    if (include_children)
    {
        /* like wineserver's redraw_window: an invalidation passed on to the children repaints their
         * frames too (an edit control's border after its dialog was laid out again) */
        unsigned int child_flags = flags;
        if (child_flags & 0x0001 /* RDW_INVALIDATE */) child_flags |= 0x0400 /* RDW_FRAME */ | 0x0004 /* RDW_ERASE */;
        status = redraw_server_descendants( wnd->handle, child_flags, NULL );
        if (status != STATUS_SUCCESS) return status;
    }

    return 0;
}

static unsigned int handle_get_message( struct __server_request_info *info );

int myos_win32u_redraw_window_fast( user_handle_t window, unsigned int flags,
                                    const struct rectangle *rects, data_size_t rect_bytes )
{
    return redraw_window_apply( window, flags, rects, rect_bytes );
}

int myos_win32u_peek_message_fast( user_handle_t window, unsigned int first,
                                   unsigned int last, unsigned int flags,
                                   user_handle_t *out_window,
                                   unsigned int *out_msg,
                                   uint64_t *out_wparam )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.u.req.get_message_request.flags = flags;
    info.u.req.get_message_request.get_win = window;
    info.u.req.get_message_request.get_first = first;
    info.u.req.get_message_request.get_last = last;
    status = handle_get_message( &info );
    if (status != STATUS_SUCCESS)
        return status;
    if (out_window) *out_window = info.u.reply.get_message_reply.win;
    if (out_msg) *out_msg = info.u.reply.get_message_reply.msg;
    if (out_wparam) *out_wparam = info.u.reply.get_message_reply.wparam;
    return STATUS_SUCCESS;
}

static unsigned int handle_redraw_window( struct __server_request_info *info )
{
    struct redraw_window_request *req = &info->u.req.redraw_window_request;
    const struct rectangle *rects = NULL;
    data_size_t rect_bytes = 0;

    if (info->data_count > 0 && info->data[0].size >= sizeof(struct rectangle))
    {
        rects = info->data[0].ptr;
        rect_bytes = info->data[0].size;
    }
    return redraw_window_apply( req->window, req->flags, rects, rect_bytes );
}

static unsigned int handle_set_window_text( struct __server_request_info *info )
{
    struct set_window_text_request *req = &info->u.req.set_window_text_request;
    window_data_t *wnd = find_window( req->handle );
    const void *text = NULL;
    data_size_t size = 0;
    wsr_window_text_info_t server_text;
    uint32_t status;

    status = validate_server_window_write_target( req->handle );
    if (status != STATUS_SUCCESS) return status;

    if (info->data_count > 0)
    {
        text = info->data[0].ptr;
        size = info->data[0].size;
    }

    if (MYOS_WINE_DEBUG && wnd && text && size)
    {
        char cls_name[64], text_buf[128];

        shim_wstr_snippet( text_buf, sizeof(text_buf), text, size );
        if (text_buf[0])
            WINE_TEXT_LOGF("set hwnd=%x class=%s text=\"%s\"",
                           (unsigned)req->handle,
                           window_class_debug_name( wnd, cls_name, sizeof(cls_name) ),
                           text_buf);
    }

    if (win32srv_window_text_set( req->handle, text, (uint32_t)size,
                                  &server_text, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        return STATUS_SUCCESS;
    }

    DbgPrint("[SHIM] set_window_text server-unavailable hwnd=%x size=%u\n",
             (unsigned)req->handle, (unsigned)size);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_update_window_zorder( struct __server_request_info *info )
{
    struct update_window_zorder_request *req = &info->u.req.update_window_zorder_request;
    wsr_rect_t rect;
    uint32_t status;

    rect_to_server( &rect, &req->rect );
    if (win32srv_window_zorder_update( req->window, &rect, NULL, NULL, 0,
                                       &status ) < 0)
    {
        DbgPrint("[SHIM] update_window_zorder server-unavailable hwnd=%x\n",
                 (unsigned)req->window);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (status != STATUS_SUCCESS)
        return status;
    return STATUS_SUCCESS;
}

/* This process shows pictures of the graphics card in a window (dxgi.dll says so with the property MyOSPictures, patch 0288): counted up each time a window
 * gets or loses that property.  What is to be seen of the windows around it is another then, and a device context somebody keeps asks for that again (dce.c). */
int myos_win32u_shows_pictures;
static void note_pictures( atom_t atom, const void *name, data_size_t len )
{
    if (!atom && len >= 12 * sizeof(WCHAR) && !memcmp( name, L"MyOSPictures", 12 * sizeof(WCHAR) )) InterlockedIncrement( (LONG *)&myos_win32u_shows_pictures );
}

static unsigned int handle_set_window_property( struct __server_request_info *info )
{
    struct set_window_property_request *req = &info->u.req.set_window_property_request;
    atom_t req_atom = req->atom;
    const void *name = NULL;
    data_size_t name_len = 0;
    wsr_window_property_info_t server_info;
    uint32_t status;

    status = validate_server_window_write_target( req->window );
    if (status != STATUS_SUCCESS) return status;

    if (info->data_count > 0)
    {
        name = info->data[0].ptr;
        name_len = info->data[0].size;
    }

    if (win32srv_window_property_set( req->window, req_atom, req->data,
                                      name, (uint32_t)name_len,
                                      &server_info, &status ) == 0)
    {
        note_pictures( req_atom, name, name_len );
        return status;
    }

    DbgPrint("[SHIM] set_window_property server-unavailable hwnd=%x atom=0x%x\n",
             (unsigned)req->window, (unsigned)req_atom);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_remove_window_property( struct __server_request_info *info )
{
    struct remove_window_property_request *req = &info->u.req.remove_window_property_request;
    struct remove_window_property_reply *reply = &info->u.reply.remove_window_property_reply;
    atom_t req_atom = req->atom;
    const void *name = NULL;
    data_size_t name_len = 0;
    wsr_window_property_info_t server_info;
    uint32_t status;

    status = validate_server_window_write_target( req->window );
    if (status != STATUS_SUCCESS)
    {
        reply->data = 0;
        return status;
    }

    if (info->data_count > 0)
    {
        name = info->data[0].ptr;
        name_len = info->data[0].size;
    }

    if (win32srv_window_property_remove( req->window, req_atom,
                                         name, (uint32_t)name_len,
                                         &server_info, &status ) == 0)
    {
        note_pictures( req_atom, name, name_len );
        if (status == STATUS_SUCCESS)
            reply->data = (lparam_t)server_info.data;
        else reply->data = 0;
        return status;
    }

    DbgPrint("[SHIM] remove_window_property server-unavailable hwnd=%x atom=0x%x\n",
             (unsigned)req->window, (unsigned)req_atom);
    reply->data = 0;
    return STATUS_NOT_IMPLEMENTED;
}

/* GetProp: the last answers, good as long as the server's count for the window stands still.  Delphi's and MFC's programs find the object behind a
 * window this way, for every message. */
#define PROP_CACHE_SIZE 2048
static struct prop_cache_entry
{
    user_handle_t window;
    unsigned int  news, status;
    atom_t        atom;
    unsigned int  len;                  /* of the name in bytes, 0: an atom */
    WCHAR         name[24];
    lparam_t      data;
} prop_cache[PROP_CACHE_SIZE];
static volatile int prop_cache_lock;

static void prop_cache_acquire(void)
{
    unsigned int rounds = 0;
    while (__atomic_exchange_n( &prop_cache_lock, 1, __ATOMIC_ACQUIRE )) myos_lock_round( &rounds );
}

static struct prop_cache_entry *prop_cache_place( user_handle_t window, atom_t atom, const WCHAR *name, data_size_t len )
{
    unsigned int h = window * 2654435761u ^ atom * 40503u;

    for (data_size_t i = 0; i < len / sizeof(WCHAR); i++) h = h * 31 + name[i];
    return &prop_cache[(h ^ h >> 15) % PROP_CACHE_SIZE];
}

static unsigned int handle_get_window_property( struct __server_request_info *info )
{
    struct get_window_property_request *req = &info->u.req.get_window_property_request;
    struct get_window_property_reply *reply = &info->u.reply.get_window_property_reply;
    user_handle_t window = req->window;
    atom_t req_atom = req->atom;
    const void *name = NULL;
    data_size_t name_len = 0;
    wsr_window_property_info_t server_info;
    struct prop_cache_entry *kept = NULL;
    unsigned int news;
    uint32_t status;

    if (info->data_count > 0)
    {
        name = info->data[0].ptr;
        name_len = info->data[0].size;
    }

    if (window_news( window, WSR_WINDOW_NEWS_PROPS, &news ) && name_len <= sizeof(kept->name) && !(name_len & 1) && (req_atom || name_len))
    {
        data_size_t len = req_atom ? 0 : name_len;
        int found;

        kept = prop_cache_place( window, req_atom, name, len );
        prop_cache_acquire();
        found = kept->window == window && kept->news == news && kept->atom == req_atom && kept->len == len && !memcmp( kept->name, name, len );
        if (found)
        {
            reply->data = kept->data;
            status = kept->status;
        }
        __atomic_store_n( &prop_cache_lock, 0, __ATOMIC_RELEASE );
        if (found) return status;
    }

    if (win32srv_window_property_get( window, req_atom,
                                      name, (uint32_t)name_len,
                                      &server_info, &status ) == 0)
    {
        lparam_t data = (status == STATUS_SUCCESS) ? (lparam_t)server_info.data : 0;

        if (kept && status == STATUS_SUCCESS)
        {
            data_size_t len = req_atom ? 0 : name_len;

            prop_cache_acquire();
            kept->window = window;
            kept->news = news;
            kept->atom = req_atom;
            kept->len = len;
            memcpy( kept->name, name, len );
            kept->data = data;
            kept->status = status;
            __atomic_store_n( &prop_cache_lock, 0, __ATOMIC_RELEASE );
        }
        reply->data = data;
        return status;
    }

    DbgPrint("[SHIM] get_window_property server-unavailable hwnd=%x atom=0x%x\n",
             (unsigned)req->window, (unsigned)req_atom);
    reply->data = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_window_properties( struct __server_request_info *info )
{
    struct get_window_properties_request *req = &info->u.req.get_window_properties_request;
    struct get_window_properties_reply *reply = &info->u.reply.get_window_properties_reply;
    struct property_data *out = info->reply_data;
    unsigned int max_reply = info->u.req.request_header.reply_size / sizeof(struct property_data);
    unsigned int copied = 0;
    wsr_window_property_info_t server_info;
    wsr_property_data_t server_props[WSR_REPLY_DATA_SIZE / sizeof(wsr_property_data_t)];
    uint32_t status;

    if (win32srv_window_property_list( req->window, server_props,
                                       (uint32_t)max_reply,
                                       &server_info, &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            copied = server_info.copied;
            if (copied > max_reply) copied = max_reply;
            for (unsigned int i = 0; i < copied; i++)
            {
                out[i].atom = (atom_t)server_props[i].atom;
                out[i].string = server_props[i].string;
                out[i].data = (lparam_t)server_props[i].data;
            }
            reply->total = server_info.total;
            info->u.reply.reply_header.reply_size = copied * sizeof(struct property_data);
        }
        else
        {
            reply->total = 0;
            info->u.reply.reply_header.reply_size = 0;
        }
        return status;
    }

    DbgPrint("[SHIM] get_window_properties server-unavailable hwnd=%x\n",
             (unsigned)req->window);
    reply->total = 0;
    info->u.reply.reply_header.reply_size = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_window_layered_info( struct __server_request_info *info )
{
    struct set_window_layered_info_request *req = &info->u.req.set_window_layered_info_request;
    wsr_window_layered_info_t server_layered;
    uint32_t status;

    status = validate_server_window_write_target( req->handle );
    if (status != STATUS_SUCCESS) return status;

    if (win32srv_window_layered_set( req->handle, req->color_key,
                                     req->alpha, req->flags,
                                     &server_layered, &status ) == 0)
        return status;

    DbgPrint("[SHIM] set_window_layered_info server-unavailable hwnd=%x\n",
                 (unsigned)req->handle);
    return STATUS_NOT_IMPLEMENTED;
}

int myos_win32u_set_window_layered_info_fast( user_handle_t handle,
                                              unsigned int color_key,
                                              unsigned char alpha,
                                              unsigned int flags )
{
    struct __server_request_info info;

    if (!shim_initialized) myos_server_shim_init();
    memset( &info, 0, sizeof(info) );
    info.u.req.set_window_layered_info_request.handle = handle;
    info.u.req.set_window_layered_info_request.color_key = color_key;
    info.u.req.set_window_layered_info_request.alpha = alpha;
    info.u.req.set_window_layered_info_request.flags = flags;
    return handle_set_window_layered_info( &info );
}

/* Has the program called SetLayeredWindowAttributes for the window?  (UpdateLayeredWindow is refused then.) */
BOOL myos_layered_attributes_set( HWND hwnd )
{
    wsr_window_layered_info_t layered;
    uint32_t status;

    return !win32srv_window_layered_get( (uint32_t)(ULONG_PTR)hwnd, &layered, &status ) && !status && layered.present == 1;
}

static unsigned int handle_get_window_layered_info( struct __server_request_info *info )
{
    struct get_window_layered_info_request *req = &info->u.req.get_window_layered_info_request;
    struct get_window_layered_info_reply *reply = &info->u.reply.get_window_layered_info_reply;
    wsr_window_layered_info_t server_layered;
    uint32_t status;

    if (win32srv_window_layered_get( req->handle, &server_layered,
                                     &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            /* A fresh layered window can still accept per-pixel updates. */
            if (!server_layered.present)
                return 0xc0010000u | ERROR_INVALID_WINDOW_HANDLE;
            reply->color_key = server_layered.color_key;
            reply->alpha = server_layered.alpha;
            reply->flags = server_layered.flags;
            /* nobody has said so, the window could be seen when it became a layered one (window.c get_layered_attributes) */
            if (server_layered.present == 2) reply->flags |= 0x80000000;
        }
        return status;
    }

    DbgPrint("[SHIM] get_window_layered_info server-unavailable hwnd=%x\n",
             (unsigned)req->handle);
    reply->color_key = 0;
    reply->alpha = 0;
    reply->flags = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_add_user_atom( struct __server_request_info *info )
{
    const void *name = info->data_count ? info->data[0].ptr : NULL;
    data_size_t name_len = info->data_count ? info->data[0].size : 0;
    struct add_user_atom_reply *reply = &info->u.reply.add_user_atom_reply;
    class_data_t *cls;
    wsr_user_atom_info_t server_atom;
    uint32_t status;

    if (!name || !name_len) return STATUS_INVALID_PARAMETER;
    myos_job_atom_req_t local = { .user_table = 1 };
    if ((name_len & 1) || name_len > sizeof(local.name)) return STATUS_INVALID_PARAMETER;
    memcpy(local.name, name, name_len);
    local.length = name_len / 2;
    while (local.length && !local.name[local.length - 1]) --local.length;
    int isolated = myos_job_atom(MYOS_ATOM_ADD, &local);
    if (isolated != MYOS_JOB_ATOM_DEFAULT) {
        if (!isolated) reply->atom = local.atom;
        return isolated;
    }

    if (query_server_class_cache( 0, 0, name, name_len, &cls, NULL ) ==
        STATUS_SUCCESS && cls)
    {
        reply->atom = cls->atom;
        return 0;
    }

    if (win32srv_user_atom_add( name, (uint32_t)name_len,
                                &server_atom, &status ) == 0)
    {
        if (status == STATUS_SUCCESS) reply->atom = server_atom.atom;
        return status;
    }

    DbgPrint("[SHIM] add_user_atom server-unavailable bytes=%u\n",
             (unsigned)name_len);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_user_atom_name( struct __server_request_info *info )
{
    struct get_user_atom_name_request *req = &info->u.req.get_user_atom_name_request;
    struct get_user_atom_name_reply *reply = &info->u.reply.get_user_atom_name_reply;
    data_size_t req_reply_size = info->u.req.request_header.reply_size;
    wsr_user_atom_info_t server_atom;
    wsr_class_info_t server_class;
    uint32_t status;

    reply->total = 0;
    info->u.reply.reply_header.reply_size = 0;

    myos_job_atom_req_t local = { .user_table = 1, .atom = req->atom };
    int isolated = myos_job_atom(MYOS_ATOM_NAME, &local);
    if (isolated != MYOS_JOB_ATOM_DEFAULT) {
        if (isolated) return isolated;
        reply->total = local.length * sizeof(uint16_t);
        unsigned copied = reply->total < req_reply_size ? reply->total : req_reply_size;
        if (copied) memcpy(info->reply_data, local.name, copied);
        info->u.reply.reply_header.reply_size = copied;
        return STATUS_SUCCESS;
    }

    if (win32srv_user_atom_get_name( req->atom, info->reply_data,
                                     (uint32_t)req_reply_size,
                                     &server_atom, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        if (server_atom.total)
        {
            reply->total = server_atom.total;
            info->u.reply.reply_header.reply_size = server_atom.copied;
            return 0;
        }
    }
    else
    {
        DbgPrint("[SHIM] get_user_atom_name server-unavailable atom=0x%x\n",
                 req->atom);
        return STATUS_NOT_IMPLEMENTED;
    }

    if (win32srv_class_query( req->atom, 0, NULL, 0, info->reply_data,
                              (uint32_t)req_reply_size, &server_class,
                              &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            reply->total = server_class.name_size;
            info->u.reply.reply_header.reply_size = server_class.name_copied;
            return 0;
        }
        if (status != STATUS_INVALID_HANDLE)
            return status;
    }
    else
    {
        DbgPrint("[SHIM] get_user_atom_name class-query server-unavailable atom=0x%x\n",
                 req->atom);
        return STATUS_NOT_IMPLEMENTED;
    }

    return 0;
}

static unsigned int handle_alloc_user_handle( struct __server_request_info *info )
{
    struct alloc_user_handle_request *req = &info->u.req.alloc_user_handle_request;
    struct alloc_user_handle_reply *reply = &info->u.reply.alloc_user_handle_reply;

    reply->handle = 0;
    if (!valid_user_handle_type( (unsigned short)req->type ))
        return STATUS_INVALID_PARAMETER;

    reply->handle = alloc_user_handle( (unsigned short)req->type, NULL );
    return reply->handle ? 0 : 0xC000009A;
}

static unsigned int handle_free_user_handle( struct __server_request_info *info )
{
    struct free_user_handle_request *req = &info->u.req.free_user_handle_request;

    return free_user_handle_fn( req->handle, (unsigned short)req->type );
}

int myos_win32u_alloc_user_handle_fast( unsigned short type, user_handle_t *handle )
{
    user_handle_t ret;

    if (handle) *handle = 0;
    if (!valid_user_handle_type( type ))
        return STATUS_INVALID_PARAMETER;

    if (!shim_initialized) myos_server_shim_init();
    ret = alloc_user_handle( type, NULL );
    if (handle) *handle = ret;
    return ret ? 0 : 0xC000009A;
}

int myos_win32u_alloc_user_handle_access_fast( unsigned short type,
                                               unsigned int access_mask,
                                               user_handle_t *handle )
{
    wsr_session_info_t info;
    unsigned int status;
    user_handle_t ret;

    if (handle) *handle = 0;
    if (!valid_user_handle_type( type ))
        return STATUS_INVALID_PARAMETER;
    if (access_mask & ~WSR_USER_ACCESS_VALID_MASK)
        return STATUS_INVALID_PARAMETER;

    if (!shim_initialized) myos_server_shim_init();

    if (win32srv_session_alloc_handle_access( type, (uint32_t)current_thread_id(),
                                              current_process_id(),
                                              access_mask, &info ) < 0 ||
        !info.handle || !info.index || info.index >= MAX_USER_HANDLES)
        return 0xC000009A;

    ret = (user_handle_t)info.handle;
    status = attach_server_user_handle( ret, type,
                                        (unsigned short)info.generation, NULL );
    if (status != STATUS_SUCCESS)
    {
        if (type == USER_HANDLE_WINDOW)
        {
            uint32_t destroy_status;
            (void)win32srv_window_destroy( ret, WSR_WINDOW_DESTROY_SESSION_ENTRY,
                                           NULL, &destroy_status );
        }
        else
        {
            (void)session_invalidate_user_entry( info.index,
                                                 (unsigned short)info.generation,
                                                 type );
        }
        return status;
    }

    if (handle) *handle = ret;
    return STATUS_SUCCESS;
}

/* Publish a freshly registered class's default icon/cursor/brush to win32srv
 * so GetClassLongPtr(GCLP_HICON/HICONSM/HCURSOR/HBRBACKGROUND) works from
 * other processes (Wine's create_class request carries no icon fields; real
 * wineserver receives them through the class shared object). */
int myos_win32u_class_defaults_fast( atom_t atom, unsigned __int64 hbr_background,
                                     unsigned __int64 hcursor, unsigned __int64 hicon,
                                     unsigned __int64 hicon_sm )
{
    static const struct { int offset; int which; } items[4] = {
        { GCLP_HBRBACKGROUND, 0 }, { GCLP_HCURSOR, 1 }, { GCLP_HICON, 2 }, { GCLP_HICONSM, 3 } };
    unsigned __int64 values[4];
    class_data_t *cls;
    int i;

    if (!shim_initialized) myos_server_shim_init();
    if (!atom) return STATUS_INVALID_PARAMETER;
    values[0] = hbr_background; values[1] = hcursor; values[2] = hicon; values[3] = hicon_sm;

    for (i = 0; i < 4; i++)
    {
        uint32_t status = STATUS_SUCCESS;
        if (!values[i]) continue;
        if (win32srv_class_defaults_set( (uint32_t)atom, items[i].offset, sizeof(unsigned __int64),
                                         values[i], &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS) return status;
    }

    cls = find_class_by_atom( (unsigned int)atom );
    if (cls)
    {
        if (hbr_background) cls->hbr_background = hbr_background;
        if (hcursor) cls->hcursor = hcursor;
        if (hicon) cls->hicon = hicon;
        if (hicon_sm) cls->hicon_sm = hicon_sm;
    }
    return STATUS_SUCCESS;
}

int myos_win32u_free_user_handle_fast( user_handle_t handle, unsigned short type )
{
    if (!shim_initialized) myos_server_shim_init();
    return free_user_handle_fn( handle, type );
}

/* A message is thrown away here when nobody can take it any more.  Should that ever be wrong, a program waits for it for good and nothing tells why (WinUI 3
 * has one message, 0x60, that starts its drawing; a start that stood still was never explained, 2026-12-29). */
static void say_message_dropped( const char *why, const wsr_queue_message_info_t *msg, thread_id_t tid, thread_id_t owner )
{
    static LONG said;
    char line[200];

    if (InterlockedIncrement( &said ) > 10) return;
    snprintf( line, sizeof(line), "[SHIM] thread %u: message 0x%x (kind %u) for window 0x%x is thrown away: %s %u\n",
              (unsigned)tid, msg->msg, msg->type, msg->win, why, (unsigned)owner );
    shim_raw_print( line );
}

static unsigned int deliver_server_queue_message(thread_id_t tid, user_handle_t win,
                                                 unsigned int first, unsigned int last,
                                                 unsigned int filter, unsigned int skip_hw_id,
                                                 int remove, unsigned int clear_changed,
                                                 data_size_t reply_size,
                                                 void *reply_data,
                                                 struct reply_header *reply_header,
                                                 struct get_message_reply *reply,
                                                 int *delivered)
{
    if (!filter || !reply) return 0;
    if (delivered) *delivered = 0;
    if (reply_header) reply_header->reply_size = 0;

    for (unsigned int attempts = 0; attempts < 256; attempts++)
    {
        wsr_queue_message_info_t msg;
        int fetched_large_payload = 0;
        int rc = win32srv_queue_fetch( (uint32_t)tid, 0, (uint32_t)win, first, last, filter, remove,
                                       skip_hw_id, clear_changed, &msg, reply_data, reply_size );
        if (rc < 0)
        {
            /* Propagate access/handle errors from the server (No-READ or stale
             * session HWND filters) instead of folding them into NOT_IMPLEMENTED,
             * so PeekMessage reports ERROR_ACCESS_DENIED / ERROR_INVALID_HANDLE. */
            uint32_t peek_status = win32srv_queue_peek_last_status();
            if (peek_status == STATUS_ACCESS_DENIED) return peek_status;
            if (peek_status == 0xC0000008) return 0xC0010000 | ERROR_INVALID_WINDOW_HANDLE;
            dq_fail_n++; dq_fail_status = peek_status;
            DbgPrint("[SHIM] queue peek server-unavailable tid=%u win=%x filter=0x%x\n",
                     (unsigned)tid, (unsigned)win, filter);
            return STATUS_NOT_IMPLEMENTED;
        }
        if (rc == 0) { dq_none_n++; return 0; }

        if (msg.type != MSG_CALLBACK_RESULT && msg.type != MSG_WINEVENT &&    /* (EVENT_OBJECT_DESTROY: the window is gone, that is the news) */
            server_queue_message_targets_dead_window( &msg ))
        {
            dq_dead_n++; dq_dead_type = msg.type;
            if (msg.msg == 0x60) say_message_dropped( "no such window", &msg, tid, 0 );
            MYOS_HOTPATH_DBG("[SHIM][win32srv] drop stale queue msg=0x%x type=%u win=%x tid=%u server_msg=%u\n",
                             msg.msg, msg.type, msg.win, (unsigned)tid, msg.msg_id);
#if MYOS_WINE_INPUT_HANG_DEBUG
            {
                static unsigned int last_stale_posted_log;

                if (input_diag_should_log_interval( &last_stale_posted_log, 500 ))
                    input_diag_log_state( "drop-posted-dead", tid, msg.msg,
                                          msg.win, 0, 0, msg.msg_id, msg.type );
            }
#endif
            (void)win32srv_queue_discard_message_async( (uint32_t)tid, msg.msg_id );
            continue;
        }
        if (msg.type != MSG_CALLBACK_RESULT && msg.type != MSG_WINEVENT &&
            msg.win)
        {
            thread_id_t owner_tid = window_owner_tid( (user_handle_t)msg.win );
            if (owner_tid && !thread_matches( owner_tid, tid ) &&
                !(owner_tid == (thread_id_t)current_process_id() &&
                  window_belongs_to_current_process( (user_handle_t)msg.win )))
            {
                dq_misr_n++; dq_misr_owner = (unsigned)owner_tid; dq_misr_win = msg.win;
                say_message_dropped( "the window belongs to thread", &msg, tid, owner_tid );
                MYOS_HOTPATH_DBG("[SHIM][win32srv] drop misrouted posted msg=0x%x win=%x owner=%u tid=%u server_msg=%u\n",
                                 msg.msg, msg.win, (unsigned)owner_tid,
                                 (unsigned)tid, msg.msg_id);
#if MYOS_WINE_INPUT_HANG_DEBUG
                {
                    static unsigned int last_misrouted_posted_log;

                    if (input_diag_should_log_interval( &last_misrouted_posted_log, 500 ))
                        input_diag_log_state( "drop-posted-owner", tid, msg.msg,
                                              msg.win, 0, 0, (unsigned int)owner_tid, msg.msg_id );
                }
#endif
                (void)win32srv_queue_discard_message_async( (uint32_t)tid, msg.msg_id );
                continue;
            }
        }

        reply->win = (user_handle_t)msg.win;
        reply->msg = msg.msg;
        reply->wparam = (lparam_t)msg.wparam;
        reply->lparam = (lparam_t)msg.lparam;
        reply->type = (int)msg.type;
        reply->x = msg.x;
        reply->y = msg.y;
        reply->time = msg.time;
        reply->total = 0;

        if (reply->type == MSG_HARDWARE)
        {
            struct hardware_msg_data hw;
            unsigned int hw_size;
            unsigned int payload_size;
            unsigned int payload_copied;
            unsigned char *payload = NULL;

            memset( &hw, 0, sizeof(hw) );
            hw.info = (lparam_t)msg.hw_info;
            hw_size = msg.hw_size;
            payload_size = msg.payload_size;
            payload_copied = msg.payload_copied;
            if (payload_copied > payload_size) payload_copied = payload_size;
            if (payload_size && hw_size < sizeof(hw) + payload_size)
                hw_size = sizeof(hw) + payload_size;
            if (!hw_size) hw_size = sizeof(hw);
            hw.size = hw_size;
            hw.hw_id = msg.hw_id;
            hw.flags = msg.hw_flags;
            hw.source.device = msg.hw_source_device;
            hw.source.origin = msg.hw_source_origin;
            hw.rawinput.type = (int)msg.rawinput_type;
            hw.rawinput.device = msg.rawinput_device;
            hw.rawinput.wparam = msg.rawinput_wparam;
            hw.rawinput.usage = msg.rawinput_usage;
            reply->total = hw_size;
            if (payload_size)
            {
                if (!reply_data || reply_size < sizeof(hw) + payload_size)
                    return STATUS_BUFFER_OVERFLOW;
                payload = malloc( payload_size );
                if (!payload) return STATUS_NO_MEMORY;
                if (payload_copied)
                    memcpy( payload, reply_data, payload_copied );
                if (payload_copied < payload_size &&
                    !fetch_server_queue_message_payload( tid, msg.msg_id,
                                                         payload, payload_size,
                                                         payload_copied ))
                {
                    free( payload );
                    return STATUS_BUFFER_OVERFLOW;
                }
            }
            if (reply_data && reply_size >= sizeof(hw))
            {
                memcpy( reply_data, &hw, sizeof(hw) );
                if (payload_size)
                {
                    memcpy( (char *)reply_data + sizeof(hw), payload,
                            payload_size );
                    if (reply_header)
                        reply_header->reply_size = sizeof(hw) + payload_size;
                }
                else if (reply_header) reply_header->reply_size = sizeof(hw);
            }
            free( payload );
        }
        else if (msg.payload_size)
        {
            reply->total = msg.payload_size;
            if (!reply_data || msg.payload_size > reply_size)
                return STATUS_BUFFER_OVERFLOW;
            if (msg.payload_copied < msg.payload_size)
            {
                if (!fetch_server_queue_message_payload( tid, msg.msg_id,
                                                         reply_data,
                                                         msg.payload_size,
                                                         msg.payload_copied ))
                    return STATUS_BUFFER_OVERFLOW;
                msg.payload_copied = msg.payload_size;
                fetched_large_payload = 1;
            }
            if (msg.payload_copied < msg.payload_size)
                return STATUS_BUFFER_OVERFLOW;
            if (reply_header) reply_header->reply_size = msg.payload_size;
        }

        MYOS_HOTPATH_DBG("[SHIM][win32srv] deliver queue msg=0x%x type=%u win=%x tid=%u server_msg=%u hw=%u remove=%d\n",
                         msg.msg, msg.type, msg.win, (unsigned)tid,
                         msg.msg_id, msg.hw_id, remove);
        if (reply->type == MSG_HARDWARE)
            apply_dequeued_hw_msg_key_state( msg.hw_id, msg.msg,
                                             (unsigned long long)msg.wparam, remove );
        if (fetched_large_payload && remove && reply->type != MSG_HARDWARE &&
            reply->type != MSG_UNICODE && reply->type != MSG_ASCII &&
            reply->type != MSG_NOTIFY && reply->type != MSG_CALLBACK &&
            reply->type != MSG_CALLBACK_RESULT && reply->type != MSG_OTHER_PROCESS &&
            reply->type != MSG_WINEVENT)   /* sent types: the server consumed them on the peek */
            (void)win32srv_queue_remove_message_async( (uint32_t)tid,
                                                       msg.msg_id );
        if (delivered) *delivered = 1;
        dq_ok_n++;
        return STATUS_SUCCESS;
    }

    return STATUS_SUCCESS;
}

static void purge_server_posted_messages_for_window(user_handle_t win)
{
    uint32_t removed = 0;

    if (!win) return;
    if (win32srv_queue_clear_window( 0, (uint32_t)win,
                                     MYOS_QS_POSTMESSAGE | MYOS_QS_ALLPOSTMESSAGE,
                                     &removed ) == 0)
    {
        MYOS_HOTPATH_DBG("[SHIM][win32srv] purge posted window=%x removed=%u\n",
                         (unsigned)win, removed);
        return;
    }
    DbgPrint("[SHIM] purge posted server-unavailable window=%x\n", (unsigned)win);
}

static int message_in_range(unsigned int msg, unsigned int first, unsigned int last)
{
    if (!first && !last) return 1;
    return msg >= first && msg <= last;
}

static int deliver_server_paint_message(thread_id_t tid, user_handle_t win,
                                        unsigned int first, unsigned int last,
                                        struct get_message_reply *reply)
{
    wsr_window_paint_info_t paint;
    uint32_t status;
    int rc;
    window_data_t *wnd;
    unsigned int msg;

    if (!reply) return 0;
    rc = win32srv_window_paint_query( (uint32_t)tid, (uint32_t)win,
                                      &paint, &status );
    if (rc < 0 || status != STATUS_SUCCESS)
        return -1;
    if (!paint.present || !paint.window)            /* (in win or a child of it, the server has seen to that) */
        return 0;

    wnd = find_window( (user_handle_t)paint.window );
    if (!wnd && !win)
    {
        (void)win32srv_window_paint_clear( paint.window, NULL, NULL );
        return 0;
    }
    if (wnd)
        apply_server_window_paint( wnd, &paint );
    if ((desktop_window && (user_handle_t)paint.window == desktop_window) ||
        (message_window && (user_handle_t)paint.window == message_window))
    {
        paint.needs_update = 0;
        paint.needs_erase = 0;
        paint.needs_ncpaint = 0;
        if (wnd)
        {
            wnd->needs_update = 0;
            wnd->needs_erase = 0;
            wnd->needs_ncpaint = 0;
            clear_window_update_rects( wnd );
        }
        (void)win32srv_window_paint_set( &paint, NULL, NULL );
        return 0;
    }

    /* the frame comes with the WM_PAINT, in BeginPaint, as on Windows (an older window server: by itself) */
    msg = paint.needs_ncpaint && !server_paints() ? WM_NCPAINT : WM_PAINT;
    if (!message_in_range( msg, first, last ))
        return 0;

    reply->win = (user_handle_t)paint.window;
    reply->msg = msg;
    reply->wparam = msg == WM_NCPAINT ? 1 : 0;
    reply->lparam = 0;
    reply->type = MSG_POSTED;
    if (!myos_win32u_get_cursor_pos_fast( &reply->x, &reply->y )) reply->x = reply->y = 0;
    reply->time = NtGetTickCount();
    reply->total = 0;

    if (msg == WM_NCPAINT)
    {
        paint.needs_ncpaint = 0;
        if (wnd) wnd->needs_ncpaint = 0;
        (void)win32srv_window_paint_set( &paint, NULL, NULL );
    }
    else if (paint.needs_update == 2 && !paint.needs_ncpaint && server_paints())
    {   /* RDW_INTERNALPAINT asks for one WM_PAINT, whatever the program does with it */
        paint.paint_flags = 0x0010 /* RDW_NOINTERNALPAINT */ | 0x0040 /* RDW_NOCHILDREN */;
        (void)win32srv_window_paint_tell( WSR_OP_WINDOW_REDRAW, &paint, NULL, 0 );
    }

    MYOS_HOTPATH_DBG("[SHIM][win32srv] deliver paint hwnd=%x msg=0x%x total=%u\n",
                     (unsigned)paint.window, msg, paint.total);
    return 1;
}

/* ========================================================================
 * Message handlers
 * ======================================================================== */

static unsigned int handle_get_message_inner( struct __server_request_info *info );

/* Spin detector (2026-12-21, TRAYHOST at 70000 get_message calls a second after Bitvise put its tray
 * icon up): 2000 calls of one thread within 5 s name the results and the last message handed out.
 * Posted messages are gone once they are handed out: a program that posts itself one per step (Firefox while it starts) only works. */
static unsigned int handle_get_message( struct __server_request_info *info )
{
    static unsigned int n, t0, tid0, logged, n_pending, n_ok, n_posted, n_overflow, n_other, last_other;
    static unsigned int last_msg, last_type, last_total;
    static uintptr_t last_win;
    unsigned int req_flags = info->u.req.get_message_request.flags;
    unsigned int status = handle_get_message_inner( info ), now = NtGetTickCount();
    unsigned int tid = (unsigned)current_thread_id();
    if (tid != tid0 || now - t0 >= 5000) { tid0 = tid; t0 = now; n = n_pending = n_ok = n_posted = n_overflow = n_other = 0; }
    if (status == STATUS_PENDING) n_pending++;
    else if (status == 0) {
        struct get_message_reply *r = &info->u.reply.get_message_reply;
        n_ok++; last_msg = r->msg; last_type = (unsigned)r->type; last_win = (uintptr_t)r->win; last_total = r->total;
        if (r->type == MSG_POSTED) n_posted++;
    }
    else if (status == STATUS_BUFFER_OVERFLOW) { n_overflow++; last_total = info->u.reply.get_message_reply.total; }
    else { n_other++; last_other = status; }
    spin_trace( "get_message", status, req_flags );
    if (++n == 2000 && logged < 12 && n_posted < 1500)
    {
        char line[360];
        logged++;
        spin_trace_tid = tid; spin_trace_left = 60;
        snprintf( line, sizeof(line), "[GETMSG-SPIN] pid %u tid %u: 2000 get_message calls in <5 s (flags 0x%x): pending %u, delivered %u "
                  "(last msg 0x%x type %u win %lx total %u), buffer too small %u, other %u (0x%x)\n",
                  (unsigned)current_process_id(), tid, req_flags, n_pending, n_ok, last_msg, last_type,
                  (unsigned long)last_win, last_total, n_overflow, n_other, last_other );
        shim_raw_print( line );
    }
    return status;
}

static unsigned int handle_get_message_inner( struct __server_request_info *info )
{
    struct get_message_request *req = &info->u.req.get_message_request;
    struct get_message_reply *reply = &info->u.reply.get_message_reply;
    /* Save req fields before any reply writes (req/reply union overlap) */
    unsigned int req_flags = req->flags;
    user_handle_t req_get_win = req->get_win;
    unsigned int req_get_first = req->get_first;
    unsigned int req_get_last = req->get_last;
    unsigned int req_hw_id = req->hw_id;
    unsigned int req_wake_mask = req->wake_mask;
    unsigned int req_changed_mask = req->changed_mask;
    data_size_t req_reply_size = info->u.req.request_header.reply_size;
    thread_id_t req_tid = current_thread_id();
    unsigned int req_filter = req_flags >> 16;
    thread_queue_event_t *queue = get_thread_queue_event( req_tid, 1 );
    unsigned int tick = NtGetTickCount(), any;
    int looked, again = !!(req_flags & 0x8000);         /* MYOS_PM_AGAIN */
    static int get_msg_log_count = 0;

    /* internal = "internal hardware messages only" (process_driver_events, also while the thread
     * waits for the reply to a message it sent): wineserver answers driver-range hardware messages
     * (WM_WINE_FIRST_DRIVER_MSG..LAST) and otherwise STATUS_PENDING, leaving the queue as it is.  The
     * MyOS driver queues none (its WM_MYOS_FOREIGN_PAINT is posted), so: nothing.  The shim used to
     * ignore the flag and hand out the thread's mouse input there - inside wait_message_reply the
     * hardware message's hit test sent WM_NCHITTEST, whose wait processed the next mouse message, and so
     * on: VS Code's main process died of a stack overflow when the target thread was slow (2026-11-25).
     * Upstream semantics: while a send waits, only sent messages are processed; input stays queued. */
    gm_note( (unsigned)req_tid, req_flags, (unsigned)req_get_win, req_get_first, req_get_last );
    if (req->internal) return STATUS_PENDING;
    if (queue) queue->sent_waits = 0;

    if (!req_filter) req_filter = QS_ALLINPUT;
    cleanup_dead_thread_windows();
#if MYOS_SENDTRACE
    if (sendtrace_enabled()) { static int c; char tb[120]; if (c++ < 600) { snprintf(tb, sizeof(tb), "[SENDTRACE] getmsg tid=%u flags=%x t=%u\n", (unsigned)req_tid, req_flags, (unsigned)NtGetTickCount()); myos_print(tb); } }
#endif
    if (get_msg_log_count < 10) {
        get_msg_log_count++;
        MYOS_HOTPATH_DBG("[SHIM] get_message: tid=%u win=%x first=%x last=%x flags=%x local_qcount=0\n",
                         (unsigned)req_tid,
                         (unsigned)(uintptr_t)req_get_win, req_get_first, req_get_last,
                         req_flags);
    }

    any = !req_get_win && !req_get_first && (!req_get_last || req_get_last == ~0u) && !req_hw_id;
    {
        int server_msg = 0;
        unsigned int server_status =
            deliver_server_queue_message( req_tid, req_get_win,
                                          req_get_first, req_get_last,
                                          req_filter, req_hw_id,
                                          !!(req_flags & 0x0001),
                                          again ? 0 : get_message_clears_changed( req_filter, req_get_first, req_get_last ),
                                          req_reply_size,
                                          info->reply_data,
                                          &info->u.reply.reply_header,
                                          reply, &server_msg );
        looked = look_from_answer( queue, tick );
        if (server_status)
            return server_status;
        if (server_msg)
            return 0;
        if (!req_get_win && !req_hw_id &&
            (req_filter & (MYOS_QS_KEY | MYOS_QS_MOUSEBUTTON)))
            input_keystate_unlock_if_idle();
        if (looked && any)
        {
            /* What the server counts and does not hand out (it cannot happen) must not keep the program running in circles. */
            unsigned int seen = req_filter & ~(MYOS_QS_TIMER | MYOS_QS_PAINT | MYOS_QS_SMRESULT);
            if (seen & MYOS_QS_POSTMESSAGE) seen |= MYOS_QS_ALLPOSTMESSAGE;
            if (queue->look.bits & seen)
            {
                queue->look.bits &= ~seen;
                queue->look.fresh &= ~seen;
                write_thread_queue_state( queue );
            }
        }
    }

    /* WM_PAINT, then the timers: the order of wineserver and of Windows */
    if ((req_filter & MYOS_QS_PAINT) && (!looked || queue->look.paint))
    {
        int server_paint = deliver_server_paint_message( req_tid, req_get_win,
                                                         req_get_first,
                                                         req_get_last, reply );
        if (server_paint > 0)
        {
            info->u.reply.reply_header.reply_size = 0;
            return 0;
        }
        if (server_paint < 0)
        {
            DbgPrint("[SHIM] paint query server-unavailable tid=%u hwnd=%x\n",
                     (unsigned)req_tid, (unsigned)req_get_win);
            return STATUS_NOT_IMPLEMENTED;
        }
    }

    if ((req_filter & MYOS_QS_TIMER) && (!looked || (queue->look.bits & MYOS_QS_TIMER)))
    {
        wsr_timer_info_t server_timer;
        uint32_t timer_status = STATUS_NOT_IMPLEMENTED;
        int server_rc;

        tick = NtGetTickCount();
        server_rc = win32srv_timer_peek( (uint32_t)req_tid, (uint32_t)req_get_win, req_get_first, req_get_last,
                                         !!(req_flags & 0x0001), again ? 0 : MYOS_QS_TIMER, &server_timer, &timer_status );
        look_from_answer( queue, tick );
        if (server_rc > 0)
        {
            reply->win = (user_handle_t)server_timer.win;
            reply->msg = server_timer.msg ? server_timer.msg : 0x0113 /* WM_TIMER */;
            reply->wparam = (lparam_t)server_timer.id;
            reply->lparam = (lparam_t)server_timer.callback;
            reply->type = MSG_POSTED;
            if (!myos_win32u_get_cursor_pos_fast( &reply->x, &reply->y )) reply->x = reply->y = 0;
            reply->time = server_timer.time;
            reply->total = 0;
            info->u.reply.reply_header.reply_size = 0;
            return 0;
        }
        if (server_rc < 0)
        {
            static int timer_peek_fail_log_count = 0;
            if (MYOS_WINE_HOTPATH_LOG_ENABLED && timer_peek_fail_log_count++ < 20)
                DbgPrint("[TIMER] peek server-unavailable tid=%u hwnd=%x first=0x%x last=0x%x\n",
                         (unsigned)req_tid, (unsigned)req_get_win,
                         req_get_first, req_get_last);
            return timer_status ? timer_status : STATUS_NOT_IMPLEMENTED;
        }
    }

    /* Nothing.  What the wait that comes now is for: the queue's event is set when something of it arrives.  (PeekMessage does not wait and says
     * nothing: the masks of the last wait stay, the next one is for the same as a rule.)
     *
     * Return STATUS_PENDING — this is what real wineserver returns here.
     * Wine's peek_message() treats STATUS_PENDING as "queue empty, wait
     * on the server_queue handle and retry", which is what we want.
     * STATUS_TIMEOUT would be treated as an error and propagate -1 back
     * to GetMessage, leaving the caller's MSG buffer stale (this was the
     * root cause of the ListView cursor multi-step bug). */
    if (queue && req_changed_mask) queue_want( queue, req_wake_mask, req_changed_mask );
    return 0x00000103; /* STATUS_PENDING */
}

/* the answer to the message the thread is handling; the server knows whose it is */
static unsigned int handle_reply_message( struct __server_request_info *info )
{
    struct reply_message_request *req = &info->u.req.reply_message_request;
    unsigned char *payload_alloc = NULL;
    const void *payload = NULL;
    unsigned int payload_size = 0, status;
    int rc;

    if (info->data_count && (status = collect_server_request_data( info, &payload_alloc, &payload, &payload_size )))
    {
        DbgPrint("[SHIM] reply_message payload unsupported status=0x%x data=%u\n", status, info->data_count);
        payload = NULL;                 /* the sender waits: it gets the result at least */
        payload_size = 0;
    }
    rc = win32srv_answer( (uint64_t)req->result, payload, payload_size, req->remove & 1, req->remove & 2 /* MYOS_REPLY_SURE */ );
    if (payload_alloc) free( payload_alloc );
    return rc ? STATUS_NOT_IMPLEMENTED : 0;
}

/* the answer to the newest message the thread has sent; cancel: it does not wait for it any more */
static unsigned int handle_get_message_reply( struct __server_request_info *info )
{
    /* Save req fields before reply writes (req/reply union overlap) */
    int cancel = info->u.req.get_message_reply_request.cancel;
    data_size_t room = info->u.req.request_header.reply_size;
    struct get_message_reply_reply *reply = &info->u.reply.get_message_reply_reply;
    thread_queue_event_t *queue = get_thread_queue_event( current_thread_id(), 0 );
    unsigned int tick = NtGetTickCount();
    uint32_t tid = (uint32_t)current_thread_id(), bits = 0, size = 0, copied = 0;
    uint64_t result = 0;
    int rc;

    memset( reply, 0, sizeof(*reply) );
    rc = win32srv_send_result_get_payload_chunk( tid, WSR_TAKE_WHOLE | (cancel ? WSR_TAKE_OR_DROP : 0), 0, &bits, &result, info->reply_data,
                                                 (uint32_t)room, &size, &copied );
    if (queue) look_from_answer( queue, tick );
    if (rc < 0) return STATUS_NOT_IMPLEMENTED;
    if (!rc)
    {
        info->u.reply.reply_header.reply_size = 0;
        return 0;
    }
    reply->result = (lparam_t)result;
    if (size > copied)          /* it has not gone with the answer: the rest, then it is taken */
    {
        int whole = size <= room && fetch_server_send_result_payload( current_thread_id(), info->reply_data, size, copied );
        win32srv_send_result_get_payload_chunk( tid, WSR_TAKE, 0, NULL, NULL, NULL, 0, NULL, NULL );
        if (!whole) return STATUS_BUFFER_OVERFLOW;
    }
    info->u.reply.reply_header.reply_size = size;
    return 0;
}

static unsigned int handle_is_window_hung( struct __server_request_info *info )
{
    struct is_window_hung_request *req = &info->u.req.is_window_hung_request;
    struct is_window_hung_reply *reply = &info->u.reply.is_window_hung_reply;
    uint32_t is_hung = 0;
    uint32_t status;
    user_handle_t window = req->win;

    reply->is_hung = 0;
    if (win32srv_window_is_hung( window, &is_hung, &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
            reply->is_hung = is_hung ? 1 : 0;
        return status;
    }

    DbgPrint("[SHIM] is_window_hung server-unavailable hwnd=%x\n",
             (unsigned)window);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_accept_hardware_message( struct __server_request_info *info )
{
    struct accept_hardware_message_request *req = &info->u.req.accept_hardware_message_request;

    release_accepted_hw_msg_key_state( req->hw_id );
    if (win32srv_queue_remove_hardware_message( (uint32_t)current_thread_id(),
                                                req->hw_id ) == 0)
        return 0;

    DbgPrint("[SHIM] accept_hardware_message server-unavailable-or-missing hw_id=%u\n",
             req->hw_id);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_send_message( struct __server_request_info *info )
{
    struct send_message_request *req = &info->u.req.send_message_request;
    int direct_internal_handled = 0;
    unsigned int direct_internal_status;

    /* Discard sent messages targeted at the desktop window.
     * The desktop has pid=0 (simulating a different process).  In real Wine
     * these go to the desktop process's queue.  We have no such queue, and
     * queuing them locally creates an infinite re-send loop because
     * peek_message tries to forward them via send_inter_thread_message. */
    if (desktop_window && req->win == desktop_window) {
        return 0;
    }

    direct_internal_status =
        try_handle_server_side_internal_send( info, req,
                                              &direct_internal_handled );
    if (direct_internal_handled)
        return direct_internal_status;

    {
        queued_msg_t msg;
        int sent_status = 0;
        memset( &msg, 0, sizeof(msg) );
        msg.win = req->win;
        msg.msg = req->msg;
        msg.wparam = req->wparam;
        msg.lparam = req->lparam;
        msg.type = req->type;
        msg.x = 0;
        msg.y = 0;
        msg.time = NtGetTickCount();
        msg.owner_tid = req->type == MSG_WINEVENT ?
                        (req->id ? req->id : current_thread_id()) :
                        (req->win ? window_owner_tid( req->win ) :
                         (req->id ? req->id : current_thread_id()));
        msg.sender_tid = current_thread_id();
        if (req->win && !msg.owner_tid)
            return 0xC0000008; /* STATUS_INVALID_HANDLE */

        /* SMTO_ABORTIFHUNG: a thread that has not looked at its messages for five seconds is not asked at all */
        if ((req->flags & SEND_MSG_ABORT_IF_HUNG) && req->win && msg.owner_tid != current_thread_id())
        {
            uint32_t hung = 0;
            unsigned int hung_status = 0;
            if (win32srv_window_is_hung( req->win, &hung, &hung_status ) == 0 && !hung_status && hung)
                return STATUS_TIMEOUT;
        }

#if MYOS_WINE_INPUT_HANG_DEBUG
        if (msg.type != MSG_POSTED || msg.msg == WM_PAINT || msg.msg == WM_NCPAINT)
        {
            static unsigned int send_log_count;

            if (send_log_count++ < 300)
            {
                char cls_name[64];
                char line[448];
                unsigned int now_diag = NtGetTickCount();
                window_data_t *target = find_window( msg.win );

                snprintf( line, sizeof(line),
                          "[WINE-HANG:send-enqueue t=%u.%03u] pid=%u curtid=%u mytid=%u "
                          "reqid=%u owner=%u win=%x class=%s msg=0x%x type=%d "
                          "wp=0x%llx lp=0x%llx qcnt=%d bits=0x%x\n",
                          now_diag / 1000, now_diag % 1000, current_process_id(),
                          (unsigned int)current_thread_id(),
                          (unsigned int)myos_thread_self(), (unsigned int)req->id,
                          (unsigned int)msg.owner_tid, (unsigned int)msg.win,
                          window_class_debug_name( target, cls_name, sizeof(cls_name) ),
                          msg.msg, msg.type, (unsigned long long)msg.wparam,
                          (unsigned long long)msg.lparam, 0,
                          queue_bits_for_message( &msg ) );
                myos_wine_print_always( line );
            }
        }
#endif

        if (msg.type == MSG_POSTED)
        {
            unsigned int status = post_server_owned_message( &msg );
            if (status) return status;
        }
        else if (info->data_count == 0 &&
                 queue_message_type_can_use_server_simple_sent( msg.type ) &&
                 (sent_status = queue_post_simple_sent_message_server( &msg )) > 0)
        {
#if MYOS_SENDTRACE
            if (sendtrace_enabled()) { static int c; char tb[160]; if (c++ < 300) { snprintf(tb, sizeof(tb), "[SENDTRACE] enq owner=%u sender=%u msg=0x%x win=%x t=%u\n", (unsigned)msg.owner_tid, (unsigned)msg.sender_tid, (unsigned)msg.msg, (unsigned)msg.win, (unsigned)NtGetTickCount()); myos_print(tb); } }
#endif
            MYOS_HOTPATH_DBG("[SHIM][win32srv] send_message server-queued owner=%u sender=%u msg=0x%x type=%d id=%u\n",
                             (unsigned)msg.owner_tid, (unsigned)msg.sender_tid,
                             msg.msg, msg.type, msg.server_msg_id);
        }
        else if (sent_status < 0)
        {
            DbgPrint("[SHIM] sent message server-unavailable owner=%u sender=%u msg=0x%x type=%d\n",
                     (unsigned)msg.owner_tid, (unsigned)msg.sender_tid,
                     msg.msg, msg.type);
            return STATUS_NOT_IMPLEMENTED;
        }
        else if ((sent_status = queue_post_sent_message_payload_server( &msg, info )) > 0)
        {
#if MYOS_SENDTRACE
            if (sendtrace_enabled()) { static int c; char tb[160]; if (c++ < 300) { snprintf(tb, sizeof(tb), "[SENDTRACE] enq owner=%u sender=%u msg=0x%x win=%x t=%u\n", (unsigned)msg.owner_tid, (unsigned)msg.sender_tid, (unsigned)msg.msg, (unsigned)msg.win, (unsigned)NtGetTickCount()); myos_print(tb); } }
#endif
            MYOS_HOTPATH_DBG("[SHIM][win32srv] send_message payload server-queued owner=%u sender=%u msg=0x%x type=%d id=%u payload=%u\n",
                             (unsigned)msg.owner_tid, (unsigned)msg.sender_tid,
                             msg.msg, msg.type, msg.server_msg_id,
                             (unsigned)info->u.req.request_header.request_size);
        }
        else if (sent_status < 0)
        {
            if (sent_status == -2) return STATUS_NO_MEMORY;
            if (sent_status == -3) return STATUS_BUFFER_OVERFLOW;
            DbgPrint("[SHIM] sent payload server-unavailable owner=%u sender=%u msg=0x%x type=%d\n",
                     (unsigned)msg.owner_tid, (unsigned)msg.sender_tid,
                     msg.msg, msg.type);
            return STATUS_NOT_IMPLEMENTED;
        }
        else
        {
            DbgPrint("[SHIM] sent message unsupported owner=%u sender=%u msg=0x%x type=%d data=%u\n",
                     (unsigned)msg.owner_tid, (unsigned)msg.sender_tid,
                     msg.msg, msg.type, info->data_count);
            return STATUS_NOT_IMPLEMENTED;
        }

        if (msg.msg == 0x806f)
        {
#if MYOS_WINE_HOTPATH_DEBUG
            static int msg806f_enqueue_log_count = 0;
            if (msg806f_enqueue_log_count++ < 120)
                DbgPrint("[SHIM] msg806f enqueue owner=%u reqid=%u win=%x type=%d wp=0x%llx lp=0x%llx qcount=%d bits=0x%x\n",
                         (unsigned)msg.owner_tid, (unsigned)req->id,
                         (unsigned)msg.win, msg.type,
                         (unsigned long long)msg.wparam,
                         (unsigned long long)msg.lparam, 0,
                         queue_bits_for_message( &msg ));
#endif
        }
        MYOS_HOTPATH_DBG("[SHIM] send_message tid=%u type=%d win=%x msg=0x%x qcount=%d\n",
                         req->id, req->type, (unsigned)req->win, req->msg, 0);
    }

    return 0;
}

/* ---- for the driver: the keys as WIN32SRV knows them (all Windows programs share that state) ---- */
static int fetch_desktop_keys( void )
{
    unsigned char keys[256];
    wsr_key_state_info_t st;
    uint32_t status;

    if (win32srv_key_state_get( 1u, -1, queue_needs_input_keystate_lock() ? 1u : 0u, keys, sizeof(keys), &st, &status ) || status) return 0;
    apply_server_desktop_key_state( keys, st.serial );
    refresh_input_key_state();
    return 1;
}
/* does a window of this process hold the mouse (a menu is open, something is being dragged)? */
/* The screen may have another size now (drivers/gfx.c gfx_set_mode).  This program's desktop window is as large as the screen; `tell`: the window
 * server hears it at once and tells all the others (win32srv.c screen_check), else it has known before us. */
void myos_shim_screen_changed( int tell )
{
    shim_fb_info_t fb;
    window_data_t *dw;
    wsr_window_rects_info_t rects, now;
    uint32_t status;

    memset( &fb, 0, sizeof(fb) );
    if (!shim_screen_w || myos_get_fb_info( &fb ) != 0 || !fb.width || !fb.height ||
        ((int)fb.width == shim_screen_w && (int)fb.height == shim_screen_h)) return;
    shim_screen_w = (int)fb.width;
    shim_screen_h = (int)fb.height;
    if (!desktop_window || !(dw = find_window( desktop_window ))) return;
    dw->window_rect.right = shim_screen_w;
    dw->window_rect.bottom = shim_screen_h;
    dw->client_rect = dw->visible_rect = dw->surface_rect = dw->window_rect;
    if (!tell) return;
    fill_server_window_rects( &rects, dw );
    (win32srv_window_rects_set)( &rects, &now, &status );   /* the screen's own pixels: past the wrapper for programs that are stretched; with an answer, so it is known everywhere now */
}

int myos_shim_own_capture( void )
{
    input_view_t v;

    get_input_view( &v );
    return v.own.capture || (v.front.capture && window_belongs_to_current_process( v.front.capture ));
}
/* 1 scroll lock, 2 num lock, 4 caps lock */
unsigned int myos_shim_locks( void )
{
    return (desktop_key_state[VK_SCROLL] & 1) | (desktop_key_state[VK_NUMLOCK] & 1) << 1 | (desktop_key_state[VK_CAPITAL] & 1) << 2;
}
/* A window gets the keyboard: Shift, Ctrl, Alt and the Windows keys are set as they are held now (left | right << 1 of each,
 * in this order), the lock keys as their lamps say (1 scroll, 2 num, 4 caps).  Their press or release may have gone to a
 * program that is no Windows program; no messages are sent. */
void myos_shim_sync_modifiers( unsigned int held, unsigned int locks )
{
    static const unsigned char vk[8] = { VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN };
    static const unsigned char both[3] = { VK_SHIFT, VK_CONTROL, VK_MENU }, lamp[3] = { VK_SCROLL, VK_NUMLOCK, VK_CAPITAL };
    unsigned char keys[256];
    wsr_key_state_info_t st;
    uint32_t status = 0;
    int i, changed = 0, lock = queue_needs_input_keystate_lock();

    if (!fetch_desktop_keys()) return;
    memcpy( keys, desktop_key_state, 256 );
    for (i = 0; i < 8; i++)
    {
        int down = held >> i & 1;
        if (!(keys[vk[i]] & 0x80) == !down) continue;
        keys[vk[i]] = (keys[vk[i]] & 1) | (down ? 0x80 : 0);
        changed = 1;
    }
    for (i = 0; i < 3; i++)
    {
        int down = held >> (i * 2) & 3;
        if (!(keys[both[i]] & 0x80) == !down) continue;
        keys[both[i]] = (keys[both[i]] & 1) | (down ? 0x80 : 0);
        changed = 1;
    }
    for (i = 0; i < 3; i++)
    {
        if ((keys[lamp[i]] & 1) == (locks >> i & 1)) continue;
        keys[lamp[i]] ^= 1;
        changed = 1;
    }
    if (!changed || win32srv_key_state_set( 1u, lock ? 1u : 0u, keys, 256, &st, &status ) < 0 || status) return;
    apply_server_desktop_key_state( keys, st.serial );
    refresh_input_key_state();
}

/* this program asked for the steps of the mouse itself (RegisterRawInputDevices) */
static int raw_mouse_wanted;
int myos_shim_raw_mouse( void ) { return raw_mouse_wanted; }

static unsigned int handle_send_hardware_message( struct __server_request_info *info )
{
    struct send_hardware_message_request *req = &info->u.req.send_hardware_message_request;
    struct send_hardware_message_reply *reply = &info->u.reply.send_hardware_message_reply;
    queued_msg_t msg_storage;
    queued_msg_t *m = &msg_storage;
    user_handle_t req_win = req->win;
    int input_type = req->input.type;
    int mouse_x = req->input.mouse.x;
    int mouse_y = req->input.mouse.y;
    unsigned int mouse_data = req->input.mouse.data;
    unsigned int mouse_flags = req->input.mouse.flags;
    unsigned int mouse_time = req->input.mouse.time;
    lparam_t mouse_info = req->input.mouse.info;
    unsigned short kbd_vkey = req->input.kbd.vkey;
    unsigned short kbd_scan = req->input.kbd.scan;
    unsigned int kbd_flags = req->input.kbd.flags;
    unsigned int kbd_time = req->input.kbd.time;
    lparam_t kbd_info = req->input.kbd.info;
    unsigned int hw_msg = req->input.hw.msg;
    lparam_t hw_wparam = req->input.hw.wparam;
    lparam_t hw_lparam = req->input.hw.lparam;
    struct hid_input hw_hid = req->input.hw.hid;
    unsigned int send_flags = req->flags;
    unsigned int msg = 0;
    unsigned int mouse_wparam = 0;
    user_handle_t target_win = req_win;
    thread_id_t target_tid = 0;
    int key_state_changed = 0;
    int combo_mouse_log = 0;
    lparam_t mouse_steps = 0;                   /* for raw input, WSR_MOUSE_STEPS */
    int before_x = 0, before_y = 0, moves_pointer = 0;
    input_view_t v;
    user_handle_t capture = 0, focus = 0;

    /* req/reply share the same union storage. Copy request fields to locals
     * before writing the reply, otherwise we destroy win/x/y on entry. */
    memset( reply, 0, sizeof(*reply) );
    get_input_view( &v );
    /* input a program makes up without a time happens now (with 0 every second click on a place was a double click) */
    if (!mouse_time) mouse_time = NtGetTickCount();
    if (!kbd_time) kbd_time = NtGetTickCount();

    if (input_type == INPUT_MOUSE)
    {
        if (!(send_flags & SEND_HWMSG_INJECTED))
        {
            mouse_steps = mouse_info;           /* from the driver: a mouse has no extra information */
            mouse_info = 0;
        }
        if (mouse_flags & MOUSEEVENTF_WHEEL)
        {
            mouse_wparam = (mouse_data & 0xffffu) << 16;
            msg = WM_MOUSEWHEEL;
        }
        else if (mouse_flags & MOUSEEVENTF_HWHEEL)
        {
            mouse_wparam = (mouse_data & 0xffffu) << 16;
            msg = WM_MOUSEHWHEEL;
        }
        else if (mouse_flags & MOUSEEVENTF_XDOWN)
        {
            mouse_wparam = (mouse_data & 0xffffu) << 16;
            msg = WM_XBUTTONDOWN;
        }
        else if (mouse_flags & MOUSEEVENTF_XUP)
        {
            mouse_wparam = (mouse_data & 0xffffu) << 16;
            msg = WM_XBUTTONUP;
        }
        else if (mouse_flags & MOUSEEVENTF_MIDDLEDOWN)
            msg = WM_MBUTTONDOWN;
        else if (mouse_flags & MOUSEEVENTF_MIDDLEUP)
            msg = WM_MBUTTONUP;
        else if (mouse_flags & MOUSEEVENTF_RIGHTDOWN)
            msg = WM_RBUTTONDOWN;
        else if (mouse_flags & MOUSEEVENTF_RIGHTUP)
            msg = WM_RBUTTONUP;
        else if (mouse_flags & MOUSEEVENTF_LEFTDOWN)
            msg = WM_LBUTTONDOWN;
        else if (mouse_flags & MOUSEEVENTF_LEFTUP)
            msg = WM_LBUTTONUP;
        else if (mouse_flags & MOUSEEVENTF_MOVE)
            msg = WM_MOUSEMOVE;
        else
            return 0;

        if (mouse_flags & MOUSEEVENTF_MOVE)
        {
            int known = 0;

            if ((send_flags & SEND_HWMSG_INJECTED) || !(mouse_flags & MOUSEEVENTF_ABSOLUTE))
                known = get_server_cursor_point( &before_x, &before_y );
            if (!(mouse_flags & MOUSEEVENTF_ABSOLUTE) && known)
            {
                mouse_x += before_x;
                mouse_y += before_y;
            }
            if ((send_flags & SEND_HWMSG_INJECTED) && known)
            {
                moves_pointer = 1;              /* the pointer of the screen goes along (message.c, reply->new_x), also over windows of other programs */
                mouse_steps = WSR_MOUSE_STEPS | (mouse_data && !mouse_wparam ? mouse_data :         /* NtUserSendInput: before the acceleration */
                                                 (unsigned short)(mouse_x - before_x) | (unsigned int)(unsigned short)(mouse_y - before_y) << 16);
                if (mouse_x >= (int)shim_screen_width()) mouse_x = shim_screen_width() - 1;
                if (mouse_y >= (int)shim_screen_height()) mouse_y = shim_screen_height() - 1;
                if (mouse_x < 0) mouse_x = 0;
                if (mouse_y < 0) mouse_y = 0;
                {
                    extern void myos_driver_keep_inside( int *x, int *y );          /* ClipCursor */
                    myos_driver_keep_inside( &mouse_x, &mouse_y );
                }
                if (mouse_x == before_x && mouse_y == before_y && (unsigned int)mouse_steps) mouse_steps |= WSR_MOUSE_STILL;
                reply->prev_x = before_x; reply->prev_y = before_y;
                reply->new_x = mouse_x; reply->new_y = mouse_y;
            }
            record_cursor_history( mouse_x, mouse_y,
                                   mouse_time ? mouse_time : NtGetTickCount(),
                                   mouse_info );
        }
        else if (!target_win)
        {
            /* a button from SendInput / mouse_event without a move has no position of its own: where the pointer is, also while a
             * window holds the mouse (it was 0,0 then: no made-up click ever ended on its button) */
            int cursor_x, cursor_y;

            if (get_server_cursor_point( &cursor_x, &cursor_y ))
            {
                mouse_x = cursor_x;
                mouse_y = cursor_y;
            }
        }

        if ((capture = input_capture( &v, msg, send_flags & SEND_HWMSG_INJECTED ))) target_win = capture;
        else
        {
            user_handle_t modal_target = get_modal_mouse_target( target_win, &v );

            if (modal_target)
            {
                static int modal_route_log_count = 0;

                if (msg != WM_MOUSEMOVE || modal_route_log_count++ < 32)
                    DbgPrint("[SHIM] mouse modal-route req=%x active=%x focus=%x target=%x msg=0x%x pt=(%d,%d)\n",
                             (unsigned)req_win, (unsigned)v.own.active,
                             (unsigned)v.own.focus, (unsigned)modal_target,
                             msg, mouse_x, mouse_y);
                target_win = modal_target;
            }
            else if (!target_win)
                target_win = get_window_from_server_point( mouse_x, mouse_y );
        }
        target_tid = window_owner_tid( target_win );
        if (!target_tid)
        {
            static int drop_mouse_log_count = 0;
            if (drop_mouse_log_count++ < 32)
                DbgPrint("[SHIM] drop_hardware_mouse dead target=%x req=%x msg=0x%x flags=0x%x\n",
                         (unsigned)target_win, (unsigned)req_win, msg, mouse_flags);
#if MYOS_WINE_INPUT_HANG_DEBUG
            {
                static unsigned int last_drop_mouse_log;

                if (input_diag_should_log_interval( &last_drop_mouse_log, 1000 ))
                    input_diag_log_state( "drop-mouse", current_thread_id(), msg,
                                          mouse_flags, 0, 0,
                                          (unsigned int)target_win,
                                          (unsigned int)req_win );
            }
#endif
            return 0;
        }
        key_state_changed = 1;

        combo_mouse_log = handle_is_combo_related( req_win ) ||
                          handle_is_combo_related( target_win ) ||
                          handle_is_combo_related( capture );
        if (combo_mouse_log)
        {
            static int combo_move_log_count = 0;
            if (msg != WM_MOUSEMOVE || combo_move_log_count++ < 80)
            {
                char req_cls[64];
                char target_cls[64];
                char capture_cls[64];
                WINE_COMBO_LOGF("mouse route msg=0x%x flags=0x%x req=%x req_class=%s target=%x target_class=%s capture=%x capture_class=%s screen=(%d,%d) wparam=0x%x qcount=%d",
                                msg,
                                mouse_flags,
                                (unsigned)req_win,
                                window_class_debug_name( find_window( req_win ), req_cls, sizeof(req_cls) ),
                                (unsigned)target_win,
                                window_class_debug_name( find_window( target_win ), target_cls, sizeof(target_cls) ),
                                (unsigned)capture,
                                window_class_debug_name( find_window( capture ), capture_cls, sizeof(capture_cls) ),
                                mouse_x,
                                mouse_y,
                                mouse_wparam,
                                0);
            }
        }
    }
    else if (input_type == INPUT_KEYBOARD)
    {
        int key_up = !!(kbd_flags & KEYEVENTF_KEYUP);
        int externded = !!(kbd_flags & KEYEVENTF_EXTENDEDKEY);
        int alt_down = !!(desktop_key_state[VK_MENU] & 0x80);
        int ctrl_down = !!(desktop_key_state[VK_CONTROL] & 0x80);
        int unicode = !!(kbd_flags & 0x0004 /* KEYEVENTF_UNICODE */);
        int sys = 0;
        static int alt_alone;               /* Alt went down, and no other key since */
        unsigned int lp_flags = 0;

        /* a key given by its scan code (SendInput) comes with the marks of the layout table */
        if (!unicode && (kbd_vkey & 0x0800 /* KBDNUMPAD */) && (desktop_key_state[VK_NUMLOCK] & 1) && !(desktop_key_state[VK_SHIFT] & 0x80))
        {
            static const unsigned char pad[][2] = { { VK_INSERT, VK_NUMPAD0 }, { VK_END, VK_NUMPAD1 }, { VK_DOWN, VK_NUMPAD2 }, { VK_NEXT, VK_NUMPAD3 },
                { VK_LEFT, VK_NUMPAD4 }, { VK_CLEAR, VK_NUMPAD5 }, { VK_RIGHT, VK_NUMPAD6 }, { VK_HOME, VK_NUMPAD7 }, { VK_UP, VK_NUMPAD8 },
                { VK_PRIOR, VK_NUMPAD9 }, { VK_DELETE, VK_DECIMAL } };
            unsigned int i;
            for (i = 0; i < sizeof(pad) / sizeof(pad[0]); i++) if (pad[i][0] == (kbd_vkey & 0xff)) { kbd_vkey = pad[i][1]; break; }
        }
        kbd_vkey &= 0xff;

        /* Unicode input (SendInput KEYEVENTF_UNICODE, the MyOS driver for
         * characters of non-US layouts): VK_PACKET with the character in the
         * high word of lParam, which TranslateMessage turns into WM_CHAR -
         * like wineserver's queue_keyboard_message. */
        if (unicode)
        {
            kbd_vkey = 0xE7 /* VK_PACKET */;
            alt_down = 0;
            externded = 0;
        }

        focus = input_that_counts( &v, send_flags & SEND_HWMSG_INJECTED )->focus;
        target_win = focus ? focus : input_that_counts( &v, send_flags & SEND_HWMSG_INJECTED )->active;
        if (!target_win) target_win = req_win;
        target_tid = window_owner_tid( target_win );
        if (!target_tid)
        {
            static int drop_key_log_count = 0;
            if (drop_key_log_count++ < 32)
                DbgPrint("[SHIM] drop_hardware_key dead target=%x focus=%x active=%x vk=0x%x flags=0x%x\n",
                         (unsigned)target_win, (unsigned)focus, (unsigned)v.own.active,
                         kbd_vkey, kbd_flags);
#if MYOS_WINE_INPUT_HANG_DEBUG
            {
                static unsigned int last_drop_key_log;

                if (input_diag_should_log_interval( &last_drop_key_log, 1000 ))
                    input_diag_log_state( "drop-key", current_thread_id(), kbd_vkey,
                                          kbd_flags, 0, 0,
                                          (unsigned int)target_win,
                                          (unsigned int)focus );
            }
#endif
            return 0;
        }

        key_state_changed = 1;

        /* Which of them are WM_SYSKEY messages (wineserver's queue_keyboard_message): keys pressed with Alt, but not with
         * Ctrl and Alt = AltGr, which types; Alt itself, its release only when no other key came in between; F10 */
        switch (kbd_vkey)
        {
        case VK_LMENU: case VK_RMENU: case VK_MENU:
            if (key_up) { sys = alt_down && alt_alone; alt_alone = 0; }
            else { sys = !ctrl_down; if (sys && !alt_down) alt_alone = 1; }
            alt_down = !key_up;
            break;
        case VK_LCONTROL: case VK_RCONTROL: case VK_CONTROL:
            sys = key_up && alt_down;
            if (sys) alt_alone = 0;
            break;
        case VK_F10:
            sys = 1;
            alt_alone = 0;
            break;
        default:
            sys = alt_down && !ctrl_down && !unicode;
            alt_alone = 0;
        }
        msg = sys ? (key_up ? WM_SYSKEYUP : WM_SYSKEYDOWN)
                  : (key_up ? WM_KEYUP : WM_KEYDOWN);

        lp_flags |= 1;
        lp_flags |= ((unsigned int)(kbd_scan & (unicode ? 0xffff : 0xff))) << 16;
        if (externded) lp_flags |= 1u << 24;
        if (key_up) lp_flags |= (1u << 30) | (1u << 31);
        else if (!unicode && (desktop_key_state[kbd_vkey] & 0x80)) lp_flags |= 1u << 30;        /* it was down already: a repeat */
        /* the context code (KF_ALTDOWN, bit 29): Alt is held while this key goes down or up.
         * DefWindowProc opens a menu only for WM_SYSKEYDOWN / WM_SYSCHAR that carry it - without
         * it neither a tap on Alt nor Alt+letter reached a Windows program's menu bar. */
        if (alt_down && !unicode) lp_flags |= 1u << 29;

        memset( m, 0, sizeof(*m) );
        m->win = target_win;
        m->msg = msg;
        m->wparam = kbd_vkey;
        m->lparam = lp_flags;
        m->type = MSG_HARDWARE;
        if (!myos_win32u_get_cursor_pos_fast( &m->x, &m->y )) m->x = m->y = 0;
        m->time = kbd_time;
        m->owner_tid = target_tid;
        m->hw_id = alloc_server_hw_id();
        if (!m->hw_id) return STATUS_NOT_IMPLEMENTED;
        m->hw_data.info = kbd_info;
        m->hw_data.size = 0;
        m->hw_data.hw_id = m->hw_id;
        m->hw_data.flags = send_flags;
        m->hw_data.source.device = 0;
        m->hw_data.source.origin = 0;
        m->hw_data.rawinput.type = 0;
        m->hw_data.rawinput.device = 0;
        m->hw_data.rawinput.wparam = 0;
        m->hw_data.rawinput.usage = 0;

        MYOS_HOTPATH_DBG("[SHIM] send_hardware_message kbd win=%x focus=%x msg=0x%x vk=0x%x scan=0x%x flags=0x%x hw_id=%u qcount_before=%d\n",
                         (unsigned)target_win, (unsigned)focus, msg, kbd_vkey, kbd_scan,
                         kbd_flags, m->hw_id, 0);
        goto enqueue_done;
    }
    else if (input_type == INPUT_HARDWARE)
    {
        unsigned char *request_alloc = NULL;
        const void *request_payload = NULL;
        unsigned int request_payload_size = 0;
        unsigned char *hid_payload = NULL;
        unsigned int hid_payload_size = 0;
        unsigned int status;

        msg = hw_msg;
        target_win = req_win;
        target_tid = window_owner_tid( target_win );
        if (!msg || !target_tid)
        {
            static int drop_hardware_log_count = 0;
            if (drop_hardware_log_count++ < 32)
                DbgPrint("[SHIM] drop_hardware_input dead target=%x msg=0x%x\n",
                         (unsigned)target_win, msg);
            return 0;
        }

        memset( m, 0, sizeof(*m) );
        m->win = target_win;
        m->msg = msg;
        m->wparam = hw_wparam;
        m->lparam = hw_lparam;
        m->type = MSG_HARDWARE;
        m->time = NtGetTickCount();
        m->owner_tid = target_tid;
        m->hw_id = alloc_server_hw_id();
        if (!m->hw_id) return STATUS_NOT_IMPLEMENTED;
        m->hw_data.info = 0;
        m->hw_data.size = sizeof(struct hardware_msg_data);
        m->hw_data.hw_id = m->hw_id;
        m->hw_data.flags = send_flags;
        m->hw_data.source.device = 0;
        m->hw_data.source.origin = 0;
        m->hw_data.rawinput.type = 0;
        m->hw_data.rawinput.device = 0;
        m->hw_data.rawinput.wparam = 0;
        m->hw_data.rawinput.usage = 0;

        if (msg == WM_INPUT)
        {
            status = collect_server_request_data( info, &request_alloc,
                                                  &request_payload,
                                                  &request_payload_size );
            if (status != STATUS_SUCCESS)
                return status;
            status = build_rawhid_payload( &hw_hid, request_payload,
                                           request_payload_size,
                                           &hid_payload, &hid_payload_size );
            free( request_alloc );
            if (status != STATUS_SUCCESS)
                return status;

            m->hw_data.size = sizeof(struct hardware_msg_data) +
                              hid_payload_size;
            m->hw_data.rawinput.type = RIM_TYPEHID;
            m->hw_data.rawinput.device = hw_hid.device ?
                hw_hid.device : wine_rawinput_handle_for_usage( hw_hid.usage );
            m->hw_data.rawinput.wparam = hw_wparam ? (unsigned int)hw_wparam :
                                         RIM_INPUT;
            m->hw_data.rawinput.usage = hw_hid.usage;
        }
        else if (msg == WM_INPUT_DEVICE_CHANGE)
        {
            m->hw_data.rawinput.type = RIM_TYPEHID;
            m->hw_data.rawinput.device = hw_hid.device ?
                hw_hid.device : wine_rawinput_handle_for_usage( hw_hid.usage );
            m->hw_data.rawinput.wparam = (unsigned int)hw_wparam;
            m->hw_data.rawinput.usage = hw_hid.usage;
            if (!m->lparam)
                m->lparam = (lparam_t)m->hw_data.rawinput.device;
        }

        MYOS_HOTPATH_DBG("[SHIM] send_hardware_message hw win=%x msg=0x%x hw_id=%u raw_type=%d raw_size=%u\n",
                         (unsigned)target_win, msg, m->hw_id,
                         m->hw_data.rawinput.type, hid_payload_size);

        if (queue_post_hardware_message_payload_server( m, hid_payload,
                                                        hid_payload_size ))
        {
            free( hid_payload );
            goto hardware_update_done;
        }

        free( hid_payload );
        DbgPrint("[SHIM] hardware payload message server-unavailable tid=%u win=%x msg=0x%x hw=%u\n",
                 (unsigned)m->owner_tid, (unsigned)m->win, m->msg, m->hw_id);
        memset( m, 0, sizeof(*m) );
        return STATUS_NOT_IMPLEMENTED;
    }
    else return 0;

    memset( m, 0, sizeof(*m) );
    m->win = target_win;
    m->msg = msg;
    m->wparam = mouse_wparam;
    m->lparam = mouse_steps;
    m->type = MSG_HARDWARE;
    m->x = mouse_x;
    m->y = mouse_y;
    m->time = mouse_time;
    m->owner_tid = target_tid;
    m->hw_id = alloc_server_hw_id();
    if (!m->hw_id) return STATUS_NOT_IMPLEMENTED;
    m->hw_data.info = mouse_info;
    m->hw_data.size = 0;
    m->hw_data.hw_id = m->hw_id;
    m->hw_data.flags = send_flags;
    m->hw_data.source.device = 0;
    m->hw_data.source.origin = 0;
    m->hw_data.rawinput.type = 0;
    m->hw_data.rawinput.device = 0;
    m->hw_data.rawinput.wparam = 0;
    m->hw_data.rawinput.usage = 0;

    MYOS_HOTPATH_DBG("[SHIM] send_hardware_message req=%x target=%x capture=%x msg=0x%x flags=0x%x pt=(%d,%d) hw_id=%u qcount_before=%d\n",
                     (unsigned)req_win, (unsigned)target_win, (unsigned)capture,
                     msg, mouse_flags, mouse_x, mouse_y, m->hw_id, 0);

enqueue_done:
    if (queue_post_hardware_message_server( m ))
        goto hardware_update_done;

    DbgPrint("[SHIM] hardware message server-unavailable tid=%u win=%x msg=0x%x hw=%u\n",
             (unsigned)m->owner_tid, (unsigned)m->win, m->msg, m->hw_id);
    memset( m, 0, sizeof(*m) );
    return STATUS_NOT_IMPLEMENTED;
hardware_update_done:
    cache_last_input_time( m->time );

#if MYOS_WINE_INPUT_HANG_DEBUG
    {
        static unsigned int last_hw_move_log;
        int important = (input_type == INPUT_KEYBOARD) || (msg != WM_MOUSEMOVE);

        if (important || input_diag_should_log_interval( &last_hw_move_log, 2500 ))
        {
            char line[360];
            unsigned int now_diag = NtGetTickCount();

            snprintf( line, sizeof(line),
                      "[WINE-HANG:hw-enqueue t=%u.%03u] pid=%u curtid=%u owner=%u "
                      "itype=%d msg=0x%x win=%x req=%x focus=%x active=%x capture=%x "
                      "hw=%u qcnt=%d bits=0x%x vk=0x%x flags=0x%x pt=(%d,%d)\n",
                      now_diag / 1000, now_diag % 1000, current_process_id(),
                      (unsigned int)current_thread_id(), (unsigned int)m->owner_tid,
                      input_type, msg, (unsigned int)m->win, (unsigned int)req_win,
                      (unsigned int)v.own.focus, (unsigned int)v.own.active,
                      (unsigned int)capture, m->hw_id, 0, 0,
                      kbd_vkey, input_type == INPUT_MOUSE ? mouse_flags : kbd_flags,
                      m->x, m->y );
            myos_wine_print_always( line );
        }
    }
#endif

    if (input_type == INPUT_MOUSE)
    {
        record_cursor_history( m->x, m->y, m->time, m->hw_data.info );
    }

    if (key_state_changed)
    {
        unsigned char server_keys[256];
        wsr_key_state_info_t server_key_state;
        uint32_t status;
        int input_lock;

        /* Wine set_queue_bits(QS_KEY|QS_MOUSEBUTTON): freeze the input key
         * state until this message has been dequeued. */
        if (hw_msg_locks_keystate( msg )) input_keystate_pending++;
        input_lock = queue_needs_input_keystate_lock();

        if (win32srv_key_state_apply_message( WSR_KEY_STATE_DESKTOP,
                                              input_lock ? 1u : 0u,
                                              msg, (uint64_t)m->wparam,
                                              server_keys, sizeof(server_keys),
                                              &server_key_state,
                                              &status ) == 0 &&
            status == STATUS_SUCCESS)
        {
            apply_server_desktop_key_state( server_keys, server_key_state.serial );
            refresh_input_key_state();
        }
        else
        {
            DbgPrint("[SHIM] desktop_key_state server-unavailable msg=0x%x wp=0x%llx\n",
                     msg, (unsigned long long)m->wparam);
        }
    }

    reply->wait = 0;
    if (moves_pointer) return 0;
    reply->prev_x = mouse_x;
    reply->prev_y = mouse_y;
    reply->new_x = mouse_x;
    reply->new_y = mouse_y;
    return 0;
}

static unsigned int handle_post_quit_message( struct __server_request_info *info )
{
    struct post_quit_message_request *req = &info->u.req.post_quit_message_request;
    queued_msg_t msg;

    memset( &msg, 0, sizeof(msg) );
    msg.win = 0;
    msg.msg = 0x0012; /* WM_QUIT */
    msg.wparam = req->exit_code;
    msg.lparam = 0;
    msg.type = MSG_POSTED;
    msg.hw_id = WSR_QUIT_MARK;
    msg.x = 0;
    msg.y = 0;
    msg.time = NtGetTickCount();
    msg.owner_tid = current_thread_id();
    {
        unsigned int status = post_server_owned_message( &msg );
        if (status) return status;
    }
    DbgPrint("[SHIM] post_quit exit=%d qcount=%d server_msg=%u\n",
             req->exit_code, 0, msg.server_msg_id);

    return 0;
}

static unsigned int handle_set_win_timer( struct __server_request_info *info )
{
    struct set_win_timer_request *req = &info->u.req.set_win_timer_request;
    struct set_win_timer_reply *reply = &info->u.reply.set_win_timer_reply;
    thread_id_t owner_tid;
    lparam_t id = req->id;
    window_data_t *wnd = NULL;
    unsigned int rate = req->rate ? req->rate : 1;
    uint64_t server_id = 0;

    if (req->win)
    {
        wnd = find_window( req->win );
        owner_tid = window_owner_tid( req->win );
        if (!owner_tid) return 0xC0000008; /* STATUS_INVALID_HANDLE */
        if (wnd && !wnd->owner_tid) wnd->owner_tid = owner_tid;
    }
    else
    {
        owner_tid = current_thread_id();
        if (!get_thread_queue_event( owner_tid, 1 )) return 0xC000009A;
    }

    if (win32srv_timer_set( (uint32_t)owner_tid, (uint32_t)req->win,
                            req->msg, (uint64_t)id, rate,
                            (uint64_t)req->lparam, MYOS_QS_TIMER,
                            &server_id ) < 0)
    {
        DbgPrint("[TIMER] set server-unavailable tid=%u hwnd=%x msg=0x%x id=0x%llx rate=%u\n",
                 (unsigned)owner_tid, (unsigned)req->win, req->msg,
                 (unsigned long long)id, rate);
        return STATUS_NOT_IMPLEMENTED;
    }

    reply->id = (lparam_t)server_id;
    return 0;
}

static unsigned int handle_kill_win_timer( struct __server_request_info *info )
{
    struct kill_win_timer_request *req = &info->u.req.kill_win_timer_request;
    thread_id_t owner_tid;
    int server_rc;

    if (req->win)
    {
        window_data_t *wnd = find_window( req->win );
        owner_tid = window_owner_tid( req->win );
        if (!owner_tid) return 0xC0000008; /* STATUS_INVALID_HANDLE */
        if (wnd && !wnd->owner_tid) wnd->owner_tid = owner_tid;
    }
    else owner_tid = current_thread_id();

    server_rc = win32srv_timer_kill( (uint32_t)owner_tid,
                                     (uint32_t)req->win,
                                     req->msg,
                                     (uint64_t)req->id );
    if (server_rc < 0)
    {
        DbgPrint("[TIMER] kill server-unavailable tid=%u hwnd=%x msg=0x%x id=0x%llx\n",
                 (unsigned)owner_tid, (unsigned)req->win, req->msg,
                 (unsigned long long)req->id);
        return STATUS_NOT_IMPLEMENTED;
    }
    if (server_rc > 0) return 0xC000000D; /* STATUS_INVALID_PARAMETER */
    return 0;
}

/* ========================================================================
 * Caret handlers
 *
 * The text caret is entirely driven server-side (in real Wine) from three
 * fields per thread_input: caret window, caret_rect, caret_hide count, and
 * caret_state (blink on/off). CreateCaret calls set_caret_window to assign
 * ownership; ShowCaret/HideCaret/SetCaretPos call set_caret_info with bit
 * flags. Each request returns the PREVIOUS values so the caller can decide
 * whether to redraw or start/stop the blink timer.
 * ======================================================================== */

#define SRV_SET_CARET_POS       0x01
#define SRV_SET_CARET_HIDE      0x02
#define SRV_SET_CARET_STATE     0x04
#define SRV_CARET_STATE_OFF          0
#define SRV_CARET_STATE_ON           1
#define SRV_CARET_STATE_TOGGLE       2
#define SRV_CARET_STATE_ON_IF_MOVED  3

int myos_win32u_set_caret_window_fast( user_handle_t handle, int width, int height,
                                       user_handle_t *previous, struct rectangle *old_rect,
                                       int *old_hide, int *old_state )
{
    wsr_input_state_t now = {0}, was;
    input_part_t p;
    unsigned int status;

    if (!shim_initialized) myos_server_shim_init();
    now.caret = (uint32_t)handle;
    now.caret_right = width;
    now.caret_bottom = height;
    now.caret_hide = 1;                 /* a new caret is hidden until ShowCaret */
    if ((status = set_input_state( WSR_INPUT_CARET, &now, &was ))) return status;
    input_part_from_state( &p, &was );
    if (previous) *previous = p.caret;
    if (old_rect) *old_rect = p.caret_rect;
    if (old_hide) *old_hide = p.caret_hide;
    if (old_state) *old_state = p.caret_state;
    return STATUS_SUCCESS;
}

int myos_win32u_set_caret_info_fast( unsigned int flags, user_handle_t handle,
                                     int x, int y, int hide, int state,
                                     user_handle_t *full_handle, struct rectangle *old_rect,
                                     int *old_hide, int *old_state )
{
    wsr_input_state_t now = {0}, was;
    input_part_t p;

    if (!shim_initialized) myos_server_shim_init();
    if (!get_own_input( &p )) return STATUS_NOT_IMPLEMENTED;
    if (full_handle) *full_handle = p.caret;
    if (old_rect) *old_rect = p.caret_rect;
    if (old_hide) *old_hide = p.caret_hide;
    if (old_state) *old_state = p.caret_state;
    if (handle && handle != p.caret) return STATUS_ACCESS_DENIED;

    now.caret = (uint32_t)p.caret;
    now.caret_left = p.caret_rect.left;
    now.caret_top = p.caret_rect.top;
    now.caret_right = p.caret_rect.right;
    now.caret_bottom = p.caret_rect.bottom;
    now.caret_hide = p.caret_hide;
    now.caret_state = p.caret_state;
    if (flags & SRV_SET_CARET_POS)
    {
        now.caret_left = x;
        now.caret_top = y;
        now.caret_right += x - p.caret_rect.left;
        now.caret_bottom += y - p.caret_rect.top;
    }
    if (flags & SRV_SET_CARET_HIDE)
    {
        now.caret_hide += hide;
        if (now.caret_hide < 0) now.caret_hide = 0;
    }
    if (flags & SRV_SET_CARET_STATE)
    {
        switch (state)
        {
        case SRV_CARET_STATE_OFF:    now.caret_state = 0; break;
        case SRV_CARET_STATE_ON:     now.caret_state = 1; break;
        case SRV_CARET_STATE_TOGGLE: now.caret_state = !p.caret_state; break;
        case SRV_CARET_STATE_ON_IF_MOVED:
            if (x != p.caret_rect.left || y != p.caret_rect.top) now.caret_state = 1;
            break;
        }
    }
    return set_input_state( WSR_INPUT_CARET, &now, &was );
}

static unsigned int handle_set_caret_window( struct __server_request_info *info )
{
    /* request and reply are one block of memory: the request's fields first */
    struct set_caret_window_request req = info->u.req.set_caret_window_request;
    struct set_caret_window_reply *reply = &info->u.reply.set_caret_window_reply;
    user_handle_t previous = 0;
    struct rectangle rect = {0};
    int hide = 1, state = 0;
    unsigned int status = myos_win32u_set_caret_window_fast( req.handle, req.width, req.height, &previous, &rect, &hide, &state );

    reply->previous = previous;
    reply->old_rect = rect;
    reply->old_hide = hide;
    reply->old_state = state;
    return status;
}

static unsigned int handle_set_caret_info( struct __server_request_info *info )
{
    struct set_caret_info_request req = info->u.req.set_caret_info_request;
    struct set_caret_info_reply *reply = &info->u.reply.set_caret_info_reply;
    user_handle_t full = 0;
    struct rectangle rect = {0};
    int hide = 1, state = 0;
    unsigned int status = myos_win32u_set_caret_info_fast( req.flags, req.handle, req.x, req.y, req.hide, req.state, &full, &rect, &hide, &state );

    reply->full_handle = full;
    reply->old_rect = rect;
    reply->old_hide = hide;
    reply->old_state = state;
    return status;
}

/* ========================================================================
 * Input handlers
 * ======================================================================== */

static unsigned int handle_get_key_state( struct __server_request_info *info )
{
    struct get_key_state_request *req = &info->u.req.get_key_state_request;
    struct get_key_state_reply *reply = &info->u.reply.get_key_state_reply;
    int req_async = req->async;
    int req_key = req->key;
    data_size_t req_reply_size = info->u.req.request_header.reply_size;
    unsigned char state = 0;
    const unsigned char *state_bytes = NULL;
    unsigned char server_keys[256];
    wsr_key_state_info_t server_key_state;
    uint32_t status;
    int input_lock = queue_needs_input_keystate_lock();

    if (win32srv_key_state_get( req_async ? 1u : 0u, req_key,
                                input_lock ? 1u : 0u,
                                server_keys, sizeof(server_keys),
                                &server_key_state, &status ) == 0 &&
        status == STATUS_SUCCESS)
    {
        state = (unsigned char)server_key_state.state;
        if (req_async)
        {
            apply_server_desktop_key_state( server_keys, server_key_state.serial );
            refresh_input_key_state();
            state_bytes = desktop_key_state;
        }
        else
        {
            publish_input_key_state_bytes( server_keys, server_key_state.serial, input_lock );
            state_bytes = server_keys;
        }

        reply->state = state;
        if (info->reply_data && req_reply_size >= 256 && state_bytes)
        {
            memcpy( info->reply_data, state_bytes, 256 );
            info->u.reply.reply_header.reply_size = 256;
        }
        return 0;
    }

    reply->state = 0;
    info->u.reply.reply_header.reply_size = 0;
    DbgPrint("[SHIM] get_key_state server-unavailable async=%d key=0x%x\n",
             req_async, req_key);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_key_state( struct __server_request_info *info )
{
    int async = info->u.req.set_key_state_request.async ? 1 : 0;
    wsr_key_state_info_t server_key_state;
    uint32_t status = STATUS_NOT_IMPLEMENTED;
    int input_lock = queue_needs_input_keystate_lock();

    if (info->data_count <= 0 || !info->data[0].ptr || info->data[0].size < 256)
    {
        DbgPrint("[SHIM] set_key_state invalid data async=%d count=%u size=%u\n",
                 async, info->data_count,
                 info->data_count > 0 ? (unsigned)info->data[0].size : 0);
        return STATUS_INVALID_PARAMETER;
    }

    {
        int rc = win32srv_key_state_set( async ? 1u : 0u,
                                         input_lock ? 1u : 0u,
                                         info->data[0].ptr, 256,
                                         &server_key_state, &status );
        if (rc < 0)
            return STATUS_NOT_IMPLEMENTED;
    }
    if (status != STATUS_SUCCESS)
        return status;

    if (async)
    {
        apply_server_desktop_key_state( info->data[0].ptr,
                                        server_key_state.serial );
        refresh_input_key_state();
    }
    else
        publish_input_key_state_bytes( info->data[0].ptr,
                                       server_key_state.serial,
                                       input_lock );

    return 0;
}

static unsigned int handle_set_foreground_window( struct __server_request_info *info )
{
    user_handle_t handle = info->u.req.set_foreground_window_request.handle;
    struct set_foreground_window_reply *reply = &info->u.reply.set_foreground_window_reply;
    wsr_input_state_t now = {0}, was;
    unsigned int status;

    now.foreground = (uint32_t)handle;
    status = set_input_state( WSR_INPUT_FOREGROUND, &now, &was );
    reply->previous = status ? 0 : (user_handle_t)was.foreground;
    reply->send_msg_old = !status && was.old_elsewhere;
    reply->send_msg_new = !status && was.new_elsewhere;
    return status;
}

static unsigned int handle_set_focus_window( struct __server_request_info *info )
{
    user_handle_t handle = info->u.req.set_focus_window_request.handle;
    struct set_focus_window_reply *reply = &info->u.reply.set_focus_window_reply;
    wsr_input_state_t now = {0}, was;
    unsigned int status;

    now.focus = (uint32_t)handle;
    status = set_input_state( WSR_INPUT_FOCUS, &now, &was );
    reply->previous = status ? 0 : (user_handle_t)was.focus;
    return status;
}

static unsigned int handle_set_active_window( struct __server_request_info *info )
{
    user_handle_t handle = info->u.req.set_active_window_request.handle;
    struct set_active_window_reply *reply = &info->u.reply.set_active_window_reply;
    wsr_input_state_t now = {0}, was;
    unsigned int status;

    now.active = (uint32_t)handle;
    status = set_input_state( WSR_INPUT_ACTIVE, &now, &was );
    reply->previous = status ? 0 : (user_handle_t)was.active;
    return status;
}

static unsigned int handle_set_capture_window( struct __server_request_info *info )
{
    user_handle_t handle = info->u.req.set_capture_window_request.handle;
    unsigned int flags = info->u.req.set_capture_window_request.flags;
    struct set_capture_window_reply *reply = &info->u.reply.set_capture_window_reply;
    wsr_input_state_t now = {0}, was;
    unsigned int status;

    now.capture = (uint32_t)handle;
    now.menu_owner = (flags & CAPTURE_MENU) ? (uint32_t)handle : 0;
    now.move_size = (flags & CAPTURE_MOVESIZE) ? (uint32_t)handle : 0;
    status = set_input_state( WSR_INPUT_CAPTURE | WSR_INPUT_MENU_OWNER | WSR_INPUT_MOVE_SIZE, &now, &was );
    reply->previous = status ? 0 : (user_handle_t)was.capture;
    reply->full_handle = handle;
    return status;
}

/* ========================================================================
 * Class handlers
 * ======================================================================== */

static int mirror_server_class_info( const wsr_class_info_t *server_info,
                                     const void *name, data_size_t name_len,
                                     class_data_t **out_cls )
{
    class_data_t *cls;
    unsigned int start;

    if (out_cls) *out_cls = NULL;
    if (!server_info || !server_info->atom) return 0;
    cls = find_class_by_atom( (atom_t)server_info->atom );
    if (cls)
        goto update_class;

    if (!ensure_classes_capacity( classes_capacity ? classes_capacity : 1 ))
        return 0;

retry_mirror:
    table_lock();
    cls = find_class_by_atom( (atom_t)server_info->atom );     /* another thread may have been faster */
    if (cls)
    {
        table_unlock();
        goto update_class;
    }
    start = classes_free_hint < classes_capacity ? classes_free_hint : 0;
    for (unsigned int pass = 0; pass < 2; pass++)
    {
        unsigned int begin = pass ? 0 : start;
        unsigned int end = pass ? start : classes_capacity;

        for (unsigned int i = begin; i < end; i++)
        {
            if (classes[i].active) continue;
            classes[i].atom = server_info->atom;
            __sync_synchronize();
            classes[i].active = 1;
            classes_free_hint = i + 1;
            cls = &classes[i];
            table_unlock();
            goto update_class;
        }
    }
    table_unlock();

    if (!ensure_classes_capacity( classes_capacity + 1 ))
        return 0;
    goto retry_mirror;

update_class:
    {
        data_size_t copy_size = 0;

        cls->atom = server_info->atom;
        cls->style = server_info->style;
        cls->instance = server_info->instance;
        cls->win_extra = server_info->win_extra;
        cls->cls_extra = server_info->cls_extra;
        cls->client_ptr = server_info->client_ptr;
        cls->hbr_background = (lparam_t)server_info->hbr_background;
        cls->hcursor = (lparam_t)server_info->hcursor;
        cls->hicon = (lparam_t)server_info->hicon;
        cls->hicon_sm = (lparam_t)server_info->hicon_sm;
        cls->shared_obj_idx = (int)server_info->shared_index;
        cls->name_offset = server_info->name_offset;
        if (name && name_len)
        {
            copy_size = name_len;
            if (copy_size > sizeof(cls->name))
                copy_size = sizeof(cls->name);
            memcpy( cls->name, name, copy_size );
        }
        if (copy_size < sizeof(cls->name))
            memset( (char *)cls->name + copy_size, 0,
                    sizeof(cls->name) - copy_size );
        cls->name_len = copy_size;
        if (server_info->shared_index < SESSION_SHARED_OBJECT_LIMIT)
        {
            if (!ensure_shared_object_capacity( server_info->shared_index + 1 ))
                return 0;
        }
        if (out_cls) *out_cls = cls;
        return 1;
    }
}

static unsigned int query_server_class_cache( atom_t atom, mod_handle_t instance,
                                              const void *name, data_size_t name_len,
                                              class_data_t **out_cls,
                                              wsr_class_info_t *out_info )
{
    uint8_t server_name[WSR_CLASS_NAME_BYTES];
    wsr_class_info_t server_info;
    const void *cache_name = name;
    data_size_t cache_name_len = name_len;
    uint32_t status;

    if (out_cls) *out_cls = NULL;
    if (out_info) memset( out_info, 0, sizeof(*out_info) );
    memset( server_name, 0, sizeof(server_name) );

    if (win32srv_class_query( atom, (uint64_t)instance, name,
                              (uint32_t)name_len, server_name,
                              sizeof(server_name), &server_info,
                              &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS)
        return status;
    if (out_info) *out_info = server_info;
    if (server_info.name_copied)
    {
        cache_name = server_name;
        cache_name_len = server_info.name_copied;
    }
    if (!mirror_server_class_info( &server_info, cache_name, cache_name_len,
                                   out_cls ))
        return STATUS_NO_MEMORY;
    return STATUS_SUCCESS;
}

static int mirror_server_class( const struct create_class_request *req,
                                const wsr_class_info_t *server_info,
                                const void *name, data_size_t name_len )
{
    (void)req;
    return mirror_server_class_info( server_info, name, name_len, NULL );
}

int myos_win32u_mirror_class_fast( int local, atom_t atom, unsigned int style,
                                   mod_handle_t instance, client_ptr_t client_ptr,
                                   short int cls_extra, short int win_extra,
                                   data_size_t name_offset,
                                   const void *name, data_size_t name_len )
{
    wsr_class_info_t server_info;
    class_data_t *cls = NULL;
    uint32_t status;

    if (!shim_initialized) myos_server_shim_init();
    if (win32srv_class_create( local, atom, style, instance, client_ptr,
                               0, 0, 0, 0,
                               cls_extra, win_extra, name_offset,
                               name, (uint32_t)name_len,
                               &server_info, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        if (!mirror_server_class_info( &server_info, name, name_len, &cls ))
        {
            (void)win32srv_class_destroy( server_info.atom,
                                          server_info.instance,
                                          name, (uint32_t)name_len,
                                          NULL, NULL );
            return STATUS_NO_MEMORY;
        }
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_create_class( struct __server_request_info *info )
{
    struct create_class_request *req = &info->u.req.create_class_request;
    struct create_class_reply *reply = &info->u.reply.create_class_reply;
    const void *name = info->data_count ? info->data[0].ptr : NULL;
    data_size_t name_len = info->data_count ? info->data[0].size : 0;
    wsr_class_info_t server_info;
    uint32_t status;

    if (win32srv_class_create( req->local, req->atom, req->style,
                               req->instance, req->client_ptr,
                               0, 0, 0, 0,
                               req->cls_extra, req->win_extra,
                               req->name_offset, name, (uint32_t)name_len,
                               &server_info, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        if (!mirror_server_class( req, &server_info, name, name_len ))
        {
            (void)win32srv_class_destroy( server_info.atom,
                                          server_info.instance,
                                          name, (uint32_t)name_len,
                                          NULL, NULL );
            return STATUS_NO_MEMORY;
        }
        reply->atom = server_info.atom;
        reply->locator.id = server_info.locator_id;
        reply->locator.offset = (mem_size_t)server_info.locator_offset;
        return STATUS_SUCCESS;
    }

    DbgPrint("[SHIM] create_class server-unavailable atom=0x%x\n", req->atom);
    reply->atom = 0;
    memset( &reply->locator, 0, sizeof(reply->locator) );
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_destroy_class( struct __server_request_info *info )
{
    struct destroy_class_request *req = &info->u.req.destroy_class_request;
    struct destroy_class_reply *reply = &info->u.reply.destroy_class_reply;
    const void *name = info->data_count ? info->data[0].ptr : NULL;
    data_size_t name_len = info->data_count ? info->data[0].size : 0;
    wsr_class_info_t server_info;
    uint32_t status;

    if (win32srv_class_destroy( req->atom, req->instance, name,
                                (uint32_t)name_len, &server_info,
                                &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            reply->client_ptr = server_info.client_ptr;
            for (int i = 0; i < classes_capacity; i++)
            {
                int match = 0;

                if (!classes[i].active) continue;
                if (req->atom) match = (classes[i].atom == req->atom);
                else if (name && name_len)
                    match = fixed_name_matches( classes[i].name, classes[i].name_len,
                                                name, name_len );
                if (!match) continue;
                if (req->instance && classes[i].instance != req->instance) continue;

                table_lock();
                memset( &classes[i], 0, sizeof(classes[i]) );
                if ((unsigned int)i < classes_free_hint) classes_free_hint = (unsigned int)i;
                table_unlock();
                break;
            }
        }
        else reply->client_ptr = 0;
        if (status == STATUS_ACCESS_DENIED) return 0xc0010000 | 1412;       /* ERROR_CLASS_HAS_WINDOWS */
        if (status == STATUS_INVALID_HANDLE) return 0xc0010000 | 1411;      /* ERROR_CLASS_DOES_NOT_EXIST */
        return status;
    }

    DbgPrint("[SHIM] destroy_class server-unavailable atom=0x%x\n", req->atom);
    reply->client_ptr = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_class_info( struct __server_request_info *info )
{
    struct get_class_info_request *req = &info->u.req.get_class_info_request;
    struct get_class_info_reply *reply = &info->u.reply.get_class_info_reply;
    user_handle_t req_window = req->window;
    int req_offset = req->offset;
    data_size_t req_size = req->size;
    uint64_t value = 0;
    uint32_t status;

    reply->info = 0;

    if (win32srv_class_info_get( req_window, req_offset,
                                 (uint32_t)req_size,
                                 &value, &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
            reply->info = (lparam_t)value;
        return status;
    }

    DbgPrint("[SHIM] get_class_info server-unavailable hwnd=%x off=%d\n",
             (unsigned)req_window, req_offset);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_class_info( struct __server_request_info *info )
{
    struct set_class_info_request *req = &info->u.req.set_class_info_request;
    struct set_class_info_reply *reply = &info->u.reply.set_class_info_reply;
    user_handle_t req_window = req->window;
    int req_offset = req->offset;
    data_size_t req_size = req->size;
    lparam_t req_new_info = req->new_info;
    window_data_t *wnd;
    class_data_t *cls;
    uint64_t old_value = 0;
    uint32_t status;

    reply->old_info = 0;

    if (win32srv_class_info_set( req_window, req_offset,
                                 (uint32_t)req_size,
                                 (uint64_t)req_new_info,
                                 &old_value, &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            reply->old_info = (lparam_t)old_value;
            wnd = find_window( req_window );
            cls = wnd ? find_class_by_atom( wnd->atom ) : NULL;
            if (cls)
            {
                if (req_offset == GCL_STYLE)
                    cls->style = (unsigned int)req_new_info;
                else if (req_offset == GCL_CBWNDEXTRA)
                    cls->win_extra = (short int)req_new_info;
                else if (req_offset == GCLP_HMODULE)
                    cls->instance = (mod_handle_t)req_new_info;
                else if (req_offset == GCLP_HBRBACKGROUND)
                    cls->hbr_background = req_new_info;
                else if (req_offset == GCLP_HCURSOR)
                    cls->hcursor = req_new_info;
                else if (req_offset == GCLP_HICON)
                    cls->hicon = req_new_info;
                else if (req_offset == GCLP_HICONSM)
                    cls->hicon_sm = req_new_info;
            }
        }
        return status;
    }

    DbgPrint("[SHIM] set_class_info server-unavailable hwnd=%x off=%d\n",
             (unsigned)req_window, req_offset);
    return STATUS_NOT_IMPLEMENTED;
}

/* ========================================================================
 * Winstation / desktop handlers
 * ======================================================================== */

static unsigned int handle_get_process_winstation( struct __server_request_info *info )
{
    struct get_process_winstation_reply *reply = &info->u.reply.get_process_winstation_reply;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winobj_context_get( WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION,
                                     0, &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status == STATUS_SUCCESS)
    {
        process_winstation = (obj_handle_t)server_info.handle;
        reply->handle = process_winstation;
    }
    return status;
}

static unsigned int handle_open_winstation( struct __server_request_info *info )
{
    struct open_winstation_request *req = &info->u.req.open_winstation_request;
    struct open_winstation_reply *reply = &info->u.reply.open_winstation_reply;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (info->data_count > 0 && info->data[0].size > 0)
    {
        if (win32srv_winstation_open( info->data[0].ptr, info->data[0].size,
                                      req->access,
                                      &server_info, &status ) < 0)
            return WSR_STATUS_FAILED;
        if (status == STATUS_SUCCESS) reply->handle = server_info.handle;
        return status;
    }

    if (win32srv_winobj_context_get( WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION,
                                     0, &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status == STATUS_SUCCESS)
    {
        process_winstation = (obj_handle_t)server_info.handle;
        reply->handle = process_winstation;
    }
    return status;
}

static unsigned int handle_create_winstation( struct __server_request_info *info )
{
    struct create_winstation_request *req = &info->u.req.create_winstation_request;
    struct create_winstation_reply *reply = &info->u.reply.create_winstation_reply;
    wsr_winobj_info_t server_info;
    uint32_t status;
    const void *name = (info->data_count > 0) ? info->data[0].ptr : NULL;
    data_size_t name_size = (info->data_count > 0) ? info->data[0].size : 0;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (info->data_count == 2) {
        if (win32srv_winobj_create_secure(WSR_OP_WINSTATION_CREATE_SECURE, 0, name, name_size,
                                         req->flags, req->access, info->data[1].ptr, info->data[1].size,
                                         &server_info, &status) < 0) return WSR_STATUS_FAILED;
    } else if (win32srv_winstation_create( name, name_size, req->flags,
                                    req->access,
                                    &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status == STATUS_SUCCESS) reply->handle = server_info.handle;
    return status;
}

static unsigned int handle_close_winstation( struct __server_request_info *info )
{
    struct close_winstation_request *req = &info->u.req.close_winstation_request;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winobj_close( (uint32_t)req->handle,
                               &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    return status;
}

static unsigned int handle_set_winstation_monitors( struct __server_request_info *info )
{
    struct set_winstation_monitors_request *req =
        &info->u.req.set_winstation_monitors_request;
    struct set_winstation_monitors_reply *reply =
        &info->u.reply.set_winstation_monitors_reply;
    unsigned char *alloc = NULL;
    const void *payload = NULL;
    unsigned int payload_size = 0;
    wsr_monitor_info_t *monitors = NULL;
    wsr_winstation_monitors_info_t server_info;
    uint32_t status = STATUS_SUCCESS;
    uint32_t count;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;

    status = collect_server_request_data( info, &alloc, &payload,
                                          &payload_size );
    if (status != STATUS_SUCCESS)
        return status;
    if (payload_size % sizeof(struct monitor_info))
    {
        free( alloc );
        return STATUS_INVALID_PARAMETER;
    }
    count = payload_size / sizeof(struct monitor_info);
    if (count > WSR_WINSTATION_MAX_MONITORS)
    {
        free( alloc );
        return STATUS_INVALID_PARAMETER;
    }

    if (count)
    {
        const struct monitor_info *src = payload;

        monitors = malloc( count * sizeof(*monitors) );
        if (!monitors)
        {
            free( alloc );
            return STATUS_NO_MEMORY;
        }
        for (uint32_t i = 0; i < count; i++)
        {
            monitors[i].raw.left = src[i].raw.left;
            monitors[i].raw.top = src[i].raw.top;
            monitors[i].raw.right = src[i].raw.right;
            monitors[i].raw.bottom = src[i].raw.bottom;
            monitors[i].virt.left = src[i].virt.left;
            monitors[i].virt.top = src[i].virt.top;
            monitors[i].virt.right = src[i].virt.right;
            monitors[i].virt.bottom = src[i].virt.bottom;
            monitors[i].flags = src[i].flags;
            monitors[i].dpi = src[i].dpi;
        }
    }

    memset( &server_info, 0, sizeof(server_info) );
    if (win32srv_winstation_monitors_set( req->increment ? 1u : 0u,
                                          monitors, count,
                                          &server_info, &status ) < 0)
    {
        DbgPrint("[SHIM] set_winstation_monitors server-unavailable count=%u\n",
                 count);
        status = STATUS_NOT_IMPLEMENTED;
    }
    if (status == STATUS_SUCCESS)
        reply->serial = server_info.serial;
    else
        reply->serial = 0;

    free( monitors );
    free( alloc );
    return status;
}

static unsigned int handle_set_process_winstation( struct __server_request_info *info )
{
    struct set_process_winstation_request *req = &info->u.req.set_process_winstation_request;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winstation_validate( (uint32_t)req->handle,
                                      &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    if ((server_info.access_mask & WSR_WINSTA_READATTRIBUTES) !=
        WSR_WINSTA_READATTRIBUTES)
        return STATUS_ACCESS_DENIED;

    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_PROCESS_WINSTATION,
                                     0, (uint32_t)req->handle,
                                     &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    process_winstation = (obj_handle_t)server_info.handle;
    return STATUS_SUCCESS;
}

static unsigned int handle_enum_winstation( struct __server_request_info *info )
{
    struct enum_winstation_request *req = &info->u.req.enum_winstation_request;
    struct enum_winstation_reply *reply = &info->u.reply.enum_winstation_reply;
    obj_handle_t req_handle = req->handle;
    data_size_t max_reply = info->u.req.request_header.reply_size;
    char *dst = info->reply_data;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winobj_enum( (uint32_t)req_handle, dst,
                              (uint32_t)max_reply,
                              &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    reply->count = server_info.count;
    reply->total = server_info.total;
    info->u.reply.reply_header.reply_size = server_info.copied;
    return status;
}

static unsigned int handle_create_desktop( struct __server_request_info *info )
{
    struct create_desktop_request *req = &info->u.req.create_desktop_request;
    struct create_desktop_reply *reply = &info->u.reply.create_desktop_reply;
    wsr_winobj_info_t server_info;
    uint32_t status;
    const void *name = (info->data_count > 0) ? info->data[0].ptr : NULL;
    data_size_t name_size = (info->data_count > 0) ? info->data[0].size : 0;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (info->data_count == 2) {
        if (win32srv_winobj_create_secure(WSR_OP_DESKTOP_CREATE_SECURE, (uint32_t)process_winstation,
                                         name, name_size, req->flags, req->access,
                                         info->data[1].ptr, info->data[1].size,
                                         &server_info, &status) < 0) return WSR_STATUS_FAILED;
    } else if (win32srv_desktop_create( (uint32_t)process_winstation,
                                 name, name_size, req->flags,
                                 req->access,
                                 &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status == STATUS_SUCCESS) reply->handle = server_info.handle;
    return status;
}

static unsigned int handle_open_desktop( struct __server_request_info *info )
{
    struct open_desktop_request *req = &info->u.req.open_desktop_request;
    struct open_desktop_reply *reply = &info->u.reply.open_desktop_reply;
    obj_handle_t winsta;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    winsta = req->winsta ? req->winsta : process_winstation;
    if (info->data_count > 0 && info->data[0].size > 0)
    {
        if (win32srv_desktop_open( (uint32_t)winsta, info->data[0].ptr,
                                   info->data[0].size, req->flags,
                                   req->access, &server_info,
                                   &status ) < 0)
            return WSR_STATUS_FAILED;
        if (status == STATUS_SUCCESS) reply->handle = server_info.handle;
        return status;
    }

    if (win32srv_winobj_context_get( WSR_WINOBJ_CONTEXT_PROCESS_DESKTOP,
                                     0, &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status == STATUS_SUCCESS)
    {
        process_desktop = (obj_handle_t)server_info.handle;
        reply->handle = process_desktop;
    }
    return status;
}

static unsigned int handle_open_input_desktop( struct __server_request_info *info )
{
    struct open_input_desktop_request *req = &info->u.req.open_input_desktop_request;
    struct open_input_desktop_reply *reply = &info->u.reply.open_input_desktop_reply;
    wsr_winobj_info_t server_info;
    wsr_winobj_info_t name_info;
    WCHAR name[WSR_WINOBJ_NAME_BYTES / sizeof(WCHAR) + 1];
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winobj_context_get( WSR_WINOBJ_CONTEXT_INPUT_DESKTOP,
                                     0, &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;

    memset( name, 0, sizeof(name) );
    if (win32srv_winobj_set_info( server_info.handle, 0, 0, name,
                                  sizeof(name) - sizeof(WCHAR),
                                  &name_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;

    if (win32srv_desktop_open( server_info.winstation, name,
                               name_info.copied, req->flags, req->access,
                               &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;

    input_desktop = (obj_handle_t)server_info.handle;
    reply->handle = input_desktop;
    return STATUS_SUCCESS;
}

static unsigned int handle_set_input_desktop( struct __server_request_info *info )
{
    struct set_input_desktop_request *req = &info->u.req.set_input_desktop_request;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_desktop_validate( (uint32_t)req->handle,
                                   &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    if ((server_info.access_mask & WSR_DESKTOP_SWITCHDESKTOP) !=
        WSR_DESKTOP_SWITCHDESKTOP)
        return STATUS_ACCESS_DENIED;

    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_INPUT_DESKTOP,
                                     0, (uint32_t)req->handle,
                                     &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    input_desktop = (obj_handle_t)server_info.handle;
    publish_input_desktop();
    return STATUS_SUCCESS;
}

static unsigned int handle_close_desktop( struct __server_request_info *info )
{
    struct close_desktop_request *req = &info->u.req.close_desktop_request;
    wsr_winobj_info_t server_info;
    uint32_t status;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winobj_close( (uint32_t)req->handle,
                               &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    return status;
}

static unsigned int handle_set_thread_desktop( struct __server_request_info *info )
{
    struct set_thread_desktop_request *req = &info->u.req.set_thread_desktop_request;
    struct set_thread_desktop_reply *reply = &info->u.reply.set_thread_desktop_reply;
    obj_handle_t req_handle = req->handle;
    struct obj_locator locator;
    wsr_winobj_info_t server_info;
    uint32_t status;

    memset( reply, 0, sizeof(*reply) );

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_desktop_validate( (uint32_t)req_handle,
                                   &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    if ((server_info.access_mask & WSR_DESKTOP_CREATEWINDOW) !=
        WSR_DESKTOP_CREATEWINDOW)
        return STATUS_ACCESS_DENIED;

    if (win32srv_winobj_context_set( WSR_WINOBJ_CONTEXT_THREAD_DESKTOP,
                                     (uint32_t)current_thread_id(),
                                     (uint32_t)req_handle,
                                     &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    locator = make_locator( desktop_obj_idx );
    if (!locator.id || !locator.offset)
        return STATUS_NOT_IMPLEMENTED;
    thread_desktop = (obj_handle_t)server_info.handle;
    process_desktop = (obj_handle_t)server_info.handle;
    reply->locator = locator;
    return STATUS_SUCCESS;
}

static unsigned int handle_set_user_object_info( struct __server_request_info *info )
{
    struct set_user_object_info_request *req = &info->u.req.set_user_object_info_request;
    struct set_user_object_info_reply *reply = &info->u.reply.set_user_object_info_reply;
    obj_handle_t req_handle = req->handle;
    unsigned int req_flags = req->flags;
    unsigned int req_obj_flags = req->obj_flags;
    data_size_t req_reply_size = info->u.req.request_header.reply_size;
    wsr_winobj_info_t server_info;
    uint32_t status;
    uint32_t server_flags = 0;

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (req_flags & SET_USER_OBJECT_SET_FLAGS)
        server_flags |= WSR_WINOBJ_SET_FLAGS;
    if (req_flags & SET_USER_OBJECT_GET_FULL_NAME)
        server_flags |= WSR_WINOBJ_GET_FULL_NAME;
    if (win32srv_winobj_set_info( (uint32_t)req_handle, server_flags,
                                  req_obj_flags, info->reply_data,
                                  (uint32_t)req_reply_size,
                                  &server_info, &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    reply->is_desktop = (server_info.type == WSR_WINOBJ_TYPE_DESKTOP);
    reply->old_obj_flags = server_info.old_obj_flags;
    info->u.reply.reply_header.reply_size = server_info.copied;
    return STATUS_SUCCESS;
}

static HANDLE get_process_idle_event_handle( unsigned int pid )
{
    HANDLE handle = NULL;

    if (!pid) return NULL;

    if (win32srv_client_ready())
    {
        if (win32srv_process_get_idle_event( pid, &handle ) == 0 && handle)
            return handle;

        if (pid == (unsigned int)myos_get_pid())
        {
            (void)win32srv_process_register( pid, 0, current_thread_id(),
                                             WSR_IMAGE_SUBSYSTEM_WINDOWS_GUI );
            (void)win32srv_process_init_done( pid );
            if (win32srv_process_get_idle_event( pid, &handle ) == 0 && handle)
                return handle;
        }

        DbgPrint("[SHIM] process_idle_event server-missing pid=%u\n", pid);
        return NULL;
    }

    DbgPrint("[SHIM] process_idle_event server-unavailable pid=%u\n", pid);
    return NULL;
}

static unsigned int process_id_from_obj_handle( obj_handle_t handle )
{
    int h = (int)handle;

    if (h == -1) return (unsigned int)myos_get_pid();
    if (h > 0 && myos_handle_get_type( h ) == MYOS_HANDLE_TYPE_TASK)
        return (unsigned int)myos_handle_get_id( h );
    return 0;
}

static unsigned int handle_get_process_idle_event( struct __server_request_info *info )
{
    struct get_process_idle_event_request *req = &info->u.req.get_process_idle_event_request;
    struct get_process_idle_event_reply *reply = &info->u.reply.get_process_idle_event_reply;
    unsigned int pid = process_id_from_obj_handle( req->handle );
    HANDLE handle = get_process_idle_event_handle( pid );

    reply->event = wine_server_obj_handle( handle );
    DbgPrint("[SHIM] get_process_idle_event req_handle=%x pid=%u event=%x\n",
             req->handle, pid, reply->event);
    if (!pid) return STATUS_INVALID_HANDLE;
    return handle ? STATUS_SUCCESS : STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_desktop_shell_windows( struct __server_request_info *info )
{
    struct set_desktop_shell_windows_request *req = &info->u.req.set_desktop_shell_windows_request;
    struct set_desktop_shell_windows_reply *reply = &info->u.reply.set_desktop_shell_windows_reply;
    unsigned int req_flags = req->flags;
    user_handle_t req_shell_window = req->shell_window;
    user_handle_t req_shell_listview = req->shell_listview;
    user_handle_t req_progman_window = req->progman_window;
    user_handle_t req_taskman_window = req->taskman_window;
    wsr_special_windows_info_t server_info;
    uint32_t status;
    uint32_t server_flags = 0;

    if (req_flags & SET_DESKTOP_SHELL_WINDOWS)
        server_flags |= WSR_SPECIAL_SHELL_WINDOWS;
    if (req_flags & SET_DESKTOP_PROGMAN_WINDOW)
        server_flags |= WSR_SPECIAL_PROGMAN_WINDOW;
    if (req_flags & SET_DESKTOP_TASKMAN_WINDOW)
        server_flags |= WSR_SPECIAL_TASKMAN_WINDOW;

    if (win32srv_special_windows_set( server_flags, req_shell_window,
                                      req_shell_listview, req_progman_window,
                                      req_taskman_window, &server_info,
                                      &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        reply->old_shell_window = server_info.old_shell_window;
        reply->old_shell_listview = server_info.old_shell_listview;
        reply->old_progman_window = server_info.old_progman_window;
        reply->old_taskman_window = server_info.old_taskman_window;
        return STATUS_SUCCESS;
    }

    reply->old_shell_window = 0;
    reply->old_shell_listview = 0;
    reply->old_progman_window = 0;
    reply->old_taskman_window = 0;
    DbgPrint("[SHIM] set_desktop_shell_windows server-unavailable flags=0x%x\n",
             req_flags);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_msg_queue( struct __server_request_info *info )
{
    struct get_msg_queue_reply *reply = &info->u.reply.get_msg_queue_reply;
    thread_id_t tid = current_thread_id();
    thread_queue_event_t *queue = look_at_queue( 0 );

    memset( reply, 0, sizeof(*reply) );
    if (!queue || !ensure_thread_queue_object( queue ))
    {
        DbgPrint("[SHIM] get_msg_queue shared-object-unavailable tid=%u\n",
                 (unsigned)tid);
        return STATUS_NOT_IMPLEMENTED;
    }

    reply->locator = make_locator( queue->queue_obj_idx );
    return 0;
}

static unsigned int handle_get_thread_input( struct __server_request_info *info )
{
    const struct get_thread_input_request *req = &info->u.req.get_thread_input_request;
    struct get_thread_input_reply *reply = &info->u.reply.get_thread_input_reply;
    input_view_t v;
    thread_id_t tid = req->tid;

    memset( reply, 0, sizeof(*reply) );
    if (!get_input_view( &v )) return STATUS_NOT_IMPLEMENTED;
    /* tid == 0 asks for the *foreground thread's* input.  wineserver returns
     * an empty locator when no window is foreground; win32u's
     * try_get_shared_input() relies on that (STATUS_INVALID_HANDLE ends its
     * retry loop and NtUserGetForegroundWindow returns 0).  Handing out the
     * session input object anyway made that loop spin forever whenever no
     * window was foreground yet - Firefox's nsWindow::Show never returned. */
    if (!tid && !v.foreground)
        return 0;
    reply->locator = make_locator(input_obj_idx);
    return 0;
}

static unsigned int handle_get_msg_queue_handle( struct __server_request_info *info )
{
    struct get_msg_queue_handle_reply *reply = &info->u.reply.get_msg_queue_handle_reply;
    thread_id_t tid = current_thread_id();
    thread_queue_event_t *queue_event = look_at_queue( 0 );
    HANDLE idle_event;

    reply->handle = 0;
    reply->idle_event = 0;
    if (!queue_event) return STATUS_NO_MEMORY;
    if (!ensure_thread_queue_object( queue_event ))
    {
        shim_fail_log("[SRV] queue shared-object-unavailable tid=%u\n",
                 (unsigned)tid);
        return STATUS_NOT_IMPLEMENTED;
    }

    if (!queue_event->event_handle) {
        BOOLEAN initial_signaled = 0;           /* (the server knows whether something is there) */
        HANDLE h = NULL;
        if (win32srv_queue_get_event( (uint32_t)tid, initial_signaled ? 1u : 0u, &h ) == 0 && h) {
            queue_event->event_handle = h;
            DbgPrint("[SRV] win32srv queue event tid=%u handle=%p qobj=%d initial_signaled=%d qcount=%d\n",
                     (unsigned)tid, h, queue_event->queue_obj_idx, (int)initial_signaled, 0);
        } else {
            shim_fail_log("[SRV] queue event server-unavailable tid=%u qobj=%d initial_signaled=%d qcount=%d\n",
                     (unsigned)tid, queue_event->queue_obj_idx,
                     (int)initial_signaled, 0);
            return STATUS_NOT_IMPLEMENTED;
        }
    }

    idle_event = get_process_idle_event_handle( (unsigned int)myos_get_pid() );
    if (!idle_event)
    {
        shim_fail_log("[SRV] queue idle-event-unavailable tid=%u pid=%u\n",
                 (unsigned)tid, (unsigned)myos_get_pid());
        return STATUS_NOT_IMPLEMENTED;
    }

    reply->handle = wine_server_obj_handle( queue_event->event_handle );
    reply->idle_event = wine_server_obj_handle( idle_event );
    return 0;
}

static unsigned int handle_set_queue_mask( struct __server_request_info *info )
{
    struct set_queue_mask_request *req = &info->u.req.set_queue_mask_request;
    struct set_queue_mask_reply *reply = &info->u.reply.set_queue_mask_reply;
    /* Save req fields before any reply writes (req/reply union overlap) */
    unsigned int req_wake_mask = req->wake_mask;
    unsigned int req_changed_mask = req->changed_mask;

    thread_queue_event_t *queue = look_at_queue( 0 );

    reply->wake_bits = 0;
    reply->changed_bits = 0;

    if (!queue) return STATUS_NO_MEMORY;
    if (!ensure_thread_queue_object( queue ))
    {
        DbgPrint("[SHIM] set_queue_mask shared-object-unavailable tid=%u\n",
                 (unsigned)current_thread_id());
        return STATUS_NOT_IMPLEMENTED;
    }

    queue_want( queue, req_wake_mask, req_changed_mask );
    reply->wake_bits = queue->look.bits;
    reply->changed_bits = queue->look.fresh;
    spin_trace( "set_queue_mask", req_wake_mask, req_changed_mask );

    return 0;
}

static unsigned int handle_get_queue_status( struct __server_request_info *info )
{
    struct get_queue_status_request *req = &info->u.req.get_queue_status_request;
    struct get_queue_status_reply *reply = &info->u.reply.get_queue_status_reply;
    unsigned int clear_bits = req->clear_bits, tick;
    thread_queue_event_t *queue = look_at_queue( 0 );
    wsr_queue_look_t look;

    reply->wake_bits = 0;
    reply->changed_bits = 0;

    if (!queue) return STATUS_NO_MEMORY;
    if (!ensure_thread_queue_object( queue ))
    {
        DbgPrint("[SHIM] get_queue_status shared-object-unavailable tid=%u\n",
                 (unsigned)current_thread_id());
        return STATUS_NOT_IMPLEMENTED;
    }

    /* What is told here is not new any more: the server tells it and takes the mark away in one step, so that a message that comes meanwhile keeps its. */
    look = queue->look;
    tick = NtGetTickCount();
    if ((look.fresh & clear_bits) && !win32srv_queue_status( (uint32_t)queue->tid, clear_bits, &look )) look_from_answer( queue, tick );
    reply->wake_bits = look.bits;
    reply->changed_bits = look.fresh;
    if (queue->look.fresh & clear_bits)
    {
        queue->look.fresh &= ~clear_bits;
        write_thread_queue_state( queue );
    }
    return 0;
}

static unsigned int handle_attach_thread_input( struct __server_request_info *info )
{
    struct attach_thread_input_request *req = &info->u.req.attach_thread_input_request;
    wsr_thread_input_info_t server_info;
    uint32_t status;

    memset( &server_info, 0, sizeof(server_info) );
    if (win32srv_thread_input_attach( (uint32_t)req->tid_from,
                                      (uint32_t)req->tid_to,
                                      req->attach ? 1u : 0u,
                                      &server_info, &status ) == 0)
        return status;

    DbgPrint("[SHIM] attach_thread_input server-unavailable from=%u to=%u attach=%d\n",
             (unsigned)req->tid_from, (unsigned)req->tid_to, req->attach);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_register_hotkey( struct __server_request_info *info )
{
    struct register_hotkey_request *req = &info->u.req.register_hotkey_request;
    struct register_hotkey_reply *reply = &info->u.reply.register_hotkey_reply;
    wsr_hotkey_info_t server_hotkey;
    uint32_t status;
    /* request and reply are one block of memory: take the request's fields before the reply is written
     * (clearing the reply first sent window 0 and id 0 to the server for every hotkey) */
    uint32_t window = req->window, id = (uint32_t)req->id, flags = req->flags, vkey = req->vkey;

    reply->replaced = 0;
    reply->flags = 0;
    reply->vkey = 0;

    if (win32srv_hotkey_register( window, id, flags, vkey,
                                  &server_hotkey, &status ) == 0)
    {
        reply->replaced = (int)server_hotkey.replaced;
        reply->flags = server_hotkey.flags;
        reply->vkey = server_hotkey.vkey;
        return status;
    }

    DbgPrint("[SHIM] register_hotkey server-unavailable window=%x id=%d\n",
             (unsigned)window, (int)id);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_unregister_hotkey( struct __server_request_info *info )
{
    struct unregister_hotkey_request *req = &info->u.req.unregister_hotkey_request;
    struct unregister_hotkey_reply *reply = &info->u.reply.unregister_hotkey_reply;
    wsr_hotkey_info_t server_hotkey;
    uint32_t status;
    uint32_t window = req->window, id = (uint32_t)req->id;      /* before the reply is written, see above */

    reply->flags = 0;
    reply->vkey = 0;

    if (win32srv_hotkey_unregister( window, id,
                                    &server_hotkey, &status ) == 0)
    {
        reply->flags = server_hotkey.flags;
        reply->vkey = server_hotkey.vkey;
        return status;
    }

    DbgPrint("[SHIM] unregister_hotkey server-unavailable window=%x id=%d\n",
             (unsigned)window, (int)id);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_user_input_time( struct __server_request_info *info )
{
    struct set_user_input_time_request *req = &info->u.req.set_user_input_time_request;
    struct set_user_input_time_reply *reply = &info->u.reply.set_user_input_time_reply;

    if (req->set)
    {
        if (!commit_last_input_time( NtGetTickCount() ))
            return STATUS_NOT_IMPLEMENTED;
    }
    if (!last_user_input_time)
    {
        if (!commit_last_input_time( NtGetTickCount() ))
            return STATUS_NOT_IMPLEMENTED;
    }
    reply->time = last_user_input_time;
    return 0;
}

static unsigned int handle_get_cursor_history( struct __server_request_info *info )
{
    wsr_cursor_info_t server_cursor;
    uint32_t status;

    if (win32srv_cursor_get_history( (wsr_cursor_pos_t *)info->reply_data,
                                     info->u.req.request_header.reply_size,
                                     &server_cursor, &status ) == 0)
    {
        info->u.reply.reply_header.reply_size =
            server_cursor.copied * sizeof(struct cursor_pos);
        return status;
    }

    DbgPrint("[SHIM] get_cursor_history server-unavailable max=%u\n",
             (unsigned int)(info->u.req.request_header.reply_size / sizeof(struct cursor_pos)));
    info->u.reply.reply_header.reply_size = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_rawinput_buffer( struct __server_request_info *info )
{
    struct get_rawinput_buffer_reply *reply = &info->u.reply.get_rawinput_buffer_reply;
    struct get_rawinput_buffer_request *req = &info->u.req.get_rawinput_buffer_request;
    wsr_rawinput_info_t server_rawinput;
    data_size_t req_reply_size = info->u.req.request_header.reply_size;
    uint32_t status;

    if (win32srv_rawinput_get_buffer_data( req->header_size, req->read_data,
                                           info->reply_data,
                                           (uint32_t)req_reply_size,
                                           &server_rawinput, &status ) == 0)
    {
        reply->next_size = server_rawinput.next_size;
        reply->time = server_rawinput.time;
        reply->count = server_rawinput.count;
        info->u.reply.reply_header.reply_size =
            (status == WSR_STATUS_SUCCESS) ? (data_size_t)server_rawinput.copied : 0;
        return status;
    }

    DbgPrint("[SHIM] get_rawinput_buffer server-unavailable read=%d header=%u\n",
             req->read_data, (unsigned)req->header_size);

    reply->next_size = 0;
    reply->time = 0;
    reply->count = 0;
    info->u.reply.reply_header.reply_size = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_update_rawinput_devices( struct __server_request_info *info )
{
    const struct rawinput_device *src = info->data_count ? info->data[0].ptr : NULL;
    unsigned int count = 0;
    wsr_rawinput_device_t *server_devices = NULL;
    wsr_rawinput_info_t server_rawinput;
    uint32_t status;

    if (info->data_count > 0 && info->data[0].size >= sizeof(struct rawinput_device))
        count = info->data[0].size / sizeof(struct rawinput_device);

    if (count > WSR_RAWINPUT_MAX_DEVICES)
        return STATUS_INVALID_PARAMETER;
    if (count)
    {
        server_devices = malloc( count * sizeof(*server_devices) );
        if (!server_devices) return STATUS_NO_MEMORY;
        for (unsigned int i = 0; i < count; i++)
        {
            server_devices[i].usage = src[i].usage;
            server_devices[i].flags = src[i].flags;
            server_devices[i].target = src[i].target;
        }
    }
    if (win32srv_rawinput_update_devices( server_devices, count,
                                          &server_rawinput, &status ) == 0)
    {
        int mouse = 0;
        for (unsigned int i = 0; i < count; i++) if (server_devices[i].usage == WSR_RAWINPUT_USAGE_MOUSE) mouse = 1;
        if (status == STATUS_SUCCESS) raw_mouse_wanted = mouse;
        free( server_devices );
        return status;
    }
    free( server_devices );

    DbgPrint("[SHIM] update_rawinput_devices server-unavailable count=%u\n", count);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_set_keyboard_repeat( struct __server_request_info *info )
{
    struct set_keyboard_repeat_request *req = &info->u.req.set_keyboard_repeat_request;
    struct set_keyboard_repeat_reply *reply = &info->u.reply.set_keyboard_repeat_reply;
    wsr_keyboard_repeat_info_t server_repeat;
    uint32_t status;

    if (win32srv_keyboard_repeat( req->enable, req->delay, req->period,
                                  &server_repeat, &status ) == 0)
    {
        reply->enable = server_repeat.enable;
        return status;
    }

    reply->enable = 0;
    DbgPrint("[SHIM] set_keyboard_repeat server-unavailable enable=%d delay=%d period=%d\n",
             req->enable, req->delay, req->period);
    return STATUS_NOT_IMPLEMENTED;
}

static void fill_hook_reply_from_server( struct __server_request_info *info,
                                         const wsr_hook_info_t *hook_info )
{
    struct get_hook_info_reply *reply = &info->u.reply.get_hook_info_reply;

    memset( reply, 0, sizeof(*reply) );
    if (!hook_info) {
        info->u.reply.reply_header.reply_size = 0;
        return;
    }

    reply->handle = (user_handle_t)hook_info->handle;
    reply->id = hook_info->id;
    reply->pid = hook_info->pid;
    reply->tid = hook_info->tid;
    reply->proc = (client_ptr_t)hook_info->proc;
    reply->unicode = hook_info->unicode;
    info->u.reply.reply_header.reply_size = hook_info->module_size;
}

static void fill_start_hook_reply_from_server( struct __server_request_info *info,
                                               const wsr_hook_info_t *hook_info )
{
    struct start_hook_chain_reply *reply = &info->u.reply.start_hook_chain_reply;

    memset( reply, 0, sizeof(*reply) );
    if (!hook_info) {
        info->u.reply.reply_header.reply_size = 0;
        return;
    }

    reply->handle = (user_handle_t)hook_info->handle;
    reply->pid = hook_info->pid;
    reply->tid = hook_info->tid;
    reply->unicode = hook_info->unicode;
    reply->proc = (client_ptr_t)hook_info->proc;
    info->u.reply.reply_header.reply_size = hook_info->module_size;
}

typedef struct
{
    user_handle_t handle;
    int           id;
    process_id_t  pid;
    thread_id_t   tid;
    client_ptr_t  proc;
    int           unicode;
    data_size_t   module_size;
} myos_fast_hook_info_t;

static void fill_fast_hook_info_from_server( myos_fast_hook_info_t *out,
                                             const wsr_hook_info_t *hook,
                                             WCHAR *module,
                                             data_size_t module_bytes )
{
    data_size_t module_size = hook ? hook->module_size : 0;

    memset( out, 0, sizeof(*out) );
    if (!hook || !hook->handle)
    {
        /* no hook: an empty module name; with a hook the buffer already holds the
         * module text the caller fetched (do not clear it - that dropped every
         * module-relative hook procedure) */
        if (module && module_bytes >= sizeof(WCHAR)) module[0] = 0;
        return;
    }

    out->handle = (user_handle_t)hook->handle;
    out->id = hook->id;
    out->pid = hook->pid;
    out->tid = hook->tid;
    out->proc = (client_ptr_t)hook->proc;
    out->unicode = hook->unicode;
    if (module && module_bytes >= sizeof(WCHAR) &&
        module_size > module_bytes - sizeof(WCHAR))
        module_size = module_bytes - sizeof(WCHAR);
    else if (!module || module_bytes < sizeof(WCHAR))
        module_size = 0;
    out->module_size = module_size;
    if (module && module_bytes >= sizeof(WCHAR))
        module[module_size / sizeof(WCHAR)] = 0;
}

/* ------------------------------------------------------------------------
 * Client-side hook chain cache.
 *
 * With a WH_CALLWNDPROC / WH_GETMESSAGE hook installed (Delphi VCL does that)
 * every SendMessage went start_hook_chain -> get_hook_info(next) ->
 * finish_hook_chain = three server round trips.  The server now stamps every
 * reply with its hook-table generation (wsr_reply_t.hook_gen); as long as the
 * generation we cached the chain under is still current, the chain is served
 * from here.  WH_WINEVENT (event-filtered) and window-scoped queries keep
 * going to the server.  finish_hook_chain is a no-op on the server, so it is
 * not sent at all any more.
 * ---------------------------------------------------------------------- */
#ifndef WH_WINEVENT
#define WH_WINEVENT 15
#endif
#define HOOK_CACHE_IDS 16                     /* WH_MIN(-1) .. WH_MAX(14), keyed by id */
#define HOOK_CACHE_WE  64                     /* WH_WINEVENT chains, keyed by event */
typedef struct { wsr_hook_info_t info; WCHAR module[MAX_PATH]; } hook_cache_entry_t;
/* As long as the chain is: with room for 16 a longer one was fetched whole and thrown away for every single message,
 * ~45 requests each (2026-12-24, a desktop with Chrome and a few OpenGL programs) */
typedef struct { uint32_t gen; int id; int event; unsigned count; hook_cache_entry_t *e; } hook_cache_t;
static hook_cache_t hook_cache[HOOK_CACHE_IDS + HOOK_CACHE_WE];
static unsigned hook_cache_we_used;           /* WINEVENT slots handed out so far */
static volatile int hook_cache_lock;
unsigned int myos_hook_cache_hits, myos_hook_cache_fills;

static void hook_cache_acquire(void)
{
    unsigned int rounds = 0;
    while (__atomic_exchange_n( &hook_cache_lock, 1, __ATOMIC_ACQUIRE )) myos_lock_round( &rounds );
}
static void hook_cache_release(void)
{
    __atomic_store_n( &hook_cache_lock, 0, __ATOMIC_RELEASE );
}

/* Which queries can be served from the cache: message hooks asked for the
 * plain chain (no window/event filter), and WINEVENT chains for one event.
 * The server matches WINEVENT hooks by event range only; the window argument
 * is just access-checked there. */
static int hook_cacheable_query( int id, int event, user_handle_t window )
{
    if (id == WH_WINEVENT) return 1;
    return id >= WH_MIN && id <= WH_MAX && !window && event == EVENT_MIN;
}

/* slot for (id, event); allocates a WINEVENT slot on first use; -1 = none.
 * Must be called with the lock held. */
static int hook_cache_slot( int id, int event, int allocate )
{
    if (id == WH_WINEVENT)
    {
        for (unsigned k = 0; k < hook_cache_we_used; k++)
            if (hook_cache[HOOK_CACHE_IDS + k].event == event) return HOOK_CACHE_IDS + (int)k;
        if (!allocate) return -1;
        unsigned k = hook_cache_we_used < HOOK_CACHE_WE ? hook_cache_we_used++ : (unsigned)event % HOOK_CACHE_WE;   /* all taken: this one's turn */
        hook_cache[HOOK_CACHE_IDS + k].event = event;
        hook_cache[HOOK_CACHE_IDS + k].id = id;
        hook_cache[HOOK_CACHE_IDS + k].gen = 0;
        hook_cache[HOOK_CACHE_IDS + k].count = 0;
        return HOOK_CACHE_IDS + (int)k;
    }
    if (id < WH_MIN || id > WH_MAX) return -1;
    return id - WH_MIN;
}

static void hook_cache_entry_store( hook_cache_entry_t *e, const wsr_hook_info_t *info,
                                    const WCHAR *module )
{
    uint32_t n = info->module_size;

    e->info = *info;
    if (n > (MAX_PATH - 1) * sizeof(WCHAR)) n = (MAX_PATH - 1) * sizeof(WCHAR);
    e->info.module_size = n;
    if (n) memcpy( e->module, module, n );
    e->module[n / sizeof(WCHAR)] = 0;
}

/* copy a cache entry (or an empty "no hook" record when e == NULL) into the
 * caller's wsr_hook_info_t + module buffer, exactly like a server reply */
static void hook_cache_entry_load( const hook_cache_entry_t *e, wsr_hook_info_t *info,
                                   WCHAR *module, data_size_t module_capacity )
{
    uint32_t n;

    if (!e) { memset( info, 0, sizeof(*info) ); return; }
    *info = e->info;
    n = e->info.module_size;
    if (n > module_capacity) n = (uint32_t)module_capacity;
    if (module && n) memcpy( module, e->module, n );
    info->module_size = module ? n : 0;
}

/* whole chain for (id, event), fetched from the server; returns 1 on success (the entries belong to the caller then) */
static int hook_cache_fetch( int id, int event, hook_cache_t *out )
{
    uint32_t gen = server_hook_generation();
    wsr_hook_info_t info;
    uint32_t status;
    WCHAR module[MAX_PATH];
    unsigned n = 0, room = 0;

    out->e = NULL;
    if (!gen) return 0;
    if (win32srv_hook_start_chain( id, event, 0, 0, 0, module,
                                   (MAX_PATH - 1) * sizeof(WCHAR), &info, &status ) < 0 ||
        status != STATUS_SUCCESS)
        return 0;
    while (info.handle)
    {
        if (n == room)
        {
            hook_cache_entry_t *grown = n < 4096 ? realloc( out->e, (room = room ? 2 * room : 4) * sizeof(*grown) ) : NULL;
            if (!grown) { free( out->e ); return 0; }
            out->e = grown;
        }
        hook_cache_entry_store( &out->e[n++], &info, module );
        if (win32srv_hook_get_info( info.handle, 1, event, 0, 0, 0, module,
                                    (MAX_PATH - 1) * sizeof(WCHAR), &info, &status ) < 0 ||
            status != STATUS_SUCCESS)
        {
            free( out->e );
            return 0;
        }
    }
    out->count = n;
    out->gen = gen;
    out->id = id;
    out->event = event;
    return 1;
}

/* first hook of the chain for (id, event); 1 = answered from cache */
static int hook_cache_first( int id, int event, wsr_hook_info_t *info, WCHAR *module,
                             data_size_t module_capacity )
{
    int ok = 0;
    int slot;

    hook_cache_acquire();
    slot = hook_cache_slot( id, event, 0 );
    if (slot >= 0)
    {
        hook_cache_t *c = &hook_cache[slot];
        if (c->gen && c->gen == server_hook_generation())
        {
            /* WINEVENT: the server also access-checks the target window
             * (No-READ / stale session handles must not reach a hook), so a
             * non-empty chain is always asked from the server. */
            if (id == WH_WINEVENT && c->count) ok = -1;
            else
            {
                hook_cache_entry_load( c->count ? &c->e[0] : NULL, info, module, module_capacity );
                ok = 1;
            }
        }
    }
    hook_cache_release();
    if (ok == 1) myos_hook_cache_hits++;
    return ok;
}

/* hook by handle (get_next: the one after it) within the chain cached for
 * `event` (EVENT_MIN = message hook chains); 1 = answered from cache */
static int hook_cache_by_handle( user_handle_t handle, int get_next, int event,
                                 wsr_hook_info_t *info, WCHAR *module,
                                 data_size_t module_capacity )
{
    uint32_t gen = server_hook_generation();
    int ok = 0;

    if (!handle || !gen) return 0;
    hook_cache_acquire();
    for (unsigned i = 0; i < HOOK_CACHE_IDS + hook_cache_we_used && !ok; i++)
    {
        hook_cache_t *c = &hook_cache[i];
        if (c->gen != gen) continue;
        if (i >= HOOK_CACHE_IDS ? c->event != event : event != EVENT_MIN) continue;
        for (unsigned j = 0; j < c->count; j++)
        {
            if (c->e[j].info.handle != (uint32_t)handle) continue;
            if (!get_next) hook_cache_entry_load( &c->e[j], info, module, module_capacity );
            else hook_cache_entry_load( j + 1 < c->count ? &c->e[j + 1] : NULL, info,
                                        module, module_capacity );
            ok = 1;
            break;
        }
    }
    hook_cache_release();
    if (ok) myos_hook_cache_hits++;
    return ok;
}

static void hook_cache_install( int id, int event, const hook_cache_t *snap )
{
    hook_cache_entry_t *old = snap->e;
    int slot;

    hook_cache_acquire();
    slot = hook_cache_slot( id, event, 1 );
    if (slot >= 0) { old = hook_cache[slot].e; hook_cache[slot] = *snap; }
    hook_cache_release();
    free( old );                              /* readers copy entries out under the lock */
    myos_hook_cache_fills++;
}

/* wineserver run_hook_in_thread(), thread half: a hook installed for one
 * thread runs only there and WINEVENT_SKIPOWNTHREAD skips the installer's own
 * thread.  The process half (target pid, SKIPOWNPROCESS) is applied by the
 * server from req.hook.pid; it cannot do the thread half because the chain
 * cache in this file is shared by all threads of the process. */
static int hook_runs_in_current_thread( const wsr_hook_info_t *h )
{
    thread_id_t cur;

    if (!h || !h->handle) return 1;
    if (!h->target_tid && !(h->flags & WINEVENT_SKIPOWNTHREAD)) return 1;
    cur = current_thread_id();
    if (h->target_tid && (thread_id_t)h->target_tid != cur) return 0;
    if ((h->flags & WINEVENT_SKIPOWNTHREAD) && (thread_id_t)h->owner_tid == cur) return 0;
    return 1;
}

/* advance `h` along the chain until it names a hook that runs in this thread
 * (or the end of the chain); returns 0, or an NTSTATUS from the server */
static int hook_skip_foreign_thread( int event, user_handle_t window, int object_id,
                                     int child_id, wsr_hook_info_t *h, WCHAR *module,
                                     uint32_t module_capacity )
{
    unsigned guard = 0;

    while (h->handle && !hook_runs_in_current_thread( h ))
    {
        uint32_t status;
        uint32_t handle = h->handle;

        if (++guard > 256) { memset( h, 0, sizeof(*h) ); break; }
        if ((!window || event != EVENT_MIN) &&
            hook_cache_by_handle( handle, 1, event, h, module, module_capacity ))
            continue;
        if (win32srv_hook_get_info( handle, 1, event, window, object_id, child_id,
                                    module, module_capacity, h, &status ) != 0)
        {
            memset( h, 0, sizeof(*h) );
            break;
        }
        if (status != STATUS_SUCCESS) return (int)status;
    }
    return 0;
}

int myos_win32u_start_hook_chain_fast( int id, int event, user_handle_t window,
                                       int object_id, int child_id,
                                       myos_fast_hook_info_t *out,
                                       WCHAR *module, data_size_t module_bytes )
{
    wsr_hook_info_t server_hook;
    uint32_t status;
    uint32_t module_capacity = (module && module_bytes >= sizeof(WCHAR)) ?
        (uint32_t)(module_bytes - sizeof(WCHAR)) : 0;

    if (!out) return STATUS_INVALID_PARAMETER;

    if (hook_cacheable_query( id, event, window ))
    {
        int cr = hook_cache_first( id, event, &server_hook, module, module_capacity );
        if (cr == 1)
        {
            int fs = hook_skip_foreign_thread( event, window, object_id, child_id,
                                               &server_hook, module, module_capacity );
            if (fs) return fs;
            fill_fast_hook_info_from_server( out, &server_hook, module, module_bytes );
            return 0;
        }
        if (cr == 0)
        {
            hook_cache_t *snap = malloc( sizeof(*snap) );
            if (snap)
            {
                int fetched = hook_cache_fetch( id, event, snap );
                if (fetched) hook_cache_install( id, event, snap );
                free( snap );
                if (fetched && hook_cache_first( id, event, &server_hook, module, module_capacity ) == 1)
                {
                    int fs = hook_skip_foreign_thread( event, window, object_id, child_id,
                                                       &server_hook, module, module_capacity );
                    if (fs) return fs;
                    fill_fast_hook_info_from_server( out, &server_hook, module, module_bytes );
                    return 0;
                }
            }
        }
    }

#if MYOS_TREE_VERIFY
    {
        static unsigned nc_log;
        if (nc_log < 8)
        {
            char buf[120];
            nc_log++;
            snprintf( buf, sizeof(buf), "[SHIM-HOOK-NOCACHE] id=%d event=%d window=%x gen=%u\n",
                      id, event, (unsigned)window, win32srv_hook_generation() );
            shim_raw_print( buf );
        }
    }
#endif
    if (win32srv_hook_start_chain( id, event, window, object_id, child_id,
                                   module, module_capacity, &server_hook,
                                   &status ) == 0)
    {
        int fs;
        if (status != STATUS_SUCCESS) return status;
        fs = hook_skip_foreign_thread( event, window, object_id, child_id,
                                       &server_hook, module, module_capacity );
        if (fs) return fs;
        fill_fast_hook_info_from_server( out, &server_hook, module, module_bytes );
        return 0;
    }
    memset( out, 0, sizeof(*out) );
    if (module && module_bytes >= sizeof(WCHAR)) module[0] = 0;
    DbgPrint("[SHIM] start_hook_chain server-unavailable id=%d event=%d\n", id, event);
    return STATUS_NOT_IMPLEMENTED;
}

int myos_win32u_get_hook_info_fast( user_handle_t handle, int get_next, int event,
                                    user_handle_t window, int object_id, int child_id,
                                    myos_fast_hook_info_t *out,
                                    WCHAR *module, data_size_t module_bytes )
{
    wsr_hook_info_t server_hook;
    uint32_t status;
    uint32_t module_capacity = (module && module_bytes >= sizeof(WCHAR)) ?
        (uint32_t)(module_bytes - sizeof(WCHAR)) : 0;

    if (!out) return STATUS_INVALID_PARAMETER;

    if ((!window || event != EVENT_MIN) &&
        hook_cache_by_handle( handle, get_next, event, &server_hook, module, module_capacity ))
    {
        if (get_next)
        {
            int fs = hook_skip_foreign_thread( event, window, object_id, child_id,
                                               &server_hook, module, module_capacity );
            if (fs) return fs;
        }
        fill_fast_hook_info_from_server( out, &server_hook, module, module_bytes );
        return 0;
    }

    if (win32srv_hook_get_info( handle, get_next ? 1u : 0u, event,
                                window, object_id, child_id, module,
                                module_capacity, &server_hook,
                                &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        if (get_next)
        {
            int fs = hook_skip_foreign_thread( event, window, object_id, child_id,
                                               &server_hook, module, module_capacity );
            if (fs) return fs;
        }
        fill_fast_hook_info_from_server( out, &server_hook, module, module_bytes );
        return 0;
    }
    memset( out, 0, sizeof(*out) );
    if (module && module_bytes >= sizeof(WCHAR)) module[0] = 0;
    DbgPrint("[SHIM] get_hook_info server-unavailable handle=%x next=%d event=%d\n",
             handle, get_next, event);
    return STATUS_NOT_IMPLEMENTED;
}

void myos_win32u_finish_hook_chain_fast( int id )
{
    /* WIN32SRV keeps no per-thread chain state (handle_hook_finish_chain only
     * echoes success), so the round trip is pure overhead: one per hooked
     * SendMessage. */
    (void)id;
}

static unsigned int handle_set_hook( struct __server_request_info *info )
{
    struct set_hook_request *req = &info->u.req.set_hook_request;
    struct set_hook_reply *reply = &info->u.reply.set_hook_reply;
    user_handle_t handle;
    const void *module = NULL;
    data_size_t module_size = 0;
    wsr_hook_info_t server_hook;
    uint32_t status;

    if (info->data_count > 0 && info->data[0].size > 0)
    {
        module = info->data[0].ptr;
        module_size = info->data[0].size;
    }

    handle = alloc_user_handle( USER_HANDLE_HOOK, NULL );
    if (!handle) return STATUS_NO_MEMORY;

    if (win32srv_hook_set( handle, req->id, req->pid, req->tid,
                           req->event_min, req->event_max,
                           (uint64_t)req->proc, req->flags, req->unicode,
                           (uint32_t)current_thread_id(),
                           module, (uint32_t)module_size,
                           &server_hook, &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            update_hook_count( server_hook.target_tid, server_hook.id, +1 );
            reply->handle = server_hook.handle ? server_hook.handle : handle;
            return status;
        }
        free_user_handle_fn( handle, USER_HANDLE_HOOK );
        return status;
    }

    free_user_handle_fn( handle, USER_HANDLE_HOOK );
    reply->handle = 0;
    DbgPrint("[SHIM] set_hook server-unavailable id=%d\n", req->id);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_remove_hook( struct __server_request_info *info )
{
    struct remove_hook_request *req = &info->u.req.remove_hook_request;
    wsr_hook_info_t server_hook;
    uint32_t status;

    if (win32srv_hook_remove( req->handle, req->id, (uint64_t)req->proc,
                              &server_hook, &status ) == 0)
    {
        if (status == STATUS_SUCCESS)
        {
            if (server_hook.handle)
            {
                update_hook_count( server_hook.target_tid ? server_hook.target_tid : server_hook.owner_tid, server_hook.id, -1 );
                free_user_handle_fn( (user_handle_t)server_hook.handle,
                                     USER_HANDLE_HOOK );
            }
        }
        return status;
    }

    DbgPrint("[SHIM] remove_hook server-unavailable handle=%x id=%d\n",
             req->handle, req->id);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_start_hook_chain( struct __server_request_info *info )
{
    struct start_hook_chain_request *req = &info->u.req.start_hook_chain_request;
    struct start_hook_chain_reply *reply = &info->u.reply.start_hook_chain_reply;
    data_size_t max_reply = info->u.req.request_header.reply_size;
    wsr_hook_info_t server_hook;
    uint32_t status;

    memset( reply, 0, sizeof(*reply) );
    if (win32srv_hook_start_chain( req->id, req->event, req->window,
                                   req->object_id, req->child_id,
                                   info->reply_data, (uint32_t)max_reply,
                                   &server_hook, &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        fill_start_hook_reply_from_server( info, &server_hook );
        return 0;
    }
    DbgPrint("[SHIM] start_hook_chain request server-unavailable id=%d event=%d\n",
             req->id, req->event);
    info->u.reply.reply_header.reply_size = 0;
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_finish_hook_chain( struct __server_request_info *info )
{
    struct finish_hook_chain_request *req = &info->u.req.finish_hook_chain_request;
    uint32_t status;

    if (win32srv_hook_finish_chain( req->id, &status ) == 0)
        return status;
    DbgPrint("[SHIM] finish_hook_chain request server-unavailable id=%d\n", req->id);
    return STATUS_NOT_IMPLEMENTED;
}

static unsigned int handle_get_hook_info( struct __server_request_info *info )
{
    struct get_hook_info_request *req = &info->u.req.get_hook_info_request;
    wsr_hook_info_t server_hook;
    uint32_t status;
    data_size_t max_reply = info->u.req.request_header.reply_size;

    if (win32srv_hook_get_info( req->handle, req->get_next ? 1u : 0u,
                                req->event, req->window, req->object_id,
                                req->child_id, info->reply_data,
                                (uint32_t)max_reply, &server_hook,
                                &status ) == 0)
    {
        if (status != STATUS_SUCCESS) return status;
        fill_hook_reply_from_server( info, &server_hook );
        return 0;
    }
    memset( &info->u.reply.get_hook_info_reply, 0, sizeof(info->u.reply.get_hook_info_reply) );
    info->u.reply.reply_header.reply_size = 0;
    DbgPrint("[SHIM] get_hook_info request server-unavailable handle=%x next=%d event=%d\n",
             req->handle, req->get_next, req->event);
    return STATUS_NOT_IMPLEMENTED;
}

/* ========================================================================
 * Misc handlers
 * ======================================================================== */

static unsigned int handle_get_thread_desktop( struct __server_request_info *info )
{
    struct get_thread_desktop_request *req = &info->u.req.get_thread_desktop_request;
    struct get_thread_desktop_reply *reply = &info->u.reply.get_thread_desktop_reply;
    wsr_winobj_info_t server_info;
    uint32_t status;
    thread_id_t tid = req->tid ? req->tid : current_thread_id();

    memset( reply, 0, sizeof(*reply) );

    if (!ensure_user_objects_initialized()) return STATUS_NOT_IMPLEMENTED;
    if (win32srv_winobj_context_get( WSR_WINOBJ_CONTEXT_THREAD_DESKTOP,
                                     (uint32_t)tid, &server_info,
                                     &status ) < 0)
        return WSR_STATUS_FAILED;
    if (status != STATUS_SUCCESS) return status;
    if (tid == current_thread_id())
        thread_desktop = (obj_handle_t)server_info.handle;
    reply->locator = make_locator(desktop_obj_idx);
    if (!reply->locator.id || !reply->locator.offset)
        return STATUS_NOT_IMPLEMENTED;
    reply->handle = (obj_handle_t)server_info.handle;
    if (!reply->handle) return STATUS_INVALID_HANDLE;
    return STATUS_SUCCESS;
}

static unsigned int handle_set_cursor( struct __server_request_info *info )
{
    struct set_cursor_request *req = &info->u.req.set_cursor_request;
    struct set_cursor_reply *reply = &info->u.reply.set_cursor_reply;
    unsigned int req_flags = req->flags;
    user_handle_t req_handle = req->handle;
    int req_show_count = req->show_count;
    int req_x = req->x;
    int req_y = req->y;
    struct rectangle req_clip = req->clip;
    unsigned int server_flags = 0;
    wsr_cursor_info_t cursor;
    wsr_rect_t clip;
    uint32_t status;

    reply->prev_handle = 0;
    reply->prev_count = 0;
    reply->prev_x = req_x;
    reply->prev_y = req_y;
    reply->new_x = req_x;
    reply->new_y = req_y;
    reply->new_clip.left = 0;
    reply->new_clip.top = 0;
    reply->new_clip.right = shim_screen_width();
    reply->new_clip.bottom = shim_screen_height();
    reply->last_change = 0;

    if (req_flags & SET_CURSOR_POS) server_flags |= WSR_CURSOR_SET_POS;
    if (req_flags & SET_CURSOR_CLIP) server_flags |= WSR_CURSOR_SET_CLIP;
    if (req_flags & SET_CURSOR_NOCLIP) server_flags |= WSR_CURSOR_SET_NOCLIP;
    if (req_flags & SET_CURSOR_HANDLE) server_flags |= WSR_CURSOR_SET_HANDLE;
    if (req_flags & SET_CURSOR_COUNT) server_flags |= WSR_CURSOR_SET_COUNT;
    rect_to_server( &clip, &req_clip );

    if (win32srv_cursor_set( server_flags, req_handle, req_show_count,
                             req_x, req_y,
                             (server_flags & WSR_CURSOR_SET_CLIP) ? &clip : NULL,
                             &cursor, &status ) < 0 ||
        status != STATUS_SUCCESS)
    {
        DbgPrint("[SHIM] set_cursor server-unavailable flags=0x%x pos=(%d,%d)\n",
                 req_flags, req_x, req_y);
        return status ? status : STATUS_NOT_IMPLEMENTED;
    }

    reply->prev_handle = cursor.prev_handle;
    reply->prev_count = cursor.prev_show_count;
    reply->prev_x = cursor.prev_x;
    reply->prev_y = cursor.prev_y;
    reply->new_x = cursor.x;
    reply->new_y = cursor.y;
    reply->new_clip.left = cursor.clip_left;
    reply->new_clip.top = cursor.clip_top;
    reply->new_clip.right = cursor.clip_right;
    reply->new_clip.bottom = cursor.clip_bottom;
    reply->last_change = cursor.time;
    if (!commit_last_input_time( cursor.time ? cursor.time : NtGetTickCount() ))
        return STATUS_NOT_IMPLEMENTED;

    return 0;
}

/* ------------------------------------------------------------------------
 * get_window_tree cache.  Entries are valid while the server's window-tree
 * generation (wsr_reply_t.tree_gen, bumped on every create/destroy/reparent/
 * owner/z-order change anywhere) is unchanged.  Only child windows (parent is
 * neither 0 nor the desktop) are cached: top-level z-order is what other
 * processes / the window manager reorder, and a stale answer there could be
 * observed before the next reply refreshes the generation. */
#define TREE_CACHE_SIZE 1024
#define MYOS_TREE_VERIFY 0
static struct { user_handle_t handle; uint32_t gen; wsr_window_tree_info_t tree; } tree_cache[TREE_CACHE_SIZE];
static volatile int tree_cache_lock;
unsigned int myos_tree_cache_hits, myos_tree_cache_misses;

static void tree_cache_acquire(void)
{
    unsigned int rounds = 0;
    while (__atomic_exchange_n( &tree_cache_lock, 1, __ATOMIC_ACQUIRE )) myos_lock_round( &rounds );
}
static void tree_cache_release(void) { __atomic_store_n( &tree_cache_lock, 0, __ATOMIC_RELEASE ); }
static unsigned tree_cache_index( user_handle_t handle )
{
    return ((unsigned)handle * 2654435761u >> 12) & (TREE_CACHE_SIZE - 1);
}

static int tree_cache_lookup( user_handle_t handle, wsr_window_tree_info_t *out )
{
    uint32_t gen = server_tree_generation();
    unsigned i = tree_cache_index( handle );
    int ok = 0;

    if (!gen) return 0;
    tree_cache_acquire();
    if (tree_cache[i].handle == handle && tree_cache[i].gen == gen)
    {
        *out = tree_cache[i].tree;
        ok = 1;
    }
    tree_cache_release();
    if (ok)
    {
        myos_tree_cache_hits++;
#if MYOS_TREE_VERIFY
        {
            static unsigned verify_n, mismatch_n;
            if (verify_n < 3000)
            {
                wsr_window_tree_info_t srv;
                uint32_t status;
                verify_n++;
                if (win32srv_window_tree_get( handle, &srv, &status ) == 0 && status == STATUS_SUCCESS &&
                    memcmp( &srv, out, sizeof(srv) ) && mismatch_n < 30)
                {
                    char buf[220];
                    mismatch_n++;
                    snprintf( buf, sizeof(buf),
                              "[SHIM-TREE-MISMATCH] hwnd=%x cache p=%x o=%x fc=%x lc=%x fs=%x ls=%x pv=%x nx=%x | srv p=%x o=%x fc=%x lc=%x fs=%x ls=%x pv=%x nx=%x\n",
                              (unsigned)handle, out->parent, out->owner, out->first_child, out->last_child,
                              out->first_sibling, out->last_sibling, out->prev_sibling, out->next_sibling,
                              srv.parent, srv.owner, srv.first_child, srv.last_child, srv.first_sibling,
                              srv.last_sibling, srv.prev_sibling, srv.next_sibling );
                    shim_raw_print( buf );
                }
            }
        }
#endif
    }
    else myos_tree_cache_misses++;
    return ok;
}

/* gen: the generation from before the question */
static void tree_cache_store( user_handle_t handle, const wsr_window_tree_info_t *tree, uint32_t gen )
{
    unsigned i = tree_cache_index( handle );

    if (!gen || !tree->parent || tree->parent == desktop_window) return;
    tree_cache_acquire();
    tree_cache[i].handle = handle;
    tree_cache[i].gen = gen;
    tree_cache[i].tree = *tree;
    tree_cache_release();
}

static unsigned int handle_get_window_tree( struct __server_request_info *info )
{
    struct get_window_tree_request *req = &info->u.req.get_window_tree_request;
    struct get_window_tree_reply *reply = &info->u.reply.get_window_tree_reply;
    user_handle_t req_handle = req->handle;
    wsr_window_tree_info_t server_tree;
    uint32_t status;
    window_data_t *wnd;

    memset( reply, 0, sizeof(*reply) );
    if (!req_handle) return STATUS_INVALID_HANDLE;

    if (!tree_cache_lookup( req_handle, &server_tree ))
    {
        uint32_t gen = server_tree_generation();

        if (win32srv_window_tree_get( req_handle, &server_tree, &status ) < 0)
        {
            DbgPrint("[SHIM] get_window_tree server-unavailable hwnd=%x\n",
                     (unsigned)req_handle);
            return STATUS_NOT_IMPLEMENTED;
        }
        if (status != STATUS_SUCCESS) return status;
        if (!server_tree.present) return STATUS_INVALID_HANDLE;
        tree_cache_store( req_handle, &server_tree, server_counts() ? gen : win32srv_tree_generation() );
    }

    reply->parent = canonical_client_parent( (user_handle_t)server_tree.parent );
    reply->owner = (user_handle_t)server_tree.owner;
    reply->first_child = (user_handle_t)server_tree.first_child;
    reply->last_child = (user_handle_t)server_tree.last_child;
    if (req_handle != desktop_window)
    {
        reply->first_sibling = (user_handle_t)server_tree.first_sibling;
        reply->last_sibling = (user_handle_t)server_tree.last_sibling;
        reply->prev_sibling = (user_handle_t)server_tree.prev_sibling;
        reply->next_sibling = (user_handle_t)server_tree.next_sibling;
    }

    wnd = find_window( req_handle );
    if (wnd)
    {
        window_set_parent( wnd, (user_handle_t)server_tree.parent );
        wnd->owner = (user_handle_t)server_tree.owner;
        if (server_tree.owner_tid)
            wnd->owner_tid = (thread_id_t)server_tree.owner_tid;
    }

    return 0;
}

int myos_win32u_set_window_info_fast( user_handle_t handle, int offset, data_size_t size,
                                      lparam_t new_info, lparam_t *old_info )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.set_window_info_request.handle = handle;
    info.u.req.set_window_info_request.offset = offset;
    info.u.req.set_window_info_request.size = size;
    info.u.req.set_window_info_request.new_info = new_info;

    status = handle_set_window_info( &info );
    if (old_info) *old_info = info.u.reply.set_window_info_reply.old_info;
    return status;
}

int myos_win32u_get_window_info_fast( user_handle_t handle, int offset, data_size_t size,
                                      lparam_t *value )
{
    wsr_window_info_t info;
    uint32_t mask = window_info_mask_from_offset( offset );
    uint32_t status;

    if (value) *value = 0;
    if (!handle || !value) return STATUS_INVALID_PARAMETER;
    if (!shim_initialized) myos_server_shim_init();

    if (offset >= 0 && size)
    {
        uint64_t extra_value = 0;

        if (win32srv_window_extra_get( handle, offset, size,
                                       &extra_value, &status ) < 0)
            return STATUS_NOT_IMPLEMENTED;
        if (status != STATUS_SUCCESS) return status;
        *value = (lparam_t)extra_value;
        return STATUS_SUCCESS;
    }

    if (offset < 0 && !mask) return STATUS_INVALID_PARAMETER;
    if (offset >= 0) return STATUS_INVALID_PARAMETER;

    if (win32srv_window_info_get( handle, &info, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!info.present) return STATUS_INVALID_HANDLE;

    *value = window_info_value_for_offset( &info, offset );
    return STATUS_SUCCESS;
}

int myos_win32u_set_window_style_bits_fast( user_handle_t handle,
                                            unsigned int set_bits,
                                            unsigned int clear_bits,
                                            unsigned int *old_style,
                                            unsigned int *new_style )
{
    wsr_window_info_t server_reply;
    uint32_t status;

    if (!shim_initialized) myos_server_shim_init();
    if (old_style) *old_style = 0;
    if (new_style) *new_style = 0;

    if (win32srv_window_style_bits_set( handle, set_bits, clear_bits,
                                        &server_reply, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_SUCCESS)
    {
        if (old_style) *old_style = (unsigned int)server_reply.old_value;
        if (new_style) *new_style = server_reply.style;
        {
            window_data_t *wnd = find_window( handle );
            if (wnd) apply_server_window_info( wnd, &server_reply );
        }
        if ((server_reply.old_value ^ server_reply.style) & WS_VISIBLE &&
            (server_reply.style & WS_VISIBLE))
            mark_server_window_for_paint( handle );
    }
    return status;
}

int myos_win32u_get_input_state_fast( user_handle_t *foreground,
                                      user_handle_t *focus,
                                      user_handle_t *active,
                                      user_handle_t *capture )
{
    input_view_t v;

    if (!get_input_view( &v )) return STATUS_NOT_IMPLEMENTED;
    if (foreground) *foreground = v.foreground;
    if (focus) *focus = v.own.focus;
    if (active) *active = v.own.active;
    if (capture) *capture = v.own.capture;
    return STATUS_SUCCESS;
}

/* does a thread share its input state (active window, focus, capture) with the calling one? */
int myos_win32u_same_input( unsigned int tid )
{
    wsr_input_state_t st;

    if (tid == current_thread_id()) return 1;
    return win32srv_input_get_state( tid, &st ) >= 0 && !st.new_elsewhere;
}

/* The windows that lie behind this one on the screen, whoever they belong to, the nearest first (all of them when it is not on the screen); 1 = a MyOS
 * program's.  Returns how many. */
unsigned int myos_win32u_behind( user_handle_t hwnd, user_handle_t *list, unsigned int max )
{
    static const front_order_t *order;
    static unsigned int asked;
    static const int tries = 50;
    unsigned int i, n = 0, count = 0, seq;
    int t;

    if (!order || !myos_task_alive( order->wm_pid ))
    {
        int id;

        order = NULL;
        if (asked && (int)(NtGetTickCount() - asked) < 2000) return 0;     /* (| 1: it may lie a millisecond ahead) */
        asked = NtGetTickCount() | 1;
        id = myos_shm_open( FRONT_ORDER_SHM );
        if (id < 0 || !(order = myos_shm_map( id ))) return 0;
    }
    for (t = 0; t < tries; t++)
    {
        seq = order->seq;
        __sync_synchronize();
        count = min( order->count, FRONT_ORDER_MAX );
        for (i = n = 0; i < count; i++)
        {
            unsigned int window = order->windows[i];

            if (window == hwnd) n = 0;
            else if (n < max) list[n++] = window & FRONT_ORDER_NATIVE ? 1 : window;
        }
        __sync_synchronize();
        if (!(seq & 1) && seq == order->seq) return n;
        myos_task_yield();
    }
    return 0;
}

/* What NtUserGetGUIThreadInfo tells of a thread (0 = the one in front): one of another process is asked for at the server. */
int myos_win32u_thread_input( unsigned int tid, user_handle_t *active, user_handle_t *focus, user_handle_t *capture, user_handle_t *menu_owner,
                              user_handle_t *move_size, user_handle_t *caret, struct rectangle *caret_rect )
{
    input_view_t v;
    input_part_t p;

    if (!shim_initialized) myos_server_shim_init();
    if (!tid)
    {
        if (!get_input_view( &v )) return 0;
        p = v.front;
    }
    else if (tid == current_thread_id())
    {
        if (!get_own_input( &p )) return 0;
    }
    else
    {
        wsr_input_state_t st;

        if (!myos_task_alive( tid ) || win32srv_input_get_state( tid, &st ) < 0) return 0;
        input_part_from_state( &p, &st );
    }
    *active = p.active;
    *focus = p.focus;
    *capture = p.capture;
    *menu_owner = p.menu_owner;
    *move_size = p.move_size;
    *caret = p.caret;
    *caret_rect = p.caret_rect;
    return 1;
}

int myos_win32u_set_window_internal_flags_fast( user_handle_t handle,
                                                unsigned int set_bits,
                                                unsigned int clear_bits,
                                                unsigned int *old_flags,
                                                unsigned int *new_flags )
{
    wsr_window_info_t info;
    wsr_window_info_t server_reply;
    uint32_t status;

    if (!shim_initialized) myos_server_shim_init();
    if (old_flags) *old_flags = 0;
    if (new_flags) *new_flags = 0;

    memset( &info, 0, sizeof(info) );
    info.window = handle;
    info.style = set_bits;
    info.ex_style = clear_bits;
    if (win32srv_window_info_set( &info, WSR_WINDOW_INFO_INTERNAL_FLAGS_BITS,
                                  &server_reply, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_SUCCESS)
    {
        if (old_flags) *old_flags = (unsigned int)server_reply.old_value;
        if (new_flags) *new_flags = server_reply.internal_flags;
    }
    return status;
}

int myos_win32u_get_window_internal_flags_fast( user_handle_t handle,
                                                unsigned int *flags )
{
    wsr_window_info_t info;
    uint32_t status;

    if (!shim_initialized) myos_server_shim_init();
    if (flags) *flags = 0;

    if (win32srv_window_info_get( handle, &info, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_SUCCESS)
    {
        if (!info.present) return STATUS_INVALID_HANDLE;
        if (flags) *flags = info.internal_flags;
    }
    return status;
}

int myos_win32u_show_owned_popups_fast( user_handle_t owner, int show,
                                        unsigned int *matched )
{
    uint32_t server_matched = 0;
    uint32_t paint_owner_tid = 0;
    uint32_t status;

    if (matched) *matched = 0;
    if (!owner) return STATUS_INVALID_HANDLE;
    if (!shim_initialized) myos_server_shim_init();

    if (win32srv_window_show_owned_popups( (uint32_t)owner, show ? 1u : 0u,
                                           &server_matched, &paint_owner_tid,
                                           &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (matched) *matched = server_matched;
    return status;
}

int myos_win32u_get_enabled_popup_fast( user_handle_t owner,
                                        user_handle_t *popup )
{
    uint32_t windows[1];
    wsr_window_children_info_t list_info;
    uint32_t status;

    if (popup) *popup = 0;
    if (!owner) return STATUS_INVALID_HANDLE;
    if (!shim_initialized) myos_server_shim_init();

    memset( windows, 0, sizeof(windows) );
    memset( &list_info, 0, sizeof(list_info) );
    if (win32srv_window_list( 0, (uint32_t)owner,
                              WSR_WINDOW_LIST_OWNED |
                              WSR_WINDOW_LIST_ENABLED_POPUP,
                              0, windows, 1,
                              &list_info, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS && status != STATUS_BUFFER_TOO_SMALL)
        return status;

    if (popup && list_info.copied)
        *popup = (user_handle_t)windows[0];
    return status;
}

int myos_win32u_set_window_placement_fast( user_handle_t handle, const WINDOWPLACEMENT *placement )
{
    wsr_window_placement_info_t server_info;
    uint32_t status;

    if (!placement) return STATUS_INVALID_PARAMETER;
    memset( &server_info, 0, sizeof(server_info) );
    server_info.window = handle;
    server_info.flags = placement->flags;
    server_info.show_cmd = placement->showCmd;
    server_info.min_x = placement->ptMinPosition.x;
    server_info.min_y = placement->ptMinPosition.y;
    server_info.max_x = placement->ptMaxPosition.x;
    server_info.max_y = placement->ptMaxPosition.y;
    server_info.normal_rect.left = placement->rcNormalPosition.left;
    server_info.normal_rect.top = placement->rcNormalPosition.top;
    server_info.normal_rect.right = placement->rcNormalPosition.right;
    server_info.normal_rect.bottom = placement->rcNormalPosition.bottom;

    if (win32srv_window_placement_set( &server_info, NULL, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    return status;
}

int myos_win32u_get_window_placement_fast( user_handle_t handle, WINDOWPLACEMENT *placement )
{
    wsr_window_placement_info_t server_info;
    uint32_t status;

    if (!placement) return STATUS_INVALID_PARAMETER;
    if (win32srv_window_placement_get( handle, &server_info, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;
    if (!server_info.present) return STATUS_INVALID_HANDLE;

    placement->length = sizeof(*placement);
    placement->flags = server_info.flags;
    placement->showCmd = server_info.show_cmd;
    placement->ptMinPosition.x = server_info.min_x;
    placement->ptMinPosition.y = server_info.min_y;
    placement->ptMaxPosition.x = server_info.max_x;
    placement->ptMaxPosition.y = server_info.max_y;
    placement->rcNormalPosition.left = server_info.normal_rect.left;
    placement->rcNormalPosition.top = server_info.normal_rect.top;
    placement->rcNormalPosition.right = server_info.normal_rect.right;
    placement->rcNormalPosition.bottom = server_info.normal_rect.bottom;
    return STATUS_SUCCESS;
}

int myos_win32u_set_window_scroll_info_fast( user_handle_t handle, int bar,
                                             int min_pos, int max_pos,
                                             int page, int pos,
                                             unsigned int flags,
                                             unsigned int painted )
{
    wsr_window_scroll_info_t info;
    uint32_t status;

    memset( &info, 0, sizeof(info) );
    info.window = handle;
    info.bar = bar;
    info.min_pos = min_pos;
    info.max_pos = max_pos;
    info.page = page;
    info.pos = pos;
    info.flags = flags;
    info.painted = painted;

    if (win32srv_window_scroll_set( &info, NULL, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    return status;
}

int myos_win32u_get_window_scroll_info_fast( user_handle_t handle, int bar,
                                             int *min_pos, int *max_pos,
                                             int *page, int *pos,
                                             unsigned int *flags,
                                             unsigned int *painted,
                                             unsigned int *present )
{
    wsr_window_scroll_info_t info;
    uint32_t status;

    if (win32srv_window_scroll_get( handle, bar, &info, &status ) < 0)
        return STATUS_NOT_IMPLEMENTED;
    if (status != STATUS_SUCCESS) return status;

    if (min_pos) *min_pos = info.min_pos;
    if (max_pos) *max_pos = info.max_pos;
    if (page) *page = info.page;
    if (pos) *pos = info.pos;
    if (flags) *flags = info.flags;
    if (painted) *painted = info.painted;
    if (present) *present = info.present;
    return STATUS_SUCCESS;
}

int myos_win32u_set_window_pos_fast( user_handle_t handle, user_handle_t previous,
                                     unsigned int swp_flags, unsigned int paint_flags,
                                     unsigned int monitor_dpi,
                                     const struct rectangle *window_rect,
                                     const struct rectangle *client_rect,
                                     const struct rectangle *extra_rects,
                                     data_size_t extra_rect_bytes,
                                     unsigned int *new_style,
                                     unsigned int *new_ex_style,
                                     user_handle_t *surface_win )
{
    struct __server_request_info info;
    unsigned int status;

    if (!shim_initialized) myos_server_shim_init();

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.set_window_pos_request.handle = handle;
    info.u.req.set_window_pos_request.previous = previous;
    info.u.req.set_window_pos_request.swp_flags = (unsigned short)swp_flags;
    info.u.req.set_window_pos_request.paint_flags = (unsigned short)paint_flags;
    info.u.req.set_window_pos_request.monitor_dpi = monitor_dpi;
    info.u.req.set_window_pos_request.window = *window_rect;
    info.u.req.set_window_pos_request.client = *client_rect;
    if (extra_rects && extra_rect_bytes)
    {
        info.data[0].ptr = extra_rects;
        info.data[0].size = extra_rect_bytes;
        info.data_count = 1;
        info.u.req.request_header.request_size = extra_rect_bytes;
    }
    else info.u.req.request_header.request_size = 0;

    status = handle_set_window_pos( &info );
    if (new_style) *new_style = info.u.reply.set_window_pos_reply.new_style;
    if (new_ex_style) *new_ex_style = info.u.reply.set_window_pos_reply.new_ex_style;
    if (surface_win) *surface_win = info.u.reply.set_window_pos_reply.surface_win;
    return status;
}

/* WindowFromPoint: the windows of all programs at this point, the uppermost one first; how many there are */
int myos_win32u_windows_at_point( int x, int y, int dpi, user_handle_t *windows, int room )
{
    wsr_window_children_info_t info;
    uint32_t status = WSR_STATUS_FAILED;
    user_handle_t desktop = ensure_desktop_window_handle();
    UINT rd = myos_raw_system_dpi();

    if (!desktop) desktop = desktop_window;
    if (dpi && rd && (UINT)dpi != rd) { x = dpiw_mul( x, rd, dpi ); y = dpiw_mul( y, rd, dpi ); }
    if (win32srv_window_children_from_point( (uint32_t)desktop, (uint32_t)desktop, x, y, (uint32_t *)windows, (uint32_t)room | WSR_POINT_OF_EVERYBODY,
                                             &info, &status ) < 0 || status != WSR_STATUS_SUCCESS)
        return 0;
    return min( (int)info.copied, room );
}

int myos_win32u_get_window_children_from_point_fast( user_handle_t parent, int x, int y,
                                                     int dpi, user_handle_t *children,
                                                     data_size_t max_reply,
                                                     int *count )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = children;
    info.u.req.request_header.reply_size = max_reply;
    info.u.req.get_window_children_from_point_request.parent = parent;
    info.u.req.get_window_children_from_point_request.x = x;
    info.u.req.get_window_children_from_point_request.y = y;
    info.u.req.get_window_children_from_point_request.dpi = dpi;

    status = handle_get_window_children_from_point( &info );
    if (count) *count = info.u.reply.get_window_children_from_point_reply.count;
    return status;
}

int myos_win32u_get_window_tree_fast( user_handle_t handle, struct get_window_tree_reply *out )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.get_window_tree_request.handle = handle;

    status = handle_get_window_tree( &info );
    if (out) *out = info.u.reply.get_window_tree_reply;
    return status;
}

int myos_win32u_get_window_raw_parent_fast( user_handle_t handle, user_handle_t *parent )
{
    wsr_window_meta_info_t meta;
    uint32_t status;

    if (parent) *parent = 0;
    if (!handle) return STATUS_INVALID_HANDLE;
    status = query_server_window_meta( handle, &meta );
    if (status != STATUS_SUCCESS) return status;
    if (!meta.present) return STATUS_INVALID_HANDLE;
    if (parent) *parent = (user_handle_t)meta.parent;
    return STATUS_SUCCESS;
}

/* get_parent() fast path for windows of this process: parent + owner from the
 * local mirror (see query_server_window_meta).  Returns STATUS_NOT_IMPLEMENTED
 * when the window is foreign so the caller falls back to get_window_tree. */
unsigned int myos_parent_owner_local_hits;
int myos_win32u_get_window_parent_owner_fast( user_handle_t handle, user_handle_t *parent,
                                              user_handle_t *owner )
{
    window_data_t *wnd = find_window( handle );

    if (parent) *parent = 0;
    if (owner) *owner = 0;
    if (!handle) return STATUS_INVALID_HANDLE;
    if (!wnd || !wnd->owner_tid || !window_belongs_to_current_process( handle ) ||
        !window_relations_local( wnd ))
        return STATUS_NOT_IMPLEMENTED;
#if MYOS_PARENT_OWNER_VERIFY
    {
        static unsigned verify_n, mismatch_n;
        if (verify_n < 3000)
        {
            struct get_window_tree_reply tree;
            NTSTATUS st;
            verify_n++;
            st = myos_win32u_get_window_tree_fast( handle, &tree );
            if ((st || tree.parent != wnd->parent || tree.owner != wnd->owner) && mismatch_n < 30)
            {
                char buf[160];
                mismatch_n++;
                snprintf( buf, sizeof(buf),
                          "[SHIM-PARENTOWNER-MISMATCH] hwnd=%x local p=%x o=%x server p=%x o=%x st=%x\n",
                          (unsigned)handle, (unsigned)wnd->parent, (unsigned)wnd->owner,
                          (unsigned)tree.parent, (unsigned)tree.owner, (unsigned)st );
                shim_raw_print( buf );
            }
            /* the tree reply already refreshed wnd->parent/owner */
        }
    }
#endif
    myos_parent_owner_local_hits++;
    if (parent) *parent = wnd->parent;
    if (owner) *owner = wnd->owner;
    return STATUS_SUCCESS;
}

int myos_win32u_validate_timer_window_fast( user_handle_t handle )
{
    if (!handle) return STATUS_SUCCESS;
    return query_server_window_meta( handle, NULL );
}

int myos_win32u_mouse_dblclk_classify_fast( user_handle_t handle,
                                            unsigned int msg,
                                            unsigned long long wparam,
                                            unsigned int time,
                                            int x, int y,
                                            unsigned int allow,
                                            unsigned int commit,
                                            unsigned int clear,
                                            unsigned int *out_msg )
{
    uint32_t flags = 0;
    uint32_t server_msg = msg;

    if (!shim_initialized) myos_server_shim_init();
    if (allow) flags |= WSR_MOUSE_DBLCLK_ALLOW;
    if (commit) flags |= WSR_MOUSE_DBLCLK_COMMIT;
    if (clear) flags |= WSR_MOUSE_DBLCLK_CLEAR;
    if (win32srv_mouse_dblclk_classify( handle, msg, wparam, time, x, y,
                                        flags, &server_msg ) < 0)
        return 0xC0000001u;
    if (out_msg) *out_msg = server_msg;
    return 0;
}

int myos_win32u_mouse_message_transform_fast( user_handle_t handle,
                                              unsigned int msg,
                                              unsigned long long wparam,
                                              int hittest,
                                              int x, int y,
                                              unsigned int menu_mode,
                                              unsigned int *out_msg,
                                              unsigned long long *out_wparam,
                                              unsigned long long *out_lparam )
{
    uint32_t flags = 0;
    uint32_t server_msg = msg;
    uint64_t server_wparam = wparam;
    uint64_t server_lparam = 0;

    UINT dlog, draw;
    int dmap;

    if (!shim_initialized) myos_server_shim_init();
    if (menu_mode) flags |= WSR_MOUSE_TRANSFORM_MENU_MODE;
    /* the point is in the window's DPI; WIN32SRV's rectangles are physical (dpiw_* above) */
    dmap = dpiw_scale( handle, &dlog, &draw );
    if (dmap) { x = dpiw_mul( x, draw, dlog ); y = dpiw_mul( y, draw, dlog ); }
    if (win32srv_mouse_message_transform( handle, msg, wparam, hittest,
                                          x, y, flags, &server_msg,
                                          &server_wparam,
                                          &server_lparam ) < 0)
        return 0xC0000001u;
    if (dmap)   /* client (or for non-client messages screen) coordinates in the lParam */
        server_lparam = (uint64_t)(uint32_t)MAKELONG( (WORD)dpiw_mul( (short)LOWORD( server_lparam ), dlog, draw ),
                                                      (WORD)dpiw_mul( (short)HIWORD( server_lparam ), dlog, draw ) );
    if (out_msg) *out_msg = server_msg;
    if (out_wparam) *out_wparam = server_wparam;
    if (out_lparam) *out_lparam = server_lparam;
    return 0;
}

int myos_win32u_mouse_activate_prepare_fast( user_handle_t handle,
                                             unsigned int msg,
                                             int hittest,
                                             user_handle_t *out_top,
                                             unsigned int *out_send,
                                             unsigned long long *out_lparam )
{
    wsr_mouse_activate_info_t info;

    if (!shim_initialized) myos_server_shim_init();
    if (win32srv_mouse_activate_prepare( handle, msg, hittest, &info ) < 0)
        return 0xC0000001u;
    if (out_top) *out_top = (user_handle_t)info.top_window;
    if (out_send) *out_send =
        (info.flags & WSR_MOUSE_ACTIVATE_SEND) ? 1u : 0u;
    if (out_lparam) *out_lparam = info.lparam;
    return 0;
}

int myos_win32u_mouse_setcursor_prepare_fast( user_handle_t handle,
                                              unsigned int msg,
                                              int hittest,
                                              unsigned int *out_drop,
                                              unsigned long long *out_lparam )
{
    wsr_mouse_setcursor_info_t info;

    if (!shim_initialized) myos_server_shim_init();
    if (win32srv_mouse_setcursor_prepare( handle, msg, hittest, &info ) < 0)
        return 0xC0000001u;
    if (out_drop) *out_drop =
        (info.flags & WSR_MOUSE_SETCURSOR_DROP) ? 1u : 0u;
    if (out_lparam) *out_lparam = info.lparam;
    return 0;
}

/* GetWindow among the top-level windows of all programs, in the order of the screen: which = WSR_WINDOW_LIST_ONE_FIRST .. _PREV as 1..4,
 * from `window` on (0 = the desktop's windows).  Returns a status; *ret 0 = there is none. */
int myos_win32u_everybodys_window( user_handle_t window, int which, user_handle_t *ret )
{
    wsr_window_children_info_t list;
    uint32_t one = 0, status = WSR_STATUS_FAILED;

    *ret = 0;
    if (win32srv_window_list( (uint32_t)desktop_window, (uint32_t)window,
                              WSR_WINDOW_LIST_EVERYBODY | (window ? WSR_WINDOW_LIST_SIBLINGS : 0) |
                              ((uint32_t)which << WSR_WINDOW_LIST_ONE_SHIFT),
                              0, &one, 1, &list, &status ) < 0) return STATUS_NOT_IMPLEMENTED;
    if (status == STATUS_SUCCESS && list.copied) *ret = one;
    return status;
}

/* The window has been given another place: have others become topmost with it or stopped being it? */
int myos_win32u_others_topmost( user_handle_t window )
{
    window_data_t *wnd = find_window( window );
    int ret = wnd && wnd->others_topmost;

    if (wnd) wnd->others_topmost = 0;
    return ret;
}

/* WS_EX_TOPMOST of one of this program's windows as the server has it: 1, 0 or -1 (no answer) */
int myos_win32u_take_topmost( user_handle_t window )
{
    window_data_t *wnd = find_window( window );
    wsr_window_info_t info;
    uint32_t status = WSR_STATUS_FAILED;
    int topmost;

    if (win32srv_window_info_get( (uint32_t)window, &info, &status ) < 0 || status != STATUS_SUCCESS || !info.present) return -1;
    topmost = (info.ex_style & WS_EX_TOPMOST) != 0;
    if (wnd) wnd->ex_style = (wnd->ex_style & ~WS_EX_TOPMOST) | (topmost ? WS_EX_TOPMOST : 0);
    return topmost;
}

int myos_win32u_get_window_list_fast( obj_handle_t desktop, user_handle_t handle,
                                      thread_id_t tid, int children,
                                      user_handle_t *windows_out, data_size_t max_reply,
                                      int *count )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = windows_out;
    info.u.req.request_header.reply_size = max_reply;
    info.u.req.get_window_list_request.desktop = desktop;
    info.u.req.get_window_list_request.handle = handle;
    info.u.req.get_window_list_request.tid = tid;
    info.u.req.get_window_list_request.children = children;

    status = handle_get_window_list( &info );
    if (count) *count = info.u.reply.get_window_list_reply.count;
    return status;
}

int myos_win32u_get_window_property_fast( user_handle_t window, atom_t atom,
                                          const void *name, data_size_t name_len,
                                          lparam_t *data )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.get_window_property_request.window = window;
    info.u.req.get_window_property_request.atom = atom;
    if (name && name_len)
    {
        info.data[0].ptr = name;
        info.data[0].size = name_len;
        info.data_count = 1;
        info.u.req.request_header.request_size = name_len;
    }
    else info.u.req.request_header.request_size = 0;

    status = handle_get_window_property( &info );
    if (data) *data = info.u.reply.get_window_property_reply.data;
    return status;
}

int myos_win32u_set_window_property_fast( user_handle_t window, atom_t atom,
                                          const void *name, data_size_t name_len,
                                          lparam_t data )
{
    struct __server_request_info info;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.set_window_property_request.window = window;
    info.u.req.set_window_property_request.atom = atom;
    info.u.req.set_window_property_request.data = data;
    if (name && name_len)
    {
        info.data[0].ptr = name;
        info.data[0].size = name_len;
        info.data_count = 1;
        info.u.req.request_header.request_size = name_len;
    }
    else info.u.req.request_header.request_size = 0;

    return handle_set_window_property( &info );
}

int myos_win32u_remove_window_property_fast( user_handle_t window, atom_t atom,
                                             const void *name, data_size_t name_len,
                                             lparam_t *data )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.remove_window_property_request.window = window;
    info.u.req.remove_window_property_request.atom = atom;
    if (name && name_len)
    {
        info.data[0].ptr = name;
        info.data[0].size = name_len;
        info.data_count = 1;
        info.u.req.request_header.request_size = name_len;
    }
    else info.u.req.request_header.request_size = 0;

    status = handle_remove_window_property( &info );
    if (data) *data = info.u.reply.remove_window_property_reply.data;
    return status;
}

int myos_win32u_create_window_fast( user_handle_t parent, user_handle_t owner,
                                    atom_t atom, mod_handle_t class_instance,
                                    mod_handle_t instance, unsigned int dpi_context,
                                    unsigned int style, unsigned int ex_style,
                                    const void *class_name, data_size_t class_name_len,
                                    user_handle_t *handle, user_handle_t *full_parent,
                                    user_handle_t *full_owner, int *extra,
                                    client_ptr_t *class_ptr )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.create_window_request.parent = parent;
    info.u.req.create_window_request.owner = owner;
    info.u.req.create_window_request.atom = atom;
    info.u.req.create_window_request.class_instance = class_instance;
    info.u.req.create_window_request.instance = instance;
    info.u.req.create_window_request.dpi_context = dpi_context;
    info.u.req.create_window_request.style = style;
    info.u.req.create_window_request.ex_style = ex_style;
    if (class_name && class_name_len)
    {
        info.data[0].ptr = class_name;
        info.data[0].size = class_name_len;
        info.data_count = 1;
        info.u.req.request_header.request_size = class_name_len;
    }
    else info.u.req.request_header.request_size = 0;
    status = handle_create_window( &info );
    if (handle) *handle = info.u.reply.create_window_reply.handle;
    if (full_parent) *full_parent = info.u.reply.create_window_reply.parent;
    if (full_owner) *full_owner = info.u.reply.create_window_reply.owner;
    if (extra) *extra = info.u.reply.create_window_reply.extra;
    if (class_ptr) *class_ptr = info.u.reply.create_window_reply.class_ptr;
    return status;
}

int myos_win32u_destroy_window_fast( user_handle_t handle )
{
    struct __server_request_info info;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.destroy_window_request.handle = handle;
    return handle_destroy_window( &info );
}

int myos_win32u_get_desktop_windows_fast( int force, user_handle_t *top_window,
                                          user_handle_t *msg_window )
{
    struct __server_request_info info;
    unsigned int status;

    if (!shim_initialized) myos_server_shim_init();

    memset( &info, 0, sizeof(info) );
    info.u.req.get_desktop_window_request.force = force ? 1 : 0;
    status = handle_get_desktop_window( &info );
    if (top_window) *top_window = info.u.reply.get_desktop_window_reply.top_window;
    if (msg_window) *msg_window = info.u.reply.get_desktop_window_reply.msg_window;
    return status;
}

int myos_win32u_get_desktop_window_fast( int force, user_handle_t *top_window )
{
    return myos_win32u_get_desktop_windows_fast( force, top_window, NULL );
}

int myos_win32u_init_window_info_fast( user_handle_t handle, unsigned int style,
                                       unsigned int ex_style, short is_unicode )
{
    struct __server_request_info info;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.init_window_info_request.handle = handle;
    info.u.req.init_window_info_request.style = style;
    info.u.req.init_window_info_request.ex_style = ex_style;
    info.u.req.init_window_info_request.is_unicode = is_unicode;
    return handle_init_window_info( &info );
}

int myos_win32u_set_parent_fast( user_handle_t handle, user_handle_t parent,
                                 user_handle_t *old_parent,
                                 user_handle_t *full_parent )
{
    struct __server_request_info info;
    unsigned int status;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.set_parent_request.handle = handle;
    info.u.req.set_parent_request.parent = parent;

    status = handle_set_parent( &info );
    if (old_parent) *old_parent = info.u.reply.set_parent_reply.old_parent;
    if (full_parent) *full_parent = info.u.reply.set_parent_reply.full_parent;
    return status;
}

/* The window handles WM_NCDESTROY: its parent and its brothers do not find it any more, it still knows its parent (Windows, probe twicegone) */
void myos_win32u_window_leaves( user_handle_t handle )
{
    win32srv_window_meta_set_noreply( handle, 0, 0, 0, WSR_WINDOW_META_LEAVES );
    tree_cache_acquire();
    memset( tree_cache, 0, sizeof(tree_cache) );        /* the server's generation moves only when it has read this */
    tree_cache_release();
}

int myos_win32u_set_window_text_fast( user_handle_t handle,
                                      const void *text, data_size_t text_len )
{
    struct __server_request_info info;

    memset( &info, 0, sizeof(info) );
    info.data_count = 0;
    info.reply_data = NULL;
    info.u.req.request_header.reply_size = 0;
    info.u.req.set_window_text_request.handle = handle;
    if (text && text_len)
    {
        info.data[0].ptr = text;
        info.data[0].size = text_len;
        info.data_count = 1;
        info.u.req.request_header.request_size = text_len;
    }
    else info.u.req.request_header.request_size = 0;
    return handle_set_window_text( &info );
}

/* ========================================================================
 * Main dispatch
 * ======================================================================== */

__declspec(dllimport) const char *myos_getenv(const char *key);
__declspec(dllimport) uint64_t myos_timer_get_monotonic_us(void);
#define SHIM_T(what) shim_init_mark(what)
static void shim_init_mark(const char *what)
{
    static int on = -1;
    static uint64_t last;
    uint64_t now;
    char line[96];
    if (on < 0) { const char *v = myos_getenv("WINE_STARTUP_LOG"); on = (v && v[0] && v[0] != '0') ? 1 : 0; last = myos_timer_get_monotonic_us(); }
    if (!on) return;
    now = myos_timer_get_monotonic_us();
    snprintf(line, sizeof(line), "[WINE-TIME:SHIM] +%u us %s\n", (unsigned)(now - last), what);
    last = now;
    shim_raw_print(line);
}

void myos_server_shim_init( void )
{
    if (shim_initialized) return;

    SHIM_T("enter");
    /* Init session memory first */
    init_session_memory();
    SHIM_T("init_session_memory");

    ensure_user_handles_capacity( INITIAL_USER_HANDLES );
    ensure_windows_capacity( INITIAL_WINDOWS );
    ensure_classes_capacity( INITIAL_CLASSES );
    myos_d3dkmt_init();
    SHIM_T("capacities + d3dkmt");
    {
        char sz[128];
        snprintf(sz, sizeof(sz), "sizes uh %u x %u, win %u x %u, cls %u x %u, tqe %u x %u",
                 (unsigned)user_handles_capacity, (unsigned)sizeof(*user_handles), (unsigned)windows_capacity, (unsigned)sizeof(*windows),
                 (unsigned)classes_capacity, (unsigned)sizeof(*classes), (unsigned)thread_queue_event_capacity, (unsigned)sizeof(*thread_queue_events));
        SHIM_T(sz);
    }

    if (user_handles) memset( user_handles, 0, (size_t)user_handles_capacity * sizeof(*user_handles) );
    if (windows) memset( windows, 0, (size_t)windows_capacity * sizeof(*windows) );
    if (classes) memset( classes, 0, (size_t)classes_capacity * sizeof(*classes) );
    windows_free_hint = 0;
    windows_high_water = 0;
    classes_free_hint = 0;
    memset( desktop_key_state, 0, sizeof(desktop_key_state) );
    /* no myos_d3dkmt_reset() here: GFXSRV_OP_RESET wipes the D3DKMT objects of EVERY process (shared
     * Direct3D resources of programs that run), and every Windows process start sent it - two
     * GFXSRV round trips (~20 ms) per start for nothing (a new process has no objects yet) */
    if (thread_queue_events) memset( thread_queue_events, 0,
                                     (size_t)thread_queue_event_capacity * sizeof(*thread_queue_events) );
    process_winstation = 0;
    process_desktop = 0;
    input_desktop = 0;
    thread_desktop = 0;
    last_user_input_time = 0;
    user_objects_server_backed = 0;
    key_state_serial = 1;
    SHIM_T("clears");
    (void)ensure_user_objects_initialized();
    SHIM_T("ensure_user_objects_initialized");
    sync_desktop_key_state();
    refresh_input_key_state();
    SHIM_T("key state");
    shim_initialized = 1;
}

/* "No such window" as Windows says it (error 1400), for the requests that are about windows; the handles of the others are hooks, stations, desktops,
 * or kernel objects. */
static unsigned int window_status( int req, unsigned int status )
{
    if (status != STATUS_INVALID_HANDLE) return status;
    switch (req)
    {
    case REQ_create_window: case REQ_destroy_window: case REQ_set_window_owner: case REQ_set_parent: case REQ_get_window_tree: case REQ_get_window_info:
    case REQ_set_window_info: case REQ_get_window_rectangles: case REQ_set_window_pos: case REQ_get_window_text: case REQ_get_windows_offset:
    case REQ_get_window_parents: case REQ_get_window_list: case REQ_get_class_windows: case REQ_init_window_info: case REQ_get_window_region:
    case REQ_set_window_region: case REQ_get_visible_region: case REQ_get_update_region: case REQ_redraw_window: case REQ_update_window_zorder:
    case REQ_set_window_text: case REQ_set_window_property: case REQ_remove_window_property: case REQ_get_window_property: case REQ_get_window_properties:
    case REQ_set_window_layered_info: case REQ_get_window_layered_info: case REQ_get_message: case REQ_send_message: case REQ_set_win_timer:
    case REQ_kill_win_timer: case REQ_is_window_hung: case REQ_set_caret_window: case REQ_set_caret_info: case REQ_register_hotkey: case REQ_unregister_hotkey:
    case REQ_set_foreground_window: case REQ_set_focus_window: case REQ_set_active_window: case REQ_set_capture_window: case REQ_get_window_children_from_point:
        return 0xc0010000 | 1400;       /* ERROR_INVALID_WINDOW_HANDLE */
    default:
        return status;
    }
}

/* MYOS_SRV_ERROR=1: which request was refused */
static int srv_error_trace(void)
{
    static int on = -1;
    if (on < 0) { const char *v = myos_getenv( "MYOS_SRV_ERROR" ); on = v && v[0] == '1'; }
    return on;
}

unsigned int __cdecl myos_server_shim_call( void *req_ptr )
{
    struct __server_request_info *info = (struct __server_request_info *)req_ptr;
    int req_type = info->u.req.request_header.req;

    server_profile_note( (unsigned int)req_type );
    /* NOTE: Do NOT memset info->u.reply here — u.req and u.reply share
     * the same union memory! Clearing reply would destroy the request data.
     * Handlers must set their own reply fields. */

    if (!shim_initialized) myos_server_shim_init();

    /* Debug trace — only first 5 calls to avoid spamming serial */
    {
        static int entry_log = 0;
        if (entry_log < 5) {
            entry_log++;
            char buf[80];
            snprintf(buf, sizeof(buf), "[SRV] req=%d\n", req_type);
            myos_print(buf);
        }
    }

    unsigned int result;
    switch (req_type) {
    /* Window management */
    case REQ_create_window:           result = handle_create_window(info); break;
    case REQ_destroy_window:          result = handle_destroy_window(info); break;
    case REQ_get_desktop_window:      result = handle_get_desktop_window(info); break;
    case REQ_set_window_owner:        result = handle_set_window_owner(info); break;
    case REQ_set_parent:              result = handle_set_parent(info); break;
    case REQ_get_window_tree:         result = handle_get_window_tree(info); break;
    case REQ_get_window_info:         result = handle_get_window_info(info); break;
    case REQ_set_window_info:         result = handle_set_window_info(info); break;
    case REQ_get_window_rectangles:   result = handle_get_window_rectangles(info); break;
    case REQ_set_window_pos:          result = handle_set_window_pos(info); break;
    case REQ_get_window_text:         result = handle_get_window_text(info); break;
    case REQ_get_windows_offset:      result = handle_get_windows_offset(info); break;
    case REQ_get_window_parents:      result = handle_get_window_parents(info); break;
    case REQ_get_window_list:         result = handle_get_window_list(info); break;
    case REQ_get_class_windows:       result = handle_get_class_windows(info); break;
    case REQ_init_window_info:        result = handle_init_window_info(info); break;
    case REQ_get_window_region:       result = handle_get_window_region(info); break;
    case REQ_set_window_region:       result = handle_set_window_region(info); break;
    case REQ_get_visible_region:      result = handle_get_visible_region(info); break;
    case REQ_get_update_region:       result = handle_get_update_region(info); break;
    case REQ_redraw_window:           result = handle_redraw_window(info); break;
    case REQ_update_window_zorder:    result = handle_update_window_zorder(info); break;
    case REQ_set_window_text:         result = handle_set_window_text(info); break;
    case REQ_set_window_property:     result = handle_set_window_property(info); break;
    case REQ_remove_window_property:  result = handle_remove_window_property(info); break;
    case REQ_get_window_property:     result = handle_get_window_property(info); break;
    case REQ_get_window_properties:   result = handle_get_window_properties(info); break;
    case REQ_set_window_layered_info: result = handle_set_window_layered_info(info); break;

    /* User handles */
    case REQ_alloc_user_handle:       result = handle_alloc_user_handle(info); break;
    case REQ_free_user_handle:        result = handle_free_user_handle(info); break;

    /* Clipboard */
    case REQ_open_clipboard:          result = handle_open_clipboard(info); break;
    case REQ_close_clipboard:         result = handle_close_clipboard(info); break;
    case REQ_empty_clipboard:         result = handle_empty_clipboard(info); break;
    case REQ_set_clipboard_data:      result = handle_set_clipboard_data(info); break;
    case REQ_get_clipboard_data:      result = handle_get_clipboard_data(info); break;
    case REQ_get_clipboard_formats:   result = handle_get_clipboard_formats(info); break;
    case REQ_enum_clipboard_formats:  result = handle_enum_clipboard_formats(info); break;
    case REQ_release_clipboard:       result = handle_release_clipboard(info); break;
    case REQ_get_clipboard_info:      result = handle_get_clipboard_info(info); break;
    case REQ_set_clipboard_viewer:    result = handle_set_clipboard_viewer(info); break;
    case REQ_add_clipboard_listener:  result = handle_add_clipboard_listener(info); break;
    case REQ_remove_clipboard_listener: result = handle_remove_clipboard_listener(info); break;

    /* Messages */
    case REQ_get_message:             result = handle_get_message(info); break;
    case REQ_get_message_reply:       result = handle_get_message_reply(info); break;
    case REQ_reply_message:           result = handle_reply_message(info); break;
    case REQ_send_hardware_message:   result = handle_send_hardware_message(info); break;
    case REQ_accept_hardware_message: result = handle_accept_hardware_message(info); break;
    case REQ_send_message:            result = handle_send_message(info); break;
    case REQ_post_quit_message:       result = handle_post_quit_message(info); break;
    case REQ_set_win_timer:           result = handle_set_win_timer(info); break;
    case REQ_kill_win_timer:          result = handle_kill_win_timer(info); break;
    case REQ_is_window_hung:          result = handle_is_window_hung(info); break;
    case REQ_set_caret_window:        result = handle_set_caret_window(info); break;

    /* Input */
    case REQ_attach_thread_input:     result = handle_attach_thread_input(info); break;
    case REQ_register_hotkey:         result = handle_register_hotkey(info); break;
    case REQ_unregister_hotkey:       result = handle_unregister_hotkey(info); break;
    case REQ_get_queue_status:        result = handle_get_queue_status(info); break;
    case REQ_set_user_input_time:     result = handle_set_user_input_time(info); break;
    case REQ_get_key_state:           result = handle_get_key_state(info); break;
    case REQ_set_key_state:           result = handle_set_key_state(info); break;
    case REQ_set_foreground_window:   result = handle_set_foreground_window(info); break;
    case REQ_set_focus_window:        result = handle_set_focus_window(info); break;
    case REQ_set_active_window:       result = handle_set_active_window(info); break;
    case REQ_set_capture_window:      result = handle_set_capture_window(info); break;
    case REQ_get_cursor_history:      result = handle_get_cursor_history(info); break;
    case REQ_get_rawinput_buffer:     result = handle_get_rawinput_buffer(info); break;
    case REQ_update_rawinput_devices: result = handle_update_rawinput_devices(info); break;
    case REQ_set_keyboard_repeat:     result = handle_set_keyboard_repeat(info); break;

    /* Classes */
    case REQ_create_class:            result = handle_create_class(info); break;
    case REQ_destroy_class:           result = handle_destroy_class(info); break;
    case REQ_get_class_info:          result = handle_get_class_info(info); break;
    case REQ_set_class_info:          result = handle_set_class_info(info); break;

    /* Winstation / desktop */
    case REQ_get_process_winstation:  result = handle_get_process_winstation(info); break;
    case REQ_open_winstation:         result = handle_open_winstation(info); break;
    case REQ_create_winstation:       result = handle_create_winstation(info); break;
    case REQ_close_winstation:        result = handle_close_winstation(info); break;
    case REQ_set_process_winstation:  result = handle_set_process_winstation(info); break;
    case REQ_enum_winstation:         result = handle_enum_winstation(info); break;
    case REQ_create_desktop:          result = handle_create_desktop(info); break;
    case REQ_open_desktop:            result = handle_open_desktop(info); break;
    case REQ_open_input_desktop:      result = handle_open_input_desktop(info); break;
    case REQ_set_input_desktop:       result = handle_set_input_desktop(info); break;
    case REQ_close_desktop:           result = handle_close_desktop(info); break;
    case REQ_set_thread_desktop:      result = handle_set_thread_desktop(info); break;
    case REQ_set_user_object_info:    result = handle_set_user_object_info(info); break;
    case REQ_get_process_idle_event:  result = handle_get_process_idle_event(info); break;
    case REQ_set_desktop_shell_windows: result = handle_set_desktop_shell_windows(info); break;
    case REQ_get_msg_queue:           result = handle_get_msg_queue(info); break;
    case REQ_get_msg_queue_handle:    result = handle_get_msg_queue_handle(info); break;
    case REQ_get_thread_input:        result = handle_get_thread_input(info); break;
    case REQ_set_queue_mask:          result = handle_set_queue_mask(info); break;
    case REQ_set_hook:                result = handle_set_hook(info); break;
    case REQ_remove_hook:             result = handle_remove_hook(info); break;
    case REQ_start_hook_chain:        result = handle_start_hook_chain(info); break;
    case REQ_finish_hook_chain:       result = handle_finish_hook_chain(info); break;
    case REQ_get_hook_info:           result = handle_get_hook_info(info); break;

    /* Atoms */
    case REQ_add_user_atom:           result = handle_add_user_atom(info); break;
    case REQ_get_user_atom_name:      result = handle_get_user_atom_name(info); break;

    /* Misc */
    case REQ_get_thread_desktop:      result = handle_get_thread_desktop(info); break;
    case REQ_set_cursor:              result = handle_set_cursor(info); break;
    case REQ_get_window_layered_info: result = handle_get_window_layered_info(info); break;
    case REQ_set_caret_info:          result = handle_set_caret_info(info); break;
    case REQ_d3dkmt_object_create:
    case REQ_d3dkmt_object_update:
    case REQ_d3dkmt_object_query:
    case REQ_d3dkmt_object_open:
    case REQ_d3dkmt_share_objects:
    case REQ_d3dkmt_object_open_name:
    case REQ_d3dkmt_mutex_acquire:
    case REQ_d3dkmt_mutex_release:
        result = myos_d3dkmt_server_call(info);
        break;

    case REQ_set_winstation_monitors:
        result = handle_set_winstation_monitors(info);
        break;
    case REQ_get_window_children_from_point:
        result = handle_get_window_children_from_point(info);
        break;

    default:
        /* Unhandled request: keep the reply deterministic, but report a real
         * failure so missing server requests do not look implemented. */
        {
            static int unhandled_log = 0;
            if (unhandled_log < 5) {
                unhandled_log++;
                char buf[40] = "[SRV] UNHANDLED req=";
                int n = req_type, pos = 20;
                char tmp[12]; int ti = 0;
                do { tmp[ti++] = '0' + (n % 10); n /= 10; } while (n > 0);
                while (ti > 0) buf[pos++] = tmp[--ti];
                buf[pos++] = '\n'; buf[pos] = '\0';
                myos_print(buf);
            }
            /* Zero all reply fields (but NOT the request, since we already read it).
             * The reply union starts after the request header (offset 0). */
            memset(&info->u.reply, 0, sizeof(info->u.reply));
        }
        result = STATUS_NOT_IMPLEMENTED;
        break;
    }

    result = window_status( req_type, result );
    if (result && srv_error_trace())
    {
        char line[80];
        snprintf( line, sizeof(line), "[SRV-ERROR] request %d: status %08x\n", (int)req_type, result );
        myos_wine_print_always( line );
    }

    /* Post-dispatch trace — limited to first few calls */
    {
        static int srv_log = 0;
        if (srv_log < 5) {
            char buf[64];
            snprintf(buf, sizeof(buf), "[SRV] req=%d rc=%u\n", req_type, result);
            myos_print(buf);
            srv_log++;
        }
    }
    return result;
}

/* ========================================================================
 * Post a message to the queue (called by driver for HW input)
 * ======================================================================== */

void server_shim_post_message( user_handle_t win, unsigned int msg,
                                lparam_t wparam, lparam_t lparam )
{
    thread_id_t owner_tid;
    queued_msg_t posted;

    if (!shim_initialized) myos_server_shim_init();

    owner_tid = win ? window_owner_tid( win ) : current_thread_id();
    if (win && !owner_tid)
    {
        static int drop_post_log_count = 0;
        if (drop_post_log_count++ < 32)
            DbgPrint("[SHIM] drop_post_message dead target=%x msg=0x%x\n",
                     (unsigned)win, msg);
        return;
    }

    memset( &posted, 0, sizeof(posted) );
    posted.win = win;
    posted.msg = msg;
    posted.wparam = wparam;
    posted.lparam = lparam;
    posted.type = MSG_POSTED;  /* MSG_HARDWARE requires extra data we don't provide */
    posted.x = 0;
    posted.y = 0;
    posted.time = NtGetTickCount();
    posted.owner_tid = owner_tid;
    if (post_server_owned_message( &posted ) != STATUS_SUCCESS)
        DbgPrint("[SHIM] server_shim_post_message dropped server-unavailable win=%x msg=0x%x\n",
                 (unsigned)win, msg);
}
