/*
 * Copyright 2014 Martin Storsjo
 * Copyright 2016 Michael Müller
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
#define COBJMACROS
#include <stdio.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "winternl.h"
#include "objbase.h"
#include "initguid.h"
#include "roapi.h"
#include "roparameterizediid.h"
#include "roerrorapi.h"
#include "winstring.h"
#include "errhandlingapi.h"
#include "appmodel.h"

#include "combase_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(combase);

struct activatable_class_data
{
    ULONG size;
    DWORD unk;
    DWORD module_len;
    DWORD module_offset;
    DWORD threading_model;
};

/* MyOS: a program from a package (.msix) finds the runtime classes of its package and of the packages it needs - the Windows App Runtime alone brings
 * 958 of them (WhatsApp, 2026-12-28).  Our installer notes them per package as Windows does (userland/winget/wg_msix.c reg_winrt), with the DLL's whole path. */
struct package_info { UINT32 reserved, flags; const WCHAR *path, *full, *family; PACKAGE_ID id; };      /* PACKAGE_INFO of appmodel.h */
LONG WINAPI GetCurrentPackageInfo(const UINT32 flags, UINT32 *size, BYTE *buffer, UINT32 *count);
static WCHAR **package_names;       /* the program's package first, then what it needs */
static UINT32 package_count;
/* (0370) The static objects of a library ask for factories, too, and they are made while the loader's lock is held.  So nothing may be called under this lock that waits for the
 * loader (GetModuleFileNameW, RtlPcToFileHeader): the Snipping Tool stood still at three of four starts. */
static SRWLOCK package_lock = SRWLOCK_INIT;

/* the program may join and leave frameworks while it runs (0256): their number changes then */
static void read_package_names(void)
{
    static UINT32 (WINAPI *graph_revision)(void);
    static UINT32 known;
    static BOOL done;
    UINT32 size = 0, count = 0, i, revision, old_count;
    struct package_info *info = NULL;
    WCHAR **names = NULL, **old;

    if (!graph_revision) graph_revision = (void *)GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "GetPackageGraphRevisionId");
    revision = graph_revision ? graph_revision() : 0;
    if (done && revision == known) return;
    if (GetCurrentPackageInfo(0x180030 /* STATIC | DYNAMIC, HEAD | DIRECT */, &size, NULL, &count) == ERROR_INSUFFICIENT_BUFFER &&
        (info = malloc(size)) && !GetCurrentPackageInfo(0x180030, &size, (BYTE *)info, &count) && count && (names = calloc(count, sizeof(*names))))
        for (i = 0; i < count; i++) names[i] = wcsdup(info[i].full);
    free(info);

    AcquireSRWLockExclusive(&package_lock);
    old = package_names;
    old_count = package_count;
    package_names = names;
    package_count = names ? count : 0;
    known = revision;               /* (two at the same time: the next call sees whose number was the older one, and reads again) */
    done = TRUE;
    ReleaseSRWLockExclusive(&package_lock);

    for (i = 0; i < old_count; i++) free(old[i]);
    free(old);
}

/* MyOS (0337): a framework means the classes it brings itself.  WinUI 3 lies beneath the old XAML here (wine/myosxaml), and a program may bring a Windows App Runtime of another version,
 * whose classes come first: the queue of WinUI's thread was made by one of them and looked for in the other (Windows' clock ended at its start). */
static UINT32 package_of_file(const WCHAR *path)          /* with package_lock held; package_count = of none of them */
{
    const WCHAR *p;
    UINT32 i;

    for (i = 0; i < package_count; i++)
    {
        size_t len = package_names[i] ? wcslen(package_names[i]) : 0;
        for (p = len ? wcschr(path, '\\') : NULL; p; p = wcschr(p + 1, '\\'))
            if (!wcsnicmp(p + 1, package_names[i], len) && p[len + 1] == '\\') return i;
    }
    return package_count;
}

static WCHAR *library_of_package_class(const WCHAR *classid, const void *caller)
{
    WCHAR key[700], path[1024], from[MAX_PATH], *ret = NULL;
    void *module;
    DWORD size;
    UINT32 i, j, own;

    read_package_names();
    if (!package_count || wcslen(classid) > 400 || wcschr(classid, '\\')) return NULL;
    if (package_count < 2 || !RtlPcToFileHeader((void *)caller, &module) || !GetModuleFileNameW(module, from, ARRAY_SIZE(from))) from[0] = 0;
    AcquireSRWLockShared(&package_lock);
    own = package_of_file(from);
    for (j = 0; j <= package_count && !ret; j++)
    {
        if ((i = j ? j - 1 : own) >= package_count || !package_names[i]) continue;
        swprintf(key, ARRAY_SIZE(key), L"Software\\Classes\\ActivatableClasses\\Package\\%s\\ActivatableClassId\\%s", package_names[i], classid);
        size = sizeof(path);
        if (!RegGetValueW(HKEY_CURRENT_USER, key, L"DllPath", RRF_RT_REG_SZ, NULL, path, &size) && path[0]) ret = wcsdup(path);
        size = sizeof(path);
        if (!ret && !RegGetValueW(HKEY_LOCAL_MACHINE, key, L"DllPath", RRF_RT_REG_SZ, NULL, path, &size) && path[0]) ret = wcsdup(path);
    }
    ReleaseSRWLockShared(&package_lock);
    return ret;
}

static HRESULT get_library_for_classid(const WCHAR *classid, const void *caller, WCHAR **out)
{
    ACTCTX_SECTION_KEYED_DATA data;
    HKEY hkey_root, hkey_class;
    DWORD type, size;
    HRESULT hr;
    WCHAR *buf = NULL;

    *out = NULL;

    /* search activation context first */
    data.cbSize = sizeof(data);
    if (FindActCtxSectionStringW(FIND_ACTCTX_SECTION_KEY_RETURN_HACTCTX, NULL,
            ACTIVATION_CONTEXT_SECTION_WINRT_ACTIVATABLE_CLASSES, classid, &data))
    {
        struct activatable_class_data *activatable_class = (struct activatable_class_data *)data.lpData;
        void *ptr = (BYTE *)data.lpSectionBase + activatable_class->module_offset;
        *out = wcsdup(ptr);
        return S_OK;
    }

    if ((*out = library_of_package_class(classid, caller))) return S_OK;     /* MyOS */

    /* load class registry key */
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\WindowsRuntime\\ActivatableClassId",
                      0, KEY_READ, &hkey_root))
        return REGDB_E_READREGDB;
    if (RegOpenKeyExW(hkey_root, classid, 0, KEY_READ, &hkey_class))
    {
        WARN("Class %s not found in registry\n", debugstr_w(classid));
        RegCloseKey(hkey_root);
        return REGDB_E_CLASSNOTREG;
    }
    RegCloseKey(hkey_root);

    /* load (and expand) DllPath registry value */
    if (RegQueryValueExW(hkey_class, L"DllPath", NULL, &type, NULL, &size))
    {
        hr = REGDB_E_READREGDB;
        goto done;
    }
    if (type != REG_SZ && type != REG_EXPAND_SZ)
    {
        hr = REGDB_E_READREGDB;
        goto done;
    }
    if (!(buf = malloc(size)))
    {
        hr = E_OUTOFMEMORY;
        goto done;
    }
    if (RegQueryValueExW(hkey_class, L"DllPath", NULL, NULL, (BYTE *)buf, &size))
    {
        hr = REGDB_E_READREGDB;
        goto done;
    }
    if (type == REG_EXPAND_SZ)
    {
        WCHAR *expanded;
        DWORD len = ExpandEnvironmentStringsW(buf, NULL, 0);
        if (!(expanded = malloc(len * sizeof(WCHAR))))
        {
            hr = E_OUTOFMEMORY;
            goto done;
        }
        ExpandEnvironmentStringsW(buf, expanded, len);
        free(buf);
        buf = expanded;
    }

    *out = buf;
    return S_OK;

done:
    free(buf);
    RegCloseKey(hkey_class);
    return hr;
}


/***********************************************************************
 *      RoInitialize (combase.@)
 */
HRESULT WINAPI RoInitialize(RO_INIT_TYPE type)
{
    switch (type) {
    case RO_INIT_SINGLETHREADED:
        return CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    default:
        FIXME("type %d\n", type);
    case RO_INIT_MULTITHREADED:
        return CoInitializeEx(NULL, COINIT_MULTITHREADED);
    }
}

/***********************************************************************
 *      RoUninitialize (combase.@)
 */
void WINAPI RoUninitialize(void)
{
    CoUninitialize();
}

/***********************************************************************
 *      RoGetActivationFactory (combase.@)
 */
/* MyOS (0300): every class of Windows itself is there on Windows.  Those that nobody has here, and interfaces the one who has the class does not know,
 * come from a library that is made of Windows' own description of its classes (wine/myosrt). */
static BOOL is_winui3(void *caller)
{
    /* one of the libraries of the Windows App SDK: they mean Windows' own composition when they name it */
    WCHAR path[MAX_PATH];
    void *module;

    return RtlPcToFileHeader(caller, &module) && GetModuleFileNameW(module, path, ARRAY_SIZE(path)) && wcsstr(path, L"\\Microsoft.WindowsAppRuntime.");
}

static HRESULT factory_of_xaml(HSTRING classid, REFIID iid, void **class_factory, void *caller)
{
    /* the old XAML and its composition: on top of WinUI 3 (wine/myosxaml) */
    static PFNGETACTIVATIONFACTORY get;
    static LONG tried;
    const WCHAR *name = WindowsGetStringRawBuffer(classid, NULL);
    IActivationFactory *factory;
    HRESULT hr;

    /* composition without XAML is dcomp's (kernel/registry.c); and WinUI 3 asks for the resources of a program that knows only the old names, and for its
     * classes of WinUI 2 by the names they have there (OldMicrosoft) */
    if (wcsncmp(name, L"Windows.UI.Xaml.", 16) &&
        ((wcsncmp(name, L"Windows.UI.Composition.", 23) && wcsncmp(name, L"OldMicrosoft.", 13) && wcscmp(name, L"Microsoft.Windows.ApplicationModel.Resources.ResourceManager")) || !GetModuleHandleW(L"windows.ui.xaml.dll"))) return REGDB_E_CLASSNOTREG;
    if (!wcsncmp(name, L"Windows.UI.Composition.", 23) && is_winui3(caller)) return REGDB_E_CLASSNOTREG;
    if (!get && !InterlockedExchange(&tried, 1))
    {
        HMODULE module = LoadLibraryW(L"windows.ui.xaml.dll");
        if (module) get = (void *)GetProcAddress(module, "DllGetActivationFactory");
    }
    if (!get || FAILED(get(classid, &factory)) || !factory) return REGDB_E_CLASSNOTREG;
    hr = IActivationFactory_QueryInterface(factory, iid, class_factory);
    IActivationFactory_Release(factory);
    return hr;
}

static HRESULT factory_of_the_rest(HSTRING classid, REFIID iid, void **class_factory)
{
    static PFNGETACTIVATIONFACTORY get;
    static LONG tried;
    IActivationFactory *factory;
    HRESULT hr;

    if (wcsncmp(WindowsGetStringRawBuffer(classid, NULL), L"Windows.", 8)) return REGDB_E_CLASSNOTREG;
    if (!get && !InterlockedExchange(&tried, 1))
    {
        HMODULE module = LoadLibraryW(L"windows.myos.classes.dll");
        if (module) get = (void *)GetProcAddress(module, "DllGetActivationFactory");
    }
    if (!get || FAILED(get(classid, &factory))) return REGDB_E_CLASSNOTREG;
    hr = IActivationFactory_QueryInterface(factory, iid, class_factory);
    IActivationFactory_Release(factory);
    return hr;
}

HRESULT WINAPI DECLSPEC_HOTPATCH RoGetActivationFactory(HSTRING classid, REFIID iid, void **class_factory)
{
    PFNGETACTIVATIONFACTORY pDllGetActivationFactory;
    /* classes Wine only has shells of */
    static const WCHAR *const better[] = { L"Windows.Storage.Streams.DataWriter", L"Windows.Foundation.Collections.PropertySet", L"Windows.Web.Http.HttpClient", L"Windows.Web.Http.Filters.HttpBaseProtocolFilter", L"Windows.Management.Deployment.PackageManager", L"Windows.System.LauncherOptions",
        L"Windows.UI.ViewManagement.AccessibilitySettings", L"Windows.Globalization.GeographicRegion", L"Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher", L"Windows.Media.Transcoding.MediaTranscoder",
        /* the view of a thread */
        L"Windows.UI.Core.CoreWindow", L"Windows.ApplicationModel.Core.CoreApplication", L"Windows.UI.ViewManagement.ApplicationView", L"Windows.Graphics.Display.DisplayInformation", L"Windows.UI.ViewManagement.UIViewSettings",
        L"Windows.UI.ViewManagement.InputPane", L"Windows.ApplicationModel.DataTransfer.DataTransferManager", L"Windows.UI.ColorHelper" };
    IActivationFactory *factory;
    WCHAR *library;
    HMODULE module;
    HRESULT hr;
    UINT i;

    FIXME("(%s, %s, %p): semi-stub\n", debugstr_hstring(classid), debugstr_guid(iid), class_factory);

    if (!iid || !class_factory)
        return E_INVALIDARG;

    if (FAILED(hr = ensure_mta()))
        return hr;

    if (SUCCEEDED(hr = factory_of_xaml(classid, iid, class_factory, __builtin_return_address(0))) || hr == E_NOINTERFACE) return hr;
    for (i = 0; i < ARRAY_SIZE(better); i++) if (!wcscmp(WindowsGetStringRawBuffer(classid, NULL), better[i]) && SUCCEEDED(factory_of_the_rest(classid, iid, class_factory))) return S_OK;

    hr = get_library_for_classid(WindowsGetStringRawBuffer(classid, NULL), __builtin_return_address(0), &library);
    if (hr == REGDB_E_CLASSNOTREG && SUCCEEDED(factory_of_the_rest(classid, iid, class_factory))) return S_OK;
    if (FAILED(hr))
    {
        ERR("Failed to find library for %s\n", debugstr_hstring(classid));
        {
            /* MyOS: who asked for a runtime class that does not exist here - the first 200 times,
             * as return addresses (module + offset through the log's image map lines) */
            static LONG shown;
            if (InterlockedIncrement(&shown) <= 200)
            {
                void *frames[20];
                char line[20 * 18 + 8];
                USHORT i, n = RtlCaptureStackBackTrace(1, 20, frames, NULL);
                int len = 0;
                for (i = 0; i < n; i++) len += sprintf(line + len, " %p", frames[i]);
                line[len] = 0;
                ERR("[ROFAIL-BT]%s\n", line);
            }
        }
        return hr;
    }

    /* MyOS (0337): it finds its neighbours in its own folder first */
    if (!(module = LoadLibraryExW(library, NULL, wcschr(library, '\\') ? LOAD_WITH_ALTERED_SEARCH_PATH : 0)))
    {
        ERR("Failed to load module %s\n", debugstr_w(library));
        hr = HRESULT_FROM_WIN32(GetLastError());
        goto done;
    }

    if (!(pDllGetActivationFactory = (void *)GetProcAddress(module, "DllGetActivationFactory")))
    {
        ERR("Module %s does not implement DllGetActivationFactory\n", debugstr_w(library));
        hr = E_FAIL;
        goto done;
    }

    TRACE("Found library %s for class %s\n", debugstr_w(library), debugstr_hstring(classid));

    /* MyOS: a library that has been entered stays loaded, whatever comes out.  A factory of WinUI's Microsoft.UI.Xaml.Phone.dll registers its
     * properties with callbacks; it was asked for an interface it has not, the library went, and WinUI called into nothing. */
    hr = pDllGetActivationFactory(classid, &factory);
    module = NULL;
    if (SUCCEEDED(hr))
    {
        hr = IActivationFactory_QueryInterface(factory, iid, class_factory);
        if (hr == E_NOINTERFACE && SUCCEEDED(factory_of_the_rest(classid, iid, class_factory)))
        {
            static LONG shown;
            if (InterlockedIncrement(&shown) <= 40) ERR("%s: %s comes from the general library\n", debugstr_hstring(classid), debugstr_guid(iid));
            hr = S_OK;
        }
        if (SUCCEEDED(hr))
        {
            TRACE("Created interface %p\n", *class_factory);
            module = NULL;
        }
        IActivationFactory_Release(factory);
    }
    else
    {
        ERR("Class %s not found in %s, hr %#lx.\n", wine_dbgstr_hstring(classid), debugstr_w(library), hr);
    }

done:
    free(library);
    if (module) FreeLibrary(module);
    return hr;
}

/***********************************************************************
 *      RoGetParameterizedTypeInstanceIID (combase.@)
 */
/* MyOS: the interface id of an instance of a parameterized Windows Runtime type
 * ("Windows.Foundation.Collections.IVector`1", "String"): the type's signature is built from the
 * name elements - the caller's metadata locator describes every name that is no base type - and
 * hashed (SHA-1, UUID version 5 in the namespace 11f47ad5-7b73-42c0-abae-878b1e16adee), as the
 * Windows Runtime type system defines it.  The stub returned E_NOTIMPL: the .NET Framework could
 * use no generic Windows Runtime interface (Visual Studio never got past its start). */
struct pt_sha1 { UINT32 h[5]; UINT64 len; BYTE buf[64]; unsigned int fill; };

static void pt_sha1_block( struct pt_sha1 *c, const BYTE *p )
{
    UINT32 w[80], a = c->h[0], b = c->h[1], d = c->h[2], e = c->h[3], f = c->h[4], t;
    unsigned int i;
    for (i = 0; i < 16; i++) w[i] = (p[4 * i] << 24) | (p[4 * i + 1] << 16) | (p[4 * i + 2] << 8) | p[4 * i + 3];
    for (; i < 80; i++) { t = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = (t << 1) | (t >> 31); }
    for (i = 0; i < 80; i++)
    {
        UINT32 k, g;
        if (i < 20) { g = (b & d) | (~b & e); k = 0x5a827999; }
        else if (i < 40) { g = b ^ d ^ e; k = 0x6ed9eba1; }
        else if (i < 60) { g = (b & d) | (b & e) | (d & e); k = 0x8f1bbcdc; }
        else { g = b ^ d ^ e; k = 0xca62c1d6; }
        t = ((a << 5) | (a >> 27)) + g + f + k + w[i];
        f = e; e = d; d = (b << 30) | (b >> 2); b = a; a = t;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += d; c->h[3] += e; c->h[4] += f;
}

static void pt_sha1_update( struct pt_sha1 *c, const BYTE *p, unsigned int n )
{
    c->len += n;
    while (n--)
    {
        c->buf[c->fill++] = *p++;
        if (c->fill == 64) { pt_sha1_block( c, c->buf ); c->fill = 0; }
    }
}

static void pt_sha1( const BYTE *p1, unsigned int n1, const BYTE *p2, unsigned int n2, BYTE out[20] )
{
    struct pt_sha1 c = { { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 } };
    static const BYTE pad = 0x80, zero = 0;
    BYTE lenbuf[8];
    UINT64 bits;
    unsigned int i;

    pt_sha1_update( &c, p1, n1 );
    pt_sha1_update( &c, p2, n2 );
    bits = c.len * 8;
    pt_sha1_update( &c, &pad, 1 );
    while (c.fill != 56) pt_sha1_update( &c, &zero, 1 );
    for (i = 0; i < 8; i++) lenbuf[i] = (BYTE)(bits >> (56 - 8 * i));
    pt_sha1_update( &c, lenbuf, 8 );
    for (i = 0; i < 20; i++) out[i] = (BYTE)(c.h[i / 4] >> (24 - 8 * (i % 4)));
}

/* the signature being built (UTF-8) */
struct pt_sig { char *str; unsigned int len, cap; HRESULT hr; };

static void pt_append( struct pt_sig *sig, const char *s )
{
    unsigned int n = strlen( s );
    if (FAILED(sig->hr)) return;
    if (sig->len + n + 1 > sig->cap)
    {
        unsigned int cap = max( sig->cap * 2, sig->len + n + 64 );
        char *p = realloc( sig->str, cap );
        if (!p) { sig->hr = E_OUTOFMEMORY; return; }
        sig->str = p; sig->cap = cap;
    }
    memcpy( sig->str + sig->len, s, n + 1 );
    sig->len += n;
}

static void pt_append_w( struct pt_sig *sig, const WCHAR *s )
{
    char buf[512];
    if (!WideCharToMultiByte( CP_UTF8, 0, s, -1, buf, sizeof(buf), NULL, NULL )) { sig->hr = E_INVALIDARG; return; }
    pt_append( sig, buf );
}

static void pt_append_guid( struct pt_sig *sig, const GUID *g )
{
    char buf[40];
    sprintf( buf, "{%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x}", (unsigned int)g->Data1, g->Data2, g->Data3,
             g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7] );
    pt_append( sig, buf );
}

/* one parse of name elements: the builder the locator fills is embedded */
struct pt_parse
{
    IRoSimpleMetaDataBuilder IRoSimpleMetaDataBuilder_iface;
    const IRoMetaDataLocator *locator;
    struct pt_sig *sig;
    const WCHAR **elements;      /* the elements not consumed yet */
    UINT32 count;
    unsigned int depth;
    BOOL located;                /* the builder was told something */
    BOOL parameterized;          /* ... that it is a parameterized interface or delegate */
};

static HRESULT pt_type( struct pt_parse *parse );

static inline struct pt_parse *pt_from_builder( IRoSimpleMetaDataBuilder *iface )
{
    return CONTAINING_RECORD( iface, struct pt_parse, IRoSimpleMetaDataBuilder_iface );
}

/* the signature of a type given by name elements of its own (a default interface, a field) */
static HRESULT pt_sub( struct pt_parse *outer, UINT32 count, const WCHAR **elements )
{
    struct pt_parse sub = *outer;
    HRESULT hr;
    sub.elements = elements;
    sub.count = count;
    sub.depth = outer->depth + 1;
    if (FAILED(hr = pt_type( &sub ))) return hr;
    return sub.count ? E_INVALIDARG : S_OK;
}

static HRESULT WINAPI pt_SetWinRtInterface( IRoSimpleMetaDataBuilder *iface, GUID iid )
{
    struct pt_parse *parse = pt_from_builder( iface );
    parse->located = TRUE;
    pt_append_guid( parse->sig, &iid );
    return parse->sig->hr;
}

static HRESULT WINAPI pt_SetDelegate( IRoSimpleMetaDataBuilder *iface, GUID iid )
{
    struct pt_parse *parse = pt_from_builder( iface );
    parse->located = TRUE;
    pt_append( parse->sig, "delegate(" );
    pt_append_guid( parse->sig, &iid );
    pt_append( parse->sig, ")" );
    return parse->sig->hr;
}

static HRESULT pt_group( struct pt_parse *parse, const char *kind, const WCHAR *name, const WCHAR *default_name,
                         const GUID *default_iid, UINT32 count, const WCHAR **elements )
{
    HRESULT hr = S_OK;
    if (!name) return E_INVALIDARG;
    parse->located = TRUE;
    pt_append( parse->sig, kind );
    pt_append_w( parse->sig, name );
    pt_append( parse->sig, ";" );
    if (default_iid) pt_append_guid( parse->sig, default_iid );
    else if (default_name) hr = pt_sub( parse, 1, &default_name );
    else if (count && elements) hr = pt_sub( parse, count, elements );
    else hr = E_INVALIDARG;
    pt_append( parse->sig, ")" );
    return FAILED(hr) ? hr : parse->sig->hr;
}

static HRESULT WINAPI pt_SetInterfaceGroupSimpleDefault( IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                                         const WCHAR *default_name, const GUID *default_iid )
{
    return pt_group( pt_from_builder( iface ), "ig(", name, default_name, default_iid, 0, NULL );
}

static HRESULT WINAPI pt_SetInterfaceGroupParameterizedDefault( IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                                                UINT32 count, const WCHAR **elements )
{
    return pt_group( pt_from_builder( iface ), "ig(", name, NULL, NULL, count, elements );
}

static HRESULT WINAPI pt_SetRuntimeClassSimpleDefault( IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                                       const WCHAR *default_name, const GUID *default_iid )
{
    return pt_group( pt_from_builder( iface ), "rc(", name, default_name, default_iid, 0, NULL );
}

static HRESULT WINAPI pt_SetRuntimeClassParameterizedDefault( IRoSimpleMetaDataBuilder *iface, const WCHAR *name,
                                                              UINT32 count, const WCHAR **elements )
{
    return pt_group( pt_from_builder( iface ), "rc(", name, NULL, NULL, count, elements );
}

static HRESULT WINAPI pt_SetStruct( IRoSimpleMetaDataBuilder *iface, const WCHAR *name, UINT32 field_count,
                                    const WCHAR **field_names )
{
    struct pt_parse *parse = pt_from_builder( iface );
    HRESULT hr;
    UINT32 i;
    if (!name || (field_count && !field_names)) return E_INVALIDARG;
    parse->located = TRUE;
    pt_append( parse->sig, "struct(" );
    pt_append_w( parse->sig, name );
    for (i = 0; i < field_count; i++)
    {
        pt_append( parse->sig, ";" );
        if (FAILED(hr = pt_sub( parse, 1, &field_names[i] ))) return hr;
    }
    pt_append( parse->sig, ")" );
    return parse->sig->hr;
}

static HRESULT WINAPI pt_SetEnum( IRoSimpleMetaDataBuilder *iface, const WCHAR *name, const WCHAR *base_type )
{
    struct pt_parse *parse = pt_from_builder( iface );
    HRESULT hr;
    if (!name || !base_type) return E_INVALIDARG;
    parse->located = TRUE;
    pt_append( parse->sig, "enum(" );
    pt_append_w( parse->sig, name );
    pt_append( parse->sig, ";" );
    if (FAILED(hr = pt_sub( parse, 1, &base_type ))) return hr;
    pt_append( parse->sig, ")" );
    return parse->sig->hr;
}

/* a parameterized interface or delegate: its arguments are the name elements that follow */
static HRESULT pt_parameterized( struct pt_parse *parse, const GUID *piid, UINT32 arg_count )
{
    HRESULT hr;
    UINT32 i;
    parse->located = TRUE;
    parse->parameterized = TRUE;
    pt_append( parse->sig, "pinterface(" );
    pt_append_guid( parse->sig, piid );
    for (i = 0; i < arg_count; i++)
    {
        pt_append( parse->sig, ";" );
        if (FAILED(hr = pt_type( parse ))) return hr;
    }
    pt_append( parse->sig, ")" );
    return parse->sig->hr;
}

static HRESULT WINAPI pt_SetParameterizedInterface( IRoSimpleMetaDataBuilder *iface, GUID piid, UINT32 arg_count )
{
    return pt_parameterized( pt_from_builder( iface ), &piid, arg_count );
}

static HRESULT WINAPI pt_SetParameterizedDelegate( IRoSimpleMetaDataBuilder *iface, GUID piid, UINT32 arg_count )
{
    return pt_parameterized( pt_from_builder( iface ), &piid, arg_count );
}

static const IRoSimpleMetaDataBuilderVtbl pt_builder_vtbl =
{
    pt_SetWinRtInterface,
    pt_SetDelegate,
    pt_SetInterfaceGroupSimpleDefault,
    pt_SetInterfaceGroupParameterizedDefault,
    pt_SetRuntimeClassSimpleDefault,
    pt_SetRuntimeClassParameterizedDefault,
    pt_SetStruct,
    pt_SetEnum,
    pt_SetParameterizedInterface,
    pt_SetParameterizedDelegate,
};

/* consumes the next name element (and, for a parameterized type, its arguments) */
static HRESULT pt_type( struct pt_parse *parse )
{
    static const struct { const WCHAR *name; const char *sig; } base_types[] =
    {
        { L"UInt8", "u1" }, { L"Int16", "i2" }, { L"UInt16", "u2" }, { L"Int32", "i4" }, { L"UInt32", "u4" },
        { L"Int64", "i8" }, { L"UInt64", "u8" }, { L"Single", "f4" }, { L"Double", "f8" }, { L"Boolean", "b1" },
        { L"Char16", "c2" }, { L"String", "string" }, { L"Guid", "g16" }, { L"Object", "cinterface(IInspectable)" },
    };
    const WCHAR *name;
    unsigned int i;
    HRESULT hr;

    if (!parse->count || !(name = parse->elements[0])) return E_INVALIDARG;
    if (parse->depth > 64) return RO_E_METADATA_NAME_IS_NAMESPACE /* too deep */;
    parse->elements++;
    parse->count--;
    for (i = 0; i < ARRAY_SIZE(base_types); i++)
        if (!wcscmp( name, base_types[i].name ))
        {
            pt_append( parse->sig, base_types[i].sig );
            return parse->sig->hr;
        }
    {
        /* the locator calls the builder, which appends and consumes this parse's elements */
        struct pt_parse inner = *parse;
        inner.IRoSimpleMetaDataBuilder_iface.lpVtbl = &pt_builder_vtbl;
        inner.depth = parse->depth + 1;
        inner.located = inner.parameterized = FALSE;
        hr = IRoMetaDataLocator_Locate( (IRoMetaDataLocator *)parse->locator, name, &inner.IRoSimpleMetaDataBuilder_iface );
        parse->elements = inner.elements;
        parse->count = inner.count;
        parse->parameterized = inner.parameterized;
        if (FAILED(hr)) return hr;
        if (!inner.located) return E_INVALIDARG;
    }
    return parse->sig->hr;
}

HRESULT WINAPI RoGetParameterizedTypeInstanceIID(UINT32 name_element_count, const WCHAR **name_elements,
                                                 const IRoMetaDataLocator *meta_data_locator, GUID *iid,
                                                 ROPARAMIIDHANDLE *hiid)
{
    static const BYTE namespace_guid[16] = { 0x11, 0xf4, 0x7a, 0xd5, 0x7b, 0x73, 0x42, 0xc0,
                                             0xab, 0xae, 0x87, 0x8b, 0x1e, 0x16, 0xad, 0xee };
    struct pt_sig sig = { NULL, 0, 0, S_OK };
    struct pt_parse parse;
    BYTE hash[20];
    HRESULT hr;

    TRACE("%u %p %p %p %p\n", name_element_count, name_elements, meta_data_locator, iid, hiid);

    if (hiid) *hiid = NULL;
    if (!iid) return E_INVALIDARG;
    *iid = GUID_NULL;
    if (!name_element_count || !name_elements || !meta_data_locator) return E_INVALIDARG;

    memset( &parse, 0, sizeof(parse) );
    parse.locator = meta_data_locator;
    parse.sig = &sig;
    parse.elements = name_elements;
    parse.count = name_element_count;
    hr = pt_type( &parse );
    if (SUCCEEDED(hr) && parse.count) hr = E_INVALIDARG;   /* elements left over (Windows hashes a plain type too) */
    if (SUCCEEDED(hr)) hr = sig.hr;
    if (FAILED(hr))
    {
        WARN("failed for %s: %#lx\n", debugstr_w(name_elements[0]), hr);
        free( sig.str );
        return hr;
    }
    TRACE("signature %s\n", debugstr_a(sig.str));

    pt_sha1( namespace_guid, sizeof(namespace_guid), (const BYTE *)sig.str, sig.len, hash );
    iid->Data1 = (hash[0] << 24) | (hash[1] << 16) | (hash[2] << 8) | hash[3];
    iid->Data2 = (hash[4] << 8) | hash[5];
    iid->Data3 = (((hash[6] & 0x0f) | 0x50) << 8) | hash[7];
    memcpy( iid->Data4, hash + 8, 8 );
    iid->Data4[0] = (iid->Data4[0] & 0x3f) | 0x80;

    if (hiid) *hiid = sig.str;      /* the "extra": the signature, see RoParameterizedTypeExtraGetTypeSignature */
    else free( sig.str );
    return S_OK;
}

/***********************************************************************
 *      RoFreeParameterizedTypeExtra (combase.@)
 */
void WINAPI RoFreeParameterizedTypeExtra( ROPARAMIIDHANDLE extra )
{
    free( extra );
}

/***********************************************************************
 *      RoParameterizedTypeExtraGetTypeSignature (combase.@)
 */
const char * WINAPI RoParameterizedTypeExtraGetTypeSignature( ROPARAMIIDHANDLE extra )
{
    return extra;
}

/***********************************************************************
 *      RoActivateInstance (combase.@)
 */
HRESULT WINAPI RoActivateInstance(HSTRING classid, IInspectable **instance)
{
    IActivationFactory *factory;
    HRESULT hr;

    FIXME("(%p, %p): semi-stub\n", classid, instance);

    hr = RoGetActivationFactory(classid, &IID_IActivationFactory, (void **)&factory);
    if (SUCCEEDED(hr))
    {
        hr = IActivationFactory_ActivateInstance(factory, instance);
        IActivationFactory_Release(factory);
    }

    return hr;
}

struct agile_reference
{
    IAgileReference IAgileReference_iface;
    enum AgileReferenceOptions option;
    IStream *marshal_stream;
    CRITICAL_SECTION cs;
    IUnknown *obj;
    ULONG_PTR token;    /* MyOS (0337): of the apartment obj comes from */
    BOOLEAN is_agile;
    LONG ref;
};

static HRESULT marshal_object_in_agile_reference(struct agile_reference *ref, REFIID riid, IUnknown *obj)
{
    HRESULT hr;

    hr = CreateStreamOnHGlobal(0, TRUE, &ref->marshal_stream);
    if (FAILED(hr))
        return hr;

    hr = CoMarshalInterface(ref->marshal_stream, riid, obj, MSHCTX_INPROC, NULL, MSHLFLAGS_TABLESTRONG);
    if (FAILED(hr))
    {
        IStream_Release(ref->marshal_stream);
        ref->marshal_stream = NULL;
    }
    return hr;
}

static inline struct agile_reference *impl_from_IAgileReference(IAgileReference *iface)
{
    return CONTAINING_RECORD(iface, struct agile_reference, IAgileReference_iface);
}

static HRESULT WINAPI agile_ref_QueryInterface(IAgileReference *iface, REFIID riid, void **obj)
{
    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(riid), obj);

    if (!riid || !obj) return E_INVALIDARG;

    if (IsEqualGUID(riid, &IID_IUnknown)
        || IsEqualGUID(riid, &IID_IAgileObject)
        || IsEqualGUID(riid, &IID_IAgileReference))
    {
        IUnknown_AddRef(iface);
        *obj = iface;
        return S_OK;
    }

    *obj = NULL;
    FIXME("interface %s is not implemented\n", debugstr_guid(riid));
    return E_NOINTERFACE;
}

static ULONG WINAPI agile_ref_AddRef(IAgileReference *iface)
{
    struct agile_reference *impl = impl_from_IAgileReference(iface);
    return InterlockedIncrement(&impl->ref);
}

static ULONG WINAPI agile_ref_Release(IAgileReference *iface)
{
    struct agile_reference *impl = impl_from_IAgileReference(iface);
    LONG ref = InterlockedDecrement(&impl->ref);

    if (!ref)
    {
        TRACE("destroying %p\n", iface);

        if (impl->obj)
            IUnknown_Release(impl->obj);

        if (impl->marshal_stream)
        {
            LARGE_INTEGER zero = {0};

            IStream_Seek(impl->marshal_stream, zero, STREAM_SEEK_SET, NULL);
            CoReleaseMarshalData(impl->marshal_stream);
            IStream_Release(impl->marshal_stream);
        }
        DeleteCriticalSection(&impl->cs);
        free(impl);
    }

    return ref;
}

static HRESULT WINAPI agile_ref_Resolve(IAgileReference *iface, REFIID riid, void **obj)
{
    struct agile_reference *impl = impl_from_IAgileReference(iface);
    LARGE_INTEGER zero = {0};
    ULONG_PTR token = 0;
    HRESULT hr;

    TRACE("(%p, %s, %p)\n", iface, debugstr_guid(riid), obj);

    if (impl->is_agile)
        return IUnknown_QueryInterface(impl->obj, riid, obj);

    EnterCriticalSection(&impl->cs);
    if (impl->option == AGILEREFERENCE_DELAYEDMARSHAL && impl->marshal_stream == NULL)
    {
        /* MyOS (0337): there is no way for this interface: only its own apartment gets it (as Windows 11 answers) */
        if (FAILED(hr = marshal_object_in_agile_reference(impl, riid, impl->obj)))
        {
            LeaveCriticalSection(&impl->cs);
            CoGetContextToken(&token);
            return token == impl->token ? IUnknown_QueryInterface(impl->obj, riid, obj) : E_UNEXPECTED;
        }

        IUnknown_Release(impl->obj);
        impl->obj = NULL;
    }

    if (SUCCEEDED(hr = IStream_Seek(impl->marshal_stream, zero, STREAM_SEEK_SET, NULL)))
        hr = CoUnmarshalInterface(impl->marshal_stream, riid, obj);

    LeaveCriticalSection(&impl->cs);
    return hr;
}

static const IAgileReferenceVtbl agile_ref_vtbl =
{
    agile_ref_QueryInterface,
    agile_ref_AddRef,
    agile_ref_Release,
    agile_ref_Resolve,
};

static BOOL object_has_interface(IUnknown *obj, REFIID iid)
{
    IUnknown *unk;
    HRESULT hr;

    hr = IUnknown_QueryInterface(obj, iid, (void **)&unk);
    if (SUCCEEDED(hr))
        IUnknown_Release(unk);
    return SUCCEEDED(hr);
}

/***********************************************************************
 *      RoGetAgileReference (combase.@)
 */
HRESULT WINAPI RoGetAgileReference(enum AgileReferenceOptions option, REFIID riid, IUnknown *obj,
                                   IAgileReference **agile_reference)
{
    struct agile_reference *impl;
    HRESULT hr;

    TRACE("(%d, %s, %p, %p).\n", option, debugstr_guid(riid), obj, agile_reference);

    if (option != AGILEREFERENCE_DEFAULT && option != AGILEREFERENCE_DELAYEDMARSHAL)
        return E_INVALIDARG;

    if (!InternalIsProcessInitialized())
    {
        ERR("Apartment not initialized\n");
        return CO_E_NOTINITIALIZED;
    }

    if (!object_has_interface(obj, riid))
        return E_NOINTERFACE;
    if (object_has_interface(obj, &IID_INoMarshal))
        return CO_E_NOT_SUPPORTED;

    impl = calloc(1, sizeof(*impl));
    if (!impl)
        return E_OUTOFMEMORY;

    impl->IAgileReference_iface.lpVtbl = &agile_ref_vtbl;
    impl->option = option;
    impl->is_agile = object_has_interface(obj, &IID_IAgileObject);
    impl->ref = 1;

    /* MyOS (0337): also what may be done later is done now.  Whoever asks for the object may be in another apartment, where its go-between would belong to the wrong one. */
    if (!impl->is_agile && FAILED(hr = marshal_object_in_agile_reference(impl, riid, obj)) && option == AGILEREFERENCE_DEFAULT)
    {
        free(impl);
        return hr;
    }
    if (!impl->marshal_stream)
    {
        impl->obj = obj;
        IUnknown_AddRef(impl->obj);
        CoGetContextToken(&impl->token);
    }

    InitializeCriticalSection(&impl->cs);

    *agile_reference = &impl->IAgileReference_iface;
    return S_OK;
}

/* MyOS (0276): the errors a program has met before it gives up, each with the calls that led there.  Windows puts them into its error report; here they go into the log
 * (numbers and names of modules only, no texts of the program). */
struct stowed_exception
{
    ULONG size;
    ULONG signature;                    /* 'SE01', 'SE02' */
    HRESULT hr;
    ULONG form : 2;                     /* 1 = with the calls, 2 = a text */
    ULONG thread : 30;
    void *address;
    ULONG word_size;
    ULONG words;
    void **trace;
};

static BOOL readable( const void *ptr, SIZE_T size )
{
    MEMORY_BASIC_INFORMATION info;

    return ptr && VirtualQuery( ptr, &info, sizeof(info) ) && info.State == MEM_COMMIT && !(info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
           (const char *)ptr + size <= (const char *)info.BaseAddress + info.RegionSize;
}

static void tell_stowed( struct stowed_exception **list, ULONG count )
{
    ULONG i, j;

    if (!readable( list, count * sizeof(*list) )) return;
    for (i = 0; i < min( count, 6 ); i++)
    {
        struct stowed_exception *e = list[i];
        char line[900];
        int pos = 0;

        if (!readable( e, sizeof(*e) ) || (e->signature & 0xffffff00) != 0x53453000) continue;
        if (e->form == 1 && e->word_size == sizeof(void *) && e->words && readable( e->trace, sizeof(void *) ))
        {
            for (j = 0; j < min( e->words, 16 ) && readable( e->trace + j, sizeof(void *) ) && pos < sizeof(line) - 60; j++)
            {
                WCHAR path[MAX_PATH], *leaf;
                void *base;

                if (!RtlPcToFileHeader( e->trace[j], &base ) || !GetModuleFileNameW( base, path, ARRAY_SIZE(path) )) continue;
                leaf = wcsrchr( path, '\\' );
                pos += snprintf( line + pos, sizeof(line) - pos, " %.40ls+%Ix", leaf ? leaf + 1 : path, (char *)e->trace[j] - (char *)base );
            }
        }
        line[pos] = 0;
        ERR( "error %lu of %lu: %#lx in thread %04lx:%s\n", i + 1, count, e->hr, (ULONG)e->thread << 2, line );
    }
}

/***********************************************************************
 *      RoFailFastWithErrorContextInternal2 (combase.@)
 */
void WINAPI RoFailFastWithErrorContextInternal2(HRESULT error, ULONG exception_count, /* PSTOWED_EXCEPTION_INFORMATION_V2 */void *information)
{
    ERR( "the program gives up: %#lx, %lu errors before\n", error, exception_count );
    tell_stowed( information, exception_count );
    RaiseFailFastException(NULL, NULL, 0);
}

/***********************************************************************
 *      RoGetApartmentIdentifier (combase.@)
 */
HRESULT WINAPI RoGetApartmentIdentifier(UINT64 *identifier)
{
    FIXME("(%p): stub\n", identifier);

    if (!identifier)
        return E_INVALIDARG;

    *identifier = 0xdeadbeef;
    return S_OK;
}

/***********************************************************************
 *      RoRegisterForApartmentShutdown (combase.@)
 */
HRESULT WINAPI RoRegisterForApartmentShutdown(IApartmentShutdown *callback,
        UINT64 *identifier, APARTMENT_SHUTDOWN_REGISTRATION_COOKIE *cookie)
{
    HRESULT hr;

    FIXME("(%p, %p, %p): stub\n", callback, identifier, cookie);

    hr = RoGetApartmentIdentifier(identifier);
    if (FAILED(hr))
        return hr;

    if (cookie)
        *cookie = (void *)0xcafecafe;
    return S_OK;
}

/***********************************************************************
 *      RoGetServerActivatableClasses (combase.@)
 */
HRESULT WINAPI RoGetServerActivatableClasses(HSTRING name, HSTRING **classes, DWORD *count)
{
    FIXME("(%p, %p, %p): stub\n", name, classes, count);

    if (count)
        *count = 0;
    return S_OK;
}

/***********************************************************************
 *      RoRegisterActivationFactories (combase.@)
 */
HRESULT WINAPI RoRegisterActivationFactories(HSTRING *classes, PFNGETACTIVATIONFACTORY *callbacks,
                                             UINT32 count, RO_REGISTRATION_COOKIE *cookie)
{
    FIXME("(%p, %p, %d, %p): stub\n", classes, callbacks, count, cookie);

    return S_OK;
}

/***********************************************************************
 *      CleanupTlsOleState (combase.@)
 */
void WINAPI CleanupTlsOleState(void *unknown)
{
    FIXME("(%p): stub\n", unknown);
}

/***********************************************************************
 *      DllGetActivationFactory (combase.@)
 */
HRESULT WINAPI DllGetActivationFactory(HSTRING classid, IActivationFactory **factory)
{
    FIXME("(%s, %p): stub\n", debugstr_hstring(classid), factory);

    return REGDB_E_CLASSNOTREG;
}

/***********************************************************************
 *      RoFailFastWithErrorContext (combase.@)
 */
void WINAPI RoFailFastWithErrorContext(HRESULT hr)
{
    FIXME("(0x%08lx)\n", hr);
    RaiseFailFastException(NULL, NULL, 0);
}
