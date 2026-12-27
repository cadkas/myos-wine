/*
 * Copyright 2022 Hans Leidekker for CodeWeavers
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

#include <stdarg.h>
#include "windef.h"
#include "wofapi.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(wofutil);

HRESULT WINAPI WofIsExternalFile( const WCHAR *path, BOOL *result, ULONG *provider, void *ptr, ULONG *length )
{
    FIXME( "%s, %p, %p, %p, %p\n", debugstr_w(path), result, provider, ptr, length );
    if (result) *result = FALSE;
    if (provider) *provider = 0;
    if (length) *length = 0;
    return S_OK;
}

/* MyOS: there are no files whose data lies compressed elsewhere */
HRESULT WINAPI WofSetFileDataLocation( HANDLE file, ULONG provider, void *info, ULONG length )
{
    FIXME( "%p, %lu, %p, %lu\n", file, provider, info, length );
    return HRESULT_FROM_WIN32( ERROR_NOT_SUPPORTED );
}

HRESULT WINAPI WofGetDriverVersion( HANDLE volume, ULONG provider, ULONG *version )
{
    FIXME( "%p, %lu, %p\n", volume, provider, version );
    if (version) *version = 0;
    return HRESULT_FROM_WIN32( ERROR_NOT_SUPPORTED );
}

HRESULT WINAPI WofEnumEntries( const WCHAR *volume, ULONG provider, void *callback, void *user )
{
    FIXME( "%s, %lu, %p, %p\n", debugstr_w(volume), provider, callback, user );
    return HRESULT_FROM_WIN32( ERROR_NOT_SUPPORTED );
}

HRESULT WINAPI WofFileEnumFiles( const WCHAR *volume, ULONG algorithm, void *callback, void *user )
{
    FIXME( "%s, %lu, %p, %p\n", debugstr_w(volume), algorithm, callback, user );
    return HRESULT_FROM_WIN32( ERROR_NOT_SUPPORTED );
}

BOOL WINAPI WofShouldCompressBinaries( const WCHAR *volume, ULONG *alg )
{
    FIXME( "%s, %p\n", debugstr_w(volume), alg );
    return FALSE;
}
