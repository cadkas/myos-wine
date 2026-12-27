/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* myos_kbd.h - the keyboard for Windows programs (2026-12-23), included by myos_driver.c
 *
 * Windows' own way: a key has a scan code, the layout's table makes a virtual key of it, and the virtual key together with
 * Shift, Caps Lock and AltGr (= Ctrl + Alt) makes the character.  The layouts are the ones of KEYBOARD.CFG (drivers/kbd_tables.h, read
 * from Windows' own kbdXX.dll by build/mkkbd.py); accents wait for the next letter.  win32u's American tables serve the American one. */
#include <stdint.h>
#include "kbd.h"
#include "../../drivers/kbd_layouts.h"

static const VK_TO_BIT kbd_vk_to_bit[] = { { VK_SHIFT, KBDSHIFT }, { VK_CONTROL, KBDCTRL }, { VK_MENU, KBDALT }, { 0 } };
/* columns: 0 plain, 1 Shift, 2 AltGr, 3 Shift + AltGr.  Ctrl alone is the business of input.c (control characters) */
static const MODIFIERS kbd_modifiers = { (VK_TO_BIT *)kbd_vk_to_bit, 7, { 0, 1, 15, 15, 0, 1, 2, 3 } };

/* keys that are the same everywhere */
static const VK_TO_WCHARS1 kbd_chars1[] =
{
    { VK_NUMPAD0, 0, { '0' } }, { VK_NUMPAD1, 0, { '1' } }, { VK_NUMPAD2, 0, { '2' } }, { VK_NUMPAD3, 0, { '3' } }, { VK_NUMPAD4, 0, { '4' } },
    { VK_NUMPAD5, 0, { '5' } }, { VK_NUMPAD6, 0, { '6' } }, { VK_NUMPAD7, 0, { '7' } }, { VK_NUMPAD8, 0, { '8' } }, { VK_NUMPAD9, 0, { '9' } },
    { 0 },
};
static const VK_TO_WCHARS2 kbd_chars2[] =
{
    { VK_ADD, 0, { '+', '+' } }, { VK_SUBTRACT, 0, { '-', '-' } }, { VK_MULTIPLY, 0, { '*', '*' } }, { VK_DIVIDE, 0, { '/', '/' } },
    { VK_TAB, 0, { '\t', '\t' } }, { VK_BACK, 0, { '\b', '\b' } }, { VK_ESCAPE, 0, { 27, 27 } }, { VK_RETURN, 0, { '\r', '\r' } }, { VK_CANCEL, 0, { 3, 3 } },
    { 0 },
};

#define NAME(sc, text) { sc, (WCHAR *)L##text }
#define PAD " (ZEHNERTASTATUR)"
static const VSC_LPWSTR de_names[] =
{
    NAME(0x01, "ESC"), NAME(0x0e, "R\u00dcCK"), NAME(0x0f, "TABULATOR"), NAME(0x1c, "EINGABE"), NAME(0x1d, "STRG"), NAME(0x2a, "UMSCHALT"), NAME(0x36, "UMSCHALT RECHTS"),
    NAME(0x37, "*" PAD), NAME(0x38, "ALT"), NAME(0x39, "LEER"), NAME(0x3a, "FESTSTELL"), NAME(0x3b, "F1"), NAME(0x3c, "F2"), NAME(0x3d, "F3"), NAME(0x3e, "F4"), NAME(0x3f, "F5"),
    NAME(0x40, "F6"), NAME(0x41, "F7"), NAME(0x42, "F8"), NAME(0x43, "F9"), NAME(0x44, "F10"), NAME(0x45, "PAUSE"), NAME(0x46, "ROLLEN-FESTSTELL"),
    NAME(0x47, "7" PAD), NAME(0x48, "8" PAD), NAME(0x49, "9" PAD), NAME(0x4a, "-" PAD), NAME(0x4b, "4" PAD), NAME(0x4c, "5" PAD), NAME(0x4d, "6" PAD), NAME(0x4e, "+" PAD),
    NAME(0x4f, "1" PAD), NAME(0x50, "2" PAD), NAME(0x51, "3" PAD), NAME(0x52, "0" PAD), NAME(0x53, "KOMMA" PAD), NAME(0x57, "F11"), NAME(0x58, "F12"), { 0 },
};
static const VSC_LPWSTR de_names_ext[] =
{
    NAME(0x1c, "EINGABE" PAD), NAME(0x1d, "STRG-RECHTS"), NAME(0x35, "/" PAD), NAME(0x37, "DRUCK"), NAME(0x38, "ALT GR"), NAME(0x45, "NUM-FESTSTELL"), NAME(0x46, "UNTBR"),
    NAME(0x47, "POS1"), NAME(0x48, "NACH-OBEN"), NAME(0x49, "BILD-NACH-OBEN"), NAME(0x4b, "NACH-LINKS"), NAME(0x4d, "NACH-RECHTS"), NAME(0x4f, "ENDE"), NAME(0x50, "NACH-UNTEN"),
    NAME(0x51, "BILD-NACH-UNTEN"), NAME(0x52, "EINFG"), NAME(0x53, "ENTF"), NAME(0x54, "<00>"), NAME(0x56, "HILFE"), NAME(0x5b, "LINKE WINDOWS"), NAME(0x5c, "RECHTE WINDOWS"),
    NAME(0x5d, "ANWENDUNG"), { 0 },
};

#define P(vk) ((vk) | KBDNUMPAD | KBDSPECIAL)
static const USHORT de_keys[] =                 /* scan code -> virtual key */
{
    T00, T01, T02, T03, T04, T05, T06, T07, T08, T09, T0A, T0B, VK_OEM_4, VK_OEM_6, T0E, T0F,
    T10, T11, T12, T13, T14, 'Z', T16, T17, T18, T19, VK_OEM_1, VK_OEM_PLUS, T1C, T1D, T1E, T1F,
    T20, T21, T22, T23, T24, T25, T26, VK_OEM_3, VK_OEM_7, VK_OEM_5, T2A, VK_OEM_2, 'Y', T2D, T2E, T2F,
    T30, T31, T32, T33, T34, VK_OEM_MINUS, T36 | KBDEXT, T37 | KBDMULTIVK, T38, T39, T3A, T3B, T3C, T3D, T3E, T3F,
    T40, T41, T42, T43, T44, T45 | KBDEXT | KBDMULTIVK, T46 | KBDMULTIVK, P(T47), P(T48), P(T49), T4A, P(T4B), P(T4C), P(T4D), T4E, P(T4F),
    P(T50), P(T51), P(T52), P(T53), T54, T55, T56, T57, T58, T59, T5A, T5B, T5C, T5D, T5E, T5F,
    T60, T61, T62, T63, T64, T65, T66, T67, T68, T69, T6A, T6B, T6C, T6D, T6E, T6F,
    T70, T71, T72, T73, T74, T75, T76, T77, T78, T79, T7A, T7B, T7C, T7D, T7E
};
#define X(sc) { 0x##sc, X##sc | KBDEXT }
static const VSC_VK de_keys_e0[] =
{
    X(10), X(19), X(1D), X(20), X(21), X(22), X(24), X(2E), X(30), X(32), X(35), X(37), X(38), X(47), X(48), X(49), X(4B), X(4D), X(4F), X(50), X(51), X(52), X(53),
    X(5B), X(5C), X(5D), X(5F), X(65), X(66), X(67), X(68), X(69), X(6A), X(6B), X(6C), X(6D), X(1C), X(46), { 0 },
};
static const VSC_VK de_keys_e1[] = { { 0x1d, Y1D }, { 0 } };

#undef NAME
#undef PAD
#undef P
#undef X

/* Windows' tables of a layout, made when somebody asks for them; accents stand there as ordinary characters (VkKeyScan finds them) */
struct kbd_made
{
    KBDTABLES tables;
    USHORT keys[ARRAY_SIZE(de_keys)];
    VK_TO_WCHARS4 chars[KBD_KEYS + 1];
    VK_TO_WCHAR_TABLE list[4];
};
static const KBDTABLES *kbd_tables_of( int layout )
{
    extern const KBDTABLES *myos_us_kbd_tables( void );
    static struct kbd_made *made[KBD_LAYOUTS];
    const kbd_layout_t *l = &kbd_layouts[layout];
    struct kbd_made *m = made[layout];
    int i, c, n = 0;

    if (m) return &m->tables;
    if (!(m = calloc( 1, sizeof(*m) ))) return NULL;
    memcpy( m->keys, de_keys, sizeof(de_keys) );
    for (i = 0; i < KBD_KEYS; i++)
    {
        const kbd_key_t *k = &l->key[i];
        if (!k->vk) continue;
        if (kbd_scan[i] != 0x53) m->keys[kbd_scan[i]] = k->vk;          /* the keypad's Del stays what it is */
        m->chars[n].VirtualKey = k->vk;
        m->chars[n].Attributes = (k->flags & 1 ? CAPLOK : 0) | (k->flags & 4 ? CAPLOKALTGR : 0);
        for (c = 0; c < 4; c++) m->chars[n].wch[c] = k->ch[c] ? k->ch[c] : WCH_NONE;
        n++;
    }
    m->list[0] = (VK_TO_WCHAR_TABLE){ (VK_TO_WCHARS1 *)m->chars, 4, sizeof(m->chars[0]) };
    m->list[1] = (VK_TO_WCHAR_TABLE){ (VK_TO_WCHARS1 *)kbd_chars2, 2, sizeof(kbd_chars2[0]) };
    m->list[2] = (VK_TO_WCHAR_TABLE){ (VK_TO_WCHARS1 *)kbd_chars1, 1, sizeof(kbd_chars1[0]) };
    m->tables = *myos_us_kbd_tables();
    m->tables.pCharModifiers = (MODIFIERS *)&kbd_modifiers;
    m->tables.pVkToWcharTable = m->list;
    if (LOBYTE(l->lang) == 7) { m->tables.pKeyNames = (VSC_LPWSTR *)de_names; m->tables.pKeyNamesExt = (VSC_LPWSTR *)de_names_ext; }
    m->tables.pusVSCtoVK = m->keys;
    m->tables.bMaxVSCtoVK = ARRAY_SIZE(m->keys) - 1;
    m->tables.pVSCtoVK_E0 = (VSC_VK *)de_keys_e0;
    m->tables.pVSCtoVK_E1 = (VSC_VK *)de_keys_e1;
    m->tables.fLocaleFlags = MAKELONG( l->altgr ? KLLF_ALTGR : 0, KBD_VERSION );
    if (InterlockedCompareExchangePointer( (void **)&made[layout], m, NULL )) { free( m ); m = made[layout]; }
    return &m->tables;
}

/* the handle programs know a layout by: the language twice; a second layout of a language has an id of its own */
static HKL kbd_hkl( int layout )
{
    UINT lang = kbd_layouts[layout].lang, i, variant = 0;
    for (i = 0; i < (UINT)layout; i++) if (kbd_layouts[i].lang == lang) variant++;
    return (HKL)(UINT_PTR)MAKELONG( lang, variant ? 0xf000 | variant : lang );
}
static int kbd_of_hkl( HKL hkl, int active )
{
    int i;
    if (!hkl || hkl == kbd_hkl( active )) return active;
    for (i = 0; i < KBD_LAYOUTS; i++) if (kbd_hkl( i ) == hkl) return i;
    for (i = 0; i < KBD_LAYOUTS; i++) if (kbd_layouts[i].lang == LOWORD(hkl)) return i;
    return active;
}

/* what a virtual key types: kbd_char's answer */
static int kbd_vk_char( int layout, UINT vk, UINT scan, const BYTE *state )
{
    const kbd_layout_t *l = &kbd_layouts[layout];
    int shift = state[VK_SHIFT] >> 7, ctrl = state[VK_CONTROL] >> 7, alt = state[VK_MENU] >> 7, i, at = -1;

    if (!l->altgr && ctrl && alt) return 0;
    for (i = 0; i < KBD_KEYS; i++)
        if (l->key[i].vk == vk && (at < 0 || kbd_scan[i] == (scan & 0xff))) at = i;
    if (at >= 0) return kbd_char( l, kbd_scan[at], (shift ? KBD_SHIFT : 0) | (ctrl && alt ? KBD_ALTGR : 0) | (state[VK_CAPITAL] & 1 ? KBD_CAPS : 0) );
    if (ctrl && alt) return 0;
    for (i = 0; kbd_chars2[i].VirtualKey; i++) if (kbd_chars2[i].VirtualKey == vk) return kbd_chars2[i].wch[0];
    if (!shift) for (i = 0; kbd_chars1[i].VirtualKey; i++) if (kbd_chars1[i].VirtualKey == vk) return kbd_chars1[i].wch[0];
    return 0;
}

/* ToUnicodeEx: -1 = an accent waits, 0 = nothing, else the number of characters; -2 = input.c does it */
static INT kbd_to_unicode( int layout, UINT vk, UINT scan, const BYTE *state, WCHAR *str, int size, UINT flags )
{
    static uint16_t waiting;
    uint16_t now = waiting, out[2] = { 0, 0 };
    int ctrl = state[VK_CONTROL] >> 7, alt = state[VK_MENU] >> 7, c, n;

    if ((scan & 0x8000) || (ctrl && !alt) || size < 1) return -2;
    c = kbd_vk_char( layout, vk, scan, state );
    if (!c) return -2;                          /* Shift and the like: the accent goes on waiting */
    n = kbd_type( layout, &now, c, out );
    if (!(flags & 4)) waiting = now;            /* 4: the caller only wants to know */
    str[0] = n ? out[0] : c & 0xffff;
    if (size > 1) str[1] = n > 1 ? out[1] : 0;
    if (size > 2) str[2] = 0;
    return !n ? -1 : n > size ? size : n;
}
