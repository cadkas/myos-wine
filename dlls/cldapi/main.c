/*
 * Cloud Files API
 *
 * There is no file system filter for cloud files here.  Every function answers what Windows answers for files and folders that no
 * cloud program keeps; a program that asks for the platform is told that there is none.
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
#include "winbase.h"
#include "winerror.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(cldapi);

#define NOT_SUPPORTED   HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED)
#define NO_SYNC_ROOT    HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_NOT_UNDER_SYNC_ROOT)
#define NO_CLOUD_FILE   HRESULT_FROM_WIN32(ERROR_NOT_A_CLOUD_FILE)

/* CF_PLACEHOLDER_STATE */
enum
{
    STATE_PLACEHOLDER = 0x01, STATE_SYNC_ROOT = 0x02, STATE_ESSENTIAL_PROP_PRESENT = 0x04, STATE_IN_SYNC = 0x08,
    STATE_PARTIAL = 0x10, STATE_PARTIALLY_ON_DISK = 0x20
};
#define CLOUD_TAG       0x9000001a  /* IO_REPARSE_TAG_CLOUD; its variants differ in the bits 12 - 15 */
#define RECALL_ON_OPEN  0x00040000
#define RECALL_ON_DATA  0x00400000

HRESULT WINAPI CfGetPlatformInfo( void *info )
{
    TRACE( "%p\n", info );
    return NOT_SUPPORTED;
}

HRESULT WINAPI CfRegisterSyncRoot( const WCHAR *path, const void *registration, const void *policies, DWORD flags )
{
    FIXME( "%s: there are no cloud files here\n", debugstr_w(path) );
    return NOT_SUPPORTED;
}

HRESULT WINAPI CfUnregisterSyncRoot( const WCHAR *path )
{
    TRACE( "%s\n", debugstr_w(path) );
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfConnectSyncRoot( const WCHAR *path, const void *callbacks, const void *context, DWORD flags, LONGLONG *key )
{
    TRACE( "%s\n", debugstr_w(path) );
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfDisconnectSyncRoot( LONGLONG key )
{
    return E_INVALIDARG;
}

HRESULT WINAPI CfGetSyncRootInfoByPath( const WCHAR *path, int class, void *buffer, DWORD len, DWORD *ret_len )
{
    TRACE( "%s %d\n", debugstr_w(path), class );
    if (ret_len) *ret_len = 0;
    if (!path) return E_INVALIDARG;
    if (GetFileAttributesW( path ) == INVALID_FILE_ATTRIBUTES) return HRESULT_FROM_WIN32( GetLastError() );
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfGetSyncRootInfoByHandle( HANDLE file, int class, void *buffer, DWORD len, DWORD *ret_len )
{
    if (ret_len) *ret_len = 0;
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfGetTransferKey( HANDLE file, LONGLONG *key )
{
    return NO_CLOUD_FILE;
}

void WINAPI CfReleaseTransferKey( HANDLE file, LONGLONG *key )
{
}

HRESULT WINAPI CfExecute( const void *info, void *params )
{
    return E_INVALIDARG;
}

HRESULT WINAPI CfUpdateSyncProviderStatus( LONGLONG key, DWORD status )
{
    return E_INVALIDARG;
}

HRESULT WINAPI CfQuerySyncProviderStatus( LONGLONG key, DWORD *status )
{
    return E_INVALIDARG;
}

HRESULT WINAPI CfReportSyncStatus( const WCHAR *path, void *status )
{
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfReportProviderProgress( LONGLONG key, LONGLONG transfer, LARGE_INTEGER total, LARGE_INTEGER done )
{
    return E_INVALIDARG;
}

HRESULT WINAPI CfReportProviderProgress2( LONGLONG key, LONGLONG transfer, LONGLONG request, LARGE_INTEGER total, LARGE_INTEGER done, DWORD session )
{
    return E_INVALIDARG;
}

HRESULT WINAPI CfCreatePlaceholders( const WCHAR *path, void *infos, DWORD count, DWORD flags, DWORD *processed )
{
    if (processed) *processed = 0;
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfConvertToPlaceholder( HANDLE file, const void *identity, DWORD len, DWORD flags, LONGLONG *usn, OVERLAPPED *ovl )
{
    return NO_SYNC_ROOT;
}

HRESULT WINAPI CfUpdatePlaceholder( HANDLE file, const void *metadata, const void *identity, DWORD len, const void *ranges, DWORD count,
                                    DWORD flags, LONGLONG *usn, OVERLAPPED *ovl )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfRevertPlaceholder( HANDLE file, DWORD flags, OVERLAPPED *ovl )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfHydratePlaceholder( HANDLE file, LARGE_INTEGER start, LARGE_INTEGER len, DWORD flags, OVERLAPPED *ovl )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfDehydratePlaceholder( HANDLE file, LARGE_INTEGER start, LARGE_INTEGER len, DWORD flags, OVERLAPPED *ovl )
{
    return NO_CLOUD_FILE;
}

/* On Windows an attribute of the file remembers the wish, whether a cloud program keeps the file or not */
HRESULT WINAPI CfSetPinState( HANDLE file, DWORD state, DWORD flags, OVERLAPPED *ovl )
{
    TRACE( "%p %lu: not kept\n", file, state );
    return S_OK;
}

HRESULT WINAPI CfSetInSyncState( HANDLE file, DWORD state, DWORD flags, LONGLONG *usn )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfSetCorrelationVector( HANDLE file, const void *vector )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfGetCorrelationVector( HANDLE file, void *vector )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfGetPlaceholderInfo( HANDLE file, int class, void *buffer, DWORD len, DWORD *ret_len )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfGetPlaceholderRangeInfo( HANDLE file, int class, LARGE_INTEGER start, LARGE_INTEGER len, void *buffer, DWORD size, DWORD *ret_len )
{
    return NO_CLOUD_FILE;
}

HRESULT WINAPI CfGetPlaceholderRangeInfoForHydration( LONGLONG key, LONGLONG transfer, LARGE_INTEGER id, int class, LARGE_INTEGER start,
                                                      LARGE_INTEGER len, void *buffer, DWORD size, DWORD *written )
{
    return E_INVALIDARG;
}

DWORD WINAPI CfGetPlaceholderStateFromAttributeTag( DWORD attributes, DWORD tag )
{
    DWORD state = STATE_PLACEHOLDER;

    if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT) || (tag & ~0xf000) != CLOUD_TAG) return 0;
    if (tag & 0x1000) state |= STATE_SYNC_ROOT;
    if (!(tag & 0x2000)) state |= STATE_PARTIALLY_ON_DISK;
    if (tag & 0x4000) state |= STATE_IN_SYNC;
    if (tag & 0x8000) state |= STATE_ESSENTIAL_PROP_PRESENT;
    if (attributes & (RECALL_ON_OPEN | RECALL_ON_DATA)) state |= STATE_PARTIAL;
    return state;
}

DWORD WINAPI CfGetPlaceholderStateFromFindData( const WIN32_FIND_DATAW *data )
{
    return CfGetPlaceholderStateFromAttributeTag( data->dwFileAttributes, data->dwReserved0 );
}

DWORD WINAPI CfGetPlaceholderStateFromFileInfo( const void *buffer, FILE_INFO_BY_HANDLE_CLASS class )
{
    const FILE_ATTRIBUTE_TAG_INFO *info = buffer;

    if (class != FileAttributeTagInfo || !info) return 0xffffffff;  /* CF_PLACEHOLDER_STATE_INVALID */
    return CfGetPlaceholderStateFromAttributeTag( info->FileAttributes, info->ReparseTag );
}

/* A "protected handle" is one its owner may lose any moment, because another program wants the file (an oplock).  Nobody asks for a
 * file back here: the handle stays good until it is closed. */
struct protected_handle
{
    HANDLE file;
    LONG refs;
};

HRESULT WINAPI CfOpenFileWithOplock( const WCHAR *path, DWORD flags, HANDLE *ret )
{
    struct protected_handle *handle;
    DWORD access = FILE_READ_ATTRIBUTES | FILE_READ_DATA | SYNCHRONIZE;

    TRACE( "%s %#lx\n", debugstr_w(path), flags );
    if (!ret) return E_INVALIDARG;
    *ret = INVALID_HANDLE_VALUE;
    if (!path) return E_INVALIDARG;
    if (flags & 2 /* CF_OPEN_FILE_FLAG_WRITE_ACCESS */) access |= FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES;
    if (flags & 4 /* CF_OPEN_FILE_FLAG_DELETE_ACCESS */) access |= DELETE;
    if (!(handle = HeapAlloc( GetProcessHeap(), 0, sizeof(*handle) ))) return E_OUTOFMEMORY;
    handle->refs = 1;
    handle->file = CreateFileW( path, access, (flags & 1) ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL );
    if (handle->file == INVALID_HANDLE_VALUE)
    {
        HRESULT hr = HRESULT_FROM_WIN32( GetLastError() );
        HeapFree( GetProcessHeap(), 0, handle );
        *ret = NULL;
        return hr;
    }
    *ret = handle;
    return S_OK;
}

BOOLEAN WINAPI CfReferenceProtectedHandle( HANDLE protected )
{
    struct protected_handle *handle = protected;

    if (!handle || handle == INVALID_HANDLE_VALUE) return FALSE;
    InterlockedIncrement( &handle->refs );
    return TRUE;
}

HANDLE WINAPI CfGetWin32HandleFromProtectedHandle( HANDLE protected )
{
    struct protected_handle *handle = protected;

    if (!handle || handle == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    return handle->file;
}

void WINAPI CfReleaseProtectedHandle( HANDLE protected )
{
    struct protected_handle *handle = protected;

    if (!handle || handle == INVALID_HANDLE_VALUE || InterlockedDecrement( &handle->refs )) return;
    CloseHandle( handle->file );
    HeapFree( GetProcessHeap(), 0, handle );
}

void WINAPI CfCloseHandle( HANDLE protected )
{
    CfReleaseProtectedHandle( protected );
}
