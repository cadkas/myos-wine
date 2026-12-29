/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* uistate.h - whether focus frames and underlined letters are to be seen (part of defwnd.c).
 *
 * Windows hides both until somebody uses the keyboard: Tab and the arrows bring the frames of a dialog, Alt the letters, too.  Every window has a state of
 * its own, a new child takes its parent's.  A change is asked for with WM_CHANGEUISTATE, which goes up to the top-level window; that one tells all windows
 * in it with WM_UPDATEUISTATE.  The rules were measured on Windows 11 (build/apptest/apps/uistate.c). */

#define UI_STATE_FLAGS (UISF_HIDEFOCUS | UISF_HIDEACCEL | UISF_ACTIVE)

LONG myos_last_input_by_key;            /* the last thing the user has done here was to press a key (message.c) */

/* The letters of a menu bar are underlined from the moment Alt goes down until the menu is left, those of a menu a program opens when the user asked for it
 * with the keyboard; the state of the window does not matter there. */
static BOOL menu_letters;

BOOL menu_shows_letters(void)
{
    BOOL always = FALSE;

    if (menu_letters) return TRUE;
    NtUserSystemParametersInfo( SPI_GETKEYBOARDCUES, 0, &always, 0 );
    return always;
}

/* for a menu that belongs to no bar (menu.c); the answer is what was before */
BOOL set_menu_letters( BOOL show )
{
    BOOL before = menu_letters;
    menu_letters = show;
    return before;
}

/* the bar of a window is drawn again, too */
void show_menu_letters( HWND hwnd, BOOL show )
{
    BOOL always = FALSE;
    DWORD style;

    if (set_menu_letters( show ) == show) return;
    NtUserSystemParametersInfo( SPI_GETKEYBOARDCUES, 0, &always, 0 );
    if (always || !hwnd || !is_window( hwnd )) return;
    style = get_window_long( hwnd, GWL_STYLE );
    if (!(style & WS_VISIBLE) || (style & WS_MINIMIZE) || !has_menu( hwnd, style )) return;
    redraw_menu_bar( hwnd );
}

/* of a window of this program */
static UINT ui_state_of( HWND hwnd )
{
    WND *win = get_win_ptr( hwnd );
    UINT state;

    if (!win || win == WND_OTHER_PROCESS || win == WND_DESKTOP) return 0;
    state = (win->flags >> WIN_MYOS_UI_SHIFT) & UI_STATE_FLAGS;
    release_win_ptr( win );
    return state;
}

static void ui_state_set( HWND hwnd, UINT set, UINT clear )
{
    WND *win = get_win_ptr( hwnd );

    if (!win || win == WND_OTHER_PROCESS || win == WND_DESKTOP) return;
    win->flags = (win->flags | set << WIN_MYOS_UI_SHIFT) & ~(clear << WIN_MYOS_UI_SHIFT);
    release_win_ptr( win );
}

/* a new child begins with the state of its parent (window.c) */
void ui_state_inherit( HWND hwnd, HWND parent )
{
    ui_state_set( hwnd, ui_state_of( parent ), 0 );
}

static LRESULT handle_ui_state( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    UINT action = LOWORD( wparam ), flags = HIWORD( wparam ), state;
    HWND parent, *children;
    BOOL always = FALSE;
    int i;

    NtUserSystemParametersInfo( SPI_GETKEYBOARDCUES, 0, &always, 0 );
    if (always) return 0;
    state = ui_state_of( hwnd );
    if (msg == WM_QUERYUISTATE) return state;
    if ((flags & ~UI_STATE_FLAGS) || lparam) return 0;

    if (msg == WM_CHANGEUISTATE)
    {
        if (action == UIS_INITIALIZE)
        {
            action = ReadNoFence( &myos_last_input_by_key ) ? UIS_CLEAR : UIS_SET;
            flags = UISF_HIDEFOCUS | UISF_HIDEACCEL;
        }
        if (action != UIS_SET && action != UIS_CLEAR) return 0;
        if (!(action == UIS_SET ? flags & ~state : flags & state)) return 0;        /* it is so already */
        if ((get_window_long( hwnd, GWL_STYLE ) & WS_CHILD) && (parent = NtUserGetAncestor( hwnd, GA_PARENT )))
            return send_message( parent, WM_CHANGEUISTATE, MAKEWPARAM( action, flags ), 0 );
        return send_message( hwnd, WM_UPDATEUISTATE, MAKEWPARAM( action, flags ), 0 );
    }

    if (action == UIS_SET) ui_state_set( hwnd, flags, 0 );
    else if (action == UIS_CLEAR) ui_state_set( hwnd, 0, flags );
    else return 0;
    if ((children = list_window_children( hwnd )))
    {
        for (i = 0; children[i]; i++)
            send_message_timeout( children[i], WM_UPDATEUISTATE, wparam, 0, SMTO_ABORTIFHUNG, 1000, FALSE );
        free( children );
    }
    return 0;
}
