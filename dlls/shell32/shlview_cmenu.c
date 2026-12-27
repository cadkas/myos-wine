/*
 *	IContextMenu for items in the shellview
 *
 * Copyright 1998-2000 Juergen Schmied <juergen.schmied@debitel.net>,
 *                                     <juergen.schmied@metronet.de>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <string.h>

#define COBJMACROS
#include "winerror.h"

#include "windef.h"
#include "wingdi.h"
#include "pidl.h"
#include "shlobj.h"
#include "winreg.h"
#include "prsht.h"

#include "shell32_main.h"
#include "shellfolder.h"

#include "shresdef.h"
#include "shlwapi.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell);

#define FCIDM_BASE 0x7000

#define VERB_ID_OFFSET 0x200

/* MyOS: entries of other programs.  Programs register verbs and shell extensions (COM objects that add entries of
 * their own: archivers, Dropbox, version control ...) for all files, for a kind of files, for folders and for the
 * background of a folder.  On Windows all of them stand in these menus (measured: build/apptest/apps/shmenu.c). */
#define EXT_ID_OFFSET 0x600         /* verbs have the ids from VERB_ID_OFFSET on, extensions the ones from here on */

struct verb
{
    WCHAR *desc;
    WCHAR *verb;
    WCHAR *cls;                     /* the class it is registered for, NULL = the file's own type */
    WCHAR *icon;                    /* "file,index" */
    HBITMAP picture;
    int parent;                     /* the entry whose submenu it stands in, -1 = the menu itself */
    BOOL submenu;
    BOOL extended;                  /* only with the Shift key */
    BOOL plain;                     /* the "open" of a file nothing is registered for */
};

struct extension
{
    CLSID clsid;
    IContextMenu *menu;
    IContextMenu2 *menu2;
    IContextMenu3 *menu3;
    UINT first, count;              /* its ids, counted from idCmdFirst */
    BOOL last;                      /* "New" stands behind the others */
};

struct extension_popup
{
    HMENU menu;
    unsigned int ext;
};

typedef struct
{
    IContextMenu3 IContextMenu3_iface;
    IShellExtInit IShellExtInit_iface;
    IObjectWithSite IObjectWithSite_iface;
    LONG ref;

    IShellFolder* parent;

    struct verb *verbs;
    size_t verb_count;
    WCHAR filetype[MAX_PATH];

    WCHAR classes[6][MAX_PATH];     /* what else entries are registered for: "*", "Directory" ... */
    unsigned int class_count;
    struct extension *exts;
    unsigned int ext_count;
    BOOL exts_loaded;
    BOOL mixed;                     /* files of several types: the entries are the first one's, as on Windows */
    struct extension_popup *popups;
    unsigned int popup_count;
    UINT id_first;

    /* item menu data */
    LPITEMIDLIST  pidl;  /* root pidl */
    LPITEMIDLIST *apidl; /* array of child pidls */
    UINT cidl;

    /* background menu data */
    BOOL desktop;
} ContextMenu;

static inline ContextMenu *impl_from_IContextMenu3(IContextMenu3 *iface)
{
    return CONTAINING_RECORD(iface, ContextMenu, IContextMenu3_iface);
}

static inline ContextMenu *impl_from_IShellExtInit(IShellExtInit *iface)
{
    return CONTAINING_RECORD(iface, ContextMenu, IShellExtInit_iface);
}

static inline ContextMenu *impl_from_IObjectWithSite(IObjectWithSite *iface)
{
    return CONTAINING_RECORD(iface, ContextMenu, IObjectWithSite_iface);
}

static HRESULT WINAPI ContextMenu_QueryInterface(IContextMenu3 *iface, REFIID riid, LPVOID *ppvObj)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);

    TRACE("(%p)->(%s %p)\n", This, debugstr_guid(riid), ppvObj);

    *ppvObj = NULL;

    if (IsEqualIID(riid, &IID_IUnknown)      ||
        IsEqualIID(riid, &IID_IContextMenu)  ||
        IsEqualIID(riid, &IID_IContextMenu2) ||
        IsEqualIID(riid, &IID_IContextMenu3))
    {
        *ppvObj = &This->IContextMenu3_iface;
    }
    else if (IsEqualIID(riid, &IID_IShellExtInit))
    {
        *ppvObj = &This->IShellExtInit_iface;
    }
    else if (IsEqualIID(riid, &IID_IObjectWithSite))
    {
        *ppvObj = &This->IObjectWithSite_iface;
    }

    if(*ppvObj)
    {
        IContextMenu3_AddRef(iface);
        return S_OK;
    }

    TRACE("-- Interface: E_NOINTERFACE\n");
    return E_NOINTERFACE;
}

static ULONG WINAPI ContextMenu_AddRef(IContextMenu3 *iface)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    ULONG ref = InterlockedIncrement(&This->ref);
    TRACE("(%p)->(%lu)\n", This, ref);
    return ref;
}

static ULONG WINAPI ContextMenu_Release(IContextMenu3 *iface)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    ULONG ref = InterlockedDecrement(&This->ref);

    TRACE("(%p)->(%lu)\n", This, ref);

    if (!ref)
    {
        if(This->parent)
            IShellFolder_Release(This->parent);

        SHFree(This->pidl);
        _ILFreeaPidl(This->apidl, This->cidl);

        for (unsigned int i = 0; i < This->verb_count; ++i)
        {
            free(This->verbs[i].desc);
            free(This->verbs[i].verb);
            free(This->verbs[i].cls);
            free(This->verbs[i].icon);
            if (This->verbs[i].picture) DeleteObject(This->verbs[i].picture);
        }
        free(This->verbs);
        for (unsigned int i = 0; i < This->ext_count; ++i)
        {
            if (This->exts[i].menu3) IContextMenu3_Release(This->exts[i].menu3);
            if (This->exts[i].menu2) IContextMenu2_Release(This->exts[i].menu2);
            IContextMenu_Release(This->exts[i].menu);
        }
        free(This->exts);
        free(This->popups);
        free(This);
    }

    return ref;
}

static BOOL can_paste(const ITEMIDLIST *dst_pidl)
{
    IDataObject *data;
    FORMATETC format;

    if (!(_ILIsFolder(dst_pidl) || _ILIsDrive(dst_pidl)))
        return FALSE;

    if (FAILED(OleGetClipboard(&data)))
        return FALSE;

    InitFormatEtc(format, RegisterClipboardFormatW(CFSTR_SHELLIDLISTW), TYMED_HGLOBAL);
    if (SUCCEEDED(IDataObject_QueryGetData(data, &format)))
    {
        IDataObject_Release(data);
        return TRUE;
    }

    InitFormatEtc(format, CF_HDROP, TYMED_HGLOBAL);
    if (SUCCEEDED(IDataObject_QueryGetData(data, &format)))
    {
        IDataObject_Release(data);
        return TRUE;
    }

    IDataObject_Release(data);
    return FALSE;
}

static UINT max_menu_id(HMENU hmenu, UINT offset, UINT last)
{
    int i;
    UINT max_id = 0;

    for (i = GetMenuItemCount(hmenu) - 1; i >= 0; i--)
    {
        MENUITEMINFOW item;
        memset(&item, 0, sizeof(MENUITEMINFOW));
        item.cbSize = sizeof(MENUITEMINFOW);
        item.fMask =  MIIM_ID | MIIM_SUBMENU | MIIM_TYPE;
        if (!GetMenuItemInfoW(hmenu, i, TRUE, &item))
            continue;
        if (!(item.fType & MFT_SEPARATOR))
        {
            if (item.hSubMenu)
            {
                UINT submenu_max_id = max_menu_id(item.hSubMenu, offset, last);
                if (max_id < submenu_max_id)
                    max_id = submenu_max_id;
            }
            if (item.wID + offset <= last)
            {
                if (max_id <= item.wID + offset)
                    max_id = item.wID + offset + 1;
            }
        }
    }
    return max_id;
}

/* MyOS: default verb.  The verb named by the default value of the type's "shell" key, else
 * "open", else the first one - the order Windows uses. */
static size_t default_verb_index(ContextMenu *menu)
{
    WCHAR key[MAX_PATH + 8], name[64];
    DWORD size = sizeof(name);
    size_t i;

    swprintf(key, ARRAY_SIZE(key), L"%s\\shell", menu->filetype);
    name[0] = 0;
    if (!RegGetValueW(HKEY_CLASSES_ROOT, key, NULL, RRF_RT_REG_SZ, NULL, name, &size) && name[0])
    {
        for (i = 0; i < menu->verb_count; ++i)
            if (!wcsicmp(menu->verbs[i].verb, name)) return i;
    }
    for (i = 0; i < menu->verb_count; ++i)
        if (!wcsicmp(menu->verbs[i].verb, L"open")) return i;
    return 0;
}

/* an icon as a picture for a menu: drawn on black and on white, the difference is its transparency */
static HBITMAP picture_from_icon(const WCHAR *where)
{
    int index, size = GetSystemMetrics(SM_CXSMICON);
    BITMAPINFO info = {0};
    DWORD *bits, *black;
    WCHAR file[MAX_PATH];
    HICON icon = NULL;
    HBITMAP ret, old;
    HDC dc;

    lstrcpynW(file, where, ARRAY_SIZE(file));
    index = PathParseIconLocationW(file);
    if ((int)PrivateExtractIconsW(file, index, size, size, &icon, NULL, 1, 0) < 1 || !icon) return NULL;
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    if ((ret = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, (void **)&bits, NULL, 0)))
    {
        dc = CreateCompatibleDC(NULL);
        old = SelectObject(dc, ret);
        if ((black = malloc(size * size * sizeof(*black))))
        {
            memset(bits, 0, size * size * sizeof(*bits));
            DrawIconEx(dc, 0, 0, icon, size, size, 0, NULL, DI_NORMAL);
            GdiFlush();
            memcpy(black, bits, size * size * sizeof(*bits));
            memset(bits, 0xff, size * size * sizeof(*bits));
            DrawIconEx(dc, 0, 0, icon, size, size, 0, NULL, DI_NORMAL);
            GdiFlush();
            for (int i = 0; i < size * size; ++i)
            {
                int alpha = 255 - ((int)((bits[i] >> 8) & 0xff) - (int)((black[i] >> 8) & 0xff));

                alpha = min(max(alpha, 0), 255);
                bits[i] = alpha ? (black[i] & 0xffffff) | (DWORD)alpha << 24 : 0;
            }
            free(black);
        }
        SelectObject(dc, old);
        DeleteDC(dc);
    }
    DestroyIcon(icon);
    return ret;
}

/* the verbs that stand in one menu, the default one first; how many were put in */
static UINT insert_verbs(ContextMenu *menu, HMENU hmenu, UINT pos, int parent, UINT id_first, UINT flags, int def)
{
    UINT start = pos;

    for (int pass = 0; pass < 2; ++pass)
    {
        for (int i = 0; i < (int)menu->verb_count; ++i)
        {
            struct verb *v = &menu->verbs[i];
            MENUITEMINFOW mi = {0};

            if (v->parent != parent || (pass == 0) != (i == def)) continue;
            if (v->extended && !(flags & CMF_EXTENDEDVERBS)) continue;
            mi.cbSize = sizeof(mi);
            mi.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_STRING;
            mi.dwTypeData = v->desc;
            mi.fState = MFS_ENABLED;
            mi.wID = id_first + VERB_ID_OFFSET + i;
            mi.fType = MFT_STRING;
            if (v->submenu)
            {
                HMENU sub = CreatePopupMenu();

                if (!insert_verbs(menu, sub, 0, i, id_first, flags, -1))
                {
                    DestroyMenu(sub);
                    continue;
                }
                mi.fMask |= MIIM_SUBMENU;
                mi.hSubMenu = sub;
            }
            if (!v->picture && v->icon)
            {
                v->picture = picture_from_icon(v->icon);
                free(v->icon);
                v->icon = NULL;
            }
            if (v->picture)
            {
                mi.fMask |= MIIM_BITMAP;
                mi.hbmpItem = v->picture;
            }
            if (InsertMenuItemW(hmenu, pos, TRUE, &mi)) ++pos;
        }
    }
    return pos - start;
}

static BOOL is_blocked_extension(const CLSID *clsid)
{
    static const WCHAR key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Shell Extensions\\Blocked";
    WCHAR name[40];

    StringFromGUID2(clsid, name, ARRAY_SIZE(name));
    return !RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_ANY, NULL, NULL, NULL) ||
           !RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_ANY, NULL, NULL, NULL);
}

static void load_class_extensions(ContextMenu *menu, const WCHAR *cls, IDataObject *data)
{
    static const CLSID new_menu = {0xd969a300, 0xe7ff, 0x11d0, {0xa9, 0x3b, 0x00, 0xa0, 0xc9, 0x0f, 0x27, 0x19}};
    WCHAR path[MAX_PATH + 40], name[MAX_PATH], value[64];
    HKEY handlers, type = NULL;

    swprintf(path, ARRAY_SIZE(path), L"%s\\shellex\\ContextMenuHandlers", cls);
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, path, 0, KEY_READ, &handlers)) return;
    RegOpenKeyExW(HKEY_CLASSES_ROOT, cls, 0, KEY_READ, &type);
    for (DWORD i = 0; ; ++i)
    {
        DWORD size = ARRAY_SIZE(name), len = sizeof(value);
        struct extension ext = {0}, *grown;
        IShellExtInit *init;
        unsigned int k;
        HRESULT hr;

        if (RegEnumKeyExW(handlers, i, name, &size, NULL, NULL, NULL, NULL)) break;
        value[0] = 0;
        RegGetValueW(handlers, name, NULL, RRF_RT_REG_SZ, NULL, value, &len);
        if (FAILED(CLSIDFromString(value, &ext.clsid)) || value[0] != '{')
            if (name[0] != '{' || FAILED(CLSIDFromString(name, &ext.clsid))) continue;
        if (IsEqualCLSID(&ext.clsid, &CLSID_ShellLink)) continue;       /* our own, has nothing to add */
        ext.last = IsEqualCLSID(&ext.clsid, &new_menu);
        for (k = 0; k < menu->ext_count; ++k)
            if (IsEqualCLSID(&ext.clsid, &menu->exts[k].clsid)) break;
        if (k < menu->ext_count || is_blocked_extension(&ext.clsid)) continue;

        hr = CoCreateInstance(&ext.clsid, NULL, CLSCTX_INPROC_SERVER, &IID_IShellExtInit, (void **)&init);
        if (SUCCEEDED(hr))
        {
            hr = IShellExtInit_Initialize(init, menu->pidl, data, type);
            if (SUCCEEDED(hr)) hr = IShellExtInit_QueryInterface(init, &IID_IContextMenu, (void **)&ext.menu);
            IShellExtInit_Release(init);
        }
        TRACE("extension %s of %s: %#lx\n", debugstr_w(name), debugstr_w(cls), hr);
        if (FAILED(hr) || !ext.menu) continue;
        if (!(grown = realloc(menu->exts, (menu->ext_count + 1) * sizeof(*grown))))
        {
            IContextMenu_Release(ext.menu);
            break;
        }
        if (FAILED(IContextMenu_QueryInterface(ext.menu, &IID_IContextMenu2, (void **)&ext.menu2))) ext.menu2 = NULL;
        if (FAILED(IContextMenu_QueryInterface(ext.menu, &IID_IContextMenu3, (void **)&ext.menu3))) ext.menu3 = NULL;
        menu->exts = grown;
        menu->exts[menu->ext_count++] = ext;
    }
    if (type) RegCloseKey(type);
    RegCloseKey(handlers);
}

static void load_extensions(ContextMenu *menu, HWND hwnd)
{
    IDataObject *data = NULL;

    if (menu->exts_loaded) return;
    menu->exts_loaded = TRUE;
    if (menu->cidl && (!menu->parent ||
        FAILED(IShellFolder_GetUIObjectOf(menu->parent, hwnd, menu->cidl, (LPCITEMIDLIST *)menu->apidl,
                                          &IID_IDataObject, NULL, (void **)&data)) || !data))
        return;
    if (menu->filetype[0]) load_class_extensions(menu, menu->filetype, data);
    for (unsigned int i = 0; i < menu->class_count; ++i) load_class_extensions(menu, menu->classes[i], data);
    if (data) IDataObject_Release(data);
}

/* which extension does a submenu belong to?  Messages for it go there (submenus are often filled when they open) */
static void note_popups(ContextMenu *menu, HMENU hmenu, UINT from, UINT to, unsigned int ext)
{
    for (UINT i = from; i < to; ++i)
    {
        HMENU sub = GetSubMenu(hmenu, i);
        struct extension_popup *grown;
        unsigned int k;

        if (!sub) continue;
        for (k = 0; k < menu->popup_count; ++k) if (menu->popups[k].menu == sub) break;
        if (k == menu->popup_count)
        {
            if (!(grown = realloc(menu->popups, (k + 1) * sizeof(*grown)))) return;
            menu->popups = grown;
            menu->popup_count = k + 1;
        }
        menu->popups[k].menu = sub;
        menu->popups[k].ext = ext;
        note_popups(menu, sub, 0, GetMenuItemCount(sub), ext);
    }
}

/* verbs of programs, then the extensions, then a line; the highest id that was given away + 1 */
static UINT insert_program_entries(ContextMenu *menu, HWND hwnd, HMENU hmenu, UINT pos, UINT id_first, UINT id_last, UINT flags, int def)
{
    UINT start = pos, next = EXT_ID_OFFSET, highest = 0;
    BOOL line = TRUE;

    menu->id_first = id_first;
    menu->popup_count = 0;
    if (id_first + EXT_ID_OFFSET >= id_last && menu->verb_count > id_last - id_first - VERB_ID_OFFSET) return 0;
    pos += insert_verbs(menu, hmenu, pos, -1, id_first, flags, def);
    if (pos > start) highest = VERB_ID_OFFSET + menu->verb_count;

    if (id_first + EXT_ID_OFFSET < id_last) load_extensions(menu, hwnd);
    for (unsigned int i = 0; i < 2 * menu->ext_count; ++i)
    {
        struct extension *ext = &menu->exts[i % menu->ext_count];
        int before, added;
        HRESULT hr;

        if (ext->last != (i >= menu->ext_count)) continue;
        if (ext->last) InsertMenuW(hmenu, pos++, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
        before = GetMenuItemCount(hmenu);
        ext->first = next;
        ext->count = 0;
        if (id_first + next >= id_last) continue;
        hr = IContextMenu_QueryContextMenu(ext->menu, hmenu, pos, id_first + next, id_last, flags);
        added = GetMenuItemCount(hmenu) - before;
        TRACE("extension %s: %#lx, %d entries\n", debugstr_guid(&ext->clsid), hr, added);
        if (SUCCEEDED(hr)) ext->count = HRESULT_CODE(hr);
        if (added <= 0) continue;
        if (!ext->count) ext->count = 0x100;                /* one that does not tell how many ids it took */
        next += ext->count;
        highest = next;
        note_popups(menu, hmenu, pos, pos + added, i % menu->ext_count);
        pos += added;
    }

    /* no line at the top, never two in a row, one at the end */
    for (UINT i = start; i < pos; )
    {
        MENUITEMINFOW mi = {0};

        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_FTYPE;
        GetMenuItemInfoW(hmenu, i, TRUE, &mi);
        if (!(mi.fType & MFT_SEPARATOR)) { line = FALSE; ++i; }
        else if (line) { RemoveMenu(hmenu, i, MF_BYPOSITION); --pos; }
        else { line = TRUE; ++i; }
    }
    if (pos > start && !line) InsertMenuW(hmenu, pos, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
    return highest;
}

static struct extension *extension_for_id(ContextMenu *menu, UINT id)
{
    for (unsigned int i = 0; i < menu->ext_count; ++i)
        if (id >= menu->exts[i].first && id - menu->exts[i].first < menu->exts[i].count) return &menu->exts[i];
    return NULL;
}

static HRESULT invoke_extension(struct extension *ext, const CMINVOKECOMMANDINFO *info, UINT id)
{
    CMINVOKECOMMANDINFOEX copy = {0};

    memcpy(&copy, info, min(info->cbSize, sizeof(copy)));
    copy.cbSize = min(info->cbSize, sizeof(copy));
    copy.lpVerb = MAKEINTRESOURCEA(id - ext->first);
    if (copy.cbSize >= FIELD_OFFSET(CMINVOKECOMMANDINFOEX, lpVerbW) + sizeof(copy.lpVerbW))
        copy.lpVerbW = MAKEINTRESOURCEW(id - ext->first);
    return IContextMenu_InvokeCommand(ext->menu, (CMINVOKECOMMANDINFO *)&copy);
}

static HRESULT extension_command_string(struct extension *ext, UINT id, UINT flags, UINT *reserved, char *name, UINT maxlen)
{
    char buffer[MAX_PATH];
    HRESULT hr;

    if (name && maxlen && (flags == GCS_VERBW || flags == GCS_HELPTEXTW)) *(WCHAR *)name = 0;
    else if (name && maxlen && (flags == GCS_VERBA || flags == GCS_HELPTEXTA)) *name = 0;
    hr = IContextMenu_GetCommandString(ext->menu, id - ext->first, flags, reserved, name, maxlen);
    if (FAILED(hr) && name && maxlen && (flags == GCS_VERBW || flags == GCS_HELPTEXTW))
    {
        buffer[0] = 0;                                      /* one that knows the old form only */
        hr = IContextMenu_GetCommandString(ext->menu, id - ext->first, flags == GCS_VERBW ? GCS_VERBA : GCS_HELPTEXTA,
                                           reserved, buffer, ARRAY_SIZE(buffer));
        if (SUCCEEDED(hr) && !MultiByteToWideChar(CP_ACP, 0, buffer, -1, (WCHAR *)name, maxlen)) hr = E_FAIL;
    }
    return hr;
}

static struct verb *verb_by_name(ContextMenu *menu, const char *name)
{
    char buffer[MAX_PATH];

    for (unsigned int i = 0; i < menu->verb_count; ++i)
        if (!menu->verbs[i].submenu &&
            WideCharToMultiByte(CP_ACP, 0, menu->verbs[i].verb, -1, buffer, sizeof(buffer), NULL, NULL) &&
            !stricmp(buffer, name)) return &menu->verbs[i];
    return NULL;
}

static HRESULT WINAPI ItemMenu_QueryContextMenu(
	IContextMenu3 *iface,
	HMENU hmenu,
	UINT indexMenu,
	UINT idCmdFirst,
	UINT idCmdLast,
	UINT uFlags)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    MENUITEMINFOW mi;
    INT uIDMax;

    TRACE("(%p)->(%p %d 0x%x 0x%x 0x%x )\n", This, hmenu, indexMenu, idCmdFirst, idCmdLast, uFlags);

    if(!(CMF_DEFAULTONLY & uFlags) && This->cidl > 0)
    {
        HMENU hmenures = LoadMenuW(shell32_hInstance, MAKEINTRESOURCEW(MENU_SHV_FILE));
        UINT highest;

        if (indexMenu > (UINT)max(GetMenuItemCount(hmenu), 0)) indexMenu = max(GetMenuItemCount(hmenu), 0);
        Shell_MergeMenus(hmenu, GetSubMenu(hmenures, 0), indexMenu, idCmdFirst - FCIDM_BASE, idCmdLast, MM_SUBMENUSHAVEIDS);
        uIDMax = max_menu_id(GetSubMenu(hmenures, 0), idCmdFirst - FCIDM_BASE, idCmdLast);

        DestroyMenu(hmenures);

        highest = insert_program_entries(This, NULL, hmenu, indexMenu, idCmdFirst, idCmdLast, uFlags,
                                         This->verb_count ? default_verb_index(This) : -1);
        uIDMax = max(uIDMax, (INT)(idCmdFirst + highest));

        if (!(uFlags & CMF_NODEFAULT)) SetMenuDefaultItem(hmenu, indexMenu, MF_BYPOSITION);

        if (!(uFlags & CMF_CANRENAME))
            RemoveMenu(hmenu, FCIDM_SHVIEW_RENAME - FCIDM_BASE + idCmdFirst, MF_BYCOMMAND);
        else
        {
            UINT enable = MF_BYCOMMAND;

            /* can't rename more than one item at a time*/
            if (!This->apidl || This->cidl > 1)
                enable |= MFS_DISABLED;
            else
            {
                DWORD attr = SFGAO_CANRENAME;

                IShellFolder_GetAttributesOf(This->parent, 1, (LPCITEMIDLIST*)This->apidl, &attr);
                enable |= (attr & SFGAO_CANRENAME) ? MFS_ENABLED : MFS_DISABLED;
            }

            EnableMenuItem(hmenu, FCIDM_SHVIEW_RENAME - FCIDM_BASE + idCmdFirst, enable);
        }

        /* It's legal to paste into more than one pidl at once. In that case
         * the first is used and the rest are ignored. */
        if (!can_paste(This->apidl[0]))
            RemoveMenu(hmenu, FCIDM_SHVIEW_INSERT - FCIDM_BASE + idCmdFirst, MF_BYCOMMAND);

        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, uIDMax-idCmdFirst);
    }
    /* MyOS: default verb.  With CMF_DEFAULTONLY Windows adds the default verb of the items'
     * file type as the menu's default item; a caller takes it with GetMenuDefaultItem and
     * hands it to InvokeCommand to open the item. */
    if ((uFlags & CMF_DEFAULTONLY) && This->cidl > 0 && This->verb_count)
    {
        size_t def = default_verb_index(This);

        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        mi.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_STRING;
        mi.dwTypeData = This->verbs[def].desc;
        mi.fState = MFS_ENABLED | MFS_DEFAULT;
        mi.wID = idCmdFirst + VERB_ID_OFFSET + def;
        mi.fType = MFT_STRING;
        InsertMenuItemW(hmenu, indexMenu, TRUE, &mi);
        SetMenuDefaultItem(hmenu, mi.wID, FALSE);
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, VERB_ID_OFFSET + This->verb_count);
    }
    return MAKE_HRESULT(SEVERITY_SUCCESS, 0, 0);
}

static void execute_verb(ContextMenu *menu, HWND hwnd, const struct verb *verb)
{
    /* MyOS: a verb of a folder's background is carried out for the folder itself */
    for (unsigned int i = 0; i < max(menu->cidl, 1); ++i)
    {
        LPITEMIDLIST abs_pidl = menu->cidl ? ILCombine(menu->pidl, menu->apidl[i]) : ILClone(menu->pidl);
        SHELLEXECUTEINFOW info = {0};
        WCHAR dir[MAX_PATH], *slash;

        /* MyOS: default verb.  The item's own folder is the working directory. */
        if (!menu->cidl)
        {
            if (SHGetPathFromIDListW(abs_pidl, dir)) info.lpDirectory = dir;
        }
        else if (SHGetPathFromIDListW(abs_pidl, dir) && (slash = wcsrchr(dir, '\\')) && slash > dir + 2)
        {
            *slash = 0;
            info.lpDirectory = dir;
        }

        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_IDLIST | SEE_MASK_CLASSNAME;
        info.lpIDList = abs_pidl;
        info.lpClass = verb->cls ? verb->cls : menu->filetype;
        if (verb->plain || (menu->mixed && !verb->cls))     /* each file in the program for its own type */
        {
            /* MyOS: documents.  No class to look a verb up in: the file's name decides. */
            info.fMask = SEE_MASK_IDLIST;
            info.lpClass = NULL;
        }
        info.hwnd = hwnd;
        info.nShow = SW_SHOWNORMAL;
        info.lpVerb = verb->verb;
        ShellExecuteExW(&info);
        ILFree(abs_pidl);
    }
}

/**************************************************************************
 * DoDelete
 *
 * deletes the currently selected items
 */
static void DoDelete(ContextMenu *This)
{
    ISFHelper *helper;

    IShellFolder_QueryInterface(This->parent, &IID_ISFHelper, (void**)&helper);
    if (helper)
    {
        ISFHelper_DeleteItems(helper, This->cidl, (LPCITEMIDLIST*)This->apidl);
        ISFHelper_Release(helper);
    }
}

static void do_copy(ContextMenu *This, HWND hwnd, DWORD drop_effect)
{
    IDataObject *dataobject;

    if (SUCCEEDED(IShellFolder_GetUIObjectOf(This->parent, hwnd, This->cidl, (LPCITEMIDLIST*)This->apidl, &IID_IDataObject, 0, (void**)&dataobject)))
    {
        FORMATETC format;
        STGMEDIUM medium;
        DWORD *effect_ptr;
        HRESULT hr;

        InitFormatEtc(format, RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECTW), TYMED_HGLOBAL);
        medium.tymed = TYMED_HGLOBAL;
        medium.pUnkForRelease = NULL;
        if (!(medium.hGlobal = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))))
        {
            IDataObject_Release(dataobject);
            return;
        }
        effect_ptr = GlobalLock(medium.hGlobal);
        *effect_ptr = drop_effect;
        GlobalUnlock(medium.hGlobal);

        if (FAILED(hr = IDataObject_SetData(dataobject, &format, &medium, TRUE)))
            ERR("Failed to set data, hr %#lx.\n", hr);

        OleSetClipboard(dataobject);
        IDataObject_Release(dataobject);
    }
}

static HRESULT get_data_format(IDataObject *data, UINT cf, STGMEDIUM *medium)
{
    FORMATETC format;

    InitFormatEtc(format, cf, TYMED_HGLOBAL);
    return IDataObject_GetData(data, &format, medium);
}

static WCHAR *build_source_paths(ITEMIDLIST *root_pidl, ITEMIDLIST **pidls, unsigned int count)
{
    WCHAR root_path[MAX_PATH], pidl_path[MAX_PATH];
    size_t size = 1, pos = 0, root_len;
    WCHAR *paths;

    if (!SHGetPathFromIDListW(root_pidl, root_path))
    {
        ERR("Failed to get source root path.\n");
        return NULL;
    }
    root_len = wcslen(root_path);

    for (unsigned int i = 0; i < count; ++i)
    {
        if (!_ILIsValue(pidls[i]) && !_ILIsFolder(pidls[i]))
            ERR("Unexpected child pidl type.\n");

        _ILSimpleGetTextW(pidls[i], pidl_path, ARRAY_SIZE(pidl_path));
        size += root_len + 1 + wcslen(pidl_path) + 1;
    }

    paths = malloc(size * sizeof(WCHAR));

    for (unsigned int i = 0; i < count; ++i)
    {
        if (!_ILIsValue(pidls[i]) && !_ILIsFolder(pidls[i]))
            ERR("Unexpected child pidl type.\n");

        memcpy(paths + pos, root_path, root_len * sizeof(WCHAR));
        pos += root_len;
        paths[pos++] = '\\';
        _ILSimpleGetTextW(pidls[i], paths + pos, size - pos);
        pos += wcslen(paths + pos) + 1;
    }
    paths[pos++] = 0;

    return paths;
}

static HRESULT do_paste(ContextMenu *menu, HWND hwnd)
{
    IPersistFolder2 *dst_persist;
    const DWORD *drop_effect;
    IShellFolder *dst_folder;
    WCHAR dst_path[MAX_PATH];
    SHFILEOPSTRUCTW op = {0};
    ITEMIDLIST *dst_pidl;
    IDataObject *data;
    HRESULT hr;
    STGMEDIUM medium;
    int ret;

    if (menu->cidl)
    {
        if (FAILED(hr = IShellFolder_BindToObject(menu->parent, menu->apidl[0],
                NULL, &IID_IShellFolder, (void **)&dst_folder)))
        {
            WARN("Failed to get destination folder, hr %#lx.\n", hr);
            return hr;
        }
    }
    else
    {
        dst_folder = menu->parent;
        IShellFolder_AddRef(dst_folder);
    }

    if (FAILED(hr = IShellFolder_QueryInterface(dst_folder, &IID_IPersistFolder2, (void **)&dst_persist)))
    {
        WARN("Failed to get IPersistFolder2, hr %#lx.\n", hr);
        return hr;
    }

    hr = IPersistFolder2_GetCurFolder(dst_persist, &dst_pidl);
    IPersistFolder2_Release(dst_persist);
    if (FAILED(hr))
    {
        ERR("Failed to get dst folder pidl, hr %#lx.\n", hr);
        return hr;
    }

    if (!SHGetPathFromIDListW(dst_pidl, dst_path))
    {
        ERR("Failed to get path, hr %#lx.\n", hr);
        ILFree(dst_pidl);
        return E_FAIL;
    }
    ILFree(dst_pidl);

    op.hwnd = hwnd;
    op.pTo = dst_path;
    op.fFlags = FOF_ALLOWUNDO;

    if (FAILED(hr = OleGetClipboard(&data)))
        return hr;

    if (FAILED(hr = get_data_format(data, RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECTW), &medium)))
    {
        ERR("Failed to get drop effect.\n");
        IDataObject_Release(data);
        return hr;
    }
    drop_effect = GlobalLock(medium.hGlobal);
    if (*drop_effect & DROPEFFECT_COPY)
        op.wFunc = FO_COPY;
    else if (*drop_effect & DROPEFFECT_MOVE)
        op.wFunc = FO_MOVE;
    else
        FIXME("Unhandled drop effect %#lx.\n", *drop_effect);
    GlobalUnlock(medium.hGlobal);

    if (SUCCEEDED(get_data_format(data, RegisterClipboardFormatW(CFSTR_SHELLIDLISTW), &medium)))
    {
        const CIDA *cida = GlobalLock(medium.hGlobal);
        ITEMIDLIST **pidls, *root_pidl;
        WCHAR *src_paths;

        pidls = _ILCopyCidaToaPidl(&root_pidl, cida);

        if ((src_paths = build_source_paths(root_pidl, pidls, cida->cidl)))
        {
            op.pFrom = src_paths;
            if ((ret = SHFileOperationW(&op)))
            {
                WARN("Failed to copy, ret %d.\n", ret);
                hr = E_FAIL;
            }
        }

        free(src_paths);
        _ILFreeaPidl(pidls, cida->cidl);
        ILFree(root_pidl);

        GlobalUnlock(medium.hGlobal);
        ReleaseStgMedium(&medium);
    }
    else if (SUCCEEDED(get_data_format(data, CF_HDROP, &medium)))
    {
        const DROPFILES *dropfiles = GlobalLock(medium.hGlobal);

        op.pFrom = (const WCHAR *)((const char *)dropfiles + dropfiles->pFiles);
        if ((ret = SHFileOperationW(&op)))
        {
            WARN("Failed to copy, ret %d.\n", ret);
            hr = E_FAIL;
        }

        GlobalUnlock(medium.hGlobal);
        ReleaseStgMedium(&medium);
    }
    else
    {
        ERR("Cannot paste any clipboard formats.\n");
        hr = E_FAIL;
    }

    IDataObject_Release(data);
    return hr;
}

/**************************************************************************
 * Properties_AddPropSheetCallback
 *
 * Used by DoOpenProperties through SHCreatePropSheetExtArrayEx to add
 * propertysheet pages from shell extensions.
 */
static BOOL CALLBACK Properties_AddPropSheetCallback(HPROPSHEETPAGE hpage, LPARAM lparam)
{
	LPPROPSHEETHEADERW psh = (LPPROPSHEETHEADERW) lparam;
	psh->phpage[psh->nPages++] = hpage;

	return TRUE;
}

static BOOL format_date(FILETIME *time, WCHAR *buffer, DWORD size)
{
    FILETIME ft;
    SYSTEMTIME st;
    int ret;

    if (!FileTimeToLocalFileTime(time, &ft))
        return FALSE;

    if (!FileTimeToSystemTime(&ft, &st))
        return FALSE;

    ret = GetDateFormatW(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, NULL, buffer, size);
    if (ret)
    {
        buffer[ret - 1] = ' ';
        ret = GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &st, NULL, buffer + ret , size - ret);
    }
    return ret != 0;
}

static BOOL get_program_description(WCHAR *path, WCHAR *buffer, DWORD size)
{
    WCHAR fileDescW[41], *desc;
    DWORD versize, *lang;
    UINT dlen, llen, i;
    BOOL ret = FALSE;
    PVOID data;

    versize = GetFileVersionInfoSizeW(path, NULL);
    if (!versize) return FALSE;

    data = malloc(versize);
    if (!data) return FALSE;

    if (!GetFileVersionInfoW(path, 0, versize, data))
        goto out;

    if (!VerQueryValueW(data, L"\\VarFileInfo\\Translation", (LPVOID *)&lang, &llen))
        goto out;

    for (i = 0; i < llen / sizeof(DWORD); i++)
    {
        swprintf(fileDescW, ARRAY_SIZE(fileDescW), L"\\StringFileInfo\\%04x%04x\\FileDescription",
                 LOWORD(lang[i]), HIWORD(lang[i]));
        if (VerQueryValueW(data, fileDescW, (LPVOID *)&desc, &dlen))
        {
            if (dlen > size - 1) dlen = size - 1;
            memcpy(buffer, desc, dlen * sizeof(WCHAR));
            buffer[dlen] = 0;
            ret = TRUE;
            break;
        }
    }

out:
    free(data);
    return ret;
}

struct file_properties_info
{
    WCHAR path[MAX_PATH];
    WCHAR dir[MAX_PATH];
    WCHAR *filename;
    DWORD attrib;
};

static void init_file_properties_dlg(HWND hwndDlg, struct file_properties_info *props)
{
    WCHAR buffer[MAX_PATH], buffer2[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA exinfo;
    SHFILEINFOW shinfo;

    SetDlgItemTextW(hwndDlg, IDC_FPROP_PATH, props->filename);
    SetDlgItemTextW(hwndDlg, IDC_FPROP_LOCATION, props->dir);

    if (SHGetFileInfoW(props->path, 0, &shinfo, sizeof(shinfo), SHGFI_TYPENAME|SHGFI_ICON))
    {
        if (shinfo.hIcon)
        {
            SendDlgItemMessageW(hwndDlg, IDC_FPROP_ICON, STM_SETICON, (WPARAM)shinfo.hIcon, 0);
            DestroyIcon(shinfo.hIcon);
        }
        if (shinfo.szTypeName[0])
            SetDlgItemTextW(hwndDlg, IDC_FPROP_TYPE, shinfo.szTypeName);
    }

    if (!GetFileAttributesExW(props->path, GetFileExInfoStandard, &exinfo))
        return;

    if (format_date(&exinfo.ftCreationTime, buffer, ARRAY_SIZE(buffer)))
        SetDlgItemTextW(hwndDlg, IDC_FPROP_CREATED, buffer);

    if (exinfo.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
        SendDlgItemMessageW(hwndDlg, IDC_FPROP_READONLY, BM_SETCHECK, BST_CHECKED, 0);
    if (exinfo.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)
        SendDlgItemMessageW(hwndDlg, IDC_FPROP_HIDDEN, BM_SETCHECK, BST_CHECKED, 0);
    if (exinfo.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE)
        SendDlgItemMessageW(hwndDlg, IDC_FPROP_ARCHIVE, BM_SETCHECK, BST_CHECKED, 0);

    if (exinfo.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
    {
        SetDlgItemTextW(hwndDlg, IDC_FPROP_SIZE, L"(unknown)");
        /* TODO: Implement counting for directories */
        return;
    }

    /* Information about files only */
    StrFormatByteSizeW(((LONGLONG)exinfo.nFileSizeHigh << 32) | exinfo.nFileSizeLow,
                       buffer, ARRAY_SIZE(buffer));
    SetDlgItemTextW(hwndDlg, IDC_FPROP_SIZE, buffer);

    if (format_date(&exinfo.ftLastWriteTime, buffer, ARRAY_SIZE(buffer)))
        SetDlgItemTextW(hwndDlg, IDC_FPROP_MODIFIED, buffer);
    if (format_date(&exinfo.ftLastAccessTime, buffer, ARRAY_SIZE(buffer)))
        SetDlgItemTextW(hwndDlg, IDC_FPROP_ACCESSED, buffer);

    if (FindExecutableW(props->path, NULL, buffer) <= (HINSTANCE)32)
        return;

    /* Information about executables */
    if (SHGetFileInfoW(buffer, 0, &shinfo, sizeof(shinfo), SHGFI_ICON | SHGFI_SMALLICON) && shinfo.hIcon)
        SendDlgItemMessageW(hwndDlg, IDC_FPROP_PROG_ICON, STM_SETICON, (WPARAM)shinfo.hIcon, 0);

    if (get_program_description(buffer, buffer2, ARRAY_SIZE(buffer2)))
        SetDlgItemTextW(hwndDlg, IDC_FPROP_PROG_NAME, buffer2);
    else
    {
        WCHAR *p = wcsrchr(buffer, '\\');
        SetDlgItemTextW(hwndDlg, IDC_FPROP_PROG_NAME, p ? ++p : buffer);
    }
}

static INT_PTR CALLBACK file_properties_proc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    switch (uMsg)
    {
        case WM_INITDIALOG:
        {
            LPPROPSHEETPAGEW page = (LPPROPSHEETPAGEW)lParam;
            SetWindowLongPtrW(hwndDlg, DWLP_USER, (LONG_PTR)page->lParam);
            init_file_properties_dlg(hwndDlg, (struct file_properties_info *)page->lParam);
            break;
        }

        case WM_COMMAND:
            if (LOWORD(wParam) == IDC_FPROP_PROG_CHANGE)
            {
                /* TODO: Implement file association dialog */
                MessageBoxA(hwndDlg, "Not implemented yet.", "Error", MB_OK | MB_ICONEXCLAMATION);
            }
            else if (LOWORD(wParam) == IDC_FPROP_READONLY ||
                     LOWORD(wParam) == IDC_FPROP_HIDDEN ||
                     LOWORD(wParam) == IDC_FPROP_ARCHIVE)
            {
                SendMessageW(GetParent(hwndDlg), PSM_CHANGED, (WPARAM)hwndDlg, 0);
            }
            else if (LOWORD(wParam) == IDC_FPROP_PATH && HIWORD(wParam) == EN_CHANGE)
            {
                SendMessageW(GetParent(hwndDlg), PSM_CHANGED, (WPARAM)hwndDlg, 0);
            }
            break;

        case WM_NOTIFY:
            {
                LPPSHNOTIFY notify = (LPPSHNOTIFY)lParam;
                if (notify->hdr.code == PSN_APPLY)
                {
                    struct file_properties_info *props = (struct file_properties_info *)GetWindowLongPtrW(hwndDlg, DWLP_USER);
                    WCHAR newname[MAX_PATH], newpath[MAX_PATH];
                    DWORD attributes;

                    attributes = GetFileAttributesW(props->path);
                    if (attributes != INVALID_FILE_ATTRIBUTES)
                    {
                        attributes &= ~(FILE_ATTRIBUTE_READONLY|FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_ARCHIVE);

                        if (SendDlgItemMessageW(hwndDlg, IDC_FPROP_READONLY, BM_GETCHECK, 0, 0) == BST_CHECKED)
                            attributes |= FILE_ATTRIBUTE_READONLY;
                        if (SendDlgItemMessageW(hwndDlg, IDC_FPROP_HIDDEN, BM_GETCHECK, 0, 0) == BST_CHECKED)
                            attributes |= FILE_ATTRIBUTE_HIDDEN;
                        if (SendDlgItemMessageW(hwndDlg, IDC_FPROP_ARCHIVE, BM_GETCHECK, 0, 0) == BST_CHECKED)
                            attributes |= FILE_ATTRIBUTE_ARCHIVE;

                        if (!SetFileAttributesW(props->path, attributes))
                            ERR("failed to update file attributes of %s\n", debugstr_w(props->path));
                    }

                    /* Update filename if it was changed */
                    if (GetDlgItemTextW(hwndDlg, IDC_FPROP_PATH, newname, ARRAY_SIZE(newname)) &&
                        wcscmp(props->filename, newname) &&
                        lstrlenW(props->dir) + lstrlenW(newname) + 2 < ARRAY_SIZE(newpath))
                    {
                        lstrcpyW(newpath, props->dir);
                        lstrcatW(newpath, L"\\");
                        lstrcatW(newpath, newname);

                        if (!MoveFileW(props->path, newpath))
                            ERR("failed to move file %s to %s\n", debugstr_w(props->path), debugstr_w(newpath));
                        else
                        {
                            WCHAR *p;
                            lstrcpyW(props->path, newpath);
                            lstrcpyW(props->dir, newpath);
                            if ((p = wcsrchr(props->dir, '\\')))
                            {
                                *p = 0;
                                props->filename = p + 1;
                            }
                            else
                                props->filename = props->dir;
                            SetDlgItemTextW(hwndDlg, IDC_FPROP_LOCATION, props->dir);
                        }
                    }

                    return TRUE;
                }
            }
            break;

        default:
            break;
    }
    return FALSE;
}

static UINT CALLBACK file_properties_callback(HWND hwnd, UINT uMsg, LPPROPSHEETPAGEW page)
{
    struct file_properties_info *props = (struct file_properties_info *)page->lParam;
    if (uMsg == PSPCB_RELEASE)
    {
        free(props);
    }
    return 1;
}

static void init_file_properties_pages(IDataObject *dataobject, LPFNADDPROPSHEETPAGE lpfnAddPage, LPARAM lParam)
{
    struct file_properties_info *props;
    HPROPSHEETPAGE general_page;
    PROPSHEETPAGEW propsheet;
    FORMATETC format;
    STGMEDIUM stgm;
    HRESULT hr;
    WCHAR *p;

    props = malloc(sizeof(*props));
    if (!props) return;

    format.cfFormat = CF_HDROP;
    format.ptd      = NULL;
    format.dwAspect = DVASPECT_CONTENT;
    format.lindex   = -1;
    format.tymed    = TYMED_HGLOBAL;

    hr = IDataObject_GetData(dataobject, &format, &stgm);
    if (FAILED(hr)) goto error;

    if (!DragQueryFileW((HDROP)stgm.hGlobal, 0, props->path, ARRAY_SIZE(props->path)))
    {
        ReleaseStgMedium(&stgm);
        goto error;
    }

    ReleaseStgMedium(&stgm);

    props->attrib = GetFileAttributesW(props->path);
    if (props->attrib == INVALID_FILE_ATTRIBUTES)
        goto error;

    lstrcpyW(props->dir, props->path);
    if ((p = wcsrchr(props->dir, '\\')))
    {
        *p = 0;
        props->filename = p + 1;
    }
    else
        props->filename = props->dir;

    memset(&propsheet, 0, sizeof(propsheet));
    propsheet.dwSize        = sizeof(propsheet);
    propsheet.dwFlags       = PSP_DEFAULT | PSP_USECALLBACK;
    propsheet.hInstance     = shell32_hInstance;
    if (props->attrib & FILE_ATTRIBUTE_DIRECTORY)
        propsheet.pszTemplate = (LPWSTR)MAKEINTRESOURCE(IDD_FOLDER_PROPERTIES);
    else
        propsheet.pszTemplate = (LPWSTR)MAKEINTRESOURCE(IDD_FILE_PROPERTIES);
    propsheet.pfnDlgProc    = file_properties_proc;
    propsheet.pfnCallback   = file_properties_callback;
    propsheet.lParam        = (LPARAM)props;

    general_page = CreatePropertySheetPageW(&propsheet);
    if (general_page)
        lpfnAddPage(general_page, lParam);
    return;

error:
    free(props);
}

static void get_filetype(LPCITEMIDLIST pidl, WCHAR filetype[MAX_PATH])
{
    if (_ILIsValue(pidl))
    {
        char ext[64], filetypeA[66] = {0};

        if (_ILGetExtension(pidl, ext, 64))
        {
            /* MyOS: the buffer stayed as it was for an unknown extension: the type of the file asked for before */
            if (!HCR_MapTypeToValueA(ext, filetypeA, 64, TRUE) || !filetypeA[0])
            {
                filetypeA[0] = '.';
                strcpy(filetypeA + (ext[0] == '.' ? 0 : 1), ext);
            }
            MultiByteToWideChar(CP_ACP, 0, filetypeA, -1, filetype, MAX_PATH);
        }
        else
        {
            filetype[0] = 0;
        }
    }
    else if (_ILIsFolder(pidl) || _ILIsDrive(pidl))
    {
        wcscpy(filetype, L"Folder");
    }
    else if (_ILIsSpecialFolder(pidl))
    {
        GUID *guid = _ILGetGUIDPointer(pidl);

        wcscpy(filetype, L"CLSID\\");
        StringFromGUID2(guid, &filetype[6], MAX_PATH - 6);
    }
    else
    {
        FIXME("Unknown pidl type.\n");
        filetype[0] = 0;
    }
}

#define MAX_PROP_PAGES 99

static void DoOpenProperties(ContextMenu *This, HWND hwnd)
{
	LPSHELLFOLDER lpDesktopSF;
	LPSHELLFOLDER lpSF;
	LPDATAOBJECT lpDo;
	WCHAR wszFiletype[MAX_PATH];
	WCHAR wszFilename[MAX_PATH];
	PROPSHEETHEADERW psh;
	HPROPSHEETPAGE hpages[MAX_PROP_PAGES];
	HPSXA hpsxa;
	UINT ret;

	TRACE("(%p)->(wnd=%p)\n", This, hwnd);

	ZeroMemory(&psh, sizeof(PROPSHEETHEADERW));
	psh.dwSize = sizeof (PROPSHEETHEADERW);
	psh.hwndParent = hwnd;
	psh.dwFlags = PSH_PROPTITLE;
	psh.nPages = 0;
	psh.phpage = hpages;
	psh.nStartPage = 0;

	_ILSimpleGetTextW(This->apidl[0], (LPVOID)wszFilename, MAX_PATH);
	psh.pszCaption = (LPCWSTR)wszFilename;

    get_filetype(This->apidl[0], wszFiletype);

	/* Get a suitable DataObject for accessing the files */
	SHGetDesktopFolder(&lpDesktopSF);
	if (_ILIsPidlSimple(This->pidl))
	{
	    ret = IShellFolder_GetUIObjectOf(lpDesktopSF, hwnd, This->cidl, (LPCITEMIDLIST*)This->apidl,
					     &IID_IDataObject, NULL, (LPVOID *)&lpDo);
	    IShellFolder_Release(lpDesktopSF);
	}
	else
	{
	    IShellFolder_BindToObject(lpDesktopSF, This->pidl, NULL, &IID_IShellFolder, (LPVOID*) &lpSF);
	    ret = IShellFolder_GetUIObjectOf(lpSF, hwnd, This->cidl, (LPCITEMIDLIST*)This->apidl,
					     &IID_IDataObject, NULL, (LPVOID *)&lpDo);
	    IShellFolder_Release(lpSF);
	    IShellFolder_Release(lpDesktopSF);
	}

	if (SUCCEEDED(ret))
	{
            init_file_properties_pages(lpDo, Properties_AddPropSheetCallback, (LPARAM)&psh);

	    hpsxa = SHCreatePropSheetExtArrayEx(HKEY_CLASSES_ROOT, wszFiletype, MAX_PROP_PAGES - psh.nPages, lpDo);
	    if (hpsxa != NULL)
	    {
		SHAddFromPropSheetExtArray(hpsxa, Properties_AddPropSheetCallback, (LPARAM)&psh);
		SHDestroyPropSheetExtArray(hpsxa);
	    }
	    hpsxa = SHCreatePropSheetExtArrayEx(HKEY_CLASSES_ROOT, L"*", MAX_PROP_PAGES - psh.nPages, lpDo);
	    if (hpsxa != NULL)
	    {
		SHAddFromPropSheetExtArray(hpsxa, Properties_AddPropSheetCallback, (LPARAM)&psh);
		SHDestroyPropSheetExtArray(hpsxa);
	    }
	    IDataObject_Release(lpDo);
	}

	if (psh.nPages)
	    PropertySheetW(&psh);
	else
	    FIXME("No property pages found.\n");
}

static HRESULT WINAPI ItemMenu_InvokeCommand(
	IContextMenu3 *iface,
	LPCMINVOKECOMMANDINFO lpcmi)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);

    TRACE("(%p)->(invcom=%p verb=%p wnd=%p)\n",This,lpcmi,lpcmi->lpVerb, lpcmi->hwnd);

    if (IS_INTRESOURCE(lpcmi->lpVerb) && LOWORD(lpcmi->lpVerb) > FCIDM_SHVIEWLAST)
    {
        TRACE("Invalid Verb %x\n", LOWORD(lpcmi->lpVerb));
        return E_INVALIDARG;
    }

    if (IS_INTRESOURCE(lpcmi->lpVerb))
    {
        unsigned int id = LOWORD(lpcmi->lpVerb);
        struct extension *ext;

        if (id >= VERB_ID_OFFSET && id - VERB_ID_OFFSET < This->verb_count)
        {
            execute_verb(This, lpcmi->hwnd, &This->verbs[id - VERB_ID_OFFSET]);
            return S_OK;
        }
        if ((ext = extension_for_id(This, id))) return invoke_extension(ext, lpcmi, id);

        switch (id + FCIDM_BASE)
        {
        case FCIDM_SHVIEW_RENAME:
        {
            IShellBrowser *browser;

            /* get the active IShellView */
            browser = (IShellBrowser*)SendMessageA(lpcmi->hwnd, CWM_GETISHELLBROWSER, 0, 0);
            if (browser)
            {
                IShellView *view;

                if(SUCCEEDED(IShellBrowser_QueryActiveShellView(browser, &view)))
                {
                    TRACE("(shellview=%p)\n", view);
                    IShellView_SelectItem(view, This->apidl[0],
                         SVSI_DESELECTOTHERS|SVSI_EDIT|SVSI_ENSUREVISIBLE|SVSI_FOCUSED|SVSI_SELECT);
                    IShellView_Release(view);
                }
            }
            break;
        }
        case FCIDM_SHVIEW_DELETE:
            TRACE("Verb FCIDM_SHVIEW_DELETE\n");
            DoDelete(This);
            break;
        case FCIDM_SHVIEW_COPY:
            TRACE("Verb FCIDM_SHVIEW_COPY\n");
            do_copy(This, lpcmi->hwnd, DROPEFFECT_COPY | DROPEFFECT_LINK);
            break;
        case FCIDM_SHVIEW_CUT:
            TRACE("Verb FCIDM_SHVIEW_CUT\n");
            do_copy(This, lpcmi->hwnd, DROPEFFECT_MOVE);
            break;
        case FCIDM_SHVIEW_INSERT:
            do_paste(This, lpcmi->hwnd);
            break;
        case FCIDM_SHVIEW_PROPERTIES:
            TRACE("Verb FCIDM_SHVIEW_PROPERTIES\n");
            DoOpenProperties(This, lpcmi->hwnd);
            break;
        default:
            FIXME("Unhandled verb %#x.\n", id);
            return E_INVALIDARG;
        }
    }
    else
    {
        TRACE("Verb is %s\n",debugstr_a(lpcmi->lpVerb));
        if (strcmp(lpcmi->lpVerb,"delete")==0)
            DoDelete(This);
        else if (strcmp(lpcmi->lpVerb,"copy")==0)
            do_copy(This, lpcmi->hwnd, DROPEFFECT_COPY | DROPEFFECT_LINK);
        else if (strcmp(lpcmi->lpVerb,"cut")==0)
            do_copy(This, lpcmi->hwnd, DROPEFFECT_MOVE);
        else if (!strcmp(lpcmi->lpVerb, "paste"))
            do_paste(This, lpcmi->hwnd);
        else if (strcmp(lpcmi->lpVerb,"properties")==0)
            DoOpenProperties(This, lpcmi->hwnd);
        else {
            /* MyOS: a verb by its name: the type's and the ones of programs, then the extensions are asked */
            struct verb *verb = verb_by_name(This, lpcmi->lpVerb);

            if (verb)
            {
                execute_verb(This, lpcmi->hwnd, verb);
                return S_OK;
            }
            for (unsigned int i = 0; i < This->ext_count; ++i)
                if (SUCCEEDED(IContextMenu_InvokeCommand(This->exts[i].menu, lpcmi))) return S_OK;
            FIXME("Unhandled string verb %s\n",debugstr_a(lpcmi->lpVerb));
            return E_FAIL;
        }
    }
    return S_OK;
}

static HRESULT WINAPI ItemMenu_GetCommandString(IContextMenu3 *iface, UINT_PTR cmdid, UINT flags,
    UINT *reserved, LPSTR name, UINT maxlen)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    const WCHAR *cmdW = NULL;
    HRESULT hr = S_OK;

    TRACE("(%p)->(%Ix, %#x, %p, %p, %u)\n", This, cmdid, flags, reserved, name, maxlen);

    if (!(cmdid >> 16) && extension_for_id(This, cmdid))
        return extension_command_string(extension_for_id(This, cmdid), cmdid, flags, reserved, name, maxlen);

    switch (flags)
    {
    case GCS_HELPTEXTA:
    case GCS_HELPTEXTW:
        hr = E_NOTIMPL;
        break;

    case GCS_VERBA:
    case GCS_VERBW:
        switch (cmdid + FCIDM_BASE)
        {
        case FCIDM_SHVIEW_CUT:
            cmdW = L"cut";
            break;
        case FCIDM_SHVIEW_COPY:
            cmdW = L"copy";
            break;
        case FCIDM_SHVIEW_CREATELINK:
            cmdW = L"link";
            break;
        case FCIDM_SHVIEW_DELETE:
            cmdW = L"delete";
            break;
        case FCIDM_SHVIEW_INSERT:
            cmdW = L"paste";
            break;
        case FCIDM_SHVIEW_PROPERTIES:
            cmdW = L"properties";
            break;
        case FCIDM_SHVIEW_RENAME:
            cmdW = L"rename";
            break;
        }

        if (cmdid >= VERB_ID_OFFSET && cmdid - VERB_ID_OFFSET < This->verb_count)
            cmdW = This->verbs[cmdid - VERB_ID_OFFSET].verb;

        if (!cmdW)
        {
            hr = E_INVALIDARG;
            break;
        }

        if (flags == GCS_VERBA)
            WideCharToMultiByte(CP_ACP, 0, cmdW, -1, name, maxlen, NULL, NULL);
        else
            lstrcpynW((WCHAR *)name, cmdW, maxlen);

        TRACE("name %s\n", flags == GCS_VERBA ? debugstr_a(name) : debugstr_w((WCHAR *)name));
        break;

    case GCS_VALIDATEA:
    case GCS_VALIDATEW:
        break;
    }

    return hr;
}

/**************************************************************************
* NOTES
*  should be only in IContextMenu2 and IContextMenu3
*  is nevertheless called from word95
*/
static HRESULT WINAPI ContextMenu_HandleMenuMsg(IContextMenu3 *iface, UINT msg,
    WPARAM wParam, LPARAM lParam)
{
    return IContextMenu3_HandleMenuMsg2(iface, msg, wParam, lParam, NULL);
}

static HRESULT WINAPI ContextMenu_HandleMenuMsg2(IContextMenu3 *iface, UINT msg,
    WPARAM wParam, LPARAM lParam, LRESULT *result)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    struct extension *ext = NULL;
    HMENU popup = NULL;
    LRESULT dummy = 0;
    HRESULT hr = E_NOTIMPL;

    TRACE("(%p)->(0x%x 0x%Ix 0x%Ix %p)\n", This, msg, wParam, lParam, result);

    /* MyOS: what belongs to an extension's entries is its business */
    switch (msg)
    {
    case WM_INITMENUPOPUP: popup = (HMENU)wParam; break;
    case WM_MENUCHAR:      popup = (HMENU)lParam; break;
    case WM_DRAWITEM:      ext = extension_for_id(This, ((DRAWITEMSTRUCT *)lParam)->itemID - This->id_first); break;
    case WM_MEASUREITEM:   ext = extension_for_id(This, ((MEASUREITEMSTRUCT *)lParam)->itemID - This->id_first); break;
    }
    for (unsigned int i = 0; popup && i < This->popup_count; ++i)
        if (This->popups[i].menu == popup) ext = &This->exts[This->popups[i].ext];
    if (!ext) return E_NOTIMPL;
    if (ext->menu3) hr = IContextMenu3_HandleMenuMsg2(ext->menu3, msg, wParam, lParam, result ? result : &dummy);
    else if (ext->menu2) hr = IContextMenu2_HandleMenuMsg(ext->menu2, msg, wParam, lParam);
    if (msg == WM_INITMENUPOPUP) note_popups(This, popup, 0, GetMenuItemCount(popup), ext - This->exts);
    return hr;
}

static const IContextMenu3Vtbl ItemContextMenuVtbl =
{
    ContextMenu_QueryInterface,
    ContextMenu_AddRef,
    ContextMenu_Release,
    ItemMenu_QueryContextMenu,
    ItemMenu_InvokeCommand,
    ItemMenu_GetCommandString,
    ContextMenu_HandleMenuMsg,
    ContextMenu_HandleMenuMsg2
};

static HRESULT WINAPI ShellExtInit_QueryInterface(IShellExtInit *iface, REFIID riid, void **obj)
{
    ContextMenu *This = impl_from_IShellExtInit(iface);
    return IContextMenu3_QueryInterface(&This->IContextMenu3_iface, riid, obj);
}

static ULONG WINAPI ShellExtInit_AddRef(IShellExtInit *iface)
{
    ContextMenu *This = impl_from_IShellExtInit(iface);
    return IContextMenu3_AddRef(&This->IContextMenu3_iface);
}

static ULONG WINAPI ShellExtInit_Release(IShellExtInit *iface)
{
    ContextMenu *This = impl_from_IShellExtInit(iface);
    return IContextMenu3_Release(&This->IContextMenu3_iface);
}

static HRESULT WINAPI ShellExtInit_Initialize(IShellExtInit *iface, LPCITEMIDLIST folder,
    IDataObject *dataobj, HKEY progidkey)
{
    ContextMenu *This = impl_from_IShellExtInit(iface);

    FIXME("(%p)->(%p %p %p): stub\n", This, folder, dataobj, progidkey);

    return E_NOTIMPL;
}

static const IShellExtInitVtbl ShellExtInitVtbl =
{
    ShellExtInit_QueryInterface,
    ShellExtInit_AddRef,
    ShellExtInit_Release,
    ShellExtInit_Initialize
};

static HRESULT WINAPI ObjectWithSite_QueryInterface(IObjectWithSite *iface, REFIID riid, void **obj)
{
    ContextMenu *This = impl_from_IObjectWithSite(iface);
    return IContextMenu3_QueryInterface(&This->IContextMenu3_iface, riid, obj);
}

static ULONG WINAPI ObjectWithSite_AddRef(IObjectWithSite *iface)
{
    ContextMenu *This = impl_from_IObjectWithSite(iface);
    return IContextMenu3_AddRef(&This->IContextMenu3_iface);
}

static ULONG WINAPI ObjectWithSite_Release(IObjectWithSite *iface)
{
    ContextMenu *This = impl_from_IObjectWithSite(iface);
    return IContextMenu3_Release(&This->IContextMenu3_iface);
}

static HRESULT WINAPI ObjectWithSite_SetSite(IObjectWithSite *iface, IUnknown *site)
{
    ContextMenu *This = impl_from_IObjectWithSite(iface);

    FIXME("(%p)->(%p): stub\n", This, site);

    return E_NOTIMPL;
}

static HRESULT WINAPI ObjectWithSite_GetSite(IObjectWithSite *iface, REFIID riid, void **site)
{
    ContextMenu *This = impl_from_IObjectWithSite(iface);

    FIXME("(%p)->(%s %p): stub\n", This, debugstr_guid(riid), site);

    return E_NOTIMPL;
}

static const IObjectWithSiteVtbl ObjectWithSiteVtbl =
{
    ObjectWithSite_QueryInterface,
    ObjectWithSite_AddRef,
    ObjectWithSite_Release,
    ObjectWithSite_SetSite,
    ObjectWithSite_GetSite,
};

static WCHAR *get_verb_desc(HKEY key, const WCHAR *verb)
{
    DWORD size = 0;
    DWORD ret;

    static const struct
    {
        const WCHAR *verb;
        unsigned int id;
    }
    builtin_verbs[] =
    {
        {L"explore", IDS_VERB_EXPLORE},
        {L"open", IDS_VERB_OPEN},
        {L"print", IDS_VERB_PRINT},
        {L"runas", IDS_VERB_RUNAS},
    };

    /* MyOS: "MUIVerb" comes before the default value; "@file,-id" = a text out of a file */
    for (unsigned int i = 0; i < 2; ++i)
    {
        WCHAR text[512], loaded[512];

        size = sizeof(text);
        text[0] = 0;
        ret = RegGetValueW(key, verb, i ? NULL : L"MUIVerb", RRF_RT_REG_SZ, NULL, text, &size);
        if (ret || !text[0]) continue;
        if (text[0] == '@')
        {
            if (FAILED(SHLoadIndirectString(text, loaded, ARRAY_SIZE(loaded), NULL)) || !loaded[0]) continue;
            return wcsdup(loaded);
        }
        return wcsdup(text);
    }

    /* Some verbs appear to have builtin descriptions on Windows, which aren't
     * stored in the registry. */

    for (unsigned int i = 0; i < ARRAY_SIZE(builtin_verbs); ++i)
    {
        if (!wcscmp(verb, builtin_verbs[i].verb))
            return shell_get_resource_string(builtin_verbs[i].id);
    }

    return wcsdup(verb);
}

static BOOL verb_value(HKEY shell, const WCHAR *verb, const WCHAR *name, WCHAR *buffer, DWORD count)
{
    DWORD size = count * sizeof(WCHAR);

    if (!buffer) return !RegGetValueW(shell, verb, name, RRF_RT_ANY, NULL, NULL, NULL);
    buffer[0] = 0;
    return !RegGetValueW(shell, verb, name, RRF_RT_REG_SZ, NULL, buffer, &size) && buffer[0];
}

static int add_verb(ContextMenu *menu, WCHAR *desc, const WCHAR *name, const WCHAR *cls, int parent)
{
    struct verb *grown;

    if (!desc || menu->verb_count >= EXT_ID_OFFSET - VERB_ID_OFFSET ||
        !(grown = realloc(menu->verbs, (menu->verb_count + 1) * sizeof(*grown))))
    {
        free(desc);
        return -1;
    }
    menu->verbs = grown;
    grown += menu->verb_count;
    memset(grown, 0, sizeof(*grown));
    grown->desc = desc;
    grown->verb = wcsdup(name);
    grown->cls = cls ? wcsdup(cls) : NULL;
    grown->parent = parent;
    return menu->verb_count++;
}

/* MyOS: the verbs registered under one class.  For the classes that are not the file's own type an entry needs a
 * command line: one that nobody can carry out is worse than none. */
static void add_class_verbs(ContextMenu *menu, const WCHAR *cls, BOOL own_type, int parent, int depth)
{
    WCHAR path[2 * MAX_PATH], name[MAX_PATH], value[MAX_PATH];
    HKEY shell;

    swprintf(path, ARRAY_SIZE(path), L"%s\\shell", cls);
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, path, 0, KEY_READ, &shell)) return;
    for (DWORD i = 0; ; ++i)
    {
        DWORD size = ARRAY_SIZE(name);
        BOOL submenu;
        size_t k;
        int at;

        if (RegEnumKeyExW(shell, i, name, &size, NULL, NULL, NULL, NULL)) break;
        if (verb_value(shell, name, L"LegacyDisable", NULL, 0) ||
            verb_value(shell, name, L"ProgrammaticAccessOnly", NULL, 0)) continue;
        submenu = depth < 3 && (verb_value(shell, name, L"SubCommands", NULL, 0) ||
                                verb_value(shell, name, L"ExtendedSubCommandsKey", NULL, 0));
        swprintf(path, ARRAY_SIZE(path), L"%s\\command", name);
        if (!own_type && !submenu && !verb_value(shell, path, NULL, value, ARRAY_SIZE(value))) continue;
        for (k = 0; k < menu->verb_count; ++k)
            if (menu->verbs[k].parent == parent && !wcsicmp(menu->verbs[k].verb, name)) break;
        if (k < menu->verb_count) continue;                 /* the more special class has it already */
        if ((at = add_verb(menu, get_verb_desc(shell, name), name, own_type ? NULL : cls, parent)) < 0) continue;
        menu->verbs[at].submenu = submenu;
        menu->verbs[at].extended = verb_value(shell, name, L"Extended", NULL, 0);
        if (verb_value(shell, name, L"Icon", value, ARRAY_SIZE(value))) menu->verbs[at].icon = wcsdup(value);
        TRACE("Found verb %s of %s, description %s.\n", debugstr_w(name), debugstr_w(cls), debugstr_w(menu->verbs[at].desc));
        if (!submenu) continue;
        if (verb_value(shell, name, L"ExtendedSubCommandsKey", value, ARRAY_SIZE(value)))
            add_class_verbs(menu, value, FALSE, at, depth + 1);
        else
        {
            swprintf(path, ARRAY_SIZE(path), L"%s\\shell\\%s", cls, name);
            add_class_verbs(menu, path, FALSE, at, depth + 1);
        }
    }
    RegCloseKey(shell);
}

static void add_class(ContextMenu *menu, const WCHAR *prefix, const WCHAR *name)
{
    if (menu->class_count < ARRAY_SIZE(menu->classes))
        swprintf(menu->classes[menu->class_count++], ARRAY_SIZE(menu->classes[0]), L"%s%s", prefix, name);
}

/* MyOS: what programs may have registered entries for, besides the file's own type */
static void build_class_list(ContextMenu *menu)
{
    WCHAR path[MAX_PATH], ext[70], kind[64];
    DWORD size = sizeof(kind);
    LPITEMIDLIST full;
    char first[64];
    BOOL real;

    if (!menu->cidl || !(full = ILCombine(menu->pidl, menu->apidl[0]))) return;
    real = SHGetPathFromIDListW(full, path) && path[0];
    ILFree(full);
    if (!real) return;                                      /* the control panel, a printer ... */

    if (_ILIsValue(menu->apidl[0]))
    {
        if (_ILGetExtension(menu->apidl[0], first, sizeof(first)))
        {
            ext[0] = '.';
            MultiByteToWideChar(CP_ACP, 0, first, -1, ext + 1, ARRAY_SIZE(ext) - 1);
            add_class(menu, L"SystemFileAssociations\\", ext);
            if (!RegGetValueW(HKEY_CLASSES_ROOT, ext, L"PerceivedType", RRF_RT_REG_SZ, NULL, kind, &size) && kind[0])
                add_class(menu, L"SystemFileAssociations\\", kind);
        }
        add_class(menu, L"*", L"");
    }
    else add_class(menu, _ILIsDrive(menu->apidl[0]) ? L"Drive" : L"Directory", L"");
    add_class(menu, L"AllFilesystemObjects", L"");
}

static void build_verb_list(ContextMenu *menu)
{
    if (!menu->cidl)
        return;

    get_filetype(menu->apidl[0], menu->filetype);

    for (unsigned int i = 1; i < menu->cidl; ++i)
    {
        WCHAR other_filetype[MAX_PATH];

        get_filetype(menu->apidl[i], other_filetype);
        if (wcscmp(menu->filetype, other_filetype)) menu->mixed = TRUE;
    }

    if (menu->filetype[0]) add_class_verbs(menu, menu->filetype, TRUE, -1, 0);

    /* MyOS: documents.  A file of a type nothing is registered for has no verbs at all, and a
     * file manager that opens files with "the default item of the context menu" (Open
     * Salamander) then did nothing.  Windows offers "Open" for every file (it ends in "Open
     * with"); here it ends in the MyOS program for the type (shlexec.c, myos_open_document). */
    if (!menu->verb_count && menu->cidl == 1 && wcscmp(menu->filetype, L"Folder") && wcsncmp(menu->filetype, L"CLSID\\", 6))
    {
        int at = add_verb(menu, wcsdup(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_GERMAN ? L"\u00d6&ffnen" : L"&Open"), L"open", NULL, -1);

        if (at >= 0) menu->verbs[at].plain = TRUE;
    }

    build_class_list(menu);
    for (unsigned int i = 0; i < menu->class_count; ++i) add_class_verbs(menu, menu->classes[i], FALSE, -1, 0);
}

HRESULT ItemMenu_Constructor(IShellFolder *parent, LPCITEMIDLIST pidl, const LPCITEMIDLIST *apidl, UINT cidl,
    REFIID riid, void **pObj)
{
    ContextMenu* This;
    HRESULT hr;

    if (!(This = calloc(1, sizeof(*This))))
        return E_OUTOFMEMORY;

    This->IContextMenu3_iface.lpVtbl = &ItemContextMenuVtbl;
    This->IShellExtInit_iface.lpVtbl = &ShellExtInitVtbl;
    This->IObjectWithSite_iface.lpVtbl = &ObjectWithSiteVtbl;
    This->ref = 1;
    This->parent = parent;
    if (parent) IShellFolder_AddRef(parent);

    This->pidl = ILClone(pidl);
    This->apidl = _ILCopyaPidl(apidl, cidl);
    This->cidl = cidl;

    This->desktop = FALSE;

    build_verb_list(This);

    hr = IContextMenu3_QueryInterface(&This->IContextMenu3_iface, riid, pObj);
    IContextMenu3_Release(&This->IContextMenu3_iface);

    return hr;
}

/* Background menu implementation */
static HRESULT WINAPI BackgroundMenu_QueryContextMenu(
	IContextMenu3 *iface,
	HMENU hMenu,
	UINT indexMenu,
	UINT idCmdFirst,
	UINT idCmdLast,
	UINT uFlags)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    HMENU hMyMenu;
    UINT idMax;
    HRESULT hr;

    TRACE("(%p)->(hmenu=%p indexmenu=%x cmdfirst=%x cmdlast=%x flags=%x )\n",
          This, hMenu, indexMenu, idCmdFirst, idCmdLast, uFlags);

    hMyMenu = LoadMenuA(shell32_hInstance, "MENU_002");
    if (uFlags & CMF_DEFAULTONLY)
    {
        HMENU ourMenu = GetSubMenu(hMyMenu,0);
        UINT oldDef = GetMenuDefaultItem(hMenu,TRUE,GMDI_USEDISABLED);
        UINT newDef = GetMenuDefaultItem(ourMenu,TRUE,GMDI_USEDISABLED);
        if (newDef != oldDef)
            SetMenuDefaultItem(hMenu,newDef,TRUE);
        if (newDef!=0xFFFFFFFF)
            hr =  MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, newDef+1);
        else
            hr =  MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, 0);
    }
    else
    {
        UINT highest;

        if (indexMenu > (UINT)max(GetMenuItemCount(hMenu), 0)) indexMenu = max(GetMenuItemCount(hMenu), 0);
        Shell_MergeMenus (hMenu, GetSubMenu(hMyMenu,0), indexMenu,
                          idCmdFirst - FCIDM_BASE, idCmdLast, MM_SUBMENUSHAVEIDS);
        idMax = max_menu_id(GetSubMenu(hMyMenu, 0), idCmdFirst - FCIDM_BASE, idCmdLast);
        highest = insert_program_entries(This, NULL, hMenu, indexMenu, idCmdFirst, idCmdLast, uFlags, -1);
        idMax = max(idMax, idCmdFirst + highest);
        hr =  MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, idMax-idCmdFirst);
    }
    DestroyMenu(hMyMenu);

    TRACE("(%p)->returning 0x%lx\n",This,hr);
    return hr;
}

static void DoNewFolder(ContextMenu *This, IShellView *view)
{
    ISFHelper *helper;

    IShellFolder_QueryInterface(This->parent, &IID_ISFHelper, (void**)&helper);
    if (helper)
    {
        WCHAR nameW[MAX_PATH];
        LPITEMIDLIST pidl;

        ISFHelper_GetUniqueName(helper, nameW, MAX_PATH);
        ISFHelper_AddFolder(helper, 0, nameW, &pidl);

        if (view)
        {
	    /* if we are in a shellview do labeledit */
	    IShellView_SelectItem(view,
                    pidl,(SVSI_DESELECTOTHERS | SVSI_EDIT | SVSI_ENSUREVISIBLE
                    |SVSI_FOCUSED|SVSI_SELECT));
        }

        SHFree(pidl);
        ISFHelper_Release(helper);
    }
}

static HRESULT WINAPI BackgroundMenu_InvokeCommand(
	IContextMenu3 *iface,
	LPCMINVOKECOMMANDINFO lpcmi)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    IShellBrowser *browser;
    IShellView *view = NULL;
    HWND hWnd = NULL;

    TRACE("(%p)->(invcom=%p verb=%p wnd=%p)\n", This, lpcmi, lpcmi->lpVerb, lpcmi->hwnd);

    /* MyOS: an entry of another program */
    if (!HIWORD(lpcmi->lpVerb))
    {
        unsigned int id = LOWORD(lpcmi->lpVerb);
        struct extension *ext = extension_for_id(This, id);

        if (ext) return invoke_extension(ext, lpcmi, id);
        if (id >= VERB_ID_OFFSET && id - VERB_ID_OFFSET < This->verb_count)
        {
            execute_verb(This, lpcmi->hwnd, &This->verbs[id - VERB_ID_OFFSET]);
            return S_OK;
        }
    }
    else if (verb_by_name(This, lpcmi->lpVerb))
    {
        execute_verb(This, lpcmi->hwnd, verb_by_name(This, lpcmi->lpVerb));
        return S_OK;
    }

    /* get the active IShellView */
    if ((browser = (IShellBrowser*)SendMessageA(lpcmi->hwnd, CWM_GETISHELLBROWSER, 0, 0)))
    {
        if (SUCCEEDED(IShellBrowser_QueryActiveShellView(browser, &view)))
	    IShellView_GetWindow(view, &hWnd);
    }

    if(HIWORD(lpcmi->lpVerb))
    {
        TRACE("%s\n", debugstr_a(lpcmi->lpVerb));

        if (!strcmp(lpcmi->lpVerb, CMDSTR_NEWFOLDERA))
        {
            DoNewFolder(This, view);
        }
        else if (!strcmp(lpcmi->lpVerb, CMDSTR_VIEWLISTA))
        {
            if (hWnd) SendMessageA(hWnd, WM_COMMAND, MAKEWPARAM(FCIDM_SHVIEW_LISTVIEW, 0), 0);
        }
        else if (!strcmp(lpcmi->lpVerb, CMDSTR_VIEWDETAILSA))
        {
	    if (hWnd) SendMessageA(hWnd, WM_COMMAND, MAKEWPARAM(FCIDM_SHVIEW_REPORTVIEW, 0), 0);
        }
        else if (!strcmp(lpcmi->lpVerb, "paste"))
        {
            do_paste(This, lpcmi->hwnd);
        }
        else
        {
            HRESULT hr = E_FAIL;

            for (unsigned int i = 0; i < This->ext_count && FAILED(hr); ++i)
                hr = IContextMenu_InvokeCommand(This->exts[i].menu, lpcmi);
            if (view) IShellView_Release(view);
            if (FAILED(hr)) FIXME("please report: unknown verb %s\n", debugstr_a(lpcmi->lpVerb));
            return hr;
        }
    }
    else
    {
        switch (LOWORD(lpcmi->lpVerb) + FCIDM_BASE)
        {
	    case FCIDM_SHVIEW_REFRESH:
	        if (view) IShellView_Refresh(view);
                break;

            case FCIDM_SHVIEW_NEWFOLDER:
                DoNewFolder(This, view);
                break;

            case FCIDM_SHVIEW_INSERT:
                do_paste(This, lpcmi->hwnd);
                break;

            case FCIDM_SHVIEW_PROPERTIES:
                if (This->desktop) {
		    ShellExecuteA(lpcmi->hwnd, "open", "rundll32.exe shell32.dll,Control_RunDLL desk.cpl", NULL, NULL, SW_SHOWNORMAL);
		} else {
		    FIXME("launch item properties dialog\n");
		}
		break;

            default:
                /* if it's an id just pass it to the parent shv */
                if (hWnd) SendMessageA(hWnd, WM_COMMAND, MAKEWPARAM(LOWORD(lpcmi->lpVerb), 0), 0);
                break;
         }
    }

    if (view)
        IShellView_Release(view);

    return S_OK;
}

static HRESULT WINAPI BackgroundMenu_GetCommandString(
	IContextMenu3 *iface,
	UINT_PTR idCommand,
	UINT uFlags,
	UINT* lpReserved,
	LPSTR lpszName,
	UINT uMaxNameLen)
{
    ContextMenu *This = impl_from_IContextMenu3(iface);
    const WCHAR *cmdW = NULL;
    HRESULT hr = E_FAIL;

    TRACE("(%p)->(idcom=%Ix flags=%x %p name=%p len=%x)\n",This, idCommand, uFlags, lpReserved, lpszName, uMaxNameLen);

    if (!(idCommand >> 16) && extension_for_id(This, idCommand))
        return extension_command_string(extension_for_id(This, idCommand), idCommand, uFlags, lpReserved, lpszName, uMaxNameLen);

    switch (uFlags)
    {
    case GCS_HELPTEXTA:
    case GCS_HELPTEXTW:
        hr = E_NOTIMPL;
        break;

    case GCS_VERBA:
    case GCS_VERBW:
        switch (idCommand + FCIDM_BASE)
        {
        case FCIDM_SHVIEW_INSERT:
            cmdW = L"paste";
            break;
        case FCIDM_SHVIEW_PROPERTIES:
            cmdW = L"properties";
            break;
        }
        if (idCommand >= VERB_ID_OFFSET && idCommand - VERB_ID_OFFSET < This->verb_count)
            cmdW = This->verbs[idCommand - VERB_ID_OFFSET].verb;

        if (!cmdW)
        {
            hr = E_INVALIDARG;
            break;
        }

        if (uFlags == GCS_VERBA)
            WideCharToMultiByte(CP_ACP, 0, cmdW, -1, lpszName, uMaxNameLen, NULL, NULL);
        else
            lstrcpynW((WCHAR *)lpszName, cmdW, uMaxNameLen);
        TRACE("name %s\n", uFlags == GCS_VERBA ? debugstr_a(lpszName) : debugstr_w((WCHAR *)lpszName));
        hr = S_OK;
        break;

    case GCS_VALIDATEA:
    case GCS_VALIDATEW:
        /* test the existence of the menu items, the file dialog enables
           the buttons according to this */
        if (HIWORD(idCommand))
        {
            if (!strcmp((LPSTR)idCommand, CMDSTR_VIEWLISTA) ||
                !strcmp((LPSTR)idCommand, CMDSTR_VIEWDETAILSA) ||
                !strcmp((LPSTR)idCommand, CMDSTR_NEWFOLDERA))
                hr = S_OK;
            else
            {
                FIXME("unknown command string %s\n", uFlags == GCS_VALIDATEA ? debugstr_a((LPSTR)idCommand) : debugstr_w((WCHAR*)idCommand));
                hr = E_FAIL;
            }
        }
        break;
    }
    return hr;
}

static const IContextMenu3Vtbl BackgroundContextMenuVtbl =
{
    ContextMenu_QueryInterface,
    ContextMenu_AddRef,
    ContextMenu_Release,
    BackgroundMenu_QueryContextMenu,
    BackgroundMenu_InvokeCommand,
    BackgroundMenu_GetCommandString,
    ContextMenu_HandleMenuMsg,
    ContextMenu_HandleMenuMsg2
};

HRESULT BackgroundMenu_Constructor(IShellFolder *parent, BOOL desktop, REFIID riid, void **pObj)
{
    ContextMenu *This;
    HRESULT hr;

    if (!(This = calloc(1, sizeof(*This))))
        return E_OUTOFMEMORY;

    This->IContextMenu3_iface.lpVtbl = &BackgroundContextMenuVtbl;
    This->IShellExtInit_iface.lpVtbl = &ShellExtInitVtbl;
    This->IObjectWithSite_iface.lpVtbl = &ObjectWithSiteVtbl;
    This->ref = 1;
    This->parent = parent;

    This->desktop = desktop;
    if (parent) IShellFolder_AddRef(parent);

    /* MyOS: what programs registered for the background of a folder ("Open Git Bash here") */
    if (parent)
    {
        IPersistFolder2 *folder;
        WCHAR path[MAX_PATH];

        if (SUCCEEDED(IShellFolder_QueryInterface(parent, &IID_IPersistFolder2, (void **)&folder)))
        {
            if (FAILED(IPersistFolder2_GetCurFolder(folder, &This->pidl))) This->pidl = NULL;
            IPersistFolder2_Release(folder);
        }
        if (This->pidl && SHGetPathFromIDListW(This->pidl, path) && path[0])
        {
            if (desktop) add_class(This, L"DesktopBackground", L"");
            add_class(This, L"Directory\\Background", L"");
            for (unsigned int i = 0; i < This->class_count; ++i) add_class_verbs(This, This->classes[i], FALSE, -1, 0);
        }
    }

    hr = IContextMenu3_QueryInterface(&This->IContextMenu3_iface, riid, pObj);
    IContextMenu3_Release(&This->IContextMenu3_iface);

    return hr;
}
