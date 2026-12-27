/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* kbd_layouts.h - what a key types.  Shared by everybody who has to know: the text console (kbd_layout.c), the window manager and
 * MyOS' programs (gui/event.c), Windows programs (wine/win32u_myos/myos_kbd.h).  Which layout is set: myos_input_ctl(9, 0) */
#ifndef KBD_LAYOUTS_H
#define KBD_LAYOUTS_H
#include "kbd_tables.h"
#define KBD_ACCENT 0x10000              /* with a character: an accent, it waits for the next letter */
enum { KBD_SHIFT = 1, KBD_ALTGR = 2, KBD_CAPS = 4 };

static const kbd_key_t *kbd_key_of(const kbd_layout_t *l, int scan) {
    for (int i = 0; i < KBD_KEYS; i++) if (kbd_scan[i] == scan) return &l->key[i];
    return 0;
}
static int kbd_char(const kbd_layout_t *l, int scan, int mods) {
    const kbd_key_t *k = kbd_key_of(l, scan);
    int col = mods & 3;
    if (!k) return 0;
    if ((mods & KBD_CAPS) && (k->flags & (col & KBD_ALTGR ? 4 : 1))) col ^= KBD_SHIFT;
    return k->ch[col] | (k->flags >> (4 + col) & 1 ? KBD_ACCENT : 0);
}
static int kbd_both(int layout, int accent, int letter) {
    for (unsigned i = 0; i < sizeof(kbd_compose) / sizeof(kbd_compose[0]); i++)
        if (kbd_compose[i].accent == accent && kbd_compose[i].letter == letter && (kbd_compose[i].in >> layout & 1)) return kbd_compose[i].both;
    return 0;
}
/* the next key (what kbd_char says of it) behind an accent that may be waiting: the characters it gives now, 0 to 2 */
static int kbd_type(int layout, uint16_t *waiting, int c, uint16_t out[2]) {
    int a = *waiting, ch = c & 0xFFFF, both;
    if (!ch) return 0;                  /* Shift and the like: the accent goes on waiting */
    if (!a) {
        if (c & KBD_ACCENT) { *waiting = (uint16_t)ch; return 0; }
        out[0] = (uint16_t)ch;
        return 1;
    }
    *waiting = 0;
    if ((both = kbd_both(layout, a, ch)) != 0) { out[0] = (uint16_t)both; return 1; }
    out[0] = (uint16_t)a; out[1] = (uint16_t)ch;
    return 2;
}
#endif
