/*
 *    "The Internet": the folder whose items are addresses
 *
 *    Copyright 2026 Christian Kassler, CAD-KAS Kassler Computersoftware GbR (written for MyOS)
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
 *
 * An address ("http://...", "mailto:...", a program's own kind) is an item in the shell's
 * name space: SHParseDisplayName() makes the list { The Internet, the address } of it.  Browsers
 * check a link that way before they hand it to a program; without this folder nothing happened
 * at a click.  Measured on Windows 11 with build/apptest/apps/urlpidl.c.
 */

#include <stdarg.h>

#define COBJMACROS

#include "winerror.h"
#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "shlwapi.h"
#include "urlmon.h"

#include "shell32_main.h"
#include "wine/debug.h"
#include "debughlp.h"
#include "pidl.h"
#include "shfldr.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell);

/* An item: its size, PT_IESPECIAL1, 0x80 (= the texts are UTF-16), four zero bytes, the address, its title
 * (empty); what stood behind a '#' follows in a block of its own and is no part of any name. */
#define ITEM_TEXT 6             /* behind mkid.cb */

struct extra
{
    WORD  cb, version;
    DWORD signature;            /* 0xbeef0001 */
    WORD  what;                 /* 2 = the part behind '#' */
    WCHAR text[1];              /* and at the very end the place where the first such block begins */
};

struct internet_folder
{
    IShellFolder2 IShellFolder2_iface;
    IPersistFolder2 IPersistFolder2_iface;
    LONG ref;
    LPITEMIDLIST pidl;
};

static inline struct internet_folder *impl_from_IShellFolder2(IShellFolder2 *iface)
{
    return CONTAINING_RECORD(iface, struct internet_folder, IShellFolder2_iface);
}

static inline struct internet_folder *impl_from_IPersistFolder2(IPersistFolder2 *iface)
{
    return CONTAINING_RECORD(iface, struct internet_folder, IPersistFolder2_iface);
}

/* the address of an item, NULL = it is none */
const WCHAR *Internet_GetUrl(LPCITEMIDLIST pidl)
{
    const WCHAR *text;
    unsigned int i, max;

    if (!pidl || pidl->mkid.cb < sizeof(WORD) + ITEM_TEXT + 2 * sizeof(WCHAR)) return NULL;
    if (pidl->mkid.abID[0] != PT_IESPECIAL1 || !(pidl->mkid.abID[1] & 0x80)) return NULL;
    text = (const WCHAR *)(pidl->mkid.abID + ITEM_TEXT);
    max = (pidl->mkid.cb - sizeof(WORD) - ITEM_TEXT) / sizeof(WCHAR);
    for (i = 0; i < max; i++) if (!text[i]) return text;
    return NULL;
}

/* its kind: "http", "mailto" ... */
BOOL Internet_GetScheme(LPCITEMIDLIST pidl, WCHAR *scheme, unsigned int size)
{
    const WCHAR *url = Internet_GetUrl(pidl), *end = url ? wcschr(url, ':') : NULL;

    if (!end || end - url >= size) return FALSE;
    lstrcpynW(scheme, url, end - url + 1);
    return TRUE;
}

DWORD Internet_GetAttributes(LPCITEMIDLIST pidl)
{
    const WCHAR *url = Internet_GetUrl(pidl);
    PARSEDURLW parts;

    parts.cbSize = sizeof(parts);
    if (!url) return 0;
    if (FAILED(ParseURLW(url, &parts)) || parts.nScheme == URL_SCHEME_UNKNOWN || parts.nScheme == URL_SCHEME_INVALID)
        return SFGAO_BROWSABLE | SFGAO_CANLINK;
    return SFGAO_BROWSABLE | SFGAO_STREAM | SFGAO_CANLINK;
}

static HRESULT create_item(const WCHAR *address, LPITEMIDLIST *ret)
{
    static const DWORD flags = Uri_CREATE_NO_DECODE_EXTRA_INFO | Uri_CREATE_CANONICALIZE | Uri_CREATE_CRACK_UNKNOWN_SCHEMES
                             | Uri_CREATE_PRE_PROCESS_HTML_URI | Uri_CREATE_IE_SETTINGS;
    HRESULT (WINAPI *create_uri)(LPCWSTR, DWORD, DWORD_PTR, IUri **);
    BSTR url = NULL, fragment = NULL;
    unsigned int len, extra = 0, size;
    WCHAR *text = NULL;
    HMODULE urlmon;
    IUri *uri = NULL;
    HRESULT hr;

    *ret = NULL;
    if (!(urlmon = LoadLibraryW(L"urlmon.dll")) || !(create_uri = (void *)GetProcAddress(urlmon, "CreateUri"))) return E_FAIL;
    hr = create_uri(address, flags, 0, &uri);
    if (SUCCEEDED(hr) && IUri_GetFragment(uri, &fragment) == S_OK && fragment && fragment[0] && wcschr(address, '#'))
    {
        IUri_Release(uri);
        uri = NULL;
        if (!(text = wcsdup(address))) hr = E_OUTOFMEMORY;
        else
        {
            *wcschr(text, '#') = 0;
            hr = create_uri(text, flags, 0, &uri);
        }
        extra = FIELD_OFFSET(struct extra, text[lstrlenW(fragment) + 2]);
    }
    if (SUCCEEDED(hr))
    {
        hr = IUri_GetAbsoluteUri(uri, &url);
        if (hr != S_OK || !url || !url[0])
        {
            SysFreeString(url);
            url = NULL;
            hr = IUri_GetRawUri(uri, &url);
        }
    }
    if (SUCCEEDED(hr) && url)
    {
        len = lstrlenW(url);
        size = sizeof(WORD) + ITEM_TEXT + (len + 2) * sizeof(WCHAR) + extra;
        if (size > 0xfff0) hr = HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
        else if (!(*ret = SHAlloc(size + sizeof(WORD)))) hr = E_OUTOFMEMORY;
        else
        {
            ITEMIDLIST *item = *ret;

            memset(item, 0, size + sizeof(WORD));
            item->mkid.cb = size;
            item->mkid.abID[0] = PT_IESPECIAL1;
            item->mkid.abID[1] = 0x80;
            memcpy(item->mkid.abID + ITEM_TEXT, url, len * sizeof(WCHAR));
            if (extra)
            {
                struct extra *block = (struct extra *)((BYTE *)item + size - extra);

                block->cb = extra;
                block->signature = 0xbeef0001;
                block->what = 2;
                lstrcpyW(block->text, fragment);
                *(WORD *)((BYTE *)item + size - sizeof(WORD)) = size - extra;
            }
            hr = S_OK;
        }
    }
    else if (SUCCEEDED(hr)) hr = E_INVALIDARG;
    if (uri) IUri_Release(uri);
    SysFreeString(fragment);
    SysFreeString(url);
    free(text);
    return hr;
}

/* the whole list for an address */
HRESULT Internet_ParseUrl(const WCHAR *address, LPITEMIDLIST *ret)
{
    LPITEMIDLIST root, item;
    HRESULT hr = create_item(address, &item);

    *ret = NULL;
    if (FAILED(hr)) return hr;
    if ((root = _ILCreateIExplore())) *ret = ILCombine(root, item);
    ILFree(root);
    ILFree(item);
    return *ret ? S_OK : E_OUTOFMEMORY;
}

/**************************************************************************
 *  IShellFolder2
 */
static HRESULT WINAPI internet_QueryInterface(IShellFolder2 *iface, REFIID riid, void **ret)
{
    struct internet_folder *This = impl_from_IShellFolder2(iface);

    *ret = NULL;
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IShellFolder) || IsEqualIID(riid, &IID_IShellFolder2))
        *ret = &This->IShellFolder2_iface;
    else if (IsEqualIID(riid, &IID_IPersist) || IsEqualIID(riid, &IID_IPersistFolder) || IsEqualIID(riid, &IID_IPersistFolder2))
        *ret = &This->IPersistFolder2_iface;
    if (!*ret)
    {
        TRACE("%s not supported\n", shdebugstr_guid(riid));
        return E_NOINTERFACE;
    }
    IUnknown_AddRef((IUnknown *)*ret);
    return S_OK;
}

static ULONG WINAPI internet_AddRef(IShellFolder2 *iface)
{
    return InterlockedIncrement(&impl_from_IShellFolder2(iface)->ref);
}

static ULONG WINAPI internet_Release(IShellFolder2 *iface)
{
    struct internet_folder *This = impl_from_IShellFolder2(iface);
    ULONG ref = InterlockedDecrement(&This->ref);

    if (!ref)
    {
        ILFree(This->pidl);
        free(This);
    }
    return ref;
}

static HRESULT WINAPI internet_ParseDisplayName(IShellFolder2 *iface, HWND hwnd, IBindCtx *ctx, WCHAR *name, ULONG *eaten,
                                                LPITEMIDLIST *pidl, ULONG *attributes)
{
    HRESULT hr;

    TRACE("(%s)\n", debugstr_w(name));
    if (!pidl) return E_INVALIDARG;
    *pidl = NULL;
    if (!name) return E_INVALIDARG;
    hr = create_item(name, pidl);
    if (SUCCEEDED(hr) && attributes) *attributes &= Internet_GetAttributes(*pidl);
    return hr;
}

static HRESULT WINAPI internet_EnumObjects(IShellFolder2 *iface, HWND hwnd, DWORD flags, IEnumIDList **list)
{
    IEnumIDListImpl *empty = IEnumIDList_Constructor();

    if (!empty) return E_OUTOFMEMORY;
    *list = &empty->IEnumIDList_iface;
    return S_OK;
}

static HRESULT WINAPI internet_BindToObject(IShellFolder2 *iface, LPCITEMIDLIST pidl, IBindCtx *ctx, REFIID riid, void **ret)
{
    struct internet_folder *This = impl_from_IShellFolder2(iface);
    IPersistFolder2 *folder;
    LPITEMIDLIST full;
    HRESULT hr;

    TRACE("(%s, %s)\n", debugstr_w(Internet_GetUrl(pidl)), shdebugstr_guid(riid));
    *ret = NULL;
    if (!Internet_GetUrl(pidl)) return E_INVALIDARG;
    if (FAILED(hr = Internet_Constructor(NULL, &IID_IPersistFolder2, (void **)&folder))) return hr;
    if ((full = ILCombine(This->pidl, pidl))) hr = IPersistFolder2_Initialize(folder, full);
    else hr = E_OUTOFMEMORY;
    ILFree(full);
    if (SUCCEEDED(hr)) hr = IPersistFolder2_QueryInterface(folder, riid, ret);
    IPersistFolder2_Release(folder);
    return hr;
}

static HRESULT WINAPI internet_BindToStorage(IShellFolder2 *iface, LPCITEMIDLIST pidl, IBindCtx *ctx, REFIID riid, void **ret)
{
    *ret = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_CompareIDs(IShellFolder2 *iface, LPARAM param, LPCITEMIDLIST pidl1, LPCITEMIDLIST pidl2)
{
    const WCHAR *a = Internet_GetUrl(pidl1), *b = Internet_GetUrl(pidl2);
    int order;

    if (!a || !b) return MAKE_HRESULT(SEVERITY_SUCCESS, 0, (WORD)(!a == !b ? 0 : a ? 1 : -1));
    order = wcscmp(a, b);
    return MAKE_HRESULT(SEVERITY_SUCCESS, 0, (WORD)(order < 0 ? -1 : order > 0));
}

static HRESULT WINAPI internet_CreateViewObject(IShellFolder2 *iface, HWND hwnd, REFIID riid, void **ret)
{
    *ret = NULL;
    return E_NOINTERFACE;
}

static HRESULT WINAPI internet_GetAttributesOf(IShellFolder2 *iface, UINT count, LPCITEMIDLIST *items, ULONG *attributes)
{
    UINT i;

    if (!attributes || (count && !items)) return E_INVALIDARG;
    if (!*attributes) *attributes = ~0u;
    if (!count) *attributes &= SFGAO_BROWSABLE | SFGAO_CANLINK;
    for (i = 0; i < count; i++) *attributes &= Internet_GetAttributes(items[i]);
    return S_OK;
}

static HRESULT WINAPI internet_GetUIObjectOf(IShellFolder2 *iface, HWND hwnd, UINT count, LPCITEMIDLIST *items, REFIID riid,
                                             UINT *reserved, void **ret)
{
    struct internet_folder *This = impl_from_IShellFolder2(iface);
    HRESULT hr;

    TRACE("(%u, %s)\n", count, shdebugstr_guid(riid));
    if (!ret) return E_INVALIDARG;
    *ret = NULL;
    if (count != 1 || !items || !Internet_GetUrl(items[0])) return E_INVALIDARG;

    if (IsEqualIID(riid, &IID_IDataObject))
        return (*ret = IDataObject_Constructor(hwnd, This->pidl, items, count)) ? S_OK : E_OUTOFMEMORY;

    if (IsEqualIID(riid, &IID_IExtractIconW) || IsEqualIID(riid, &IID_IExtractIconA))
    {
        LPITEMIDLIST full = ILCombine(This->pidl, items[0]);
        IExtractIconW *icon = full ? IExtractIconW_Constructor(full) : NULL;

        ILFree(full);
        if (!icon) return E_OUTOFMEMORY;
        hr = IExtractIconW_QueryInterface(icon, riid, ret);
        IExtractIconW_Release(icon);
        return hr;
    }

    if (IsEqualIID(riid, &IID_IQueryAssociations))
    {
        WCHAR scheme[64];

        if (FAILED(hr = QueryAssociations_Constructor(NULL, riid, ret))) return hr;
        if (Internet_GetScheme(items[0], scheme, ARRAY_SIZE(scheme)))        /* a kind nobody has registered: it is there and knows nothing */
            IQueryAssociations_Init((IQueryAssociations *)*ret, 0, scheme, NULL, NULL);
        return S_OK;
    }
    return E_NOINTERFACE;
}

static HRESULT WINAPI internet_GetDisplayNameOf(IShellFolder2 *iface, LPCITEMIDLIST pidl, DWORD flags, STRRET *name)
{
    struct internet_folder *This = impl_from_IShellFolder2(iface);
    const WCHAR *url = Internet_GetUrl(pidl);
    WCHAR own[48];

    TRACE("(%s, %#lx)\n", debugstr_w(url), flags);
    if (!name) return E_INVALIDARG;
    if (!url)
    {
        if (!_ILIsEmpty(pidl)) return E_INVALIDARG;
        if (!(url = Internet_GetUrl(ILFindLastID(This->pidl))))              /* the folder itself */
        {
            lstrcpyW(own, L"Internet");
            if ((flags & (SHGDN_FORPARSING | SHGDN_FORADDRESSBAR)) == SHGDN_FORPARSING)
            {
                lstrcpyW(own, L"::");
                SHELL32_GUIDToStringW(&CLSID_Internet, own + 2);
            }
            url = own;
        }
    }
    name->uType = STRRET_WSTR;
    return SHStrDupW(url, &name->pOleStr);
}

static HRESULT WINAPI internet_SetNameOf(IShellFolder2 *iface, HWND hwnd, LPCITEMIDLIST pidl, const WCHAR *name, DWORD flags,
                                         LPITEMIDLIST *ret)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_GetDefaultSearchGUID(IShellFolder2 *iface, GUID *guid)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_EnumSearches(IShellFolder2 *iface, IEnumExtraSearch **ret)
{
    *ret = NULL;
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_GetDefaultColumn(IShellFolder2 *iface, DWORD reserved, ULONG *sort, ULONG *display)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_GetDefaultColumnState(IShellFolder2 *iface, UINT column, SHCOLSTATEF *state)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_GetDetailsEx(IShellFolder2 *iface, LPCITEMIDLIST pidl, const SHCOLUMNID *column, VARIANT *value)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_GetDetailsOf(IShellFolder2 *iface, LPCITEMIDLIST pidl, UINT column, SHELLDETAILS *details)
{
    return E_NOTIMPL;
}

static HRESULT WINAPI internet_MapColumnToSCID(IShellFolder2 *iface, UINT column, SHCOLUMNID *scid)
{
    return E_NOTIMPL;
}

static const IShellFolder2Vtbl internet_folder_vtbl =
{
    internet_QueryInterface,
    internet_AddRef,
    internet_Release,
    internet_ParseDisplayName,
    internet_EnumObjects,
    internet_BindToObject,
    internet_BindToStorage,
    internet_CompareIDs,
    internet_CreateViewObject,
    internet_GetAttributesOf,
    internet_GetUIObjectOf,
    internet_GetDisplayNameOf,
    internet_SetNameOf,
    internet_GetDefaultSearchGUID,
    internet_EnumSearches,
    internet_GetDefaultColumn,
    internet_GetDefaultColumnState,
    internet_GetDetailsEx,
    internet_GetDetailsOf,
    internet_MapColumnToSCID
};

/**************************************************************************
 *  IPersistFolder2
 */
static HRESULT WINAPI internet_persist_QueryInterface(IPersistFolder2 *iface, REFIID riid, void **ret)
{
    return IShellFolder2_QueryInterface(&impl_from_IPersistFolder2(iface)->IShellFolder2_iface, riid, ret);
}

static ULONG WINAPI internet_persist_AddRef(IPersistFolder2 *iface)
{
    return IShellFolder2_AddRef(&impl_from_IPersistFolder2(iface)->IShellFolder2_iface);
}

static ULONG WINAPI internet_persist_Release(IPersistFolder2 *iface)
{
    return IShellFolder2_Release(&impl_from_IPersistFolder2(iface)->IShellFolder2_iface);
}

static HRESULT WINAPI internet_persist_GetClassID(IPersistFolder2 *iface, CLSID *clsid)
{
    if (!clsid) return E_POINTER;
    *clsid = CLSID_Internet;
    return S_OK;
}

static HRESULT WINAPI internet_persist_Initialize(IPersistFolder2 *iface, LPCITEMIDLIST pidl)
{
    struct internet_folder *This = impl_from_IPersistFolder2(iface);

    ILFree(This->pidl);
    This->pidl = ILClone(pidl);
    return S_OK;
}

static HRESULT WINAPI internet_persist_GetCurFolder(IPersistFolder2 *iface, LPITEMIDLIST *pidl)
{
    if (!pidl) return E_POINTER;
    *pidl = ILClone(impl_from_IPersistFolder2(iface)->pidl);
    return *pidl ? S_OK : S_FALSE;
}

static const IPersistFolder2Vtbl internet_persist_vtbl =
{
    internet_persist_QueryInterface,
    internet_persist_AddRef,
    internet_persist_Release,
    internet_persist_GetClassID,
    internet_persist_Initialize,
    internet_persist_GetCurFolder
};

HRESULT WINAPI Internet_Constructor(IUnknown *outer, REFIID riid, void **ret)
{
    struct internet_folder *folder;
    HRESULT hr;

    if (!ret) return E_POINTER;
    *ret = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!(folder = calloc(1, sizeof(*folder)))) return E_OUTOFMEMORY;
    folder->IShellFolder2_iface.lpVtbl = &internet_folder_vtbl;
    folder->IPersistFolder2_iface.lpVtbl = &internet_persist_vtbl;
    folder->ref = 1;
    folder->pidl = _ILCreateIExplore();
    hr = IShellFolder2_QueryInterface(&folder->IShellFolder2_iface, riid, ret);
    IShellFolder2_Release(&folder->IShellFolder2_iface);
    return hr;
}
