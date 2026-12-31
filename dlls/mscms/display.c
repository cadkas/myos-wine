/*
 * Colour profiles of displays, by adapter and source
 *
 * Copyright 2026 Christian Kassler, CAD-KAS Kassler Computersoftware GbR, for MyOS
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

/* MyOS (0290): the functions of Windows 10 2004 and later (ordinals 230 to 236).  The Windows App SDK asks for the profile of the
 * display before a program shows a picture.  A list of file names is kept for each source, the last one is the default.  Answers of
 * Windows 11: build/apptest/apps/colprof.cpp. */

#include <stdarg.h>
#include <stdio.h>
#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "wingdi.h"
#include "winuser.h"
#include "objbase.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(mscms);

enum { SCOPE_SYSTEM_WIDE, SCOPE_CURRENT_USER };

static HRESULT display_key( int scope, LUID adapter, UINT32 source, BOOL create, HKEY *key )
{
    DISPLAYCONFIG_SOURCE_DEVICE_NAME name = {{ DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name) }};
    WCHAR path[200];
    LONG ret;

    *key = NULL;
    if (scope != SCOPE_SYSTEM_WIDE && scope != SCOPE_CURRENT_USER) return E_INVALIDARG;
    name.header.adapterId = adapter;
    name.header.id = source;
    if (DisplayConfigGetDeviceInfo( &name.header )) return E_INVALIDARG;
    swprintf( path, ARRAY_SIZE(path), L"Software\\Microsoft\\Windows NT\\CurrentVersion\\ICM\\ProfileAssociations\\Display\\%s",
              wcsncmp( name.viewGdiDeviceName, L"\\\\.\\", 4 ) ? name.viewGdiDeviceName : name.viewGdiDeviceName + 4 );
    if (create) ret = RegCreateKeyExW( scope ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, key, NULL );
    else ret = RegOpenKeyExW( scope ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE, path, 0, KEY_READ, key );
    return HRESULT_FROM_WIN32( ret );
}

/* the names one after the other, an empty one at the end; to be freed */
static WCHAR *read_list( HKEY key, DWORD *chars )
{
    DWORD size = 0, type;
    WCHAR *list;

    *chars = 0;
    if (!key || RegQueryValueExW( key, L"ICMProfile", NULL, &type, NULL, &size ) || type != REG_MULTI_SZ || size < 2 * sizeof(WCHAR)) return NULL;
    if (!(list = calloc( 1, size + 2 * sizeof(WCHAR) ))) return NULL;
    if (RegQueryValueExW( key, L"ICMProfile", NULL, &type, (BYTE *)list, &size ))
    {
        free( list );
        return NULL;
    }
    while (list[*chars]) *chars += wcslen( list + *chars ) + 1;
    return list;
}

/* NAME away from the list, and to its end or beginning again */
static HRESULT change_list( int scope, const WCHAR *name, LUID adapter, UINT32 source, BOOL add, BOOL last )
{
    DWORD chars, at = 0, len;
    WCHAR *old, *list, *p;
    HKEY key;
    HRESULT hr;
    LONG ret;

    if (!name || !*name) return E_INVALIDARG;
    if ((p = wcsrchr( name, '\\' ))) name = p + 1;
    if ((hr = display_key( scope, adapter, source, TRUE, &key ))) return hr;
    old = read_list( key, &chars );
    if (!(list = calloc( chars + wcslen( name ) + 3, sizeof(WCHAR) )))
    {
        free( old );
        RegCloseKey( key );
        return E_OUTOFMEMORY;
    }
    if (add && !last)
    {
        wcscpy( list, name );
        at = wcslen( name ) + 1;
    }
    for (p = old; p && *p; p += len)
    {
        len = wcslen( p ) + 1;
        if (!wcsicmp( p, name )) continue;
        memcpy( list + at, p, len * sizeof(WCHAR) );
        at += len;
    }
    if (!add && at == chars) hr = HRESULT_FROM_WIN32( ERROR_FILE_NOT_FOUND );
    if (add && last)
    {
        wcscpy( list + at, name );
        at += wcslen( name ) + 1;
    }
    if (!hr && (ret = RegSetValueExW( key, L"ICMProfile", 0, REG_MULTI_SZ, (BYTE *)list, (at + 1) * sizeof(WCHAR) ))) hr = HRESULT_FROM_WIN32( ret );
    free( old );
    free( list );
    RegCloseKey( key );
    return hr;
}

/******************************************************************************
 * ColorProfileAddDisplayAssociation               [MSCMS.230]
 */
HRESULT WINAPI ColorProfileAddDisplayAssociation( int scope, const WCHAR *name, LUID adapter, UINT32 source, BOOL make_default, BOOL advanced )
{
    TRACE( "( %d, %s, %08lx:%08lx, %u, %d, %d )\n", scope, debugstr_w(name), adapter.HighPart, adapter.LowPart, source, make_default, advanced );
    return change_list( scope, name, adapter, source, TRUE, make_default );
}

/******************************************************************************
 * ColorProfileRemoveDisplayAssociation            [MSCMS.231]
 */
HRESULT WINAPI ColorProfileRemoveDisplayAssociation( int scope, const WCHAR *name, LUID adapter, UINT32 source, BOOL advanced )
{
    TRACE( "( %d, %s, %08lx:%08lx, %u, %d )\n", scope, debugstr_w(name), adapter.HighPart, adapter.LowPart, source, advanced );
    return change_list( scope, name, adapter, source, FALSE, FALSE );
}

/******************************************************************************
 * ColorProfileSetDisplayDefaultAssociation        [MSCMS.232]
 */
HRESULT WINAPI ColorProfileSetDisplayDefaultAssociation( int scope, const WCHAR *name, int type, int subtype, LUID adapter, UINT32 source )
{
    TRACE( "( %d, %s, %d, %d, %08lx:%08lx, %u )\n", scope, debugstr_w(name), type, subtype, adapter.HighPart, adapter.LowPart, source );
    return change_list( scope, name, adapter, source, TRUE, TRUE );
}

/******************************************************************************
 * ColorProfileGetDisplayList                      [MSCMS.233]
 */
HRESULT WINAPI ColorProfileGetDisplayList( int scope, LUID adapter, UINT32 source, WCHAR ***out, DWORD *count )
{
    WCHAR *list, *p, **names;
    DWORD chars, n = 0;
    HKEY key;
    HRESULT hr;

    TRACE( "( %d, %08lx:%08lx, %u, %p, %p )\n", scope, adapter.HighPart, adapter.LowPart, source, out, count );

    if (!out || !count) return E_INVALIDARG;
    if ((hr = display_key( scope, adapter, source, FALSE, &key )) == E_INVALIDARG) return hr;
    *out = NULL;
    *count = 0;
    list = read_list( key, &chars );
    if (key) RegCloseKey( key );
    for (p = list; p && *p; p += wcslen( p ) + 1) n++;
    if (n)
    {
        /* one piece of memory, for one LocalFree */
        if (!(names = LocalAlloc( LMEM_FIXED, n * sizeof(*names) + (chars + 1) * sizeof(WCHAR) )))
        {
            free( list );
            return E_OUTOFMEMORY;
        }
        memcpy( names + n, list, (chars + 1) * sizeof(WCHAR) );
        for (p = (WCHAR *)(names + n), n = 0; *p; p += wcslen( p ) + 1) names[n++] = p;
        *out = names;
        *count = n;
    }
    free( list );
    return S_OK;
}

/******************************************************************************
 * ColorProfileGetDisplayDefault                   [MSCMS.234]
 */
HRESULT WINAPI ColorProfileGetDisplayDefault( int scope, LUID adapter, UINT32 source, int type, int subtype, WCHAR **name )
{
    WCHAR *list, *p, *last = NULL;
    HRESULT hr = S_OK;
    DWORD chars;
    HKEY key;

    TRACE( "( %d, %08lx:%08lx, %u, %d, %d, %p )\n", scope, adapter.HighPart, adapter.LowPart, source, type, subtype, name );

    if (scope != SCOPE_SYSTEM_WIDE && scope != SCOPE_CURRENT_USER) return HRESULT_FROM_WIN32( ERROR_FILE_NOT_FOUND );
    if (display_key( scope, adapter, source, FALSE, &key ) == E_INVALIDARG) return E_INVALIDARG;
    list = read_list( key, &chars );
    if (key) RegCloseKey( key );
    for (p = list; p && *p; p += wcslen( p ) + 1) last = p;
    if (!last) hr = HRESULT_FROM_WIN32( ERROR_FILE_NOT_FOUND );
    else if (!name) hr = E_INVALIDARG;
    else if (!(*name = LocalAlloc( LMEM_FIXED, (wcslen( last ) + 1) * sizeof(WCHAR) ))) hr = E_OUTOFMEMORY;
    else wcscpy( *name, last );
    free( list );
    return hr;
}

/******************************************************************************
 * ColorProfileGetDisplayUserScope                 [MSCMS.235]
 */
HRESULT WINAPI ColorProfileGetDisplayUserScope( LUID adapter, UINT32 source, int *scope )
{
    DWORD chars;
    HRESULT hr;
    HKEY key;

    TRACE( "( %08lx:%08lx, %u, %p )\n", adapter.HighPart, adapter.LowPart, source, scope );

    if (!scope) return E_INVALIDARG;
    if ((hr = display_key( SCOPE_CURRENT_USER, adapter, source, FALSE, &key )) == E_INVALIDARG) return hr;
    free( read_list( key, &chars ) );
    if (key) RegCloseKey( key );
    *scope = chars ? SCOPE_CURRENT_USER : SCOPE_SYSTEM_WIDE;
    return S_OK;
}

/******************************************************************************
 * ColorProfileGetDeviceCapabilities               [MSCMS.236]
 */
HRESULT WINAPI ColorProfileGetDeviceCapabilities( int scope, LUID adapter, UINT32 source, int type, void *out )
{
    UINT32 *v = out;
    HKEY key;

    TRACE( "( %d, %08lx:%08lx, %u, %d, %p )\n", scope, adapter.HighPart, adapter.LowPart, source, type, out );

    if (!out || display_key( scope, adapter, source, FALSE, &key ) == E_INVALIDARG) return E_INVALIDARG;
    if (key) RegCloseKey( key );
    if (type == 1) v[1] = 1;                    /* a gamma ramp: the video card has one */
    if (type == 2) v[1] = v[2] = 0;             /* no table for HDR */
    return S_OK;
}
